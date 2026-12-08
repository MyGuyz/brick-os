// สุ่มเกม v4 (DESIGN.md 6.12): a page of Home. Step 1 is เกม's console wheel (with ทุกเครื่อง first); step 2 a slow
// gacha spin over 12 games of the scope; step 3 the stop (flash, punch, confetti, the name rising); A plays it through
// the loading scene (DESIGN 5.13, as every game). Everything that moves is a GPU sprite over a page drawn once a step (bars, "กำลังสุ่ม…"), so a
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
#define RND_H 400				   // the reel: every cover this high, at its own shape (6.3's pictures, CV_*)
#define RND_CONF 90 // confetti pieces at most

enum { RND_PICK, RND_SPIN, RND_DONE };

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
static float rnd_pos, rnd_skip_from;
static uint32_t rnd_t0, rnd_skip_t0, rnd_pulse_t0, rnd_frame_t;
static int rnd_tick;
static char rnd_prev[MAX_PATH]; // never the same game twice in a row
static bool rnd_from_lib;		// opened from แอปทั้งหมด: B goes back there
// step 3
static uint32_t rnd_stop_t0;
static int rnd_bursts;
static struct {
	float x, y, vx, vy, ph, life;
	uint32_t rgb;
	int sz;
} rnd_conf[RND_CONF];
static int rnd_nconf;
// sprites made once: white (lines, flash, confetti), the glow, the pulse ring, a cover's placeholder, the captions
static SDL_Surface *rnd_white, *rnd_ph, *rnd_name, *rnd_meta;
static SDL_Surface* rnd_ring[RND_UNIQ]; // the pulse ring of each game on the reel, made at its card's shape
static SDL_Rect rnd_mid;				// the centre card, as last drawn
// the light rays behind the cover once it stops, made a frame at a time while it spins (the GPU can't turn a sprite: 15
// pictures, 2 degrees apart, cover the 30 degrees between two of the 12 rays)
#define RND_RAYS 15
static SDL_Surface* rnd_rays[RND_RAYS];

static void rndFreePics(void) {
	SDL_Surface** all[] = {&rnd_name, &rnd_meta};
	for (int i = 0; i < 2; i++) {
		GFX_freeSurfaceAndTexture(*all[i]);
		*all[i] = NULL;
	}
}

