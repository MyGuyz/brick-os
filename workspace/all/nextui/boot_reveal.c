// boot_reveal.c - the boot wall breaking over Home (DESIGN.md 5.12, board brick-anim).
//
// The Brick has one screen layer: whoever presents last owns it, and an app that closes its window blanks it. So show2
// builds the wall while the system loads (brick_anim.h), and Home itself takes over: it waits under the wall until
// the wall is built (show2 makes BUILT) and HOLD_MS more, then its first frame is the same wall on black, drawn as
// GPU sprites over Home; it tells show2 (READY), which stops drawing and only plays the breaking sound; the wall
// cracks, the pieces fall and the black lifts off Home; then show2 is killed (no window close, so no blank).
// The blocks are the same as brick_anim.h's: three rows, 55x34 units, 9 px gaps, radius 8, 26 px over the name.
#include "boot_reveal.h"

#include "api.h"
#include "config.h"
#include "defines.h"
#include "utils.h"

#include <SDL2/SDL_image.h>
#include <math.h>
#include <stdlib.h>
#include <unistd.h>

#define SPLASH_PATH "/tmp/bos_splash"	   // launch.sh: show2's wall is up
#define BUILT_PATH "/tmp/bos_built"		   // show2: the wall is built
#define READY_PATH "/tmp/bos_boot_ready"   // nextui: Home is taking over (show2 plays the sound)
#define NAME_PIC RES_PATH "/bos/boot_name.png" // the name on clear, whole-screen size
#define HOLD_MS 700	  // the built wall stays this long before it breaks
#define GRACE_MS 60	  // after READY, before Home's first frame: show2 has stopped drawing by then
#define WAIT_MAX_MS 9000 // never wait longer than this for show2
#define CRACK_MS 160
#define BREAK_MS 300
#define LIFT_MS 650 // the black lifts off Home over this, from BREAK_MS
#define END_MS 1500

#define UW 55
#define UH 34
#define GAP 9
#define RAD 8
#define NAME_GAP 26
#define MW (3 * UW + 2 * GAP)
#define MH (3 * UH + 2 * GAP)

typedef struct {
	int col, row, n;
} Block;
static const Block BLOCKS[6] = {{0, 0, 2}, {2, 0, 1}, {0, 1, 1}, {1, 1, 2}, {0, 2, 2}, {2, 2, 1}};
typedef struct {
	float x, y, hw, hh, vx, vy, a, va;
} Piece;

static enum { OFF, WAITING, HANDING, REVEALING } state = OFF;
// ตั้งค่า › หน้าตา › ภาพเคลื่อนไหว (DESIGN.md 5.7): เต็ม breaks the wall; น้อย only fades it off Home; ปิด cuts
static enum { MOTION_FULL, MOTION_LESS, MOTION_OFF } motion;
#define FADE_MS 400 // น้อย, or a press: the wall and the black fade off Home
static Uint32 wait_from, built_at, ready_at, start;
static SDL_Surface *s_long, *s_short, *s_piece, *s_black, *s_name, *s_dust;
static int mx, my, sw, sh;
static Piece pieces[48], dust[46];
static int npieces, ndust;
static uint32_t seed = 0x9E3779B9u;

static float rnd(void) { // -1..1
	seed ^= seed << 13;
	seed ^= seed >> 17;
	seed ^= seed << 5;
	return (seed & 0xFFFFFF) / (float)0x7FFFFF - 1.0f;
}
static float rnd01(void) { return (rnd() + 1) * .5f; }
static int blockW(int n) { return n * UW + (n - 1) * GAP; }

// A white rounded rectangle, anti-aliased (4x4 samples a pixel)
static SDL_Surface* roundSprite(int w, int h, float r) {
	SDL_Surface* s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
	if (!s)
		return NULL;
	Uint32* p = (Uint32*)s->pixels;
	int pitch = s->pitch / 4;
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			int cov = 0;
			for (int sy = 0; sy < 4; sy++)
				for (int sx = 0; sx < 4; sx++) {
					float fx = x + (sx + .5f) / 4, fy = y + (sy + .5f) / 4;
					float cx = fx < r ? r : fx > w - r ? w - r : fx, cy = fy < r ? r : fy > h - r ? h - r : fy;
					float dx = fx - cx, dy = fy - cy;
					if (dx * dx + dy * dy <= r * r)
						cov++;
				}
			p[y * pitch + x] = ((Uint32)(cov * 255 / 16) << 24) | 0xFFFFFFu;
		}
	return s;
}

static SDL_Surface* solid(Uint32 argb) {
	SDL_Surface* s = SDL_CreateRGBSurfaceWithFormat(0, 4, 4, 32, SDL_PIXELFORMAT_ARGB8888);
	if (s)
		SDL_FillRect(s, NULL, argb);
	return s;
}

