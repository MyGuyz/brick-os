// brick_anim.h - the Brick OS mark built at boot and broken at power off (DESIGN.md 5.12, board brick-anim), drawn
// and sounded in code: no picture or sound files besides the name picture (boot.png) behind it.
//
// The mark: three rows of white blocks (a long and a short one each, the long one left, right, left), 55x34 units with
// 9 px gaps and radius 8, NAME_GAP above the name. Its place comes from the name picture itself: the first lit row of
// boot.png is the top of the name, so the bricks sit where make_brand.py put them.
#pragma once
#include <SDL2/SDL.h>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace brick {

constexpr int UW = 55, UH = 34, GAP = 9, RAD = 8, NAME_GAP = 26;
constexpr int MW = 3 * UW + 2 * GAP, MH = 3 * UH + 2 * GAP;
struct Block {
	int col, row, n; // n: 2 long, 1 short
};
static const Block BLOCKS[6] = {{0, 0, 2}, {2, 0, 1}, {0, 1, 1}, {1, 1, 2}, {0, 2, 2}, {2, 2, 1}};
static const int BUILD_ORDER[6] = {4, 5, 2, 3, 0, 1}; // the bottom row first
constexpr int BUILD_FIRST_MS = 120, BUILD_STEP_MS = 150, FALL_MS = 160, SQUASH_MS = 120;
constexpr int BUILD_DONE_MS = BUILD_FIRST_MS + 5 * BUILD_STEP_MS + FALL_MS + SQUASH_MS;
constexpr int BREAK_CRACK_MS = 200, BREAK_MS = 320, BREAK_END_MS = 2200;
constexpr int NAME_FADE_MS = 250; // build: the name fades in from black (opening the window blanks the screen)

inline int blockW(int n) { return n * UW + (n - 1) * GAP; }

// ---------- drawing ----------

// A white rounded block, anti-aliased (4x4 samples a pixel), alpha in ARGB8888
inline SDL_Surface* blockSprite(int w, int h) {
	SDL_Surface* s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
	if (!s)
		return nullptr;
	Uint32* p = (Uint32*)s->pixels;
	int pitch = s->pitch / 4;
	const float r = RAD;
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
	SDL_SetSurfaceBlendMode(s, SDL_BLENDMODE_BLEND);
	return s;
}

// A filled quad (a tumbling piece) centred at cx,cy, half size hw x hh, turned by a; gray level v on the screen
inline void fillPiece(SDL_Surface* s, float cx, float cy, float hw, float hh, float a, Uint8 v) {
	float c = cosf(a), sn = sinf(a);
	float px[4], py[4];
	const float ox[4] = {-hw, hw, hw, -hw}, oy[4] = {-hh, -hh, hh, hh};
	float miny = 1e9f, maxy = -1e9f;
	for (int i = 0; i < 4; i++) {
		px[i] = cx + ox[i] * c - oy[i] * sn;
		py[i] = cy + ox[i] * sn + oy[i] * c;
		miny = fminf(miny, py[i]);
		maxy = fmaxf(maxy, py[i]);
	}
	Uint32 col = SDL_MapRGB(s->format, v, v, v);
	for (int y = (int)ceilf(miny); y <= (int)maxy; y++) {
		if (y < 0 || y >= s->h)
			continue;
		float x0 = 1e9f, x1 = -1e9f;
		for (int i = 0; i < 4; i++) {
			int j = (i + 1) & 3;
			float ya = py[i], yb = py[j];
			if ((y < ya && y < yb) || (y > ya && y > yb) || ya == yb)
				continue;
			float x = px[i] + (y - ya) * (px[j] - px[i]) / (yb - ya);
			x0 = fminf(x0, x);
			x1 = fmaxf(x1, x);
		}
		if (x1 >= x0) {
			SDL_Rect r = {(int)x0, y, (int)(x1 - x0) + 1, 1};
			SDL_FillRect(s, &r, col);
		}
	}
}

