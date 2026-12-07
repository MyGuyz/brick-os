#include "gameswitcher.h"
#include "api.h"
#include "config.h"
#include "defines.h"
#include "entry_names.h"
#include "gamelist.h"
#include "imgloader.h"
#include "gameinfo.h"
#include "gameinfo_text.h"
#include "home.h"
#include "homeart.h"
#include "home_bos.h"
#include "menutabs.h"
#include "infoband_layout.h"
#include "launcher.h"
#include "list_window.h"
#include "recents.h"
#include "types.h"
#include "ui_font.h"
#include "ui_buttonhintbar.h"
#include "ui_emptystate.h"
#include "ui_image.h"
#include "ui_menubar.h"
#include "image_load.h"
#include "image_probe.h"
#include "ui_message.h"
#include "ui_draw.h"
#include "ui_fade.h"
#include "utils.h"

#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define GS_SCRIM_ALPHA 230 // the switcher's hint bar: 90%

// Full screen's header (2026-10-12, as nx-mobile draws it: the title well over its console line): the game's name
// in white, the console and "i / n" under it in grey, smaller
#define GS_TITLE_SP 18
#define GS_SUBTITLE_SP 14 // two steps below the title (the rows' 18 / 16 / 14 scale)

// A resumable game's box art (no resume preview): fitted in this share of the screen width and 60% of its height
// (the retired "Game art width" setting's default).
#define GS_BOXART_WIDTH 0.45f

static int switcher_selected = 0;
static bool gs_from_game = false; // opened by a game's MENU hold (or MENU+SELECT): B goes back into it

// Brick OS: the Full screen layout is drawn as DESIGN.md 6.2 (the List layout stays upstream's)

// Filtered view of the recents list: gs_indices[i] holds the recents index of
// the i-th switcher entry. Identity mapping when the resumable-only setting is
// off, so behavior matches the unfiltered switcher exactly.
static int gs_indices[MAX_RECENTS];
static int gs_count = 0;

// The List (Layouts > Game Switcher layout: List): the switcher's games as a Directory of its own for gamelist.c's
// List, rebuilt with gs_indices; its serial apart from every Directory_new's (they count up from 1) and Home's List's
// (0x80000000 up), so the pill snaps when it opens or a game is removed
static Directory gs_dir;
static Array* gs_entries = NULL;
static unsigned gs_gen = 0;
static bool gs_shown = false;
static void gs_listBuild(void);

// Clobbers the shared `resume` global while probing each recent; safe because
// GameSwitcher_render re-runs readyResume for the selected entry on every
// dirty frame, and the A-press handler reads `resume` only after a render
// has refreshed it for the current selection.
static void gs_rebuildIndices(void) {
	gs_count = 0;
	bool resumable_only = CFG_getGameSwitcherResumableOnly();
	for (int i = 0; i < Recents_count() && gs_count < MAX_RECENTS; i++) {
		if (resumable_only) {
			Entry* entry = Recents_entryFromRecent(Recents_at(i));
			if (!entry)
				continue; // emulator no longer available
			readyResume(entry);
			Entry_free(entry);
			if (!resume.can_resume)
				continue;
		}
		gs_indices[gs_count++] = i;
	}
	if (gs_count == 0)
		readyResume(NULL); // leave a known-false resume state, not the last probe's
	gs_listBuild();
}