static void freeAll(void) {
	SDL_Surface** all[] = {&s_long, &s_short, &s_piece, &s_black, &s_name, &s_dust};
	for (int i = 0; i < 6; i++)
		if (*all[i]) {
			GFX_freeSurfaceAndTexture(*all[i]);
			*all[i] = NULL;
		}
}

// The wall's place: NAME_GAP over the name's first lit row
static void prepare(void) {
	s_long = roundSprite(blockW(2), UH, RAD);
	s_short = roundSprite(blockW(1), UH, RAD);
	s_piece = roundSprite(30, 18, 3);
	s_black = solid(0xFF000000u);
	s_dust = solid(0xFFD8D8DEu);
	SDL_Surface* n = IMG_Load(NAME_PIC);
	if (n) {
		s_name = SDL_ConvertSurfaceFormat(n, SDL_PIXELFORMAT_ARGB8888, 0);
		SDL_FreeSurface(n);
	}
	mx = (sw - MW) / 2;
	my = (sh - MH) / 2;
	if (s_name) {
		Uint32* p = (Uint32*)s_name->pixels;
		int pitch = s_name->pitch / 4, top = -1;
		for (int y = 0; y < s_name->h && top < 0; y++)
			for (int x = 0; x < s_name->w; x++)
				if ((p[y * pitch + x] >> 24) > 60) {
					top = y;
					break;
				}
		if (top >= 0)
			my = top + (sh - s_name->h) / 2 - NAME_GAP - MH;
	}
	npieces = ndust = 0;
	for (int k = 0; k < 6; k++) {
		const Block* b = &BLOCKS[k];
		int cols = b->n * 2, w = blockW(b->n);
		for (int i = 0; i < cols; i++)
			for (int j = 0; j < 2 && npieces < 48; j++) {
				float pw = w / (float)cols, ph = UH / 2.0f;
				float x = mx + b->col * (UW + GAP) + i * pw + pw / 2, y = my + b->row * (UH + GAP) + j * ph + ph / 2;
				pieces[npieces++] = (Piece){x, y, pw / 2 - .5f, ph / 2 - .5f, (x - (mx + MW / 2.0f)) * .6f + rnd() * 80,
											-180 - rnd01() * 260, rnd01() * 6.28f, rnd() * 9};
			}
	}
	for (int i = 0; i < 46; i++)
		dust[ndust++] = (Piece){mx + rnd01() * MW, my + rnd01() * MH, 1 + rnd01() * 2, 0, rnd() * 210, -rnd01() * 380, 0, 0};
}

static void sprite(SDL_Surface* s, int x, int y, int w, int h, float a) {
	if (!s || a <= 0 || w <= 0 || h <= 0)
		return;
	SDL_Texture* t = PLAT_textureForSurface(s);
	if (t)
		PLAT_spriteAdd(t, NULL, &(SDL_Rect){x, y, w, h}, (Uint8)(255 * fminf(1, a)), NULL);
}

// Every present: held back while the wall is show2's; over it the wall breaking while revealing
static bool presentHook(void) {
	if (state == WAITING || state == HANDING)
		return false;
	BootReveal_draw();
	return true;
}

void BootReveal_begin(void) {
	if (exists(SPLASH_PATH)) {
		state = WAITING;
		wait_from = SDL_GetTicks();
		GFX_setPresentHook(presentHook); // from the window's first frame on: nothing shows until the hand-off
	}
}

bool BootReveal_hold(SDL_Surface* screen) {
	Uint32 now = SDL_GetTicks();
	if (state == HANDING) { // show2 is told: a few frames for it to stop drawing, then Home's first frame
		if (now - ready_at < GRACE_MS)
			return true;
		start = SDL_GetTicks();
		state = REVEALING;
		return false;
	}
	if (state != WAITING)
		return false;
	static bool motion_read; // the settings load in GFX_init (CFG_init), after BootReveal_begin: read them here
	if (!motion_read) {
		motion_read = true;
		motion = !CFG_getMenuAnimations() ? MOTION_OFF : !CFG_getMenuTransitions() ? MOTION_LESS : MOTION_FULL;
	}
	if (!exists(SPLASH_PATH) || now - wait_from > WAIT_MAX_MS) { // no wall (or it never came): Home as it is
		state = OFF;
		GFX_setPresentHook(NULL);
		system("killall -9 show2.elf > /dev/null 2>&1");
		return false;
	}
	if (!built_at && exists(BUILT_PATH))
		built_at = now;
	PAD_poll();
	bool skip = PAD_anyJustPressed(); // a press ends the wait: Home now, with a short fade
	if (skip && motion == MOTION_FULL)
		motion = MOTION_LESS;
	if (!skip && (!built_at || now - built_at < HOLD_MS))
		return true; // the wall stays up; Home waits under it, not presenting
	if (motion == MOTION_OFF) { // a cut: Home's first frame replaces the wall's last one
		state = OFF;
		GFX_setPresentHook(NULL);
		system("killall -9 show2.elf > /dev/null 2>&1");
		unlink(SPLASH_PATH);
		unlink(BUILT_PATH);
		return false;
	}
	sw = screen->w;
	sh = screen->h;
	prepare();
	touch(READY_PATH); // show2 stops drawing and plays the breaking sound from now
	ready_at = SDL_GetTicks();
	state = HANDING;
	return true;
}

