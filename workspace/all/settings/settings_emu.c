// ตั้งค่า › ในเกม › ตั้งค่าแยกเครื่อง (DESIGN §6.7c): the console-wide emulator options, drawn by Settings in place
// of the Emulator Settings app. The files and rules are options.elf's: the pak's options.sh --paths refreshes the
// schema cache and says where things are; opts_minarch_load / opts_minarch_save read and write the layered cfgs.
// The text is the core's (English); res/lang/th-coreopts.txt gives the Thai, keyed by option key.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include "defines.h"
#include "emu_overlay_cfg.h"
#include "i18n.h"
#include "opts_minarch.h"
#include "opts_override.h"
#include "settings_menu.h"
#include "utils.h"

#define MAX_CONSOLES 64

// ---- the Thai table (coreopt_th.h): "<key>", "<key>.desc", "<key>=<value>" -> Thai ----
#include "coreopt_th.h"
#include "coreopt_adv.h"
#define trLoad coreoptTh_load
#define trGet coreoptTh_get

// ---- consoles that have games and an options.sh ----
typedef struct {
	char name[128];	  // the console as the launcher names it
	char emu[64];	  // the core, from the pak's "# NAME: Console (core)"
	char script[MAX_PATH];
	char tag[32];
	bool has_ra;	  // RetroArch has a core for this pak (DESIGN 7.11)
} Console;
static Console consoles[MAX_CONSOLES];
static int nconsoles;
static SettingItem console_items[MAX_CONSOLES + 1]; // + คอร์

// ---- Brick OS or RetroArch (DESIGN 7.11): <shared>/.emu/<TAG>.txt holds "ra"; Brick OS when missing ----
#define RA_CORES_DIR SYSTEM_PATH "/retroarch/cores"
static void choicePath(const char* tag, char* out, size_t size) {
	snprintf(out, size, "%s/.emu/%s.txt", SHARED_USERDATA_PATH, tag);
}
static bool choiceRA(const char* tag) {
	char path[MAX_PATH], v[8] = {0};
	choicePath(tag, path, sizeof(path));
	FILE* f = fopen(path, "r");
	if (!f)
		return false;
	if (!fgets(v, sizeof(v), f))
		v[0] = 0;
	fclose(f);
	return !strncmp(v, "ra", 2);
}
static void choiceSet(const char* tag, bool ra) {
	char path[MAX_PATH];
	choicePath(tag, path, sizeof(path));
	if (!ra) {
		unlink(path);
		return;
	}
	char dir[MAX_PATH];
	snprintf(dir, sizeof(dir), "%s/.emu", SHARED_USERDATA_PATH);
	mkdir(dir, 0755);
	FILE* f = fopen(path, "w");
	if (f) {
		fputs("ra\n", f);
		fclose(f);
	}
}
// the pak's EMU_EXE (its core file's name), from the launch.sh next to options.sh
static bool raCoreFor(const char* script) {
	char path[MAX_PATH];
	snprintf(path, sizeof(path), "%s", script);
	char* slash = strrchr(path, '/');
	if (!slash)
		return false;
	snprintf(slash + 1, sizeof(path) - (slash + 1 - path), "launch.sh");
	FILE* f = fopen(path, "r");
	if (!f)
		return false;
	char line[256], exe[64] = {0};
	while (fgets(line, sizeof(line), f))
		if (!strncmp(line, "EMU_EXE=", 8)) {
			snprintf(exe, sizeof(exe), "%s", line + 8);
			exe[strcspn(exe, " \t\r\n\"")] = 0;
			break;
		}
	fclose(f);
	if (!exe[0])
		return false;
	snprintf(path, sizeof(path), "%s/%s_libretro.so", RA_CORES_DIR, exe);
	return exists(path);
}
static SettingsPage list_page;
static char count_text[32];

static bool scriptFor(const char* tag, char* out, size_t size) {
	snprintf(out, size, "%s/Emus/%s.pak/options.sh", SDCARD_PATH, tag); // an SD pak wins, as getEmuPath
	if (exists(out))
		return true;
	snprintf(out, size, "%s/paks/Emus/%s.pak/options.sh", SYSTEM_PATH, tag);
	return exists(out);
}

