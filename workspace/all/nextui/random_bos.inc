// สุ่มเกม v4 (DESIGN.md 6.12): a page of Home. Step 1 is เกม's console wheel (with ทุกเครื่อง first); step 2 a slow
// gacha spin over 12 games of the scope; step 3 the stop (flash, punch, confetti, the name rising); step 4 the loading
// scene into the game. Everything that moves is a GPU sprite over a page drawn once a step (bars, "กำลังสุ่ม…"), so a
// frame of motion costs the CPU almost nothing and nothing is drawn once it has stopped. Included at the end of
// home_bos.c, after bos_games.inc (its console list, wheel and caption helpers).

#define RND_SCOPE_PATH USERDATA_PATH "/bos_random_scope.txt" // the slot chosen: a console folder, FAV_PATH, none = ทุกเครื่อง
#define RND_UNIQ 12				   // games on the reel (over and over): only their covers are loaded
#define RND_PASS 42				   // covers it passes
#define RND_FIRST 2				   // the reel starts here: two covers already on its left
#define RND_LAND (RND_FIRST + RND_PASS)
#define RND_REEL (RND_LAND + 3)
#define RND_SPIN_MS 6500		   // out-quart: ~25 covers a second at first, the last ones creep in
#define RND_SPIN_LESS_MS 1500	   // ภาพเคลื่อนไหว น้อย
#define RND_SKIP_MS 600			   // A while it spins: to the end in this long
#define RND_DONE_MS 2600		   // the stop's motion (flash, punch, bursts, confetti, the name) is over by then
#define RND_LOAD_MS 1200		   // the loading scene, then the game
#define RND_CW 560				   // the centre cover
#define RND_CH 420
#define RND_CONF 90 // confetti pieces at most

enum { RND_PICK, RND_SPIN, RND_DONE, RND_LOAD };

static int rnd_step;
static Directory** rnd_dirs; // one per bg_cons slot, read once
static Entry** rnd_pool;	 // the games of the scope
static int rnd_npool, rnd_cap;
static int rnd_scope = -1;	 // a bg_cons index, -1 ทุกเครื่อง
// step 1: the wheel's slots (a bg_cons index, -1 ทุกเครื่อง), the one chosen, and its spring
static int* rnd_slots;
static int rnd_nslots, rnd_wsel, rnd_all_games, rnd_all_cons;
static float rnd_wpos, rnd_wvel;
static uint32_t rnd_wlast, rnd_wstart;
// step 2
static Entry* rnd_uniq[RND_UNIQ];
static int rnd_nuniq;
static Entry* rnd_reel[RND_REEL];
static uint32_t rnd_rgb[RND_UNIQ]; // each game's glow colour (its cover's average), 0: not known yet
static float rnd_pos, rnd_skip_from, rnd_glow[3];
static uint32_t rnd_t0, rnd_skip_t0, rnd_pulse_t0, rnd_frame_t;
static int rnd_tick;
static char rnd_prev[MAX_PATH]; // never the same game twice in a row
static bool rnd_from_lib;		// opened from แอปทั้งหมด: B goes back there
// step 3, 4
static uint32_t rnd_stop_t0, rnd_load_t0;
static int rnd_bursts;
static struct {
	float x, y, vx, vy, ph, life;
	uint32_t rgb;
	int sz;
} rnd_conf[RND_CONF];
static int rnd_nconf;
// sprites made once: white (lines, flash, confetti), the glow, the pulse ring, a cover's placeholder, the captions
static SDL_Surface *rnd_white, *rnd_glowpic, *rnd_ring, *rnd_ph, *rnd_name, *rnd_meta, *rnd_card, *rnd_bar, *rnd_tip;
// the background: an 8 x 8 picture in the cover's dark colour under the page (seen through its clear pixels), and the
// light rays behind the cover once it stops, made a frame at a time while it spins (the GPU can't turn a sprite: 15
// pictures, 2 degrees apart, cover the 30 degrees between two of the 12 rays)
#define RND_RAYS 15
static SDL_Surface *rnd_bgpix, *rnd_rays[RND_RAYS];
static uint32_t rnd_bgrgb = 0xFFFFFFFF; // the colour rnd_bgpix holds (none yet)

static void rndFreePics(void) {
	SDL_Surface** all[] = {&rnd_name, &rnd_meta, &rnd_card, &rnd_tip};
	for (int i = 0; i < 4; i++) {
		GFX_freeSurfaceAndTexture(*all[i]);
		*all[i] = NULL;
	}
}

static void rndFree(void) {
	if (rnd_dirs) {
		for (int i = 0; i < bg_ncons; i++)
			if (rnd_dirs[i])
				Directory_free(rnd_dirs[i]);
		free(rnd_dirs);
	}
	rnd_dirs = NULL;
	free(rnd_pool);
	rnd_pool = NULL;
	rnd_npool = rnd_cap = 0;
	free(rnd_slots);
	rnd_slots = NULL;
	rnd_nslots = 0;
	rnd_nuniq = 0;
	rndFreePics();
}

static void rndClose(void) {
	for (int i = 0; i < RND_RAYS; i++) { // the rays and the background are only this page's: 4 MB
		GFX_freeSurfaceAndTexture(rnd_rays[i]);
		rnd_rays[i] = NULL;
	}
	GFX_freeSurfaceAndTexture(rnd_bgpix);
	rnd_bgpix = NULL;
	rnd_bgrgb = 0xFFFFFFFF;
	rnd = false;
	rnd_step = RND_PICK;
	rnd_t0 = rnd_wstart = 0;
	rndFree();
}

static void rndAdd(Entry* e) {
	if (rnd_npool == rnd_cap) {
		int cap = rnd_cap ? rnd_cap * 2 : 256;
		Entry** p = realloc(rnd_pool, (size_t)cap * sizeof(Entry*));
		if (!p)
			return;
		rnd_pool = p;
		rnd_cap = cap;
	}
	rnd_pool[rnd_npool++] = e;
}

