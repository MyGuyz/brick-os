// sleepmon - lightweight power button sleep/poweroff service
//
// Monitors input devices for the power button (KEY_POWER = 116).
// Short press: suspend (backlight off → /bin/suspend → backlight on), or, while an app
//   flags media playback (MEDIA_FLAG), screen off with the audio still playing
// Long press (1s+): poweroff
//
// Usage: sleepmon.elf &
// Stop:  killall sleepmon.elf

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <unistd.h>
#include <string.h>
#include <fcntl.h>
#include <linux/input.h>
#include <signal.h>
#include <errno.h>
#include <sys/time.h>
#include <sys/epoll.h>
#include <sys/inotify.h>

#include <msettings.h>

#define KEY_POWER 116
// Brick OS: an app keeps MEDIA_FLAG while it plays audio/video (YTC: YTC_MEDIA_FLAG);
// SCREEN_OFF_FLAG exists while the screen is off, so the app can ignore input and
// stop decoding video. Playback stopped this long with the screen off: sleep.
#define MEDIA_FLAG "/tmp/bos_media_playing"
#define SCREEN_OFF_FLAG "/tmp/bos_screen_off"
#define SCREEN_OFF_IDLE_SLEEP_MS 5000
#define POWEROFF_HOLD_MS 1000

#define MAX_INPUT_DEVICES 16
#define INPUT_DIR "/dev/input"

#define EPOLL_TAG_INOTIFY 0xFF000000
#define EPOLL_TAG_INPUT 0x00000000

static int input_fds[MAX_INPUT_DEVICES];
static int input_count = 0;
static int epoll_fd = -1;

static volatile int quit = 0;
static void on_term(int sig) {
	quit = 1;
}

static uint32_t now_ms(void) {
	struct timeval tod;
	gettimeofday(&tod, NULL);
	return tod.tv_sec * 1000 + tod.tv_usec / 1000;
}

static int open_input_device(const char* path, int index) {
	int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return -1;

	struct epoll_event ev;
	ev.events = EPOLLIN;
	ev.data.u32 = EPOLL_TAG_INPUT | index;
	if (epoll_ctl(epoll_fd, EPOLL_CTL_ADD, fd, &ev) < 0) {
		close(fd);
		return -1;
	}
	return fd;
}

static void close_input_device(int index) {
	if (input_fds[index] < 0)
		return;
	epoll_ctl(epoll_fd, EPOLL_CTL_DEL, input_fds[index], NULL);
	close(input_fds[index]);
	input_fds[index] = -1;
}

static void scan_input_devices(void) {
	char path[64];

	for (int i = 0; i < input_count; i++)
		close_input_device(i);
	input_count = 0;

	for (int i = 0; i < MAX_INPUT_DEVICES; i++) {
		snprintf(path, sizeof(path), INPUT_DIR "/event%d", i);
		int fd = open_input_device(path, i);
		input_fds[i] = fd;
		if (i >= input_count && fd >= 0)
			input_count = i + 1;
	}
}

static void do_suspend(void) {
	(void)system("musicplayerctl.elf sleep >/dev/null 2>&1");
	// Turn off backlight
	SetRawBrightness(0);

	// Mute volume
	SetRawVolume(0);

	// Call platform suspend script (try PATH first, then known locations)
	if (system("suspend") != 0) {
		system("/mnt/SDCARD/.system/bin/suspend");
	}

	// Restore backlight and volume on wake
	(void)system("musicplayerctl.elf wake >/dev/null 2>&1");
	SetBrightness(GetBrightness());
	SetVolume(GetVolume());
}

static int screen_off = 0;
static uint32_t media_idle_since = 0; // screen off and no media since, 0 while it plays

#define CPU_MAX_PATH "/sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq"
#define LISTEN_CPU_MAX 1008000
static int saved_cpu_max = 0;
static void cap_cpu(int on) {
	FILE* f;
	if (on) {
		if ((f = fopen(CPU_MAX_PATH, "r"))) {
			if (fscanf(f, "%d", &saved_cpu_max) != 1)
				saved_cpu_max = 0;
			fclose(f);
		}
		if (saved_cpu_max > LISTEN_CPU_MAX && (f = fopen(CPU_MAX_PATH, "w"))) {
			fprintf(f, "%d\n", LISTEN_CPU_MAX);
			fclose(f);
		}
	} else if (saved_cpu_max > 0) {
		if ((f = fopen(CPU_MAX_PATH, "w"))) {
			fprintf(f, "%d\n", saved_cpu_max);
			fclose(f);
		}
		saved_cpu_max = 0;
	}
}

