// Game list screen: the ROM/console browser that nextui.c boots into.
// Input handling, background/thumbnail resolution and rendering for this
// screen live here; nextui.c only dispatches to it. (split from nextui.c)

#include "gamelist.h"
#include "homeart.h"

#include "api.h"
#include "config.h"
#include "defines.h"
#include "display_helper.h"
#include "shortcuts.h"
#include "ui_buttonhintbar.h"
#include "ui_draw.h"
#include "ui_fade.h"
#include "ui_font.h"
#include "ui_confirmdialog.h"
#include "ui_loadingoverlay.h"
#include "ui_menubar.h"
#include "ui_message.h"
#include "ui_contextmenu.h"
#include "ui_contextmenu_add.h"
#include "ui_keyboard.h"
#include "ui_accent.h"
#include "ui_list.h"
#include "ui_listdialog.h"
#include "ui_pindialog.h"
#include "ui_text_sizes.h"
#include "utils.h"
#include "wifi.h"

#include "collcount.h"
#include "collname.h"
#include "romkey.h"
#include "line_rewrite.h"
#include "content.h"
#include "gameswitcher.h"
#include "imgloader.h"
#include "artbg.h"
#include "gameinfo.h"
#include "gameinfo_text.h"
#include "gamelist_text.h"
#include "home.h"
#include "home_bos.h"
#include "infoband_layout.h"
#include "launcher.h"
#include "list_window.h"
#include "menuart.h"
#include "controller_art_model.h"
#include "menulogo.h"
#include "menutabs.h"
#include "tabbg_model.h"
#include "recents.h"
#include "types.h"
#include "i18n.h"

#include <dirent.h>
#include <msettings.h>
#include <libgen.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static bool gl_simple_mode = false;

static ScrollTextState list_scroll = {0};

#define LIST_ART_AHEAD 2	 // neighbours each way whose controller art is decoded ahead
#define LIST_ART_UPLOAD_MS 6 // the slot a pad's texture upload needs, at least
#define LIST_INFO_AHEAD 2	 // neighbours each way whose play time and achievements are looked up ahead
#define LIST_PIC_AHEAD 1	 // neighbours each way whose List picture is decoded ahead (the thumbnail cache keeps 8)
static char folderBgPath[1024] = {0};
// last background type loaded; file-scope so it can be reset alongside
// folderBgPath when another screen clears the shared background surface
static int bgLastType = -1;
static bool bgResolveValid = false;

// The List's art for its selected game (ROM_findListArt's 2-6 stats), kept while the row, the list and the List art
// setting stay; bumped where a game's art changes on the card (a fetch, a delete, a rename, Refresh Roms).
static unsigned list_art_epoch = 0;

static void listArtForget(void) {
	list_art_epoch++;
}

void GameList_invalidateBackground(void) {
	// force resolveAndLoadBackground to reload next render — call this whenever
	// something else (eg. Search) clears the shared folder background, otherwise
	// the change-detection cache thinks it's still loaded and skips the reload
	folderBgPath[0] = '\0';
	bgLastType = -1;
	bgResolveValid = false;
}

void GameList_init(bool simple_mode) {
	gl_simple_mode = simple_mode;
}

static Directory* shownList(void);
static bool atRoot(void);

///////////////////////////////////////
// Context-menu actions (dispatched from nextui.c by the item id built above)

// Rebuild the directory at stack index `idx` from its path, clamping selection
// and the visible window. Used to refresh the list after a mutating action.
static void reloadDirectoryAt(int idx, int keep_selected) {
	if (idx < 0 || idx >= stack->count)
		return;
	Directory* old = stack->items[idx];
	char path[MAX_PATH];
	strncpy(path, old->path, sizeof(path) - 1);
	path[sizeof(path) - 1] = '\0';

	Directory* fresh = Directory_new(path, 0);
	fresh->selected = ListWindow_reload(fresh->entries->count, GameList_rowCountAt(idx == 0), keep_selected,
										&fresh->start, &fresh->end);
	// the same path keeps its name: a hidden tab's list pushed over a tab is named for the tab (pushTabOverTab)
	char* name = fresh->name;
	fresh->name = old->name;
	old->name = name;

	Directory_free(old);
	stack->items[idx] = fresh;
	if (idx == stack->count - 1)
		top = fresh;
}

// A "folder game" is an ENTRY_DIR under Roms containing a folder-named .cue
// or .m3u (multi-disc game); opening it auto-launches disc 1, so the context
// menu treats it like a ROM. Fills game_file_out (>= MAX_PATH) with the
// resolved cue/m3u — the entry's effective ROM file for all actions.
static bool entryFolderGame(Entry* entry, char* game_file_out) {
	if (!entry || entry->type != ENTRY_DIR)
		return false;
	if (!prefixMatch(ROMS_PATH, entry->path))
		return false;
	// a console dir is a library, never a game — even if it happens to
	// contain a playlist named after itself
	if (isConsoleDir(entry->path))
		return false;
	return dirGameFile(entry->path, game_file_out) != 0;
}

static const char* ART_FETCH_EXCLUDED_TAGS[] = {"PORTS", "CUSTOM", NULL};

static bool artFetchTagExcluded(const char* tag) {
	for (int i = 0; ART_FETCH_EXCLUDED_TAGS[i]; i++)
		if (strcasecmp(tag, ART_FETCH_EXCLUDED_TAGS[i]) == 0)
			return true;
	return false;
}

// Resolve art-fetch details for `entry`. rom_to_hash/out_png/tag are MAX_PATH
// buffers. Returns true iff eligible: a ROM or folder-game whose console tag is
// not excluded. out_png follows nxredux art conventions:
//   flat rom:    <console>/.media/<rom-basename>.png
//   folder game: <console>/.media/<game-folder-name>.png
static bool entryArtInfo(Entry* entry, char* rom_to_hash, char* out_png, char* tag) {
	if (!entry)
		return false;

	char game_file[MAX_PATH];
	bool folder = false;
	if (entry->type == ENTRY_ROM) {
		snprintf(rom_to_hash, MAX_PATH, "%s", entry->path);
	} else if (entryFolderGame(entry, game_file)) {
		folder = true;
		snprintf(rom_to_hash, MAX_PATH, "%s", game_file);
	} else {
		return false;
	}

	getEmuName(entry->path, tag); // Roms/<Console (TAG)>/... -> "TAG" (or folder name)
	if (tag[0] == '\0' || artFetchTagExcluded(tag))
		return false;

	// out_png follows GameList_render's thumbnail-path derivation exactly (see
	// ROM_mediaArtPath) for BOTH flat and folder entries, so the fetched art lands
	// where the list looks for it.
	ROM_mediaArtPath(entry->path, out_png, MAX_PATH);
	return true;
}

// A game has art: its screenshot (scraped, or the root .media picture a Port ships) or its box art; a .p8.png cart's
// own picture does not count.
static bool entryHasArt(const char* path) {
	return ROM_hasRealArt(path);
}

// True when `path` is the folder-named .cue/.m3u of its parent dir (GameListText_folderGameParent) — the file
// that makes the parent a folder game. Fills parent_out (>= MAX_PATH) with the parent dir path.
static bool isFolderGameFile(const char* path, char* parent_out) {
	return GameListText_folderGameParent(path, ROMS_PATH, parent_out, MAX_PATH);
}

// Depth-first recursive delete. Symlink-safe: lstat, so symlinks are
// unlinked without ever being followed; files unlink, dirs rmdir last.
static void removeRecursive(const char* path) {
	struct stat st;
	if (lstat(path, &st) != 0)
		return;
	if (!S_ISDIR(st.st_mode)) {
		unlink(path);
		return;
	}
	DIR* dh = opendir(path);
	if (dh) {
		struct dirent* dp;
		while ((dp = readdir(dh)) != NULL) {
			if (dp->d_name[0] == '.' && (dp->d_name[1] == '\0' ||
										 (dp->d_name[1] == '.' && dp->d_name[2] == '\0')))
				continue; // "." / ".."
			char child[MAX_PATH];
			snprintf(child, sizeof(child), "%s/%s", path, dp->d_name);
			removeRecursive(child);
		}
		closedir(dh);
	}
	rmdir(path);
}

// Line rewrite shared by the collection and map.txt edits below. The whole
// file is read (no line-length limit), filtered in memory (LineRewrite_filter)
// and replaced with writeFileAtomic (tmp + fsync + rename), so a full card or a
// power cut never leaves it empty or cut short, and the original stays on any
// failure. A missing file reads as empty. Returns 1 if the file was rewritten,
// 0 if nothing changed, -1 on a read or write error.
static int rewriteMatchingLines(const char* path, const char* key, bool map_key, const char* replacement, bool append_if_absent) {
	char* data = NULL;
	size_t data_len = 0;
	FILE* in = fopen(path, "rb");
	if (in) {
		size_t cap = 0;
		char chunk[4096];
		size_t n;
		while ((n = fread(chunk, 1, sizeof(chunk), in)) > 0) {
			if (data_len + n > cap) {
				size_t ncap = cap ? cap * 2 : 8192;
				char* grown = realloc(data, ncap);
				if (!grown) {
					free(data);
					fclose(in);
					return -1;
				}
				data = grown;
				cap = ncap;
			}
			memcpy(data + data_len, chunk, n);
			data_len += n;
		}
		bool read_failed = ferror(in) != 0;
		fclose(in);
		if (read_failed) {
			free(data);
			return -1;
		}
	} else if (!append_if_absent)
		return 0; // nothing to prune

	size_t out_len = 0;
	bool changed = false;
	char* out = LineRewrite_filter(data ? data : "", data_len, key, map_key, replacement, append_if_absent, &out_len, &changed);
	free(data);
	if (!out)
		return -1;
	int r = 0;
	if (changed) {
		r = writeFileAtomic(path, out, out_len) ? 1 : -1;
		if (r < 0)
			LOG_error("rewrite %s failed, original kept\n", path);
	}
	free(out);
	return r;
}

