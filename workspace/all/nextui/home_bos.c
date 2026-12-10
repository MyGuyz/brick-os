// Brick OS Home (DESIGN.md 6.1, the mockup "Home" artboard at 1024x768): status bar, the เล่นต่อ row of up to three
// recent games, a 3x2 grid of tool tiles and the hint bar. Drawn whole by this file when Layouts > Home layout is
// Grid (the Brick OS default); home.c hands over its render and input. Every size, colour and font here is the
// mockup's; px are the 1024x768 panel's (FIXED_WIDTH/HEIGHT), scaled by the screen's width when it differs.

#include "bos_apps.h"
#include "home_bos.h"

#include <dirent.h>
#include <sys/stat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "api.h"
#include "config.h"
#include "defines.h"
#include "i18n.h"
#include "text_thai.h"
#include "utils.h"
#include "ui/ui_draw.h"
#include "ui/ui_contextmenu.h"
#include "ui/ui_toast.h"
#include "bos_ui.h"

#include "../musicplayer/music_service_client.h"
#include "../musicplayer/music_service_protocol.h"
#include "content.h"
#include "controller_art_model.h"
#include <math.h>
#include "gameinfo.h"
#include "gameinfo_text.h"
#include "gamelist.h"
#include "gameswitcher.h"
#include "home.h"
#include "homeart.h"
#include "imgloader.h"
#include "ui_keyboard.h"
#include "launcher.h"
#include "menutabs.h"
#include "recents.h"
#include "types.h"
#include "bos_keys.h"

// ---- ปุ่มพิเศษ pick mode (DESIGN §6.9b): Settings asked for an app, a console or a game for one of its keys ----
enum { PICK_NONE, PICK_APP, PICK_CONSOLE, PICK_GAME };
static int pick_kind;
static char pick_slot[32], pick_title[160];
static void pickDone(const char* value, const char* label);
static void barTitle(SDL_Surface* s, const char* title);

// ---- tokens (DESIGN.md 2) ----
#define C_BG 0x000000
#define C_SURFACE1 0x1C1C1E
#define C_SURFACE2 0x2C2C2E
#define C_TEXT 0xF2F2F7
#define C_TEXT2 0xA1A1A6
#define C_TEXT4 0x6E6E73
#define C_BATTERY 0x8E8E93
#define C_ACCENT 0x0A84FF

#define BOS_RES RES_PATH "/bos"


// ==== Home v2 (DESIGN.md 6.1): status bar, เล่นต่อ carousel, pinned app row + ทั้งหมด, hint bar — all from bos_ui ====

#define MAX_CARDS 12

static bool pending; // a picture or a game's info still loading: keep drawing
static void vcStop(void); // video covers (vidcover.inc)
static bool vcWants(void);

// "Roms/Super Nintendo ES (SFC)/x.sfc" -> "SFC": the console folder's (...), also for a game in a folder of its own
// ("Roms/Sony PlayStation (PS)/Game (USA)/Game (USA).cue" -> "PS", not "USA")
static void tagOf(const char* path, char* out, size_t size) {
	out[0] = '\0';
	const char* roms = strstr(path, "Roms/");
	const char* slash = roms ? strchr(roms + 5, '/') : strrchr(path, '/');
	if (!slash)
		return;
	const char* close = NULL;
	for (const char* p = slash; p > path; p--)
		if (*p == ')') {
			close = p;
			break;
		}
	if (!close)
		return;
	const char* open = close;
	while (open > path && *open != '(')
		open--;
	if (*open == '(' && close - open - 1 > 0)
		snprintf(out, size, "%.*s", (int)(close - open - 1), open + 1);
}

static int countLines(const char* path) { // lines that aren't the "#fp=" header
	FILE* f = fopen(path, "r");
	if (!f)
		return 0;
	char line[1024];
	int n = 0;
	while (fgets(line, sizeof(line), f))
		if (line[0] && line[0] != '#' && line[0] != '\n')
			n++;
	fclose(f);
	return n;
}

// A toast another program left for Home (DESIGN.md 5.9): one English line in /tmp/bos_toast, shown once in the
// language of the UI. YouTube leaves "YouTube keeps playing · HOME to control" when its sound goes on (7.5c).
#define HOME_TOAST_PATH "/tmp/bos_toast"
static char home_toast[160];
static uint32_t home_toast_at;
static void takeToast(void) {
	FILE* f = fopen(HOME_TOAST_PATH, "r");
	if (!f)
		return;
	char line[160] = "";
	if (!fgets(line, sizeof(line), f))
		line[0] = '\0';
	fclose(f);
	unlink(HOME_TOAST_PATH);
	line[strcspn(line, "\r\n")] = '\0';
	if (!line[0])
		return;
	snprintf(home_toast, sizeof(home_toast), "%s", I18N_text(line));
	home_toast_at = SDL_GetTicks();
}

static bool musicPlaying(void) {
	int fd = MusicService_connect(NULL, 20);
	if (fd < 0)
		return false;
	MusicResponseWire r;
	bool playing = MusicService_request(fd, MUSIC_CMD_SNAPSHOT, NULL, 0, &r, 100) == MUSIC_STATUS_OK &&
				   r.snapshot.state == MUSIC_STATE_PLAYING;
	MusicService_disconnect(fd);
	return playing;
}

// ---- เล่นต่อ cards ----
typedef struct {
	Entry* entry;
	char tag[32];
	bool resume; // has a resume state (the เล่นต่อ pill)
	char preview[MAX_PATH]; // its resume frame, "" for none (the picture, as สลับเกม shows it)
	int recent;				// its index in Recents (X ปิด)
} Card;
static Card cards[MAX_CARDS];
static int ncards;

static void freeCards(void) {
	for (int i = 0; i < ncards; i++)
		Entry_free(cards[i].entry);
	ncards = 0;
}

// ---- apps: the shared list and pins (bos_apps.c; Settings › แอปที่ปักหมุด edits the same file) ----
typedef BosApp App;
#define apps bos_apps
#define napps bos_napps
#define pins bos_pins
#define npins bos_npins
#define MAX_APPS BOS_APPS_MAX
#define APP_GAMES BOS_APP_KIND_GAMES
#define APP_PORTS BOS_APP_KIND_PORTS
#define findApp BosApps_find
#define pinIndex BosApps_pinIndex
#define savePins BosApps_savePins
#define markSeen BosApps_markSeen
#define buildApps BosApps_build

static float gdim = 1.0f;		 // the เล่นต่อ block's alpha (0.35 while reordering)
static bool moving;				 // จัดเรียง: the focused pin is picked up
static int saved_pins[MAX_APPS]; // the order to restore on B
static int nsaved;
static bool lib;				 // แอปทั้งหมด is showing
static bool rnd;				 // สุ่มเกม is showing (random_bos.inc)
static void rndOpen(void);
static void rndClose(void);
static void rndRender(SDL_Surface* s);
static HomeBosInput rndInput(bool* dirty);
static bool rndAnimating(void);
static int lorder[MAX_APPS], nlorder, lfocus, ltop;
static void closeDone(void);
// The focus plate (§5.7, reworked 2026-12-09): one white plate slides from tile to tile, 220 ms, and each tile takes
// its focused look from how near the plate is. The app row: its place and how much it shows (off on เล่นต่อ);
// แอปทั้งหมด: its place across and down. A plate that is not set yet starts on the focus.
static BosGlide row_px, row_on, lib_px, lib_py;
#define LIB_PLATE_RESET() (memset(&lib_px, 0, sizeof(lib_px)), memset(&lib_py, 0, sizeof(lib_py)))
#define PLATE_MS 220
// ปิด on a เล่นต่อ card (§5.7, reworked 2026-12-09): it sinks, shrinks and fades UNDER the others while the cards after
// it (else the ones before) slide into its place, one movement, 300 ms; the caption fades out and the next one in
static uint32_t cl_t0;
static int cl_idx;
static BosGlide cap_a;
#define CLOSE_MS 300
// Home's focus across a launch (§5.7: closing an app shrinks back into its tile): "<row> <tile>"
#define HOME_FOCUS_PATH "/tmp/bos_home_focus"
static int launch_row, launch_tile;

static int byName(const void* a, const void* b) {
	return strcasecmp(I18N_text(apps[*(const int*)a].name), I18N_text(apps[*(const int*)b].name));
}

static void buildLibrary(void) { // pinned apps in pin order, then the rest A–Z
	nlorder = 0;
	for (int i = 0; i < npins; i++)
		lorder[nlorder++] = pins[i];
	int rest = nlorder;
	for (int i = 0; i < napps; i++)
		if (pinIndex(i) < 0)
			lorder[nlorder++] = i;
	qsort(lorder + rest, nlorder - rest, sizeof(int), byName);
}

// ---- state ----
static bool built;
static int row;		 // 0 the carousel, 1 the app row
static int cfocus;	 // carousel card
static int afocus;	 // app row tile (npins = ทั้งหมด)
static float cpos, cvel; // carousel position shown and its speed (springStep to cfocus)
static uint32_t cstart, clast; // moving (non-zero) / the last step's time
static uint32_t menu_down; // when MENU went down (hold = switcher)
#define TWEEN_MS BOS_tweenMs() // 180 ms, 120 on น้อย, a cut on ปิด

static void build(void) {
	freeCards();
	Recents_load();
	for (int i = 0; i < Recents_count() && ncards < MAX_CARDS; i++) {
		Recent* r = Recents_at(i);
		if (!r || !r->available || suffixMatch((char*)".pak", r->path))
			continue;
		Entry* e = Recents_entryFromRecent(r);
		if (!e)
			continue;
		Card* c = &cards[ncards++];
		c->entry = e;
		c->recent = i;
		tagOf(e->path, c->tag, sizeof(c->tag));
		readyResume(e);
		c->resume = resume.can_resume;
		c->preview[0] = '\0';
		if (resume.can_resume && resume.has_preview)
			snprintf(c->preview, sizeof(c->preview), "%s", resume.preview_path);
	}
	buildApps();
	static bool restored;
	if (!restored) {
		restored = true;
		FILE* f = fopen(HOME_FOCUS_PATH, "r");
		if (f) {
			int r = 0, t = 0;
			if (fscanf(f, "%d %d", &r, &t) == 2 && MenuTabs_savedHomeLaunch())
				row = r ? 1 : 0, afocus = t < 0 ? 0 : t;
			fclose(f);
			unlink(HOME_FOCUS_PATH);
		}
	}
	if (cfocus >= ncards)
		cfocus = ncards > 0 ? ncards - 1 : 0;
	cpos = (float)cfocus;
	if (afocus > npins)
		afocus = npins;
	if (ncards == 0)
		row = 1;
	BOS_setMusicPlaying(musicPlaying());
	takeToast();
	built = true;
}

// the picture a launch grows from (BOS_launchOut): the focused cover or tile of the page last drawn
static SDL_Rect launch_rect;
const SDL_Rect* HomeBos_launchRect(void) {
	return launch_rect.w > 0 ? &launch_rect : NULL;
}
bool HomeBos_pending(void) {
	return pending;
}

int HomeBos_page(void) {
	return rnd ? 3 : lib ? 2 : 1;
}

bool HomeBos_active(void) {
	return Home_active();
}

void HomeBos_reset(void) {
	built = false;
}

// ---- drawing ----
// a colour drawn at `a` alpha over the black page
static uint32_t over(uint32_t c, float a) { // c at alpha a over the page (พื้นหลัง: black or dark grey)
	uint32_t bg = BOS_theme()->bg, o = 0;
	for (int sh = 0; sh <= 16; sh += 8) {
		float x = (c >> sh) & 255, b = (bg >> sh) & 255;
		o |= (uint32_t)(b + (x - b) * a + 0.5f) << sh;
	}
	return o;
}

// a centred name on one line: centred when it fits, else scrolling across the page's width (BOS_textMarquee)
static void centredName(SDL_Surface* s, const char* nm, int px, int weight, uint32_t rgb, float a, int y) {
	int room = s->w - 2 * BOS_px(BOS_PAGE_PAD), w = BOS_textW(nm, px, weight);
	if (w <= room)
		BOS_text(s, nm, px, weight, rgb, a, (s->w - w) / 2, y);
	else
		BOS_textMarquee(s, nm, px, weight, rgb, a, BOS_px(BOS_PAGE_PAD), y + BOS_lineH(px) / 2, room);
}

static int sectionLabel(SDL_Surface* s, int y, const char* t) { // 30/600 text2, padding 8 40 10
	BOS_text(s, t, BOS_FS_SMALL, 600, BOS_C_TEXT2, 1, BOS_px(BOS_PAGE_PAD), y + BOS_px(8));
	return BOS_px(8) + BOS_lineH(BOS_FS_SMALL) + BOS_px(10);
}

static void pill(SDL_Surface* s, int x, int cy, const char* label, uint32_t dot) { // §5.4: 44 high, padding 0 18
	int h = BOS_px(44), d = dot ? BOS_px(12) : 0, gap = dot ? BOS_px(8) : 0;
	int w = 2 * BOS_px(18) + d + gap + BOS_textW(label, BOS_FS_BADGE, 600);
	BOS_rrect(s, x, cy - h / 2, w, h, h / 2, BOS_theme()->surface2);
	if (dot)
		BOS_rrect(s, x + BOS_px(18), cy - d / 2, d, d, d / 2, dot);
	BOS_textMid(s, label, BOS_FS_BADGE, 600, BOS_C_TEXT, 1, x + BOS_px(18) + d + gap, cy);
}

static int pillW(const char* label, bool dot) {
	return 2 * BOS_px(18) + (dot ? BOS_px(20) : 0) + BOS_textW(label, BOS_FS_BADGE, 600);
}

