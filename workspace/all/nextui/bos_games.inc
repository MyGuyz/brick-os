// เกม v2 (DESIGN.md 6.2–6.4), drawn from bos_ui: step 1 the console wheel, step 2 the console's games as big covers
// at their own shape (6.3), a cover with its info (6.3b) or a list (6.4). SELECT goes round them; the last one
// chosen is the view of every console. Included at the end of home_bos.c (shares tween/cover helpers).

#define FAV_PATH COLLECTIONS_PATH "/Favorites.txt"
#define VIEW_PATH USERDATA_PATH "/bos_games_view.txt" // the view of every console, the last one chosen: 0 1 2 (6.3)
#define LIST_ROWS 5

typedef struct {
	char path[MAX_PATH]; // console folder, or FAV_PATH
	char name[128];		 // the folder name without its "(TAG)"
	char tag[32];
	int count;
	bool fav;
	SDL_Surface* pic;	 // the picture as loaded (NULL: none, see tried)
	bool tried;
	SDL_Surface* big; // pic fitted to the centre box, made once: every size is drawn from it (carPic)
} BgConsole;
static BgConsole* bg_cons;
static int bg_ncons, bg_sel;
static float bg_pos, bg_vel; // wheel position shown and its speed (springStep)
static uint32_t bg_start, bg_last; // moving (non-zero) / the last step's time
static Directory* bg_games; // the selected console's list (Directory_new)
static int bg_games_for = -1, bg_gsel, bg_gtop;
static float bg_gpos, bg_gvel;
static uint32_t bg_gstart, bg_glast;
static bool bg_step2; // showing the console's games
static bool bg_listmode, bg_infomode; // the view (6.4 list, 6.3b cover + info; neither: 6.3 covers)
static bool bg_built;
static uint32_t bg_menu_down;
// The game to stand on whenever its console's list is loaded (BosGames_restore). Kept until the first move: the
// page is reset and its list loaded again (Home_reset) after the restore.
static char bg_want_rom[MAX_PATH];
// A folder inside the console (DESIGN §6.4c): its games on this same page; "" is the console itself
static char bg_folder[MAX_PATH];
typedef struct {
	char path[MAX_PATH];
	int count;
	char first[3][MAX_PATH]; // its first games by name: the small covers on its card
} BgFolder;
static BgFolder* bg_fold;
static int bg_nfold;
// Search (DESIGN §6.4b): its results are step 2 of this page, the games of every console that match. B goes back to
// where Y was pressed: the wheel, a console's games (on the same game) or Home.
static bool bg_search;		// step 2 shows the search's results (bg_games is them)
static char bg_query[128];
static bool bg_s_step2, bg_s_home; // before the search: on a console's games; on Home
static char bg_s_rom[MAX_PATH];	   // the game stood on before

// the wheel (§6.2, board v2-GamesMotion): the centred console fills the middle, the others keep their size; box
// w, h, how much lower than the centre, alpha, one and two steps out. In between, everything follows the distance.
static const struct {
	int w, h, drop;
	float a;
} WSLOT[3] = {{640, 440, 0, 1.0f}, {300, 270, 40, 0.85f}, {220, 198, 60, 0.6f}};
#define WSTEP1 420 // the neighbour's centre from the middle
#define WSTEP2 180 // and the next one's from the neighbour's

int BosGames_page(void) {
	return bg_step2 ? 11 : 10;
}

bool BosGames_active(void) {
	return stack && stack->count == 1 && MenuTabs_current() == MENU_TAB_CONSOLES;
}

static void freePics(BgConsole* c) {
	GFX_freeSurfaceAndTexture(c->big);
	c->big = NULL;
	if (c->pic)
		SDL_FreeSurface(c->pic);
	c->pic = NULL;
	c->tried = false;
}

static void freeConsoles(void) {
	for (int i = 0; i < bg_ncons; i++)
		freePics(&bg_cons[i]);
	free(bg_cons);
	bg_cons = NULL;
	bg_ncons = 0;
}

static void bgBuild(void) {
	freeConsoles();
	Directory* root = Directory_new((char*)ROMS_PATH, 0);
	int n = root && root->entries ? root->entries->count : 0;
	bg_cons = calloc((size_t)n + 1, sizeof(BgConsole));
	if (!bg_cons) {
		if (root)
			Directory_free(root);
		return;
	}
	BgConsole* f = &bg_cons[bg_ncons++]; // ★ รายการโปรด is always the first slot (0 games: "ยังไม่มีเกม")
	snprintf(f->path, MAX_PATH, "%s", FAV_PATH);
	snprintf(f->name, sizeof(f->name), "%s", I18N_text("Favorites"));
	f->count = countLines(FAV_PATH);
	f->fav = true;
	for (int i = 0; i < n; i++) {
		Entry* e = root->entries->items[i];
		BgConsole* c = &bg_cons[bg_ncons++];
		snprintf(c->path, MAX_PATH, "%s", e->path);
		snprintf(c->name, sizeof(c->name), "%s", e->name);
		tagOf(e->path, c->tag, sizeof(c->tag));
		if (!c->tag[0]) { // the folder itself is "Name (TAG)": tagOf reads the parent's last ( ), use our own name
			const char* o = strrchr(e->path, '(');
			const char* cl = o ? strchr(o, ')') : NULL;
			if (o && cl && cl - o > 1)
				snprintf(c->tag, sizeof(c->tag), "%.*s", (int)(cl - o - 1), o + 1);
		}
		c->count = -1;
	}
	// game counts from the launcher's own index (path \t name \t count)
	FILE* fp = fopen(USERDATA_PATH "/emulist_cache.txt", "r");
	if (fp) {
		char line[MAX_PATH * 2];
		while (fgets(line, sizeof(line), fp)) {
			if (line[0] == '#')
				continue;
			char* t1 = strchr(line, '\t');
			if (!t1)
				continue;
			*t1 = '\0';
			char* t2 = strchr(t1 + 1, '\t');
			if (!t2)
				continue;
			for (int i = 0; i < bg_ncons; i++)
				if (!strcmp(bg_cons[i].path, line))
					bg_cons[i].count = atoi(t2 + 1);
		}
		fclose(fp);
	}
	if (root)
		Directory_free(root);
	if (bg_sel >= bg_ncons)
		bg_sel = bg_ncons > 0 ? bg_ncons - 1 : 0;
	bg_pos = (float)bg_sel;
	bg_built = true;
}

static int viewRead(void) { // 0 ปกใหญ่, 1 ปก + ข้อมูล, 2 รายการ
	FILE* f = fopen(VIEW_PATH, "r");
	int v = 0;
	if (f) {
		if (fscanf(f, "%d", &v) != 1)
			v = 0;
		fclose(f);
	}
	return v < 0 || v > 2 ? 0 : v;
}

// SELECT: ปกใหญ่ -> ปก + ข้อมูล -> รายการ -> ปกใหญ่ (6.3), the same for every console from then on
static void nextView(void) {
	int v = (bg_infomode ? 1 : bg_listmode ? 2 : 0) + 1;
	v = v > 2 ? 0 : v;
	bg_infomode = v == 1, bg_listmode = v == 2;
	FILE* f = fopen(VIEW_PATH, "w");
	if (f) {
		fprintf(f, "%d\n", v);
		fclose(f);
	}
	bg_gpos = (float)bg_gsel;
	bg_gstart = 0;
}

static bool notGame(const char* name) { // other OSes' art folders and game lists, hidden files
	return name[0] == '.' || !strncasecmp(name, "Imgs", 4) || !strncasecmp(name, "miyoogamelist", 13);
}

// a folder's games (its files and folders), and the first three by name
static void folderScan(BgFolder* f) {
	f->count = 0;
	for (int k = 0; k < 3; k++)
		f->first[k][0] = '\0';
	DIR* d = opendir(f->path);
	if (!d)
		return;
	Hash* parts = Content_discParts(f->path); // a .cue's tracks: one game
	struct dirent* de;
	while ((de = readdir(d))) {
		if (notGame(de->d_name) || (parts && Hash_get(parts, de->d_name)))
			continue;
		f->count++;
		char p[MAX_PATH];
		snprintf(p, sizeof(p), "%s/%s", f->path, de->d_name);
		for (int k = 0; k < 3; k++)
			if (!f->first[k][0] || strcasecmp(p, f->first[k]) < 0) {
				for (int j = 2; j > k; j--)
					snprintf(f->first[j], MAX_PATH, "%s", f->first[j - 1]);
				snprintf(f->first[k], MAX_PATH, "%s", p);
				break;
			}
	}
	closedir(d);
	if (parts)
		Hash_free(parts);
}

// a game kept in its own folder (Game/Game.cue or .m3u) is one game, not a folder: its .cue as a ROM entry
static Entry* folderGame(Entry* e) {
	char gf[MAX_PATH];
	if (e->type != ENTRY_DIR || !dirGameFile(e->path, gf))
		return e;
	Entry* g = Entry_newNamed(gf, ENTRY_ROM, e->name);
	if (!g)
		return e;
	Entry_free(e);
	return g;
}

static BgFolder* folderOf(Entry* e) {
	for (int i = 0; e && e->type == ENTRY_DIR && i < bg_nfold; i++)
		if (!strcmp(bg_fold[i].path, e->path))
			return &bg_fold[i];
	return NULL;
}