// Prune one line across every Collections/*.txt. Lines that exactly match
// old_rel (an SD-relative path in the on-disk format addRomToCollectionFile
// writes: leading '/', no SDCARD_PATH prefix) are dropped. Only files that
// actually change are rewritten, atomically (rewriteMatchingLines). Used on
// delete — a missing path would make the game silently drop out
// (getCollection filters missing paths).
static void removeCollectionLines(const char* old_rel) {
	DIR* d = opendir(COLLECTIONS_PATH);
	if (!d)
		return;
	struct dirent* dp;
	while ((dp = readdir(d)) != NULL) {
		if (!suffixMatch(".txt", dp->d_name))
			continue;
		char coll_path[MAX_PATH];
		snprintf(coll_path, sizeof(coll_path), "%s/%s", COLLECTIONS_PATH, dp->d_name);
		if (rewriteMatchingLines(coll_path, old_rel, false, NULL, false) == 1)
			CollCount_invalidate(coll_path); // its count and cached stamps are stale
	}
	closedir(d);
}

// Upsert a display alias into a map.txt: rewrite `key`'s value to `value`, or
// append the pair if absent. Atomic (rewriteMatchingLines). Used when renaming
// an aliased entry — the alias IS the shown name, so we edit it instead of the
// file. Returns false when the map could not be written (unwritable dir, full
// card); the old map.txt is then left as it was.
static bool setMapAlias(const char* map_path, const char* key, const char* value) {
	size_t len = strlen(key) + strlen(value) + 3;
	char* pair = malloc(len);
	if (!pair)
		return false;
	snprintf(pair, len, "%s\t%s\n", key, value);
	int r = rewriteMatchingLines(map_path, key, true, pair, true);
	free(pair);
	return r == 1;
}

// Remove a basename-keyed alias line from a map.txt (key<TAB>alias). Used on
// delete so a later file that reuses the name doesn't inherit the dead entry's
// alias. No-op if the file or the key is absent.
static void dropMapKey(const char* map_path, const char* key) {
	rewriteMatchingLines(map_path, key, true, NULL, false);
}

// Full-screen blocking confirm dialog. Returns true on A, false on B.
static bool confirmModal(const char* title, const char* subtitle) {
	return UI_confirmModal(screen, title, subtitle, NULL, true, false);
}

// Simple mode: launching Settings requires the parent PIN (when one is set).
// Re-prompts on a wrong PIN, B cancels. Returns true when launch may proceed.
static bool settingsPinAllows(Entry* entry) {
	if (!gl_simple_mode || !entry || entry->type != ENTRY_PAK)
		return true;

	char settings_path[MAX_PATH];
	snprintf(settings_path, sizeof(settings_path), "%s/Tools/Settings.pak", PAKS_PATH); // as getSimpleTools lists it
	if (!exists(settings_path))
		snprintf(settings_path, sizeof(settings_path), "%s/Settings.pak", TOOLS_PATH);
	if (!exactMatch(entry->path, settings_path))
		return true;

	char pin[PINDIALOG_PIN_LEN + 1];
	if (!SimpleMode_readPin(pin))
		return true; // legacy flag file without a PIN: ungated

	bool allowed = false;
	const char* error = NULL;
	GFX_clearLayers(LAYER_ALL);
	while (!allowed) {
		char entered[PINDIALOG_PIN_LEN + 1];
		bool confirmed = UI_pinModal(screen, "Enter Settings PIN", error, entered, NULL, false, false);
		if (!confirmed)
			break;
		if (strcmp(entered, pin) == 0)
			allowed = true;
		else
			error = "Wrong PIN. Try again."; // re-init also resets digits to 0
	}
	GFX_clearLayers(LAYER_ALL);
	return allowed;
}

bool GameList_settingsPinAllows(Entry* entry) {
	return settingsPinAllows(entry);
}

typedef struct {
	int chosen;
} PickCollectionCtx;

static void pickCollectionModal_render(SDL_Surface* screen, void* vctx) {
	(void)vctx;
	ListDialog_render(screen);
}

static int pickCollectionModal_handle(void* vctx) {
	PickCollectionCtx* ctx = vctx;
	ListDialogResult r = ListDialog_handleInput();
	if (r.action == LISTDIALOG_SELECTED) {
		ctx->chosen = r.index;
		return 1;
	}
	if (r.action == LISTDIALOG_CANCEL)
		return 0;
	// a fresh press, or a held UP/DOWN's repeat, may have moved the selection
	return PAD_anyJustPressed() || PAD_justRepeated(BTN_UP) || PAD_justRepeated(BTN_DOWN) ? UI_MODAL_DIRTY
																						  : UI_MODAL_CONTINUE;
}

// Copy a name into a dialog row, cut short on a UTF-8 character boundary (never half a character), terminated.
static void copyRowText(char* dst, size_t size, const char* src) {
	GameListText_copyRow(dst, size, src);
}

// Full-screen blocking collection picker. Returns the chosen collection index
// (0..count-1), COLLECTION_PICK_NEW for "New Collection…", or -1 on cancel.
#define COLLECTION_PICK_NEW (-2)
static int pickCollectionModal(Array* collections) {
	// every collection, then "New Collection..." (on the heap: the dialog takes any number of rows)
	int n = collections->count;
	ListDialogItem* items = calloc((size_t)n + 1, sizeof(ListDialogItem));
	if (!items)
		return -1;
	for (int i = 0; i < n; i++) {
		Entry* c = collections->items[i];
		copyRowText(items[i].text, LISTDIALOG_MAX_TEXT, c->name);
		items[i].prepend_icons[0] = -1;
		items[i].append_icons[0] = -1;
	}
	copyRowText(items[n].text, LISTDIALOG_MAX_TEXT, "New Collection...");
	items[n].prepend_icons[0] = -1;
	items[n].append_icons[0] = -1;
	int count = n + 1;

	ListDialog_init("Add to collection");
	ListDialog_setItems(items, count);
	free(items); // the dialog keeps its own copy

	PickCollectionCtx ctx = {.chosen = -1};
	UI_ModalOpts opts = {
		.screen = screen,
		.render = pickCollectionModal_render,
		.handle = pickCollectionModal_handle,
		.ctx = &ctx,
		.quit_flag = NULL,
		.timeout_ms = 0,
		.clear_layers = true,
		.reset_pad = false,
	};
	UI_modalLoop(&opts);
	ListDialog_quit();

	if (ctx.chosen < 0)
		return -1;
	if (ctx.chosen == n)
		return COLLECTION_PICK_NEW;
	return ctx.chosen;
}

// Append the ROM's SD-relative path to a collection .txt (deduped).
// rom_path is a file path: for folder games the caller passes the resolved
// folder-named cue/m3u (getCollection types every non-.pak line ENTRY_ROM,
// so a bare folder line would produce a broken entry).
static void addRomToCollectionFile(const char* collection_path, const char* rom_path) {
	if (!prefixMatch(SDCARD_PATH, rom_path))
		return;
	const char* rel = rom_path + strlen(SDCARD_PATH);

	FILE* f = fopen(collection_path, "r");
	if (f) {
		char line[MAX_PATH];
		while (fgets(line, sizeof(line), f) != NULL) {
			normalizeNewline(line);
			trimTrailingNewlines(line);
			if (exactMatch(line, rel)) {
				fclose(f);
				return; // already present
			}
		}
		fclose(f);
	}

	FILE* out = fopen(collection_path, "a");
	if (out) {
		fprintf(out, "%s\n", rel);
		fclose(out);
	}
}

