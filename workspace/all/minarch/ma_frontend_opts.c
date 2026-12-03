#include "ma_internal.h"
#include "utils.h"
#include "ma_frontend_opts.h"
#include "notification.h"
#include "ui_buttonhintbar.h"
#include "ra_integration.h"
#include "ma_core.h"
#include <libgen.h>
#include "ma_menu.h"
#include "ma_config.h"
#include "ma_options.h"
#include "ma_cheats.h"
#include "ma_shaders.h"
#include "ma_present.h"
#include "bos_ui.h"
#include "i18n.h"
#include "ma_menu_bos.h"
#include "coreopt_adv.h"

// Brick OS (DESIGN.md 7.1, board v2-GameMenuMessage): a card over the screen as it was, dimmed; A or B closes it
static int Menu_dialog(const char* icon, uint32_t icon_bg, const char* title, const char* body, char** pairs) {
	Present_stop();
	GFX_setMode(MODE_MAIN);
	SDL_Surface* under = SDL_ConvertSurface(screen, screen->format, 0);
	BosHint h[2];
	int nh = 0;
	for (int i = 0; pairs && pairs[i] && pairs[i + 1] && nh < 2; i += 2) {
		const char* l = pairs[i + 1];
		h[nh++] = (BosHint){pairs[i], I18N_text(!strcmp(l, "BACK") ? "Back" : !strcmp(l, "OKAY") ? "OK" : l)};
	}
	bool dirty = true;
	while (1) {
		GFX_startFrame();
		PAD_poll();
		if (PAD_justPressed(BTN_A) || PAD_justPressed(BTN_B))
			break;
		PWR_update(&dirty, NULL, Menu_beforeSleep, Menu_afterSleep);
		if (dirty || BOS_marqueeActive()) {
			MenuBos_renderDialog(screen, under, icon, icon_bg, title, body, h, nh);
			GFX_flip(screen);
			dirty = false;
		} else
			GFX_delay();
		hdmimon();
	}
	if (under)
		SDL_FreeSurface(under);
	GFX_setMode(MODE_MENU);
	return MENU_CALLBACK_NOP;
}

// The message's translation is "title\nbody" (th.txt); a failure gets the warning sign, the rest the info sign
int Menu_message(char* message, char** pairs) {
	char buf[2048];
	snprintf(buf, sizeof(buf), "%s", I18N_text(message));
	char* body = strchr(buf, '\n');
	if (body)
		*body++ = '\0';
	bool warn = strstr(message, "ail") || strstr(message, "memory") || strstr(message, "recognize") ||
				strstr(message, "not available");
	return Menu_dialog(warn ? "warn" : "info", warn ? BOS_C_WARN : BOS_theme()->primary, buf, body, pairs);
}

static int Menu_messageWithFont(char* message, char** pairs, TTF_Font* f) {
	(void)f;
	return Menu_message(message, pairs);
}

int Menu_textDialog(const char* title, const char* text) {
	return Menu_dialog(NULL, 0, title, text, (char*[]){"B", "BACK", NULL});
}


int OptionFrontend_optionChanged(MenuList* list, int i) {
	MenuItem* item = &list->items[i];
	Config_syncFrontend(item->key, item->value);
	return MENU_CALLBACK_NOP;
}

// ภาพ and การเล่น (DESIGN.md 7.1a): the OS's own options, split by key; the rest of them are ภาพ
static int Frontend_isPlay(const char* key) {
	static const char* play[] = {"minarch_rewind_",		 "minarch_max_ff_speed",   "minarch__ff_audio",
								 "minarch__resampling_quality", "minarch_cpu_speed", "minarch_sync_reference",
								 "minarch_debug_hud",	 NULL};
	for (int i = 0; play[i]; i++)
		if (!strncmp(key, play[i], strlen(play[i])))
			return 1;
	return 0;
}
static MenuList OptionPicture_menu = {.type = MENU_VAR, .title = "Picture", .on_change = OptionFrontend_optionChanged};
static MenuList OptionPlay_menu = {.type = MENU_VAR, .title = "Gameplay", .on_change = OptionFrontend_optionChanged};

