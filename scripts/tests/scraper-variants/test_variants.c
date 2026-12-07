// Host test for the Artwork Manager art variants: the variant-path helper
// (workspace/all/scraper/scraper_paths.c), the single-image compositor and
// its 256-colour save (workspace/all/scraper/scraper_compositor.c), and the
// "Optimize images" pass (workspace/all/scraper/scraper_optimize.c) and the
// per-.media "Reset artwork" delete (scraper_paths.c). Nothing
// is built for a device: the device TUs are compiled with the host SDL2 +
// SDL2_image and driven directly. The saved palette PNGs are read back with
// IMG_Load + SDL_ConvertSurfaceFormat, the way the menus load game art.
//
// SHARED_USERDATA_PATH resolves under the scratch card the test script bakes
// in with -DHOSTTEST_SDCARD (scripts/tests/hostplat/platform.h); the script
// passes that directory in.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <sys/stat.h>

#include "scraper_core.h"		// Scraper_variantPath, Scraper_deleteMediaArtwork, Scraper_deleteAllArtwork
#include "scraper_compositor.h" // Compositor_createSingle, Compositor_savePNG
#include "scraper_optimize.h"
#include "png_palette.h"
#include "utils.h" // mkdir_p

// api.c (the logger) is not linked into this host test.
void LOG_note(int level, const char* fmt, ...) {
	(void)level;
	va_list ap;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
}

static int failures = 0;
#define CHECK(cond, msg)                \
	do {                                \
		if (cond)                       \
			printf("ok   - %s\n", msg); \
		else {                          \
			printf("FAIL - %s\n", msg); \
			failures++;                 \
		}                               \
	} while (0)

// Write a solid-colour PNG so the compositor has real image dimensions to work
// with; no fixtures needed on disk.
static bool make_png(const char* path, int w, int h) {
	SDL_Surface* s = SDL_CreateRGBSurface(0, w, h, 32,
										  0x00FF0000, 0x0000FF00,
										  0x000000FF, 0xFF000000);
	if (!s)
		return false;
	SDL_FillRect(s, NULL, SDL_MapRGBA(s->format, 40, 120, 200, 255));
	int rc = IMG_SavePNG(s, path);
	SDL_FreeSurface(s);
	return rc == 0;
}

// A 32-bit PNG with a busy picture (far more than 256 colours) and, when
// `corners`, transparent corners: alpha 0 only (`soft` adds a translucent
// edge row too). Box art from ScreenScraper looks like this.
static bool make_art_png(const char* path, int w, int h, bool corners, bool soft) {
	SDL_Surface* s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
	if (!s)
		return false;
	Uint32* px = s->pixels;
	unsigned seed = 7;
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			seed = seed * 1103515245u + 12345u;
			Uint32 n = (seed >> 16) & 15;
			Uint32 a = 255;
			if (corners && (x < 8 || x >= w - 8) && (y < 8 || y >= h - 8))
				a = 0;
			if (soft && y == h - 1)
				a = 128;
			px[y * (s->pitch / 4) + x] = (a << 24) | (((x * 255 / w + n) & 255) << 16) |
										 (((y * 255 / h) & 255) << 8) | ((x ^ y) & 255);
		}
	int rc = IMG_SavePNG(s, path);
	SDL_FreeSurface(s);
	return rc == 0;
}

// A w x h PNG filled with one opaque colour, except that when `half_clear`
// the right half is fully transparent (a wheel logo on a clear background).
static bool make_solid_png(const char* path, int w, int h, Uint8 r, Uint8 g, Uint8 b, bool half_clear) {
	SDL_Surface* s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
	if (!s)
		return false;
	SDL_FillRect(s, NULL, SDL_MapRGBA(s->format, r, g, b, 255));
	if (half_clear) {
		SDL_Rect right = {w / 2, 0, w - w / 2, h};
		SDL_FillRect(s, &right, SDL_MapRGBA(s->format, 0, 0, 0, 0));
	}
	int rc = IMG_SavePNG(s, path);
	SDL_FreeSurface(s);
	return rc == 0;
}