// Returns true when the display name was renamed, so the caller knows to
// refresh other views (eg. a pinned copy at root).
//
// A rename NEVER touches the ROM file: it edits the map.txt display alias
// (created on first rename; keyed by filename, not path — see content.c
// Directory_index). Filenames stay stable, so nothing keyed by them — saves,
// states, art, cheat lookups (ma_cheats.c), play-time records, collection
// paths, netplay peer matching — can be broken or orphaned by a rename.
// Arcade cores REQUIRE this (the zip filename is the romset id the core
// loads by); every other core just shares the same behavior.
//
// The alias goes where the game's console list reads it (RomKey_aliasSource): <rom dir>/map.txt keyed by the file
// name, or for a folder game (its row, or its cue/m3u from a collection, Search or Recents) the console folder's
// map.txt keyed by the folder name. Collections name their games from that same map.txt, so nothing else is written.
static bool doRename(Entry* entry, int sel) {
	char prompt[MAX_PATH];
	snprintf(prompt, sizeof(prompt), "Rename: %s", entry->name);
	// start from the name the row shows (e.g. "Alien vs. Predator (Japan)"
	// for an arcade clone), so a small edit doesn't mean retyping it all
	const char* current = entry->unique ? entry->unique : entry->name;
	char* newname = UIKeyboard_openWith(prompt, current, 0);
	requestBackgroundReupload(); // keyboard cleared the layers, same row stays
	// confirming the untouched name is a cancel: writing it as an alias would
	// pin today's label into map.txt for nothing
	if (!newname || strlen(newname) == 0 || exactMatch(newname, current)) {
		free(newname);
		return false;
	}
	// aliases feed cheat-file paths ('/' would escape the Cheats dir) and a
	// leading '.' would hide() the entry from every list
	if (strchr(newname, '/') || newname[0] == '.') {
		free(newname);
		return false;
	}

	char game_file[MAX_PATH];
	bool folder_game = entryFolderGame(entry, game_file);
	char alias_dir[MAX_PATH], alias_key[MAX_PATH], home_map[MAX_PATH];
	RomKey_aliasSource(entry->path, ROMS_PATH, alias_dir, sizeof(alias_dir), alias_key, sizeof(alias_key));
	snprintf(home_map, sizeof(home_map), "%s/map.txt", alias_dir);
	if (!setMapAlias(home_map, alias_key, newname)) {
		// full or read-only card: map.txt is untouched, so the old name stays
		free(newname);
		return false;
	}

	// Older builds also wrote the name to Collections/map.txt, keyed by the bare file name (the folder game's cue/m3u):
	// collections still honour such an entry when the console map.txt has none, so it goes, or it could outlive
	// a later rename. Its other keys (a collection's own "<name>.txt") are untouched.
	char coll_map[MAX_PATH];
	snprintf(coll_map, sizeof(coll_map), "%s/map.txt", COLLECTIONS_PATH);
	const char* legacy_file = folder_game ? game_file : entry->path;
	const char* lslash = strrchr(legacy_file, '/');
	dropMapKey(coll_map, lslash ? lslash + 1 : legacy_file);
	Content_sourcesChanged(); // map.txt is a fingerprint source: Search's index must be checked again

	// Recently Played and the game switcher render an alias snapshot taken at
	// launch (recent.txt: path<TAB>alias); re-point it so the new name shows
	// there before the game's next launch. The stored path is the launched
	// file — the resolved cue/m3u for a folder game, redirected to a sibling
	// .m3u when one exists (see openRom's recent_path).
	char launched[MAX_PATH];
	strncpy(launched, folder_game ? game_file : entry->path, sizeof(launched) - 1);
	launched[sizeof(launched) - 1] = '\0';
	char m3u_path[MAX_PATH];
	if (hasM3u(launched, m3u_path)) {
		strncpy(launched, m3u_path, sizeof(launched) - 1);
		launched[sizeof(launched) - 1] = '\0';
	}
	if (prefixMatch(SDCARD_PATH, launched))
		Recents_updateAlias(launched + strlen(SDCARD_PATH), newname);

	// the root (Home's pins) is the caller's MenuTabs_reload: rebuilding it here too would list it twice
	if (stack->count > 1)
		reloadDirectoryAt(stack->count - 1, sel);
	listArtForget();
	free(newname);
	return true;
}

///////////////////////////////////////
// Collections: Rename and Delete (spec 2026-10-01-menu-sp7-page-titles-design.md, "Collections")

// A row of the Collections list: a Collections/<name>.txt on the Collections tab, or in its list pushed over a tab
// while the tab is hidden. Simple mode never renames or deletes one (kids can't remove the curated collections), so
// its menu items, hint and actions all key off this.
static bool isCollectionRow(Entry* entry) {
	size_t n = strlen(COLLECTIONS_PATH);
	return !gl_simple_mode && entry && GameList_lookTab() == MENU_TAB_COLLECTIONS && exactMatch(top->path, COLLECTIONS_PATH) && entry->type == ENTRY_DIR &&
		   suffixMatch(".txt", entry->path) && strncmp(entry->path, COLLECTIONS_PATH, n) == 0 &&
		   entry->path[n] == '/' && !strchr(entry->path + n + 1, '/');
}

// A collection's name: its file name without ".txt".
static void collectionStem(const char* path, char* out /* MAX_PATH */) {
	GameListText_collectionStem(path, out, MAX_PATH);
}

// A one-button notice (A or B closes it).
static void collectionNotice(const char* title, const char* subtitle) {
	UI_confirmModalHints(screen, title, subtitle, (char*[]){"A", "OK", NULL}, NULL, true, false);
}

// Move the file. A case-only change goes old -> <new>.txt.part -> <new>.txt: on case-insensitive storage (the FAT
// card) a direct rename to the same name may do nothing. getCollections finishes a .part left by a cut-short rename.
static bool moveCollectionFile(const char* old_path, const char* new_path, bool case_only) {
	if (!case_only) {
		if (exists((char*)new_path))
			return false; // a file the list doesn't show (the validator saw only the listed names)
		return rename(old_path, new_path) == 0;
	}
	char part_path[MAX_PATH];
	snprintf(part_path, sizeof(part_path), "%s.part", new_path);
	if (exists(part_path) || rename(old_path, part_path) != 0)
		return false;
	if (rename(part_path, new_path) != 0) {
		rename(part_path, old_path); // put it back; else the next listing finishes it
		return false;
	}
	return true;
}

// The row of `list` showing `path` (after a reload), or -1.
static int rowFor(Directory* list, const char* path) {
	for (int i = 0; i < list->entries->count; i++)
		if (exactMatch(((Entry*)list->entries->items[i])->path, path))
			return i;
	return -1;
}

// After a collection changed: the tabs (MenuTabs_reload), and the Collections list when it is pushed over a tab
// (the hidden tab's), keeping its row `sel`. Returns the Collections list.
static Directory* reloadCollections(int root_sel, int sel) {
	MenuTabs_reload(root_sel, MENU_RELOAD_PINS | MENU_RELOAD_COLLECTIONS);
	if (stack->count > 1)
		reloadDirectoryAt(stack->count - 1, sel);
	return stack->items[stack->count - 1];
}

// Every collection's name, for CollName_validate: names[i] points into stems. Returns the count (0 when memory ran
// out); the caller frees stems and names.
static int collectionNames(char (**stems_out)[MAX_PATH], const char*** names_out) {
	Array* colls = getCollections();
	int n = colls->count;
	char (*stems)[MAX_PATH] = n ? malloc((size_t)n * MAX_PATH) : NULL;
	const char** names = n ? malloc((size_t)n * sizeof(char*)) : NULL;
	if (n && (!stems || !names))
		n = 0;
	for (int i = 0; i < n; i++) {
		collectionStem(((Entry*)colls->items[i])->path, stems[i]);
		names[i] = stems[i];
	}
	EntryArray_free(colls);
	*stems_out = stems;
	*names_out = names;
	return n;
}

// Rename: the keyboard prefilled with the name; a rejected name says why and reopens the keyboard with it. The
// games and their order stay (the file is moved, not rewritten). Returns true when the collection was renamed.
static bool doRenameCollection(Entry* entry, int root_sel) {
	int sel = top->selected;
	char old_path[MAX_PATH], old_stem[MAX_PATH];
	snprintf(old_path, sizeof(old_path), "%s", entry->path);
	collectionStem(old_path, old_stem);

	char (*stems)[MAX_PATH];
	const char** names;
	int n = collectionNames(&stems, &names);

	char* attempt = strdup(old_stem);
	char* newname = NULL;
	CollNameResult r = COLLNAME_SAME;
	while (attempt) {
		newname = UIKeyboard_openWith("Rename collection", attempt, 0);
		requestBackgroundReupload(); // the keyboard cleared the layers
		free(attempt);
		attempt = NULL;
		if (!newname) // B, or an emptied line
			break;
		r = CollName_validate(old_stem, newname, names, n);
		if (r == COLLNAME_OK || r == COLLNAME_SAME)
			break;
		collectionNotice("Can't use that name", CollName_reason(r));
		attempt = newname; // back to the keyboard with what was typed
		newname = NULL;
	}
	free(stems);
	free(names);
	if (!newname || r != COLLNAME_OK) {
		free(newname);
		return false;
	}

	char new_path[MAX_PATH];
	snprintf(new_path, sizeof(new_path), "%s/%s.txt", COLLECTIONS_PATH, newname);
	if (!moveCollectionFile(old_path, new_path, CollName_isCaseOnly(old_stem, newname))) {
		LOG_warn("Collections: rename %s -> %s failed\n", old_path, new_path);
		collectionNotice("Couldn't rename the collection", newname);
		free(newname);
		return false;
	}

	// The old name's alias in Collections/map.txt would hide the new name (an alias is the shown name): drop it.
	char coll_map[MAX_PATH];
	snprintf(coll_map, sizeof(coll_map), "%s/map.txt", COLLECTIONS_PATH);
	dropMapKey(coll_map, strrchr(old_path, '/') + 1);
	// a pin of the collection follows it, in its place
	char new_name[MAX_PATH];
	getDisplayName(new_path, new_name);
	Shortcuts_replacePath(old_path + strlen(SDCARD_PATH), new_path + strlen(SDCARD_PATH), new_name);
	CollCount_invalidate(old_path);
	CollCount_invalidate(new_path);

	// the highlight follows the renamed row (the list is sorted by name, so it can move)
	Directory* list = reloadCollections(root_sel, sel);
	int row = rowFor(list, new_path);
	if (row >= 0 && row != list->selected) { // windowed as reloadDirectoryAt
		list->selected = row;
		ListWindow_reveal(list->entries->count, GameList_rowCountAt(stack->count == 1), row, &list->start,
						  &list->end);
	}
	free(newname);
	return true;
}

// Delete: only Collections/<name>.txt goes (the games stay), with its alias, pins and count. The highlight lands on
// the next row (the same index), else the previous one; deleting the last collection drops the tab.
static void doDeleteCollection(Entry* entry, int root_sel) {
	int sel = top->selected;
	char title[MAX_PATH + 16];
	snprintf(title, sizeof(title), I18N_text("Delete '%s'?"), entry->name);
	if (!UI_confirmModalHints(screen, title, "The games stay in your library.",
							  (char*[]){"B", "CANCEL", "A", "DELETE", NULL}, NULL, true, false))
		return;
	char path[MAX_PATH];
	snprintf(path, sizeof(path), "%s", entry->path);
	if (unlink(path) != 0) {
		LOG_warn("Collections: delete %s failed\n", path);
		collectionNotice("Couldn't delete the collection", entry->name);
		return;
	}
	char coll_map[MAX_PATH];
	snprintf(coll_map, sizeof(coll_map), "%s/map.txt", COLLECTIONS_PATH);
	dropMapKey(coll_map, strrchr(path, '/') + 1);
	Shortcuts_remove(entry);
	CollCount_invalidate(path);
	reloadCollections(root_sel, sel); // entry is freed from here on
}