static void emuName(const char* script, char* out, size_t size) {
	out[0] = 0;
	FILE* f = fopen(script, "r");
	if (!f)
		return;
	char line[256];
	while (fgets(line, sizeof(line), f))
		if (!strncmp(line, "# NAME: ", 8)) {
			char* o = strrchr(line, '(');
			char* c = o ? strchr(o, ')') : NULL;
			if (o && c)
				snprintf(out, size, "%.*s", (int)(c - o - 1), o + 1);
			break;
		}
	fclose(f);
}

static int byConsole(const void* a, const void* b) {
	return strcasecmp(((const Console*)a)->name, ((const Console*)b)->name);
}

// the launcher's console list cache: "<Roms dir>\t<name>\t<games>"
static void scanConsoles(void) {
	nconsoles = 0;
	FILE* f = fopen(USERDATA_PATH "/emulist_cache.txt", "r");
	if (!f)
		return;
	char line[1024];
	while (nconsoles < MAX_CONSOLES && fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\r\n")] = 0;
		if (line[0] == '#')
			continue;
		char* name = strchr(line, '\t');
		char* count = name ? strchr(name + 1, '\t') : NULL;
		if (!count || atoi(count + 1) <= 0)
			continue;
		*name++ = 0, *count = 0;
		char* close = strrchr(line, ')');
		char* open = close ? strrchr(line, '(') : NULL;
		if (!open || close < open)
			continue;
		char tag[32];
		snprintf(tag, sizeof(tag), "%.*s", (int)(close - open - 1), open + 1);
		if (!strcmp(tag, "PORTS"))
			continue;
		Console* c = &consoles[nconsoles];
		if (!scriptFor(tag, c->script, sizeof(c->script)))
			continue;
		snprintf(c->name, sizeof(c->name), "%s", name);
		snprintf(c->tag, sizeof(c->tag), "%s", tag);
		emuName(c->script, c->emu, sizeof(c->emu));
		c->has_ra = raCoreFor(c->script);
		nconsoles++;
	}
	fclose(f);
	qsort(consoles, nconsoles, sizeof(Console), byConsole);
}

// ---- one console's options ----
static EmuOvlConfig cfg;
static OptsMinarchState mst;
static OptsOverrideState ost;
static bool loaded;
static SettingItem* opt_items;
static int nopt;
static SettingsPage opt_page;
static char opt_title[160], opt_sub[160], opt_desc_none[8];
static const char* ONOFF[] = {"Off", "On"};
static int ONOFF_V[] = {0, 1};

typedef struct { // what a row edits
	int s, i;
	int* values;
	const char** labels;
	char** owned; // labels this page made (freed on close)
	int n;
} Row;
static Row* rows;
static bool* row_adv;	// a row of an advanced group (coreopt_adv.h): hidden until asked for
static int nadv;		// how many
static bool adv_shown;	// "Show advanced options" pressed (until the page closes)

static void freeOptions(void) {
	for (int r = 0; r < nopt; r++) {
		if (rows[r].owned) {
			for (int k = 0; k < rows[r].n; k++)
				free(rows[r].owned[k]);
			free(rows[r].owned);
		}
		if (rows[r].values != ONOFF_V)
			free(rows[r].values);
		if (rows[r].labels != ONOFF)
			free(rows[r].labels);
	}
	free(rows), rows = NULL;
	free(row_adv), row_adv = NULL;
	nadv = 0, adv_shown = false;
	free(opt_items), opt_items = NULL;
	nopt = 0;
	if (loaded) {
		opts_minarch_free(&mst);
		emu_ovl_cfg_free(&cfg);
		loaded = false;
	}
}