static void bgLoadGames(void) {
	if (bg_search || (bg_games_for == bg_sel && bg_games))
		return;
	if (bg_games)
		Directory_free(bg_games);
	if (bg_ncons > 0 && bg_folder[0]) { // a folder of another console (the wheel moved): its console's own games
		size_t l = strlen(bg_cons[bg_sel].path);
		if (strncmp(bg_folder, bg_cons[bg_sel].path, l) || bg_folder[l] != '/')
			bg_folder[0] = '\0';
	}
	bg_games = bg_ncons > 0 ? Directory_new(bg_folder[0] ? bg_folder : bg_cons[bg_sel].path, 0) : NULL;
	free(bg_fold);
	bg_fold = NULL;
	bg_nfold = 0;
	// other OSes' art folders and game lists left in a console's folder (Imgs_*, miyoogamelist.xml) aren't games
	if (bg_games && bg_games->entries) {
		Array* a = bg_games->entries;
		int w = 0;
		for (int i = 0; i < a->count; i++) {
			Entry* e = a->items[i];
			const char* base = strrchr(e->path, '/');
			base = base ? base + 1 : e->path;
			bool junk = (e->type == ENTRY_DIR && !strncasecmp(base, "Imgs", 4)) || !strncasecmp(base, "miyoogamelist", 13);
			BgFolder f;
			e = folderGame(e);
			if (!junk && e->type == ENTRY_DIR) { // a folder with no games isn't shown (§6.4c)
				snprintf(f.path, sizeof(f.path), "%s", e->path);
				folderScan(&f);
				junk = f.count == 0;
				BgFolder* n = junk ? NULL : realloc(bg_fold, (bg_nfold + 1) * sizeof(BgFolder));
				if (n) {
					bg_fold = n;
					bg_fold[bg_nfold++] = f;
				}
			}
			if (junk)
				Entry_free(e);
			else
				a->items[w++] = e;
		}
		a->count = w;
	}
	bg_games_for = bg_sel;
	bg_gsel = bg_gtop = 0;
	bg_gpos = 0;
	bg_gstart = 0;
	int view = viewRead();
	bg_listmode = view == 2, bg_infomode = view == 1;
	if (bg_want_rom[0] && bg_games && bg_games->entries) {
		for (int i = 0; i < bg_games->entries->count; i++) {
			Entry* e = bg_games->entries->items[i];
			size_t l = strlen(e->path); // the game itself, or the folder it is in
			if (!strncmp(e->path, bg_want_rom, l) && (bg_want_rom[l] == '\0' || bg_want_rom[l] == '/')) {
				bg_gsel = i;
				bg_gpos = (float)i;
				break;
			}
		}
	}
}

// Back from a game: เกม opens on that console's games, standing on the game. The launcher's own restore walks its
// directory stack into the console, which is the old list page; nextui.c pops that and calls this.
void BosGames_restore(const char* console_path, const char* rom_path) {
	if (!bg_built)
		bgBuild();
	bg_search = false; // the list below replaces the results
	for (int i = 0; i < bg_ncons; i++) {
		if (strcmp(bg_cons[i].path, console_path))
			continue;
		bg_sel = i;
		bg_pos = (float)i;
		bg_start = 0;
		snprintf(bg_want_rom, sizeof(bg_want_rom), "%s", rom_path ? rom_path : "");
		bg_folder[0] = '\0'; // a game in a folder: back in that folder
		size_t l = strlen(console_path);
		const char* sl = rom_path ? strrchr(rom_path, '/') : NULL;
		if (sl && (size_t)(sl - rom_path) > l && !strncmp(rom_path, console_path, l) && rom_path[l] == '/')
			snprintf(bg_folder, sizeof(bg_folder), "%.*s", (int)(sl - rom_path), rom_path);
		bg_games_for = -1;
		bgLoadGames();
		bg_step2 = true;
		return;
	}
}

// Home's Ports (§5.3b): เกม opened straight on that console's games; B goes back to Home, not to the wheel
static bool bg_from_home;
void BosGames_openConsole(const char* console_path) {
	bg_step2 = false;
	BosGames_restore(console_path, NULL);
	bg_from_home = bg_step2;
}

// the search's results go; the page is as it was before Y (bg_s_home: the caller goes on to Home)
void BosGames_endSearch(void) {
	if (!bg_search)
		return;
	bg_search = false;
	if (bg_games)
		Directory_free(bg_games);
	bg_games = NULL;
	bg_games_for = -1;
	bg_step2 = bg_s_step2;
	snprintf(bg_want_rom, sizeof(bg_want_rom), "%s", bg_s_rom);
}

Entry* BosGames_focusedGame(void);
bool BosGames_search(bool from_home, bool* dirty) {
	char* q = UIKeyboard_openEx("Search", KB_START_CANCELS);
	requestBackgroundReupload(); // the keyboard cleared every GPU layer
	PAD_poll();
	PAD_reset();
	*dirty = true;
	if (!q || !q[0]) { // nothing typed: the page stays as it is
		free(q);
		return false;
	}
	if (from_home)
		GameList_openTab(MENU_TAB_CONSOLES, dirty);
	if (!bg_built)
		bgBuild();
	if (!bg_search) { // a new search (Y on the results searches again and keeps where B goes)
		Entry* e = BosGames_focusedGame();
		bg_s_step2 = bg_step2;
		bg_s_home = from_home;
		snprintf(bg_s_rom, sizeof(bg_s_rom), "%s", e ? e->path : "");
	}
	snprintf(bg_query, sizeof(bg_query), "%s", q);
	Content_setSearchQuery(q);
	free(q);
	if (bg_games)
		Directory_free(bg_games);
	bg_games = Directory_new(FAUX_SEARCH_PATH, 0);
	for (int i = 0; bg_games && i < bg_games->entries->count; i++) { // "Name (PS)": the console is the line under it
		Entry* e = bg_games->entries->items[i];
		char tag[32], end[40];
		tagOf(e->path, tag, sizeof(tag));
		snprintf(end, sizeof(end), " (%s)", tag);
		size_t n = strlen(e->name), m = strlen(end);
		if (tag[0] && n > m && !strcmp(e->name + n - m, end))
			e->name[n - m] = '\0';
	}
	bg_games_for = -1;
	bg_search = true;
	bg_step2 = true;
	bg_gsel = bg_gtop = 0;
	bg_gpos = 0;
	bg_gstart = 0;
	int view = viewRead();
	bg_listmode = view == 2, bg_infomode = view == 1;
	return true;
}

// a search result's console, as the wheel names it ("" if none)
static const char* consoleOf(Entry* e) {
	for (int i = 0; i < bg_ncons; i++) {
		size_t l = strlen(bg_cons[i].path);
		if (!bg_cons[i].fav && !strncmp(e->path, bg_cons[i].path, l) && e->path[l] == '/')
			return bg_cons[i].name;
	}
	return "";
}

// the line under a result's name: its console (narrow: its tag, as Home's "FC · วันนี้"), then when it was last played
static void searchMeta(Entry* e, char* meta, size_t size, bool narrow) {
	char t[160], tag[32];
	tagOf(e->path, tag, sizeof(tag));
	snprintf(t, sizeof(t), meta[0] ? "%s · %s" : "%s", narrow && tag[0] ? tag : consoleOf(e), meta);
	snprintf(meta, size, "%s", t);
}

void BosGames_reset(void) {
	bg_built = false;
	bg_games_for = -1;
}

// Favorites: a collection (Collections/Favorites.txt, SD-relative ROM paths), so the Collections tab shows it too
// true: it was added
static bool toggleFavorite(const char* rom_path) {
	const char* rel = rom_path + strlen(SDCARD_PATH);
	static char lines[512][MAX_PATH];
	int n = 0;
	bool had = false;
	FILE* f = fopen(FAV_PATH, "r");
	if (f) {
		char line[MAX_PATH];
		while (n < 512 && fgets(line, sizeof(line), f)) {
			line[strcspn(line, "\r\n")] = '\0';
			if (!line[0])
				continue;
			if (!strcmp(line, rel)) {
				had = true;
				continue;
			}
			snprintf(lines[n++], MAX_PATH, "%s", line);
		}
		fclose(f);
	}
	if (!had && n < 512)
		snprintf(lines[n++], MAX_PATH, "%s", rel);
	mkdir(COLLECTIONS_PATH, 0755);
	if (n == 0) {
		unlink(FAV_PATH);
		return false;
	}
	f = fopen(FAV_PATH, "w");
	if (!f)
		return false;
	for (int i = 0; i < n; i++)
		fprintf(f, "%s\n", lines[i]);
	fclose(f);
	return !had;
}

// ---- the console picture (§6.2): <console>/.media/console.png, else the OS's picture (brightened), else none ----
static SDL_Surface* consolePic(BgConsole* c) {
	if (c->tried)
		return c->pic;
	c->tried = true;
	if (c->fav)
		return NULL;
	char path[MAX_PATH];
	snprintf(path, sizeof(path), "%s/.media/console.png", c->path);
	SDL_Surface* raw = exists(path) ? IMG_Load(path) : NULL;
	if (!raw) {
		const char* base = strrchr(c->path, '/');
		const char* id = Pad_idForFolder(base ? base + 1 : c->path);
		if (id) {
			snprintf(path, sizeof(path), "%s/bos/consoles/%s.png", RES_PATH, id);
			raw = IMG_Load(path);
		}
	}
	if (raw) {
		c->pic = SDL_ConvertSurfaceFormat(raw, SDL_PIXELFORMAT_ARGB8888, 0);
		SDL_FreeSurface(raw);
	}
	return c->pic;
}