// Add to Collection: the picker, or "New Collection..." and its name on the keyboard (a rejected name says why and
// reopens the keyboard with it, as Rename does). A new collection rebuilds the tabs: the Collections tab (or the
// root menu's Collections item) may appear with it.
static void doAddToCollection(const char* rom_path, int root_sel, int sel) {
	Array* collections = getCollections();
	int pick = pickCollectionModal(collections);

	if (pick == COLLECTION_PICK_NEW) {
		char (*stems)[MAX_PATH];
		const char** names;
		int n = collectionNames(&stems, &names);
		char* attempt = NULL; // the keyboard opens empty
		char* name = NULL;
		for (;;) {
			name = UIKeyboard_openWith("New collection name", attempt, 0);
			requestBackgroundReupload(); // keyboard cleared the layers, same row stays
			free(attempt);
			attempt = NULL;
			if (!name) // B, or an emptied line
				break;
			CollNameResult r = CollName_validate(NULL, name, names, n);
			if (r == COLLNAME_OK)
				break;
			collectionNotice("Can't use that name", CollName_reason(r));
			attempt = name; // back to the keyboard with what was typed
			name = NULL;
		}
		free(stems);
		free(names);
		if (name) {
			mkdir_p(COLLECTIONS_PATH);
			char coll_path[MAX_PATH];
			snprintf(coll_path, sizeof(coll_path), "%s/%s.txt", COLLECTIONS_PATH, name);
			addRomToCollectionFile(coll_path, rom_path);
			CollCount_invalidate(coll_path);
			// the first collection shows the Collections tab (or its root menu item); a list pushed over the root may
			// be the Collections one
			MenuTabs_reload(root_sel, MENU_RELOAD_COLLECTIONS);
			if (stack->count > 1)
				reloadDirectoryAt(stack->count - 1, sel);
			free(name);
		}
	} else if (pick >= 0 && pick < collections->count) {
		Entry* coll = collections->items[pick];
		addRomToCollectionFile(coll->path, rom_path);
		CollCount_invalidate(coll->path); // the stamps would catch it too; FAT mtime is 2 s coarse
	}

	EntryArray_free(collections);
}

// Resolve <emu-pak-dir>/<marker> for `entry` — the marker file an emu pak ships
// beside its launch.sh to opt into a feature. Returns false if no pak path can
// be formed. Shared by entryEmuMarker (capability probes) and case 36 below.
static bool entryEmuMarkerPath(Entry* entry, const char* marker, char* out_path) {
	char emu_name[MAX_PATH];
	getEmuName(entry->path, emu_name);
	getEmuPath(emu_name, out_path);
	char* slash = strrchr(out_path, '/');
	if (!slash)
		return false;
	strcpy(slash + 1, marker); // replaces "launch.sh"; same dir
	return true;
}

// Single-slot, per-entry-path cache of a marker probe: does `entry`'s owning emu
// pak ship `marker` beside its launch.sh? The result (including false for
// ineligible paths) is cached — these are called from the input poll and the
// hint bar every frame — so the same entry is never re-stat'd.
static bool entryEmuMarker(Entry* entry, const char* marker, char* cache_path, bool* cache_val) {
	if (!entry)
		return false;
	if (exactMatch(cache_path, entry->path))
		return *cache_val;
	strncpy(cache_path, entry->path, MAX_PATH - 1);
	cache_path[MAX_PATH - 1] = '\0';
	*cache_val = false;
	// eligibility lands in the cache too (false for ineligible paths) so the
	// per-frame hint bar never re-stats folder-game probes for the same entry
	char game_file[MAX_PATH];
	if (entry->type != ENTRY_ROM && !entryFolderGame(entry, game_file))
		return false;
	if (!prefixMatch(ROMS_PATH, entry->path))
		return false;
	char pak_path[MAX_PATH];
	if (entryEmuMarkerPath(entry, marker, pak_path))
		*cache_val = exists(pak_path);
	return *cache_val;
}

// Netplay-capable = the entry's owning emu pak ships a "netplay" marker file
// beside its launch.sh.
static char netplay_cap_path[MAX_PATH] = {0};
static bool netplay_cap = false;
static bool entryNetplayCapable(Entry* entry) {
	return entryEmuMarker(entry, "netplay", netplay_cap_path, &netplay_cap);
}

// Mirrors entryNetplayCapable: an emu pak opts into the pre-launch options
// editor by shipping options.sh beside its launch.sh.
static char emuopts_cap_path[MAX_PATH] = {0};
static bool emuopts_cap = false;
static bool entryEmuOptionsCapable(Entry* entry) {
	return entryEmuMarker(entry, "options.sh", emuopts_cap_path, &emuopts_cap);
}

// A pak opts into Launch Options (per-game cores / CPU / GPU, then launch) by
// shipping launch_options.sh beside its launch.sh.
static char launchopts_cap_path[MAX_PATH] = {0};
static bool launchopts_cap = false;
static bool entryLaunchOptionsCapable(Entry* entry) {
	return entryEmuMarker(entry, "launch_options.sh", launchopts_cap_path, &launchopts_cap);
}

#define ARTFETCH_STATUS_PATH "/tmp/nextui_artfetch.status"
#define ARTFETCH_TIMEOUT_MS 120000 // up to 4 downloads plus composing the mix
#define ARTFETCH_RESULT_MS 1500
#define ARTFETCH_PENDING 4					 // cancelled fetches still watched for their art
#define ARTFETCH_PENDING_MS (10 * 60 * 1000) // how long one is watched before it is given up
#define ARTFETCH_POLL_MS 1000

// Each fetch's own status file (this nextui's pid and a count): a cancelled or timed-out scraper is left running and
// still writes its file, which must not be read as a later fetch's.
static void artFetchStatusPath(char* out, size_t size) {
	static unsigned run = 0;
	// an earlier nextui's parked fetches are watched by no one (it quit on a launch): their files go
	char mine[32];
	snprintf(mine, sizeof(mine), "nextui_artfetch.status.%d.", (int)getpid());
	DIR* dh = opendir("/tmp");
	if (dh) {
		struct dirent* dp;
		while ((dp = readdir(dh))) {
			if (prefixMatch("nextui_artfetch.status.", dp->d_name) && !prefixMatch(mine, dp->d_name)) {
				char stale[MAX_PATH];
				snprintf(stale, sizeof(stale), "/tmp/%s", dp->d_name);
				unlink(stale);
			}
		}
		closedir(dh);
	}
	snprintf(out, size, "%s.%d.%u", ARTFETCH_STATUS_PATH, (int)getpid(), ++run);
}

// A fetch's art landed: drop every cached copy of the game's pictures.
static void artFetchLanded(const char* rom, const char* out_png) {
	// the List's thumbnails, each in both compose modes (the root .media picture, the screenshot, box art, and List
	// art's mix, 2D box art, wheel and 3D box art) and the Carousel, Grid and Backdrop pictures (HomeArt, which may
	// hold a placeholder or a miss for it)
	char variant[MAX_PATH];
	thumbCacheInvalidate(out_png);
	if (ROM_cartLabelPath(rom, variant, sizeof(variant)))
		thumbCacheInvalidate(variant); // a .p8.png cart's label, shown until now
	ROM_displayArtPath(rom, ART_TYPE_SCREENSHOT, false, variant, sizeof(variant));
	thumbCacheInvalidate(variant);
	ROM_displayArtPath(rom, ART_TYPE_BOXART, false, variant, sizeof(variant));
	thumbCacheInvalidate(variant);
	const int fitted[] = {GAME_LIST_ART_MIX, GAME_LIST_ART_BOXART2D, GAME_LIST_ART_WHEEL, GAME_LIST_ART_BOXART3D};
	for (int i = 0; i < (int)(sizeof(fitted) / sizeof(fitted[0])); i++) {
		ROM_findListArt(rom, fitted[i], variant, sizeof(variant)); // a miss names the screenshot
		thumbCacheInvalidate(variant);
	}
	HomeArt_forget(rom);
	listArtForget();
}

// Delete Rom: remove the deleted game's art, every picture the scraper writes and the lists read
// (<dir>/.media/<variant>/<stem>.png and the root <dir>/.media/<stem>.png, and a .jpg/.jpeg of each). art_rom is the ROM file, or a folder game's
// folder (its art is named after the folder, beside it). Exact paths only: another game whose name starts the same keeps
// its art, and the console's own background and logo (.media/bg.png, logo.png) are never a game's. Saves and states
// are the player's: kept.
static void deleteGameArt(const char* art_rom) {
	static const char* variants[] = {NULL, "screenshot", "boxart", "boxart2d", "mix", "wheel"};
	for (int i = 0; i < (int)(sizeof(variants) / sizeof(variants[0])); i++) {
		char png[MAX_PATH];
		ROM_mediaArtVariantPath(art_rom, variants[i], png, sizeof(png));
		if (RomKey_artReserved(png))
			continue;
		unlink(png);
		thumbCacheInvalidate(png); // a game later added under the name must not show the cached picture
		// the same picture as a .jpg/.jpeg (the companion app's art): ROM_artExists finds each in turn once the
		// .png is gone
		char alt[MAX_PATH];
		for (;;) {
			snprintf(alt, sizeof(alt), "%s", png);
			if (!ROM_artExists(alt, sizeof(alt)) || unlink(alt) != 0)
				break;
			thumbCacheInvalidate(alt);
		}
	}
	char label[MAX_PATH]; // a .p8.png cart's label, cut from the deleted cart
	if (ROM_cartLabelPath(art_rom, label, sizeof(label)))
		thumbCacheInvalidate(label);
}