static void optClear(void) { // X: the focused option back to its default
	SettingsPage* p = settings_menu_current();
	SettingItem* it = p ? settings_page_visible_item(p, p->selected) : NULL;
	if (!it || !it->user_data)
		return;
	Row* r = it->user_data;
	int def = cfg.sections[r->s].items[r->i].default_value;
	for (int k = 0; k < r->n; k++)
		if (r->values[k] == def)
			it->current_idx = k;
}

static void optHide(SettingsPage* page) {
	(void)page;
	if (!loaded)
		return;
	for (int r = 0; r < nopt; r++) {
		SettingItem* it = &opt_items[2 + r]; // after ตัวจำลอง and its note
		Row* w = &rows[r];
		if (it->current_idx >= 0 && it->current_idx < w->n)
			cfg.sections[w->s].items[w->i].staged_value = w->values[it->current_idx];
	}
	if (opts_minarch_save(&cfg, &mst, &ost) < 0)
		fprintf(stderr, "emu options: save failed\n");
	freeOptions();
}

// the row's values and labels, Thai where the table has them
static void rowValues(Row* r, const EmuOvlItem* item) {
	if (item->type == EMU_OVL_TYPE_BOOL) {
		r->values = ONOFF_V, r->labels = ONOFF, r->n = 2;
		return;
	}
	int n = item->value_count;
	bool range = item->type == EMU_OVL_TYPE_INT && n <= 0 && item->int_step > 0 &&
				 (item->int_max - item->int_min) / item->int_step < 200;
	if (range)
		n = (item->int_max - item->int_min) / item->int_step + 1;
	if (n <= 0)
		n = 1;
	r->n = n;
	r->values = malloc(sizeof(int) * n);
	r->labels = malloc(sizeof(char*) * n);
	r->owned = calloc(n, sizeof(char*));
	for (int k = 0; k < n; k++) {
		char buf[160], key[EMU_OVL_MAX_STR * 2 + 2];
		if (range) {
			r->values[k] = item->int_min + k * item->int_step;
			snprintf(buf, sizeof(buf), "%d", r->values[k]);
		} else if (item->value_count > 0) {
			r->values[k] = item->values[k];
			const char* sv = item->svalues ? item->svalues[k] : NULL;
			snprintf(key, sizeof(key), "%s=%s", item->key, sv ? sv : "");
			const char* th = trGet(key);
			snprintf(buf, sizeof(buf), "%s", th ? th : item->labels[k][0] ? item->labels[k] : sv ? sv : "");
			// a core's disabled/enabled pair is a switch (DESIGN 7.1a): the labels the switch knows
			const char* s0 = item->svalues ? item->svalues[0] : NULL;
			const char* s1 = item->svalues && n == 2 ? item->svalues[1] : NULL;
			if (n == 2 && s0 && s1 &&
				((!strcmp(s0, "disabled") && !strcmp(s1, "enabled")) || (!strcmp(s0, "enabled") && !strcmp(s1, "disabled"))))
				snprintf(buf, sizeof(buf), "%s", !strcmp(sv, "enabled") ? "On" : "Off");
		} else {
			r->values[k] = item->staged_value;
			emu_ovl_cfg_format_value(item, item->staged_value, buf, sizeof(buf));
		}
		r->owned[k] = strdup(buf);
		r->labels[k] = r->owned[k];
	}
}

static bool loadConsole(const Console* c) {
	char cmd[MAX_PATH + 32], paths[4][MAX_PATH] = {{0}};
	snprintf(cmd, sizeof(cmd), "sh \"%s\" --paths 2>/dev/null", c->script);
	FILE* p = popen(cmd, "r");
	if (!p)
		return false;
	for (int k = 0; k < 4 && fgets(paths[k], sizeof(paths[k]), p); k++)
		paths[k][strcspn(paths[k], "\r\n")] = 0;
	pclose(p);
	if (!paths[0][0] || !paths[3][0])
		return false;
	memset(&cfg, 0, sizeof(cfg));
	memset(&mst, 0, sizeof(mst));
	memset(&ost, 0, sizeof(ost));
	if (emu_ovl_cfg_load(&cfg, paths[0]) != 0)
		return false;
	if (opts_minarch_load(&cfg, &mst, &ost, paths[1], paths[2], paths[3], NULL) != 0) {
		emu_ovl_cfg_free(&cfg);
		return false;
	}
	loaded = true;
	return true;
}