static void Frontend_fill(MenuList* m, int play) {
	if (!config.frontend.enabled_count) {
		int enabled_count = 0;
		for (int i = 0; i < config.frontend.count; i++)
			if (!config.frontend.options[i].lock)
				enabled_count += 1;
		config.frontend.enabled_count = enabled_count;
		config.frontend.enabled_options = calloc(enabled_count + 1, sizeof(Option*));
		int j = 0;
		for (int i = 0; config.frontend.enabled_options && i < config.frontend.count; i++)
			if (!config.frontend.options[i].lock)
				config.frontend.enabled_options[j++] = &config.frontend.options[i];
	}
	if (!m->items) // kept for the session: + เชดเดอร์ on ภาพ
		m->items = calloc(config.frontend.enabled_count + 2, sizeof(MenuItem));
	if (!m->items || !config.frontend.enabled_options)
		return;
	int k = 0;
	for (int j = 0; j < config.frontend.enabled_count; j++) {
		Option* option = config.frontend.enabled_options[j];
		if (Frontend_isPlay(option->key) != play)
			continue;
		MenuItem* item = &m->items[k++];
		item->key = option->key;
		item->name = option->name;
		item->desc = option->desc;
		item->value = option->value;
		item->values = option->labels;
		item->def = option->default_value;
		item->has_def = 1;
	}
	if (!play) {
		MenuItem* item = &m->items[k++];
		item->name = "Shaders";
		item->desc = "Picture effects from the Shaders folder, up to three at once.";
		item->on_confirm = OptionShaders_openMenu;
	}
}
int OptionPicture_openMenu(MenuList* list, int i) {
	Frontend_fill(&OptionPicture_menu, 0);
	if (OptionPicture_menu.items)
		Menu_options(&OptionPicture_menu);
	return MENU_CALLBACK_NOP;
}
int OptionPlay_openMenu(MenuList* list, int i) {
	Frontend_fill(&OptionPlay_menu, 1);
	if (OptionPlay_menu.items && OptionPlay_menu.items[0].name)
		Menu_options(&OptionPlay_menu);
	return MENU_CALLBACK_NOP;
}

// The libretro options API has no restart-required flag; every shipped core
// that has restart-only options marks them with "restart" or "reload" in the
// label or info text (audited against workspace/*/cores/src). Options that
// can't take effect while a game is running stay in the pre-launch editor
// (options.elf) and are hidden from the in-game menu.
static int Option_requiresRestart(Option* option) {
	static char* words[] = {"restart", "reload", NULL};
	char* texts[] = {option->name, option->desc, option->full};
	for (int i = 0; words[i]; i++) {
		for (int j = 0; j < 3; j++) {
			if (texts[j] && containsString(texts[j], words[i]))
				return 1;
		}
	}
	return 0;
}

static int OptionEmulator_optionChanged(MenuList* list, int i) {
	MenuItem* item = &list->items[i];
	// sets config.core.changed; the core picks the new value up through
	// RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE on its next frame
	OptionList_setOptionRawValue(&config.core, item->key, item->value);
	return MENU_CALLBACK_NOP;
}

static MenuList OptionEmulator_menu = {
	.type = MENU_FIXED,
	.title = "Emulator",
	.on_change = OptionEmulator_optionChanged,
	.items = NULL,
};

static int OptionEmulator_visible(Option* option) {
	return !option->lock && !option->hidden && !Option_requiresRestart(option);
}