// Fetches cancelled (B) or timed out while their scraper runs on: watched from the game list (artFetchPoll) so their
// art shows once it lands. The oldest gives way to a new one.
static struct {
	bool on;
	unsigned long since;
	char status[MAX_PATH], rom[MAX_PATH], out_png[MAX_PATH];
} artfetch_pending[ARTFETCH_PENDING];

static void artFetchPark(const char* status, const char* rom, const char* out_png, unsigned long now) {
	int slot = 0;
	for (int i = 0; i < ARTFETCH_PENDING; i++) {
		if (!artfetch_pending[i].on) {
			slot = i;
			break;
		}
		if (artfetch_pending[i].since < artfetch_pending[slot].since)
			slot = i;
	}
	if (artfetch_pending[slot].on)
		unlink(artfetch_pending[slot].status);
	artfetch_pending[slot].on = true;
	artfetch_pending[slot].since = now;
	snprintf(artfetch_pending[slot].status, MAX_PATH, "%s", status);
	snprintf(artfetch_pending[slot].rom, MAX_PATH, "%s", rom);
	snprintf(artfetch_pending[slot].out_png, MAX_PATH, "%s", out_png);
}

// Once a second: a parked fetch that finished drops its game's cached art (and redraws), one that failed or ran too
// long is let go; either way its status file goes.
static void artFetchPoll(unsigned long now, bool* dirty) {
	static unsigned long last = 0;
	if (now - last < ARTFETCH_POLL_MS)
		return;
	last = now;
	for (int i = 0; i < ARTFETCH_PENDING; i++) {
		if (!artfetch_pending[i].on)
			continue;
		char status[32] = "";
		getFile(artfetch_pending[i].status, status, sizeof(status));
		char* nl = strchr(status, '\n');
		if (nl)
			*nl = '\0';
		bool done = strcmp(status, "done") == 0;
		if (done) {
			artFetchLanded(artfetch_pending[i].rom, artfetch_pending[i].out_png);
			*dirty = true;
		}
		if (done || strcmp(status, "notfound") == 0 || strcmp(status, "error") == 0 ||
			now - artfetch_pending[i].since > ARTFETCH_PENDING_MS) {
			unlink(artfetch_pending[i].status);
			artfetch_pending[i].on = false;
		}
	}
}

// Fit a game name onto one line of the modal title (font.large), ellipsizing
// when it's wider than the modal (the loading overlay assumes a single-line
// title, so an unbounded name would wrap into the subtitle). UTF-8 aware.
static int artFetchMeasure(void* ctx, const char* utf8) {
	(void)ctx;
	int w = 0;
	GFX_measureText(font.large, utf8, &w, NULL);
	return w;
}

static void artFetchTitle(const char* name, char* out, size_t out_size) {
	GameListText_fitTitle(name, out, out_size, screen->w - SCALE1(PADDING * 6), artFetchMeasure, NULL);
}

typedef struct {
	const char* title;
	const char* subtitle;
} ArtFetchNoticeCtx;

static void artFetchNotice_render(SDL_Surface* screen, void* vctx) {
	ArtFetchNoticeCtx* ctx = vctx;
	GFX_clear(screen);
	UI_renderLoadingOverlay(screen, ctx->title, ctx->subtitle);
}

static int artFetchNotice_handle(void* vctx) {
	(void)vctx;
	return PAD_justPressed(BTN_B) ? 0 : UI_MODAL_CONTINUE;
}

// Blocking notice shown on the same modal for up to ARTFETCH_RESULT_MS (B
// dismisses early). Used for the pre-flight "no WiFi" message.
static void artFetchNotice(const char* game_name, const char* subtitle) {
	char title[256];
	artFetchTitle(game_name, title, sizeof(title));
	ArtFetchNoticeCtx ctx = {title, subtitle};
	UI_ModalOpts opts = {
		.screen = screen,
		.render = artFetchNotice_render,
		.handle = artFetchNotice_handle,
		.ctx = &ctx,
		.quit_flag = NULL,
		.timeout_ms = ARTFETCH_RESULT_MS,
		.clear_layers = false,
		.reset_pad = true,
	};
	UI_modalLoop(&opts);
	GFX_clearLayers(LAYER_ALL);
}

typedef struct {
	unsigned long start;
	char stage[16];
	const char* result; // terminal/cancel message once set
	unsigned long result_until;
	const char* title;
	const char* out_png;
	const char* rom;	// the entry's path: HomeArt's key for its pictures
	const char* status; // this fetch's status file (artFetchStatusPath)
	bool landed;		// "done" was read: the art is in
} ArtFetchModalCtx;

static void artFetchModal_render(SDL_Surface* screen, void* vctx) {
	ArtFetchModalCtx* ctx = vctx;
	const char* sub = ctx->result;
	if (!sub) {
		if (strcmp(ctx->stage, "searching") == 0)
			sub = "Searching...";
		else if (strcmp(ctx->stage, "downloading") == 0)
			sub = "Downloading...";
		else if (strcmp(ctx->stage, "saving") == 0)
			sub = "Adding art...";
		else
			sub = "Starting...";
	}
	GFX_clear(screen);
	UI_renderLoadingOverlay(screen, ctx->title, sub);
}

static int artFetchModal_handle(void* vctx) {
	ArtFetchModalCtx* ctx = vctx;
	unsigned long now = SDL_GetTicks();

	if (!ctx->result) {
		if (PAD_justPressed(BTN_B)) {
			ctx->result = "Cancelled";
		} else {
			char status[32] = "";
			getFile((char*)ctx->status, status, sizeof(status));
			char* nl = strchr(status, '\n');
			if (nl)
				*nl = '\0';

			if (strcmp(status, "done") == 0) {
				artFetchLanded(ctx->rom, ctx->out_png);
				ctx->landed = true;
				ctx->result = "Artwork added";
			} else if (strcmp(status, "notfound") == 0) {
				ctx->result = "No art found";
			} else if (strcmp(status, "error") == 0) {
				ctx->result = "Art fetch failed";
			} else if (now - ctx->start > ARTFETCH_TIMEOUT_MS) {
				ctx->result = "Art fetch timed out";
			} else if (status[0] && strcmp(status, ctx->stage) != 0) {
				snprintf(ctx->stage, sizeof(ctx->stage), "%s", status);
				return UI_MODAL_DIRTY;
			}
		}
		if (ctx->result) {
			ctx->result_until = now + ARTFETCH_RESULT_MS;
			return UI_MODAL_DIRTY;
		}
	} else if (now >= ctx->result_until) {
		return 0;
	}
	return UI_MODAL_CONTINUE;
}

// Blocking box-art fetch modal. Shows staged progress while the spawned scraper
// runs, polling the status file each frame; B cancels (the background scraper is
// left to finish on its own, watched by artFetchPoll so its art shows if it lands).
// On "done" the thumbnail cache is invalidated so the game list reloads the new
// art when the modal closes (nextui.c marks the list dirty after runContextAction).
// Mirrors the blocking-modal idiom used by Delete/Rename in this same dispatcher.
static void artFetchModal(const char* game_name, const char* rom, const char* out_png, const char* status) {
	char title[256];
	artFetchTitle(game_name, title, sizeof(title));
	ArtFetchModalCtx ctx = {
		.start = SDL_GetTicks(),
		.stage = "starting",
		.title = title,
		.out_png = out_png,
		.rom = rom,
		.status = status,
	};
	UI_ModalOpts opts = {
		.screen = screen,
		.render = artFetchModal_render,
		.handle = artFetchModal_handle,
		.ctx = &ctx,
		.quit_flag = NULL,
		.timeout_ms = 0,
		.clear_layers = false,
		.reset_pad = true,
	};
	UI_modalLoop(&opts);

	// a fetch that ended on its own result is over; a cancelled or timed-out one may still land its art
	char last[32] = "";
	getFile((char*)status, last, sizeof(last));
	if (ctx.landed || strncmp(last, "notfound", 8) == 0 || strncmp(last, "error", 5) == 0)
		unlink(status);
	else
		artFetchPark(status, rom, out_png, SDL_GetTicks());
	GFX_clearLayers(LAYER_ALL);
}

static Entry* ctx_target = NULL; // Home's entry while its menu is open (an owned copy)

void GameList_contextMenuClosed(void) {
	if (ctx_target)
		Entry_free(ctx_target);
	ctx_target = NULL;
}

// Refresh Roms: rescan the emulator list and rebuild every tab
static void ctxRefresh(int root_sel) {
	Content_invalidateEmulist();
	// the marker probes and the List's art are per path: a pak or art added on the card since must show
	netplay_cap_path[0] = '\0';
	emuopts_cap_path[0] = '\0';
	launchopts_cap_path[0] = '\0';
	listArtForget();
	thumbCacheForgetMisses();
	HomeArt_forgetAll();
	MenuTabs_reload(root_sel, MENU_RELOAD_ALL);
	// a hidden tab's list pushed over the root (its menu offers Refresh Roms too)
	for (int i = 1; i < stack->count; i++)
		reloadDirectoryAt(i, ((Directory*)stack->items[i])->selected);
}

// Pin Tool / Pin Item: add a shortcut and refresh the pins
static void ctxPin(Entry* entry, int root_sel, int sel) {
	if (entry) {
		Shortcuts_add(entry);
		GameList_invalidateBackground();
		MenuTabs_reload(root_sel, MENU_RELOAD_PINS);
		if (stack->count > 1)
			reloadDirectoryAt(stack->count - 1, sel);
	}
}