// ARGB8888 pixel (x, y) of a surface already in that format.
static Uint32 pixel_at(SDL_Surface* s, int x, int y) {
	return ((Uint32*)s->pixels)[y * (s->pitch / 4) + x];
}

static long file_size(const char* path) {
	struct stat st;
	return stat(path, &st) == 0 ? (long)st.st_size : -1;
}

// IMG_Load + ARGB8888 conversion (what nextui, Game Tracker and RA Tools do)
// and the alpha of pixel (x, y); -1 on a load failure.
static int loaded_alpha(const char* path, int x, int y, int* w, int* h) {
	SDL_Surface* raw = IMG_Load(path);
	if (!raw)
		return -1;
	SDL_Surface* argb = SDL_ConvertSurfaceFormat(raw, SDL_PIXELFORMAT_ARGB8888, 0);
	SDL_FreeSurface(raw);
	if (!argb)
		return -1;
	*w = argb->w;
	*h = argb->h;
	Uint32 p = ((Uint32*)argb->pixels)[y * (argb->pitch / 4) + x];
	SDL_FreeSurface(argb);
	return (int)(p >> 24);
}

static bool in_list(const OptimizeList* l, const char* path) {
	for (int i = 0; i < l->count; i++)
		if (strcmp(l->paths[i], path) == 0)
			return true;
	return false;
}

static void write_byte(const char* path) {
	FILE* f = fopen(path, "wb");
	if (f) {
		fputs("x", f);
		fclose(f);
	}
}