bool BootReveal_active(void) { return state == REVEALING; }

// The last frame's sprites of ours out first: a page transition presents without clearing the sprite lists
static void removeOurs(void) {
	SDL_Surface* all[] = {s_long, s_short, s_piece, s_black, s_name, s_dust};
	for (int i = 0; i < 6; i++)
		if (all[i] && all[i]->userdata)
			PLAT_spriteRemove(PLAT_textureForSurface(all[i]));
}

static void finish(void) {
	state = OFF;
	GFX_setPresentHook(NULL);
	freeAll();
	system("killall -9 show2.elf > /dev/null 2>&1");
	unlink(SPLASH_PATH);
	unlink(BUILT_PATH);
	unlink(READY_PATH);
}

void BootReveal_draw(void) {
	if (state != REVEALING)
		return;
	removeOurs();
	Uint32 t = SDL_GetTicks() - start;
	if (motion == MOTION_LESS) { // the whole wall and the black fade off Home together
		if (t >= FADE_MS) {
			finish();
			return;
		}
		float a = 1 - t / (float)FADE_MS;
		sprite(s_black, 0, 0, sw, sh, a);
		if (s_name)
			sprite(s_name, (sw - s_name->w) / 2, (sh - s_name->h) / 2, s_name->w, s_name->h, a);
		for (int k = 0; k < 6; k++) {
			const Block* b = &BLOCKS[k];
			sprite(b->n == 2 ? s_long : s_short, mx + b->col * (UW + GAP), my + b->row * (UH + GAP), blockW(b->n), UH, a);
		}
		return;
	}
	if (t >= END_MS) {
		finish();
		return;
	}
	static Uint32 last;
	float black = (int)t < BREAK_MS ? 1 : fmaxf(0, 1 - (t - BREAK_MS) / (float)LIFT_MS);
	sprite(s_black, 0, 0, sw, sh, black); // over Home, lifting off it
	float name_a = (int)t < BREAK_MS ? 1 : fmaxf(0, 1 - (t - BREAK_MS) / 1000.0f * 2.2f);
	if (s_name)
		sprite(s_name, (sw - s_name->w) / 2, (sh - s_name->h) / 2, s_name->w, s_name->h, name_a);
	if ((int)t < BREAK_MS) { // the wall, a shake once it cracks; the crack is dark gaps cut through it
		int shake = (int)t > CRACK_MS ? (int)(rnd() * 3) : 0;
		for (int k = 0; k < 6; k++) {
			const Block* b = &BLOCKS[k];
			sprite(b->n == 2 ? s_long : s_short, mx + b->col * (UW + GAP) + shake, my + b->row * (UH + GAP), blockW(b->n),
				   UH, 1);
		}
		if ((int)t > CRACK_MS) {
			float cx = mx + MW / 2.0f + shake;
			const float px[] = {cx - 10, cx + 8, cx - 6, cx + 12}, py[] = {(float)my - 2, my + 40.f, my + 70.f, my + MH + 2.f};
			for (int k = 0; k < 3; k++)
				for (int i = 0; i <= 12; i++) {
					float f = i / 12.0f;
					sprite(s_black, (int)(px[k] + (px[k + 1] - px[k]) * f) - 2, (int)(py[k] + (py[k + 1] - py[k]) * f) - 2, 4, 4,
						   1);
				}
		}
		last = t;
		return;
	}
	float dt = fminf(.05f, (t - last) / 1000.0f), tt = (t - BREAK_MS) / 1000.0f;
	last = t;
	float pa = fmaxf(0, 1 - tt * .9f);
	for (int i = 0; i < npieces; i++) { // tumbling: the width follows the turn
		Piece* p = &pieces[i];
		p->vy += 1400 * dt;
		p->x += p->vx * dt;
		p->y += p->vy * dt;
		p->a += p->va * dt;
		float w = p->hw * 2 * (.3f + .7f * fabsf(cosf(p->a))), h = p->hh * 2 * (.3f + .7f * fabsf(sinf(p->a + .8f)));
		sprite(s_piece, (int)(p->x - w / 2), (int)(p->y - h / 2), (int)w, (int)h, pa);
	}
	float da = fmaxf(0, .8f - tt);
	for (int i = 0; i < ndust; i++) {
		Piece* d = &dust[i];
		d->vy += 900 * dt;
		d->x += d->vx * dt;
		d->y += d->vy * dt;
		sprite(s_dust, (int)d->x, (int)d->y, (int)(d->hw * 2), (int)(d->hw * 2), da);
	}
}