// ขั้นสูง (DESIGN.md 7.1a): hacks, per-GPU-plugin settings and debug stay folded until asked for
static int emu_adv_shown;
static int Emu_isAdv(OptionCategory* c) { // the same rule as Settings (coreopt_adv.h)
	return c && coreoptAdvanced(c->desc ? c->desc : c->key);
}
static OptionCategory* Emu_cat(Option* o) {
	if (!o->category || !config.core.categories)
		return NULL;
	for (OptionCategory* c = config.core.categories; c->key; c++)
		if (!strcmp(c->key, o->category))
			return c;
	return NULL;
}
static void Emu_add(MenuItem* items, int* k, Option* option) {
	MenuItem* item = &items[(*k)++];
	item->key = option->key;
	item->name = option->name;
	item->desc = option->full ? option->full : option->desc; // under the rows; Y reads it all
	item->value = option->value;
	item->values = option->labels;
	// a core's disabled/enabled pair is a switch (its labels may already be Thai)
	static char* off_on[] = {"Off", "On", NULL};
	static char* on_off[] = {"On", "Off", NULL};
	if (option->count == 2 && option->values) {
		if (!strcmp(option->values[0], "disabled") && !strcmp(option->values[1], "enabled"))
			item->values = off_on;
		else if (!strcmp(option->values[0], "enabled") && !strcmp(option->values[1], "disabled"))
			item->values = on_off;
	}
	item->def = option->default_value;
	item->has_def = 1;
}
static void Emu_head(MenuItem* items, int* k, char* name) {
	MenuItem* item = &items[(*k)++];
	item->name = name;
	item->id = MENU_HEAD_ID;
}
static int Emu_group(MenuItem* items, int* k, OptionCategory* c) { // a group under its header
	int first = 1;
	for (int i = 0; i < config.core.count; i++) {
		Option* o = &config.core.options[i];
		if (!OptionEmulator_visible(o) || Emu_cat(o) != c)
			continue;
		if (first)
			Emu_head(items, k, c->desc ? c->desc : c->key), first = 0;
		Emu_add(items, k, o);
	}
	return !first;
}
static int OptionEmulator_showAdv(MenuList* list, int i);
static int emu_cap;
// the options with no group first, then each group under its header, ขั้นสูง last
static int Emu_fill(MenuItem* items) {
	memset(items, 0, emu_cap * sizeof(MenuItem));
	int k = 0, adv = 0;
	for (int i = 0; i < config.core.count; i++) {
		Option* o = &config.core.options[i];
		if (OptionEmulator_visible(o) && !Emu_cat(o))
			Emu_add(items, &k, o);
	}
	for (OptionCategory* c = config.core.categories; c && c->key; c++)
		if (!Emu_isAdv(c))
			Emu_group(items, &k, c);
	for (int i = 0; i < config.core.count; i++) {
		Option* o = &config.core.options[i];
		OptionCategory* c = Emu_cat(o);
		if (OptionEmulator_visible(o) && c && Emu_isAdv(c))
			adv++;
	}
	if (adv && !emu_adv_shown) {
		Emu_head(items, &k, "Advanced");
		MenuItem* item = &items[k++];
		item->name = "Show advanced options";
		item->desc = "GPU plugin settings, speed hacks and debugging. Usually not needed.";
		item->on_confirm = OptionEmulator_showAdv;
	} else if (adv) {
		for (OptionCategory* c = config.core.categories; c && c->key; c++)
			if (Emu_isAdv(c))
				Emu_group(items, &k, c);
	}
	return k;
}
static int OptionEmulator_showAdv(MenuList* list, int i) {
	emu_adv_shown = 1;
	Emu_fill(list->items); // the same rows, the advanced ones in place of the row
	return MENU_CALLBACK_NOP;
}
// (re)builds the page with the current values; 0: no option can change while playing
static int Emu_build(void) {
	if (core.update_visibility_callback)
		core.update_visibility_callback();
	OptionList_wrapTexts(&config.core); // before the restart filter reads desc/full
	int ncat = 0;
	while (config.core.categories && config.core.categories[ncat].key)
		ncat++;
	free(OptionEmulator_menu.items);
	emu_cap = config.core.count + ncat + 3;
	OptionEmulator_menu.items = calloc(emu_cap, sizeof(MenuItem));
	if (!OptionEmulator_menu.items)
		return 0;
	return Emu_fill(OptionEmulator_menu.items);
}

int OptionEmulator_openMenu(MenuList* list, int index) {
	if (Emu_build())
		Menu_options(&OptionEmulator_menu);
	else if (!OptionEmulator_menu.items)
		Menu_message("Out of memory.", (char*[]){"B", "BACK", NULL});
	else
		Menu_message("This core has no options that\ncan be changed while running.", (char*[]){"B", "BACK", NULL});
	return MENU_CALLBACK_NOP;
}