// ---- the cover carousels: เล่นต่อ (§5.3), เกม's wheel and covers (§6.2, 6.3), สลับเกม (§6.5) ----
// They move like YouTube's carousel (springStep), and every size, place and fade follows the exact distance from the
// middle. Each picture is made once, at the centre size; the GPU draws it as a sprite, scaled and darkened there, so
// a frame of motion leaves the page under it as it was and costs the CPU almost nothing. Under a context menu (drawn
// into the page, which the sprites would cover) and for the frame a picture's texture is made, the picture is scaled
// into the page instead (liveBlit).
static int car_tex_made; // textures made this frame: one a frame (a big one costs a few ms)

// src scaled to w x h at (x, y) straight into the page (nearest pixel), its colour scaled by m/256 (faded over the
// black page): carPic's way when the GPU can't draw it.
static void liveBlit(SDL_Surface* src, SDL_Surface* s, int x, int y, int w, int h, uint32_t m) {
	if (!src || w <= 0 || h <= 0 || src->format->format != SDL_PIXELFORMAT_ARGB8888 ||
		s->format->format != SDL_PIXELFORMAT_ARGB8888) {
		if (src && w > 0 && h > 0)
			SDL_BlitScaled(src, NULL, s, &(SDL_Rect){x, y, w, h});
		return;
	}
	SDL_Rect clip;
	SDL_GetClipRect(s, &clip);
	int x0 = x > clip.x ? x : clip.x, y0 = y > clip.y ? y : clip.y;
	int x1 = x + w < clip.x + clip.w ? x + w : clip.x + clip.w, y1 = y + h < clip.y + clip.h ? y + h : clip.y + clip.h;
	if (x1 <= x0 || y1 <= y0)
		return;
	uint32_t fx = ((uint32_t)src->w << 16) / (uint32_t)w, fy = ((uint32_t)src->h << 16) / (uint32_t)h;
	if (m > 256)
		m = 256;
	for (int row = y0; row < y1; row++) {
		uint32_t sy = ((uint32_t)(row - y) * fy) >> 16;
		const uint32_t* sp = (const uint32_t*)((const uint8_t*)src->pixels + sy * src->pitch);
		uint32_t* dp = (uint32_t*)((uint8_t*)s->pixels + row * s->pitch);
		uint32_t sx = (uint32_t)(x0 - x) * fx + fx / 2;
		for (int i = x0; i < x1; i++, sx += fx) {
			uint32_t p = sp[sx >> 16], sa = p >> 24;
			if (!sa)
				continue;
			uint32_t prb = p & 0xFF00FF, pg = p & 0xFF00;
			if (m != 256)
				prb = ((prb * m) >> 8) & 0xFF00FF, pg = ((pg * m) >> 8) & 0xFF00;
			if (sa == 255) {
				dp[i] = 0xFF000000u | prb | pg;
				continue;
			}
			uint32_t d = dp[i], rb = d & 0xFF00FF, g = d & 0xFF00;
			rb = (rb + (((prb - rb) * sa) >> 8)) & 0xFF00FF;
			g = (g + (((pg - g) * sa) >> 8)) & 0xFF00;
			dp[i] = 0xFF000000u | rb | g;
		}
	}
}

static bool carSprites(void) {
	return !ContextMenu_isOpen();
}

static float car_alpha = 1; // a picture going away (ปิด on เล่นต่อ): see-through, not darker

// pic scaled into b, its colour times a (faded over the black page)
static void carPic(SDL_Surface* s, SDL_Surface* pic, SDL_Rect b, float a) {
	if (!pic || b.w <= 0 || b.h <= 0 || a <= 0)
		return;
	if (a > 1)
		a = 1;
	if (carSprites()) {
		if (pic->userdata || car_tex_made++ == 0) {
			SDL_Texture* t = PLAT_textureForSurface(pic);
			if (t) {
				PLAT_spriteAddShaded(t, NULL, &b, (Uint8)(255 * car_alpha + 0.5f), (Uint8)(255 * a + 0.5f), NULL);
				return;
			}
		} else
			pending = true; // its texture is made next frame
	}
	liveBlit(pic, s, b.x, b.y, b.w, b.h, (uint32_t)(256 * a + 0.5f));
}

// A w x h rounded box (radius r) in rgb on clear, smooth edged: filled, or a ring th thick (th > 0). For the pieces
// drawn over the carousels' sprites (the focus ring, the held letter), which must be sprites too.
static SDL_Surface* carShape(int w, int h, int r, int th, uint32_t rgb) {
	SDL_Surface* d = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
	if (!d)
		return NULL;
	SDL_SetSurfaceBlendMode(d, SDL_BLENDMODE_BLEND);
	float hw = w / 2.0f, hh = h / 2.0f, rad = fminf((float)r, fminf(hw, hh));
	for (int y = 0; y < h; y++) {
		uint32_t* row = (uint32_t*)((uint8_t*)d->pixels + y * d->pitch);
		float qy = fabsf(y + 0.5f - hh) - hh + rad;
		for (int x = 0; x < w; x++) {
			float qx = fabsf(x + 0.5f - hw) - hw + rad, mx = fmaxf(qx, 0), my = fmaxf(qy, 0);
			float dist = sqrtf(mx * mx + my * my) + fminf(fmaxf(qx, qy), 0) - rad; // < 0 inside
			float k = fminf(fmaxf(0.5f - dist, 0), 1);
			if (th > 0)
				k -= fminf(fmaxf(0.5f - dist - th, 0), 1);
			row[x] = k <= 0 ? 0 : ((uint32_t)(k * 255 + 0.5f) << 24) | (rgb & 0xFFFFFF);
		}
	}
	return d;
}

// The focus ring around box b (BOS_focusRing's), over the sprites: a sprite too, made once a size
static void carRing(SDL_Surface* s, SDL_Rect b, int r) {
	int q = 2 * BOS_px(BOS_RING);
	SDL_Rect o = {b.x - q, b.y - q, b.w + 2 * q, b.h + 2 * q};
	if (carSprites()) {
		static SDL_Surface* rs;
		static int rw, rh, rr;
		static uint32_t rc;
		uint32_t c = BOS_theme()->focus;
		if (!rs || rw != o.w || rh != o.h || rr != r || rc != c) {
			GFX_freeSurfaceAndTexture(rs);
			rs = carShape(o.w, o.h, r + q, BOS_px(BOS_RING), c);
			rw = o.w, rh = o.h, rr = r, rc = c;
		}
		SDL_Texture* t = rs ? PLAT_textureForSurface(rs) : NULL;
		if (t) {
			PLAT_spriteAdd(t, NULL, &o, 255, NULL);
			return;
		}
	}
	BOS_focusRing(s, b.x, b.y, b.w, b.h, r);
}

// a value at distance ad from the middle: v0 in the middle, v1 one step out, v2 two or more, straight between
static float byDist(float ad, float v0, float v1, float v2) {
	return ad <= 1 ? v0 + (v1 - v0) * ad : ad <= 2 ? v1 + (v2 - v1) * (ad - 1) : v2;
}

// A cover carousel's look: the centred picture cw x ch (radius r), one and two steps out its size times s1, s2 and
// its colour times a1, a2; the centre one step out off1 from the middle, the next off2 further.
typedef struct {
	int cw, ch, r;
	float s1, s2, a1, a2;
	int off1, off2;
} CarSpec;
static const CarSpec CAR_COVERS = {500, 375, 24, 0.58f, 0.42f, 0.5f, 0.25f, 360, 230};			  // เกม, สลับเกม (§6.3)
static const CarSpec CAR_HOME = {346, 260, 24, 240 / 346.0f, 180 / 346.0f, 0.55f, 0.25f, 317, 234}; // เล่นต่อ (§5.3)

// The box of the item d from the middle (cx0) of carousel k whose centred box starts at top; its radius, its colour
static SDL_Rect carBox(const CarSpec* k, int cx0, int top, float d, int* r, float* a) {
	float ad = fabsf(d), sc = byDist(ad, 1, k->s1, k->s2), off = ad <= 1 ? ad * k->off1 : k->off1 + (ad - 1) * k->off2;
	int cw = BOS_px(k->cw), ch = BOS_px(k->ch), w = (int)(cw * sc + 0.5f), h = (int)(ch * sc + 0.5f);
	int cx = cx0 + BOS_px((int)(d < 0 ? -off : off));
	*r = (int)(BOS_px(k->r) * sc + 0.5f);
	*a = byDist(ad, 1, k->a1, k->a2);
	return (SDL_Rect){cx - w / 2, top + (ch - h) / 2, w, h};
}

// The items lo..hi of a carousel at pos that show, in drawing order: the farthest first, the centred one last
static int carOrder(float pos, int lo, int hi, int* out, int max) {
	int n = 0;
	for (int i = (int)floorf(pos - 2.6f); i <= (int)ceilf(pos + 2.6f) && n < max; i++)
		if (i >= lo && i <= hi && fabsf(i - pos) <= 2.6f)
			out[n++] = i;
	for (int a = 0; a < n; a++)
		for (int b = a + 1; b < n; b++)
			if (fabsf(out[b] - pos) > fabsf(out[a] - pos)) {
				int t = out[a];
				out[a] = out[b];
				out[b] = t;
			}
	return n;
}

// The carousels move like YouTube's (DESIGN 6.2): a critically damped spring (SmoothDamp). A press moves the
// target; the position follows, keeping its speed, so a held direction glides on instead of starting over at every
// step. It settles in about 0.2 s at the default motion (BOS_tweenMs 180), quicker on น้อย, a cut on ปิด.
// *moving is non-zero until it has settled.
static void springStep(float* pos, float* vel, uint32_t* last, uint32_t* moving, float target) {
	if (!*moving)
		return;
	uint32_t now = SDL_GetTicks();
	float dt = *last ? (now - *last) / 1000.0f : 1 / 60.0f;
	*last = now;
	int ms = TWEEN_MS;
	if (ms <= 0) {
		*pos = target, *vel = 0, *moving = 0;
		return;
	}
	if (dt > 0.05f) // after a hitch
		dt = 0.05f;
	if (dt <= 0)
		return;
	float om = 2.0f / (ms * (0.20f / 180)), x = om * dt, ex = 1 / (1 + x + 0.48f * x * x + 0.235f * x * x * x);
	float chg = *pos - target, tmp = (*vel + om * chg) * dt;
	*vel = (*vel - om * tmp) * ex;
	*pos = target + (chg + tmp) * ex;
	if (fabsf(*pos - target) < 0.002f && fabsf(*vel) < 0.02f)
		*pos = target, *vel = 0, *moving = 0;
}

// ---- cover tone (DESIGN 5.13): the page's background in the colour of what is selected ----
// The colour is a GPU picture under the page (an 8 x 8 one, stretched), seen through the page's own background pixels,
// which are made clear after the page is drawn (toneClear); a soft glow behind the pictures is a sprite over it.
// ตั้งค่า › หน้าแรกและเกม › พื้นหลังตามสีปก: the file below there = ปิด.
#define TONE_OFF_PATH USERDATA_PATH "/bos_cover_tone_off"
#define TONE_MEMO 96
static int tone_on = -1;
static float tone_cur[3];  // the colour shown (follows tone_want)
static uint32_t tone_want; // 0: none (fades to black)
static uint32_t tone_t;	   // the last step's time
static bool tone_moving;
static bool tone_drawn; // toneDraw ran since the last toneClear: this page has the tone
static SDL_Surface *tone_bgpix, *tone_glowpic;
static uint32_t tone_bgrgb = 0xFFFFFFFF;
static struct {
	uint32_t hash, rgb;
} tone_memo[TONE_MEMO];
static int tone_memo_next;

static bool toneOn(void) {
	if (tone_on < 0)
		tone_on = !exists(TONE_OFF_PATH);
	return tone_on;
}

// the strongest colour of pic (pixels weighed by how colourful they are, so a white box with a red logo gives red),
// a little richer, at full light; remembered by key (a path). 0: no picture.
static uint32_t toneOf(const char* key, SDL_Surface* pic) {
	uint32_t h = 2166136261u;
	for (const char* p = key; p && *p; p++)
		h = (h ^ (uint8_t)*p) * 16777619u;
	h = h ? h : 1;
	for (int i = 0; i < TONE_MEMO; i++)
		if (tone_memo[i].hash == h)
			return tone_memo[i].rgb;
	if (!pic || pic->format->format != SDL_PIXELFORMAT_ARGB8888 || pic->w < 2 || pic->h < 2)
		return 0;
	float sr = 0, sg = 0, sb = 0, n = 0;
	int sy = pic->h / 24 > 0 ? pic->h / 24 : 1, sx = pic->w / 24 > 0 ? pic->w / 24 : 1;
	for (int y = sy / 2; y < pic->h; y += sy) {
		const uint32_t* row = (const uint32_t*)((const uint8_t*)pic->pixels + y * pic->pitch);
		for (int x = sx / 2; x < pic->w; x += sx) {
			uint32_t p = row[x];
			if ((p >> 24) < 128)
				continue;
			float pr = (p >> 16) & 255, pg = (p >> 8) & 255, pb = p & 255;
			float mx = fmaxf(pr, fmaxf(pg, pb)), mn = fminf(pr, fminf(pg, pb)), sat = (mx - mn) / 255;
			float w = 0.02f + sat * sat * (mx / 255);
			sr += pr * w, sg += pg * w, sb += pb * w, n += w;
		}
	}
	uint32_t c = 0x505058;
	if (n > 0) {
		float r = sr / n, g = sg / n, b = sb / n, m = fmaxf(r, fmaxf(g, b)), lo = fminf(r, fminf(g, b)), mid = (m + lo) / 2;
		r = fmaxf(0, mid + (r - mid) * 1.5f), g = fmaxf(0, mid + (g - mid) * 1.5f), b = fmaxf(0, mid + (b - mid) * 1.5f);
		m = fmaxf(r, fmaxf(g, b));
		float k = m > 1 ? 220 / m : 1;
		c = ((uint32_t)fminf(255, r * k) << 16) | ((uint32_t)fminf(255, g * k) << 8) | (uint32_t)fminf(255, b * k);
		c = c ? c : 0x010101;
	}
	tone_memo[tone_memo_next] = (typeof(tone_memo[0])){h, c};
	tone_memo_next = (tone_memo_next + 1) % TONE_MEMO;
	return c;
}