#define WBOX_W(ad) byDist(ad, WSLOT[0].w, WSLOT[1].w, WSLOT[2].w)
#define WBOX_H(ad) byDist(ad, WSLOT[0].h, WSLOT[1].h, WSLOT[2].h)
#define WALPHA(ad) byDist(ad, WSLOT[0].a, WSLOT[1].a, WSLOT[2].a)

static SDL_Surface* consoleBig(BgConsole* c) { // the picture fitted (contain) into the centre box, made once
	if (c->big)
		return c->big;
	SDL_Surface* p = consolePic(c);
	if (!p)
		return NULL;
	int bw = BOS_px(WSLOT[0].w), bh = BOS_px(WSLOT[0].h);
	float k3 = fminf(bw / (float)p->w, bh / (float)p->h);
	int w = (int)(p->w * k3), h = (int)(p->h * k3);
	SDL_Surface* d = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
	if (!d)
		return NULL;
	SDL_SetSurfaceBlendMode(p, SDL_BLENDMODE_NONE);
	SDL_BlitScaled(p, NULL, d, NULL);
	SDL_SetSurfaceBlendMode(d, SDL_BLENDMODE_BLEND);
	c->big = d;
	return d;
}

// A card of the wheel: ★ รายการโปรด (the star in warn), or สุ่มเกม's ทุกเครื่อง (dice: the dice in BOS_APP_RANDOM, §6.12);
// surface, radius 32, 69 % x 90 % of the centre box, the icon half its height. Made once (again if the theme's surface
// colour changes) and drawn at every size by the GPU, as the consoles' pictures: drawing it by hand each frame of a
// move made the whole band change, so it was uploaded again every frame (DESIGN 6.2).
static SDL_Surface* wheelCardPic(bool dice) {
	static SDL_Surface* pic[2];
	static uint32_t made_rgb[2];
	uint32_t rgb = BOS_theme()->surface;
	if (pic[dice] && made_rgb[dice] == rgb)
		return pic[dice];
	if (pic[dice])
		GFX_freeSurfaceAndTexture(pic[dice]);
	int h = BOS_px(WSLOT[0].h) * 90 / 100, w = h * 69 / 100;
	pic[dice] = carShape(w, h, h * 32 / 311, 0, rgb);
	if (pic[dice]) {
		int ic = h / 2;
		BOS_icon(pic[dice], dice ? "dice" : "star", dice ? BOS_APP_RANDOM : BOS_C_WARN, 1, (w - ic) / 2, (h - ic) / 2, ic);
		made_rgb[dice] = rgb;
	}
	return pic[dice];
}

static void wheelItem(SDL_Surface* s, BgConsole* c, float ad, int cx, int top) {
	int bw = BOS_px((int)WBOX_W(ad)), bh = BOS_px((int)WBOX_H(ad));
	float a = WALPHA(ad);
	int bx = cx - bw / 2;
	if (!c || c->fav) {
		int h = bh * 90 / 100, w = h * 69 / 100;
		carPic(s, wheelCardPic(!c), (SDL_Rect){cx - w / 2, top + (bh - h) / 2, w, h}, a);
		return;
	}
	SDL_Surface* p = consoleBig(c);
	if (p) { // the centre copy scaled to this box, faded (by the GPU)
		float k3 = fminf(bw / (float)p->w, bh / (float)p->h);
		int w = (int)(p->w * k3 + 0.5f), h = (int)(p->h * k3 + 0.5f);
		carPic(s, p, (SDL_Rect){cx - w / 2, top + (bh - h) / 2, w, h}, a);
		return;
	}
	// no picture: the console's tag as a wordmark on a surface card (radius 28)
	int h = bh * 60 / 100, y = top + (bh - h) / 2;
	BOS_rrect(s, bx + bw / 10, y, bw * 8 / 10, h, BOS_px(28), over(BOS_theme()->surface, a));
	const char* t = c->tag[0] ? c->tag : c->name;
	int px = h * 30 / 100;
	char fitted[64];
	BOS_fit(t, px, 700, bw * 7 / 10, fitted, sizeof(fitted));
	BOS_textMid(s, fitted, px, 700, BOS_C_TEXT, a, cx - BOS_textW(fitted, px, 700) / 2, y + h / 2);
}

static float wrapD(float d, int n) { // the shortest way round the wheel
	while (d > n / 2.0f)
		d -= n;
	while (d < -n / 2.0f)
		d += n;
	return d;
}

static int bg_band_y[4], bg_band_h[4]; // the rows that move: of the wheel, of the covers, of the list, of ปก + ข้อมูล

// The wheel's pictures at pos, slots 0..n-1 (slot(i): the slot's console, NULL: สุ่มเกม's ทุกเครื่อง), the centre box
// starting at top. Farthest first, so the nearer ones (and last the centred one) are drawn over them.
static void wheelPics(SDL_Surface* s, int n, float pos, BgConsole* (*slot)(int), int top) {
	int order[64], no = 0;
	for (int i = 0; i < n && no < 64; i++) {
		float d = n > 4 ? wrapD(i - pos, n) : i - pos;
		if (fabsf(d) <= 2.6f)
			order[no++] = i;
	}
	for (int a1 = 0; a1 < no; a1++)
		for (int b1 = a1 + 1; b1 < no; b1++) {
			float da = fabsf(n > 4 ? wrapD(order[a1] - pos, n) : order[a1] - pos);
			float db = fabsf(n > 4 ? wrapD(order[b1] - pos, n) : order[b1] - pos);
			if (db > da) {
				int t = order[a1];
				order[a1] = order[b1];
				order[b1] = t;
			}
		}
	for (int k = 0; k < no; k++) {
		int i = order[k];
		float d = n > 4 ? wrapD(i - pos, n) : i - pos, ad = fabsf(d);
		float off = ad <= 1 ? ad * WSTEP1 : WSTEP1 + (ad - 1) * WSTEP2;
		int cx = s->w / 2 + BOS_px((int)(d < 0 ? -off : off));
		int bh = BOS_px((int)WBOX_H(ad));
		// every box centred on the centre one's middle, the side ones lower by their drop
		int y = top + (BOS_px(WSLOT[0].h) - bh) / 2 + BOS_px((int)byDist(ad, WSLOT[0].drop, WSLOT[1].drop, WSLOT[2].drop));
		wheelItem(s, slot(i), ad, cx, y);
	}
}

// Under the wheel: the centred slot's name 56/700 and its count 30 text2; the page dots of n slots, sel the current
// one, centred 12 above the hint bar (only while they fit)
static void wheelCaption(SDL_Surface* s, const char* name, const char* cnt, int n, int sel, int top) {
	int ny = top + BOS_px(WSLOT[0].h) + BOS_px(20);
	centredName(s, name, BOS_FS_TITLE, 700, BOS_C_TEXT, 1, ny);
	ny += (int)(BOS_FS_TITLE * 1.15f) + BOS_px(2);
	BOS_text(s, cnt, BOS_FS_SMALL, 400, BOS_C_TEXT2, 1, (s->w - BOS_textW(cnt, BOS_FS_SMALL, 400)) / 2, ny);
	int dw = BOS_px(10), cur = BOS_px(28), gap = BOS_px(8), total = (n - 1) * (dw + gap) + cur;
	if (total < s->w - 2 * BOS_px(BOS_PAGE_PAD)) {
		int x = (s->w - total) / 2, y = s->h - BOS_px(BOS_BAR_H) - BOS_px(12) - dw;
		for (int i = 0; i < n; i++) {
			int w = i == sel ? cur : dw;
			BOS_rrect(s, x, y, w, dw, dw / 2, i == sel ? BOS_C_TEXT : BOS_theme()->surface2);
			x += w + gap;
		}
	}
}

// the cover tone (DESIGN 5.13) of the centred slot: its picture's colour; ★ in warn, ทุกเครื่อง in its app colour
static void wheelTone(SDL_Surface* s, BgConsole* c, int top) {
	uint32_t rgb = !c ? BOS_APP_RANDOM : c->fav ? 0xFFD60A : 0;
	if (c && !c->fav)
		rgb = toneOf(c->path, consoleBig(c));
	toneTarget(rgb);
	toneDraw(s, top + BOS_px(WSLOT[0].h) / 2, BOS_px(WSLOT[0].h) * 2, 0.45f);
}

// the cover tone of a game: its cover (the one the page draws at w x h); none for a folder
static void gameTone(Entry* e, int w, int h) {
	SDL_Surface* pic = NULL;
	if (e && e->type == ENTRY_ROM)
		HomeArt_cover(e->path, w, h, BOS_px(24), &pic);
	uint32_t c = e && e->type == ENTRY_ROM ? toneOf(e->path, pic) : 0;
	if (c || !e || e->type != ENTRY_ROM)
		toneTarget(c);
}

static BgConsole* wheelCons(int i) {
	return &bg_cons[i];
}