// A thick dark line (the crack)
inline void thickLine(SDL_Surface* s, float x0, float y0, float x1, float y1, int t, Uint32 col) {
	int n = (int)fmaxf(fabsf(x1 - x0), fabsf(y1 - y0));
	for (int i = 0; i <= n; i++) {
		float k = n ? (float)i / n : 0;
		SDL_Rect r = {(int)(x0 + (x1 - x0) * k) - t / 2, (int)(y0 + (y1 - y0) * k) - t / 2, t, t};
		SDL_FillRect(s, &r, col);
	}
}

// ---------- sound: made in code, mixed into one buffer that plays from the animation's start ----------

struct Synth {
	int rate = 48000;
	std::vector<float> buf;
	uint32_t seed = 0x2545F491u;
	float rnd() { // -1..1
		seed ^= seed << 13;
		seed ^= seed >> 17;
		seed ^= seed << 5;
		return (seed & 0xFFFFFF) / (float)0x7FFFFF - 1.0f;
	}
	float rnd01() { return (rnd() + 1) * .5f; }
	void need(size_t n) {
		if (buf.size() < n)
			buf.resize(n, 0.0f);
	}
	struct Biquad {
		float b0, b1, b2, a1, a2, x1 = 0, x2 = 0, y1 = 0, y2 = 0;
		float run(float x) {
			float y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
			x2 = x1;
			x1 = x;
			y2 = y1;
			y1 = y;
			return y;
		}
	};
	Biquad bandpass(float f, float q) {
		float w = 2 * (float)M_PI * f / rate, al = sinf(w) / (2 * q), a0 = 1 + al;
		return {al / a0, 0, -al / a0, -2 * cosf(w) / a0, (1 - al) / a0};
	}
	Biquad highpass(float f) {
		float w = 2 * (float)M_PI * f / rate, al = sinf(w) / (2 * .7071f), c = cosf(w), a0 = 1 + al;
		return {(1 + c) / 2 / a0, -(1 + c) / a0, (1 + c) / 2 / a0, -2 * c / a0, (1 - al) / a0};
	}
	// A block landing: a short knock (band-passed noise) and a low thump
	void clack(float t, float pitch, float amp = 1) {
		size_t s0 = (size_t)(t * rate), n = (size_t)(.11f * rate);
		need(s0 + n);
		Biquad bp = bandpass(1800 * pitch, 2.5f);
		float ph = 0;
		for (size_t i = 0; i < n; i++) {
			float tt = (float)i / rate;
			float env = tt < .004f ? tt / .004f : expf(-(tt - .004f) * 55);
			float f = 90 * pitch + (220 - 90) * pitch * expf(-tt * 25);
			ph += 2 * (float)M_PI * f / rate;
			buf[s0 + i] += amp * (.9f * env * bp.run(rnd()) * 3.0f + .5f * expf(-tt * 40) * sinf(ph));
		}
	}
	// The brick breaking: a sharp snap, a falling rumble, a low thud, then pieces knocking as they land
	void crack(float t) {
		size_t s0 = (size_t)(t * rate), n = (size_t)(.55f * rate);
		need(s0 + n);
		Biquad hp = highpass(2500);
		float lp = 0, ph = 0;
		for (size_t i = 0; i < n; i++) {
			float tt = (float)i / rate, v = 0;
			if (tt < .05f)
				v += hp.run(rnd()) * expf(-tt * 90) * 1.2f;
			if (tt > .04f) {
				float u = tt - .04f, fc = 1600 * expf(-u * 3.4f);
				lp += (1 - expf(-2 * (float)M_PI * fc / rate)) * (rnd() - lp);
				float env = u < .03f ? u / .03f : expf(-(u - .03f) * 9);
				v += lp * env * 2.4f;
				float f = 45 + 65 * expf(-u * 7);
				ph += 2 * (float)M_PI * f / rate;
				v += .8f * expf(-u * 11) * sinf(ph);
			}
			buf[s0 + i] += v;
		}
		for (int i = 0; i < 9; i++)
			clack(t + .25f + rnd01() * .55f, .6f + rnd01() * 1.4f, .7f);
	}
	// Play it all now (level: 0 none, 1 soft, 2 normal, as the menu sounds)
	SDL_AudioDeviceID play(int level) {
		if (level <= 0 || buf.empty() || SDL_InitSubSystem(SDL_INIT_AUDIO) < 0)
			return 0;
		SDL_AudioSpec want = {}, have = {};
		want.freq = rate;
		want.format = AUDIO_S16SYS;
		want.channels = 2;
		want.samples = 1024;
		SDL_AudioDeviceID dev = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
		if (!dev)
			return 0;
		float gain = level >= 2 ? .55f : .28f;
		std::vector<int16_t> pcm(buf.size() * 2);
		for (size_t i = 0; i < buf.size(); i++) {
			float v = buf[i] * gain;
			v = v > 1 ? 1 : v < -1 ? -1 : v;
			pcm[2 * i] = pcm[2 * i + 1] = (int16_t)(v * 32000);
		}
		SDL_QueueAudio(dev, pcm.data(), (Uint32)(pcm.size() * sizeof(int16_t)));
		SDL_PauseAudioDevice(dev, 0);
		return dev;
	}
};