// this frame's colour (0: none); the shown one follows it in ~0.25 s
static void toneTarget(uint32_t rgb) {
	tone_want = rgb;
}

static bool toneMoving(void) {
	return toneOn() && tone_moving;
}

// The tone of this frame, before the pictures' sprites: the background under the page and the glow (centred at cy,
// gh high; 0: none) over it, at glow alpha ga.
static void toneDraw(SDL_Surface* s, int cy, int gh, float ga) {
	if (!toneOn())
		return;
	tone_drawn = true;
	uint32_t now = SDL_GetTicks();
	float dt = tone_t ? (now - tone_t) / 1000.0f : 1;
	tone_t = now;
	float k = BOS_motionMs(250) <= 0 ? 1 : 1 - expf(-dt / 0.08f);
	float want[3] = {(float)((tone_want >> 16) & 255), (float)((tone_want >> 8) & 255), (float)(tone_want & 255)};
	tone_moving = false;
	for (int i = 0; i < 3; i++) {
		tone_cur[i] += (want[i] - tone_cur[i]) * k;
		if (fabsf(want[i] - tone_cur[i]) < 0.6f)
			tone_cur[i] = want[i];
		else
			tone_moving = true;
	}
	if (!tone_bgpix && (tone_bgpix = SDL_CreateRGBSurfaceWithFormat(0, 8, 8, 32, SDL_PIXELFORMAT_ARGB8888)))
		SDL_SetSurfaceBlendMode(tone_bgpix, SDL_BLENDMODE_NONE);
	if (!tone_glowpic && (tone_glowpic = SDL_CreateRGBSurfaceWithFormat(0, 128, 128, 32, SDL_PIXELFORMAT_ARGB8888))) {
		SDL_SetSurfaceBlendMode(tone_glowpic, SDL_BLENDMODE_BLEND);
		for (int y = 0; y < 128; y++) { // white, its alpha falling off smoothly from the middle
			uint32_t* row = (uint32_t*)((uint8_t*)tone_glowpic->pixels + y * tone_glowpic->pitch);
			for (int x = 0; x < 128; x++) {
				float dx = (x + 0.5f - 64) / 64, dy = (y + 0.5f - 64) / 64, d = sqrtf(dx * dx + dy * dy);
				float a = d >= 1 ? 0 : (1 - d) * (1 - d);
				row[x] = ((uint32_t)(a * 255 + 0.5f) << 24) | 0xFFFFFF;
			}
		}
	}
	if (!tone_bgpix)
		return;
	uint32_t bg = BOS_theme()->bg & 0xFFFFFF, c = 0; // the dark tone: a third of the colour's light, over the bg
	for (int sh = 0; sh <= 16; sh += 8) {
		float v = tone_cur[2 - sh / 8] * 0.36f, b = (bg >> sh) & 255;
		c |= (uint32_t)fminf(255, fmaxf(v, b)) << sh;
	}
	if (c != tone_bgrgb) {
		SDL_FillRect(tone_bgpix, NULL, 0xFF000000 | c);
		PLAT_textureRefresh(tone_bgpix);
		tone_bgrgb = c;
	}
	SDL_Texture* t = PLAT_textureForSurface(tone_bgpix);
	if (t)
		PLAT_spriteAddUnder(t, NULL, &(SDL_Rect){0, 0, s->w, s->h}, 255, NULL);
	SDL_Texture* gt = tone_glowpic ? PLAT_textureForSurface(tone_glowpic) : NULL;
	if (gt && gh > 0 && ga > 0 && (tone_cur[0] + tone_cur[1] + tone_cur[2]) > 0) {
		int w = s->w * 13 / 10;
		SDL_Color col = {(Uint8)tone_cur[0], (Uint8)tone_cur[1], (Uint8)tone_cur[2], 255};
		PLAT_spriteAddTinted(gt, NULL, &(SDL_Rect){(s->w - w) / 2, cy - gh / 2, w, gh}, (Uint8)(255 * fminf(ga, 1)), col, NULL);
	}
}

// After the page is drawn (before BOS_partialEnd or after it): its own bg pixels made clear, so the tone shows
// through; only the band a partial frame drew.
static void toneClear(SDL_Surface* s) {
	if (!tone_drawn || s->format->format != SDL_PIXELFORMAT_ARGB8888)
		return;
	tone_drawn = false;
	SDL_Rect r = {0, 0, s->w, s->h};
	BOS_partialBand(&r);
	uint32_t bg = BOS_map(s, BOS_theme()->bg);
	for (int y = r.y; y < r.y + r.h && y < s->h; y++) {
		uint32_t* row = (uint32_t*)((uint8_t*)s->pixels + y * s->pitch);
		for (int x = r.x; x < r.x + r.w && x < s->w; x++)
			if (row[x] == bg)
				row[x] = 0;
	}
}

// a card of เล่นต่อ in box b at colour a: its picture made once at the centre size (cw x ch)
static void cover(SDL_Surface* s, const Card* c, SDL_Rect b, int r, float a, int cw, int ch) {
	SDL_Surface* pic = NULL;
	HomeArtState st = HomeArt_continue(c->entry->path, c->preview[0] ? c->preview : NULL, cw, ch, BOS_px(CAR_HOME.r), &pic);
	if (st == HOMEART_LOADING)
		pending = true;
	if (st == HOMEART_READY && pic)
		carPic(s, pic, b, a * gdim);
	else
		BOS_rrect(s, b.x, b.y, b.w, b.h, r, over(BOS_theme()->surface, a * gdim * car_alpha));
}

// Home's carousel (§5.3 "home"): CAR_HOME, centre 346x260, sides 240x180 at .55, outer 180x135 at .25, gap 24
static int carousel(SDL_Surface* s, int top) {
	int cw = BOS_px(CAR_HOME.cw), ch = BOS_px(CAR_HOME.ch);
	bool focused = row == 0;
	// the cover tone (DESIGN 5.13): the centred card's picture, as it is drawn
	uint32_t tone = 0;
	if (ncards > 0) {
		const Card* fc = &cards[cfocus];
		SDL_Surface* fp = NULL;
		HomeArt_continue(fc->entry->path, fc->preview[0] ? fc->preview : NULL, cw, ch, BOS_px(CAR_HOME.r), &fp);
		tone = toneOf(fc->preview[0] ? fc->preview : fc->entry->path, fp);
	}
	if (tone || ncards == 0)
		toneTarget(tone);
	toneDraw(s, top + ch / 2, ch * 2, 0.45f * gdim);
	if (ncards == 0) {
		BOS_rrect(s, (s->w - cw) / 2, top, cw, ch, BOS_px(24), BOS_theme()->surface);
		const char* t = I18N_text("Nothing to continue"); // ว่าง, large in the box
		BOS_textMid(s, t, BOS_FS_TITLE, 600, BOS_C_TEXTOFF, 1, (s->w - BOS_textW(t, BOS_FS_TITLE, 600)) / 2, top + ch / 2);
		return ch;
	}
	float cl = cl_t0 ? BOS_easeOut3((float)(SDL_GetTicks() - cl_t0) / (float)BOS_motionMs(CLOSE_MS)) : 0;
	bool after = cl_idx + 1 < ncards; // the cards after the closing one move in; else the ones before it
	int order[8], no = carOrder(cpos, 0, ncards - 1, order, 8);
	for (int pass = 0; pass < 2; pass++) // the closing card first: the others slide in over it
		for (int k = 0; k < no; k++) { // the farthest first: the centred one over them all
			bool closing = cl_t0 && order[k] == cl_idx;
			if ((pass == 0) != closing)
				continue;
			int r;
			float a, d = order[k] - cpos;
			if (cl_t0 && !closing && (after ? order[k] > cl_idx : order[k] < cl_idx))
				d += after ? -cl : cl;
			SDL_Rect b = carBox(&CAR_HOME, s->w / 2 - (focused ? BOS_bumpPx() : 0), top, d, &r, &a);
			if (closing) { // sinks 40 px and down to 75 % about its centre, gone (see-through) by 80 % of the way
				float sc = 1 - 0.25f * cl;
				int w = (int)(b.w * sc), h = (int)(b.h * sc);
				b = (SDL_Rect){b.x + (b.w - w) / 2, b.y + (b.h - h) / 2 + (int)(BOS_px(40) * cl), w, h};
				r = (int)(r * sc);
				car_alpha = cl < 0.8f ? 1 - cl / 0.8f : 0;
				if (car_alpha <= 0) {
					car_alpha = 1;
					continue;
				}
			}
			cover(s, &cards[order[k]], b, r, a, cw, ch);
			car_alpha = 1;
			if (focused && fabsf(d) < 0.001f && cstart == 0 && !cl_t0)
				carRing(s, b, r); // last (DESIGN 1: draw order)
		}
	if (focused)
		launch_rect = (SDL_Rect){(s->w - cw) / 2, top, cw, ch};
	return ch;
}

#define CAPTION_H (BOS_px(14) + BOS_lineH(BOS_FS_BODY) + BOS_px(4) + BOS_px(44))
static int caption(SDL_Surface* s, int top) { // name 40/600, then "<console> · <when>" 30 text2 + pill
	if (ncards == 0)
		return CAPTION_H; // its space stays: the app row never moves
	const Card* c = &cards[cfocus];
	int y = top + BOS_px(14);
	char name[256];
	centredName(s, c->entry->name, BOS_FS_BODY, 600, BOS_C_TEXT, gdim, y);
	y += BOS_lineH(BOS_FS_BODY) + BOS_px(4);
	char meta[160];
	snprintf(meta, sizeof(meta), "%s", c->tag);
	GameInfo gi;
	if (GameInfo_get(c->entry->path, &gi)) {
		if (gi.has_time && gi.last_played > 0) {
			char when[64];
			GameInfo_whenText(time(NULL), gi.last_played, when, sizeof(when));
			snprintf(meta, sizeof(meta), c->tag[0] ? "%s · %s" : "%s%s", c->tag, when);
		}
	} else
		pending = true;
	const char* rl = I18N_text("Continue");
	int mw = BOS_textW(meta, BOS_FS_SMALL, 400), pw = c->resume ? BOS_px(16) + pillW(rl, true) : 0;
	int x = (s->w - mw - pw) / 2, cy = y + BOS_px(22);
	BOS_textMid(s, meta, BOS_FS_SMALL, 400, BOS_C_TEXT2, gdim, x, cy);
	if (c->resume && gdim == 1.0f)
		pill(s, x + mw + BOS_px(16), cy, rl, BOS_C_OK);
	return CAPTION_H;
}

static uint32_t mixRGB(uint32_t a, uint32_t b, float k) {
	if (k <= 0)
		return a;
	if (k >= 1)
		return b;
	uint32_t o = 0;
	for (int sh = 0; sh <= 16; sh += 8) {
		int ca = (a >> sh) & 255, cb = (b >> sh) & 255;
		o |= (uint32_t)(ca + (int)((cb - ca) * k + 0.5f)) << sh;
	}
	return o;
}

// one app tile (§6.1): 112 radius 26, icon 64, name 30 under it in a 128 box; focused: white, x1.12; others at 60 %.
// k: how focused, 0..1 (how near the focus plate is, §5.7): the tile grows and its icon turns dark as k goes to 1.
// part: 1 the tile's own fill (unfocused: the plate goes over it), 2 its icon and name, 3 both with its own focus
// colour (a tile picked up to move, which has no plate)
static SDL_Rect appTile(SDL_Surface* s, int cx, int top, const char* icon, const char* label, uint32_t col, float k,
						int label_box, int part) {
	bool focused = k >= 0.5f;
	float k2 = 1 + (BOS_FOCUS_SCALE - 1) * k;
	float a = BOS_DIM + (1 - BOS_DIM) * k;
	int size = (int)(BOS_px(BOS_TILE) * k2 + 0.5f), r = (int)(BOS_px(BOS_TILE_RADIUS) * k2 + 0.5f);
	int ic = (int)(BOS_px(BOS_ICON) * k2 + 0.5f), box = (int)(label_box * k2 + 0.5f);
	int y = top + (BOS_px(BOS_TILE) - size) / 2; // grow about the tile's centre
	if (part & 1)
		BOS_rrect(s, cx - size / 2, y, size, size, r,
				  part == 3 ? mixRGB(over(BOS_theme()->surface, a), BOS_theme()->focus, k) : over(BOS_theme()->surface, a));
	if (!(part & 2))
		return (SDL_Rect){cx - size / 2, y, size, size};
	// the icon's two colours cross-fade (each stays in the icon cache; a mixed colour would be a new picture a frame)
	// (the dark one over the coloured one, each whole for half the way: never two faint ones as the plate passes)
	if (k < 1)
		BOS_icon(s, icon, BOS_iconColor(col), a * (k < 0.5f ? 1 : 2 * (1 - k)), cx - ic / 2, y + (size - ic) / 2, ic);
	if (k > 0)
		BOS_icon(s, icon, BOS_theme()->onfocus, a * (k > 0.5f ? 1 : 2 * k), cx - ic / 2, y + (size - ic) / 2, ic);
	char t[96];
	BOS_fit(label, BOS_FS_SMALL, focused ? 600 : 500, box, t, sizeof(t));
	BOS_text(s, t, BOS_FS_SMALL, focused ? 600 : 500, BOS_C_TEXT, a, cx - BOS_textW(t, BOS_FS_SMALL, focused ? 600 : 500) / 2,
			 y + size + BOS_px(8));
	return (SDL_Rect){cx - size / 2, y, size, size};
}