// While the wheel is still: decode the nearest console picture not loaded yet and make its texture (one step a frame),
// so the first move over consoles never stops for a PNG or an upload (DESIGN 6.2). Sets pending while any is left, for the next frame.
static void wheelPreload(int n, int sel, bool moving, BgConsole* (*slot)(int)) {
	if (moving)
		return;
	for (int d = 1; d <= 3; d++)
		for (int sgn = 1; sgn >= -1; sgn -= 2) {
			int i = ((sel + sgn * d) % n + n) % n;
			BgConsole* c = slot(i);
			if (c && !c->fav && (!c->tried || (c->pic && !c->big))) {
				consoleBig(c);
				pending = true;
				return;
			}
			if (c && c->big && !c->big->userdata && carSprites()) { // its texture too (a first upload is ~10-25 ms)
				PLAT_textureForSurface(c->big);
				pending = true;
				return;
			}
		}
}

static void wheelRender(SDL_Surface* s) {
	barTitle(s, I18N_text("Games"));
	int top = BOS_px(BOS_BAR_H) + BOS_px(18);
	bg_band_y[0] = 0;
	bg_band_h[0] = top + BOS_px(WSLOT[0].h); // no console hangs lower than the centre one
	int n = bg_ncons;
	wheelTone(s, n > 0 ? &bg_cons[bg_sel] : NULL, top);
	wheelPics(s, n, bg_pos, wheelCons, top);
	if (n > 0)
		wheelPreload(n, bg_sel, bg_start != 0, wheelCons);
	BOS_benchLap("wheel");
	if (n == 0 || BOS_partialOn())
		return;
	// the centred console's name under its picture, then "<N> เกม"
	BgConsole* c = &bg_cons[bg_sel];
	char cnt[64];
	if (c->count > 0)
		snprintf(cnt, sizeof(cnt), I18N_text(c->count == 1 ? "%d game" : "%d games"), c->count);
	else if (c->count == 0)
		snprintf(cnt, sizeof(cnt), "%s", I18N_text("No games yet"));
	else
		cnt[0] = '\0';
	wheelCaption(s, c->name, cnt, n, bg_sel, top);
	BOS_benchLap("name+dots");
	if (pick_kind) {
		BosHint p[] = {{"A", I18N_text(pick_kind == PICK_CONSOLE ? "Choose" : "Open")}, {"B", I18N_text("Cancel")},
					   {"Y", I18N_text("Search")}};
		BOS_hintBar(s, p, pick_kind == PICK_GAME ? 3 : 2, NULL, 0); // Y ค้นหา: เปิดเกม… only
		return;
	}
	BosHint r[] = {{"A", I18N_text("Open")}, {"B", I18N_text("Back")}, {"Y", I18N_text("Search")}};
	BOS_hintBar(s, r, 3, NULL, 0);
	BOS_benchLap("hint");
}

// ---- step 2: the console's games ----
static int gamesCount(void) {
	return bg_games && bg_games->entries ? bg_games->entries->count : 0;
}

// a folder's card (§6.4c): the folder icon over the small covers of its first games
static void folderCard(SDL_Surface* s, Entry* e, SDL_Rect b, int r, float a) {
	BOS_rrect(s, b.x, b.y, b.w, b.h, r, over(BOS_theme()->surface, a));
	BgFolder* f = folderOf(e);
	int n = 0;
	for (int k = 0; f && k < 3; k++)
		n += f->first[k][0] != '\0';
	int ic = b.h / 3, mh = n ? b.h / 4 : 0, mw = mh * 3 / 4, gap = b.h / 40 + 1;
	int top = b.y + (b.h - ic - (n ? gap * 3 + mh : 0)) / 2;
	BOS_icon(s, "folder", BOS_C_TEXT2, a, b.x + (b.w - ic) / 2, top, ic);
	int x = b.x + (b.w - n * mw - (n - 1) * gap) / 2, y = top + ic + gap * 3;
	for (int k = 0; k < n; k++, x += mw + gap) {
		SDL_Surface* pic = NULL;
		if (HomeArt_cover(f->first[k], mw, mh, BOS_px(6), &pic) == HOMEART_LOADING)
			pending = true;
		if (pic)
			BOS_blit(pic, s, x, y, a);
		else
			BOS_rrect(s, x, y, mw, mh, BOS_px(6), over(BOS_theme()->bg, a));
	}
}

static void gamePic(SDL_Surface* s, Entry* e, int x, int y, int w, int h, int r, float a, bool ring) {
	SDL_Surface* pic = NULL;
	if (e->type == ENTRY_ROM) {
		HomeArtState st = HomeArt_cover(e->path, w, h, r, &pic);
		if (st == HOMEART_LOADING)
			pending = true;
	}
	if (pic) {
		BOS_blit(pic, s, x, y, a);
	} else if (e->type == ENTRY_DIR) {
		folderCard(s, e, (SDL_Rect){x, y, w, h}, r, a);
	} else {
		BOS_rrect(s, x, y, w, h, r, over(BOS_theme()->surface, a));
		int ic = h / 3;
		BOS_icon(s, e->type == ENTRY_DIR ? "folder" : "game", BOS_C_TEXTOFF, a, x + (w - ic) / 2, y + (h - ic) / 2, ic);
	}
	if (ring) // last, over the picture (DESIGN 1: draw order)
		BOS_focusRing(s, x, y, w, h, r);
}

static void lastPlayed(Entry* e, char* out, size_t size) {
	out[0] = '\0';
	BgFolder* f = folderOf(e);
	if (f) { // a folder: "โฟลเดอร์ · 3 เกม"
		snprintf(out, size, I18N_text("Folder · %d games"), f->count);
		return;
	}
	GameInfo gi;
	if (e->type == ENTRY_ROM && GameInfo_prefetch(e->path, &gi) && gi.has_time && gi.last_played > 0) {
		char when[64];
		GameInfo_whenText(time(NULL), gi.last_played, when, sizeof(when));
		if (when[0] >= 'A' && when[0] <= 'Z')
			when[0] += 'a' - 'A';
		snprintf(out, size, I18N_text("Last played %s"), when);
	}
}

static bool canResume(Entry* e) {
	if (e->type != ENTRY_ROM)
		return false;
	ResumeState rs;
	readyResumeInto(e, &rs);
	return rs.can_resume;
}

// A direction held long enough to race through the games: the letter going by, large (§5.7)
static bool bg_letter_shown;
static void heldLetter(SDL_Surface* s, Entry* e, int cx, int cy, bool sprite) {
	bg_letter_shown = false;
	if (PAD_heldRepeats(BTN_LEFT | BTN_RIGHT | BTN_UP | BTN_DOWN) <= 5 || !e->name[0])
		return;
	char ch[8] = {0};
	unsigned char c0 = (unsigned char)e->name[0];
	int n = c0 < 0x80 ? 1 : c0 < 0xE0 ? 2 : c0 < 0xF0 ? 3 : 4;
	for (int i = 0; i < n && e->name[i]; i++)
		ch[i] = e->name[i];
	if (n == 1 && ch[0] >= 'a' && ch[0] <= 'z')
		ch[0] -= 32;
	int box = BOS_px(168), px = BOS_px(104);
	bg_letter_shown = true;
	if (sprite && carSprites()) { // over the covers (GPU sprites): a sprite of its own, made once a letter
		static SDL_Surface* ls;
		static char lch[8];
		if (!ls || strcmp(lch, ch)) {
			GFX_freeSurfaceAndTexture(ls);
			ls = carShape(box, box, BOS_px(36), 0, BOS_theme()->focus);
			if (ls)
				BOS_textMid(ls, ch, px, 700, BOS_theme()->onfocus, 1, (box - BOS_textW(ch, px, 700)) / 2, box / 2);
			snprintf(lch, sizeof(lch), "%s", ch);
		}
		SDL_Texture* t = ls ? PLAT_textureForSurface(ls) : NULL;
		if (t) {
			PLAT_spriteAdd(t, NULL, &(SDL_Rect){cx - box / 2, cy - box / 2, box, box}, 255, NULL);
			return;
		}
	}
	BOS_rrect(s, cx - box / 2, cy - box / 2, box, box, BOS_px(36), BOS_theme()->focus);
	BOS_textMid(s, ch, px, 700, BOS_theme()->onfocus, 1, cx - BOS_textW(ch, px, 700) / 2, cy);
}

// ---- §6.3 v3 ปกใหญ่: every cover as high as the others, as wide as its own shape ----
#define CV_H 470	// the focused card's height
#define CV_GAP 28	// between two cards (scaled with them)
#define CV_R 20
#define CV_MINA 0.6f // a card's width: 0.6 to 1.8 times its height; a picture beyond sits whole in the middle
#define CV_MAXA 1.8f

// e's cover at its own shape, made once at the focused size (NULL while it loads or for a folder); *aspect: its card's
// width / height (a folder or a picture on its way: square)
static SDL_Surface* cvPic(Entry* e, float* aspect) {
	SDL_Surface* pic = NULL;
	if (e->type == ENTRY_ROM && HomeArt_coverFit(e->path, BOS_px(CV_H * CV_MAXA), BOS_px(CV_H), BOS_px(CV_R), &pic) == HOMEART_LOADING)
		pending = true;
	float a = pic && pic->h > 0 ? (float)pic->w / pic->h : e->type == ENTRY_ROM ? HomeArt_consoleAspect(e->path) : 1.0f;
	*aspect = a < CV_MINA ? CV_MINA : a > CV_MAXA ? CV_MAXA : a;
	return pic;
}