int main(int argc, char** argv) {
	if (argc < 2) {
		fprintf(stderr, "usage: %s <tmpdir>\n", argv[0]);
		return 2;
	}
	const char* dir = argv[1];

	SDL_Init(0); // headless: no video, like run_headless_fetch

	// --- 1. Variant paths ---
	char vp[512];
	Scraper_variantPath("/a/b/.media/Game Name.png", "screenshot", vp, sizeof(vp));
	CHECK(strcmp(vp, "/a/b/.media/screenshot/Game Name.png") == 0,
		  "variantPath screenshot splices the subfolder");
	Scraper_variantPath("/a/b/.media/Game Name.png", "boxart", vp, sizeof(vp));
	CHECK(strcmp(vp, "/a/b/.media/boxart/Game Name.png") == 0,
		  "variantPath boxart splices the subfolder");
	Scraper_variantPath("/a/b/.media/Game.png", "mix", vp, sizeof(vp));
	CHECK(strcmp(vp, "/a/b/.media/mix/Game.png") == 0, "variantPath mix splices the subfolder");
	Scraper_variantPath("/a/b/.media/Game.png", NULL, vp, sizeof(vp));
	CHECK(strcmp(vp, "/a/b/.media/Game.png") == 0, "variantPath NULL -> the base path");
	Scraper_variantPath("/a/b/.media/Game.png", "", vp, sizeof(vp));
	CHECK(strcmp(vp, "/a/b/.media/Game.png") == 0, "variantPath \"\" -> the base path");
	Scraper_variantPath("Game.png", "screenshot", vp, sizeof(vp));
	CHECK(strcmp(vp, "screenshot/Game.png") == 0, "variantPath without a slash");

	// --- 2. Compositor_createSingle ---
	char land[512], port[512];
	snprintf(land, sizeof(land), "%s/land.png", dir);
	snprintf(port, sizeof(port), "%s/port.png", dir);
	if (!make_png(land, 800, 600) || !make_png(port, 300, 600)) {
		fprintf(stderr, "could not generate input PNGs (SDL2_image?)\n");
		return 2;
	}

	SDL_Surface* single_land = Compositor_createSingle(land);
	CHECK(single_land && single_land->w == 640 && single_land->h == 480,
		  "createSingle 800x600 -> 640x480 (fit, no padding)");
	if (single_land)
		SDL_FreeSurface(single_land);

	SDL_Surface* single_port = Compositor_createSingle(port);
	CHECK(single_port && single_port->w == 240 && single_port->h == 480,
		  "createSingle 300x600 -> 240x480 (aspect preserved)");
	if (single_port)
		SDL_FreeSurface(single_port);

	SDL_Surface* single_missing = Compositor_createSingle("/no/such/file.png");
	CHECK(single_missing == NULL, "createSingle nonexistent -> NULL");
	if (single_missing)
		SDL_FreeSurface(single_missing);

	// --- 3. Compositor_savePNG: a 256-colour PNG the menus load as before ---
	char art[512], saved[512];
	snprintf(art, sizeof(art), "%s/art.png", dir);
	snprintf(saved, sizeof(saved), "%s/out/boxart/art.png", dir);
	if (!make_art_png(art, 358, 480, true, false)) {
		fprintf(stderr, "could not generate the art PNG\n");
		return 2;
	}
	SDL_Surface* boxart = Compositor_createSingle(art);
	CHECK(boxart && Compositor_savePNG(boxart, saved), "savePNG writes the box art");
	if (boxart)
		SDL_FreeSurface(boxart);
	CHECK(PngPalette_isIndexedFile(saved), "savePNG output is an indexed (colour type 3) PNG");
	CHECK(file_size(saved) > 0 && file_size(saved) < file_size(art), "savePNG output is smaller than the 32-bit PNG");
	int lw = 0, lh = 0;
	CHECK(loaded_alpha(saved, 0, 0, &lw, &lh) == 0, "transparent corner loads with alpha 0 (tRNS single entry)");
	CHECK(lw == 358 && lh == 480, "saved art keeps its size");
	CHECK(loaded_alpha(saved, 100, 100, &lw, &lh) == 255, "picture pixels load opaque");
	char tmp_left[600];
	snprintf(tmp_left, sizeof(tmp_left), "%s.tmp", saved);
	CHECK(file_size(tmp_left) < 0, "no .tmp left behind");

	char soft[512], soft_saved[512];
	snprintf(soft, sizeof(soft), "%s/soft.png", dir);
	snprintf(soft_saved, sizeof(soft_saved), "%s/out/soft.png", dir);
	make_art_png(soft, 640, 480, true, true); // 640x480: createSingle keeps it 1:1
	SDL_Surface* soft_art = Compositor_createSingle(soft);
	CHECK(soft_art && Compositor_savePNG(soft_art, soft_saved), "savePNG writes art with translucent pixels");
	if (soft_art)
		SDL_FreeSurface(soft_art);
	int a_soft = loaded_alpha(soft_saved, 100, 479, &lw, &lh);
	CHECK(a_soft > 100 && a_soft < 160, "translucent pixels keep their alpha (tRNS expanded to RGBA)");
	CHECK(loaded_alpha(soft_saved, 0, 0, &lw, &lh) == 0, "and the transparent corner stays transparent");

	// --- 4. Optimize_collect: which files the pass touches ---
	char sys[600], p[900];
	snprintf(sys, sizeof(sys), "%s/Game Boy (GB)", ROMS_PATH);
	snprintf(p, sizeof(p), "%s/.media/screenshot", sys);
	mkdir_p(p);
	snprintf(p, sizeof(p), "%s/.media/boxart", sys);
	mkdir_p(p);
	snprintf(p, sizeof(p), "%s/Hacks/.media/screenshot", sys);
	mkdir_p(p);
	const char* kept_full[] = {"boxart2d", "wheel", "mix"}; // folders made here; only boxart2d is optimized
	for (size_t i = 0; i < sizeof(kept_full) / sizeof(kept_full[0]); i++) {
		snprintf(p, sizeof(p), "%s/.media/%s", sys, kept_full[i]);
		mkdir_p(p);
	}
	// The root .media/<name>.png is the user's own picture (Ports, hand-made art): never optimized.
	const char* want[] = {"/.media/screenshot/Game.png", "/.media/boxart/Game.png",
						  "/Hacks/.media/screenshot/Hack.png", "/.media/boxart/UPPER.PNG", "/.media/boxart2d/Game.png"};
	const char* skip[] = {"/.media/Game.png", "/Hacks/.media/Hack.png", "/.media/UPPER.PNG",
						  "/.media/bg.png", "/.media/bglist.png", "/.media/bg-1024.png", "/.media/notes.txt",
						  "/.media/screenshot/.hidden.png", "/.media/screenshot/Game.png.tmp",
						  "/.media/wheel/Game.png", "/.media/mix/Game.png"};
	for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
		snprintf(p, sizeof(p), "%s%s", sys, want[i]);
		write_byte(p);
	}
	for (size_t i = 0; i < sizeof(skip) / sizeof(skip[0]); i++) {
		snprintf(p, sizeof(p), "%s%s", sys, skip[i]);
		write_byte(p);
	}
	OptimizeList list;
	CHECK(Optimize_collect(ROMS_PATH, &list), "collect succeeds");
	bool all_wanted = true, none_skipped = true;
	for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
		snprintf(p, sizeof(p), "%s%s", sys, want[i]);
		all_wanted = all_wanted && in_list(&list, p);
	}
	for (size_t i = 0; i < sizeof(skip) / sizeof(skip[0]); i++) {
		snprintf(p, sizeof(p), "%s%s", sys, skip[i]);
		none_skipped = none_skipped && !in_list(&list, p);
	}
	CHECK(all_wanted, "collect finds screenshot, boxart and boxart2d art, nested game folders too");
	CHECK(none_skipped, "collect leaves the root .media pictures, backgrounds, non-PNGs, hidden and tmp files, and the full-colour wheel and mix out");
	CHECK(list.count == (int)(sizeof(want) / sizeof(want[0])), "collect lists nothing else");
	Optimize_freeList(&list);

	// --- 5. Optimize_file ---
	char game[900];
	snprintf(game, sizeof(game), "%s/.media/Game.png", sys);
	make_art_png(game, 640, 480, false, false);
	long before = file_size(game);
	long long saved_bytes = 0;
	CHECK(Optimize_file(game, &saved_bytes) == OPTIMIZE_DONE, "optimize converts a 32-bit PNG");
	long after = file_size(game);
	CHECK(after > 0 && after < before && saved_bytes == before - after, "optimize reports the bytes saved");
	CHECK(PngPalette_isIndexedFile(game), "optimized file is indexed");
	CHECK(loaded_alpha(game, 10, 10, &lw, &lh) == 255 && lw == 640 && lh == 480, "optimized file loads, same size");
	printf("     (640x480 busy art: %ld -> %ld bytes)\n", before, after);
	CHECK(Optimize_file(game, &saved_bytes) == OPTIMIZE_ALREADY, "a second pass skips it");

	snprintf(p, sizeof(p), "%s/.media/boxart/Game.png", sys); // the 1-byte placeholder: not a PNG
	CHECK(Optimize_file(p, &saved_bytes) == OPTIMIZE_FAILED, "an unreadable file fails");
	CHECK(file_size(p) == 1, "and is left as it was");

	// --- 6. Scraper_deleteMediaArtwork (Reset artwork, per .media) ---
	char reset_media[700];
	snprintf(reset_media, sizeof(reset_media), "%s/Reset (RS)/.media", ROMS_PATH);
	const char* variants[] = {"screenshot", "boxart", "boxart2d", "wheel", "mix"};
	for (size_t i = 0; i < sizeof(variants) / sizeof(variants[0]); i++) {
		snprintf(p, sizeof(p), "%s/%s", reset_media, variants[i]);
		mkdir_p(p);
		snprintf(p, sizeof(p), "%s/%s/Game.png", reset_media, variants[i]);
		write_byte(p);
	}
	snprintf(p, sizeof(p), "%s/boxart/Other.png", reset_media);
	write_byte(p);
	snprintf(p, sizeof(p), "%s/wheel/notes.txt", reset_media); // not a PNG: kept, so wheel/ stays
	write_byte(p);
	const char* root_kept[] = {"Game.png", "bg.png", "bglist.png"};
	for (size_t i = 0; i < sizeof(root_kept) / sizeof(root_kept[0]); i++) {
		snprintf(p, sizeof(p), "%s/%s", reset_media, root_kept[i]);
		write_byte(p);
	}
	CHECK(Scraper_deleteMediaArtwork(reset_media) == 6, "reset deletes every variant folder's PNGs");
	bool roots_kept = true;
	for (size_t i = 0; i < sizeof(root_kept) / sizeof(root_kept[0]); i++) {
		snprintf(p, sizeof(p), "%s/%s", reset_media, root_kept[i]);
		roots_kept = roots_kept && file_size(p) == 1;
	}
	CHECK(roots_kept, "reset keeps the root .media/Game.png, bg.png and bglist.png");
	bool emptied_gone = true;
	const char* emptied[] = {"screenshot", "boxart", "boxart2d", "mix"};
	for (size_t i = 0; i < sizeof(emptied) / sizeof(emptied[0]); i++) {
		snprintf(p, sizeof(p), "%s/%s", reset_media, emptied[i]);
		struct stat st;
		emptied_gone = emptied_gone && stat(p, &st) != 0;
	}
	CHECK(emptied_gone, "reset removes the emptied variant folders");
	snprintf(p, sizeof(p), "%s/wheel/notes.txt", reset_media);
	CHECK(file_size(p) == 1, "reset keeps non-PNG files, and their folder");
	snprintf(p, sizeof(p), "%s/Missing (MS)/.media", ROMS_PATH);
	CHECK(Scraper_deleteMediaArtwork(p) == 0, "reset of a missing .media deletes nothing");

	// --- 7. Scraper_deleteAllArtwork (Reset artwork, every Roms folder, nested game folders too) ---
	char all_root[700];
	snprintf(all_root, sizeof(all_root), "%s/resetall", dir);
	const char* all_deleted[] = {"/GB/.media/screenshot/Game.png", "/GB/Hacks/.media/screenshot/x.png",
								 "/GB/Hacks/Deep/.media/mix/y.png"};
	const char* all_kept[] = {"/GB/.media/Game.png", "/GB/Hacks/.media/Hack.png", "/GB/Hacks/.media/bg.png",
							  "/GB/.hidden/.media/screenshot/z.png"};
	for (size_t i = 0; i < sizeof(all_deleted) / sizeof(all_deleted[0]); i++) {
		snprintf(p, sizeof(p), "%s%s", all_root, all_deleted[i]);
		*strrchr(p, '/') = '\0';
		mkdir_p(p);
		snprintf(p, sizeof(p), "%s%s", all_root, all_deleted[i]);
		write_byte(p);
	}
	for (size_t i = 0; i < sizeof(all_kept) / sizeof(all_kept[0]); i++) {
		snprintf(p, sizeof(p), "%s%s", all_root, all_kept[i]);
		*strrchr(p, '/') = '\0';
		mkdir_p(p);
		snprintf(p, sizeof(p), "%s%s", all_root, all_kept[i]);
		write_byte(p);
	}
	CHECK(Scraper_deleteAllArtwork(all_root) == 3, "reset all deletes the variant PNGs at every depth");
	bool all_gone = true, all_kept_ok = true;
	for (size_t i = 0; i < sizeof(all_deleted) / sizeof(all_deleted[0]); i++) {
		snprintf(p, sizeof(p), "%s%s", all_root, all_deleted[i]);
		all_gone = all_gone && file_size(p) < 0;
	}
	for (size_t i = 0; i < sizeof(all_kept) / sizeof(all_kept[0]); i++) {
		snprintf(p, sizeof(p), "%s%s", all_root, all_kept[i]);
		all_kept_ok = all_kept_ok && file_size(p) == 1;
	}
	CHECK(all_gone, "reset all clears a nested game folder's .media/screenshot/ (and deeper)");
	CHECK(all_kept_ok, "reset all keeps the root .media pictures at any depth, and skips hidden folders");
	snprintf(p, sizeof(p), "%s/missing", dir);
	CHECK(Scraper_deleteAllArtwork(p) == 0, "reset all of a missing Roms folder deletes nothing");

	printf("%s\n", failures ? "FAILED" : "ALL PASSED");
	return failures ? 1 : 0;
}