// how near the plate at (px, py) is to a tile at (cx, cy), one step (dx across, dy down) = none of it
static float plateK(float px, float py, float cx, float cy, float dx, float dy) {
	float kx = 1 - fabsf(px - cx) / dx, ky = dy > 0 ? 1 - fabsf(py - cy) / dy : 1;
	return kx > 0 && ky > 0 ? kx * ky : 0;
}

// the plate: white, the focused tile's size (on: how much of it shows), centred on (px, cy)
static void plate(SDL_Surface* s, float px, int cy, float on) {
	if (on <= 0.001f)
		return;
	float k2 = 1 + (BOS_FOCUS_SCALE - 1) * on;
	int size = (int)(BOS_px(BOS_TILE) * k2 + 0.5f), r = (int)(BOS_px(BOS_TILE_RADIUS) * k2 + 0.5f);
	BOS_rrect(s, (int)(px + 0.5f) - size / 2, cy - size / 2, size, size, r,
			  mixRGB(over(BOS_theme()->surface, BOS_DIM), BOS_theme()->focus, on));
}

static void appRow(SDL_Surface* s, int top) {
	int n = npins + (moving ? 0 : 1), cell = BOS_px(BOS_TILE + 16), gap = BOS_px(12), pitch = cell + gap;
	int total = n * cell + (n - 1) * gap, x0 = (s->w - total) / 2;
	int avail = s->w - 2 * BOS_px(BOS_PAGE_PAD);
	if (total > avail) { // more pins than fit: scroll so the focused tile stays on screen
		int fx = afocus * pitch + cell / 2;
		x0 = s->w / 2 - fx;
		int minx = s->w - BOS_px(BOS_PAGE_PAD) - total, maxx = BOS_px(BOS_PAGE_PAD);
		x0 = x0 < minx ? minx : x0 > maxx ? maxx : x0;
	}
	// the plate: on the row, it slides to the focus; off it (เล่นต่อ, or a tile picked up) it fades where it is
	bool here = row == 1 && !moving;
	int bump = here ? BOS_bumpPx() : 0; // a held direction at the row's end: the tile knocks against it
	float on = BOS_glideSoft(&row_on, here ? 1.0f : 0.0f, 180, false);
	float px = BOS_glideSoft(&row_px, (float)(x0 + afocus * pitch + cell / 2), PLATE_MS, on <= 0.001f) + bump;
	int box = BOS_px(BOS_TILE + 16 + 10); // the cell plus most of the gap
	for (int part = 1; part <= 2; part++) { // the tiles' fills, the plate over them, then the icons and names
		if (part == 2)
			plate(s, px, top + BOS_px(BOS_TILE) / 2, on);
		for (int i = 0; i < n; i++) {
			bool f = afocus == i && row == 1;
			int cx = x0 + i * pitch + cell / 2 + (f ? bump : 0);
			float k = on * plateK(px, 0, (float)cx, 0, (float)pitch, 0);
			if (i < npins) {
				const App* a = &apps[pins[i]];
				if (moving && f) { // picked up: lifted 12 px, < > beside it, nothing else moves (§6.1 จัดเรียง)
					if (part == 1)
						continue;
					SDL_Rect t = appTile(s, cx, top - BOS_px(12), a->icon, I18N_text(a->name), a->color, 1, box, 3);
					int ar = BOS_px(40), ay = t.y + t.h / 2 - ar / 2;
					BOS_icon(s, "chevl", BOS_C_TEXT, 1, t.x - ar + BOS_px(4), ay, ar);
					BOS_icon(s, "chev", BOS_C_TEXT, 1, t.x + t.w - BOS_px(4), ay, ar);
				} else {
					SDL_Rect t = appTile(s, cx, top, a->icon, I18N_text(a->name), a->color, k, box, part);
					if (f && part == 2)
						launch_rect = appTile(s, cx, top, NULL, NULL, 0, 1, box, 0);
					(void)t;
				}
			} else {
				appTile(s, cx, top, "grid", I18N_text("All"), BOS_C_TEXT, k, box, part);
				if (f && part == 2)
					launch_rect = appTile(s, cx, top, NULL, NULL, 0, 1, box, 0);
			}
		}
	}
}

// แอปทั้งหมด (§6.1b): 5 columns (cell 176, tile 112), row gap 18, scrolls by rows
static void libraryRender(SDL_Surface* s) {
	SDL_FillRect(s, NULL, BOS_map(s, BOS_theme()->bg));
	barTitle(s, I18N_text("Home"));
	char sub[128];
	snprintf(sub, sizeof(sub), I18N_text("%d apps · blue dot = pinned to Home"), napps);
	int y = BOS_px(BOS_BAR_H);
	y += BOS_largeTitle(s, y, I18N_text("All apps"), sub);
	int cols = 5, cell = BOS_px(176), pad = BOS_px(BOS_PAGE_PAD);
	int pitch = (s->w - 2 * pad - cell) / (cols - 1);
	int rowh = BOS_px(BOS_TILE + 8) + BOS_lineH(BOS_FS_SMALL) + BOS_px(18);
	int bottom = s->h - BOS_px(BOS_BAR_H), avail = bottom - y;
	int vis = avail / rowh > 0 ? avail / rowh : 1, frow = lfocus / cols;
	if (frow < ltop)
		ltop = frow;
	if (frow >= ltop + vis)
		ltop = frow - vis + 1;
	SDL_SetClipRect(s, &(SDL_Rect){0, y, s->w, avail});
	// the plate slides across and down to the focus (a scroll moves the target with the rows)
	int fcx = pad + cell / 2 + (lfocus % cols) * pitch, fcy = y + BOS_px(10) + (lfocus / cols - ltop) * rowh + BOS_px(BOS_TILE) / 2;
	float lpx = BOS_glideSoft(&lib_px, (float)fcx, PLATE_MS, false), lpy = BOS_glideSoft(&lib_py, (float)fcy, PLATE_MS, false);
	for (int i = 0; i < nlorder; i++) {
		int r = i / cols - ltop;
		if (r < 0 || r > vis)
			continue;
		int cx = pad + cell / 2 + (i % cols) * pitch, top = y + BOS_px(10) + r * rowh;
		appTile(s, cx, top, NULL, NULL, 0, plateK(lpx, lpy, (float)cx, (float)(top + BOS_px(BOS_TILE) / 2), (float)pitch, (float)rowh),
				cell, 1);
	}
	plate(s, lpx, (int)(lpy + 0.5f), 1);
	for (int i = 0; i < nlorder; i++) {
		int r = i / cols - ltop;
		if (r < 0 || r > vis)
			continue;
		const App* a = &apps[lorder[i]];
		int cx = pad + cell / 2 + (i % cols) * pitch, top = y + BOS_px(10) + r * rowh;
		SDL_Rect t = appTile(s, cx, top, a->icon, I18N_text(a->name), a->color,
							 plateK(lpx, lpy, (float)cx, (float)(top + BOS_px(BOS_TILE) / 2), (float)pitch, (float)rowh), cell, 2);
		if (pinIndex(lorder[i]) >= 0) { // pinned: a 14 px primary dot, 10 in from the top-right corner
			int d = BOS_px(14);
			BOS_rrect(s, t.x + t.w - BOS_px(10) - d, t.y + BOS_px(10), d, d, d / 2, BOS_theme()->primary);
		}
		if (a->fresh) { // ใหม่: 32 high, padding 0 10, primary, 22/700 white, 10 above / 14 past the corner
			const char* nl = I18N_text("New");
			int ph = BOS_px(32), pw = BOS_textW(nl, BOS_FS_HINT_WORD, 700) + 2 * BOS_px(10);
			int px = t.x + t.w + BOS_px(14) - pw, py = t.y - BOS_px(10);
			BOS_rrect(s, px, py, pw, ph, ph / 2, BOS_theme()->primary);
			BOS_textMid(s, nl, BOS_FS_HINT_WORD, 700, 0xFFFFFF, 1, px + BOS_px(10), py + ph / 2);
		}
	}
	SDL_SetClipRect(s, NULL);
	bool pinned = lfocus < nlorder && pinIndex(lorder[lfocus]) >= 0;
	if (pick_kind) {
		BosHint p[] = {{"A", I18N_text("Choose")}, {"B", I18N_text("Cancel")}};
		BOS_hintBar(s, p, 2, NULL, 0);
		return;
	}
	BosHint r[] = {{"A", I18N_text("Open")}, {"B", I18N_text("Back")}, {"X", I18N_text(pinned ? "Unpin" : "Pin")}};
	BOS_hintBar(s, r, 3, NULL, 0);
}

void HomeBos_render(SDL_Surface* s) {
	if (!built)
		build();
	if (home_toast[0])
		UI_renderToast(s, home_toast, home_toast_at); // its own layer over the page
	pending = false;
	launch_rect = (SDL_Rect){0, 0, 0, 0};
	if (rnd) {
		rndRender(s);
		return;
	}
	if (lib) {
		libraryRender(s);
		return;
	}
	if (cl_t0 && SDL_GetTicks() - cl_t0 >= (uint32_t)BOS_motionMs(CLOSE_MS))
		closeDone();
	gdim = moving ? 0.35f : 1.0f;
	car_tex_made = 0;
	springStep(&cpos, &cvel, &clast, &cstart, (float)cfocus); // the carousel's spring
	BOS_benchLap(NULL);
	// the row is on its way and nothing else moves: only its rows are drawn (the frame it lands on is a whole one)
	static int band_h;
	uint32_t key = BOS_keyMix(BOS_keyMix(BOS_keyMix(BOS_keyMix(11, row), afocus), npins), ncards > 0);
	// two kinds of partial frame: เล่นต่อ moving (the rows above the app row), or only the app row's tiles gliding
	// (§5.7: the rows from the app row down to the hint bar), on the app row or just after Up left it
	bool gliding = BOS_glideMoving(&row_px) || BOS_glideMoving(&row_on), part, top_part = row == 0 && !gliding;
	if (top_part)
		part = BOS_partialBegin(s, key, !moving, 0, band_h);
	else {
		uint32_t k1 = BOS_keyMix(BOS_keyMix(BOS_keyMix(BOS_keyMix(BOS_keyMix(13, npins), afocus < npins), ncards), cfocus), row);
		part = BOS_partialBegin(s, k1, !moving && cstart == 0 && !cl_t0 && !toneMoving(), band_h,
								s->h - BOS_px(BOS_BAR_H) - band_h);
	}
	SDL_FillRect(s, NULL, BOS_map(s, BOS_theme()->bg));
	BOS_benchLap("fill");
	BOS_statusBar(s, I18N_text("Home"));
	BOS_benchLap("status");
	int y = BOS_px(BOS_BAR_H);
	y += sectionLabel(s, y, I18N_text("Continue"));
	y += carousel(s, y);
	BOS_benchLap("carousel");
	float keep_dim = gdim; // the caption fades out with a closing card and the next one in (§5.7)
	gdim *= cl_t0 ? 1 - BOS_easeOut3((float)(SDL_GetTicks() - cl_t0) / (float)BOS_motionMs(CLOSE_MS / 2)) : BOS_glideSoft(&cap_a, 1, 160, false);
	y += caption(s, y);
	gdim = keep_dim;
	BOS_benchLap("caption");
	band_h = y;
	if (part && top_part) {
		BOS_partialEnd(s);
		toneClear(s);
		return;
	}
	appRow(s, y + BOS_px(14));
	BOS_benchLap("approw");
	if (row == 0) {
		BosHint r[] = {{"A", I18N_text("Continue")}, {"X", I18N_text("Close")}, {"Y", I18N_text("Search")}};
		BosHint l[] = {{"MENU", I18N_text("Options")}};
		BOS_hintBar(s, r, 3, l, ncards > 0 ? 1 : 0);
	} else if (moving) {
		BosHint r[] = {{"A", I18N_text("Done")}, {"B", I18N_text("Cancel")}};
		BosHint l[] = {{"\xE2\x86\x90 \xE2\x86\x92", I18N_text("Move")}};
		BOS_hintBar(s, r, 2, l, 1);
	} else if (afocus < npins) {
		BosHint r[] = {{"A", I18N_text("Open")}, {"X", I18N_text("Arrange")}, {"Y", I18N_text("Search")}};
		BOS_hintBar(s, r, 3, NULL, 0);
	} else {
		BosHint r[] = {{"A", I18N_text("Open")}, {"Y", I18N_text("Search")}};
		BOS_hintBar(s, r, 2, NULL, 0);
	}
	BOS_partialEnd(s);
	toneClear(s);
}

bool HomeBos_animating(void) {
	return cstart != 0 || cl_t0 != 0 || pending || vcWants() || rndAnimating() || toneMoving() || HomeArt_checkAsyncLoaded() || GameInfo_checkAsyncLoaded() ||
		   BOS_marqueeActive();
}