// Unpin (root row, Tool or Item): drop the shortcut and refresh the pins
static void ctxUnpin(Entry* entry, int root_sel, int sel) {
	if (entry) {
		Shortcuts_remove(entry);
		GameList_invalidateBackground();
		MenuTabs_reload(root_sel, MENU_RELOAD_PINS);
		if (stack->count > 1)
			reloadDirectoryAt(stack->count - 1, sel);
	}
}

// Delete Rom: confirm, remove the file/folder, prune collections, aliases and the rom index
static void ctxDeleteRom(Entry* entry, int root_sel, int sel) {
	if (entry) {
		char game_file[MAX_PATH];
		char parent_dir[MAX_PATH];
		bool folder_game = entryFolderGame(entry, game_file);
		if (entry->type != ENTRY_ROM && !folder_game)
			return;
		if (confirmModal("Delete ROM?", entry->name)) {
			Content_sourcesChanged(); // a card edit made over SFTP since the start must not be stamped fresh
			bool caches_fresh = Content_romCachesFresh();
			const char* removed = entry->path;
			if (folder_game)
				removeRecursive(entry->path);
			else if (isFolderGameFile(entry->path, parent_dir)) {
				// the folder-named cue/m3u IS the game (eg. selected from a
				// collection): take the whole folder, don't orphan the discs
				removeRecursive(parent_dir);
				removed = parent_dir;
			} else
				unlink(entry->path);
			// the index, collection and alias drops only follow a delete that happened (a read-only
			// card or a busy file leaves the game listed, so it must stay counted and named)
			if (!exists((char*)removed)) {
				// prune the deleted game from any collection that lists it
				// (folder games are stored as their resolved cue/m3u path)
				const char* del_line = folder_game ? game_file : entry->path;
				if (prefixMatch(SDCARD_PATH, del_line))
					removeCollectionLines(del_line + strlen(SDCARD_PATH));
				// drop its display alias too, so a future file that reuses the
				// name doesn't inherit the dead entry's alias (mirrors rename).
				// Keyed by what went: a folder game's folder (also when it went
				// through its cue/m3u) in the console's map.txt
				{
					char adir[MAX_PATH];
					strncpy(adir, removed, sizeof(adir) - 1);
					adir[sizeof(adir) - 1] = '\0';
					char* aslash = strrchr(adir, '/');
					const char* home_key = aslash ? aslash + 1 : adir;
					const char* gslash = strrchr(del_line, '/');
					const char* coll_key = gslash ? gslash + 1 : del_line;
					char amap[MAX_PATH];
					if (aslash) {
						*aslash = '\0'; // adir -> parent dir; home_key still valid
						snprintf(amap, sizeof(amap), "%s/map.txt", adir);
						dropMapKey(amap, home_key);
					}
					snprintf(amap, sizeof(amap), "%s/map.txt", COLLECTIONS_PATH);
					dropMapKey(amap, coll_key);
				}
				// its art (kept by the folder game's name for a folder game) and its cached and generated pictures
				deleteGameArt(removed);
				HomeArt_forget(entry->path);
				HomeArt_forget(del_line);
				HomeArt_dropPlaceholders(del_line);
				HomeArt_dropPlaceholders(removed);
				// drop it from the rom index so console counts and Search follow (after the
				// map.txt clean-up: both feed the index fingerprint)
				Content_forgetRom(removed, caches_fresh);
			}
			// root too: a pinned copy of the deleted rom must not linger
			// as a dead shortcut (mirrors pin/unpin)
			MenuTabs_reload(root_sel, MENU_RELOAD_ALL);
			listArtForget();
			// every list pushed over the root (e.g. Home > Consoles > GBA: the
			// Consoles list counts GBA's games), not only the top one
			for (int i = 1; i < stack->count; i++)
				reloadDirectoryAt(i, i == stack->count - 1 ? sel : ((Directory*)stack->items[i])->selected);
		}
	}
}

// Rename Rom: rename a rom or folder game, then refresh pins and recents
static void ctxRenameRom(Entry* entry, int root_sel, int sel) {
	if (entry) {
		char game_file[MAX_PATH];
		if (entry->type == ENTRY_ROM || entryFolderGame(entry, game_file))
			if (doRename(entry, sel))
				// root too: refresh any pinned copy (mirrors pin/unpin); the recents carry the new alias
				MenuTabs_reload(root_sel, MENU_RELOAD_PINS | MENU_RELOAD_RECENTS);
	}
}

// Add to Collection: add the rom (or a folder game's resolved cue/m3u)
static void ctxAddToCollection(Entry* entry, int root_sel, int sel) {
	if (entry) {
		char game_file[MAX_PATH];
		if (entry->type == ENTRY_ROM)
			doAddToCollection(entry->path, root_sel, sel);
		else if (entryFolderGame(entry, game_file))
			// collections hold file paths: write the resolved cue/m3u
			doAddToCollection(game_file, root_sel, sel);
	}
}

// ---- เปิดด้วย: Brick OS or RetroArch for one game (DESIGN 7.11) ----
// RetroArch can run the game when SYSTEM/retroarch/cores has the pak's core (its EMU_EXE). The choice is a file
// <shared>/.emu/<TAG>/<the file launch.sh gets>: "ra" or "bos"; none = the console's choice (.emu/<TAG>.txt).
static char emu_choice_path[MAX_PATH]; // the game the เปิดด้วย sheet is for
static bool entryRaCapable(Entry* entry, char* choice_path) {
	if (!entry || !prefixMatch(ROMS_PATH, entry->path))
		return false;
	char game_file[MAX_PATH];
	const char* rom = entry->path;
	if (entry->type != ENTRY_ROM) {
		if (!entryFolderGame(entry, game_file))
			return false;
		rom = game_file;
	}
	char launch[MAX_PATH];
	if (!entryEmuMarkerPath(entry, "launch.sh", launch))
		return false;
	FILE* f = fopen(launch, "r");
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
	char core[MAX_PATH];
	snprintf(core, sizeof(core), "%s/retroarch/cores/%s_libretro.so", SYSTEM_PATH, exe);
	if (!exe[0] || !exists(core))
		return false;
	if (choice_path) {
		char tag[MAX_PATH];
		getEmuName(entry->path, tag);
		const char* base = strrchr(rom, '/');
		snprintf(choice_path, MAX_PATH, "%s/.emu/%s/%s", SHARED_USERDATA_PATH, tag, base ? base + 1 : rom);
	}
	return true;
}
static int emuChoiceRead(const char* path) { // 0 follow the console, 1 Brick OS, 2 RetroArch
	char v[8] = {0};
	FILE* f = fopen(path, "r");
	if (!f)
		return 0;
	if (!fgets(v, sizeof(v), f))
		v[0] = 0;
	fclose(f);
	return !strncmp(v, "ra", 2) ? 2 : !strncmp(v, "bos", 3) ? 1 : 0;
}
static void emuChoiceWrite(const char* path, int v) {
	if (v == 0) {
		unlink(path);
		return;
	}
	char dir[MAX_PATH];
	snprintf(dir, sizeof(dir), "%s", path);
	char* slash = strrchr(dir, '/');
	if (slash)
		*slash = 0;
	mkdir_p(dir);
	FILE* f = fopen(path, "w");
	if (f) {
		fputs(v == 2 ? "ra\n" : "bos\n", f);
		fclose(f);
	}
}

// Launch with Netplay: arm the netplay flag and launch, disarming it if nothing was queued
static void ctxNetplay(Entry* entry, bool from_home) {
	if (entry && entryNetplayCapable(entry)) {
		putFile(NETPLAY_LAUNCH_PATH, "1\n");
		if (from_home)
			MenuTabs_markHomeLaunch(); // Entry_open clears it
		Entry_open(entry);
		// if no launch was queued (folder auto-launch fell through, or any
		// early-out in the rom path) the flag would stay armed and turn the
		// next unrelated launch into a netplay launch — disarm it
		if (!quit)
			unlink(NETPLAY_LAUNCH_PATH);
	}
}

// Emulator Options: run the pak's pre-launch options.sh for this rom
static void ctxEmuOptions(Entry* entry, bool from_home) {
	if (entry && entryEmuOptionsCapable(entry)) {
		// folder games: hand options.sh the resolved cue/m3u, not the
		// folder (a dotted folder name would derive a different rom key),
		// but keep last_path on the folder so loadLast reselects it
		char game_file[MAX_PATH];
		char* rom_arg = entry->path;
		if (entry->type == ENTRY_DIR && entryFolderGame(entry, game_file))
			rom_arg = game_file;
		char pak_path[MAX_PATH];
		if (entryEmuMarkerPath(entry, "options.sh", pak_path)) {
			// options.sh cd's to its own dir, so it must be invoked by the
			// absolute path getEmuPath already produced.
			// From Home (Continue or a pin) the return must open Home, as for its own launches;
			// saveLast consumes the mark, and a script that never launched must not leave it set.
			if (from_home)
				MenuTabs_markHomeLaunch();
			openScript(pak_path, rom_arg, entry->path);
			MenuTabs_clearHomeLaunch();
		}
	}
}

// Launch Options: run the pak's launch_options.sh for this rom. Its Launch row leaves
// PENDING_LAUNCH_PATH, and the restarted nextui launches the rom (pendingLaunch).
static void ctxLaunchOptions(Entry* entry, bool from_home) {
	if (entry && entryLaunchOptionsCapable(entry)) {
		// folder games: the resolved cue/m3u, as for Emulator Options
		char game_file[MAX_PATH];
		char* rom_arg = entry->path;
		if (entry->type == ENTRY_DIR && entryFolderGame(entry, game_file))
			rom_arg = game_file;
		char pak_path[MAX_PATH];
		if (entryEmuMarkerPath(entry, "launch_options.sh", pak_path)) {
			// from Home the return (B, or the game Launch starts) must open Home; see ctxEmuOptions
			if (from_home)
				MenuTabs_markHomeLaunch();
			openScript(pak_path, rom_arg, entry->path);
			MenuTabs_clearHomeLaunch();
		}
	}
}