// Block until the user presses a button, then record it (plus MENU as a
// modifier) into item/button. Used by the controls binder.
static int OptionBind_pollLoop(MenuItem* item, ButtonMapping* button) {
	// Binding a MENU+button combo means holding MENU well past keymon's
	// long-press threshold; the flag tells keymon not to pop the OSD.
	touch(OSD_SUPPRESS_PATH);
	int bound = 0;
	while (!bound) {
		GFX_startFrame();
		PAD_poll();

		// NOTE: off by one because of the initial NONE value; id 0 is NONE
		// itself — no button to poll, and 1 << -1 is undefined behavior
		for (int id = 1; id <= LOCAL_BUTTON_COUNT; id++) {
			if (PAD_justPressed(1 << (id - 1))) {
				item->value = id;
				button->local = id - 1;
				if (PAD_isPressed(BTN_MENU)) {
					item->value += LOCAL_BUTTON_COUNT;
					button->mod = 1;
				} else {
					button->mod = 0;
				}
				bound = 1;
				break;
			}
		}
		GFX_delay();
		hdmimon();
	}
	unlink(OSD_SUPPRESS_PATH);
	return MENU_CALLBACK_NEXT_ITEM;
}

int OptionControls_bind(MenuList* list, int i) {
	MenuItem* item = &list->items[i];
	if (item->values != button_labels) {
		return MENU_CALLBACK_NOP;
	}

	ButtonMapping* button = &config.controls[item->id];
	return OptionBind_pollLoop(item, button);
}
int OptionControls_unbind(MenuList* list, int i) {
	MenuItem* item = &list->items[i];
	if (item->values != button_labels)
		return MENU_CALLBACK_NOP;

	ButtonMapping* button = &config.controls[item->id];
	button->local = -1;
	button->mod = 0;
	return MENU_CALLBACK_NOP;
}
int OptionControls_optionChanged(MenuList* list, int i) {
	MenuItem* item = &list->items[i];
	if (item->values != gamepad_labels)
		return MENU_CALLBACK_NOP;

	if (has_custom_controllers) {
		gamepad_type = item->value;
		int device = strtol(gamepad_values[item->value], NULL, 0);
		core.set_controller_port_device(0, device);
		core.set_controller_port_device(1, device); // player 2 (netplay) gets the same pad
	}
	return MENU_CALLBACK_NOP;
}
// Shortcuts set here are this console's or game's own (Save Changes keeps
// them) and win over Settings > Emulator Shortcuts; cleared ones follow the
// global binding again (Config_applyShortcuts).
static MenuList OptionShortcuts_menu;
static void OptionShortcuts_refresh(void) {
	int labels[SHORTCUT_COUNT];
	EmuShortcuts_merge(shortcut_global, shortcut_override, labels);
	for (MenuItem* item = OptionShortcuts_menu.items; item && item->name; item++) {
		int id = item->id;
		item->value = labels[id];
		if (shortcut_override[id] > 0)
			item->desc = "Set for this console/game. SELECT: use Settings' shortcut.";
		else if (labels[id] > 0)
			item->desc = "From Settings > Emulator Shortcuts.";
		else if (shortcut_global[id] > 0)
			item->desc = "Settings' button for it is used by another shortcut here.";
		else
			item->desc = NULL;
	}
}
int OptionShortcuts_bind(MenuList* list, int i) {
	MenuItem* item = &list->items[i];
	ButtonMapping button = {0};
	int result = OptionBind_pollLoop(item, &button);
	int label = EmuShortcuts_toLabel(button.local, button.mod);
	// a button another shortcut here has is refused, as in Settings, so one
	// press never fires two (a Settings one on it is dropped by the merge)
	int shown[SHORTCUT_COUNT] = {0};
	for (MenuItem* row = list->items; row->name; row++)
		shown[row->id] = shortcut_override[row->id];
	int owner = EmuShortcuts_labelOwner(shown, label, item->id);
	// MENU+SELECT stays the Game Switcher combo (ma_input.c)
	if (!EmuShortcuts_isReserved(label) && owner < 0)
		shortcut_override[item->id] = label;
	Config_applyShortcuts();
	OptionShortcuts_refresh();
	if (owner >= 0) {
		static char refused[128];
		snprintf(refused, sizeof(refused), I18N_text("%s is used by %s here. Clear it first."),
				 button_labels[label], I18N_text(shortcut_names[owner]));
		item->desc = refused;
		return MENU_CALLBACK_NOP; // stay on the row so the reason shows
	}
	return result;
}
int OptionShortcuts_unbind(MenuList* list, int i) {
	shortcut_override[list->items[i].id] = 0;
	Config_applyShortcuts();
	OptionShortcuts_refresh();
	return MENU_CALLBACK_NOP;
}
static MenuList OptionShortcuts_menu; // its items: the ปุ่มลัด rows of the ปุ่ม page