// a slot's games, read once: ROMs only (no folders, no other OSes' art folders or lists, as bgLoadGames)
static Directory* rndDir(int i) {
	if (rnd_dirs[i] || bg_cons[i].count == 0)
		return rnd_dirs[i];
	Directory* d = Directory_new(bg_cons[i].path, 0);
	if (d && d->entries) {
		Array* a = d->entries;
		int w = 0;
		for (int k = 0; k < a->count; k++) {
			Entry* e = a->items[k];
			const char* base = strrchr(e->path, '/');
			base = base ? base + 1 : e->path;
			if (e->type != ENTRY_ROM || !strncasecmp(base, "miyoogamelist", 13))
				Entry_free(e);
			else
				a->items[w++] = e;
		}
		a->count = w;
	}
	rnd_dirs[i] = d;
	return d;
}

static void rndBuildPool(void) {
	rnd_npool = 0;
	for (int i = 0; i < bg_ncons; i++) {
		if (rnd_scope >= 0 ? i != rnd_scope : bg_cons[i].fav) // ทุกเครื่อง: every console (favourites are in them)
			continue;
		Directory* d = rndDir(i);
		for (int k = 0; d && d->entries && k < d->entries->count; k++)
			rndAdd(d->entries->items[k]);
	}
}

static bool rndRecent(const char* path) { // in เล่นต่อ: played lately
	for (int i = 0; i < ncards; i++)
		if (!strcmp(cards[i].entry->path, path))
			return true;
	return false;
}

// the game it lands on: not the last one, and one not played lately when there is one
static Entry* rndPick(void) {
	Entry* best = NULL;
	for (int t = 0; t < 40 && rnd_npool > 0; t++) {
		Entry* e = rnd_pool[rand() % rnd_npool];
		if (rnd_npool > 1 && !strcmp(e->path, rnd_prev))
			continue;
		best = e;
		if (!rndRecent(e->path))
			break;
	}
	return best;
}

static int rndMotion(void) { // ภาพเคลื่อนไหว: 0 เต็ม, 1 น้อย, 2 ปิด
	int m = BOS_motionMs(1000);
	return m <= 0 ? 2 : m < 1000 ? 1 : 0;
}

static int rndLoadMs(void) { // the loading scene: 1.2 s, 0.7 s on ภาพเคลื่อนไหว น้อย
	return rndMotion() == 0 ? RND_LOAD_MS : 700;
}

static void rndStop(void) {
	rnd_step = RND_DONE;
	rnd_pos = RND_LAND;
	rnd_t0 = rnd_skip_t0 = 0;
	uint32_t now = SDL_GetTicks();
	rnd_stop_t0 = now ? now : 1;
	rnd_bursts = 0;
	rnd_nconf = 0;
	rndFreePics();
	if (rndMotion() < 2)
		BOS_sfx(BOS_SFX_WIN);
}

// a new spin of the scope: the game is picked now, so the slowdown always lands on it
static bool rndSpin(void) {
	Entry* got = rndPick();
	if (!got)
		return false;
	snprintf(rnd_prev, sizeof(rnd_prev), "%s", got->path);
	// 12 games: the picked one and others of the scope, each once, in a random order
	rnd_nuniq = 0;
	rnd_uniq[rnd_nuniq++] = got;
	for (int t = 0; t < 200 && rnd_nuniq < RND_UNIQ && rnd_nuniq < rnd_npool; t++) {
		Entry* e = rnd_pool[rand() % rnd_npool];
		bool dup = false;
		for (int k = 0; k < rnd_nuniq && !dup; k++)
			dup = rnd_uniq[k] == e;
		if (!dup)
			rnd_uniq[rnd_nuniq++] = e;
	}
	for (int k = rnd_nuniq - 1; k > 0; k--) {
		int j = rand() % (k + 1);
		Entry* t = rnd_uniq[k];
		rnd_uniq[k] = rnd_uniq[j];
		rnd_uniq[j] = t;
	}
	int g = 0;
	for (int k = 0; k < rnd_nuniq; k++)
		if (rnd_uniq[k] == got)
			g = k;
	int off = ((g - RND_LAND) % rnd_nuniq + rnd_nuniq) % rnd_nuniq; // reel[LAND] is the picked one
	for (int i = 0; i < RND_REEL; i++)
		rnd_reel[i] = rnd_uniq[(i + off) % rnd_nuniq];
	memset(rnd_rgb, 0, sizeof(rnd_rgb));
	rnd_glow[0] = rnd_glow[1] = rnd_glow[2] = 0;
	rnd_tick = RND_FIRST;
	rnd_skip_t0 = rnd_pulse_t0 = rnd_frame_t = 0;
	if (rndMotion() == 2) { // ปิด: the game at once
		rndStop();
		return true;
	}
	rnd_step = RND_SPIN;
	rnd_pos = RND_FIRST;
	rnd_t0 = SDL_GetTicks();
	if (!rnd_t0)
		rnd_t0 = 1;
	rndFreePics();
	return true;
}

static void rndScopeSave(void) {
	FILE* f = fopen(RND_SCOPE_PATH, "w");
	if (f) {
		if (rnd_scope >= 0)
			fprintf(f, "%s\n", bg_cons[rnd_scope].path);
		fclose(f);
	}
}

// the wheel's slots: ทุกเครื่อง, ★ รายการโปรด, the consoles A–Z; none without games
static void rndSlots(void) {
	free(rnd_slots);
	rnd_slots = calloc((size_t)bg_ncons + 1, sizeof(int));
	rnd_nslots = rnd_all_games = rnd_all_cons = 0;
	if (!rnd_slots)
		return;
	for (int i = 0; i < bg_ncons; i++)
		if (!bg_cons[i].fav && bg_cons[i].count != 0) {
			rnd_all_cons++;
			rnd_all_games += bg_cons[i].count > 0 ? bg_cons[i].count : 0;
		}
	if (rnd_all_cons > 0)
		rnd_slots[rnd_nslots++] = -1;
	for (int i = 0; i < bg_ncons; i++)
		if (bg_cons[i].count != 0)
			rnd_slots[rnd_nslots++] = i;
}

