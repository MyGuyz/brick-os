// brick_anim.h - the Brick OS wall built at boot and broken when Home is ready or at power off (DESIGN.md 5.12,
// board brick-anim), drawn on the GPU (SDL_Renderer, vsync) and sounded in code: no picture or sound files besides the
// name picture (boot.png) behind it.
//
// The mark: three rows of white blocks (a long and a short one each, the long one left, right, left), 55x34 units with
// 9 px gaps and radius 8, NAME_GAP above the name. Its place comes from the name picture itself: the first lit row of
// boot.png is the top of the name, so the blocks sit where make_brand.py put them.
//
// show2 --anim=build: the name fades in from black (opening the window blanks the display ~0.35 s), the six blocks
// fall in, the bottom row first, each with a knock; it makes --built, then shows three dots. When --ready exists,
// nextui (boot_reveal.c) is taking the screen to break the wall over Home: show2 stops drawing at once (the Brick has
// one screen layer: whoever presents last owns it) and only plays the breaking sound, until nextui kills it.
// show2 --anim=break: the wall cracks and breaks at once, --text and --hint fade in, it quits at BREAK_END_MS.
#pragma once
#include <SDL2/SDL.h>
#include <SDL2/SDL_image.h>
#include <SDL2/SDL_ttf.h>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unistd.h>
#include <vector>