static void listValue(int i) { // "Brick OS · gpSP" / "RetroArch · Snes9x" where RetroArch can run it (DESIGN 7.11)
	SettingItem* it = &console_items[i];
	if (consoles[i].has_ra)
		snprintf(it->display_text, sizeof(it->display_text), "%s \xC2\xB7 %s",
				 choiceRA(consoles[i].tag) ? "RetroArch" : "Brick OS", consoles[i].emu);
	else
		snprintf(it->display_text, sizeof(it->display_text), "%s", consoles[i].emu);
}

// ตัวจำลอง ‹ Brick OS › (DESIGN 7.11): with RetroArch the core options are RetroArch's, so they hide
static const Console* cur;
static const char* EMU_LABELS[] = {"Brick OS", "RetroArch 1.22.2"};
static int emuGet(void) { return cur && choiceRA(cur->tag) ? 1 : 0; }
static void emuShowRows(bool ra) {
	if (!opt_items)
		return;
	opt_items[1].visible = ra; // the "set in the game" note
	for (int k = 2; k < 2 + nopt; k++)
		opt_items[k].visible = !ra && (!row_adv || !row_adv[k - 2] || adv_shown);
	if (nadv) // "Show advanced options", after the rows
		opt_items[2 + nopt].visible = !ra && !adv_shown;
}
static void showAdv(void) { // the advanced groups where the row was
	adv_shown = true;
	emuShowRows(false);
}
static void emuSet(int v) {
	if (!cur)
		return;
	choiceSet(cur->tag, v == 1);
	emuShowRows(v == 1);
	listValue((int)(cur - consoles)); // the list under this page says it at once
}