static float cvScale(float ad) {
	return byDist(ad, 1, 0.62f, 0.45f);
}

// The centre x of game i (from the middle) when f is focused and still: the cards side by side, gap between
static float cvRest(int f, int i, const float* asp, int lo) {
	float h = (float)BOS_px(CV_H), x = 0;
	int dir = i > f ? 1 : -1;
	for (int j = f; j != i; j += dir) {
		float w0 = asp[j - lo] * h * cvScale(fabsf((float)(j - f))), w1 = asp[j + dir - lo] * h * cvScale(fabsf((float)(j + dir - f)));
		float g = BOS_px(CV_GAP) * cvScale(fabsf((float)(j - f)) + 0.5f);
		x += dir * (w0 / 2 + g + w1 / 2);
	}
	return x;
}

static void coversRender(SDL_Surface* s, int top) {
	int ng = gamesCount();
	if (ng == 0)
		return;
	Entry* e = bg_games->entries->items[bg_gsel];
	gameTone(e, BOS_px(CV_H * CV_MAXA), BOS_px(CV_H));
	int ch = BOS_px(CV_H), cy = top + ch / 2;
	toneDraw(s, cy, ch * 2, 0.45f); // under the covers' sprites
	// the games near the position, their pictures and card shapes
	float p = bg_gpos;
	int lo = (int)floorf(p) - 5, hi = (int)ceilf(p) + 5;
	lo = lo < 0 ? 0 : lo, hi = hi > ng - 1 ? ng - 1 : hi;
	float asp[16];
	SDL_Surface* pics[16];
	for (int i = lo; i <= hi; i++)
		pics[i - lo] = cvPic(bg_games->entries->items[i], &asp[i - lo]);
	int f0 = (int)floorf(p), f1 = f0 + 1;
	float t = p - f0;
	f0 = f0 < lo ? lo : f0 > hi ? hi : f0, f1 = f1 < lo ? lo : f1 > hi ? hi : f1;
	int order[16], no = 0;
	for (int i = lo; i <= hi; i++)
		order[no++] = i;
	for (int a = 0; a < no; a++) // the farthest first: the centred one over them all
		for (int b = a + 1; b < no; b++)
			if (fabsf(order[b] - p) > fabsf(order[a] - p)) {
				int k = order[a];
				order[a] = order[b];
				order[b] = k;
			}
	int cx0 = s->w / 2 - BOS_bumpPx();
	for (int k = 0; k < no; k++) {
		int i = order[k];
		float ad = fabsf(i - p), sc = cvScale(ad);
		if (ad > 4.5f)
			continue;
		float x = cvRest(f0, i, asp, lo) * (1 - t) + cvRest(f1, i, asp, lo) * t;
		if (p < 0 || p > ng - 1) // going round (gameStep): they come in from outside
			x += (p < 0 ? -p : (ng - 1) - p) * ch;
		int bw = (int)(asp[i - lo] * ch * sc + 0.5f), bh = (int)(ch * sc + 0.5f);
		int bx = cx0 + (int)x - bw / 2, by = cy - bh / 2;
		if (bx > s->w || bx + bw < 0)
			continue;
		float a = byDist(ad, 1, 0.55f, 0.30f);
		SDL_Surface* pic = pics[i - lo];
		SDL_Rect b = {bx, by, bw, bh};
		if (pic) { // whole, at its own size in the card (a picture beyond the card's limits keeps the space around it)
			int pw = (int)(pic->w * sc + 0.5f), ph = (int)(pic->h * sc + 0.5f);
			b = (SDL_Rect){bx + (bw - pw) / 2, by + (bh - ph) / 2, pw, ph};
			carPic(s, pic, b, a);
		} else if (((Entry*)bg_games->entries->items[i])->type == ENTRY_DIR) {
			folderCard(s, bg_games->entries->items[i], b, (int)(BOS_px(CV_R) * sc), a);
		} else {
			Entry* g = bg_games->entries->items[i];
			int r = (int)(BOS_px(CV_R) * sc);
			BOS_rrect(s, b.x, b.y, b.w, b.h, r, over(BOS_theme()->surface, a));
			int ic = b.h / 3;
			BOS_icon(s, g->type == ENTRY_DIR ? "folder" : "game", BOS_C_TEXTOFF, a, b.x + (b.w - ic) / 2, b.y + (b.h - ic) / 2, ic);
		}
		if (i == bg_gsel) {
			launch_rect = b;
			Entry* g = bg_games->entries->items[i];
			if (pic && g->type == ENTRY_ROM)
				vcDraw(g->path, b, BOS_px(CV_R), ad < 0.001f && bg_gstart == 0);
			if (ad < 0.001f && bg_gstart == 0)
				carRing(s, b, BOS_px(CV_R)); // its ring once it has settled, last (DESIGN 1)
		}
	}
	bg_band_y[1] = 0; // the status bar (its "n/N"), the cards, the caption: down to the hint bar
	bg_band_h[1] = s->h - BOS_px(BOS_BAR_H);
	heldLetter(s, e, s->w / 2, cy, true);
	int y = top + ch + BOS_px(14);
	centredName(s, e->name, BOS_FS_BODY, 600, BOS_C_TEXT, 1, y);
	y += BOS_lineH(BOS_FS_BODY) + BOS_px(4);
	char meta[160];
	lastPlayed(e, meta, sizeof(meta));
	if (bg_search)
		searchMeta(e, meta, sizeof(meta), false);
	bool res = canResume(e);
	const char* rl = I18N_text("Continue");
	int mw = BOS_textW(meta, BOS_FS_SMALL, 400), pw = res ? (meta[0] ? BOS_px(16) : 0) + pillW(rl, true) : 0;
	int x = (s->w - mw - pw) / 2, my = y + BOS_px(22);
	BOS_textMid(s, meta, BOS_FS_SMALL, 400, BOS_C_TEXT2, 1, x, my);
	if (res)
		pill(s, x + mw + (meta[0] ? BOS_px(16) : 0), my, rl, BOS_C_OK);
}