static void rndFreeRings(void) {
	for (int i = 0; i < RND_UNIQ; i++) {
		GFX_freeSurfaceAndTexture(rnd_ring[i]);
		rnd_ring[i] = NULL;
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
	rndFreeRings();
}

static void rndClose(void) {
	for (int i = 0; i < RND_RAYS; i++) { // the rays are only this page's: 4 MB
		GFX_freeSurfaceAndTexture(rnd_rays[i]);
		rnd_rays[i] = NULL;
	}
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
			Entry* e = a->items[k] = folderGame(a->items[k]);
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
	rndFreeRings();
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
	if (!rnd_ph) // stretched to each card's shape while its picture loads
		rnd_ph = carShape(BOS_px(RND_H), BOS_px(RND_H), BOS_px(CV_R), 0, BOS_theme()->surface);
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

// a cover about to be drawn: its picture, or the placeholder until it is there. One new texture a frame (a big one
// costs a few ms), so only pictures really drawn ask, the centre one first.
static SDL_Surface* rndDrawable(SDL_Surface* pic) {
	if (pic && !pic->userdata && car_tex_made++ > 0) {
		pending = true;
		return rnd_ph;
	}
	return pic ? pic : rnd_ph;
}

// ---- drawing ----
static int rndTop(void) {
	return BOS_px(BOS_BAR_H) + BOS_px(28);
}

static int rndCy(void) { // the reel's middle line
	return rndTop() + BOS_px(CV_H) / 2;
}

// The reel at pos (DESIGN 6.12): the covers side by side at their own shape, all RND_H high, the centre one big times
// that, the others side_a seen and darker away from the middle. Pictures wider or narrower than CV_MINA..CV_MAXA sit
// whole in their card's middle.
static void rndReel(SDL_Surface* s, float pos, float big, float side_a) {
	enum { N = 24 };
	int idx[N], w[N], n = 0, H = BOS_px(RND_H), gap = BOS_px(CV_GAP), cy = rndCy();
	int mid = (int)floorf(pos + 0.5f), f = (int)floorf(pos);
	float t = pos - f, asp[N];
	SDL_Surface* pic[N];
	float x[N];
	for (int i = f - 6; i <= f + 7 && n < N; i++) {
		if (i < 0 || i >= RND_REEL)
			continue;
		idx[n] = i;
		pic[n] = cvPic(rnd_reel[i], &asp[n]);
		w[n] = (int)((i == mid ? H * big : H) * asp[n] + 0.5f);
		n++;
	}
	int k0 = -1;
	for (int k = 0; k < n; k++)
		if (idx[k] == f)
			k0 = k;
	if (k0 < 0)
		return;
	float x0 = s->w / 2.0f;
	if (k0 + 1 < n)
		x0 -= t * (w[k0] / 2.0f + gap + w[k0 + 1] / 2.0f);
	x[k0] = x0;
	for (int k = k0 + 1; k < n; k++)
		x[k] = x[k - 1] + w[k - 1] / 2.0f + gap + w[k] / 2.0f;
	for (int k = k0 - 1; k >= 0; k--)
		x[k] = x[k + 1] - w[k + 1] / 2.0f - gap - w[k] / 2.0f;
	for (int k = 0; k < n; k++) // the centre picture asks for its texture first
		if (idx[k] == mid)
			pic[k] = rndDrawable(pic[k]);
	for (int pass = 0; pass < 2; pass++) // the side cards, then the centre one over them
		for (int k = 0; k < n; k++) {
			bool c = idx[k] == mid;
			if (c != (pass == 1) || x[k] + w[k] / 2.0f < 0 || x[k] - w[k] / 2.0f > s->w || (!c && side_a <= 0))
				continue;
			if (!c)
				pic[k] = rndDrawable(pic[k]);
			int h = c ? (int)(H * big + 0.5f) : H;
			SDL_Rect b = {(int)(x[k] - w[k] / 2.0f + 0.5f), cy - h / 2, w[k], h};
			if (c)
				rnd_mid = b;
			SDL_Surface* p = pic[k];
			if (p != rnd_ph && p->h > 0) { // the picture whole at its own shape in the card
				int pw = (int)((float)h * p->w / p->h + 0.5f);
				if (pw > b.w) {
					int ph = (int)((float)b.w * p->h / p->w + 0.5f);
					b = (SDL_Rect){b.x, b.y + (b.h - ph) / 2, b.w, ph};
				} else
					b = (SDL_Rect){b.x + (b.w - pw) / 2, b.y, pw, b.h};
			}
			float ad = fabsf(idx[k] - pos);
			rndSprite(p, b, c ? 1 : side_a, byDist(ad, 1, 0.5f, 0.25f));
		}
}

// the pulse ring of the centre card (its own shape), made once a game, one a frame
static SDL_Surface* rndRing(Entry* e, int w, int h) {
	int k = 0;
	while (k < rnd_nuniq && rnd_uniq[k] != e)
		k++;
	if (k >= rnd_nuniq)
		return NULL;
	int q = BOS_px(8);
	SDL_Surface* r = rnd_ring[k];
	if (r && (r->w != w + 2 * q || r->h != h + 2 * q)) { // its picture came after the ring was made
		GFX_freeSurfaceAndTexture(r);
		r = rnd_ring[k] = NULL;
	}
	if (!r && car_tex_made++ == 0)
		r = rnd_ring[k] = carShape(w + 2 * q, h + 2 * q, BOS_px(CV_R) + q, BOS_px(5), 0xFFFFFF);
	return r;
}

static void rndGlow(SDL_Surface* s, Entry* e, float a) { // the cover tone (DESIGN 5.13) of e
	float asp;
	uint32_t c = toneOf(e->path, cvPic(e, &asp));
	if (c)
		toneTarget(c);
	toneDraw(s, rndCy(), BOS_px(CV_H) * 2, a);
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
	BOS_partialEnd(s);
	toneClear(s);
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
	BgConsole* c = rndSlotCons(rnd_wsel);
	wheelTone(s, c, top);
	wheelPics(s, rnd_nslots, rnd_wpos, rndSlotCons, top);
	wheelPreload(rnd_nslots, rnd_wsel, rnd_wstart != 0, rndSlotCons);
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
	toneClear(s);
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
		float asp;
		cvPic(rnd_uniq[k], &asp);
	}
	if (rndPage(s, 1)) {
		BOS_statusBar(s, I18N_text("Random game"));
		const char* t = I18N_text("Picking…");
		int y = rndTop() + BOS_px(CV_H) + BOS_px(36);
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
				int lw = BOS_px(120 + (i * 97) % 200), y = rndTop() - BOS_px(20) + (i * BOS_px(41)) % BOS_px(CV_H + 40);
				int span = s->w + lw;
				int x = (int)fmodf(i * 173.0f - rnd_pos * 260.0f * (1 + (i % 3) * 0.3f), (float)span);
				x = (x + span) % span - lw;
				rndSprite(rnd_white, (SDL_Rect){x, y, lw, BOS_px(2)}, la, 1);
			}
	}
	rndReel(s, rnd_pos, 1, 1);
	if (m == 0 && rnd_pulse_t0 && now - rnd_pulse_t0 < 250) { // the ring pulses out from the centre cover
		float e = (now - rnd_pulse_t0) / 250.0f;
		SDL_Rect b = rnd_mid;
		int q = BOS_px(8) + (int)(BOS_px(10) * e);
		SDL_Surface* ring = rndRing(rnd_reel[at < 0 ? 0 : at >= RND_REEL ? RND_REEL - 1 : at], b.w, b.h);
		if (ring)
			rndSprite(ring, (SDL_Rect){b.x - q, b.y - q, b.w + 2 * q, b.h + 2 * q}, 0.9f * (1 - e), 1);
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
			int sz = BOS_px(1150), cy = rndCy();
			uint32_t lc = ((uint32_t)fminf(255, tone_cur[0] * 0.5f + 128) << 16) |
						  ((uint32_t)fminf(255, tone_cur[1] * 0.5f + 128) << 8) | (uint32_t)fminf(255, tone_cur[2] * 0.5f + 128);
			rndTinted(rnd_rays[fi], (SDL_Rect){(s->w - sz) / 2, cy - sz / 2, sz, sz}, a, lc);
		}
		// the winner grows to the big cover size (6.3's CV_H) with a little overshoot; the others fade away
		float g = fminf(1, e / 0.45f), back = 1 + 2.2f * (g - 1) * (g - 1) * (g - 1) + 1.2f * (g - 1) * (g - 1);
		rndReel(s, RND_LAND, 1 + (CV_H / (float)RND_H - 1) * back, 1 - g * (2 - g));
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
		rndReel(s, RND_LAND, CV_H / (float)RND_H, 0);
	}
	float in = m == 2 ? 1 : fminf(1, e / 0.4f), rise = m == 0 ? (1 - fminf(1, e / 0.5f)) : 0;
	launch_rect = rnd_mid; // the loading scene (5.13) grows from it
	int y = rndTop() + BOS_px(CV_H) + BOS_px(14) + (int)(BOS_px(30) * rise * (2 - rise));
	if (rnd_name)
		rndTinted(rnd_name, (SDL_Rect){(s->w - rnd_name->w) / 2, y, rnd_name->w, rnd_name->h}, in, BOS_C_TEXT);
	if (rnd_meta)
		rndTinted(rnd_meta, (SDL_Rect){(s->w - rnd_meta->w) / 2, y + BOS_px(62), rnd_meta->w, rnd_meta->h}, in,
				  BOS_C_TEXT2);
	if (m == 0 && e < 0.27f) // the flash: 0.8 -> 0 in 0.25 s
		rndSprite(rnd_white, (SDL_Rect){0, 0, s->w, s->h}, 0.8f * (1 - e / 0.27f), 1);
}

static void rndRender(SDL_Surface* s) {
	car_tex_made = 0;
	rndMakeStatic();
	if (rnd_step == RND_SPIN)
		rndSpinRender(s);
	if (rnd_step == RND_DONE)
		rndDoneRender(s);
	else if (rnd_step == RND_PICK) {
		BOS_partialCancel();
		rndPickRender(s);
	}
}

static void rndPlay(void) {
	Entry* e = rnd_reel[RND_LAND]; // the loading scene (DESIGN 5.13) grows it from launch_rect, as every game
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
	else if (PAD_justPressed(BTN_A))
		rndPlay();
	return HOMEBOS_HANDLED;
}