namespace brick {

constexpr int UW = 55, UH = 34, GAP = 9, RAD = 8, NAME_GAP = 26;
constexpr int MW = 3 * UW + 2 * GAP, MH = 3 * UH + 2 * GAP;
struct Block {
	int col, row, n; // n: 2 long, 1 short
};
static const Block BLOCKS[6] = {{0, 0, 2}, {2, 0, 1}, {0, 1, 1}, {1, 1, 2}, {0, 2, 2}, {2, 2, 1}};
static const int BUILD_ORDER[6] = {4, 5, 2, 3, 0, 1}; // the bottom row first
constexpr int NAME_FADE_MS = 250;
constexpr int BUILD_FIRST_MS = 200, BUILD_STEP_MS = 150, FALL_MS = 180, SQUASH_MS = 120;
constexpr int BUILD_DONE_MS = BUILD_FIRST_MS + 5 * BUILD_STEP_MS + FALL_MS + SQUASH_MS;
constexpr int CRACK_MS = 160, BREAK_MS = 300; // from the break's start: the crack shows, then the pieces fly
constexpr int BREAK_END_MS = 2200;			  // power off: with the title
constexpr float READY_SNAP_S = .36f;		  // boot: the snap 0.36 s after READY (nextui's grace + BREAK_MS)

inline int blockW(int n) { return n * UW + (n - 1) * GAP; }

// A white rounded rectangle, anti-aliased (4x4 samples a pixel), alpha in ARGB8888
inline SDL_Surface* roundSprite(int w, int h, float r) {
	SDL_Surface* s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
	if (!s)
		return nullptr;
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

inline SDL_Texture* texture(SDL_Renderer* r, SDL_Surface* s, bool free_it = true) {
	if (!s)
		return nullptr;
	SDL_Texture* t = SDL_CreateTextureFromSurface(r, s);
	if (t)
		SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
	if (free_it)
		SDL_FreeSurface(s);
	return t;
}

// ---------- sound: made in code, queued on one open device ----------

struct Synth {
	int rate = 48000, level = 0;
	SDL_AudioDeviceID dev = 0;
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
	// The wall breaking: a sharp snap, a falling rumble, a low thud, then pieces knocking as they land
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
	// The device, once (level: 0 none, 1 soft, 2 normal, as the menu sounds)
	void open(int lvl) {
		level = lvl;
		if (level <= 0 || SDL_InitSubSystem(SDL_INIT_AUDIO) < 0)
			return;
		SDL_AudioSpec want = {}, have = {};
		want.freq = rate;
		want.format = AUDIO_S16SYS;
		want.channels = 2;
		want.samples = 1024;
		dev = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
		if (dev)
			SDL_PauseAudioDevice(dev, 0);
	}
	// What was made since the last call starts now
	void flush() {
		if (dev && !buf.empty()) {
			float gain = level >= 2 ? .55f : .28f;
			std::vector<int16_t> pcm(buf.size() * 2);
			for (size_t i = 0; i < buf.size(); i++) {
				float v = buf[i] * gain;
				v = v > 1 ? 1 : v < -1 ? -1 : v;
				pcm[2 * i] = pcm[2 * i + 1] = (int16_t)(v * 32000);
			}
			SDL_ClearQueuedAudio(dev);
			SDL_QueueAudio(dev, pcm.data(), (Uint32)(pcm.size() * sizeof(int16_t)));
		}
		buf.clear();
	}
	void close() {
		if (dev)
			SDL_CloseAudioDevice(dev);
		dev = 0;
	}
};

// ---------- the player ----------

struct Piece {
	float x, y, hw, hh, vx, vy, a, va;
};

struct Options {
	std::string image, anim, font, text, hint, ready, built;
	std::string motion = "full"; // ภาพเคลื่อนไหว: full builds it, less fades the whole wall in, off shows it at once
	int sound = 0, dots_y_pct = 0, font_size = 40, text_y_pct = 50;
};

class Player {
  public:
	explicit Player(const Options& o) : opt(o) {}
	~Player() {
		for (SDL_Texture* t : {nameT, longT, shortT, pieceT, dotT, titleT, hintT})
			if (t)
				SDL_DestroyTexture(t);
		synth.close();
		if (r)
			SDL_DestroyRenderer(r);
		if (win)
			SDL_DestroyWindow(win);
		SDL_Quit();
	}

	// The window, the first frame at once, then the slower parts (fonts, sound)
	bool open() {
		SDL_Surface* name = access(opt.image.c_str(), F_OK) == 0 ? IMG_Load(opt.image.c_str()) : nullptr;
		if (SDL_Init(SDL_INIT_VIDEO) < 0)
			return false;
		SDL_ShowCursor(0);
		win = SDL_CreateWindow("", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, 0, 0, SDL_WINDOW_SHOWN);
		if (!win)
			return false;
		r = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
		if (!r)
			r = SDL_CreateRenderer(win, -1, 0);
		if (!r)
			return false;
		SDL_GetRendererOutputSize(r, &W, &H);
		place(name);
		if (name) {
			nameW = name->w;
			nameH = name->h;
			nameT = texture(r, name);
		}
		longT = texture(r, roundSprite(blockW(2), UH, RAD));
		shortT = texture(r, roundSprite(blockW(1), UH, RAD));
		pieceT = texture(r, roundSprite(30, 18, 3));
		dotT = texture(r, roundSprite(14, 14, 7));
		breaking = opt.anim == "break";
		start = SDL_GetTicks();
		if (breaking)
			brk_at = start;
		frame();
		if (breaking && TTF_Init() == 0 && !opt.font.empty()) { // the title and the saved game
			TTF_Font* f = TTF_OpenFont(opt.font.c_str(), opt.font_size);
			TTF_Font* hf = TTF_OpenFont(opt.font.c_str(), opt.font_size * 3 / 4);
			if (f && !opt.text.empty())
				titleT = texture(r, TTF_RenderUTF8_Blended(f, opt.text.c_str(), SDL_Color{255, 255, 255, 255}));
			if (hf && !opt.hint.empty())
				hintT = texture(r, TTF_RenderUTF8_Blended(hf, opt.hint.c_str(), SDL_Color{0xb4, 0xb4, 0xba, 255}));
			if (f)
				TTF_CloseFont(f);
			if (hf)
				TTF_CloseFont(hf);
		}
		synth.open(opt.sound);
		start = SDL_GetTicks(); // the clock starts with the sound
		if (breaking) {
			brk_at = start;
			synth.crack(BREAK_MS / 1000.0f);
		} else if (opt.motion == "full")
			for (int i = 0; i < 6; i++)
				synth.clack((BUILD_FIRST_MS + i * BUILD_STEP_MS + FALL_MS) / 1000.0f, 1.0f - i * .05f);
		synth.flush();
		return true;
	}

	void run(std::atomic<bool>& running) {
		int n = 0;
		bool built = false;
		while (running) {
			Uint32 frame_at = SDL_GetTicks();
			if (!breaking && !opt.ready.empty() && access(opt.ready.c_str(), F_OK) == 0) { // nextui takes the screen
				SDL_Log("brick: %d frames in %u ms", n, SDL_GetTicks() - start); // a check: ~60 a second
				if (opt.motion == "full") // น้อย / ปิด: nextui fades or cuts, no breaking
					synth.crack(READY_SNAP_S);
				synth.flush();
				while (running) // no more frames: only the sound, until nextui kills us
					SDL_Delay(100);
				return;
			}
			if (!frame())
				break;
			n++;
			if (!built && !breaking && SDL_GetTicks() - start >= (Uint32)(opt.motion == "full" ? BUILD_DONE_MS : NAME_FADE_MS)) {
				built = true;
				if (!opt.built.empty())
					if (FILE* f = fopen(opt.built.c_str(), "w"))
						fclose(f);
			}
			Uint32 used = SDL_GetTicks() - frame_at; // vsync paces it; this caps a renderer without it
			if (used < 16)
				SDL_Delay(16 - used);
		}
		SDL_Log("brick: %d frames in %u ms", n, SDL_GetTicks() - start); // a check: ~60 a second
		SDL_Delay(50); // the last frame up before the window goes
	}

  private:
	Options opt;
	SDL_Window* win = nullptr;
	SDL_Renderer* r = nullptr;
	SDL_Texture *nameT = nullptr, *longT = nullptr, *shortT = nullptr, *pieceT = nullptr, *dotT = nullptr;
	SDL_Texture *titleT = nullptr, *hintT = nullptr;
	int W = 1024, H = 768, mx = 0, my = 0, nameW = 0, nameH = 0;
	bool breaking = false;
	Uint32 start = 0, brk_at = 0, last = 0;
	std::vector<Piece> pieces, dust;
	Synth synth;

	// NAME_GAP above the first lit row of the name picture (centred when there is none)
	void place(SDL_Surface* name) {
		mx = (W - MW) / 2;
		my = (H - MH) / 2;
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
			my = top + (H - n->h) / 2 - NAME_GAP - MH;
		SDL_FreeSurface(n);
	}

	int bx(const Block& b) const { return mx + b.col * (UW + GAP); }
	int by(const Block& b) const { return my + b.row * (UH + GAP); }
	void block(const Block& b, int x, int y, float squash) {
		SDL_Texture* t = b.n == 2 ? longT : shortT;
		int w = blockW(b.n), h = (int)(UH * (1 - squash));
		SDL_Rect d = {x - (int)(w * squash / 4), y + (UH - h), (int)(w * (1 + squash / 2)), h};
		SDL_RenderCopy(r, t, nullptr, &d);
	}
	void name(float a) {
		if (!nameT || a <= 0)
			return;
		SDL_SetTextureAlphaMod(nameT, (Uint8)(255 * fminf(1, a)));
		SDL_Rect d = {(W - nameW) / 2, (H - nameH) / 2, nameW, nameH};
		SDL_RenderCopy(r, nameT, nullptr, &d);
	}
	void dots(Uint32 t) {
		int lit = (int)(t / 400) % 3;
		for (int i = 0; i < 3; i++) {
			Uint8 v = i == lit ? 255 : 0x6e;
			SDL_SetTextureColorMod(dotT, v, v, i == lit ? 255 : 0x73);
			SDL_Rect d = {W / 2 + (i - 1) * 25 - 7, H * opt.dots_y_pct / 100 - 7, 14, 14};
			SDL_RenderCopy(r, dotT, nullptr, &d);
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
									  -180 - synth.rnd01() * 260, 0, synth.rnd() * 260});
				}
		}
		for (int i = 0; i < 46; i++)
			dust.push_back({mx + synth.rnd01() * MW, my + synth.rnd01() * MH, 1 + synth.rnd01() * 2, 0, synth.rnd() * 210,
							-synth.rnd01() * 380, 0, 0});
	}
	// The break from its start (bt ms): the crack and a shake, then tumbling pieces and dust
	void drawBreak(Uint32 bt) {
		if ((int)bt < BREAK_MS) {
			int shake = (int)bt > CRACK_MS ? (int)(synth.rnd() * 3) : 0;
			for (const Block& b : BLOCKS)
				block(b, bx(b) + shake, by(b), 0);
			if ((int)bt > CRACK_MS) {
				SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
				float cx = mx + MW / 2.0f + shake;
				const float px[] = {cx - 10, cx + 8, cx - 6, cx + 12}, py[] = {(float)my - 2, my + 40.f, my + 70.f, my + MH + 2.f};
				for (int k = 0; k < 3; k++)
					for (int o = -1; o <= 1; o++)
						SDL_RenderDrawLine(r, (int)px[k] + o, (int)py[k], (int)px[k + 1] + o, (int)py[k + 1]);
			}
			last = bt;
			return;
		}
		if (pieces.empty())
			startPieces();
		float dt = fminf(.05f, (bt - last) / 1000.0f), tt = (bt - BREAK_MS) / 1000.0f;
		last = bt;
		SDL_SetTextureAlphaMod(pieceT, (Uint8)(255 * fmaxf(0, 1 - tt * .9f)));
		for (Piece& p : pieces) {
			p.vy += 1400 * dt;
			p.x += p.vx * dt;
			p.y += p.vy * dt;
			p.a += p.va * dt;
			SDL_Rect d = {(int)(p.x - p.hw), (int)(p.y - p.hh), (int)(p.hw * 2), (int)(p.hh * 2)};
			SDL_RenderCopyEx(r, pieceT, nullptr, &d, p.a, nullptr, SDL_FLIP_NONE);
		}
		SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
		SDL_SetRenderDrawColor(r, 216, 216, 222, (Uint8)(255 * fmaxf(0, .8f - tt)));
		for (Piece& d : dust) {
			d.vy += 900 * dt;
			d.x += d.vx * dt;
			d.y += d.vy * dt;
			SDL_Rect q = {(int)d.x, (int)d.y, (int)(d.hw * 2), (int)(d.hw * 2)};
			SDL_RenderFillRect(r, &q);
		}
	}
	void text(Uint32 bt) {
		float a = fminf(1, fmaxf(0, ((int)bt - BREAK_MS) / 1000.0f - .45f) * 3);
		if (a <= 0)
			return;
		int y = H * opt.text_y_pct / 100, tw, th;
		for (SDL_Texture* t : {titleT, hintT}) {
			if (!t || SDL_QueryTexture(t, nullptr, nullptr, &tw, &th) != 0)
				continue;
			SDL_SetTextureAlphaMod(t, (Uint8)(255 * a));
			SDL_Rect d = {(W - tw) / 2, y, tw, th};
			SDL_RenderCopy(r, t, nullptr, &d);
			y += th + 12;
		}
	}
	// One frame; false when it has ended
	bool frame() {
		Uint32 now = SDL_GetTicks(), t = now - start;
		SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
		SDL_RenderClear(r);
		if (!breaking && opt.motion != "full") { // the whole wall fades in (น้อย) or is there at once (ปิด)
			float a = opt.motion == "off" ? 1 : fminf(1, t / (float)NAME_FADE_MS);
			name(a);
			SDL_SetTextureAlphaMod(longT, (Uint8)(255 * a));
			SDL_SetTextureAlphaMod(shortT, (Uint8)(255 * a));
			for (const Block& b : BLOCKS)
				block(b, bx(b), by(b), 0);
			if (opt.dots_y_pct > 0 && (int)t >= NAME_FADE_MS)
				dots(t);
			SDL_RenderPresent(r);
			return true;
		}
		if (!breaking) {
			name(t / (float)NAME_FADE_MS);
			for (int i = 0; i < 6; i++) { // the blocks fall in, the bottom row first, and land with a squash
				int st = BUILD_FIRST_MS + i * BUILD_STEP_MS;
				if ((int)t < st)
					continue;
				const Block& b = BLOCKS[BUILD_ORDER[i]];
				float p = fminf(1.0f, (t - st) / (float)FALL_MS);
				int y = by(b) - (int)((1 - p * p) * 360);
				int land = (int)t - st - FALL_MS;
				float sq = land > 0 && land < SQUASH_MS ? sinf(land / (float)SQUASH_MS * (float)M_PI) * .08f : 0;
				block(b, bx(b), y, sq);
			}
			if (opt.dots_y_pct > 0 && (int)t >= BUILD_DONE_MS)
				dots(t);
			SDL_RenderPresent(r);
			return true;
		}
		Uint32 bt = now - brk_at;
		name((int)bt < BREAK_MS ? 1 : 1 - (bt - BREAK_MS) / 1000.0f * 2.2f);
		drawBreak(bt);
		text(bt);
		SDL_RenderPresent(r);
		return (int)bt < BREAK_END_MS;
	}
};

} // namespace brick