static BgConsole* rndSlotCons(int k) {
	return rnd_slots[k] < 0 ? NULL : &bg_cons[rnd_slots[k]];
}

static void rndOpen(void) {
	if (!bg_built)
		bgBuild();
	rndFree();
	rnd_dirs = calloc((size_t)bg_ncons + 1, sizeof(Directory*));
	if (!rnd_dirs)
		return;
	rndSlots();
	char want[MAX_PATH] = "";
	FILE* f = fopen(RND_SCOPE_PATH, "r");
	if (f) {
		if (fgets(want, sizeof(want), f))
			want[strcspn(want, "\r\n")] = '\0';
		fclose(f);
	}
	rnd_wsel = 0;
	for (int k = 0; want[0] && k < rnd_nslots; k++)
		if (rnd_slots[k] >= 0 && !strcmp(bg_cons[rnd_slots[k]].path, want))
			rnd_wsel = k;
	rnd_wpos = (float)rnd_wsel;
	rnd_wvel = 0;
	rnd_wstart = rnd_wlast = 0;
	srand((unsigned)time(NULL) ^ SDL_GetTicks());
	rnd = true;
	rnd_step = RND_PICK;
	rnd_from_lib = lib;
	lib = false;
}

// A สุ่มเลย (or L1 R1 on step 3): the slot k becomes the scope, remembered, and it spins
static void rndChoose(int k) {
	if (rnd_nslots == 0)
		return;
	rnd_wsel = (k % rnd_nslots + rnd_nslots) % rnd_nslots;
	rnd_wpos = (float)rnd_wsel;
	rnd_wstart = 0;
	rnd_scope = rnd_slots[rnd_wsel];
	rndScopeSave();
	rndBuildPool();
	if (!rndSpin())
		rnd_step = RND_PICK;
}

static bool rndAnimating(void) {
	if (!rnd)
		return false;
	if (rnd_step == RND_PICK)
		return rnd_wstart != 0;
	if (rnd_step == RND_DONE)
		return rnd_nconf > 0 || SDL_GetTicks() - rnd_stop_t0 < RND_DONE_MS;
	return true;
}

// ---- the sprites ----
static SDL_Surface* rndSurf(int w, int h) {
	SDL_Surface* d = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
	if (d)
		SDL_SetSurfaceBlendMode(d, SDL_BLENDMODE_BLEND);
	return d;
}

static void rndMakeStatic(void) {
	if (!rnd_white && (rnd_white = rndSurf(8, 8)))
		SDL_FillRect(rnd_white, NULL, 0xFFFFFFFF);
	if (!rnd_glowpic && (rnd_glowpic = rndSurf(128, 128))) { // white, its alpha falling off from the middle (smooth)
		for (int y = 0; y < 128; y++) {
			uint32_t* row = (uint32_t*)((uint8_t*)rnd_glowpic->pixels + y * rnd_glowpic->pitch);
			for (int x = 0; x < 128; x++) {
				float dx = (x + 0.5f - 64) / 64, dy = (y + 0.5f - 64) / 64, d = sqrtf(dx * dx + dy * dy);
				float k = d >= 1 ? 0 : (1 - d) * (1 - d);
				row[x] = ((uint32_t)(k * 255 + 0.5f) << 24) | 0xFFFFFF;
			}
		}
	}
	int cw = BOS_px(RND_CW), ch = BOS_px(RND_CH), r = BOS_px(24), q = BOS_px(8);
	if (!rnd_ring)
		rnd_ring = carShape(cw + 2 * q, ch + 2 * q, r + q, BOS_px(5), 0xFFFFFF);
	if (!rnd_ph)
		rnd_ph = carShape(cw, ch, r, 0, BOS_theme()->surface);
	if (!rnd_bar)
		rnd_bar = carShape(BOS_px(500), BOS_px(10), BOS_px(5), 0, 0x30D158);
	if (!rnd_bgpix)
		rnd_bgpix = rndSurf(8, 8);
}

// one picture of the rays a call (cheap enough for a frame): 12 soft rays from the middle, turned by i * 2 degrees
static void rndMakeRays(void) {
	for (int i = 0; i < RND_RAYS; i++) {
		if (rnd_rays[i])
			continue;
		SDL_Surface* d = rndSurf(256, 256);
		if (!d)
			return;
		float turn = i * (float)M_PI / 90;
		for (int y = 0; y < 256; y++) {
			uint32_t* row = (uint32_t*)((uint8_t*)d->pixels + y * d->pitch);
			for (int x = 0; x < 256; x++) {
				float dx = (x + 0.5f - 128) / 128, dy = (y + 0.5f - 128) / 128, r = sqrtf(dx * dx + dy * dy);
				float k = 0;
				if (r < 1 && r > 0.02f) {
					float v = 0.5f + 0.5f * cosf(12 * (atan2f(dy, dx) + turn));
					k = v * v * v * (1 - r) * (1 - r) * fminf(1, r * 4);
				}
				row[x] = ((uint32_t)(k * 255 + 0.5f) << 24) | 0xFFFFFF;
			}
		}
		rnd_rays[i] = d;
		return;
	}
}

// the page's own background colour made clear in r, so what is under the page (rnd_bgpix) shows through it
static void rndClearBg(SDL_Surface* s, SDL_Rect r) {
	uint32_t bg = BOS_map(s, BOS_theme()->bg);
	SDL_Rect all = {0, 0, s->w, s->h};
	if (s->format->format != SDL_PIXELFORMAT_ARGB8888 || !SDL_IntersectRect(&r, &all, &r))
		return;
	for (int y = r.y; y < r.y + r.h; y++) {
		uint32_t* row = (uint32_t*)((uint8_t*)s->pixels + y * s->pitch);
		for (int x = r.x; x < r.x + r.w; x++)
			if (row[x] == bg)
				row[x] = 0;
	}
}

