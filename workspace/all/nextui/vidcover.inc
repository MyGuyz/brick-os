// ---- Video covers (DESIGN 6.3c) ----
// A short clip at <rom's folder>/.media/videos/<rom name>.mp4 plays over the focused cover once it has rested
// VC_WAIT_MS, fading in. Clips are made at the console's own picture size and frame rate (scripts/video_previews.py:
// an SNES one is 256 x 224 at 60 fps), so decoding is cheap and the pixels stay sharp. The system's ffmpeg (a child
// process) decodes it into a pipe; a thread keeps the newest frame, doubled with hard pixel edges; the page puts it
// on the card as a sprite with the card's round corners. Then each new frame only goes into that sprite's texture and
// the screen is shown again as it is (HomeBos_videoTick, PLAT_GPU_Flip): the page is not drawn again for it. A
// steady 60 fps while it plays (HomeBos_videoPlaying keeps the loop out of its idle 10 fps). Stopped
// when the focus moves, a game starts (HomeBos_launchScene), or no page has drawn it for VC_IDLE_MS (the thread's
// watchdog: another page, a sheet over it, sleep).
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>

#define VC_WAIT_MS 1000
#define VC_FADE_MS 300
#define VC_IDLE_MS 400
#define VC_MAX 640 // a clip's frame at most this wide / high (else it isn't played)

extern char** environ;
static char vc_rom[MAX_PATH];		  // the game the clip is for
static bool vc_none;				  // it has no clip
static uint32_t vc_since;			  // when it became the focused one
static pid_t vc_pid;				  // ffmpeg
static int vc_fd = -1;				  // its pipe
static int vc_w, vc_h;				  // the clip's frame
static pthread_t vc_th;
static pthread_mutex_t vc_mx = PTHREAD_MUTEX_INITIALIZER;
static uint32_t* vc_buf;			  // the newest whole frame, doubled (2w x 2h, ARGB)
static bool vc_fresh;				  // not shown yet
static SDL_Surface* vc_surf;		  // the frame's texture lives on it (2w x 2h)
static uint32_t vc_shown_t0;		  // its first frame on the screen
static volatile uint32_t vc_last_used; // when a page last drew it
static volatile bool vc_dead;		  // it ended by itself or the watchdog stopped it
static unsigned vc_flip;			  // GFX_flipCount when a page last put it on (that frame's flip makes it +1)
static SDL_Rect vc_src;				  // the part of the frame it shows, and its corners' radius there
static float vc_rad;

static void vcStop(void) {
	if (vc_pid > 0) {
		if (!vc_dead)
			kill(vc_pid, SIGKILL); // its pipe closes: the thread's read ends, the thread reaps it
		pthread_join(vc_th, NULL);
		close(vc_fd);
		vc_fd = -1;
		vc_pid = 0;
	}
	vc_fresh = false;
	vc_dead = false;
	vc_shown_t0 = 0;
}

static void* vcRead(void* arg) {
	(void)arg;
	int w = vc_w, h = vc_h;
	size_t n = (size_t)w * h * 4;
	uint32_t* tmp = malloc(n);
	while (tmp) {
		if (SDL_GetTicks() - vc_last_used > VC_IDLE_MS) { // no page draws it any more
			kill(vc_pid, SIGKILL);
			break;
		}
		size_t got = 0;
		while (got < n) {
			ssize_t r = read(vc_fd, (uint8_t*)tmp + got, n - got);
			if (r <= 0)
				goto out;
			got += r;
		}
		pthread_mutex_lock(&vc_mx);
		if (vc_buf) // each pixel to 2 x 2: sharp edges when the GPU scales it on (a smooth scale of 1x would blur)
			for (int y = 0; y < h; y++) {
				const uint32_t* s = tmp + y * w;
				uint32_t* d0 = vc_buf + (2 * y) * (2 * w);
				for (int x = 0; x < w; x++)
					d0[2 * x] = d0[2 * x + 1] = s[x];
				memcpy(d0 + 2 * w, d0, (size_t)2 * w * 4);
			}
		vc_fresh = true;
		pthread_mutex_unlock(&vc_mx);
	}
out:
	free(tmp);
	waitpid(vc_pid, NULL, 0); // reaped here: the page may never come back
	vc_dead = true;
	return NULL;
}