// ปุ่ม (DESIGN.md 7.1a): the controller type and the game's buttons, a header, the shortcuts; SELECT clears
static int btn_head; // the ปุ่มลัด header's row
static int OptionButtons_bind(MenuList* list, int i) {
	if (i > btn_head)
		return OptionShortcuts_bind(&OptionShortcuts_menu, i - btn_head - 1);
	return OptionControls_bind(list, i);
}
static int OptionButtons_unbind(MenuList* list, int i) {
	if (i > btn_head)
		return OptionShortcuts_unbind(&OptionShortcuts_menu, i - btn_head - 1);
	return OptionControls_unbind(list, i);
}
static MenuList OptionButtons_menu = {
	.type = MENU_INPUT,
	.title = "Buttons",
	.on_confirm = OptionButtons_bind,
	.on_change = OptionButtons_unbind,
	.items = NULL};
static void Buttons_fill(void) {
	if (!OptionButtons_menu.items) // kept for the session
		OptionButtons_menu.items = calloc(RETRO_BUTTON_COUNT + SHORTCUT_COUNT + 4, sizeof(MenuItem));
	MenuItem* items = OptionButtons_menu.items;
	if (!items)
		return;
	int k = 0;
	if (has_custom_controllers) {
		MenuItem* item = &items[k++];
		item->name = "Controller";
		item->desc = "Select the type of controller.";
		item->value = gamepad_type;
		item->values = gamepad_labels;
		item->on_change = OptionControls_optionChanged;
	}
	for (int j = 0; config.controls[j].name && k < RETRO_BUTTON_COUNT + 1; j++) {
		ButtonMapping* button = &config.controls[j];
		if (button->ignore)
			continue;
		MenuItem* item = &items[k++];
		item->id = j;
		item->name = button->name;
		item->desc = "Press A, then the button to use. SELECT clears it.";
		item->value = button->local + 1;
		if (button->mod)
			item->value += LOCAL_BUTTON_COUNT;
		item->values = button_labels;
	}
	btn_head = k;
	items[k].name = "Shortcuts";
	items[k++].id = MENU_HEAD_ID;
	for (int j = 0; j < SHORTCUT_COUNT; j++) {
		if (j >= SHORTCUT_TOGGLE_TURBO_A && j <= SHORTCUT_TOGGLE_TURBO_R2 && !PLAT_canTurbo())
			continue;
		if (j == SHORTCUT_TOGGLE_DPAD_JOYSTICK && !PLAT_canDpadJoystick())
			continue;
		MenuItem* item = &items[k++];
		item->id = j;
		item->name = (char*)shortcut_names[j];
		item->values = button_labels;
	}
	OptionShortcuts_menu.items = &items[btn_head + 1];
	OptionShortcuts_refresh();
}
int OptionButtons_openMenu(MenuList* list, int i) {
	Buttons_fill();
	if (OptionButtons_menu.items)
		Menu_options(&OptionButtons_menu);
	return MENU_CALLBACK_NOP;
}

char* getSaveDesc(void) {
	switch (config.loaded) {
	case CONFIG_NONE:
		return "Using defaults.";
	case CONFIG_CONSOLE:
		return "Using console config.";
	case CONFIG_GAME:
		return "Using game config.";
	}
	return NULL;
}