// ---- §6.3b ปก + ข้อมูล: the cover on the left, its info on the right; a move slides the covers and fades the words ----
#define IV_BOX 560
static void infoRender(SDL_Surface* s, int top) {
	int ng = gamesCount();
	if (ng == 0)
		return;
	float p = bg_gpos;
	int box = BOS_px(IV_BOX), bx0 = BOS_px(BOS_PAGE_PAD), by0 = top + BOS_px(20);
	Entry* e = bg_games->entries->items[bg_gsel];
	gameTone(e, box, box);
	toneDraw(s, by0 + box / 2, box * 2, 0.35f);
	for (int i = bg_gsel - 2; i <= bg_gsel + 2; i++) { // the games either side, made ahead: a move slides in a picture
		Entry* g = i >= 0 && i < ng ? bg_games->entries->items[i] : NULL;
		SDL_Surface* no;
		if (g && g->type == ENTRY_ROM && i != bg_gsel)
			HomeArt_coverFit(g->path, box, box, BOS_px(CV_R), &no);
	}
	int two[2] = {(int)floorf(p), (int)ceilf(p)}; // the one going and the one coming: the fainter first, see-through
	if (two[1] != two[0] && fabsf(two[0] - p) < fabsf(two[1] - p)) {
		int k = two[0];
		two[0] = two[1], two[1] = k;
	}
	for (int n = 0; n < (two[1] != two[0] ? 2 : 1); n++) {
		int i = two[n];
		if (i < 0 || i >= ng)
			continue;
		float d = i - p, a = 1 - fabsf(d);
		if (a <= 0)
			continue;
		Entry* g = bg_games->entries->items[i];
		SDL_Surface* pic = NULL;
		if (g->type == ENTRY_ROM && HomeArt_coverFit(g->path, box, box, BOS_px(CV_R), &pic) == HOMEART_LOADING)
			pending = true;
		int off = (int)(d * s->w * 0.4f);
		int pw = box, ph = box; // no picture yet: the console's usual shape
		if (!pic) {
			float sa = g->type == ENTRY_ROM ? HomeArt_consoleAspect(g->path) : 4 / 3.0f;
			if (sa >= 1)
				ph = (int)(box / sa);
			else
				pw = (int)(box * sa);
		}
		SDL_Rect b = pic ? (SDL_Rect){bx0 + (box - pic->w) / 2 + off, by0 + (box - pic->h) / 2, pic->w, pic->h}
						 : (SDL_Rect){bx0 + (box - pw) / 2 + off, by0 + (box - ph) / 2, pw, ph};
		SDL_Texture* tx = pic && carSprites() ? PLAT_textureForSurface(pic) : NULL;
		if (tx) // faded by its alpha, not darkened: the one under shows through (no dark block over it)
			PLAT_spriteAdd(tx, NULL, &b, (Uint8)(255 * a + 0.5f), NULL);
		else if (pic)
			carPic(s, pic, b, a);
		else if (g->type == ENTRY_DIR)
			folderCard(s, g, b, BOS_px(CV_R), a);
		else {
			BOS_rrect(s, b.x, b.y, b.w, b.h, BOS_px(CV_R), over(BOS_theme()->surface, a));
			int ic = b.h / 3;
			BOS_icon(s, g->type == ENTRY_DIR ? "folder" : "game", BOS_C_TEXTOFF, a, b.x + (b.w - ic) / 2, b.y + (b.h - ic) / 2, ic);
		}
		if (i == bg_gsel) {
			launch_rect = b;
			if (pic && g->type == ENTRY_ROM)
				vcDraw(g->path, b, BOS_px(CV_R), fabsf(d) < 0.001f && bg_gstart == 0);
		}
	}
	bg_band_y[3] = 0; // the status bar (its "n/N") down to the hint bar
	bg_band_h[3] = s->h - BOS_px(BOS_BAR_H);
	// the words of the game nearest the position: out over the first half of a move, in over the second
	int k = (int)floorf(p + 0.5f);
	k = k < 0 ? 0 : k >= ng ? ng - 1 : k;
	float ta = fmaxf(0, 1 - 2 * fabsf(p - k));
	Entry* g = bg_games->entries->items[k];
	int rx = bx0 + box + BOS_px(40), rw = s->w - BOS_px(BOS_PAGE_PAD) - rx, y = top + BOS_px(56);
	if (ta > 0) {
		y += BOS_textWrap(s, g->name, BOS_FS_BODY, 700, BOS_C_TEXT, ta, rx, y, rw, 3) + BOS_px(16);
		if (bg_search) {
			BOS_text(s, consoleOf(g), BOS_FS_SMALL, 600, BOS_C_TEXT, ta, rx, y);
			y += BOS_lineH(BOS_FS_SMALL) + BOS_px(8);
		}
		char line[160];
		lastPlayed(g, line, sizeof(line));
		if (line[0]) {
			BOS_text(s, line, BOS_FS_SMALL, 400, BOS_C_TEXT2, ta, rx, y);
			y += BOS_lineH(BOS_FS_SMALL) + BOS_px(8);
		}
		GameInfo gi;
		if (g->type == ENTRY_ROM && GameInfo_prefetch(g->path, &gi) && gi.has_time && gi.seconds > 0) {
			char dur[64]; // "%d ชม. %d นาที" as สถิติ says it
			int hr = gi.seconds / 3600, mn = gi.seconds % 3600 / 60;
			if (hr > 0)
				snprintf(dur, sizeof(dur), I18N_text("%d hr %d min"), hr, mn);
			else if (mn > 0)
				snprintf(dur, sizeof(dur), I18N_text("%d min"), mn);
			else
				snprintf(dur, sizeof(dur), I18N_text("%d s"), gi.seconds);
			snprintf(line, sizeof(line), I18N_text("Played %s"), dur);
			BOS_text(s, line, BOS_FS_SMALL, 400, BOS_C_TEXT2, ta, rx, y);
			y += BOS_lineH(BOS_FS_SMALL) + BOS_px(8);
		}
		char tag[32];
		tagOf(g->path, tag, sizeof(tag));
		if (tag[0] && !bg_search && g->type != ENTRY_DIR) { // a folder: its console is in the title
			BOS_text(s, tag, BOS_FS_SMALL, 400, BOS_C_TEXT2, ta, rx, y);
			y += BOS_lineH(BOS_FS_SMALL) + BOS_px(8);
		}
		if (canResume(g) && ta >= 1)
			pill(s, rx, y + BOS_px(26), I18N_text("Continue"), BOS_C_OK);
	}
	heldLetter(s, e, bx0 + box / 2, by0 + box / 2, true);
}

static void listRowText(SDL_Surface* s, Entry* e, int x, int y, int w, int h, bool on, bool marquee) {
	int pad = BOS_px(24), pill_w = 0; // no เล่นต่อ pill on the rows (user, 2026-12-07): the name has the room; the
	float a = on ? 1.0f : BOS_DIM;	   // focused game's pill is under its cover
	uint32_t fg = on ? BOS_theme()->onfocus : BOS_C_TEXT;
	if (bg_search) { // a result: its console's tag at the row's end
		char cn[32];
		tagOf(e->path, cn, sizeof(cn));
		int cw = BOS_textW(cn, BOS_FS_SMALL, 400);
		BOS_textMid(s, cn, BOS_FS_SMALL, 400, on ? fg : BOS_C_TEXT2, a, x + w - pad - cw, y + h / 2);
		pill_w = cw + BOS_px(16);
	}
	if (marquee) // the focused row's long name scrolls
		BOS_textMarquee(s, e->name, BOS_FS_BODY, 600, fg, a, x + pad, y + h / 2, w - 2 * pad - pill_w);
	else {
		char name[256];
		BOS_fit(e->name, BOS_FS_BODY, on ? 600 : 500, w - 2 * pad - pill_w, name, sizeof(name));
		BOS_textMid(s, name, BOS_FS_BODY, on ? 600 : 500, fg, a, x + pad, y + h / 2);
	}
}

static BosGlide bg_gl_top, bg_gl_sel; // the list's scroll and its highlight follow the selection (§5.7: 180 / 120 ms)
static bool bg_list_live, bg_list_was; // the list was this page's last frame
static Directory* bg_list_of;

static void listRender(SDL_Surface* s, int top) { // §6.4: rows of 96 on the left, the focused game's cover on the right
	int ng = gamesCount();
	if (bg_gsel < bg_gtop)
		bg_gtop = bg_gsel;
	if (bg_gsel >= bg_gtop + LIST_ROWS)
		bg_gtop = bg_gsel - LIST_ROWS + 1;
	int lx = BOS_px(24), lw = BOS_px(560), rh = BOS_px(BOS_ROW_H);
	int gw = (int)(lw * BOS_ROW_SCALE) - lw, gh = (int)(rh * BOS_ROW_SCALE) - rh; // the focus fill is x1.04
	bool snap = !bg_list_was || bg_list_of != bg_games; // the list was not on screen just now: it starts in place
	bg_list_live = true;
	bg_list_of = bg_games;
	float ftop = BOS_glideTo(&bg_gl_top, (float)bg_gtop, 180, snap);
	float fsel = BOS_glideTo(&bg_gl_sel, (float)bg_gsel, 120, snap);
	int bump = BOS_bumpPx();
	bool still = !BOS_glideMoving(&bg_gl_top) && !BOS_glideMoving(&bg_gl_sel) && !bump;
	SDL_Rect area = {0, top - gh, lx + lw + gw, LIST_ROWS * rh + 2 * gh};
	bg_band_y[2] = 0; // the status bar (its "n/N") down to the hint bar: the rows, the cover and its words
	bg_band_h[2] = s->h - BOS_px(BOS_BAR_H);
	int first = (int)ftop;
	gameTone(ng > 0 ? bg_games->entries->items[bg_gsel] : NULL, BOS_px(384), BOS_px(400));
	toneDraw(s, 0, 0, 0); // the background only: the cover here is drawn into the page, a glow would wash it
	BOS_clip(s, &area);
	for (int i = first < 0 ? 0 : first; i <= first + LIST_ROWS && i < ng; i++) {
		if (still && i == bg_gsel)
			continue; // drawn on the fill below
		listRowText(s, bg_games->entries->items[i], lx, top + (int)((i - ftop) * rh), lw, rh, false, false);
	}
	if (ng > 0) {
		int px = lx - gw / 2, py = top + (int)((fsel - ftop) * rh) - gh / 2 + bump, pw = lw + gw, ph = rh + gh;
		BOS_rrect(s, px, py, pw, ph, BOS_px(BOS_RADIUS_ROW), BOS_theme()->focus);
		if (still)
			listRowText(s, bg_games->entries->items[bg_gsel], px, py, pw, ph, true, true);
		else { // on its way: whatever rows it covers, in the focus colours, cut to its shape
			SDL_Rect pr = {px, py, pw, ph}, cl;
			if (SDL_IntersectRect(&pr, &area, &cl)) {
				BOS_clip(s, &cl);
				for (int i = first < 0 ? 0 : first; i <= first + LIST_ROWS && i < ng; i++) {
					int y = top + (int)((i - ftop) * rh);
					if (y + rh > py && y < py + ph)
						listRowText(s, bg_games->entries->items[i], px, y - gh / 2, pw, ph, true, false);
				}
			}
		}
	}
	BOS_clip(s, NULL);
	BOS_benchLap("rows");
	if (ng == 0)
		return;
	Entry* e = bg_games->entries->items[bg_gsel];
	int rx = lx + lw + BOS_px(32), cw = BOS_px(384), ch = BOS_px(400);
	for (int i = bg_gsel - 3; i <= bg_gsel + 3; i++) { // the rows near it, made ahead: fast scrolling finds them ready
		Entry* g = i >= 0 && i < ng && i != bg_gsel ? bg_games->entries->items[i] : NULL;
		SDL_Surface* no;
		if (g && g->type == ENTRY_ROM)
			HomeArt_coverFit(g->path, cw, ch, BOS_px(CV_R), &no);
	}
	SDL_Surface* pic = NULL; // its own shape in cw x ch, top aligned (6.4)
	if (e->type == ENTRY_ROM && HomeArt_coverFit(e->path, cw, ch, BOS_px(CV_R), &pic) == HOMEART_LOADING)
		pending = true;
	if (pic) {
		BOS_blit(pic, s, rx + (cw - pic->w) / 2, top, 1);
		launch_rect = (SDL_Rect){rx + (cw - pic->w) / 2, top, pic->w, pic->h};
		ch = pic->h;
		vcDraw(e->path, launch_rect, BOS_px(CV_R), bg_gstart == 0);
	} else {
		float a = e->type == ENTRY_ROM ? HomeArt_consoleAspect(e->path) : 4 / 3.0f; // its shape while it loads
		int pw = cw;
		if ((int)(cw / a) < ch)
			ch = (int)(cw / a);
		else
			pw = (int)(ch * a);
		gamePic(s, e, rx + (cw - pw) / 2, top, pw, ch, BOS_px(CV_R), 1, false);
		launch_rect = (SDL_Rect){rx + (cw - pw) / 2, top, pw, ch};
	}
	BOS_benchLap("pic");
	char meta[160];
	lastPlayed(e, meta, sizeof(meta));
	if (bg_search)
		searchMeta(e, meta, sizeof(meta), true);
	int y = top + ch + BOS_px(12);
	if (meta[0])
		BOS_text(s, meta, BOS_FS_SMALL, 400, BOS_C_TEXT2, 1, rx, y);
	y += BOS_lineH(BOS_FS_SMALL) + BOS_px(12); // the line's space stays, so the pill never jumps
	if (canResume(e))
		pill(s, rx, y + BOS_px(22), I18N_text("Continue"), BOS_C_OK);
	heldLetter(s, e, lx + lw / 2, top + LIST_ROWS * rh / 2, false);
}