static void openConsole(void) {
	SettingsPage* lp = settings_menu_current();
	SettingItem* sel = lp ? settings_page_visible_item(lp, lp->selected) : NULL;
	if (!sel)
		return;
	const Console* c = &consoles[(int)(intptr_t)sel->user_data];
	cur = c;
	trLoad();
	freeOptions();
	snprintf(opt_title, sizeof(opt_title), "Settings | %s", c->name);
	bool ok = loadConsole(c);
	int total = 0;
	if (ok)
		for (int s = 0; s < cfg.section_count; s++)
			if (emu_ovl_cfg_section_visible(&cfg, s))
				total += cfg.sections[s].item_count;
	opt_items = calloc(total + 4, sizeof(SettingItem)); // + "Show advanced options"
	rows = calloc(total + 1, sizeof(Row));
	row_adv = calloc(total + 1, sizeof(bool));
	snprintf(opt_sub, sizeof(opt_sub), "%s \xC2\xB7 %s", c->emu, I18N_text("Applies the next time a game starts"));
	// rows 0 and 1: ตัวจำลอง and the RetroArch note (only for a console RetroArch can run)
	int base = 2;
	opt_items[0] = (SettingItem)ITEM_CYCLE_INIT("Emulator", "Brick OS: fast start, Thai menu, game switcher · RetroArch: fine tuning, online play with other devices",
												EMU_LABELS, 2, NULL, emuGet, emuSet, NULL);
	opt_items[0].current_idx = emuGet();
	opt_items[0].header = opt_sub;
	opt_items[0].visible = c->has_ra;
	opt_items[1] = (SettingItem)ITEM_STATIC_INIT("Set in the game: MENU", "Press MENU in the game, then Quick Menu › Options / Shaders. Saves and the resume point are shared with Brick OS; its special keys and game switcher are not in RetroArch.", NULL);
	opt_items[1].visible = 0;
	if (!ok || !total) { // FBNeo before its first game: no schema yet
		opt_items[base] = (SettingItem)ITEM_STATIC_INIT("Can't be set yet", "Start one game of this console first", NULL);
		opt_items[base].get_display = NULL;
		if (!c->has_ra)
			opt_items[base].header = opt_sub;
		nopt = 1;
		emuShowRows(c->has_ra && emuGet());
		nopt = 0;
		memset(&opt_page, 0, sizeof(opt_page));
		opt_page.title = opt_title;
		opt_page.items = opt_items;
		opt_page.item_count = base + 1;
		opt_page.dynamic_start = -1;
		settings_menu_push(&opt_page);
		return;
	}
	// the groups as sections (DESIGN 7.1a): the advanced ones last, folded under "Show advanced options"
	for (int pass = 0; pass < 2; pass++)
	for (int s = 0; s < cfg.section_count; s++) {
		if (!emu_ovl_cfg_section_visible(&cfg, s) || coreoptAdvanced(cfg.sections[s].name) != pass)
			continue;
		bool first = true;
		for (int i = 0; i < cfg.sections[s].item_count; i++) {
			EmuOvlItem* item = &cfg.sections[s].items[i];
			Row* r = &rows[nopt];
			r->s = s, r->i = i;
			rowValues(r, item);
			SettingItem* it = &opt_items[base + nopt];
			char key[EMU_OVL_MAX_STR + 8];
			const char* name = trGet(item->key);
			snprintf(key, sizeof(key), "%s.desc", item->key);
			const char* desc = trGet(key);
			*it = (SettingItem)ITEM_CYCLE_INIT(name ? name : item->label, desc ? desc : item->description,
											   r->labels, r->n, NULL, NULL, NULL, NULL);
			it->user_data = r;
			it->on_clear = optClear;
			it->clear_label = "Restore default";
			for (int k = 0; k < r->n; k++) {
				if (r->values[k] == item->staged_value)
					it->current_idx = k;
				if (r->values[k] == item->default_value)
					it->def_idx = k + 1;
			}
			row_adv[nopt] = pass == 1;
			nadv += pass == 1;
			if (first) // the first row carries the subtitle line (and the section name when there are several)
				it->header = cfg.section_count > 1 ? cfg.sections[s].name : (nopt == 0 && !c->has_ra ? opt_sub : NULL);
			first = false;
			nopt++;
		}
	}
	int extra = 0;
	if (nadv) { // "Show advanced options" (DESIGN 7.1a), after the rows so optHide's rows stay 2 + r
		SettingItem* it = &opt_items[base + nopt];
		*it = (SettingItem)ITEM_BUTTON_INIT("Show advanced options",
											"GPU plugin settings, speed hacks and debugging. Usually not needed.", showAdv);
		it->header = "Advanced";
		it->chevron = 1;
		extra = 1;
	}
	emuShowRows(c->has_ra && emuGet());
	memset(&opt_page, 0, sizeof(opt_page));
	opt_page.title = opt_title;
	opt_page.items = opt_items;
	opt_page.item_count = base + nopt + extra;
	opt_page.dynamic_start = -1;
	opt_page.on_hide = optHide;
	opt_page.sections = 1;
	settings_menu_push(&opt_page);
}

static void listShow(SettingsPage* page) {
	(void)page;
	scanConsoles();
	for (int i = 0; i < nconsoles; i++) {
		SettingItem* it = &console_items[i];
		*it = (SettingItem)ITEM_BUTTON_INIT(consoles[i].name, "", openConsole);
		listValue(i);
		it->chevron = 1;
		it->user_data = (void*)(intptr_t)i;
		it->header = i == 0 ? "Consoles with games · A–Z" : NULL;
	}
	list_page.item_count = nconsoles;
}

SettingsPage* emu_page_create(void) {
	memset(&list_page, 0, sizeof(list_page));
	list_page.title = "Settings | Per-console settings";
	list_page.items = console_items;
	list_page.dynamic_start = -1;
	list_page.max_items = MAX_CONSOLES;
	list_page.on_show = listShow;
	scanConsoles();
	return &list_page;
}

const char* emu_count_text(void) { // "8 เครื่อง" on ในเกม's row
	snprintf(count_text, sizeof(count_text), I18N_text("%d consoles"), nconsoles);
	return count_text;
}