// ---------- the two animations ----------

struct Piece {
	float x, y, hw, hh, vx, vy, a, va;
};

class Anim {
  public:
	bool breaking = false;
	int mx = 0, my = 0; // the mark's top-left
	SDL_Surface* longS = nullptr;
	SDL_Surface* shortS = nullptr;
	std::vector<Piece> pieces, dust;
	Synth synth;
	SDL_AudioDeviceID dev = 0;
	Uint32 last = 0;

	~Anim() {
		if (longS)
			SDL_FreeSurface(longS);
		if (shortS)
			SDL_FreeSurface(shortS);
		if (dev)
			SDL_CloseAudioDevice(dev);
	}

	// Where the mark goes: NAME_GAP above the first lit row of the name picture (centred when there is none)
	void place(SDL_Surface* screen, SDL_Surface* name) {
		mx = (screen->w - MW) / 2;
		my = (screen->h - MH) / 2;
		if (!name)
			return;
		SDL_Surface* n = SDL_ConvertSurfaceFormat(name, SDL_PIXELFORMAT_ARGB8888, 0);
		if (!n)
			return;
		Uint32* p = (Uint32*)n->pixels;
		int pitch = n->pitch / 4, top = -1;
		for (int y = 0; y < n->h && top < 0; y++)
			for (int x = 0; x < n->w; x++)
				if (((p[y * pitch + x] >> 8) & 0xFF) > 60) {
					top = y;
					break;
				}
		if (top >= 0)
			my = top + (screen->h - n->h) / 2 - NAME_GAP - MH;
		SDL_FreeSurface(n);
	}

	// Before the first frame: where it goes and the block pictures
	void prepare(SDL_Surface* screen, SDL_Surface* name, bool brk) {
		breaking = brk;
		place(screen, name);
		longS = blockSprite(blockW(2), UH);
		shortS = blockSprite(blockW(1), UH);
	}
	// When the clock starts: the sound, timed to the same start
	void begin(int sound) {
		if (breaking)
			synth.crack(BREAK_MS / 1000.0f);
		else
			for (int i = 0; i < 6; i++)
				synth.clack((BUILD_FIRST_MS + i * BUILD_STEP_MS + FALL_MS) / 1000.0f, 1.0f - i * .05f);
		dev = synth.play(sound);
	}

	int bx(const Block& b) const { return mx + b.col * (UW + GAP); }
	int by(const Block& b) const { return my + b.row * (UH + GAP); }
	void drawBlock(SDL_Surface* s, const Block& b, int y, float squash) {
		SDL_Surface* spr = b.n == 2 ? longS : shortS;
		if (!spr)
			return;
		int w = spr->w, h = (int)(spr->h * (1 - squash));
		SDL_Rect d = {bx(b) - (int)(w * squash / 4), y + (spr->h - h), (int)(w * (1 + squash / 2)), h};
		SDL_BlitScaled(spr, nullptr, s, &d);
	}