static void gamesRender(SDL_Surface* s) {
	bool part = BOS_partialOn(); // only the rows of the covers (or the list): the bars and the title stay as they are
	int top = BOS_px(BOS_BAR_H);
	{ // the status bar's title: "<console> · n/N" (6.3), in every frame (it is in the moving band)
		char t[200];
		char q[160];
		snprintf(q, sizeof(q), I18N_text("Search \"%s\""), bg_query);
		const char* cn = bg_search ? q : bg_from_home ? "Ports" : bg_cons[bg_sel].name; // from Home's Ports: its name
		char inf[300];
		if (!bg_search && bg_folder[0]) { // "Nintendo ES › Hacks"
			const char* fn = strrchr(bg_folder, '/');
			snprintf(inf, sizeof(inf), "%s › %s", cn, fn ? fn + 1 : bg_folder);
			cn = inf;
		}
		if (gamesCount() > 0)
			snprintf(t, sizeof(t), "%s · %d/%d", cn, bg_gsel + 1, gamesCount());
		else
			snprintf(t, sizeof(t), "%s", cn);
		barTitle(s, t);
	}
	BOS_benchLap("title");
	if (gamesCount() == 0) {
		const char* t = I18N_text(bg_search ? "No results" : "No games yet");
		BOS_text(s, t, BOS_FS_BODY, 400, BOS_C_TEXT2, 1, (s->w - BOS_textW(t, BOS_FS_BODY, 400)) / 2, top + BOS_px(120));
	} else if (bg_listmode)
		listRender(s, top + BOS_px(20));
	else if (bg_infomode)
		infoRender(s, top);
	else
		coversRender(s, top + BOS_px(20));
	BOS_benchLap("body");
	if (part)
		return;
	if (pick_kind) { // nothing to pick in an empty console: only B
		BosHint p[] = {{"A", I18N_text("Choose")}, {"B", I18N_text("Back")}, {"Y", I18N_text(bg_search ? "New search" : "Search")}};
		if (gamesCount() > 0)
			BOS_hintBar(s, p, 3, NULL, 0);
		else
			BOS_hintBar(s, p + 1, 2, NULL, 0);
		return;
	}
	BosHint r[] = {{"A", I18N_text("Play")}, {"B", I18N_text("Back")}, {"X", I18N_text("Favorite")}, {"Y", I18N_text(bg_search ? "New search" : "Search")}};
	BosHint l[] = {{"MENU", I18N_text("Options")}};
	Entry* fe = gamesCount() > 0 ? bg_games->entries->items[bg_gsel] : NULL;
	if (fe && fe->type == ENTRY_DIR) { // a folder: open it, nothing to keep or set
		BosHint d[] = {{"A", I18N_text("Open")}, r[1], r[3]};
		BOS_hintBar(s, d, 3, NULL, 0);
	} else if (gamesCount() > 0)
		BOS_hintBar(s, r, 4, l, 1);
	else { // nothing to play or keep: back, or search
		BosHint e[] = {r[1], r[3]};
		BOS_hintBar(s, e, 2, NULL, 0);
	}
	BOS_benchLap("hint");
}

void BosGames_render(SDL_Surface* s) {
	if (!bg_built)
		bgBuild();
	pending = false;
	car_tex_made = 0;
	launch_rect = (SDL_Rect){0, 0, 0, 0};
	bg_letter_shown = false;
	bg_list_was = bg_list_live;
	bg_list_live = false;
	BOS_benchLap(NULL);
	// While only the wheel, the covers or the list move, only their rows are drawn. The rows of the wheel start at
	// the top of the screen (its bar is always drawn); those of the games leave the bars out, so they are only the
	// frames of a move (a clock that changes on a still page gets a whole frame).
	bool can = bg_ncons > 0;
	static bool was_loading; // the last frame was waiting for a cover
	bool moving = bg_gstart != 0 || BOS_glideMoving(&bg_gl_top) || BOS_glideMoving(&bg_gl_sel) || BOS_bumpActive() ||
				  BOS_marqueeActive() || was_loading;
	if (can && bg_step2) {
		bgLoadGames();
		can = gamesCount() > 0 && moving;
	}
	int kind = !bg_step2 ? 0 : bg_listmode ? 2 : bg_infomode ? 3 : 1;
	// (the focused game shows only inside the games' rows; the minute is in the bar they leave out)
	uint32_t key = BOS_keyMix(BOS_keyMix(BOS_keyMix(20 + kind, bg_sel), bg_step2 ? (uint32_t)(time(NULL) / 60) : 0), pick_kind);
	key = BOS_keyMix(BOS_keyMix(key, bg_step2 ? gamesCount() : bg_ncons), bg_ncons > 0 ? bg_cons[bg_sel].count : 0);
	key = BOS_keyMix(key, bg_search ? 1 + (uint32_t)(uintptr_t)bg_games : 0); // a new search: a whole frame
	BOS_partialBegin(s, key, can, bg_band_y[kind], bg_band_h[kind]);
	SDL_FillRect(s, NULL, BOS_map(s, BOS_theme()->bg));
	BOS_benchLap("fill");
	if (bg_ncons == 0) {
		barTitle(s, I18N_text("Games"));
		BosHint r[] = {{"B", I18N_text("Back")}};
		BOS_hintBar(s, r, 1, NULL, 0);
		return;
	}
	if (bg_step2) {
		bgLoadGames();
		springStep(&bg_gpos, &bg_gvel, &bg_glast, &bg_gstart, (float)bg_gsel);
		gamesRender(s);
	} else {
		if (bg_start) { // the wheel's spring, the short way round
			bool wrap = bg_ncons > 4;
			springStep(&bg_pos, &bg_vel, &bg_last, &bg_start, wrap ? bg_pos + wrapD(bg_sel - bg_pos, bg_ncons) : bg_sel);
			if (wrap)
				bg_pos = fmodf(fmodf(bg_pos, bg_ncons) + bg_ncons, bg_ncons);
			if (!bg_start)
				bg_pos = (float)bg_sel;
		}
		wheelRender(s);
	}
	was_loading = pending;
	BOS_partialEnd(s);
	toneClear(s);
}

bool BosGames_animating(void) {
	return pending || vcWants() || bg_letter_shown || bg_start != 0 || bg_gstart != 0 || toneMoving() || BOS_marqueeActive() || HomeArt_checkAsyncLoaded() || GameInfo_checkAsyncLoaded();
}

Entry* BosGames_focusedGame(void) {
	return bg_step2 && gamesCount() > 0 ? bg_games->entries->items[bg_gsel] : NULL;
}

static void wheelMove(int dir) {
	if (bg_ncons < 2)
		return;
	bg_sel = (bg_sel + dir + bg_ncons) % bg_ncons;
	bg_want_rom[0] = '\0';
	if (!bg_start) // from rest: no old speed, no old time
		bg_vel = 0, bg_last = 0;
	bg_start = 1;
	// keep only the pictures near the selection (each console holds its fitted copies, one per size step)
	for (int i = 0; i < bg_ncons; i++)
		if (fabsf(wrapD(i - bg_sel, bg_ncons)) > 5.5f && bg_cons[i].tried)
			freePics(&bg_cons[i]);
}

static void gameMove(int to) {
	int ng = gamesCount();
	if (to < 0 || to >= ng || to == bg_gsel)
		return;
	bg_gsel = to;
	bg_want_rom[0] = '\0';
	if (!bg_listmode) {
		if (!bg_gstart)
			bg_gvel = 0, bg_glast = 0;
		bg_gstart = 1;
	} else
		bg_gpos = (float)to;
}

// one step along the games: at an end a fresh press goes round, a held one knocks (§5.7)
static void gameStep(int dir, int btn) {
	int ng = gamesCount(), to = bg_gsel + dir;
	if (to < 0 || to >= ng) {
		if (ng < 2 || !PAD_justPressed(btn)) {
			BOS_bump(dir);
			return;
		}
		to = to < 0 ? ng - 1 : 0;
		gameMove(to);
		if (!bg_listmode) // the covers come in from one place outside, not past every game on the way
			bg_gpos = to == 0 ? -1.0f : (float)ng, bg_gvel = 0;
		return;
	}
	gameMove(to);
}