void Options_save(int which) {
	char* message;
	switch (which) {
	case 0: {
		Config_write(CONFIG_WRITE_ALL);
		message = "Saved for console.";
		break;
	}
	case 1: {
		Config_write(CONFIG_WRITE_GAME);
		message = "Saved for game.";
		break;
	}
	default: {
		Config_restore();
		if (config.loaded)
			message = "Restored console defaults.";
		else
			message = "Restored defaults.";
		break;
	}
	}
	MenuBos_toast(I18N_text(message)); // "done": a toast, no button (board v2-GameMenuToast)
}

int OptionCheats_optionChanged(MenuList* list, int i) {
	MenuItem* item = &list->items[i];
	struct Cheat* cheat = &cheatcodes.cheats[i];

	// Block enabling cheats in RetroAchievements hardcore mode
	if (RA_isHardcoreModeActive() && item->value) {
		Notification_push(NOTIFICATION_ACHIEVEMENT, I18N_text("Cheats disabled in Hardcore mode"), NULL);
		item->value = 0; // Revert the toggle
		return MENU_CALLBACK_NOP;
	}

	cheat->enabled = item->value;
	Core_applyCheats(&cheatcodes);
	return MENU_CALLBACK_NOP;
}


static MenuList OptionCheats_menu = {
	.type = MENU_FIXED,
	.title = "Cheats", // A flips a cheat; its details are under the rows, Y reads them all (DESIGN.md 7.1)
	.on_change = OptionCheats_optionChanged,
	.items = NULL,
};
// 1: there are cheats to show; -1: out of memory
static int Cheats_fill(void) {
	if (OptionCheats_menu.items == NULL) {
		// populate
		OptionCheats_menu.items = calloc(cheatcodes.count + 1, sizeof(MenuItem));
		if (!OptionCheats_menu.items)
			return -1;
		for (int i = 0; i < cheatcodes.count; i++) {
			struct Cheat* cheat = &cheatcodes.cheats[i];
			MenuItem* item = &OptionCheats_menu.items[i];

			// the menu wraps desc in place, so both are copies; a failed
			// copy of a name ends the list there
			item->name = strdup(cheat->name);
			if (!item->name)
				break;

			if (cheat->info) {
				item->desc = strdup(cheat->info);
				for (char* c = item->desc; c && *c; c++) // the parser wrapped it for the old screen: one paragraph
					if (*c == 0x0A)
						*c = 0x20;
			}

			item->value = cheat->enabled;
			item->values = onoff_labels;
		}
	} else {
		// update
		for (int j = 0; j < cheatcodes.count; j++) {
			struct Cheat* cheat = &cheatcodes.cheats[j];
			MenuItem* item = &OptionCheats_menu.items[j];
			item->value = cheat->enabled;
		}
	}
	return OptionCheats_menu.items[0].name ? 1 : 0;
}
int OptionCheats_openMenu(MenuList* list, int i) {
	int have = Cheats_fill();
	if (have < 0) {
		Menu_message("Out of memory.", (char*[]){"B", "BACK", NULL});
	} else if (have) {
		Menu_options(&OptionCheats_menu);
	} else {
		// we expect at most CHEAT_MAX_PATHS paths with MAX_PATH length, just hardcode it here
		char paths[CHEAT_MAX_PATHS][MAX_PATH];
		int count = 0;
		Cheat_getPaths(paths, &count);

		// concatenate all paths into one string, and prepend title "No cheat file loaded.\n\n"
		// each path on its own line, and remove the absolute path prefix
		char cheats_path[CHEAT_MAX_LIST_LENGTH] = {0};

		// prepend title with bounds checking
		const char* title = I18N_text("No cheat file loaded.\nGet cheats from Xtras > Cheat Database.\n\n");
		size_t title_len = strlen(title);

		strcpy(cheats_path, title); // Use strcpy for first string
		size_t current_len = title_len;

		for (int i = 0; i < count && i < CHEAT_MAX_DISPLAY_PATHS; i++) {
			char* p = basename(paths[i]);

			// Check for NULL return from basename
			if (p == NULL) {
				continue;
			}

			size_t p_len = strlen(p);
			size_t newline_len = (i < count - 1) ? 1 : 0; // "\n" length

			// Check if adding this path would overflow the buffer
			if (current_len + p_len + newline_len >= CHEAT_MAX_LIST_LENGTH) {
				strcat(cheats_path, "...");
				break;
			}

			// Safe to append
			strcat(cheats_path, p);
			current_len += p_len;

			if (i < count - 1) {
				strcat(cheats_path, "\n");
				current_len += 1;
			}
		}

		Menu_messageWithFont(cheats_path, (char*[]){"B", "BACK", NULL}, font.small);
	}

	return MENU_CALLBACK_NOP;
}