// The size of an mp4's first picture track, from its track header ("tkhd", near the start: clips are made with
// +faststart). False when it can't be read.
static bool vcClipSize(const char* path, int* w, int* h) {
	FILE* f = fopen(path, "rb");
	if (!f)
		return false;
	enum { N = 256 * 1024 };
	uint8_t* b = malloc(N);
	size_t n = b ? fread(b, 1, N, f) : 0;
	fclose(f);
	bool ok = false;
	for (size_t i = 4; i + 92 < n && !ok; i++) {
		if (memcmp(b + i, "tkhd", 4))
			continue;
		size_t p = i + 4, at = p + 4 + (b[p] == 1 ? 32 : 20) + 8 + 8 + 36; // version+flags, times, ..., the matrix
		if (at + 8 > n)
			break;
		int tw = (b[at] << 8) | b[at + 1], th = (b[at + 4] << 8) | b[at + 5]; // 16.16 fixed: the whole part
		if (tw > 0 && th > 0)
			*w = tw, *h = th, ok = true;
	}
	free(b);
	return ok;
}

static bool vcStart(const char* rom) {
	char clip[MAX_PATH], dir[MAX_PATH], name[MAX_PATH];
	snprintf(dir, sizeof(dir), "%s", rom);
	char* sl = strrchr(dir, '/');
	if (!sl)
		return false;
	*sl = '\0';
	snprintf(name, sizeof(name), "%s", sl + 1);
	char* dot = strrchr(name, '.');
	if (dot)
		*dot = '\0';
	snprintf(clip, sizeof(clip), "%s/.media/videos/%s.mp4", dir, name);
	int w = 0, h = 0;
	if (access(clip, R_OK) != 0 || !vcClipSize(clip, &w, &h) || w > VC_MAX || h > VC_MAX)
		return false;
	w &= ~1, h &= ~1;
	if (w != vc_w || h != vc_h || !vc_buf) { // a frame of another size: its buffer and surface anew
		GFX_freeSurfaceAndTexture(vc_surf);
		vc_surf = NULL;
		free(vc_buf);
		vc_buf = calloc((size_t)4 * w * h, 4);
		vc_w = w, vc_h = h;
		if (!vc_buf)
			return false;
	}
	int p[2];
	if (pipe(p) != 0)
		return false;
	posix_spawn_file_actions_t fa;
	posix_spawn_file_actions_init(&fa);
	posix_spawn_file_actions_adddup2(&fa, p[1], 1);
	posix_spawn_file_actions_addclose(&fa, p[0]);
	posix_spawn_file_actions_addclose(&fa, p[1]);
	posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
	posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
	char size[32];
	snprintf(size, sizeof(size), "%dx%d", w, h);
	char* argv[] = {"ffmpeg", "-v", "quiet", "-nostdin", "-threads", "1", "-stream_loop", "-1", "-re", "-i", clip,
					"-an", "-s", size, "-pix_fmt", "bgra", "-f", "rawvideo", "pipe:1", NULL};
	pid_t pid;
	int rc = posix_spawn(&pid, "/usr/bin/ffmpeg", &fa, NULL, argv, environ);
	posix_spawn_file_actions_destroy(&fa);
	close(p[1]);
	if (rc != 0) {
		close(p[0]);
		return false;
	}
	vc_pid = pid;
	vc_fd = p[0];
	vc_dead = false;
	if (pthread_create(&vc_th, NULL, vcRead, NULL) != 0) {
		kill(vc_pid, SIGKILL);
		waitpid(vc_pid, NULL, 0);
		close(vc_fd);
		vc_fd = -1;
		vc_pid = 0;
		return false;
	}
	static bool hooked;
	if (!hooked) {
		atexit(vcStop);
		hooked = true;
	}
	return true;
}

// The page wants drawing again for the clip: a new frame, its fade, or the wait over
static bool vcWants(void) {
	uint32_t now = SDL_GetTicks();
	if (!vc_rom[0] || vc_none)
		return false;
	if (vc_pid <= 0) // the wait is over and the page has not drawn since (a page that never does: given up after 1 s)
		return now - vc_since >= VC_WAIT_MS && now - vc_since < VC_WAIT_MS + 1000 &&
			   vc_last_used - vc_since < VC_WAIT_MS;
	if (now - vc_last_used > VC_IDLE_MS)
		return false;
	if (vc_dead || (vc_shown_t0 && now - vc_shown_t0 < VC_FADE_MS))
		return true;
	return vc_fresh && (!vc_shown_t0 || GFX_flipCount() != vc_flip + 1); // else HomeBos_videoTick shows it
}

bool HomeBos_videoPlaying(void) {
	return vc_pid > 0 && !vc_dead && SDL_GetTicks() - vc_last_used <= VC_IDLE_MS;
}

static void vcUpload(void);

// A new frame of the clip the last drawn page shows, once faded in: into its texture, and true (the caller shows the
// screen again as it is, with its sprites: no page drawn for it)
bool HomeBos_videoTick(void) {
	uint32_t now = SDL_GetTicks();
	if (!HomeBos_videoPlaying() || !vc_fresh || !vc_shown_t0 || now - vc_shown_t0 < VC_FADE_MS ||
		GFX_flipCount() != vc_flip + 1)
		return false;
	vc_last_used = now; // still on the screen
	vcUpload();
	return true;
}