// Fetch Artwork: spawn the scraper for this rom behind a blocking progress modal
static void ctxFetchArt(Entry* entry) {
	if (entry) {
		char af_rom[MAX_PATH], af_out[MAX_PATH], af_tag[MAX_PATH];
		if (!entryArtInfo(entry, af_rom, af_out, af_tag))
			return;
		if (!Wifi_isConnected()) {
			artFetchNotice(entry->name, "Connect to WiFi to fetch art");
			return;
		}
		char status[MAX_PATH];
		artFetchStatusPath(status, sizeof(status));
		putFile(status, "starting");
		openArtFetch(af_rom, af_out, af_tag, status);
		artFetchModal(entry->name, entry->path, af_out, status); // blocking modal until done/cancel/timeout
	}
}

// Dispatch a selected context-menu item (ids assigned in GameList_handleInput).
// Runs in nextui.c's main loop; blocking modals here are safe (the flip is
// synchronous, and UIKeyboard_open already blocks mid-loop from Search).
void GameList_runContextAction(int id) {
	int sel = top->selected;
	// a menu opened from Home acts on Home's entry (an owned copy), not the pins list's row
	bool from_home = ctx_target != NULL;
	Entry* entry = from_home															? ctx_target
				   : (top->entries->count > 0 && sel >= 0 && sel < top->entries->count) ? top->entries->items[sel]
																						: NULL;
	int root_sel = ((Directory*)stack->items[0])->selected;

	switch (id) {
	case 1: // Refresh Roms (root)
		ctxRefresh(root_sel);
		break;
	case 20: // Pin Tool
	case 30: // Pin Item
		ctxPin(entry, root_sel, sel);
		break;
	case 3:	 // Unpin (root pinned row)
	case 21: // Unpin Tool
	case 31: // Unpin Item
		ctxUnpin(entry, root_sel, sel);
		break;
	case 32: // Delete Rom
		ctxDeleteRom(entry, root_sel, sel);
		break;
	case 33: // Rename Rom
		ctxRenameRom(entry, root_sel, sel);
		break;
	case 40: // Rename (a Collections-tab row)
		if (isCollectionRow(entry))
			doRenameCollection(entry, root_sel);
		break;
	case 41: // Delete (a Collections-tab row)
		if (isCollectionRow(entry))
			doDeleteCollection(entry, root_sel);
		break;
	case 34: // Add to Collection
		ctxAddToCollection(entry, root_sel, sel);
		break;
	case 39: // Resume (offered while button hints are hidden), as X
		readyResume(entry);
		if (entry && resume.can_resume) {
			resume.should_resume = true;
			Entry_open(entry);
		}
		break;
	case 35: // Launch with Netplay
		ctxNetplay(entry, from_home);
		break;
	case 36: // Emulator Options (pre-launch editor)
		ctxEmuOptions(entry, from_home);
		break;
	case 38: // Launch Options (per-game cores / CPU / GPU, then launch)
		ctxLaunchOptions(entry, from_home);
		break;
	case 37: // Fetch Artwork
		ctxFetchArt(entry);
		break;
	case 50: // เปิดด้วย: the three choices as a second sheet
		if (entryRaCapable(entry, emu_choice_path)) {
			ContextMenuItem sub[3];
			int n = 0;
			ContextMenu_addItemCapped(sub, &n, 3, "Follow console", 51);
			ContextMenu_addItemCapped(sub, &n, 3, "Brick OS", 52);
			ContextMenu_addItemCapped(sub, &n, 3, "RetroArch", 53);
			ContextMenu_open(sub, n);
			return; // Home's entry copy stays until this sheet closes
		}
		break;
	case 51:
	case 52:
	case 53:
		if (emu_choice_path[0])
			emuChoiceWrite(emu_choice_path, id - 51);
		emu_choice_path[0] = 0;
		break;
	default:
		break;
	}

	// Home rebuilds its Continue card and pins (pin, unpin, delete and rename all change them)
	if (from_home) {
		GameList_contextMenuClosed();
		Home_reset();
	}

	// Actions can swap `top` or its selection (a reload clamps the row, an
	// unpin changes the Home list, Tools pushes a folder): recompute the
	// resume state for whatever is selected now, so the X hint and handler
	// don't act on the previous row. readyResume(NULL) clears it.
	bool has_row = top->entries->count > 0 && top->selected >= 0 && top->selected < top->entries->count;
	readyResume(has_row ? top->entries->items[top->selected] : NULL);
}

// After the root tab changed: reset what belonged to the old one.
static void tabChanged(GameListResult* result, bool* dirty) {
	GFX_clearLayers(LAYER_SCROLLTEXT);
	ScrollText_clear(&list_scroll);
	result->folderbgchanged = true;
	*dirty = true;
	// an empty tab clears the previous tab's resume state
	readyResume(top->entries->count > 0 ? top->entries->items[top->selected] : NULL);
}

void GameList_openTab(MenuTabId id, bool* dirty) {
	if (!MenuTabs_isVisible(id) || stack->count != 1)
		return;
	BosGames_endSearch();
	GameListResult ignored = {0};
	MenuTabs_openRoot(id);
	tabChanged(&ignored, dirty);
}

///////////////////////////////////////
// Context-menu items

static void addItem(ContextMenuItem* items, int* idx, const char* label, int id) {
	ContextMenu_addItemCapped(items, idx, CONTEXTMENU_MAX_ITEMS, label, id);
}

// A game's items, as in a ROM listing.
static void romItems(Entry* entry, ContextMenuItem* items, int* idx) {
	char label[CONTEXTMENU_MAX_TEXT];
	// เล่นกับเพื่อน: always the first tile when the game's pak can play together, simple mode too (DESIGN 6.10).
	// It was only here while the button hints were hidden, and Y is ค้นหา now, so nothing else reached it.
	if (entryNetplayCapable(entry))
		addItem(items, idx, "Play with friends", 35);
	// Button hints hidden (Layouts > Bottom bar): the bar's game actions move here, with their button. Not A/B, and
	// not Resume on Home (its A already resumes).
	if (!CFG_getButtonHints()) {
		if (!Home_active() && resume.can_resume) { // the selected row's, as the X handler reads it
			snprintf(label, sizeof(label), I18N_text("Resume (%s)"), PAD_buttonLabel("X"));
			addItem(items, idx, label, 39);
		}
	}
	// simple mode: kids can't pin, delete, rename, collect or change a game's options (issue #265)
	if (gl_simple_mode)
		return;
	if (canPinEntry(entry)) {
		if (Shortcuts_exists(entry->path + strlen(SDCARD_PATH)))
			addItem(items, idx, "Unpin", 31);
		else if (Shortcuts_canAdd(entry))
			addItem(items, idx, "Pin", 30);
	}
	char game_file[MAX_PATH];
	if (entry->type == ENTRY_ROM || entryFolderGame(entry, game_file)) {
		addItem(items, idx, "Delete ROM", 32);
		addItem(items, idx, "Rename ROM", 33);
		addItem(items, idx, "Add to collection", 34);
		if (entryEmuOptionsCapable(entry))
			addItem(items, idx, "Emulator options", 36);
		if (entryLaunchOptionsCapable(entry))
			addItem(items, idx, "Launch Options", 38);
		char choice[MAX_PATH];
		if (entryRaCapable(entry, choice)) { // the tile says what this game opens with now
			static const char* OPEN_WITH[] = {"Open with: auto", "Open with: Brick OS", "Open with: RetroArch"};
			addItem(items, idx, OPEN_WITH[emuChoiceRead(choice)], 50);
		}
		// offered (in any style, never on Home) while the game has neither a screenshot nor a box art: the scraper
		// saves the screenshot and box art, plus the 2D box art, wheel and mix when Artwork Manager's settings ask for them
		char af_rom[MAX_PATH], af_out[MAX_PATH], af_tag[MAX_PATH];
		if (!Home_active() && entryArtInfo(entry, af_rom, af_out, af_tag) && !entryHasArt(entry->path))
			addItem(items, idx, "Fetch Artwork", 37);
	}
}

// A tool's item (Tools tab, Tools listing, a pinned tool on Home).
static void toolItems(Entry* entry, ContextMenuItem* items, int* idx) {
	if (Shortcuts_exists(entry->path + strlen(SDCARD_PATH)))
		addItem(items, idx, "Unpin Tool", 21);
	else if (Shortcuts_canAdd(entry)) // full (MAX_SHORTCUTS, or the tool cap): unpin something first
		addItem(items, idx, "Pin Tool", 20);
}

// The main menu's own items.
static void rootItems(ContextMenuItem* items, int* idx) {
	addItem(items, idx, "Refresh ROMs", 1);
}

void GameList_openContextMenuFor(Entry* entry, bool is_pin, bool is_continue) {
	(void)is_continue; // Continue gets the same items as the game in a list
	if (!entry)
		return;
	ContextMenuItem items[CONTEXTMENU_MAX_ITEMS];
	int idx = 0;
	char game_file[MAX_PATH];
	if (entry->type == ENTRY_PAK) {
		// simple mode: kids can't unpin the curated shortcuts (as on the Tools tab)
		if (!gl_simple_mode)
			toolItems(entry, items, &idx);
	} else if (entry->type == ENTRY_ROM || entryFolderGame(entry, game_file)) {
		romItems(entry, items, &idx);
	} else if (is_pin && !gl_simple_mode && Shortcuts_exists(entry->path + strlen(SDCARD_PATH))) {
		addItem(items, &idx, "Unpin", 3); // a legacy pinned folder
	}
	rootItems(items, &idx);
	if (idx == 0)
		return;
	GameList_contextMenuClosed();
	ctx_target = Entry_newNamed(entry->path, entry->type, entry->name);
	if (!ctx_target)
		return; // out of memory: no menu
	if (entry->unique)
		ctx_target->unique = strdup(entry->unique);
	ContextMenu_open(items, idx);
}