// under the page: the whole screen in c (a dark colour of the cover)
static void rndBackground(SDL_Surface* s, uint32_t c) {
	if (!rnd_bgpix)
		return;
	if (c != rnd_bgrgb) {
		SDL_FillRect(rnd_bgpix, NULL, 0xFF000000 | c);
		PLAT_textureRefresh(rnd_bgpix);
		rnd_bgrgb = c;
	}
	SDL_Texture* t = PLAT_textureForSurface(rnd_bgpix);
	if (t)
		PLAT_spriteAddUnder(t, NULL, &(SDL_Rect){0, 0, s->w, s->h}, 255, NULL);
}

static SDL_Texture* rndTex(SDL_Surface* p) {
	return p ? PLAT_textureForSurface(p) : NULL;
}

static void rndSprite(SDL_Surface* p, SDL_Rect b, float a, float shade) {
	SDL_Texture* t = rndTex(p);
	if (!t || a <= 0 || b.w <= 0 || b.h <= 0)
		return;
	a = a > 1 ? 1 : a;
	shade = shade > 1 ? 1 : shade < 0 ? 0 : shade;
	PLAT_spriteAddShaded(t, NULL, &b, (Uint8)(255 * a + 0.5f), (Uint8)(255 * shade + 0.5f), NULL);
}