// The corners of src (in the doubled frame) made see-through outside a radius of r px, edges smoothed: the card's
// round corners. Only the corner squares are touched.
static void vcCorners(uint32_t* px, int pitch_px, SDL_Rect src, float r) {
	int ri = (int)ceilf(r);
	if (ri <= 0)
		return;
	for (int c = 0; c < 4; c++) {
		int x0 = c & 1 ? src.x + src.w - ri : src.x, y0 = c & 2 ? src.y + src.h - ri : src.y;
		float cx = c & 1 ? src.x + src.w - r : src.x + r, cy = c & 2 ? src.y + src.h - r : src.y + r;
		for (int y = y0; y < y0 + ri; y++)
			for (int x = x0; x < x0 + ri; x++) {
				float dx = (x + 0.5f) - cx, dy = (y + 0.5f) - cy;
				if ((c & 1 ? dx < 0 : dx > 0) || (c & 2 ? dy < 0 : dy > 0))
					continue; // inside the straight edges
				float a = r - sqrtf(dx * dx + dy * dy) + 0.5f;
				uint32_t* p = px + y * pitch_px + x;
				if (a <= 0)
					*p &= 0x00FFFFFF;
				else if (a < 1)
					*p = (*p & 0x00FFFFFF) | ((uint32_t)(((*p >> 24) & 255) * a) << 24);
			}
	}
}

// the newest frame into the texture, its corners cut (vc_src, vc_rad)
static void vcUpload(void) {
	int fw = 2 * vc_w, fh = 2 * vc_h;
	pthread_mutex_lock(&vc_mx);
	if (vc_fresh && vc_buf) {
		if (!vc_surf)
			vc_surf = SDL_CreateRGBSurfaceWithFormat(0, fw, fh, 32, SDL_PIXELFORMAT_ARGB8888);
		SDL_Texture* t = vc_surf ? PLAT_textureForSurface(vc_surf) : NULL;
		if (t) {
			vcCorners(vc_buf, fw, vc_src, vc_rad);
			SDL_UpdateTexture(t, NULL, vc_buf, fw * 4);
			if (!vc_shown_t0) {
				uint32_t now = SDL_GetTicks();
				vc_shown_t0 = now ? now : 1;
			}
		}
		vc_fresh = false;
	}
	pthread_mutex_unlock(&vc_mx);
}

// The focused cover of rom drawn at b with round corners of radius r: its clip over it once it has rested (settled:
// not moving).
static void vcDraw(const char* rom, SDL_Rect b, int r, bool settled) {
	uint32_t now = SDL_GetTicks();
	if (vc_dead || now - vc_last_used > (vc_pid > 0 ? VC_IDLE_MS : VC_WAIT_MS + 500)) { // back after a while: anew
		vcStop();
		vc_rom[0] = '\0';
	}
	vc_last_used = now;
	if (!rom || strcmp(rom, vc_rom) != 0) {
		vcStop();
		snprintf(vc_rom, sizeof(vc_rom), "%s", rom ? rom : "");
		vc_none = !rom;
		vc_since = now;
	}
	if (vc_none)
		return;
	if (!settled) {
		if (vc_pid <= 0)
			vc_since = now;
		return;
	}
	if (vc_pid <= 0) {
		if (now - vc_since < VC_WAIT_MS)
			return;
		if (!vcStart(rom)) {
			vc_none = true;
			return;
		}
	}
	if (b.w <= 0 || b.h <= 0)
		return;
	int fw = 2 * vc_w, fh = 2 * vc_h;
	float ba = (float)b.w / b.h, va = (float)fw / fh;
	SDL_Rect src = {0, 0, fw, fh}; // the clip cut to the card's shape, its middle kept
	if (ba > va)
		src.h = (int)(fw / ba + 0.5f), src.y = (fh - src.h) / 2;
	else
		src.w = (int)(fh * ba + 0.5f), src.x = (fw - src.w) / 2;
	vc_src = src;
	vc_rad = r * (float)src.h / b.h;
	vcUpload();
	if (!vc_shown_t0 || !vc_surf)
		return;
	SDL_Texture* t = PLAT_textureForSurface(vc_surf);
	if (!t)
		return;
	float u = fminf(1, (now - vc_shown_t0) / (float)VC_FADE_MS);
	PLAT_spriteAdd(t, &src, &b, (Uint8)(255 * u * (2 - u) + 0.5f), NULL);
	vc_flip = GFX_flipCount();
}
