// ---- Video covers (an experiment, 2026-12-07; not in DESIGN yet) ----
// A short clip at <rom's folder>/.media/videos/<rom name>.mp4 plays over the focused cover once it has rested
// VC_WAIT_MS, fading in. The system's ffmpeg (a child process, ~5-7 % CPU at 320 x 240) decodes it into a pipe; a
// thread keeps the newest frame; the frame is drawn as a sprite cut to the card's shape, and the page is drawn again
// only when a new frame is there (vcWants). Stopped when the focus moves, a game starts (HomeBos_launchScene), or no
// page has drawn it for VC_IDLE_MS (the thread's watchdog: another page, a sheet over it, sleep).
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>

#define VC_W 320
#define VC_H 240
#define VC_WAIT_MS 1000
#define VC_FADE_MS 300
#define VC_IDLE_MS 400

extern char** environ;
static char vc_rom[MAX_PATH];  // the game the clip is for
static bool vc_none;		   // it has no clip
static uint32_t vc_since;	   // when it became the focused one
static pid_t vc_pid;		   // ffmpeg
static int vc_fd = -1;		   // its pipe
static pthread_t vc_th;
static pthread_mutex_t vc_mx = PTHREAD_MUTEX_INITIALIZER;
static uint8_t* vc_buf;		   // the newest whole frame (BGRA)
static bool vc_fresh;		   // not shown yet
static SDL_Surface* vc_surf;   // the frame's texture lives on it
static uint32_t vc_shown_t0;   // its first frame on the screen
static volatile uint32_t vc_last_used; // when a page last drew it
static volatile bool vc_dead;		  // the watchdog stopped it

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
	size_t n = VC_W * VC_H * 4;
	uint8_t* tmp = malloc(n);
	while (tmp) {
		if (SDL_GetTicks() - vc_last_used > VC_IDLE_MS) { // no page draws it any more
			kill(vc_pid, SIGKILL);
			waitpid(vc_pid, NULL, 0); // reaped here: the page may never come back
			vc_dead = true;
			break;
		}
		size_t got = 0;
		while (got < n) {
			ssize_t r = read(vc_fd, tmp + got, n - got);
			if (r <= 0) {
				free(tmp);
				waitpid(vc_pid, NULL, 0);
				vc_dead = true;
				return NULL;
			}
			got += r;
		}
		pthread_mutex_lock(&vc_mx);
		if (!vc_buf)
			vc_buf = malloc(n);
		if (vc_buf) {
			memcpy(vc_buf, tmp, n);
			vc_fresh = true;
		}
		pthread_mutex_unlock(&vc_mx);
	}
	free(tmp);
	return NULL;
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
	if (access(clip, R_OK) != 0)
		return false;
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
	char* argv[] = {"ffmpeg", "-v", "quiet", "-nostdin", "-threads", "1", "-stream_loop", "-1", "-re", "-i", clip, "-an",
					"-vf", "scale=" "320" ":" "240" ":flags=fast_bilinear", "-pix_fmt", "bgra", "-f", "rawvideo", "pipe:1",
					NULL};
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
	return vc_fresh || vc_dead || (vc_shown_t0 && now - vc_shown_t0 < VC_FADE_MS);
}

// The focused cover of rom drawn at b: its clip over it once it has rested (settled: not moving).
static void vcDraw(const char* rom, SDL_Rect b, bool settled) {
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
	pthread_mutex_lock(&vc_mx);
	if (vc_fresh && vc_buf) {
		if (!vc_surf)
			vc_surf = SDL_CreateRGBSurfaceWithFormat(0, VC_W, VC_H, 32, SDL_PIXELFORMAT_ARGB8888);
		SDL_Texture* t = vc_surf ? PLAT_textureForSurface(vc_surf) : NULL;
		if (t) {
			SDL_UpdateTexture(t, NULL, vc_buf, VC_W * 4);
			if (!vc_shown_t0)
				vc_shown_t0 = now ? now : 1;
		}
		vc_fresh = false;
	}
	pthread_mutex_unlock(&vc_mx);
	if (!vc_shown_t0 || !vc_surf || b.w <= 0 || b.h <= 0)
		return;
	SDL_Texture* t = PLAT_textureForSurface(vc_surf);
	if (!t)
		return;
	float ba = (float)b.w / b.h, va = (float)VC_W / VC_H, u = fminf(1, (now - vc_shown_t0) / (float)VC_FADE_MS);
	SDL_Rect src = {0, 0, VC_W, VC_H}; // the clip cut to the card's shape, its middle kept
	if (ba > va)
		src.h = (int)(VC_W / ba + 0.5f), src.y = (VC_H - src.h) / 2;
	else
		src.w = (int)(VC_H * ba + 0.5f), src.x = (VC_W - src.w) / 2;
	PLAT_spriteAdd(t, &src, &b, (Uint8)(255 * u * (2 - u) + 0.5f), NULL);
}
