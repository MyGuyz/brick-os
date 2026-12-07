// scraper.elf: the headless work behind Settings › ภาพปก (DESIGN §6.7d). Settings draws the pages; this program
// fetches one game's pictures (--fetch, run by artd.sh and fetchart.sh) and runs the page's tools.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <stdbool.h>

#include "defines.h"
#include "api.h"
#include "utils.h"

#include "scraper_api.h"
#include "scraper_names.h"
#include "scraper_systems.h"
#include "scraper_core.h"
#include "scraper_fetch.h"
#include "scraper_scan.h"
#include "scraper_optimize.h"

#define MAX_SYSTEMS 128

// The ScreenScraper account Settings saved (used by --userinfo).
static void loadCredentials(void) {
	char user[64] = "", pass[128] = "";
	getFile(creds_user_path(), user, sizeof(user));
	getFile(creds_pass_path(), pass, sizeof(pass));
	char* nl;
	if ((nl = strchr(user, '\n')))
		*nl = '\0';
	if ((nl = strchr(pass, '\n')))
		*nl = '\0';
	ScraperAPI_setUserCredentials(user, pass);
}

typedef struct {
	char name[256];	   // Display name (e.g. "Game Boy Advance")
	char tag[64];	   // Tag extracted from folder (e.g. "GBA")
	char path[512];	   // Full path to ROM directory
	int system_id;	   // ScreenScraper system ID
	int rom_count;	   // Total ROMs
	int scraped_count; // ROMs with a screenshot or a box art
	bool supported;	   // tag known to ScreenScraper (system_id >= 0)
} SystemEntry;

typedef struct {
	char filename[256];	 // ROM filename (basename; folder games: the .cue/.m3u)
	char path[512];		 // Full path to ROM file
	char label[256];	 // Display name, relative to the system folder
	char art_png[512];	 // .media/<name>.png (nextui ROM_mediaArtPath): the base the variant paths derive from
	bool has_artwork;	 // a screenshot or a box art
	bool has_screenshot; // Whether the .media/screenshot/ variant exists
	bool has_boxart;	 // Whether the .media/boxart/ variant exists
} ROMEntry;

static SystemEntry systems[MAX_SYSTEMS];
static int system_count = 0;

// grows as a system is scanned (no fixed cap: big arcade sets have thousands)
static ROMEntry* roms = NULL;
static int roms_cap = 0;
static int rom_count = 0;

// ============================================
// System Scanner
// ============================================

typedef struct {
	int roms;
	int scraped;
} GameCounts;

static bool count_game_cb(const ScanGame* g, void* ud) {
	GameCounts* c = ud;
	c->roms++;
	// each picture as a .png, or a .jpg/.jpeg of the same name (the companion app's art)
	char variant[512];
	Scraper_variantPath(g->art_png, "screenshot", variant, sizeof(variant));
	bool has_screenshot = ROM_artExists(variant, sizeof(variant));
	Scraper_variantPath(g->art_png, "boxart", variant, sizeof(variant));
	bool has_boxart = ROM_artExists(variant, sizeof(variant));
	if (has_screenshot || has_boxart)
		c->scraped++;
	return true;
}

// Count games the way nextui lists them (any non-hidden file, folder games
// as one, nested folders included) and how many have a screenshot or a box art.
static GameCounts countGames(const char* dirpath) {
	GameCounts c = {0, 0};
	Scan_walk(dirpath, count_game_cb, &c);
	return c;
}

// Folders that hold standalone games rather than one console's ROMs: there is
// no ScreenScraper system to query, so they are left out of the Library rather
// than listed as unsupported. nextui's "Fetch Artwork" excludes the same tags.
static bool isLibraryExcludedTag(const char* tag) {
	static const char* excluded[] = {"PORTS", "CUSTOM", "EXTRAS", NULL};
	for (int i = 0; excluded[i]; i++)
		if (strcasecmp(tag, excluded[i]) == 0)
			return true;
	return false;
}

static int systemCompare(const void* a, const void* b) {
	return strcasecmp(((const SystemEntry*)a)->name, ((const SystemEntry*)b)->name);
}