// One row per switcher game, in its order: the recent's entry (its alias as the name), or for a game whose emulator
// is gone its path alone, so the row still shows (A then does nothing, as on Full screen)
static void gs_listBuild(void) {
	if (!gs_entries)
		gs_entries = Array_new();
	if (!gs_entries)
		return;
	for (int i = 0; i < gs_entries->count; i++)
		Entry_free(gs_entries->items[i]);
	gs_entries->count = 0;
	for (int i = 0; i < gs_count; i++) {
		Recent* recent = Recents_at(gs_indices[i]);
		Entry* entry = Recents_entryFromRecent(recent);
		if (!entry && recent) {
			char sd_path[MAX_PATH];
			snprintf(sd_path, sizeof(sd_path), "%s%s", SDCARD_PATH, recent->path);
			entry = recent->alias ? Entry_newNamed(sd_path, ENTRY_ROM, recent->alias) : Entry_new(sd_path, ENTRY_ROM);
		}
		EntryArray_push(gs_entries, entry);
	}
	// Games of one name from different consoles (Tetris on NES and Game Boy) read as a game list's do: the name, then
	// its core's tag dimmed after it ("Tetris (GB)"); two of one name and tag, the file's name instead
	EntryNames_labelSwitcher(gs_entries);
	gs_dir.path = (char*)"Recent";
	gs_dir.name = (char*)"Recent";
	gs_dir.entries = gs_entries;
	gs_dir.serial = 0x40000000u | (++gs_gen & 0x3FFFFFFFu);
	gs_dir.selected = switcher_selected;
	gs_dir.start = 0;
	gs_dir.end = 0; // windowed on the List's row count when it is first shown (gs_listWindow)
}

void GameSwitcher_setShown(bool shown) {
	gs_shown = shown;
}

// rounded corners mutate the cached surface, so apply them once per cache fill
// (the render runs every dirty frame — battery ticks included)

void GameSwitcher_init(void) {
	switcher_selected = 0;
	gs_rebuildIndices();
}

int GameSwitcher_shouldStartInSwitcher(void) {
	if (exists(GAME_SWITCHER_PERSIST_PATH)) {
		// consider this "consumed", dont bring up the switcher next time we
		// regularly exit a game. Brick OS: only a game that asked for the switcher (MENU held, MENU+SELECT: it writes
		// its own path) makes B resume it; the "unused" a switcher launch leaves would loop B back into the game.
		char what[16] = "";
		getFile(GAME_SWITCHER_PERSIST_PATH, what, sizeof(what));
		unlink(GAME_SWITCHER_PERSIST_PATH);
		gs_from_game = strncmp(what, "unused", 6) != 0;
		return 1;
	}
	return 0;
}

void GameSwitcher_resetSelection(void) {
	switcher_selected = 0;
	gs_rebuildIndices();
}

GameSwitcherResult GameSwitcher_handleInput(unsigned long now) {
	GameSwitcherResult result = {0};
	result.screen = SCREEN_GAMESWITCHER;
	result.gsanimdir = ANIM_NONE;

	if (gs_from_game && gs_count > 0 && PAD_justPressed(BTN_B)) {
		switcher_selected = 0; // the game it came from: resume it, as A on it would
		Entry* e = Recents_entryFromRecent(Recents_at(gs_indices[0]));
		gs_from_game = false;
		if (e) {
			readyResume(e);
			result.startgame = true;
			resume.should_resume = resume.can_resume;
			MenuTabs_markHomeLaunch(); // quitting it lands on Home
			Entry_open(e);
			result.dirty = true;
			Entry_free(e);
			return result;
		}
	}
	if (PAD_justPressed(BTN_B) || PAD_tappedSelect(now)) {
		gs_from_game = false;
		result.screen = SCREEN_GAMELIST;
		switcher_selected = 0;
		result.dirty = true;
		result.folderbgchanged = true;
	} else if (gs_count > 0 && PAD_justReleased(BTN_A)) {
		Entry* selectedEntry =
			Recents_entryFromRecent(Recents_at(gs_indices[switcher_selected]));
		// NULL when the recent's emulator is no longer available
		if (selectedEntry) {
			result.startgame = true;
			resume.should_resume = resume.can_resume;
			MenuTabs_markHomeLaunch(); // quitting it lands on Home
			Entry_open(selectedEntry);
			result.dirty = true;
			Entry_free(selectedEntry);
		}
	} else if (gs_count > 0 && PAD_justReleased(BTN_X)) {
		Recents_removeAt(gs_indices[switcher_selected]);
		Home_reset(); // Continue may have been the removed game
		gs_rebuildIndices();
		if (switcher_selected >= gs_count)
			switcher_selected = gs_count - 1;
		if (switcher_selected < 0)
			switcher_selected = 0;
		gs_dir.selected = switcher_selected;
		result.dirty = true;
	} else if (gs_count > 0 && PAD_justPressed(BTN_RIGHT)) {
		switcher_selected++;
		if (switcher_selected >= gs_count)
			switcher_selected = 0; // wrap
		result.dirty = true;
		result.gsanimdir = SLIDE_LEFT;
	} else if (gs_count > 0 && PAD_justPressed(BTN_LEFT)) {
		switcher_selected--;
		if (switcher_selected < 0)
			switcher_selected = gs_count - 1; // wrap
		result.dirty = true;
		result.gsanimdir = SLIDE_RIGHT;
	}

	return result;
}