// ---- input ----
// the closed card leaves เล่นต่อ for good; the ones after it slide into the gap, or the one before it to the centre
static void closeDone(void) {
	if (!cl_t0)
		return;
	cl_t0 = 0;
	if (cl_idx >= ncards)
		return;
	Recents_removeAt(cards[cl_idx].recent);
	build();
	// the cards already slid into its place while it went: they are where they belong
	cpos = (float)cfocus;
	cvel = 0, clast = 0;
	cstart = 0;
	BOS_glideSoft(&cap_a, 0, 160, true); // the new caption fades in
	BOS_glideSoft(&cap_a, 1, 160, false);
}

static void saveFocus(void) {
	FILE* f = fopen(HOME_FOCUS_PATH, "w");
	if (f) {
		fprintf(f, "%d %d\n", launch_row, launch_tile);
		fclose(f);
	}
}

static void openApp(int i, bool* dirty) {
	const App* a = &apps[i];
	if (a->kind == APP_GAMES) {
		GameList_openTab(MENU_TAB_CONSOLES, dirty);
		return;
	}
	if (a->kind == BOS_APP_KIND_RANDOM) {
		GameList_openTab(MENU_TAB_HOME, dirty);
		rndOpen();
		*dirty = true;
		return;
	}
	if (!a->path[0] || !exists((char*)a->path))
		return;
	if (a->kind == APP_PORTS) { // เกม's page of the Ports folder (§5.3b), not the old list
		GameList_openTab(MENU_TAB_CONSOLES, dirty);
		BosGames_openConsole(a->path);
		*dirty = true;
		return;
	}
	Entry* e = Entry_new((char*)a->path, ENTRY_PAK);
	if (!e)
		return;
	if (GameList_settingsPinAllows(e)) {
		MenuTabs_markHomeLaunch();
		saveFocus(); // back on this tile, which the app shrinks into (§5.7)
		Entry_open(e);
	}
	Entry_free(e);
	*dirty = true;
}

static void moveCarousel(int to) {
	if (to < 0 || to >= ncards || to == cfocus)
		return;
	cfocus = to;
	if (!cstart) // from rest: no old speed, no old time
		cvel = 0, clast = 0;
	cstart = 1;
}

// one step along เล่นต่อ: at an end a fresh press goes round, a held one knocks (§5.7)
static void carouselStep(int dir, int btn) {
	int to = cfocus + dir;
	if (to < 0 || to >= ncards) {
		if (ncards < 2 || !PAD_justPressed(btn)) {
			BOS_bump(dir);
			return;
		}
		to = to < 0 ? ncards - 1 : 0;
	}
	moveCarousel(to);
}

Entry* HomeBos_focusedGame(void) {
	return row == 0 && cfocus < ncards ? cards[cfocus].entry : NULL;
}

static HomeBosInput libraryInput(bool* dirty) {
	int cols = 5, f = lfocus;
	if (pick_kind == PICK_APP && (PAD_justPressed(BTN_A) || PAD_justPressed(BTN_B) || PAD_justPressed(BTN_X))) {
		if (PAD_justPressed(BTN_B))
			pickDone(NULL, NULL);
		else if (PAD_justPressed(BTN_A) && lfocus < nlorder) {
			const App* a = &apps[lorder[lfocus]];
			char v[96];
			snprintf(v, sizeof(v), "app:%s", a->id);
			pickDone(v, I18N_text(a->name));
		}
		*dirty = true;
		return HOMEBOS_HANDLED;
	}
	if (PAD_gridNav(&f, nlorder, cols) < 0)
		BOS_bump(PAD_justRepeated(BTN_LEFT) || PAD_justRepeated(BTN_UP) ? -1 : 1);
	else if (PAD_justRepeated(BTN_LEFT) || PAD_justRepeated(BTN_RIGHT) || PAD_justRepeated(BTN_UP) ||
			 PAD_justRepeated(BTN_DOWN))
		;
	else if (PAD_justPressed(BTN_B)) {
		markSeen();
		lib = false;
	} else if (PAD_justPressed(BTN_X) && lfocus < nlorder) {
		int app = lorder[lfocus], at = pinIndex(app);
		if (at >= 0) {
			memmove(&pins[at], &pins[at + 1], (npins - at - 1) * sizeof(int));
			npins--;
		} else if (npins < MAX_APPS)
			pins[npins++] = app;
		savePins();
		buildLibrary();
		LIB_PLATE_RESET();
		for (int i = 0; i < nlorder; i++) // stay on the same app
			if (lorder[i] == app)
				f = i;
		if (afocus > npins)
			afocus = npins;
	} else if (PAD_justPressed(BTN_A) && lfocus < nlorder) {
		markSeen();
		launch_row = 1, launch_tile = npins;
		openApp(lorder[lfocus], dirty);
	}
	lfocus = f;
	*dirty = true;
	return HOMEBOS_HANDLED;
}

static HomeBosInput reorderInput(bool* dirty) {
	if (PAD_justRepeated(BTN_LEFT) && afocus > 0) {
		int t = pins[afocus];
		pins[afocus] = pins[afocus - 1];
		pins[--afocus] = t;
	} else if (PAD_justRepeated(BTN_RIGHT) && afocus < npins - 1) {
		int t = pins[afocus];
		pins[afocus] = pins[afocus + 1];
		pins[++afocus] = t;
	} else if (PAD_justPressed(BTN_A)) {
		moving = false;
		savePins();
	} else if (PAD_justPressed(BTN_B)) {
		int app = pins[afocus];
		memcpy(pins, saved_pins, nsaved * sizeof(int));
		npins = nsaved;
		afocus = pinIndex(app) >= 0 ? pinIndex(app) : 0;
		moving = false;
	}
	*dirty = true;
	return HOMEBOS_HANDLED;
}

HomeBosInput HomeBos_handleInput(unsigned long now, bool* dirty, bool tap_menu) {
	if (!built)
		build();
	UI_tickToast(home_toast, home_toast_at, dirty);
	if (rnd && !pick_kind) {
		return rndInput(dirty);
	}
	if (pick_kind == PICK_APP && !lib) {
		buildLibrary();
		LIB_PLATE_RESET();
		lib = true;
	}
	if (lib)
		return libraryInput(dirty);
	if (moving)
		return reorderInput(dirty);
	if (cl_t0 && PAD_anyJustPressed()) // a press while a card closes: it is gone at once
		closeDone();
	// MENU: a tap on a game = its options (§6.10); held 0.5 s = the Game Switcher
	if (PAD_justPressed(BTN_MENU))
		menu_down = (uint32_t)now;
	if (menu_down && PAD_isPressed(BTN_MENU) && (uint32_t)now - menu_down >= 500) {
		menu_down = 0;
		return HOMEBOS_SWITCHER;
	}
	if (!PAD_isPressed(BTN_MENU))
		menu_down = 0;
	if (tap_menu)
		return HomeBos_focusedGame() ? HOMEBOS_OPTIONS : HOMEBOS_HANDLED;
	if (PAD_justPressed(BTN_Y))
		return HOMEBOS_SEARCH;
	if (PAD_justPressed(BTN_L1) || PAD_justPressed(BTN_R1))
		return HOMEBOS_HANDLED; // no tabs on Home
	if (PAD_justRepeated(BTN_LEFT)) {
		if (row == 0)
			carouselStep(-1, BTN_LEFT);
		else if (afocus > 0)
			afocus--;
		else if (PAD_justPressed(BTN_LEFT)) // the app row wraps on a fresh press; a held key stops at the end
			afocus = npins;
		else
			BOS_bump(-1);
	} else if (PAD_justRepeated(BTN_RIGHT)) {
		if (row == 0)
			carouselStep(1, BTN_RIGHT);
		else if (afocus < npins)
			afocus++;
		else if (PAD_justPressed(BTN_RIGHT))
			afocus = 0;
		else
			BOS_bump(1);
	} else if (PAD_justPressed(BTN_UP) || PAD_justPressed(BTN_DOWN)) { // two rows: past either end, the other one
		if (ncards > 0)
			row = !row;
		else
			row = 1;
	} else if (PAD_justPressed(BTN_X) && row == 0 && cfocus < ncards) {
		// ปิด: the game leaves เล่นต่อ and สลับเกม (its save stays), as สลับเกม's X; it shrinks away first (§5.7)
		cpos = (float)cfocus;
		cstart = 0;
		cl_idx = cfocus;
		cl_t0 = SDL_GetTicks();
		if (BOS_motionMs(CLOSE_MS) <= 0)
			closeDone();
	} else if (PAD_justPressed(BTN_X) && row == 1 && afocus < npins) {
		memcpy(saved_pins, pins, npins * sizeof(int));
		nsaved = npins;
		moving = true;
	} else if (PAD_justPressed(BTN_A)) {
		if (row == 0 && cfocus < ncards) {
			Entry* e = cards[cfocus].entry;
			readyResume(e);
			resume.should_resume = resume.can_resume;
			MenuTabs_markHomeLaunch();
			launch_row = 0, launch_tile = 0;
			saveFocus();
			Entry_open(e);
		} else if (row == 1) {
			launch_row = 1, launch_tile = afocus;
			if (afocus < npins)
				openApp(pins[afocus], dirty);
			else {
				buildLibrary();
				LIB_PLATE_RESET();
				lib = true;
				lfocus = ltop = 0;
			}
		}
		*dirty = true;
		return HOMEBOS_HANDLED;
	} else
		return HOMEBOS_UNHANDLED;
	*dirty = true;
	return HOMEBOS_HANDLED;
}

void HomeBos_quit(void) {
	freeCards();
	BOS_quit();
	built = false;
}

// ---- สลับเกม (DESIGN.md 6.5): the เกม cover carousel over the open games ----
static int sw_last_sel = -1, sw_last_count = -1;
static float sw_shift, sw_vel; // where the centred card is drawn (0: in the middle) and its speed
static uint32_t sw_start, sw_last; // moving (non-zero) / the last step's time

static void switcherCard(SDL_Surface* s, const BosSwitchCard* c, SDL_Rect b, int r, float a, int cw, int ch) {
	SDL_Surface* pic = NULL;
	HomeArtState st = HomeArt_continue(c->path, c->preview[0] ? c->preview : NULL, cw, ch, BOS_px(CAR_COVERS.r), &pic);
	if (st == HOMEART_LOADING)
		pending = true;
	if (st == HOMEART_READY && pic) {
		carPic(s, pic, b, a);
	} else {
		BOS_rrect(s, b.x, b.y, b.w, b.h, r, over(BOS_theme()->surface, a));
		int ic = b.h / 3;
		BOS_icon(s, "game", BOS_C_TEXTOFF, a, b.x + (b.w - ic) / 2, b.y + (b.h - ic) / 2, ic);
	}
}

void BosSwitcher_render(SDL_Surface* s, const BosSwitchCard* const cards[5], int sel, int count, bool playing,
						time_t saved_at, bool from_game) {
	pending = false;
	car_tex_made = 0;
	// a step of one (either way round) glides the row on (the spring); anything else (a removal, a reopen) just cuts
	if (count != sw_last_count)
		sw_start = 0, sw_shift = 0, sw_vel = 0;
	else if (sel != sw_last_sel && count > 1) {
		int d = count == 2 ? (sel > sw_last_sel ? 1 : count - 1) : ((sel - sw_last_sel) % count + count) % count;
		if (d == 1 || d == count - 1) {
			sw_shift += d == 1 ? 1.0f : -1.0f; // the new centre is drawn where it was, and glides to the middle
			if (!sw_start)
				sw_vel = 0, sw_last = 0;
			sw_start = 1;
		} else
			sw_start = 0, sw_shift = 0, sw_vel = 0;
	}
	sw_last_sel = sel, sw_last_count = count;
	springStep(&sw_shift, &sw_vel, &sw_last, &sw_start, 0);

	// while the row glides, only its rows are drawn (the caption and the rest change with the selection: a key)
	static int band_y, band_h;
	uint32_t key = BOS_keyMix(BOS_keyMix(BOS_keyMix(BOS_keyMix(31, sel), count), (uint32_t)(time(NULL) / 60)), from_game);
	bool part = BOS_partialBegin(s, key, sw_start != 0 && band_h > 0, band_y, band_h);
	SDL_FillRect(s, NULL, BOS_map(s, BOS_theme()->bg));
	BOS_statusBar(s, I18N_text("Switch game"));
	char sub[96];
	snprintf(sub, sizeof(sub), I18N_text(count == 1 ? "%d game · Recent first" : "%d games · Recent first"), count);
	int top = BOS_px(BOS_BAR_H);
	top += BOS_largeTitle(s, top, I18N_text("Open games"), sub);

	BosHint r[] = {{"A", I18N_text("Play this game")}, {"B", I18N_text(from_game ? "Back to game" : "Back")}, {"X", I18N_text("Close")}};
	if (count <= 0) {
		const char* t = I18N_text("No open games");
		BOS_text(s, t, BOS_FS_BODY, 400, BOS_C_TEXT2, 1, (s->w - BOS_textW(t, BOS_FS_BODY, 400)) / 2, top + BOS_px(120));
		BOS_hintBar(s, r + 1, 1, NULL, 0);
		BOS_partialEnd(s);
		return;
	}

	// เกม's cover carousel (§6.3): cards[2] is the selected one, the others 1 and 2 steps either way
	int cw = BOS_px(CAR_COVERS.cw), ch = BOS_px(CAR_COVERS.ch);
	if (cards[2]) { // the cover tone (DESIGN 5.13): the selected card's picture
		SDL_Surface* fp = NULL;
		HomeArt_continue(cards[2]->path, cards[2]->preview[0] ? cards[2]->preview : NULL, cw, ch, BOS_px(CAR_COVERS.r), &fp);
		uint32_t c = toneOf(cards[2]->preview[0] ? cards[2]->preview : cards[2]->path, fp);
		if (c)
			toneTarget(c);
	}
	toneDraw(s, top + ch / 2, ch * 2, 0.45f);
	float pos = 2 - sw_shift;
	int order[5], no = carOrder(pos, 0, 4, order, 5);
	for (int k = 0; k < no; k++) {
		int i = order[k], rr;
		if (!cards[i])
			continue;
		float a, d = i - pos;
		SDL_Rect b = carBox(&CAR_COVERS, s->w / 2, top, d, &rr, &a);
		switcherCard(s, cards[i], b, rr, a, cw, ch);
		if (fabsf(d) < 0.001f && !sw_start)
			carRing(s, b, rr); // last (DESIGN 1: draw order)
	}
	band_y = top - 2 * BOS_px(BOS_RING), band_h = ch + 4 * BOS_px(BOS_RING);
	if (part) {
		BOS_partialEnd(s);
		toneClear(s);
		return;
	}

	// caption: name; "<console> · บันทึกเมื่อ <time>" and the กำลังเล่น pill
	const BosSwitchCard* c = cards[2];
	int y = top + ch + BOS_px(14);
	char name[256];
	centredName(s, c->name, BOS_FS_BODY, 600, BOS_C_TEXT, 1, y);
	y += BOS_lineH(BOS_FS_BODY) + BOS_px(4);
	char tag[32], meta[160];
	tagOf(c->path, tag, sizeof(tag));
	if (saved_at > 0) {
		char t[16], saved[96];
		time_t now = time(NULL);
		struct tm a = *localtime(&saved_at), b = *localtime(&now);
		strftime(t, sizeof(t), a.tm_yday == b.tm_yday && a.tm_year == b.tm_year ? "%H:%M" : "%d/%m %H:%M", &a);
		snprintf(saved, sizeof(saved), I18N_text("Saved at %s"), t);
		snprintf(meta, sizeof(meta), tag[0] ? "%s · %s" : "%s%s", tag, saved);
	} else
		snprintf(meta, sizeof(meta), "%s", tag);
	const char* pl = I18N_text("Playing");
	int mw = BOS_textW(meta, BOS_FS_SMALL, 400), pw = playing ? (meta[0] ? BOS_px(16) : 0) + pillW(pl, false) : 0;
	int x = (s->w - mw - pw) / 2, cy = y + BOS_px(22);
	BOS_textMid(s, meta, BOS_FS_SMALL, 400, BOS_C_TEXT2, 1, x, cy);
	if (playing)
		pill(s, x + mw + (meta[0] ? BOS_px(16) : 0), cy, pl, 0);

	BOS_hintBar(s, r, 3, NULL, 0);
	BOS_partialEnd(s);
	toneClear(s);
}