static void set_screen_off(int off) {
	screen_off = off;
	media_idle_since = 0;
	cap_cpu(off);
	if (off) {
		SetRawBrightness(0);
		FILE* f = fopen(SCREEN_OFF_FLAG, "w");
		if (f)
			fclose(f);
	} else {
		unlink(SCREEN_OFF_FLAG);
		SetBrightness(GetBrightness());
	}
}

// ---- Brick OS sleep for an app that doesn't sleep itself (RetroArch; DESIGN 7.11) ----
// While FREEZE_FLAG holds a process name, a tap sleeps the way Brick OS's own apps do (api.c PWR_enterSleep):
// screen off, sound muted, the app, keymon and audiomon stopped (SIGSTOP) so nothing draws or plays; a second tap
// wakes. After the Settings suspend timeout (suspendTimeout= in minuisettings.txt, default 30 s) the app saves and
// the Brick powers off. Never deep sleep with RetroArch open: it rebooted the Brick or did not wake (2026-12-01).
#define FREEZE_FLAG "/tmp/sleepmon_freeze"
static int frozen = 0;
static uint32_t frozen_since = 0;
static char frozen_app[64];
static int freeze_wanted(void) {
	FILE* f = fopen(FREEZE_FLAG, "r");
	if (!f)
		return 0;
	frozen_app[0] = 0;
	if (!fgets(frozen_app, sizeof(frozen_app), f))
		frozen_app[0] = 0;
	fclose(f);
	frozen_app[strcspn(frozen_app, " \t\r\n;&|`$")] = 0;
	return frozen_app[0] != 0;
}
static uint32_t suspend_timeout_ms(void) {
	int secs = 30;
	FILE* f = fopen("/mnt/SDCARD/.userdata/shared/minuisettings.txt", "r");
	if (f) {
		char line[128];
		while (fgets(line, sizeof(line), f))
			if (sscanf(line, "suspendTimeout=%d", &secs) == 1)
				break;
		fclose(f);
	}
	return secs > 0 ? (uint32_t)secs * 1000 : 0; // 0: never deep sleep
}
static void freeze(int on) {
	char cmd[160];
	if (on) {
		int raw = scaleBrightness(GetBrightness());
		for (int i = 7; i > 0 && raw > 0; i--) { // the picture dims to black, as Brick OS does
			SetRawBrightness(raw * i / 8);
			usleep(25000);
		}
		SetRawBrightness(0);
		SetRawVolume(0);
		snprintf(cmd, sizeof(cmd), "killall -STOP %s keymon.elf audiomon.elf 2>/dev/null", frozen_app);
		(void)system(cmd);
		cap_cpu(1);
		frozen = 1;
		frozen_since = now_ms();
	} else {
		cap_cpu(0);
		snprintf(cmd, sizeof(cmd), "killall -CONT keymon.elf audiomon.elf %s 2>/dev/null", frozen_app);
		(void)system(cmd);
		SetBrightness(GetBrightness());
		SetVolume(GetVolume());
		frozen = 0;
	}
}

static void do_poweroff(void) {
	if (frozen_app[0] && (frozen || freeze_wanted())) { // RetroArch: woken, then asked to quit, which saves the moment
		char cmd[96];
		if (frozen)
			freeze(0);
		snprintf(cmd, sizeof(cmd), "killall -TERM %s 2>/dev/null", frozen_app);
		(void)system(cmd);
	}
	(void)system("musicplayerctl.elf shutdown >/dev/null 2>&1");
	// Signal the main loop to poweroff
	FILE* f = fopen("/tmp/poweroff", "w");
	if (f)
		fclose(f);
	sync();
	// Kill the foreground app so the MinUI loop picks up /tmp/poweroff
	system("killall -TERM minarch.elf 2>/dev/null");
	system("killall -TERM nextui.elf 2>/dev/null");
	// Fallback: direct poweroff after a brief delay
	usleep(3000000);
	system("poweroff");
}