// A on a folder: its games on this page (§6.4c)
static void folderOpen(Entry* e) {
	snprintf(bg_folder, sizeof(bg_folder), "%s", e->path);
	bg_want_rom[0] = '\0';
	bg_games_for = -1;
	bgLoadGames();
}

// B in a folder: the folder it is in, standing on it; false at the console's own games
static bool folderUp(void) {
	if (!bg_folder[0])
		return false;
	snprintf(bg_want_rom, sizeof(bg_want_rom), "%s", bg_folder);
	char* sl = strrchr(bg_folder, '/');
	size_t l = strlen(bg_cons[bg_sel].path);
	if (sl && (size_t)(sl - bg_folder) > l)
		*sl = '\0';
	else
		bg_folder[0] = '\0';
	bg_games_for = -1;
	bgLoadGames();
	return true;
}

// pick mode (DESIGN §6.9b): the wheel and the games as they are, A picks, B backs out; nothing else
static BosGamesInput pickGamesInput(bool tap_select) {
	if (pick_kind == PICK_GAME && PAD_justPressed(BTN_Y))
		return BOSGAMES_SEARCH; // เปิดเกม…: the usual search, its A picks (BosPick_pickEntry)
	if (!bg_step2) {
		if (PAD_justPressed(BTN_B))
			pickDone(NULL, NULL);
		else if (PAD_justRepeated(BTN_LEFT))
			wheelMove(-1);
		else if (PAD_justRepeated(BTN_RIGHT))
			wheelMove(1);
		else if (PAD_justPressed(BTN_A) && bg_ncons > 0) {
			BgConsole* c = &bg_cons[bg_sel];
			if (pick_kind == PICK_CONSOLE) {
				char v[MAX_PATH + 16];
				snprintf(v, sizeof(v), "console:%s", c->path);
				pickDone(v, c->name);
			} else {
				bg_games_for = -1;
				bgLoadGames();
				bg_step2 = true;
			}
		}
		return BOSGAMES_HANDLED;
	}
	bgLoadGames();
	int ng = gamesCount();
	int prev = bg_listmode ? BTN_UP : BTN_LEFT, next = bg_listmode ? BTN_DOWN : BTN_RIGHT;
	if (PAD_justPressed(BTN_B)) {
		if (bg_search)
			BosGames_endSearch();
		else if (!folderUp())
			bg_step2 = false;
	} else if (tap_select) {
		nextView();
	} else if (PAD_justRepeated(prev))
		gameStep(-1, prev);
	else if (PAD_justRepeated(next))
		gameStep(1, next);
	else if (bg_listmode && PAD_justRepeated(BTN_LEFT))
		gameMove(bg_gsel - LIST_ROWS > 0 ? bg_gsel - LIST_ROWS : 0);
	else if (bg_listmode && PAD_justRepeated(BTN_RIGHT))
		gameMove(bg_gsel + LIST_ROWS < ng ? bg_gsel + LIST_ROWS : ng - 1);
	else if (PAD_justPressed(BTN_A) && ng > 0) {
		Entry* e = bg_games->entries->items[bg_gsel];
		if (e->type == ENTRY_DIR) {
			folderOpen(e);
			return BOSGAMES_HANDLED;
		}
		char v[MAX_PATH + 16], name[256];
		snprintf(v, sizeof(v), "game:%s", e->path);
		snprintf(name, sizeof(name), "%s", e->name);
		BosGames_endSearch(); // frees e
		pickDone(v, name);
	}
	return BOSGAMES_HANDLED;
}

BosGamesInput BosGames_handleInput(unsigned long now, bool* dirty, bool tap_menu, bool tap_select) {
	static bool bg_was_busy = true;
	bool bg_busy = !bg_built || PAD_anyPressed() || PAD_anyJustReleased() || tap_menu || tap_select;
	if (!bg_built)
		bgBuild();
	if (bg_busy || bg_was_busy)
		*dirty = true;
	bg_was_busy = bg_busy;
	if (pick_kind == PICK_CONSOLE || pick_kind == PICK_GAME)
		return pickGamesInput(tap_select);
	if (PAD_justPressed(BTN_MENU))
		bg_menu_down = (uint32_t)now;
	if (bg_menu_down && PAD_isPressed(BTN_MENU) && (uint32_t)now - bg_menu_down >= 500) {
		bg_menu_down = 0;
		return BOSGAMES_SWITCHER;
	}
	if (!PAD_isPressed(BTN_MENU))
		bg_menu_down = 0;
	if (PAD_justPressed(BTN_Y))
		return BOSGAMES_SEARCH;
	if (PAD_justPressed(BTN_L1) || PAD_justPressed(BTN_R1))
		return BOSGAMES_HANDLED; // no tabs
	if (!bg_step2) {
		if (tap_menu)
			return BOSGAMES_HANDLED;
		if (PAD_justPressed(BTN_B))
			return BOSGAMES_HOME;
		if (PAD_justRepeated(BTN_LEFT))
			wheelMove(-1);
		else if (PAD_justRepeated(BTN_RIGHT))
			wheelMove(1);
		else if (PAD_justPressed(BTN_A) && bg_ncons > 0) {
			bg_games_for = -1;
			bgLoadGames();
			bg_step2 = true;
		} else
			return BOSGAMES_UNHANDLED;
		return BOSGAMES_HANDLED;
	}
	bgLoadGames();
	int ng = gamesCount();
	if (tap_menu)
		return ng > 0 && ((Entry*)bg_games->entries->items[bg_gsel])->type == ENTRY_ROM ? BOSGAMES_OPTIONS : BOSGAMES_HANDLED;
	if (PAD_justPressed(BTN_B)) {
		if (bg_search) {
			bool home = bg_s_home;
			BosGames_endSearch();
			return home ? BOSGAMES_HOME : BOSGAMES_HANDLED;
		}
		if (folderUp())
			return BOSGAMES_HANDLED;
		bg_step2 = false;
		if (bg_from_home) {
			bg_from_home = false;
			return BOSGAMES_HOME;
		}
		return BOSGAMES_HANDLED;
	}
	if (tap_select) {
		nextView();
		return BOSGAMES_HANDLED;
	}
	int prev = bg_listmode ? BTN_UP : BTN_LEFT, next = bg_listmode ? BTN_DOWN : BTN_RIGHT;
	if (PAD_justRepeated(prev))
		gameStep(-1, prev);
	else if (PAD_justRepeated(next))
		gameStep(1, next);
	else if (bg_listmode && PAD_justRepeated(BTN_LEFT))
		gameMove(bg_gsel - LIST_ROWS > 0 ? bg_gsel - LIST_ROWS : 0);
	else if (bg_listmode && PAD_justRepeated(BTN_RIGHT))
		gameMove(bg_gsel + LIST_ROWS < ng ? bg_gsel + LIST_ROWS : ng - 1);
	else if ((PAD_justRepeated(BTN_L2) || PAD_justRepeated(BTN_R2)) && ng > 0) { // a screen, no wrap (DESIGN 7.7)
		int dir = PAD_justRepeated(BTN_L2) ? -1 : 1, to = bg_gsel + dir * (bg_listmode ? LIST_ROWS : 5);
		to = to < 0 ? 0 : to >= ng ? ng - 1 : to;
		if (to != bg_gsel)
			gameMove(to);
		else
			BOS_bump(dir);
	} else if (PAD_justPressed(BTN_X) && ng > 0) {
		Entry* e = bg_games->entries->items[bg_gsel];
		if (e->type == ENTRY_ROM && bg_search) { // the results stay; only the Favorites count changes
			starPop(launch_rect, toggleFavorite(e->path));
			bgBuild();
		} else if (e->type == ENTRY_ROM) {
			bool in_favs = bg_cons[bg_sel].fav;
			char keep[MAX_PATH];
			snprintf(keep, sizeof(keep), "%s", bg_cons[bg_sel].path);
			int gsel = bg_gsel;
			starPop(launch_rect, toggleFavorite(e->path));
			bgBuild(); // the Favorites count changes
			bg_sel = 0;
			for (int i = 0; i < bg_ncons; i++)
				if (!strcmp(bg_cons[i].path, keep))
					bg_sel = i;
			bg_pos = (float)bg_sel;
			bg_games_for = -1;
			bgLoadGames();
			int n2 = gamesCount();
			bg_gsel = in_favs ? (gsel < n2 ? gsel : n2 - 1) : gsel;
			if (bg_gsel < 0)
				bg_gsel = 0;
			bg_gpos = (float)bg_gsel;
		}
	} else if (PAD_justPressed(BTN_A) && ng > 0 && ((Entry*)bg_games->entries->items[bg_gsel])->type == ENTRY_DIR) {
		folderOpen(bg_games->entries->items[bg_gsel]);
	} else if (PAD_justPressed(BTN_A) && ng > 0) {
		Entry* e = bg_games->entries->items[bg_gsel];
		if (e->type == ENTRY_ROM) {
			readyResume(e);
			resume.should_resume = resume.can_resume;
		}
		Entry_open(e);
	} else
		return BOSGAMES_UNHANDLED;
	return BOSGAMES_HANDLED;
}
