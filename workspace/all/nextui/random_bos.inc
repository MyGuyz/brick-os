// สุ่มเกม v2 (DESIGN.md 6.12): a page of Home. The reel is เล่นต่อ's carousel (CAR_HOME) over games picked at random;
// it spins about 2.5 s and lands on a game chosen when the spin starts. Included at the end of home_bos.c, after
// bos_games.inc (its console list, cover and caption helpers).

#define RND_SCOPE_PATH USERDATA_PATH "/bos_random_scope.txt" // the console folder chosen, none = ทุกเครื่อง
#define RND_REEL 30		// covers on the reel
#define RND_LAND (RND_REEL - 3) // where it stops: two covers still show on its right
#define RND_SPIN_MS 2500
#define RND_HURRY_MS 400 // A while it spins: only the last part is left
#define RND_BOUNCE_MS 220

static Directory** rnd_dirs; // one per bg_cons slot (NULL: favourites, no games)
static Entry** rnd_pool;	 // the games of the scope
static int rnd_npool, rnd_cap;
static int rnd_scope;		 // 0 ทุกเครื่อง, else a bg_cons index
static Entry* rnd_reel[RND_REEL];
static float rnd_pos;
static uint32_t rnd_t0, rnd_bounce_t0; // spinning since / bouncing since (0: not)
static int rnd_tick;				   // the cover last ticked
static char rnd_prev[MAX_PATH];		   // never the same game twice in a row
static bool rnd_from_lib;			   // opened from แอปทั้งหมด: B goes back there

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
}