	// Building (boot): the blocks fall in one by one, the bottom row first, and land with a squash
	void drawBuild(SDL_Surface* s, Uint32 t) {
		if (!longS)
			return;
		for (int i = 0; i < 6; i++) {
			int st = BUILD_FIRST_MS + i * BUILD_STEP_MS;
			if ((int)t < st)
				continue;
			const Block& b = BLOCKS[BUILD_ORDER[i]];
			float p = fminf(1.0f, (t - st) / (float)FALL_MS);
			int y = by(b) - (int)((1 - p * p) * 360);
			int land = (int)t - st - FALL_MS;
			float sq = land > 0 && land < SQUASH_MS ? sinf(land / (float)SQUASH_MS * (float)M_PI) * .08f : 0;
			drawBlock(s, b, y, sq);
		}
	}

	void startPieces() {
		for (const Block& b : BLOCKS) {
			int cols = b.n * 2, w = blockW(b.n);
			for (int i = 0; i < cols; i++)
				for (int j = 0; j < 2; j++) {
					float pw = w / (float)cols, ph = UH / 2.0f;
					float x = bx(b) + i * pw + pw / 2, y = by(b) + j * ph + ph / 2;
					pieces.push_back({x, y, pw / 2 - .5f, ph / 2 - .5f, (x - (mx + MW / 2.0f)) * .6f + synth.rnd() * 80,
									  -180 - synth.rnd01() * 260, 0, synth.rnd() * 4.5f});
				}
		}
		for (int i = 0; i < 46; i++)
			dust.push_back({mx + synth.rnd01() * MW, my + synth.rnd01() * MH, 1 + synth.rnd01() * 2, 0, synth.rnd() * 210,
							-synth.rnd01() * 380, 0, 0});
	}

	// Breaking (power off): a crack and a shake, then the pieces fly and fall; returns the name's fade (1..0)
	float drawBreak(SDL_Surface* s, Uint32 t) {
		if ((int)t < BREAK_MS) {
			int shake = (int)t > BREAK_CRACK_MS ? (int)(synth.rnd() * 3) : 0;
			mx += shake;
			for (const Block& b : BLOCKS)
				drawBlock(s, b, by(b), 0);
			if ((int)t > BREAK_CRACK_MS) {
				Uint32 k = SDL_MapRGB(s->format, 0, 0, 0);
				float cx = mx + MW / 2.0f;
				thickLine(s, cx - 10, my - 2, cx + 8, my + 40, 3, k);
				thickLine(s, cx + 8, my + 40, cx - 6, my + 70, 3, k);
				thickLine(s, cx - 6, my + 70, cx + 12, my + MH + 2, 3, k);
			}
			mx -= shake;
			last = t;
			return 1;
		}
		if (pieces.empty())
			startPieces();
		float dt = fminf(.05f, (t - last) / 1000.0f), tt = (t - BREAK_MS) / 1000.0f;
		last = t;
		Uint8 v = (Uint8)(255 * fmaxf(0, 1 - tt * .9f));
		for (Piece& p : pieces) {
			p.vy += 1400 * dt;
			p.x += p.vx * dt;
			p.y += p.vy * dt;
			p.a += p.va * dt;
			fillPiece(s, p.x, p.y, p.hw, p.hh, p.a, v);
		}
		Uint8 dv = (Uint8)(216 * fmaxf(0, .8f - tt));
		Uint32 dc = SDL_MapRGB(s->format, dv, dv, dv);
		for (Piece& d : dust) {
			d.vy += 900 * dt;
			d.x += d.vx * dt;
			d.y += d.vy * dt;
			SDL_Rect r = {(int)d.x, (int)d.y, (int)(d.hw * 2), (int)(d.hw * 2)};
			if (dv)
				SDL_FillRect(s, &r, dc);
		}
		return fmaxf(0, 1 - tt * 2.2f);
	}
};

} // namespace brick