static bool held_frame = false;
void GameSwitcher_setHeldFrame(bool held) {
	held_frame = held;
}

static void gs_renderBos(void);
void GameSwitcher_render(int lastScreen, SDL_Surface* blackBG, int gsanimdir, int status_w) {
	(void)lastScreen, (void)blackBG, (void)gsanimdir, (void)status_w;
	GFX_clearLayers(LAYER_ALL);
	gs_renderBos(); // the main loop's flip shows it (only the rows that changed go up)
	held_frame = false;
}

static void gs_card(int i, BosSwitchCard* c) {
	memset(c, 0, sizeof(*c));
	Recent* recent = Recents_at(gs_indices[i]);
	if (!recent)
		return;
	snprintf(c->path, sizeof(c->path), "%s%s", SDCARD_PATH, recent->path);
	if (recent->alias)
		snprintf(c->name, sizeof(c->name), "%s", recent->alias);
	else {
		char name[MAX_PATH];
		getDisplayName(c->path, name);
		snprintf(c->name, sizeof(c->name), "%s", name);
	}
	Entry* e = Recents_entryFromRecent(recent);
	if (e) {
		ResumeState r;
		readyResumeInto(e, &r);
		if (r.can_resume && r.has_preview)
			snprintf(c->preview, sizeof(c->preview), "%s", r.preview_path);
		Entry_free(e);
	}
	GameInfo gi;
	if (GameInfo_get(c->path, &gi) && gi.has_time)
		c->seconds = gi.seconds;
}

static void gs_renderBos(void) {
	static BosSwitchCard cards[5];
	static const BosSwitchCard* shown[5];
	static int k_sel = -1, k_count = -1, k_idx = -1;
	static time_t saved;
	if (gs_count <= 0) {
		const BosSwitchCard* none[5] = {0};
		k_sel = -1;
		BosSwitcher_render(screen, none, 0, 0, false, 0, gs_from_game);
		return;
	}
	// The cards and the resume state are read again when the selection changes, and on a settled frame; the frames
	// of the row's glide (BosSwitcher_animating) reuse them (reading them is several ms).
	if (switcher_selected == k_sel && gs_count == k_count && gs_indices[switcher_selected] == k_idx &&
		BosSwitcher_animating()) {
		BosSwitcher_render(screen, shown, switcher_selected, gs_count, gs_from_game && switcher_selected == 0, saved,
						   gs_from_game);
		return;
	}
	k_sel = switcher_selected, k_count = gs_count, k_idx = gs_indices[switcher_selected];
	for (int o = 0; o < 5; o++)
		shown[o] = NULL;
	// sel-2 .. sel+2, wrapping round when there are enough games that no card shows twice
	for (int o = -2; o <= 2; o++) {
		int i = switcher_selected + o;
		if (gs_count >= 5)
			i = (i % gs_count + gs_count) % gs_count;
		else if (gs_count >= 3 && (o == -1 || o == 1))
			i = (i + gs_count) % gs_count;
		if (i < 0 || i >= gs_count || (gs_count <= 3 && (o == -2 || o == 2)))
			continue;
		gs_card(i, &cards[o + 2]);
		shown[o + 2] = &cards[o + 2];
	}
	Entry* e = Recents_entryFromRecent(Recents_at(gs_indices[switcher_selected]));
	readyResume(e); // A reads it
	Entry_free(e);
	saved = 0;
	struct stat st;
	if (resume.can_resume && stat(resume.slot_path, &st) == 0)
		saved = st.st_mtime;
	BosSwitcher_render(screen, shown, switcher_selected, gs_count, gs_from_game && switcher_selected == 0, saved,
					   gs_from_game);
}