// This frame's MENU, SELECT and START taps, read once at the top of GameList_handleInput: a tap tracker sees the press
// only on its justPressed frame, so one skipped by a view that returns early (Home, Grid, a row) would lose the tap.
static bool tap_menu, tap_select, tap_start;

GameListResult GameList_handleInput(unsigned long now, int currentScreen,
									IndicatorType show_setting, bool* dirty) {
	GameListResult result = {
		.screen = currentScreen,
		.animdir = ANIM_NONE,
		.folderbgchanged = false,
	};

	// every frame, whatever returns early below (each tracker ticked once: a tap is spent here, not misread later)
	tap_menu = PAD_tappedMenu(now);
	tap_select = PAD_tappedSelect(now);

	// ปุ่มพิเศษ (DESIGN §6.9b): a pick Settings asked for takes every press; an action keymon left runs here
	if (BosPick_poll(dirty)) {
		if (BosGames_active()) { // เปิดเกม…'s Y: the usual search, its A answers (DESIGN §6.9b)
			if (BosGames_handleInput(now, dirty, false, tap_select) == BOSGAMES_SEARCH)
				BosGames_search(false, dirty);
			*dirty = true;
		} else if (Home_active() && HomeBos_active())
			HomeBos_handleInput(now, dirty, false);
		return result;
	}
	int bos_act = BosAction_poll(dirty);
	if (bos_act == 2) {
		result.screen = SCREEN_GAMESWITCHER;
		result.animdir = SLIDE_UP;
		return result;
	}
	if (bos_act == 1) {
		result.folderbgchanged = true;
		return result;
	}
	tap_start = PAD_tappedStart(now);
	artFetchPoll(now, dirty); // a cancelled fetch's art may have landed since


	// Home owns the D-pad, A and MENU (Y is its netplay launch, below); SELECT, START, the F keys and L1/R1 fall
	// through to the root's handlers below, and the list's own row actions (X, Y, A, the row moves) stay off.
	bool home = Home_active();
	if (BosGames_active()) { // Brick OS: เกม (DESIGN.md 6.3)
		BosGamesInput r = BosGames_handleInput(now, dirty, tap_menu, tap_select);
		tap_select = false; // เกม: SELECT is the cover/list switch, never the old Game Switcher shortcut
		if (r == BOSGAMES_OPTIONS) {
			Entry* e = BosGames_focusedGame();
			if (e)
				GameList_openContextMenuFor(e, false, false);
			*dirty = true;
			return result;
		}
		if (r == BOSGAMES_SWITCHER) {
			result.screen = SCREEN_GAMESWITCHER;
			GameSwitcher_resetSelection();
			result.animdir = SLIDE_UP;
			*dirty = true;
			return result;
		}
		if (r == BOSGAMES_SEARCH) {
			BosGames_search(false, dirty);
			return result;
		}
		if (r == BOSGAMES_HOME) {
			GameList_openTab(MENU_TAB_HOME, dirty);
			result.folderbgchanged = true;
			return result;
		}
		if (r == BOSGAMES_HANDLED) {
			if (stack->count > 1 && !startgame)
				result.animdir = SLIDE_LEFT; // a folder opened as a list
			return result;
		}
	}
	if (home && HomeBos_active()) {
		unsigned gen = MenuTabs_generation();
		HomeBosInput r = HomeBos_handleInput(now, dirty, tap_menu);
		if (r == HOMEBOS_SWITCHER) {
			result.screen = SCREEN_GAMESWITCHER;
			GameSwitcher_resetSelection();
			result.animdir = SLIDE_UP;
			*dirty = true;
			return result;
		}
		if (r == HOMEBOS_OPTIONS) {
			Entry* e = HomeBos_focusedGame();
			if (e)
				GameList_openContextMenuFor(e, false, true);
			*dirty = true;
			return result;
		}
		if (r == HOMEBOS_SEARCH) {
			if (BosGames_search(true, dirty))
				result.folderbgchanged = true;
			return result;
		}
		if (r == HOMEBOS_HANDLED) {
			if (MenuTabs_generation() != gen)
				result.folderbgchanged = true; // เกม opened the Consoles tab
			else if (stack->count > 1 && !startgame)
				result.animdir = SLIDE_LEFT; // Ports opened as a list
			return result;
		}
		tap_menu = false; // spent above
	}
	if (tap_select) { // SELECT: the Game Switcher
		result.screen = SCREEN_GAMESWITCHER;
		GameSwitcher_resetSelection();
		result.animdir = SLIDE_UP;
		*dirty = true;
		return result;
	}
	if (stack->count == 1 && tap_start) { // the same search as Y (DESIGN §6.4b)
		if (BosGames_search(!BosGames_active(), dirty))
			result.folderbgchanged = true;
	}
	return result;
}

// The main menu (the root: a tab's own list) or a game list (anything pushed over it). Before the stack exists
// (boot), the first list built is a root.
static bool atRoot(void) {
	return !stack || stack->count <= 1;
}

// Top of the first row (no arrow gutter: the rows fade at an edge instead, LIST_FADE_DIV): game lists right under
// their header; the main menu 12 dp below the tab row.
static int listTopAt(bool root) {
	int strip = BAR_HEIGHT; // the header / tab row (MenuTabs_renderRow's bar_h)
	return root ? strip + NX_DP(12) : strip;
}

// The rows' and the band's geometry (infoband_layout.c, host-tested), main menu and game lists alike: a fixed 26 dp
// band (18 dp line, 4 dp each side) with its bottom min(12 dp, the bar's ink top) inside the hint bar, and whole px
// rows (nxListFit at the PILL_SIZE pitch) filling the slot from the list top down to the band's top. Only the list top
// differs (listTopAt).
// The rows' pitch and text: the main menu's per device (ui_text_sizes.h), the game lists' the UI scale's.
static int listPitch(bool root) {
	return root ? (int)TextPx_for(MENU_LIST_PITCH, UIScale_deviceIndex(UI_DEVICE_NAME)) : SCALE1(PILL_SIZE);
}

static InfoBandLayout listLayoutFrom(int list_top, bool root, bool home) {
	int screen_h = screen ? screen->h : FIXED_HEIGHT;
	// the hint bar (UI_buttonHintBarTop). Layouts > Bottom bar and Extra info both hidden: nothing ever sits in its
	// row, so the List runs to the bottom edge. With Extra info shown the row stays, a game's info line moving into it,
	// so the rows don't jump between games with and without one
	bool no_bar = !MenuTabs_bottomBar() && !CFG_getExtraInfo();
	int bar_h = no_bar ? 0 : BAR_HEIGHT;
	// the bar's ink top: the padding over its centred BUTTON_SIZE icons, plus the glyphs' margin (host-tested)
	int overlap = no_bar ? 0 : InfoBand_overlap(NX_DP(12), InfoBand_hintInkTop(bar_h, SCALE1(BUTTON_SIZE)));
	InfoBandLayout l =
		InfoBand_fixedLayout(screen_h, bar_h, list_top, listPitch(root), NX_DP(18), NX_DP(4), overlap);
	if (home) {
		l.band_top = l.text_top;
		l.rows = InfoBand_listFit(l.band_top - list_top, listPitch(root), &l.row_h);
	}
	// The band paints no fade of its own, only its text: with the hints shown the bar's scrim is under it
	// and a game's info is off; hidden (Layouts > Bottom bar), the same rows and band, a game list keeping the bar's
	// scrim alone (renderHintScrim) with the info line moved into its row
	l.fill_bottom = l.band_top;
	return l;
}

static InfoBandLayout listLayoutAt(bool root) {
	return listLayoutFrom(listTopAt(root), root, false);
}

static InfoBandLayout listLayout(void) {
	return listLayoutAt(atRoot());
}

int GameList_rowCount(void) {
	return listLayout().rows;
}

int GameList_rowCountAt(bool root) {
	return listLayoutAt(root).rows;
}

int GameList_lookTab(void) {
	if (!stack || !top)
		return -1;
	if (stack->count == 1)
		return MenuTabs_current();
	if (stack->count == 2) // a hidden tab's list pushed over a tab
		for (int id = MENU_TAB_CONSOLES; id < MENU_TAB_COUNT; id++)
			if (exactMatch(top->path, (char*)MenuTabs_path((MenuTabId)id)))
				return id;
	return -1;
}

// The List's scroll fade (scroll_fade.h) in place of scroll arrows: the rows fade out over half a row (a row's
// LIST_FADE_DIV-th) at an edge with more rows past it, eased in (strong), as nx-mobile's titled pages. Not its main
// menu's 56 dp: here that reaches into the next row (the Brick's main-menu rows are 90 px, 56 dp is 120). The selection
// stays LIST_FADE_MARGIN rows clear of such an edge (ListWindow_keepMargin), so it never fades, nor its marquee.
#define LIST_FADE_DIV 2
#define LIST_FADE_MARGIN 1

void GameList_render(SDL_Surface* screen, int lastScreen,
					 IndicatorType show_setting, SDL_Surface* blackBG) {
	(void)lastScreen, (void)show_setting, (void)blackBG;
	if (BosGames_active())
		BosGames_render(screen); // เกม (DESIGN.md 6.2-6.4)
	else
		HomeBos_render(screen); // หน้าแรก (DESIGN.md 6.1)
}