int OptionPragmas_optionChanged(MenuList* list, int i) {
	MenuItem* item = &list->items[i];
	for (int shader_index = 0; shader_index < config.shaders.options[SH_NROFSHADERS].value; shader_index++) {
		ShaderParam* params = PLAT_getShaderPragmas(shader_index);
		if (!params)
			continue;
		for (int j = 0; j < 32; j++) {
			if (exactMatch(params[j].name, item->key)) {
				params[j].value = strtof(item->values[item->value], NULL);
			}
		}
	}
	// iterate the active shader count, not SH_NROFSHADERS (an enum index, 2) —
	// this must mirror the loop that built the menu in OptionPragmas_openMenu
	int global_index = 0;
	for (int y = 0; y < config.shaders.options[SH_NROFSHADERS].value; y++) {
		for (int j = 0; j < config.shaderpragmas[y].count; j++) {
			MenuItem* item = &list->items[global_index];
			config.shaderpragmas[y].options[j].value = item->value;
			global_index++;
		}
	}
	return MENU_CALLBACK_NOP;
}

static MenuList PragmasOptions_menu = {
	.type = MENU_FIXED,
	.title = "Shader Settings",
	.on_confirm = NULL,
	.on_change = OptionPragmas_optionChanged,
	.items = NULL};
static int OptionPragmas_openMenu(MenuList* list, int i) {
	int progressCount = 0;
	int totalcount = 0;
	for (int y = 0; y < config.shaders.options[SH_NROFSHADERS].value; y++) {
		totalcount += config.shaderpragmas[y].count;
	}
	PragmasOptions_menu.items = calloc(totalcount + 1, sizeof(MenuItem));
	if (!PragmasOptions_menu.items) {
		Menu_message("Out of memory.", (char*[]){"B", "BACK", NULL});
		return MENU_CALLBACK_NOP;
	}
	// fill bound must match the allocation loop above — SH_NROFSHADERS is an
	// enum index (2), not the shader count, and using it both overflowed the
	// allocation and dropped shader 3's settings
	for (int y = 0; y < config.shaders.options[SH_NROFSHADERS].value; y++) {
		for (int j = 0; j < config.shaderpragmas[y].count; j++) {
			MenuItem* item = &PragmasOptions_menu.items[progressCount];
			Option* configitem = &config.shaderpragmas[y].options[j];
			item->id = j;
			item->name = configitem->name;
			item->desc = configitem->desc;
			item->value = configitem->value;
			item->key = configitem->key;
			item->values = configitem->values;
			progressCount++;
		}
	}

	if (PragmasOptions_menu.items[0].name) {
		Menu_options(&PragmasOptions_menu);
	} else {
		Menu_message("No extra settings found", (char*[]){"B", "BACK", NULL});
	}

	free(PragmasOptions_menu.items);
	PragmasOptions_menu.items = NULL;

	return MENU_CALLBACK_NOP;
}
// Rows of a shader slot past "Number of Shaders" are hidden: with shaders
// off the menu shows only the preset and the count, so a slot's file name no
// longer looks like an active shader. Rows above the slots never move, so the
// selection stays put when the count changes.
static int shaderRowVisible(int opt) {
	if (opt < SH_SHADER1)
		return 1;
	int slot = (opt - SH_SHADER1) / (SH_SHADER2 - SH_SHADER1) + 1;
	return slot <= config.shaders.options[SH_NROFSHADERS].value;
}
// Fills items (config.shaders.count + 1 entries) with the visible rows and
// NULL-terminates the rest; Menu_options recounts the rows every frame
static void fillShaderItems(MenuItem* items) {
	memset(items, 0, (config.shaders.count + 1) * sizeof(MenuItem));
	int n = 0;
	for (int i = 0; i < config.shaders.count; i++) {
		if (!shaderRowVisible(i))
			continue;
		MenuItem* item = &items[n++];
		Option* configitem = &config.shaders.options[i];
		item->id = i;
		item->name = configitem->name;
		item->desc = configitem->desc;
		item->value = configitem->value;
		item->key = configitem->key;
		item->values = configitem->values;
		if (i == SH_EXTRASETTINGS)
			item->on_confirm = OptionPragmas_openMenu;
	}
}
int OptionShaders_optionChanged(MenuList* list, int i) {
	MenuItem* item = &list->items[i];
	int id = item->id;
	// Process menu entry change, update underlying config cruft and call handler
	Config_syncShaders(item->key, item->value);
	// Apply shader pragmas if needed
	applyShaderSettings();
	// Rebuild the rows: values may have changed in the handler and the
	// shader count decides which slots are shown
	fillShaderItems(list->items);
	// Recursively call Config_syncShaders again for some reason
	if (id == SH_SHADERS_PRESET)
		initShaders();
	return MENU_CALLBACK_NOP;
}