int main(int argc, char* argv[]) {
	struct sigaction sa = {0};
	sa.sa_handler = on_term;
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);

	InitSettings();

	epoll_fd = epoll_create1(EPOLL_CLOEXEC);
	if (epoll_fd < 0) {
		perror("epoll_create1");
		return 1;
	}

	int inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (inotify_fd < 0) {
		perror("inotify_init1");
		return 1;
	}
	inotify_add_watch(inotify_fd, INPUT_DIR, IN_CREATE | IN_DELETE);

	struct epoll_event ev;
	ev.events = EPOLLIN;
	ev.data.u32 = EPOLL_TAG_INOTIFY;
	epoll_ctl(epoll_fd, EPOLL_CTL_ADD, inotify_fd, &ev);

	memset(input_fds, -1, sizeof(input_fds));
	scan_input_devices();

	uint32_t power_pressed_at = 0;
	int power_held = 0;
	uint32_t resume_at = 0;
	uint32_t then = now_ms();

	struct epoll_event events[16];
	struct input_event input_ev;

	while (!quit) {
		int timeout_ms = power_held ? 50 : 1000;

		int nfds = epoll_wait(epoll_fd, events, 16, timeout_ms);
		if (nfds < 0) {
			if (errno == EINTR)
				continue;
			break;
		}

		uint32_t now = now_ms();

		// Ignore stale input after suspend/resume (time jump)
		if (now - then > 2000) {
			power_pressed_at = 0;
			power_held = 0;
			for (int i = 0; i < input_count; i++) {
				if (input_fds[i] < 0)
					continue;
				while (read(input_fds[i], &input_ev, sizeof(input_ev)) > 0)
					;
			}
			then = now;
			continue;
		}
		then = now;

		for (int n = 0; n < nfds; n++) {
			uint32_t tag = events[n].data.u32;

			if (tag == EPOLL_TAG_INOTIFY) {
				char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
				while (read(inotify_fd, buf, sizeof(buf)) > 0)
					;
				scan_input_devices();
				continue;
			}

			int idx = tag & 0x00FFFFFF;
			if (idx >= MAX_INPUT_DEVICES || input_fds[idx] < 0)
				continue;

			while (read(input_fds[idx], &input_ev, sizeof(input_ev)) == sizeof(input_ev)) {
				if (input_ev.type != EV_KEY || input_ev.code != KEY_POWER)
					continue;
				if (getenv("SLEEPMON_LOG")) {
					FILE* lf = fopen("/tmp/sleepmon.log", "a");
					if (lf) {
						fprintf(lf, "%u dev%d val%d frozen%d held%d pressed%u resume%u\n", now, idx, input_ev.value, frozen,
								power_held, power_pressed_at, resume_at);
						fclose(lf);
					}
				}

				if (input_ev.value == 1) {
					// Press — ignore if within 1s of resume
					if (resume_at && now - resume_at < 1000) {
						power_pressed_at = 0;
						power_held = 0;
					} else {
						power_pressed_at = now;
						power_held = 1;
					}
				} else if (input_ev.value == 0) {
					// Release
					if (power_held && power_pressed_at && now - power_pressed_at < POWEROFF_HOLD_MS &&
						(frozen || freeze_wanted())) {
						freeze(!frozen); // RetroArch: Brick OS's sleep, a second tap wakes
					} else if (power_held && power_pressed_at &&
						now - power_pressed_at < POWEROFF_HOLD_MS &&
						(screen_off || access(MEDIA_FLAG, F_OK) == 0)) {
						set_screen_off(!screen_off); // tap toggles the screen while media plays
					} else if (power_held && power_pressed_at &&
						now - power_pressed_at < POWEROFF_HOLD_MS) {
						do_suspend();
						// Drain all pending input after wake
						for (int i = 0; i < input_count; i++) {
							if (input_fds[i] < 0)
								continue;
							struct input_event drain;
							while (read(input_fds[i], &drain, sizeof(drain)) > 0)
								;
						}
						resume_at = now_ms();
						then = resume_at;
					}
					power_pressed_at = 0;
					power_held = 0;
				}
			}
		}

		// Screen off and the media stopped: sleep, as the tap would have without it.
		if (screen_off) {
			if (access(MEDIA_FLAG, F_OK) == 0)
				media_idle_since = 0;
			else if (!media_idle_since)
				media_idle_since = now;
			else if (now - media_idle_since >= SCREEN_OFF_IDLE_SLEEP_MS) {
				set_screen_off(0);
				do_suspend();
				resume_at = then = now_ms();
				continue;
			}
		}

		// Frozen past the Settings timeout: the app saves and the Brick powers off. Not deep sleep: with RetroArch
		// open the Brick did not wake from it (2026-12-01). now_ms() here, not `now`: freeze() stamped
		// frozen_since after `now` was read, and the unsigned difference wrapped into "timed out" at once.
		if (frozen) {
			uint32_t limit = suspend_timeout_ms();
			if (limit && now_ms() - frozen_since >= limit)
				do_poweroff();
		}

		// Check for long press → poweroff
		if (power_held && power_pressed_at &&
			now - power_pressed_at >= POWEROFF_HOLD_MS) {
			do_poweroff();
			// Should not return, but just in case
			power_pressed_at = 0;
			power_held = 0;
		}
	}

	if (screen_off)
		set_screen_off(0);
	unlink(MEDIA_FLAG);
	for (int i = 0; i < input_count; i++)
		close_input_device(i);
	close(inotify_fd);
	close(epoll_fd);

	return 0;
}