static void scanSystems(void) {
	system_count = 0;
	DIR* dir = opendir(ROMS_PATH);
	if (!dir)
		return;

	struct dirent* entry;
	while ((entry = readdir(dir)) != NULL && system_count < MAX_SYSTEMS) {
		if (entry->d_name[0] == '.')
			continue;
		if (entry->d_type != DT_DIR)
			continue;

		char tag[64];
		Scraper_extractTag(entry->d_name, tag, sizeof(tag));
		if (tag[0] == '\0' || isLibraryExcludedTag(tag))
			continue;

		// Unknown tags stay in the list, marked unsupported, so a folder that
		// cannot be scraped is visible instead of silently missing.
		int sid = ScraperSystems_getId(tag);

		SystemEntry* sys = &systems[system_count];
		Scraper_extractDisplayName(entry->d_name, sys->name, sizeof(sys->name));
		snprintf(sys->tag, sizeof(sys->tag), "%s", tag);
		snprintf(sys->path, sizeof(sys->path), "%s/%s", ROMS_PATH, entry->d_name);
		sys->system_id = sid;
		sys->supported = sid >= 0;
		GameCounts counts = countGames(sys->path);
		sys->rom_count = counts.roms;
		sys->scraped_count = counts.scraped;

		if (sys->rom_count > 0)
			system_count++;
	}
	closedir(dir);

	qsort(systems, system_count, sizeof(SystemEntry), systemCompare);
}

// ============================================
// ROM Scanner
// ============================================

static int romCompare(const void* a, const void* b) {
	return strcasecmp(((const ROMEntry*)a)->label, ((const ROMEntry*)b)->label);
}

// ---- map.txt display aliases (nextui "Rename Rom") ----------------------
// nextui shows a game's map.txt alias in place of its filename. The alias
// lives in <entry's parent dir>/map.txt keyed by the basename nextui lists:
// the filename (with extension) for a flat game, the folder name for a
// folder game. Scan_walk emits a directory's games together, so a single-slot
// cache reads each map.txt at most a handful of times per scan.

typedef struct {
	char* key;
	char* val;
} MapAlias;

static char map_cache_dir[512] = "";
static MapAlias* map_cache = NULL;
static int map_cache_count = 0;

static void mapCacheFree(void) {
	for (int i = 0; i < map_cache_count; i++) {
		free(map_cache[i].key);
		free(map_cache[i].val);
	}
	free(map_cache);
	map_cache = NULL;
	map_cache_count = 0;
	map_cache_dir[0] = '\0';
}

// Load <dir>/map.txt into the cache (no-op if <dir> is already cached, even
// when it had no map.txt — the empty result is cached too).
static void mapCacheLoad(const char* dir) {
	if (strcmp(dir, map_cache_dir) == 0)
		return;
	mapCacheFree();
	snprintf(map_cache_dir, sizeof(map_cache_dir), "%s", dir);

	char path[600];
	snprintf(path, sizeof(path), "%s/map.txt", dir);
	FILE* f = fopen(path, "r");
	if (!f)
		return;

	int cap = 0;
	char line[MAX_PATH];
	while (fgets(line, sizeof(line), f)) {
		char* nl = strpbrk(line, "\r\n");
		if (nl)
			*nl = '\0';
		char* tab = strchr(line, '\t');
		if (!tab)
			continue;
		*tab = '\0';
		if (line[0] == '\0')
			continue;
		if (map_cache_count == cap) {
			int ncap = cap ? cap * 2 : 64;
			MapAlias* grown = realloc(map_cache, ncap * sizeof(*grown));
			if (!grown)
				break;
			map_cache = grown;
			cap = ncap;
		}
		map_cache[map_cache_count].key = strdup(line);
		map_cache[map_cache_count].val = strdup(tab + 1);
		map_cache_count++;
	}
	fclose(f);
}

static const char* mapAliasFor(const char* dir, const char* key) {
	mapCacheLoad(dir);
	for (int i = 0; i < map_cache_count; i++)
		if (strcmp(map_cache[i].key, key) == 0)
			return map_cache[i].val;
	return NULL;
}

static void refreshRomArt(ROMEntry* rom);

static bool scan_rom_cb(const ScanGame* g, void* ud) {
	(void)ud;
	if (rom_count >= roms_cap) {
		int ncap = roms_cap ? roms_cap * 2 : 512;
		ROMEntry* grown = realloc(roms, (size_t)ncap * sizeof(ROMEntry));
		if (!grown) {
			LOG_error("Scraper: out of memory at %d ROMs, the list is cut short\n", rom_count);
			return false;
		}
		roms = grown;
		roms_cap = ncap;
	}
	ROMEntry* rom = &roms[rom_count++];
	snprintf(rom->filename, sizeof(rom->filename), "%s", g->filename);
	snprintf(rom->path, sizeof(rom->path), "%s", g->path);
	// Show the map.txt alias (nextui "Rename Rom") when the game has one,
	// otherwise the filename-derived label — matching the main game list.
	char map_dir[SCAN_PATH_MAX], map_key[SCAN_NAME_MAX];
	Scraper_mapKeyForGame(g, map_dir, sizeof(map_dir), map_key, sizeof(map_key));
	const char* alias = mapAliasFor(map_dir, map_key);
	snprintf(rom->label, sizeof(rom->label), "%s", (alias && alias[0]) ? alias : g->label);
	snprintf(rom->art_png, sizeof(rom->art_png), "%s", g->art_png);
	refreshRomArt(rom);
	return true;
}