static MenuList ShaderOptions_menu = {
	.type = MENU_FIXED,
	.title = "Shaders",
	.on_confirm = NULL,
	.on_change = OptionShaders_optionChanged,
	.items = NULL};

int OptionShaders_openMenu(MenuList* list, int i) {
	int filecount;
	char shaders_glsl_dir[MAX_PATH];
	snprintf(shaders_glsl_dir, sizeof(shaders_glsl_dir), "%s/Shaders/glsl", SDCARD_PATH);
	char** filelist = list_files_in_folder(shaders_glsl_dir, &filecount, NULL, NULL);

	// Check if folder read failed or no files found
	if (!filelist || filecount == 0) {
		free_file_list(filelist); // may be a non-NULL empty list
		Menu_message("No shaders available\n/Shaders folder or shader files not found", (char*[]){"B", "BACK", NULL});
		return MENU_CALLBACK_NOP;
	}

	// the three shader options share one file list (values AND labels alias
	// it); replace it once and free the previous list, which used to leak on
	// every menu open
	char** old_filelist = config.shaders.options[SH_SHADER1].values;

	for (int i = SH_SHADER1; i < config.shaders.count; i += SH_SHADER2 - SH_SHADER1) {
		config.shaders.options[i].values = filelist;
		config.shaders.options[i].labels = filelist;
	}
	ShaderOptions_menu.items = calloc(config.shaders.count + 1, sizeof(MenuItem));
	fillShaderItems(ShaderOptions_menu.items);

	if (old_filelist && old_filelist != filelist)
		free_file_list(old_filelist);

	if (ShaderOptions_menu.items[0].name) {
		Menu_options(&ShaderOptions_menu);
	} else {
		Menu_message("No shaders available\n/Shaders folder or shader files not found", (char*[]){"B", "BACK", NULL});
	}

	free(ShaderOptions_menu.items);
	ShaderOptions_menu.items = NULL;

	return MENU_CALLBACK_NOP;
}

// ---- the right side while the focus is on a category (DESIGN.md 7.1a) ----
MenuList* Options_preview(MenuList_callback_t open) {
	if (open == OptionPicture_openMenu)
		return Frontend_fill(&OptionPicture_menu, 0), OptionPicture_menu.items ? &OptionPicture_menu : NULL;
	if (open == OptionPlay_openMenu)
		return Frontend_fill(&OptionPlay_menu, 1), OptionPlay_menu.items ? &OptionPlay_menu : NULL;
	if (open == OptionEmulator_openMenu)
		return Emu_build() ? &OptionEmulator_menu : NULL;
	if (open == OptionButtons_openMenu)
		return Buttons_fill(), OptionButtons_menu.items ? &OptionButtons_menu : NULL;
	if (open == OptionCheats_openMenu)
		return Cheats_fill() > 0 ? &OptionCheats_menu : NULL;
	return NULL;
}
void Options_closed(void) {
	emu_adv_shown = 0;
}