bool BosSwitcher_animating(void) {
	return pending || sw_start != 0 || BOS_marqueeActive() || toneMoving();
}

#include "vidcover.inc"
// X on a game (§5.7 "The star", v3 2026-12-09, board design/round2/v3-Star): the sound at once (BOS_SFX_FAV / UNFAV).
// Put in, 1.3 s: the page dims, a big gold star spins in past its size and settles, a ring of light races out, 22
// small stars burst and fall, the star pulses, then flies down into the game's card and a small ring pings there.
// Taken out, 1.0 s: the star comes up out of the card, darkens, shakes and cracks, then breaks into six shards that
// fall, turning grey, behind a white flash. Blocking. GPU sprites over the page, which is not drawn again; the
// pictures are white (tinted when drawn) and made once.
static SDL_Surface* filledStar(int S, uint32_t rgb) {
	SDL_Surface* o = SDL_CreateRGBSurfaceWithFormat(0, S, S, 32, SDL_PIXELFORMAT_ARGB8888);
	if (!o)
		return NULL;
	float px[10], py[10], R = S * 0.48f, r = R * 0.45f, c = S / 2.0f;
	for (int i = 0; i < 10; i++) {
		float a = -(float)M_PI / 2 + i * (float)M_PI / 5, k = i % 2 ? r : R;
		px[i] = c + cosf(a) * k, py[i] = c + 0.04f * S + sinf(a) * k; // a touch low: its weight sits in the middle
	}
	for (int y = 0; y < S; y++) {
		uint32_t* row = (uint32_t*)((uint8_t*)o->pixels + y * o->pitch);
		for (int x = 0; x < S; x++) {
			float qx = x + 0.5f, qy = y + 0.5f, dmin = 1e9f;
			bool inside = false;
			for (int i = 0, j = 9; i < 10; j = i++) {
				if ((py[i] > qy) != (py[j] > qy) && qx < (px[j] - px[i]) * (qy - py[i]) / (py[j] - py[i]) + px[i])
					inside = !inside;
				float ex = px[i] - px[j], ey = py[i] - py[j], wx = qx - px[j], wy = qy - py[j];
				float t = (wx * ex + wy * ey) / (ex * ex + ey * ey);
				t = t < 0 ? 0 : t > 1 ? 1 : t;
				float dx = wx - t * ex, dy = wy - t * ey, d = dx * dx + dy * dy;
				if (d < dmin)
					dmin = d;
			}
			float dd = sqrtf(dmin), cov = inside ? 0.5f + dd : 0.5f - dd;
			cov = cov < 0 ? 0 : cov > 1 ? 1 : cov;
			row[x] = cov > 0 ? ((uint32_t)(cov * 255) << 24) | (rgb & 0xFFFFFF) : 0;
		}
	}
	return o;
}

// a soft round glow in rgb, S x S: strongest in the middle, nothing at the edge
static SDL_Surface* glowDisc(int S, uint32_t rgb) {
	SDL_Surface* o = SDL_CreateRGBSurfaceWithFormat(0, S, S, 32, SDL_PIXELFORMAT_ARGB8888);
	if (!o)
		return NULL;
	float c = S / 2.0f;
	for (int y = 0; y < S; y++) {
		uint32_t* row = (uint32_t*)((uint8_t*)o->pixels + y * o->pitch);
		for (int x = 0; x < S; x++) {
			float d = sqrtf((x + 0.5f - c) * (x + 0.5f - c) + (y + 0.5f - c) * (y + 0.5f - c)) / c, k = d < 1 ? 1 - d : 0;
			row[x] = ((uint32_t)(k * k * 255) << 24) | (rgb & 0xFFFFFF);
		}
	}
	return o;
}

// a thin white ring S x S, line `w` px, smooth at both edges
static SDL_Surface* ringPic(int S, float w) {
	SDL_Surface* o = SDL_CreateRGBSurfaceWithFormat(0, S, S, 32, SDL_PIXELFORMAT_ARGB8888);
	if (!o)
		return NULL;
	float c = S / 2.0f, R = c - w / 2 - 1;
	for (int y = 0; y < S; y++) {
		uint32_t* row = (uint32_t*)((uint8_t*)o->pixels + y * o->pitch);
		for (int x = 0; x < S; x++) {
			float d = fabsf(sqrtf((x + 0.5f - c) * (x + 0.5f - c) + (y + 0.5f - c) * (y + 0.5f - c)) - R);
			float k = w / 2 + 0.5f - d;
			k = k < 0 ? 0 : k > 1 ? 1 : k;
			row[x] = ((uint32_t)(k * 255) << 24) | 0xFFFFFF;
		}
	}
	return o;
}

// one of six pieces of the star: the part of it between angles i*60 and (i+1)*60 degrees about its middle
static SDL_Surface* shardPic(SDL_Surface* star, int i) {
	int S = star->w;
	SDL_Surface* o = SDL_CreateRGBSurfaceWithFormat(0, S, S, 32, SDL_PIXELFORMAT_ARGB8888);
	if (!o)
		return NULL;
	float c = S / 2.0f, a0 = i * (float)M_PI / 3 - (float)M_PI / 2 + 0.3f;
	for (int y = 0; y < S; y++) {
		uint32_t *src = (uint32_t*)((uint8_t*)star->pixels + y * star->pitch), *dst = (uint32_t*)((uint8_t*)o->pixels + y * o->pitch);
		for (int x = 0; x < S; x++) {
			float a = atan2f(y + 0.5f - c, x + 0.5f - c) - a0;
			while (a < 0)
				a += 2 * (float)M_PI;
			dst[x] = a < (float)M_PI / 3 ? src[x] : 0;
		}
	}
	return o;
}

#define STAR_SPARKS 22
#define STAR_SHARDS 6
typedef struct {
	SDL_Surface *star, *glow, *ring, *dot, *shard[STAR_SHARDS];
	SDL_Texture *tstar, *tglow, *tring, *tdot, *tshard[STAR_SHARDS];
	int S;
} StarPics;

static void starPicsFree(StarPics* p) {
	SDL_Surface* all[4 + STAR_SHARDS] = {p->star, p->glow, p->ring, p->dot};
	for (int i = 0; i < STAR_SHARDS; i++)
		all[4 + i] = p->shard[i];
	for (int i = 0; i < 4 + STAR_SHARDS; i++)
		if (all[i]) {
			PLAT_freeSurfaceTexture(all[i]);
			SDL_FreeSurface(all[i]);
		}
	memset(p, 0, sizeof(*p));
}

static bool starPicsMake(StarPics* p, int S) {
	if (p->S == S && p->tstar)
		return true;
	starPicsFree(p);
	p->S = S;
	p->star = filledStar(S, 0xFFFFFF), p->glow = glowDisc(S, 0xFFFFFF), p->ring = ringPic(S, (float)BOS_px(8));
	p->dot = SDL_CreateRGBSurfaceWithFormat(0, 4, 4, 32, SDL_PIXELFORMAT_ARGB8888);
	if (!p->star || !p->glow || !p->ring || !p->dot)
		return false;
	SDL_FillRect(p->dot, NULL, 0xFF000000);
	p->tstar = PLAT_textureForSurface(p->star), p->tglow = PLAT_textureForSurface(p->glow);
	p->tring = PLAT_textureForSurface(p->ring), p->tdot = PLAT_textureForSurface(p->dot);
	for (int i = 0; i < STAR_SHARDS; i++) {
		p->shard[i] = shardPic(p->star, i);
		p->tshard[i] = p->shard[i] ? PLAT_textureForSurface(p->shard[i]) : NULL;
	}
	return p->tstar && p->tglow && p->tring && p->tdot;
}

static void starPicsDrop(StarPics* p) { // this frame's sprites of all of them
	SDL_Texture* all[4] = {p->tstar, p->tglow, p->tring, p->tdot};
	for (int i = 0; i < 4; i++)
		PLAT_spriteRemove(all[i]);
	for (int i = 0; i < STAR_SHARDS; i++)
		PLAT_spriteRemove(p->tshard[i]);
}