static void rndClose(void) {
	rnd = false;
	rnd_t0 = rnd_bounce_t0 = 0;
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

// a console's games, read once: ROMs only (no folders, no other OSes' art folders or lists, as bgLoadGames)
static Directory* rndDir(int i) {
	if (rnd_dirs[i] || bg_cons[i].fav || bg_cons[i].count == 0)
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
	for (int i = 1; i < bg_ncons; i++) {
		if (rnd_scope && i != rnd_scope)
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

static void rndSpin(void) {
	rnd_bounce_t0 = 0;
	Entry* got = rndPick();
	if (!got) {
		rnd_t0 = 0;
		return;
	}
	snprintf(rnd_prev, sizeof(rnd_prev), "%s", got->path);
	for (int i = 0; i < RND_REEL; i++)
		rnd_reel[i] = rnd_pool[rand() % rnd_npool];
	rnd_reel[RND_LAND] = got;
	rnd_tick = 0;
	if (BOS_motionMs(RND_SPIN_MS) <= 0) { // ภาพเคลื่อนไหว ปิด: the game at once
		rnd_pos = RND_LAND;
		rnd_t0 = 0;
		return;
	}
	rnd_pos = 0;
	rnd_t0 = SDL_GetTicks();
	if (!rnd_t0)
		rnd_t0 = 1;
}

static void rndScopeSave(void) {
	FILE* f = fopen(RND_SCOPE_PATH, "w");
	if (f) {
		if (rnd_scope)
			fprintf(f, "%s\n", bg_cons[rnd_scope].path);
		fclose(f);
	}
}

static void rndOpen(void) {
	if (!bg_built)
		bgBuild();
	rndFree();
	rnd_dirs = calloc((size_t)bg_ncons + 1, sizeof(Directory*));
	if (!rnd_dirs)
		return;
	rnd_scope = 0;
	char want[MAX_PATH] = "";
	FILE* f = fopen(RND_SCOPE_PATH, "r");
	if (f) {
		if (fgets(want, sizeof(want), f))
			want[strcspn(want, "\r\n")] = '\0';
		fclose(f);
	}
	for (int i = 1; want[0] && i < bg_ncons; i++)
		if (!strcmp(bg_cons[i].path, want) && bg_cons[i].count != 0)
			rnd_scope = i;
	srand((unsigned)time(NULL) ^ SDL_GetTicks());
	rndBuildPool();
	rnd = true;
	rnd_from_lib = lib;
	lib = false;
	rndSpin();
}

// L1 R1: ทุกเครื่อง, then each console with games
static void rndScopeStep(int dir) {
	int s = rnd_scope;
	for (int n = 0; n < bg_ncons; n++) {
		s += dir;
		if (s < 0)
			s = bg_ncons - 1;
		if (s >= bg_ncons)
			s = 0;
		if (s == 0 || (!bg_cons[s].fav && bg_cons[s].count != 0))
			break;
	}
	rnd_scope = s;
	rndScopeSave();
	rndBuildPool();
	rndSpin();
}

static bool rndAnimating(void) {
	return rnd && (rnd_t0 || rnd_bounce_t0);
}

// the spin's place now: ease-out (cubic) from 0 to RND_LAND; a tick for every cover that reaches the middle
static void rndStep(void) {
	if (!rnd_t0)
		return;
	uint32_t now = SDL_GetTicks(), el = now - rnd_t0;
	if (el >= RND_SPIN_MS) {
		rnd_pos = RND_LAND;
		rnd_t0 = 0;
		rnd_bounce_t0 = now ? now : 1;
	} else {
		float t = el / (float)RND_SPIN_MS, u = 1 - t;
		rnd_pos = RND_LAND * (1 - u * u * u);
	}
	int at = (int)floorf(rnd_pos + 0.5f);
	if (at != rnd_tick) {
		rnd_tick = at;
		BOS_sfx(BOS_SFX_MOVE);
	}
}

static void rndRender(SDL_Surface* s) {
	rndStep();
	SDL_FillRect(s, NULL, BOS_map(s, BOS_theme()->bg));
	BOS_statusBar(s, I18N_text("Home"));
	char sub[96];
	snprintf(sub, sizeof(sub), I18N_text(rnd_npool == 1 ? "from %d game" : "from %d games"), rnd_npool);
	int y = BOS_px(BOS_BAR_H), ty = y;
	y += BOS_largeTitle(s, y, I18N_text("Random game"), sub);
	// the scope, a pill at the top right: "‹ ทุกเครื่อง ›"
	char sc[160];
	snprintf(sc, sizeof(sc), "‹  %s  ›", rnd_scope ? bg_cons[rnd_scope].name : I18N_text("All consoles"));
	int ph = BOS_px(52), pw = BOS_textW(sc, BOS_FS_SMALL, 500) + 2 * BOS_px(22);
	int px = s->w - BOS_px(BOS_PAGE_PAD) - pw, py = ty + BOS_px(24);
	BOS_rrect(s, px, py, pw, ph, ph / 2, BOS_theme()->surface);
	BOS_textMid(s, sc, BOS_FS_SMALL, 500, BOS_C_TEXT, 1, px + BOS_px(22), py + ph / 2);
	if (rnd_npool == 0) {
		const char* t = I18N_text("No games yet");
		BOS_textMid(s, t, BOS_FS_BODY, 500, BOS_C_TEXT2, 1, (s->w - BOS_textW(t, BOS_FS_BODY, 500)) / 2,
					(y + s->h - BOS_px(BOS_BAR_H)) / 2);
		BosHint r[] = {{"B", I18N_text("Back")}};
		BOS_hintBar(s, r, 1, NULL, 0);
		return;
	}
	int top = y + BOS_px(24), cw = BOS_px(CAR_HOME.cw), ch = BOS_px(CAR_HOME.ch);
	float bz = 1.0f;
	if (rnd_bounce_t0) { // the landed cover: 1.0 -> 1.06 -> 1.0
		uint32_t el = SDL_GetTicks() - rnd_bounce_t0;
		if (el >= RND_BOUNCE_MS)
			rnd_bounce_t0 = 0;
		else
			bz = 1 + 0.06f * sinf((float)M_PI * el / RND_BOUNCE_MS);
	}
	int order[8], no = carOrder(rnd_pos, 0, RND_REEL - 1, order, 8);
	for (int k = 0; k < no; k++) { // the farthest first: the centred one over them all
		int r;
		float a, d = order[k] - rnd_pos;
		SDL_Rect b = carBox(&CAR_HOME, s->w / 2, top, d, &r, &a);
		bool mid = fabsf(d) < 0.001f && !rnd_t0;
		if (mid && bz != 1.0f) {
			int w = (int)(b.w * bz), h = (int)(b.h * bz);
			b = (SDL_Rect){b.x - (w - b.w) / 2, b.y - (h - b.h) / 2, w, h};
		}
		coverPic(s, rnd_reel[order[k]], b, r, a, cw, ch);
		if (mid)
			carRing(s, b, r); // last (DESIGN 1: draw order)
	}
	launch_rect = (SDL_Rect){(s->w - cw) / 2, top, cw, ch};
	int cy = top + ch + BOS_px(14);
	if (rnd_t0) {
		const char* t = I18N_text("Picking…");
		BOS_text(s, t, BOS_FS_SMALL, 400, BOS_C_TEXT2, 1, (s->w - BOS_textW(t, BOS_FS_SMALL, 400)) / 2,
				 cy + BOS_px(10));
		BosHint r[] = {{"A", I18N_text("Stop")}, {"B", I18N_text("Back")}};
		BOS_hintBar(s, r, 2, NULL, 0);
		return;
	}
	Entry* e = rnd_reel[RND_LAND];
	centredName(s, e->name, BOS_FS_BODY, 600, BOS_C_TEXT, 1, cy);
	cy += BOS_lineH(BOS_FS_BODY) + BOS_px(4);
	char tag[32], meta[160];
	tagOf(e->path, tag, sizeof(tag));
	snprintf(meta, sizeof(meta), "%s", tag);
	GameInfo gi;
	if (GameInfo_get(e->path, &gi)) {
		char when[96];
		if (gi.has_time && gi.last_played > 0) {
			char w[64];
			GameInfo_whenText(time(NULL), gi.last_played, w, sizeof(w));
			if (w[0] >= 'A' && w[0] <= 'Z')
				w[0] += 'a' - 'A';
			snprintf(when, sizeof(when), I18N_text("Last played %s"), w);
		} else
			snprintf(when, sizeof(when), "%s", I18N_text("Not played yet"));
		snprintf(meta, sizeof(meta), tag[0] ? "%s · %s" : "%s%s", tag, when);
	} else
		pending = true;
	BOS_textMid(s, meta, BOS_FS_SMALL, 400, BOS_C_TEXT2, 1, (s->w - BOS_textW(meta, BOS_FS_SMALL, 400)) / 2,
				cy + BOS_px(22));
	BosHint r[] = {{"A", I18N_text("Play")}, {"B", I18N_text("Back")}, {"Y", I18N_text("Spin again")}};
	BosHint l[] = {{"L1 R1", I18N_text("Console")}};
	BOS_hintBar(s, r, 3, l, 1);
}

static HomeBosInput rndInput(bool* dirty) {
	*dirty = true;
	if (PAD_justPressed(BTN_B)) {
		rndClose();
		lib = rnd_from_lib;
		return HOMEBOS_HANDLED;
	}
	if (PAD_justPressed(BTN_L1) || PAD_justPressed(BTN_R1)) {
		rndScopeStep(PAD_justPressed(BTN_L1) ? -1 : 1);
		return HOMEBOS_HANDLED;
	}
	if (rnd_t0) { // spinning: A hurries it to its last part
		if (PAD_justPressed(BTN_A)) {
			uint32_t now = SDL_GetTicks();
			if (now - rnd_t0 < RND_SPIN_MS - RND_HURRY_MS)
				rnd_t0 = now - (RND_SPIN_MS - RND_HURRY_MS);
		}
		return HOMEBOS_HANDLED;
	}
	if (rnd_npool == 0)
		return HOMEBOS_HANDLED;
	if (PAD_justPressed(BTN_Y))
		rndSpin();
	else if (PAD_justPressed(BTN_A)) {
		Entry* e = rnd_reel[RND_LAND];
		readyResume(e);
		resume.should_resume = resume.can_resume;
		MenuTabs_markHomeLaunch();
		Entry_open(e);
	}
	return HOMEBOS_HANDLED;
}