static void refreshRomArt(ROMEntry* rom) {
	// A screenshot or a box art under .media/<variant>/ (a .jpg of the same name counts like the .png).
	char variant[512];
	Scraper_variantPath(rom->art_png, "screenshot", variant, sizeof(variant));
	rom->has_screenshot = ROM_artExists(variant, sizeof(variant));
	Scraper_variantPath(rom->art_png, "boxart", variant, sizeof(variant));
	rom->has_boxart = ROM_artExists(variant, sizeof(variant));
	rom->has_artwork = rom->has_screenshot || rom->has_boxart;
}

static void scanROMs(SystemEntry* sys) {
	rom_count = 0;
	Scan_walk(sys->path, scan_rom_cb, NULL);
	mapCacheFree(); // release the last directory's map.txt
	qsort(roms, rom_count, sizeof(ROMEntry), romCompare);
}

// scraper.elf --scan: print the Library as Settings › ภาพปก lists it
// (system, tag, support, art/total) and every game it would queue. Headless,
// no video; for bug reports and device tests.
static int run_headless_scan(void) {
	scanSystems();
	for (int i = 0; i < system_count; i++) {
		SystemEntry* sys = &systems[i];
		printf("system\t%s\t(%s)\t%s\t%d/%d\n", sys->name, sys->tag,
			   sys->supported ? "supported" : "unsupported",
			   sys->scraped_count, sys->rom_count);
		if (!sys->supported)
			continue;
		scanROMs(sys);
		for (int r = 0; r < rom_count; r++) {
			// Trailing column reports variant completeness (issue 4): the same
			// wording the game list shows, or "-" when nothing is scraped yet.
			const char* completeness = roms[r].has_screenshot && roms[r].has_boxart ? "Done"
									 : roms[r].has_boxart											? "No screenshot"
									 : roms[r].has_screenshot										? "No box art"
																									: NULL;
			printf("game\t%s\t%s\t%s\t%s\t%s\n", sys->tag, roms[r].label,
				   roms[r].has_artwork ? "art" : "none", roms[r].path,
				   completeness ? completeness : "-");
		}
	}
	return 0;
}

// Headless modes for Settings › ภาพปก (DESIGN §6.7d), which draws the pages and leaves the work to this program.
// --caps: "devkey=0|1". --userinfo: "<requests today> <max>" (needs a key and an account; "0 0" when it fails).
// --reset: deletes the downloaded pictures, prints the count. --optimize <status>: Optimize images, writing
// "<done> <total>" to the status file after each picture; touch <status>.stop to stop it.
static int run_headless_tool(const char* mode, const char* status) {
	SDL_Init(0);
	ScraperAPI_init();
	if (!strcmp(mode, "--caps")) {
		printf("devkey=%d\n", ScraperAPI_hasDevKey() ? 1 : 0);
		return 0;
	}
	if (!strcmp(mode, "--userinfo")) {
		loadCredentials();
		ScraperUserInfo u = {0};
		if (ScraperAPI_hasDevKey() && ScraperAPI_hasUserCredentials())
			u = ScraperAPI_fetchUserInfo();
		printf("%d %d\n", u.valid ? u.requests_today : 0, u.valid ? u.max_requests_per_day : 0);
		return 0;
	}
	if (!strcmp(mode, "--reset")) {
		printf("%d\n", Scraper_deleteAllArtwork(ROMS_PATH));
		return 0;
	}
	if (!strcmp(mode, "--optimize") && status) {
		OptimizeList list = {0};
		if (!Optimize_collect(ROMS_PATH, &list))
			return 1;
		char stop[MAX_PATH], line[64];
		snprintf(stop, sizeof(stop), "%s.stop", status);
		for (int i = 0; i < list.count && !exists(stop); i++) {
			long long saved = 0;
			Optimize_file(list.paths[i], &saved);
			snprintf(line, sizeof(line), "%d %d", i + 1, list.count);
			putFile((char*)status, line);
		}
		snprintf(line, sizeof(line), "%d %d", list.count, list.count);
		if (!list.count)
			putFile((char*)status, "0 0");
		Optimize_freeList(&list);
		return 0;
	}
	return 2;
}

int main(int argc, char* argv[]) {
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--caps") || !strcmp(argv[i], "--userinfo") || !strcmp(argv[i], "--reset") ||
			!strcmp(argv[i], "--optimize"))
			return run_headless_tool(argv[i], i + 1 < argc ? argv[i + 1] : NULL);
		if (strcmp(argv[i], "--fetch") == 0)
			return run_headless_fetch(argc, argv);
		if (strcmp(argv[i], "--scan") == 0)
			return run_headless_scan();
	}
	fprintf(stderr, "usage: scraper.elf --fetch ... | --scan | --caps | --userinfo | --reset | --optimize <status>\n");
	return 2;
}