// a picture w across centred at (cx, cy), tinted rgb, turned deg degrees
static void starSprite(SDL_Texture* t, float cx, float cy, float w, float a, uint32_t rgb, float deg) {
	if (!t || w < 1 || a <= 0.004f)
		return;
	SDL_Color c = {(rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, 255};
	int iw = (int)w;
	PLAT_spriteAddTurned(t, &(SDL_Rect){(int)cx - iw / 2, (int)cy - iw / 2, iw, iw}, (Uint8)(255 * (a > 1 ? 1 : a)), c, deg);
}

static float clamp01(float v) {
	return v < 0 ? 0 : v > 1 ? 1 : v;
}

static uint32_t mixRgb(uint32_t a, uint32_t b, float k) {
	int r = (int)(((a >> 16) & 255) + (((int)(b >> 16) & 255) - (int)((a >> 16) & 255)) * k);
	int g = (int)(((a >> 8) & 255) + (((int)(b >> 8) & 255) - (int)((a >> 8) & 255)) * k);
	int l = (int)((a & 255) + (((int)b & 255) - (int)(a & 255)) * k);
	return (uint32_t)(r << 16 | g << 8 | l);
}

#define STAR_GOLD 0xFFD60A
static void starPop(SDL_Rect at, bool added) {
	BOS_sfx(added ? BOS_SFX_FAV : BOS_SFX_UNFAV); // with the star, not after it
	int ms = BOS_motionMs(added ? 1300 : 1000);
	SDL_Surface* scr = GFX_getScreen();
	if (ms <= 0 || !scr)
		return;
	static StarPics P;
	if (!starPicsMake(&P, BOS_px(300)))
		return;
	float S = (float)P.S, W = (float)scr->w, H = (float)scr->h;
	float cx = W / 2, cy = H / 2 - BOS_px(12); // the middle of the screen
	float kx = at.w > 0 ? at.x + at.w / 2.0f : cx, ky = at.h > 0 ? at.y + at.h / 2.0f : cy; // the game's card
	// the sparks: a fixed spread (the same burst every time), 4 colours
	static const uint32_t spark_rgb[4] = {STAR_GOLD, 0xFFF2A8, 0xFF9F0A, 0xFFFFFF};
	float sa[STAR_SPARKS], sv[STAR_SPARKS], ss[STAR_SPARKS], sg[STAR_SPARKS];
	uint32_t seed = 12345;
	for (int i = 0; i < STAR_SPARKS; i++) {
		seed = seed * 1103515245u + 12345u;
		float r1 = (seed >> 8 & 0xFFFF) / 65535.0f;
		seed = seed * 1103515245u + 12345u;
		float r2 = (seed >> 8 & 0xFFFF) / 65535.0f;
		sa[i] = i * 2 * (float)M_PI / STAR_SPARKS + r1 * 0.4f, sv[i] = BOS_px(240) + r2 * BOS_px(260);
		ss[i] = BOS_px(26) + r1 * BOS_px(36), sg[i] = r2;
	}
	uint32_t t0 = SDL_GetTicks();
	for (;;) {
		float t = clamp01((float)(SDL_GetTicks() - t0) / (float)ms);
		starPicsDrop(&P);
		if (added) {
			float dim = t < 0.12f ? t / 0.12f : t < 0.75f ? 1 : 1 - (t - 0.75f) / 0.25f;
			starSprite(P.tdot, W / 2, H / 2, W > H ? W + 8 : H + 8, 0.55f * dim, 0, 0); // the page dims
			float ga = t < 0.7f ? clamp01(t / 0.15f) : clamp01(1 - (t - 0.7f) / 0.15f);
			starSprite(P.tglow, cx, cy, S * 2.3f, 0.65f * ga, 0xFFC828, 0);
			if (t > 0.12f && t < 0.6f) { // the ring of light races out
				float k = (t - 0.12f) / 0.48f;
				starSprite(P.tring, cx, cy, S * (0.3f + 2.3f * BOS_easeOut3(k)), 1 - k, STAR_GOLD, 0);
			}
			float k = (t - 0.12f) / 0.7f; // the burst: out fast, falling, smaller, turning
			if (k > 0 && k < 1)
				for (int i = 0; i < STAR_SPARKS; i++) {
					float d = BOS_easeOut3(k) * sv[i];
					starSprite(P.tstar, cx + cosf(sa[i]) * d, cy + sinf(sa[i]) * d + BOS_px(240) * k * k * sg[i],
							   ss[i] * (1 - 0.5f * k), 1 - k, spark_rgb[i & 3], (sa[i] + k * 6) * 57.3f);
				}
			float x = cx, y = cy, w, deg = 0;
			if (t < 0.25f) { // spins in past its size
				float q = t / 0.25f;
				w = S * BOS_easeBack(q, 1.6f), deg = -216 * (1 - BOS_easeOut3(q));
			} else if (t < 0.72f) { // a pulse that dies away
				float q = (t - 0.25f) / 0.47f;
				w = S * (1 + 0.06f * sinf((t - 0.25f) * 40) * (1 - q));
			} else { // down into the game's card, turning once
				float q = BOS_easeOut3(clamp01((t - 0.72f) / 0.21f));
				x = cx + (kx - cx) * q, y = cy + (ky - cy) * q, w = S + (S * 0.12f - S) * q, deg = 360 * q;
			}
			if (t < 0.93f)
				starSprite(P.tstar, x, y, w, 1, STAR_GOLD, deg);
			if (t > 0.2f && t < 0.72f) // a glint on its upper left
				starSprite(P.tstar, x - w * 0.22f, y - w * 0.24f, w * 0.18f, 0.9f * (1 - (t - 0.2f) / 0.52f), 0xFFFBE0, 20);
			if (t >= 0.9f) { // it lands: a small ring pings on the card
				float q = (t - 0.9f) / 0.1f;
				starSprite(P.tring, kx, ky, S * (0.15f + 0.45f * q), 1 - q, STAR_GOLD, 0);
				starSprite(P.tglow, kx, ky, S * 0.6f, 0.6f * (1 - q), 0xFFC828, 0);
			}
		} else {
			float dim = t < 0.15f ? t / 0.15f : t > 0.8f ? 1 - (t - 0.8f) / 0.2f : 1;
			starSprite(P.tdot, W / 2, H / 2, W > H ? W + 8 : H + 8, 0.45f * dim, 0, 0);
			if (t < 0.35f) { // up out of the card, darker, a shake, cracks
				float q = t / 0.35f, m = BOS_easeOut3(clamp01(q * 1.6f));
				float x = kx + (cx - kx) * m, y = ky + (cy - ky) * m, w = S * (0.12f + (0.85f - 0.12f) * m);
				if (q > 0.6f)
					x += sinf(q * 90) * BOS_px(12) * (q - 0.6f) / 0.4f;
				uint32_t col = q > 0.6f ? mixRgb(STAR_GOLD, 0xC9A800, (q - 0.6f) / 0.4f) : STAR_GOLD;
				if (q < 0.75f)
					starSprite(P.tstar, x, y, w, 1, col, 0);
				else { // the cracks open: the six pieces a hair apart
					float gap = BOS_px(4) * (q - 0.75f) / 0.25f;
					for (int i = 0; i < STAR_SHARDS; i++) {
						float a = i * (float)M_PI / 3 - (float)M_PI / 2 + 0.3f + (float)M_PI / 6;
						starSprite(P.tshard[i], x + cosf(a) * gap, y + sinf(a) * gap, w, 1, col, 0);
					}
				}
			} else { // the pieces fall, turning grey; a white flash where it broke
				float q = (t - 0.35f) / 0.65f, w = S * 0.85f;
				uint32_t col = mixRgb(0xC9A800, 0x78787C, clamp01(q * 2));
				for (int i = 0; i < STAR_SHARDS; i++) {
					float a = i * (float)M_PI / 3 - (float)M_PI / 2 + 0.3f + (float)M_PI / 6, spin = (i & 1 ? 1 : -1) * (0.6f + 0.15f * i);
					float x = cx + cosf(a) * q * BOS_px(240), y = cy + (sinf(a) - 0.6f) * q * BOS_px(160) + BOS_px(760) * q * q;
					// each piece turns about its own middle, not the star's: the picture turns about the star's
					// middle, so it is moved back by where that carries the piece's middle
					float th = spin * q * 2.6f, mx = cosf(a) * w * 0.2f, my = sinf(a) * w * 0.2f;
					x += mx - (cosf(th) * mx - sinf(th) * my), y += my - (sinf(th) * mx + cosf(th) * my);
					starSprite(P.tshard[i], x, y, w, 1 - q, col, th * 57.3f);
				}
				if (q < 0.4f)
					starSprite(P.tglow, cx, cy, BOS_px(40) + BOS_px(240) * q, 0.6f * (1 - q / 0.4f), 0xFFFFFF, 0);
			}
		}
		PLAT_GPU_Flip();
		if (t >= 1)
			break;
	}
	starPicsDrop(&P);
}

#include "bos_games.inc"
#include "random_bos.inc"

// ---- ปุ่มพิเศษ (DESIGN.md §6.9b) ----

// the status bar's left label: the page's name, or in pick mode the primary pill "เลือกให้" and what is being set
static void barTitle(SDL_Surface* s, const char* title) {
	if (!pick_kind) {
		BOS_statusBar(s, title);
		return;
	}
	BOS_statusBar(s, NULL);
	int cy = BOS_px(BOS_BAR_H) / 2, x = BOS_px(BOS_BAR_PAD);
	const char* pl = I18N_text("Pick for");
	int ph = BOS_px(40), pw = BOS_textW(pl, 26, 700) + 2 * BOS_px(14);
	BOS_rrect(s, x, cy - ph / 2, pw, ph, BOS_px(12), BOS_theme()->primary);
	BOS_textMid(s, pl, 26, 700, 0xFFFFFF, 1, x + BOS_px(14), cy);
	BOS_textMid(s, pick_title, BOS_FS_SMALL, 600, BOS_C_TEXT, 1, x + pw + BOS_px(14), cy);
}

// back to Settings with the answer (value NULL: cancelled); Settings reopens on the key's popup
static void pickDone(const char* value, const char* label) {
	char r[MAX_PATH * 2 + 64];
	if (value)
		snprintf(r, sizeof(r), "%s\tset\t%s\t%s", pick_slot, value, label ? label : "");
	else
		snprintf(r, sizeof(r), "%s\tcancel", pick_slot);
	BosKeys_writeFile(BOS_PICK_RESULT_PATH, r);
	unlink(BOS_PICK_PATH);
	pick_kind = PICK_NONE;
	lib = false;
	bg_step2 = false;
	if (!built)
		build();
	int i = findApp("Settings");
	if (i >= 0 && apps[i].path[0])
		openPakInPlace(apps[i].path);
}

// a pick Settings asked for (/tmp/bos_pick): starts on its screen; true while picking
bool BosPick_poll(bool* dirty) {
	if (pick_kind)
		return true;
	if (access(BOS_PICK_PATH, F_OK) != 0)
		return false;
	char line[MAX_PATH];
	BosKeys_readFile(BOS_PICK_PATH, line, sizeof(line));
	char* k = strchr(line, '\t');
	char* t = k ? strchr(k + 1, '\t') : NULL;
	if (!k || !t) {
		unlink(BOS_PICK_PATH);
		return false;
	}
	*k = *t = '\0';
	snprintf(pick_slot, sizeof(pick_slot), "%s", line);
	snprintf(pick_title, sizeof(pick_title), "%s", t + 1);
	pick_kind = !strcmp(k + 1, "app") ? PICK_APP : !strcmp(k + 1, "console") ? PICK_CONSOLE : PICK_GAME;
	while (stack->count > 1)
		closeDirectory();
	if (pick_kind == PICK_APP) {
		GameList_openTab(MENU_TAB_HOME, dirty);
		if (!built)
			build();
		buildLibrary();
		lib = true;
		lfocus = ltop = 0;
	} else {
		GameList_openTab(MENU_TAB_CONSOLES, dirty);
		bg_step2 = false;
	}
	*dirty = true;
	return true;
}

// an action keymon left (/tmp/bos_action): 0 none, 1 run, 2 the caller opens the Game Switcher
int BosAction_poll(bool* dirty) {
	if (access(BOS_ACTION_PATH, F_OK) != 0)
		return 0;
	char v[BOS_KEY_VAL];
	BosKeys_readFile(BOS_ACTION_PATH, v, sizeof(v));
	unlink(BOS_ACTION_PATH);
	unlink(BOS_LEAVE_PATH); // the app keymon asked to leave has left (one with its own SIGTERM handler never took it)
	if (pick_kind || !v[0])
		return 0;
	*dirty = true;
	if (!strcmp(v, "sys:switcher")) {
		GameSwitcher_resetSelection();
		return 2;
	}
	while (stack->count > 1)
		closeDirectory();
	if (!built)
		build();
	lib = false;
	rndClose();
	if (!strcmp(v, "sys:home")) {
		GameList_openTab(MENU_TAB_HOME, dirty);
	} else if (!strcmp(v, "sys:random")) {
		GameList_openTab(MENU_TAB_HOME, dirty);
		rndOpen();
	} else if (!strncmp(v, "app:", 4)) {
		int i = findApp(v + 4);
		if (i >= 0)
			openApp(i, dirty);
	} else if (!strncmp(v, "console:", 8)) {
		GameList_openTab(MENU_TAB_CONSOLES, dirty);
		if (!bg_built)
			bgBuild();
		for (int i = 0; i < bg_ncons; i++)
			if (!strcmp(bg_cons[i].path, v + 8)) {
				bg_sel = i;
				bg_pos = (float)i;
				bg_start = 0;
				bg_games_for = -1;
				bg_step2 = true;
			}
	} else if (!strncmp(v, "game:", 5) && exists(v + 5)) {
		Entry* e = Entry_new(v + 5, ENTRY_ROM);
		if (e) {
			readyResume(e);
			resume.should_resume = resume.can_resume;
			Entry_open(e);
			Entry_free(e);
		}
	}
	return 1;
}

// ---- the app loading scene (DESIGN 5.13 "App loading scene"): every app (a pak) starts through it ----
// Blocking, like the game's. The focused tile grows from where it was (from, else a tile's size in the middle) to
// fill the screen, its colour going from the focus colour to bg; the icon rides to the middle and grows to 128 in the
// app's colour; the name, "กำลังเปิด…" and the bar's empty track come in. Ends on that frame, presented twice (both
// sides of the screen hold it) and left up: the app carries on from it (it reads the colours from
// /tmp/bos_launch_scene). Reduced motion: it fades in. False: ภาพเคลื่อนไหว ปิด.
static float sceneOut3(float t) { // out-cubic
	t = t < 0 ? 0 : t > 1 ? 1 : t;
	float v = 1 - t;
	return 1 - v * v * v;
}
static float sceneSmooth(float t) {
	t = t < 0 ? 0 : t > 1 ? 1 : t;
	return t * t * (3 - 2 * t);
}
bool HomeBos_appScene(SDL_Surface* s, const char* pak, const SDL_Rect* from) {
	int m = BOS_motionMs(340);
	if (m <= 0 || !s || !pak)
		return false;
	vcStop(); // a video cover's ffmpeg must not outlive the launcher
	bool full = m >= 340;
	const BosApp* app = NULL;
	if (!bos_napps)
		BosApps_build();
	for (int i = 0; i < bos_napps && !app; i++)
		if (bos_apps[i].kind == BOS_APP_KIND_PAK && !strcmp(bos_apps[i].path, pak))
			app = &bos_apps[i];
	char name[96];
	if (app)
		snprintf(name, sizeof(name), "%s", I18N_text(app->name));
	else { // a pak that is not one of the apps: its folder's name
		const char* b = strrchr(pak, '/');
		snprintf(name, sizeof(name), "%s", b ? b + 1 : pak);
		char* dot = strrchr(name, '.');
		if (dot && !strcasecmp(dot, ".pak"))
			*dot = '\0';
	}
	const char* icon = app ? app->icon : "box";
	const BosTheme* th = BOS_theme();
	uint32_t col = BOS_iconColor(app ? app->color : BOS_C_SECONDARY) & 0xFFFFFF, bg = th->bg & 0xFFFFFF;
	uint32_t track = th->surface2 & 0xFFFFFF;
	SDL_Surface* page = full ? GFX_captureRendererToSurface() : NULL; // the page as it is (with its sprites)
	SDL_Surface* page32 = page ? SDL_ConvertSurfaceFormat(page, s->format->format, 0) : NULL;
	if (page)
		SDL_FreeSurface(page);
	int sw = s->w, sh = s->h, isz = BOS_px(128), icy = BOS_px(300);
	int ic0 = (int)(BOS_px(BOS_ICON) * BOS_FOCUS_SCALE + 0.5f);
	SDL_Rect a0 = from && from->w > 0 ? *from : (SDL_Rect){sw / 2 - ic0, sh / 2 - ic0, ic0 * 2, ic0 * 2};
	int r0 = (int)(BOS_px(BOS_TILE_RADIUS) * BOS_FOCUS_SCALE + 0.5f);
	char nm[128];
	BOS_fit(name, 40, 700, sw - 4 * BOS_px(BOS_PAGE_PAD), nm, sizeof(nm));
	const char* sub = I18N_text("Opening…");
	FILE* f = fopen("/tmp/bos_launch_scene.part", "w"); // the app draws the same frame first: colours, name, words
	if (f) {
		fprintf(f, "%06X %06X %06X\n%s\n%s\n%s\n", bg, col, track, nm, sub, icon);
		fclose(f);
		rename("/tmp/bos_launch_scene.part", "/tmp/bos_launch_scene");
	}
	int tw = BOS_px(400), tx = (sw - tw) / 2;
	float grow = full ? 0.3f : 0, w0 = full ? 0.18f : 0, wd = full ? 0.15f : m / 1000.0f, total = full ? m / 1000.0f : wd;
	PLAT_spritesClear();
	uint32_t t0 = SDL_GetTicks();
	for (int last = 0; last < 2;) { // the last frame twice: both sides of the screen hold it
		float e = (SDL_GetTicks() - t0) / 1000.0f;
		if (e >= total)
			e = total, last++;
		float u = full ? sceneOut3(e / grow) : 1, c = full ? sceneSmooth(e / grow) : 1;
		float wa = sceneSmooth((e - w0) / wd); // the words (reduced motion: the whole scene) coming in
		GFX_startFrame();
		if (full) {
			if (u < 1 && page32)
				SDL_BlitSurface(page32, NULL, s, NULL);
			SDL_Rect r = {(int)(a0.x + (0 - a0.x) * u), (int)(a0.y + (0 - a0.y) * u), (int)(a0.w + (sw - a0.w) * u),
						  (int)(a0.h + (sh - a0.h) * u)};
			int rad = (int)(r0 * (1 - u));
			if (u >= 1)
				SDL_FillRect(s, NULL, SDL_MapRGBA(s->format, (bg >> 16) & 255, (bg >> 8) & 255, bg & 255, 255));
			else
				BOS_rrect(s, r.x, r.y, r.w, r.h, rad, mixRGB(th->focus & 0xFFFFFF, bg, c));
			float cx = a0.x + a0.w / 2.0f, cy = a0.y + a0.h / 2.0f;
			cx += (sw / 2.0f - cx) * u, cy += (icy - cy) * u;
			int sz = (int)(ic0 + (isz - ic0) * u + 0.5f);
			if (c < 1)
				BOS_icon(s, icon, th->onfocus, 1 - c, (int)(cx - sz / 2.0f), (int)(cy - sz / 2.0f), sz);
			if (c > 0)
				BOS_icon(s, icon, col, c, (int)(cx - sz / 2.0f), (int)(cy - sz / 2.0f), sz);
		} else { // reduced motion: the whole scene fades in over the page as it is
			if (page32)
				SDL_BlitSurface(page32, NULL, s, NULL);
			else
				SDL_FillRect(s, NULL, SDL_MapRGBA(s->format, (bg >> 16) & 255, (bg >> 8) & 255, bg & 255, 255));
			BOS_icon(s, icon, col, 1, sw / 2 - isz / 2, icy - isz / 2, isz);
		}
		if (wa > 0) {
			BOS_text(s, nm, 40, 700, BOS_C_TEXT, wa, (sw - BOS_textW(nm, 40, 700)) / 2, BOS_px(430));
			BOS_text(s, sub, 26, 400, BOS_C_TEXT2, wa, (sw - BOS_textW(sub, 26, 400)) / 2, BOS_px(488));
			BOS_rrect(s, tx, BOS_px(552), tw, BOS_px(8), BOS_px(4), mixRGB(bg, track, wa));
		}
		GFX_flip(s);
	}
	if (page32)
		SDL_FreeSurface(page32);
	return true;
}

// ---- the game loading scene (DESIGN 5.13): every game starts through it ----
// Blocking, like BOS_launchOut. The screen as it was (with its sprites) is kept as a picture and dims away while the
// game's cover, whole at its own shape and sharp, grows from where it was (from, else the middle) to fill the screen
// exactly (a cover of another shape: full height, the sides a blurred, dark copy of itself); at the bottom a shade with
// the name, "<console> · กำลังเปิดเกม…" and a bar. At the end it zooms in and fades to black. Reduced motion: no
// growing, shorter. False: ภาพเคลื่อนไหว ปิด.
bool HomeBos_launchScene(SDL_Surface* s, const char* rom, const char* name, const SDL_Rect* from) {
	vcStop(); // a video cover's ffmpeg must not outlive the launcher
	int m = BOS_motionMs(1000);
	if (m <= 0 || !s || !rom)
		return false;
	bool full = m >= 1000;
	float grow = full ? 0.4f : 0.15f, outd = full ? 0.4f : 0.3f, total = full ? 1.4f : 0.8f;
	SDL_Texture* snap = NULL;
	SDL_Surface* glass = GFX_captureRendererToSurface();
	if (glass) {
		snap = PLAT_textureFromSurface(glass);
		SDL_FreeSurface(glass);
	}
	SDL_Surface *pic = NULL, *wp = NULL; // the cover, and the screen-filling one with the blurred sides (the worker makes them)
	for (int i = 0; i < 40; i++) {
		bool a = HomeArt_coverFit(rom, s->w, s->h, 0, &pic) == HOMEART_LOADING;
		bool b = HomeArt_cover(rom, s->w, s->h, 0, &wp) == HOMEART_LOADING;
		if (!a && !b)
			break;
		SDL_Delay(10);
	}
	HomeArt_checkAsyncLoaded();
	HomeArt_coverFit(rom, s->w, s->h, 0, &pic); // again: the second lookup may have pushed the first out
	SDL_Surface* cov = pic ? SDL_DuplicateSurface(pic) : NULL; // the cache may drop them: the scene keeps its own
	HomeArt_cover(rom, s->w, s->h, 0, &wp);
	SDL_Surface* wide = wp ? SDL_DuplicateSurface(wp) : NULL;
	uint32_t bg = 0; // the cover's colour, dark (as the pages' tone)
	if (cov && toneOn()) {
		uint32_t t = toneOf(rom, cov), th = BOS_theme()->bg & 0xFFFFFF;
		for (int sh = 0; sh <= 16; sh += 8)
			bg |= (uint32_t)fminf(255, fmaxf(((t >> sh) & 255) * 0.36f, (th >> sh) & 255)) << sh;
	}
	// the shade at the bottom: name 40/700, "<console> · กำลังเปิดเกม…" 26 text2, the bar's track
	int sw = s->w, shh = BOS_px(210), pad = BOS_px(BOS_PAGE_PAD), bx = pad * 2, bwf = sw - 4 * pad, by = BOS_px(178);
	SDL_Surface* shade = SDL_CreateRGBSurfaceWithFormat(0, sw, shh, 32, SDL_PIXELFORMAT_ARGB8888);
	if (shade) {
		SDL_SetSurfaceBlendMode(shade, SDL_BLENDMODE_BLEND);
		for (int y = 0; y < shh; y++) {
			float f = (float)y / shh;
			SDL_FillRect(shade, &(SDL_Rect){0, y, sw, 1}, (uint32_t)(220 * fminf(1, f * 1.6f)) << 24);
		}
		char tag[32], sub[160], nm[256];
		tagOf(rom, tag, sizeof(tag));
		snprintf(sub, sizeof(sub), tag[0] ? "%s · %s" : "%s%s", tag, I18N_text("Opening game…"));
		BOS_fit(name && name[0] ? name : rom, 40, 700, bwf, nm, sizeof(nm));
		BOS_text(shade, nm, 40, 700, BOS_C_TEXT, 1, (sw - BOS_textW(nm, 40, 700)) / 2, BOS_px(70));
		BOS_text(shade, sub, 26, 400, BOS_C_TEXT2, 1, (sw - BOS_textW(sub, 26, 400)) / 2, BOS_px(124));
		BOS_rrect(shade, bx, by, bwf, BOS_px(8), BOS_px(4), BOS_theme()->surface2);
	}
	SDL_Surface* bar = carShape(bwf, BOS_px(8), BOS_px(4), 0, 0x30D158);
	int cw = cov ? cov->w : s->h * 4 / 3, ch = cov ? cov->h : s->h;
	SDL_Rect a1 = {(sw - cw) / 2, (s->h - ch) / 2, cw, ch};
	SDL_Rect a0 = from && from->w > 0 ? *from : (SDL_Rect){(sw - cw / 2) / 2, (s->h - ch / 2) / 2, cw / 2, ch / 2};
	if (from && from->w > 0 && cov) { // from the card's box: the cover's shape inside it
		float k = fminf((float)from->w / cw, (float)from->h / ch);
		a0 = (SDL_Rect){from->x + (from->w - (int)(cw * k)) / 2, from->y + (from->h - (int)(ch * k)) / 2, (int)(cw * k), (int)(ch * k)};
	}
	uint32_t filled = 0xFFFFFFFF;
	uint32_t t0 = SDL_GetTicks();
	for (;;) {
		float e = (SDL_GetTicks() - t0) / 1000.0f;
		if (e > total)
			e = total;
		float u = fminf(1, e / grow), v = 1 - u, g3 = 1 - v * v * v;  // in: out-cubic
		float o = fmaxf(0, (e - (total - outd)) / outd), oz = o * o * (3 - 2 * o); // out: smooth
		float lit = 1 - oz;
		uint32_t c = 0; // the screen under it all: the cover's colour, going black with the rest
		for (int sh = 0; sh <= 16; sh += 8)
			c |= (uint32_t)(((bg >> sh) & 255) * lit) << sh;
		if (c != filled) {
			SDL_FillRect(s, NULL, SDL_MapRGBA(s->format, (c >> 16) & 255, (c >> 8) & 255, c & 255, 255));
			filled = c;
		}
		GFX_startFrame();
		PLAT_spritesClear();
		if (snap && g3 < 1) // the page as it was, dimming away
			PLAT_spriteAddShaded(snap, NULL, &(SDL_Rect){0, 0, sw, s->h}, (Uint8)(255 * (1 - g3)), 255, NULL);
		float z = 1 + 0.25f * oz; // the zoom in at the end, about the middle
		SDL_Rect b = full ? (SDL_Rect){(int)(a0.x + (a1.x - a0.x) * g3), (int)(a0.y + (a1.y - a0.y) * g3),
									   (int)(a0.w + (a1.w - a0.w) * g3), (int)(a0.h + (a1.h - a0.h) * g3)}
						  : a1;
		b = (SDL_Rect){sw / 2 - (int)((sw / 2 - b.x) * z), s->h / 2 - (int)((s->h / 2 - b.y) * z), (int)(b.w * z), (int)(b.h * z)};
		SDL_Texture* wt = wide ? PLAT_textureForSurface(wide) : NULL;
		if (wt && cov) { // the screen-filling picture, its cover part kept on b: the blurred sides come in as it grows
			float kx = (float)b.w / a1.w, ky = (float)b.h / a1.h;
			SDL_Rect wr = {b.x - (int)(a1.x * kx), b.y - (int)(a1.y * ky), (int)(sw * kx), (int)(s->h * ky)};
			PLAT_spriteAddShaded(wt, NULL, &wr, (Uint8)(255 * g3), (Uint8)(255 * lit), NULL);
		}
		SDL_Texture* ct = cov ? PLAT_textureForSurface(cov) : NULL;
		if (ct)
			PLAT_spriteAddShaded(ct, NULL, &b, (Uint8)(255 * (full ? 1 : g3)), (Uint8)(255 * lit), NULL);
		float ka = fminf(1, fmaxf(0, (e - grow * 0.6f) / 0.2f)) * (1 - fminf(1, o * 2)); // the shade: in, then out first
		SDL_Texture* kt = shade ? PLAT_textureForSurface(shade) : NULL;
		if (kt && ka > 0) {
			int y = s->h - shh;
			PLAT_spriteAdd(kt, NULL, &(SDL_Rect){0, y, sw, shh}, (Uint8)(255 * ka), NULL);
			int bw = (int)(bwf * fminf(1, fmaxf(0, (e - grow) / (total - outd - grow))));
			SDL_Texture* bt = bar ? PLAT_textureForSurface(bar) : NULL;
			if (bt && bw > 0)
				PLAT_spriteAdd(bt, &(SDL_Rect){0, 0, bw, bar->h}, &(SDL_Rect){bx, y + by, bw, bar->h}, (Uint8)(255 * ka), NULL);
		}
		GFX_flip(s);
		if (e >= total)
			break;
	}
	PLAT_spritesClear();
	if (snap)
		PLAT_freeTexture(snap);
	GFX_freeSurfaceAndTexture(cov);
	GFX_freeSurfaceAndTexture(wide);
	GFX_freeSurfaceAndTexture(shade);
	GFX_freeSurfaceAndTexture(bar);
	return true;
}