static void rndTinted(SDL_Surface* p, SDL_Rect b, float a, uint32_t rgb) {
	SDL_Texture* t = rndTex(p);
	if (!t || a <= 0 || b.w <= 0 || b.h <= 0)
		return;
	a = a > 1 ? 1 : a;
	SDL_Color c = {(rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, 255};
	PLAT_spriteAddTinted(t, NULL, &b, (Uint8)(255 * a + 0.5f), c, NULL);
}

// a line of text as a white picture whose alpha is the text: drawn tinted over anything (rndTinted)
static SDL_Surface* rndTextPic(const char* t, int px, int weight, int max_w) {
	char fitted[256];
	BOS_fit(t, px, weight, max_w, fitted, sizeof(fitted));
	int w = BOS_textW(fitted, px, weight) + 4, h = BOS_lineH(px) + 8;
	SDL_Surface* d = rndSurf(w, h);
	if (!d)
		return NULL;
	SDL_FillRect(d, NULL, 0xFF000000);
	BOS_text(d, fitted, px, weight, 0xFFFFFF, 1, 2, 4);
	for (int y = 0; y < h; y++) {
		uint32_t* row = (uint32_t*)((uint8_t*)d->pixels + y * d->pitch);
		for (int x = 0; x < w; x++)
			row[x] = (((row[x] >> 8) & 255) << 24) | 0xFFFFFF;
	}
	return d;
}

// the cover of e in box b: its picture made once at the centre size; the placeholder card until it is there
static SDL_Surface* rndCoverPic(Entry* e) {
	SDL_Surface* pic = NULL;
	HomeArtState st = HomeArt_cover(e->path, BOS_px(RND_CW), BOS_px(RND_CH), BOS_px(24), &pic);
	if (st == HOMEART_LOADING)
		pending = true;
	if (pic && !pic->userdata && car_tex_made++ > 0) { // one new texture a frame (a big one costs a few ms)
		pending = true;
		return rnd_ph;
	}
	return pic ? pic : rnd_ph;
}

static int rndUniqOf(Entry* e) {
	for (int k = 0; k < rnd_nuniq; k++)
		if (rnd_uniq[k] == e)
			return k;
	return 0;
}

// the glow colour of a game: its cover's average, lifted so the glow shows (made once a cover)
static uint32_t rndRgb(Entry* e) {
	int k = rndUniqOf(e);
	if (rnd_rgb[k])
		return rnd_rgb[k];
	SDL_Surface* pic = NULL;
	if (HomeArt_cover(e->path, BOS_px(RND_CW), BOS_px(RND_CH), BOS_px(24), &pic) != HOMEART_READY || !pic)
		return 0x505058;
	// the cover's strongest colour: every sampled pixel weighed by how colourful it is (white, black and grey count
	// little), so a white box with a red logo gives red, not grey
	float sr = 0, sg = 0, sb = 0, n = 0;
	int stepy = pic->h / 24 > 0 ? pic->h / 24 : 1, stepx = pic->w / 24 > 0 ? pic->w / 24 : 1;
	for (int y = stepy / 2; y < pic->h; y += stepy) {
		const uint32_t* row = (const uint32_t*)((const uint8_t*)pic->pixels + y * pic->pitch);
		for (int x = stepx / 2; x < pic->w; x += stepx) {
			uint32_t p = row[x];
			if ((p >> 24) < 128)
				continue;
			float pr = (p >> 16) & 255, pg = (p >> 8) & 255, pb = p & 255;
			float mx = fmaxf(pr, fmaxf(pg, pb)), mn = fminf(pr, fminf(pg, pb)), sat = (mx - mn) / 255;
			float w = 0.02f + sat * sat * (mx / 255);
			sr += pr * w, sg += pg * w, sb += pb * w, n += w;
		}
	}
	if (n <= 0)
		return 0x505058;
	float r = sr / n, g = sg / n, b = sb / n, m = fmaxf(r, fmaxf(g, b)), lo = fminf(r, fminf(g, b));
	// richer: pushed away from its own grey by half again
	float mid = (m + lo) / 2;
	r = fmaxf(0, mid + (r - mid) * 1.5f), g = fmaxf(0, mid + (g - mid) * 1.5f), b = fmaxf(0, mid + (b - mid) * 1.5f);
	m = fmaxf(r, fmaxf(g, b));
	float k2 = m > 1 ? 220 / m : 1;
	uint32_t c = ((uint32_t)(r * k2) << 16) | ((uint32_t)(g * k2) << 8) | (uint32_t)(b * k2);
	rnd_rgb[k] = c ? c : 1;
	return rnd_rgb[k];
}

// ---- drawing ----
static int rndTop(void) {
	return BOS_px(BOS_BAR_H) + BOS_px(40);
}

// the reel at pos: the covers (§6.3's look at 560 x 420), farthest first
static void rndReel(SDL_Surface* s, float pos, float punch) {
	int top = rndTop(), cw = BOS_px(RND_CW), ch = BOS_px(RND_CH);
	int order[8], no = carOrder(pos, 0, RND_REEL - 1, order, 8);
	for (int k = 0; k < no; k++) {
		float d = order[k] - pos, ad = fabsf(d);
		float sc = byDist(ad, 1, 0.58f, 0.42f), off = ad <= 1 ? ad * 390 : 390 + (ad - 1) * 230;
		float a = byDist(ad, 1, 0.5f, 0.25f);
		if (ad > 2)
			a *= fmaxf(0, 2.6f - ad) / 0.6f;
		if (ad < 0.5f)
			sc *= punch;
		int w = (int)(cw * sc + 0.5f), h = (int)(ch * sc + 0.5f);
		int cx = s->w / 2 + BOS_px((int)(d < 0 ? -off : off));
		rndSprite(rndCoverPic(rnd_reel[order[k]]), (SDL_Rect){cx - w / 2, top + (ch - h) / 2, w, h}, 1, a);
	}
}

static void rndGlow(SDL_Surface* s, Entry* e, float a) {
	uint32_t c = rndRgb(e);
	float want[3] = {(float)((c >> 16) & 255), (float)((c >> 8) & 255), (float)(c & 255)};
	for (int i = 0; i < 3; i++) // follows the centre cover's colour quickly, never in a jump
		rnd_glow[i] = rnd_glow[i] == 0 ? want[i] : rnd_glow[i] + (want[i] - rnd_glow[i]) * 0.18f;
	uint32_t g = ((uint32_t)rnd_glow[0] << 16) | ((uint32_t)rnd_glow[1] << 8) | (uint32_t)rnd_glow[2];
	// the whole screen in the cover's colour, dark (as the mockup: about a third of its light)
	rndBackground(s, ((uint32_t)(rnd_glow[0] * 0.36f) << 16) | ((uint32_t)(rnd_glow[1] * 0.36f) << 8) |
						 (uint32_t)(rnd_glow[2] * 0.36f));
	int w = s->w * 13 / 10, h = BOS_px(RND_CH) * 2, cy = rndTop() + BOS_px(RND_CH) / 2;
	rndTinted(rnd_glowpic, (SDL_Rect){(s->w - w) / 2, cy - h / 2, w, h}, a, g);
}

// the page under the sprites: drawn whole once a step, then only the status bar (its clock) and never uploaded again
static bool rndPage(SDL_Surface* s, int step_key) {
	uint32_t key = BOS_keyMix(BOS_keyMix(BOS_keyMix(300, step_key), (uint32_t)(time(NULL) / 60)), rnd_scope + 2);
	BOS_partialBegin(s, key, true, 0, BOS_px(BOS_BAR_H));
	SDL_FillRect(s, NULL, BOS_map(s, BOS_theme()->bg));
	return !BOS_partialOn();
}

// after the page is drawn: its background made clear (all of it, or the status bar on a partial frame)
static void rndPageEnd(SDL_Surface* s) {
	bool part = BOS_partialOn();
	BOS_partialEnd(s);
	rndClearBg(s, (SDL_Rect){0, 0, s->w, part ? BOS_px(BOS_BAR_H) : s->h});
}

static void rndPickRender(SDL_Surface* s) {
	if (rnd_wstart) { // the wheel's spring, the short way round
		bool wrap = rnd_nslots > 4;
		springStep(&rnd_wpos, &rnd_wvel, &rnd_wlast, &rnd_wstart,
				   wrap ? rnd_wpos + wrapD(rnd_wsel - rnd_wpos, rnd_nslots) : rnd_wsel);
		if (wrap)
			rnd_wpos = fmodf(fmodf(rnd_wpos, rnd_nslots) + rnd_nslots, rnd_nslots);
		if (!rnd_wstart)
			rnd_wpos = (float)rnd_wsel;
	}
	SDL_FillRect(s, NULL, BOS_map(s, BOS_theme()->bg));
	barTitle(s, I18N_text("Random game"));
	if (rnd_nslots == 0) {
		const char* t = I18N_text("No games yet");
		BOS_textMid(s, t, BOS_FS_BODY, 500, BOS_C_TEXT2, 1, (s->w - BOS_textW(t, BOS_FS_BODY, 500)) / 2, s->h / 2);
		BosHint r[] = {{"B", I18N_text("Back")}};
		BOS_hintBar(s, r, 1, NULL, 0);
		return;
	}
	int top = BOS_px(BOS_BAR_H) + BOS_px(18);
	wheelPics(s, rnd_nslots, rnd_wpos, rndSlotCons, top);
	BgConsole* c = rndSlotCons(rnd_wsel);
	char cnt[96];
	if (!c)
		snprintf(cnt, sizeof(cnt), I18N_text("%d games from %d consoles"), rnd_all_games, rnd_all_cons);
	else if (c->count > 0)
		snprintf(cnt, sizeof(cnt), I18N_text(c->count == 1 ? "%d game" : "%d games"), c->count);
	else
		cnt[0] = '\0';
	wheelCaption(s, c ? c->name : I18N_text("All consoles"), cnt, rnd_nslots, rnd_wsel, top);
	BosHint r[] = {{"A", I18N_text("Spin now")}, {"B", I18N_text("Back")}};
	BOS_hintBar(s, r, 2, NULL, 0);
}

static void rndSpinRender(SDL_Surface* s) {
	uint32_t now = SDL_GetTicks();
	int m = rndMotion();
	int ms = m == 1 ? RND_SPIN_LESS_MS : RND_SPIN_MS;
	float prev = rnd_pos;
	if (rnd_skip_t0) {
		float u = (now - rnd_skip_t0) / (float)RND_SKIP_MS, v = 1 - fminf(u, 1);
		rnd_pos = rnd_skip_from + (RND_LAND - rnd_skip_from) * (1 - v * v * v);
		if (u >= 1) {
			rndStop();
			return;
		}
	} else {
		float u = (now - rnd_t0) / (float)ms, v = 1 - fminf(u, 1);
		rnd_pos = RND_FIRST + RND_PASS * (1 - v * v * v * v);
		if (u >= 1) {
			rndStop();
			return;
		}
	}
	float dt = rnd_frame_t ? (now - rnd_frame_t) / 1000.0f : 1 / 60.0f;
	rnd_frame_t = now;
	float speed = dt > 0 ? (rnd_pos - prev) / dt : 0; // covers a second
	int at = (int)floorf(rnd_pos + 0.5f);
	if (at != rnd_tick) {
		rnd_tick = at;
		rnd_pulse_t0 = now ? now : 1;
		BOS_sfx(BOS_SFX_MOVE);
	}
	for (int k = 0; k < rnd_nuniq; k++) { // ask for all 12 covers now: the reel comes round to them soon
		SDL_Surface* p = NULL;
		if (HomeArt_cover(rnd_uniq[k]->path, BOS_px(RND_CW), BOS_px(RND_CH), BOS_px(24), &p) == HOMEART_LOADING)
			pending = true;
	}
	if (rndPage(s, 1)) {
		BOS_statusBar(s, I18N_text("Random game"));
		const char* t = I18N_text("Picking…");
		int y = rndTop() + BOS_px(RND_CH) + BOS_px(36);
		BOS_text(s, t, 34, 700, BOS_C_TEXT, 1, (s->w - BOS_textW(t, 34, 700)) / 2, y);
		BosHint r[] = {{"A", I18N_text("Skip")}, {"B", I18N_text("Back")}};
		BOS_hintBar(s, r, 2, NULL, 0);
	} else
		BOS_statusBar(s, I18N_text("Random game"));
	rndPageEnd(s);
	rndMakeRays();
	Entry* mid = rnd_reel[at < 0 ? 0 : at >= RND_REEL ? RND_REEL - 1 : at];
	rndGlow(s, mid, m == 0 ? 0.55f : 0.4f);
	if (m == 0) {
		float la = fminf(0.22f, speed / 90); // speed lines: thin streaks moving with the reel, gone as it slows
		if (la > 0.01f)
			for (int i = 0; i < 12; i++) {
				int lw = BOS_px(120 + (i * 97) % 200), y = rndTop() - BOS_px(20) + (i * BOS_px(41)) % BOS_px(RND_CH + 40);
				int span = s->w + lw;
				int x = (int)fmodf(i * 173.0f - rnd_pos * 260.0f * (1 + (i % 3) * 0.3f), (float)span);
				x = (x + span) % span - lw;
				rndSprite(rnd_white, (SDL_Rect){x, y, lw, BOS_px(2)}, la, 1);
			}
	}
	rndReel(s, rnd_pos, 1);
	if (m == 0 && rnd_pulse_t0 && now - rnd_pulse_t0 < 250) { // the ring pulses out from the centre cover
		float e = (now - rnd_pulse_t0) / 250.0f;
		int cw = BOS_px(RND_CW), ch = BOS_px(RND_CH), q = BOS_px(8) + (int)(BOS_px(10) * e);
		rndSprite(rnd_ring, (SDL_Rect){(s->w - cw) / 2 - q, rndTop() - q, cw + 2 * q, ch + 2 * q}, 0.9f * (1 - e), 1);
	}
}

static const uint32_t RND_CONF_RGB[] = {BOS_APP_RANDOM, 0x30D158, 0x64D2FF, 0xFFD60A, 0xFF375F, 0xBF5AF2};

static void rndBurst(float x, float y) {
	for (int i = 0; i < 30 && rnd_nconf < RND_CONF; i++) {
		float a = (rand() % 628) / 100.0f, v = (4 + (rand() % 900) / 100.0f) * 60;
		rnd_conf[rnd_nconf++] = (typeof(rnd_conf[0])){x, y, cosf(a) * v, sinf(a) * v - 240, (rand() % 628) / 100.0f, 1,
														RND_CONF_RGB[rand() % 6], BOS_px(10 + rand() % 8)};
	}
}

static void rndDoneRender(SDL_Surface* s) {
	uint32_t now = SDL_GetTicks();
	float e = (now - rnd_stop_t0) / 1000.0f;
	int m = rndMotion();
	Entry* g = rnd_reel[RND_LAND];
	if (!rnd_name) { // the captions, made once: the name 48/700, "<console> · ยังไม่เคยเล่น" / "· เล่นล่าสุด …"
		char tag[32], meta[160], when[96];
		tagOf(g->path, tag, sizeof(tag));
		snprintf(meta, sizeof(meta), "%s", tag);
		GameInfo gi;
		if (GameInfo_get(g->path, &gi)) {
			if (gi.has_time && gi.last_played > 0) {
				char w[64];
				GameInfo_whenText(time(NULL), gi.last_played, w, sizeof(w));
				if (w[0] >= 'A' && w[0] <= 'Z')
					w[0] += 'a' - 'A';
				snprintf(when, sizeof(when), I18N_text("Last played %s"), w);
			} else
				snprintf(when, sizeof(when), "%s", I18N_text("Not played yet"));
			snprintf(meta, sizeof(meta), tag[0] ? "%s · %s" : "%s%s", tag, when);
			int room = s->w - 2 * BOS_px(BOS_PAGE_PAD);
			rnd_name = rndTextPic(g->name, 48, 700, room);
			rnd_meta = rndTextPic(meta, BOS_FS_SMALL, 400, room);
		} else
			pending = true; // its play info is on the way
	}
	if (rndPage(s, 2)) {
		BOS_statusBar(s, I18N_text("Random game"));
		BosHint r[] = {{"A", I18N_text("Play")}, {"B", I18N_text("Choose console")}, {"Y", I18N_text("Spin again")}};
		BosHint l[] = {{"L1 R1", I18N_text("Console")}};
		BOS_hintBar(s, r, 3, l, rnd_nslots > 1 ? 1 : 0);
	} else
		BOS_statusBar(s, I18N_text("Random game"));
	rndPageEnd(s);
	rndMakeRays();
	launch_rect = (SDL_Rect){(s->w - BOS_px(RND_CW)) / 2, rndTop(), BOS_px(RND_CW), BOS_px(RND_CH)};
	if (m == 0) {
		float dt = rnd_frame_t ? fminf((now - rnd_frame_t) / 1000.0f, 0.05f) : 1 / 60.0f;
		rnd_frame_t = now;
		int bx[] = {220, 800, 512}, by[] = {260, 220, 140};
		while (rnd_bursts < 3 && e >= rnd_bursts * 0.25f) {
			rndBurst(s->w * bx[rnd_bursts] / 1024.0f, s->h * by[rnd_bursts] / 768.0f);
			rnd_bursts++;
		}
		rndGlow(s, g, 0.55f + 0.25f * fmaxf(0, 1 - e / 1.5f));
		// the rays turn behind the cover (0.5 rad a second) and settle at a softer light once it is all over
		int nr = 0;
		while (nr < RND_RAYS && rnd_rays[nr])
			nr++;
		if (nr > 0) {
			float te = fminf(e, RND_DONE_MS / 1000.0f), a = fminf(1, e / 0.3f) * (0.7f - 0.3f * fminf(1, te / 2.6f));
			int fi = (int)(te * 0.5f / ((float)M_PI / 90)) % RND_RAYS;
			if (fi >= nr)
				fi = 0;
			int sz = BOS_px(1150), cy = rndTop() + BOS_px(RND_CH) / 2;
			uint32_t lc = ((uint32_t)fminf(255, rnd_glow[0] * 0.5f + 128) << 16) |
						  ((uint32_t)fminf(255, rnd_glow[1] * 0.5f + 128) << 8) | (uint32_t)fminf(255, rnd_glow[2] * 0.5f + 128);
			rndTinted(rnd_rays[fi], (SDL_Rect){(s->w - sz) / 2, cy - sz / 2, sz, sz}, a, lc);
		}
		float punch = e < 0.15f ? 1 + 0.12f * e / 0.15f : e < 0.5f ? 1.12f - 0.12f * (e - 0.15f) / 0.35f : 1;
		rndReel(s, RND_LAND, punch);
		int w = 0;
		for (int i = 0; i < rnd_nconf; i++) {
			typeof(rnd_conf[0])* c = &rnd_conf[i];
			c->x += c->vx * dt, c->y += c->vy * dt;
			c->vy += 1260 * dt, c->vx *= 1 - 0.6f * dt;
			c->ph += 9 * dt, c->life -= 0.72f * dt;
			if (c->life <= 0 || c->y > s->h + 20)
				continue;
			rnd_conf[w++] = *c;
			int cw = c->sz, chh = (int)(c->sz / 2 * fabsf(cosf(c->ph))) + 1; // it flutters: its height turns
			rndTinted(rnd_white, (SDL_Rect){(int)c->x - cw / 2, (int)c->y - chh / 2, cw, chh}, c->life, c->rgb);
		}
		rnd_nconf = w;
	} else {
		rndGlow(s, g, 0.55f);
		rndReel(s, RND_LAND, 1);
	}
	float in = m == 2 ? 1 : fminf(1, e / 0.4f), rise = m == 0 ? (1 - fminf(1, e / 0.5f)) : 0;
	int y = rndTop() + BOS_px(RND_CH) + BOS_px(14) + (int)(BOS_px(30) * rise * (2 - rise));
	if (rnd_name)
		rndTinted(rnd_name, (SDL_Rect){(s->w - rnd_name->w) / 2, y, rnd_name->w, rnd_name->h}, in, BOS_C_TEXT);
	if (rnd_meta)
		rndTinted(rnd_meta, (SDL_Rect){(s->w - rnd_meta->w) / 2, y + BOS_px(62), rnd_meta->w, rnd_meta->h}, in,
				  BOS_C_TEXT2);
	if (m == 0 && e < 0.27f) // the flash: 0.8 -> 0 in 0.25 s
		rndSprite(rnd_white, (SDL_Rect){0, 0, s->w, s->h}, 0.8f * (1 - e / 0.27f), 1);
}

// step 4: the cover grows to fill the screen and dims; a card with the name, "กำลังเปิดเกม…", a bar and a tip; black
static void rndLoadRender(SDL_Surface* s) {
	uint32_t now = SDL_GetTicks();
	float e = (now - rnd_load_t0) / 1000.0f;
	int m = rndMotion();
	Entry* g = rnd_reel[RND_LAND];
	rndPage(s, 3);
	BOS_partialEnd(s);
	if (!rnd_card) {
		int cw = BOS_px(600), ch = BOS_px(170);
		rnd_card = carShape(cw, ch, BOS_px(24), 0, BOS_theme()->surface);
		if (rnd_card) {
			char tag[32], sub[160];
			tagOf(g->path, tag, sizeof(tag));
			snprintf(sub, sizeof(sub), tag[0] ? "%s · %s" : "%s%s", tag, I18N_text("Opening game…"));
			char nm[256];
			BOS_fit(g->name, 40, 700, cw - BOS_px(48), nm, sizeof(nm));
			BOS_text(rnd_card, nm, 40, 700, BOS_C_TEXT, 1, (cw - BOS_textW(nm, 40, 700)) / 2, BOS_px(24));
			BOS_text(rnd_card, sub, 26, 400, BOS_C_TEXT2, 1, (cw - BOS_textW(sub, 26, 400)) / 2, BOS_px(80));
			BOS_rrect(rnd_card, BOS_px(50), BOS_px(132), BOS_px(500), BOS_px(10), BOS_px(5), BOS_theme()->surface2);
		}
		rnd_tip = rndTextPic(I18N_text("Tip: a Special button can open Random game from any app (Settings › Special buttons)"),
							 22, 400, s->w - 2 * BOS_px(BOS_PAGE_PAD));
	}
	float total = rndLoadMs() / 1000.0f;
	float out = e < total - 0.2f ? 1 : fmaxf(0, 1 - (e - (total - 0.2f)) / 0.2f); // the last 0.2 s: to black
	int cw = BOS_px(RND_CW), ch = BOS_px(RND_CH);
	float u = m == 0 ? fminf(1, e / 0.4f) : 1, v = 1 - u, g3 = 1 - v * v * v;
	float k = m == 0 ? 1 + 1.1f * g3 : 1;
	int w = (int)(cw * k), h = (int)(ch * k), cy = rndTop() + ch / 2 + (int)((s->h / 2 - rndTop() - ch / 2) * g3);
	float shade = (1 - 0.65f * (m == 0 ? g3 : fminf(1, e / 0.25f))) * out;
	rndSprite(rndCoverPic(g), (SDL_Rect){(s->w - w) / 2, cy - h / 2, w, h}, 1, shade);
	float ca = fminf(1, fmaxf(0, (e - 0.25f) / 0.25f)) * out;
	if (rnd_card) {
		int x = (s->w - rnd_card->w) / 2, y = BOS_px(480);
		rndSprite(rnd_card, (SDL_Rect){x, y, rnd_card->w, rnd_card->h}, ca, 1);
		float f = fminf(1, fmaxf(0, (e - 0.25f) / (total - 0.45f)));
		int bw = (int)(BOS_px(500) * f);
		if (bw > 0 && rnd_bar) {
			SDL_Texture* t = rndTex(rnd_bar);
			if (t)
				PLAT_spriteAdd(t, &(SDL_Rect){0, 0, bw, rnd_bar->h}, &(SDL_Rect){x + BOS_px(50), y + BOS_px(132), bw, rnd_bar->h},
							   (Uint8)(255 * ca), NULL);
		}
	}
	if (rnd_tip)
		rndTinted(rnd_tip, (SDL_Rect){(s->w - rnd_tip->w) / 2, BOS_px(690), rnd_tip->w, rnd_tip->h}, ca, BOS_C_TEXT2);
}

static void rndRender(SDL_Surface* s) {
	car_tex_made = 0;
	rndMakeStatic();
	if (rnd_step == RND_SPIN)
		rndSpinRender(s);
	if (rnd_step == RND_DONE)
		rndDoneRender(s);
	else if (rnd_step == RND_LOAD)
		rndLoadRender(s);
	else if (rnd_step == RND_PICK) {
		BOS_partialCancel();
		rndPickRender(s);
	}
}

static void rndPlay(void) {
	Entry* e = rnd_reel[RND_LAND];
	PLAT_spritesClear();
	launch_rect = (SDL_Rect){0, 0, 0, 0};
	readyResume(e);
	resume.should_resume = resume.can_resume;
	MenuTabs_markHomeLaunch();
	Entry_open(e);
}

static void rndWheelMove(int dir) {
	if (rnd_nslots < 2)
		return;
	rnd_wsel = (rnd_wsel + dir + rnd_nslots) % rnd_nslots;
	if (!rnd_wstart)
		rnd_wvel = 0, rnd_wlast = 0;
	rnd_wstart = 1;
	BOS_sfx(BOS_SFX_MOVE);
}

static HomeBosInput rndInput(bool* dirty) {
	// a frame only for a press, its release and while something moves (HomeBos_animating): still, nothing is drawn
	static bool was_busy = true;
	bool busy = PAD_anyPressed() || PAD_anyJustReleased();
	if (busy || was_busy || rndAnimating())
		*dirty = true;
	was_busy = busy;
	if (rnd_step == RND_LOAD) { // nothing stops it; the game starts when the scene is over
		if (SDL_GetTicks() - rnd_load_t0 >= (uint32_t)rndLoadMs())
			rndPlay();
		return HOMEBOS_HANDLED;
	}
	if (rnd_step == RND_PICK) {
		if (PAD_justPressed(BTN_B)) {
			rndClose();
			lib = rnd_from_lib;
		} else if (PAD_justRepeated(BTN_LEFT))
			rndWheelMove(-1);
		else if (PAD_justRepeated(BTN_RIGHT))
			rndWheelMove(1);
		else if (PAD_justPressed(BTN_A))
			rndChoose(rnd_wsel);
		return HOMEBOS_HANDLED;
	}
	if (PAD_justPressed(BTN_B)) { // back to the wheel, on the slot it spun
		rnd_step = RND_PICK;
		rnd_t0 = 0;
		rnd_wpos = (float)rnd_wsel;
		rnd_wstart = 0;
		return HOMEBOS_HANDLED;
	}
	if (rnd_step == RND_SPIN) { // A: to the end in 0.6 s
		if (PAD_justPressed(BTN_A) && !rnd_skip_t0) {
			rnd_skip_from = rnd_pos;
			rnd_skip_t0 = SDL_GetTicks();
			if (!rnd_skip_t0)
				rnd_skip_t0 = 1;
		}
		return HOMEBOS_HANDLED;
	}
	// stopped
	if (PAD_justPressed(BTN_L1) || PAD_justPressed(BTN_R1))
		rndChoose(rnd_wsel + (PAD_justPressed(BTN_L1) ? -1 : 1));
	else if (PAD_justPressed(BTN_Y))
		rndSpin();
	else if (PAD_justPressed(BTN_A)) {
		if (rndMotion() == 2) {
			rndPlay();
			return HOMEBOS_HANDLED;
		}
		rnd_step = RND_LOAD;
		rnd_load_t0 = SDL_GetTicks();
		rnd_nconf = 0;
		rndFreePics();
		BOS_sfx(BOS_SFX_OK);
	}
	return HOMEBOS_HANDLED;
}
