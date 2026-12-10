#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <stdint.h>
#include <unistd.h>
#include <string.h>
#include <fcntl.h>
#include <linux/input.h>
#include <pthread.h>
#include <signal.h>
#include <errno.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/epoll.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <dirent.h>

#include <msettings.h>

#include "emu_shortcuts.h"
#include "bos_keys.h"
#include "proc_util.h"

#define VOLUME_MIN 0
#define VOLUME_MAX 20
#define BRIGHTNESS_MIN 0
#define BRIGHTNESS_MAX 10
#define COLORTEMP_MIN 0
#define COLORTEMP_MAX 40

#define CODE_MENU0 314
#define CODE_MENU1 315
#define CODE_MENU2 316
#define CODE_HOME 172 // KEY_HOMEPAGE — Brick Pro's dedicated Home button (gamepad btn 15)
#define CODE_PLUS 115
#define CODE_MINUS 114
#define CODE_MUTE 1
#define CODE_JACK 2

#define LONG_PRESS_MS 1000
// Brick Pro Home release -> OSD toggle delay; must exceed the daemon's time
// to pump and discard its own copy of the release (SDL polls every ~10 ms).
#define HOME_TOGGLE_DELAY_MS 80
#define OSD_SHOW_PATH "/tmp/show_osdd"
#define OSD_HIDE_PATH "/tmp/hide_osdd"
#define OSD_STATE_PATH "/tmp/trimui_osd/osdd_show_up"
// Must match OSD_SUPPRESS_PATH in workspace/all/common/defines.h: while it
// exists (minarch capturing a button bind) the MENU long-press is swallowed.
#define OSD_SUPPRESS_PATH "/tmp/osd_suppress"

#define RELEASED 0
#define PRESSED 1
#define REPEAT 2

#define FN_SWITCH_GPIO_PATH "/sys/class/gpio/gpio243/value"

// Brick ports: the global "Toggle D-pad Joystick" shortcut. minarch does it
// itself; a port reads the pad directly, so while ports_launch.sh's marker
// exists keymon toggles trimui_inputd's flags, which send the D-pad as the
// left stick (ports_launch.sh clears them and the marker at start and exit).
// The stock inputd needs both: input_dpad_to_joystick alone still sends the
// hat (verified on the Brick 2026-10-25), with input_no_dpad only the stick.
#define PORTS_ACTIVE_PATH "/tmp/nx_ports_active"
#define INPUTD_PATH "/tmp/trimui_inputd"
#define INPUTD_JOYSTICK_PATH INPUTD_PATH "/input_dpad_to_joystick"
#define INPUTD_NO_DPAD_PATH INPUTD_PATH "/input_no_dpad"
// The BTN_ID_* (defines.h) shortcut labels count from; defines.h itself pulls
// in SDL and platform.h's CODE_* names.
enum { PAD_UP,
	   PAD_DOWN,
	   PAD_LEFT,
	   PAD_RIGHT,
	   PAD_L2 = 12,
	   PAD_R2 = 13 };
// TRIMUI Player1 keys by BTN_ID (the JOY_* indices in order), 0 = not a key:
// the D-pad is a hat (ABS_X/ABS_Y while the flag is on), L2/R2 are axes and
// L4/R4 are the Brick Pro's.
static const int pad_codes[SHORTCUT_BUTTON_COUNT] = {
	[4] = BTN_EAST,	   // A
	[5] = BTN_SOUTH,   // B
	[6] = BTN_WEST,	   // X (308, JOY 3)
	[7] = BTN_NORTH,   // Y (307, JOY 2)
	[8] = BTN_START,   // START
	[9] = BTN_SELECT,  // SELECT
	[10] = BTN_TL,	   // L1
	[11] = BTN_TR,	   // R1
	[14] = BTN_THUMBL, // L3 (F1)
	[15] = BTN_THUMBR, // R3 (F2)
};

#define MAX_INPUT_DEVICES 16
#define INPUT_DIR "/dev/input"
#define REPEAT_DELAY_MS 300
#define REPEAT_RATE_MS 100
// A wake this far past the requested epoll timeout means the device slept.
// Must be relative to the timeout: an idle wait is itself 1000 ms, so a fixed
// 1000 ms threshold tripped on every idle wake and dropped a held Select/Start
// (Select+volume brightness then only worked within ~1 s of pressing Select).
#define STALE_INPUT_SLACK_MS 1000

// epoll data tags — use high bits to distinguish input fds from inotify fd
#define EPOLL_TAG_INOTIFY 0xFF000000
#define EPOLL_TAG_INPUT 0x00000000

static int input_fds[MAX_INPUT_DEVICES];
static int input_count = 0;
static int epoll_fd = -1;

static volatile int quit = 0;
static void on_term(int sig) {
	quit = 1;
}

// Brick OS level HUD (DESIGN.md 5.9): the overlay daemon shows a toast whose background is a ready-made picture of
// the level (osd/common/hud, made by make_osd.py), so it looks the same over the menus, a game or YouTube.
#define HUD_DIR "/usr/trimui/osd/hud"
#define HUD_MSG_PATH "/tmp/trimui_osd/osd_toast_msg"
static void bos_hud(const char* kind, int val) {
	char pic[96];
	snprintf(pic, sizeof(pic), HUD_DIR "/%s_%02d.png", kind, val);
	if (access(pic, F_OK) != 0)
		return; // no HUD skin on this card: the apps draw their own indicator
	FILE* f = fopen(HUD_MSG_PATH, "w");
	if (!f)
		return;
	// one id for the three kinds: a new level replaces the picture that is up. The message cannot be empty.
	fprintf(f,
			"{\"type\":\"default\",\"id\":\"com.trimui.osd.msg.volumeglobal\",\"duration\":1200,\"size\":0,"
			"\"x\":292,\"y\":76,\"w\":440,\"h\":76,\"message\":\" \",\"font\":\"\",\"bg\":\"%s\",\"icon\":\"\","
			"\"fontsize\":24,\"fontcolor\":\"FFFFFFFF\"}\n",
			pic);
	fclose(f);
}

// The quick panel's widget states (DESIGN.md 5.9). The widgets' config.json on the Brick Pro has no "update" script:
// keymon writes these files when the panel opens and every second while it is open; the daemon only reads them.
static int readInt(const char* path, int def) {
	FILE* f = fopen(path, "r");
	if (!f)
		return def;
	int v = def;
	if (fscanf(f, "%i", &v) != 1) // %i: the wlan0 flags are hex (0x1003)
		v = def;
	fclose(f);
	return v;
}
static void putStatus(const char* dir, const char* file, const char* value) {
	char path[128];
	snprintf(path, sizeof(path), "/tmp/trimui_osd/%s", dir);
	mkdir("/tmp/trimui_osd", 0755);
	mkdir(path, 0755);
	snprintf(path, sizeof(path), "/tmp/trimui_osd/%s/%s", dir, file);
	char old[64] = "";
	FILE* f = fopen(path, "r");
	if (f) {
		size_t n = fread(old, 1, sizeof(old) - 1, f);
		old[n] = 0;
		fclose(f);
		if (!strcmp(old, value))
			return; // unchanged: the daemon re-reads it anyway
	}
	f = fopen(path, "w");
	if (f) {
		fputs(value, f);
		fclose(f);
	}
}
static int pidAlive(const char* pidfile) {
	int pid = readInt(pidfile, 0);
	return pid > 0 && kill(pid, 0) == 0;
}
static int btUp(void) { // hcitool dev: hci0 is up (HCIGETDEVINFO, flag HCI_UP)
	struct {
		uint16_t dev_id;
		char name[8];
		uint8_t bdaddr[6];
		uint32_t flags;
		uint8_t rest[64];
	} __attribute__((packed)) di;
	int s = socket(31 /* AF_BLUETOOTH */, SOCK_RAW | SOCK_CLOEXEC, 1 /* BTPROTO_HCI */);
	if (s < 0)
		return 0;
	memset(&di, 0, sizeof(di));
	int up = ioctl(s, _IOR('H', 211, int), &di) == 0 && (di.flags & 1);
	close(s);
	return up;
}
static void osd_status_write(void) {
	char v[32];
	snprintf(v, sizeof(v), "%d", readInt("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", 0) / 1000);
	putStatus("toggle_cpu", "curfreq", v);
	long total = 0, avail = 0;
	FILE* f = fopen("/proc/meminfo", "r");
	if (f) {
		char line[96];
		while (fgets(line, sizeof(line), f)) {
			sscanf(line, "MemTotal: %ld", &total);
			sscanf(line, "MemAvailable: %ld", &avail);
		}
		fclose(f);
	}
	snprintf(v, sizeof(v), "%ldM", (total - avail) / 1024);
	putStatus("toggle_dmem", "status", v);
	int soc = 0, battery = 0;
	for (int z = 0; z < 16; z++) { // the hottest cpu / gpu zone (the battery's if there is none)
		char p[64], type[32] = "";
		snprintf(p, sizeof(p), "/sys/class/thermal/thermal_zone%d/type", z);
		FILE* t = fopen(p, "r");
		if (!t)
			break;
		if (!fgets(type, sizeof(type), t))
			type[0] = 0;
		fclose(t);
		snprintf(p, sizeof(p), "/sys/class/thermal/thermal_zone%d/temp", z);
		int temp = readInt(p, 0);
		if (!strncmp(type, "cpu", 3) || !strncmp(type, "gpu", 3)) {
			if (temp > soc)
				soc = temp;
		} else if (strstr(type, "battery"))
			battery = temp;
	}
	if (soc <= 0)
		soc = battery;
	snprintf(v, sizeof(v), "%d.%d", soc / 1000, soc % 1000 / 100);
	putStatus("toggle_temperature", "temperature", v);
	putStatus("toggle_bt", "status", btUp() ? "1\n" : "0\n");
	int led = readInt("/sys/class/led_anim/max_scale", 0);
	putStatus("toggle_led", "status", led != 0 ? "1\n" : "0\n");
	putStatus("toggle_mute", "status", GetSpeakerMute() ? "1\n" : "0\n");
	putStatus("toggle_rumble", "status", GetRumble() ? "1\n" : "0\n");
	putStatus("toggle_screenrecord", "status", pidAlive("/tmp/screenrecorder.pid") ? "1\n" : "0\n");
	putStatus("toggle_screenshot", "status", pidAlive("/tmp/screenshot.pid") ? "1\n" : "0\n");
	putStatus("toggle_wifi", "status", (readInt("/sys/class/net/wlan0/flags", 0) & 1) ? "1\n" : "0\n");
	snprintf(v, sizeof(v), "%d/10\n", GetBrightness());
	putStatus("slider_backlight", "status", v);
	snprintf(v, sizeof(v), "%d/20\n", GetVolume());
	putStatus("slider_volume", "status", v);
}

static void toggle_osd(void) {
	struct stat st;
	if (stat(OSD_STATE_PATH, &st) == 0) {
		FILE* f = fopen(OSD_HIDE_PATH, "w");
		if (f)
			fclose(f);
	} else {
		osd_status_write(); // what the panel shows the moment it opens
		FILE* f = fopen(OSD_SHOW_PATH, "w");
		if (f)
			fclose(f);
	}
}

// ปุ่มพิเศษ (DESIGN.md §6.9b): HOME, F1 and F2 each have a tap and a hold action (bos_keys.h)
#define BOS_HOLD_MS 500
typedef struct {
	int down;		 // held now
	uint32_t at;	 // when it went down
	int hold_fired;	 // its hold action already ran (the release does nothing)
	int quick_on_up; // the hold action is the quick menu: shown on release (see CODE_HOME)
	int no_hold;	 // it has no hold action: the release is a tap however long it was held
} BosKey;
static BosKey bos_keys[BOSKEY_COUNT];

// what the launcher is running now (MinUI.pak/launch.sh keeps it in /tmp/next while it runs); empty: the launcher
static void bos_front_cmd(char* out, size_t size) {
	out[0] = 0;
	FILE* f = fopen("/tmp/next", "r");
	if (!f)
		return;
	size_t n = fread(out, 1, size - 1, f);
	out[n] = 0;
	fclose(f);
}

// a game is in front: minarch, or a game file the launcher ran (a standalone emulator, a port)
static int bos_in_game(void) {
	if (proc_running("minarch.elf"))
		return 1;
	char cmd[1024];
	bos_front_cmd(cmd, sizeof(cmd));
	return strstr(cmd, "/Roms/") != NULL;
}

// the first process whose command line has `has` and not `not` (args joined with spaces), or 0
static pid_t bos_pid_by_cmd(const char* has, const char* not) {
	DIR* d = opendir("/proc");
	if (!d)
		return 0;
	pid_t found = 0;
	struct dirent* e;
	while (!found && (e = readdir(d))) {
		if (e->d_name[0] < '0' || e->d_name[0] > '9')
			continue;
		char p[64], cmd[512];
		snprintf(p, sizeof(p), "/proc/%s/cmdline", e->d_name);
		FILE* f = fopen(p, "r");
		if (!f)
			continue;
		size_t n = fread(cmd, 1, sizeof(cmd) - 1, f);
		fclose(f);
		for (size_t i = 0; i < n; i++)
			if (!cmd[i])
				cmd[i] = ' ';
		cmd[n] = 0;
		if (strstr(cmd, has) && !(not && strstr(cmd, not)))
			found = (pid_t)atoi(e->d_name);
	}
	closedir(d);
	return found;
}

// the app in front that can be asked to leave: a kit app (its PWR_init pid), YouTube, PortMaster's menu; 0: none
static pid_t bos_front_pid(void) {
	FILE* f = fopen(BOS_FRONT_PID_PATH, "r");
	if (f) {
		int pid = 0;
		if (fscanf(f, "%d", &pid) != 1)
			pid = 0;
		fclose(f);
		char p[64], comm[32] = "";
		snprintf(p, sizeof(p), "/proc/%d/comm", pid);
		FILE* c = pid > 0 ? fopen(p, "r") : NULL;
		if (c) {
			if (!fgets(comm, sizeof(comm), c))
				comm[0] = 0;
			fclose(c);
			comm[strcspn(comm, "\n")] = 0;
			if (comm[0] && strcmp(comm, "nextui.elf") && strcmp(comm, "minarch.elf") && strcmp(comm, "settings.elf"))
				return pid;
		}
	}
	pid_t pid = bos_pid_by_cmd("ytc.aarch64", "--bg");
	return pid ? pid : bos_pid_by_cmd("python3 pugwash", NULL); // not tee's portmaster_pugwash.txt
}

static void bos_write(const char* path, const char* v) {
	FILE* f = fopen(path, "w");
	if (f) {
		fprintf(f, "%s\n", v);
		fclose(f);
	}
}

// Runs one action (DESIGN §6.9b). The quick menu, mute and a screenshot keymon does itself. Anything else goes to
// the launcher: the launcher, a game in minarch (saves and quits) and Settings (closes) take it from BOS_ACTION_PATH;
// any other app (not a game) is asked to leave first (BOS_LEAVE_PATH + SIGTERM). F1 / F2 never get here in a game.
static void bos_run(const char* v, uint32_t now, uint32_t* osd_at) {
	if (!v[0])
		return;
	if (!strcmp(v, "sys:quick")) {
		*osd_at = now + HOME_TOGGLE_DELAY_MS;
		return;
	}
	if (!strcmp(v, "sys:mute")) {
		SetSpeakerMute(!GetSpeakerMute());
		return;
	}
	if (!strcmp(v, "sys:shot")) {
		system("screenshot.elf --shot >/dev/null 2>&1 &");
		return;
	}
	if (proc_running("nextui.elf") || proc_running("minarch.elf") || proc_running("settings.elf")) {
		bos_write(BOS_ACTION_PATH, v);
		return;
	}
	if (bos_in_game())
		return; // HOME in a standalone emulator or a port: as before, nothing
	char cmd[1024];
	bos_front_cmd(cmd, sizeof(cmd));
	if (!strncmp(v, "app:", 4)) { // the app already in front stays
		char pak[BOS_KEY_VAL + 16];
		snprintf(pak, sizeof(pak), "/%s.pak/", v + 4);
		if (strstr(cmd, pak))
			return;
	}
	pid_t pid = bos_front_pid();
	if (!pid)
		return;
	bos_write(BOS_ACTION_PATH, v);
	bos_write(BOS_LEAVE_PATH, "1");
	kill(pid, SIGTERM);
}

static void bos_key_event(int key, int pressed, uint32_t now, uint32_t* osd_at) {
	BosKey* k = &bos_keys[key];
	if (pressed) {
		memset(k, 0, sizeof(*k));
		k->down = 1;
		k->at = now;
		return;
	}
	if (!k->down)
		return;
	k->down = 0;
	if (k->quick_on_up) {
		*osd_at = now + HOME_TOGGLE_DELAY_MS;
		return;
	}
	if (k->hold_fired)
		return;
	char v[BOS_KEY_VAL];
	BosKeys_value(key, 0, v, sizeof(v)); // a tap (or a long press with no hold action)
	bos_run(v, now, osd_at);
}

// a key held past BOS_HOLD_MS runs its hold action now, if it has one
static void bos_key_tick(uint32_t now, uint32_t* osd_at) {
	for (int key = 0; key < BOSKEY_COUNT; key++) {
		BosKey* k = &bos_keys[key];
		if (!k->down || k->hold_fired || k->no_hold || now - k->at < BOS_HOLD_MS)
			continue;
		char v[BOS_KEY_VAL];
		BosKeys_value(key, 1, v, sizeof(v));
		if (!v[0]) {
			k->no_hold = 1;
			continue;
		}
		k->hold_fired = 1;
		if (!strcmp(v, "sys:quick"))
			k->quick_on_up = 1; // the panel would take the pad mid-press and eat this release as its close
		else
			bos_run(v, now, osd_at);
	}
}

static int bos_key_pending(uint32_t now) { // ms to the next hold threshold, or -1
	int best = -1;
	for (int key = 0; key < BOSKEY_COUNT; key++) {
		BosKey* k = &bos_keys[key];
		if (!k->down || k->hold_fired || k->no_hold)
			continue;
		int r = (int)(k->at + BOS_HOLD_MS - now);
		if (r < 1)
			r = 1;
		if (best < 0 || r < best)
			best = r;
	}
	return best;
}

static int getInt(char* path) {
	int i = 0;
	FILE* file = fopen(path, "r");
	if (file != NULL) {
		fscanf(file, "%i", &i);
		fclose(file);
	}
	return i;
}

// Motor strength varies by model, so the confirmation buzz voltage is tuned
// per device; each tap is 100 ms. Levels chosen by A/B on hardware 2026-08-02:
//   Brick Pro : 2.0 V  (strong motor; 3.3 V felt too harsh, 0.9 V too soft).
//   Brick     : 3.3 V  (weak motor; 1.5 V / 100 ms was imperceptible).
//   others (Smart Pro on tg5040): left at the original 1.5 V, untested.
static void buzz(int taps) {
	const char* device = getenv("DEVICE");
	if (device && strcmp(device, "brickpro") == 0)
		system("echo 2000000 > /sys/class/motor/voltage");
	else if (device && strcmp(device, "brick") == 0)
		system("echo 3300000 > /sys/class/motor/voltage");
	else
		system("echo 1500000 > /sys/class/motor/voltage");
	for (int i = 0; i < taps; i++) {
		if (i)
			usleep(100000);
		system("echo 1 > /sys/class/gpio/gpio227/value");
		usleep(100000);
		system("echo 0 > /sys/class/gpio/gpio227/value");
	}
}

// the settings file, written 800 ms after the last volume / brightness step, off the key loop
static pthread_t save_pt;
static pthread_mutex_t save_mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t save_cv = PTHREAD_COND_INITIALIZER;
static volatile uint32_t save_gen;
static void save_later(void) {
	pthread_mutex_lock(&save_mx);
	save_gen++;
	pthread_cond_signal(&save_cv);
	pthread_mutex_unlock(&save_mx);
}
static void* saveThread(void* arg) {
	(void)arg;
	for (;;) {
		pthread_mutex_lock(&save_mx);
		while (!SettingsSavePending())
			pthread_cond_wait(&save_cv, &save_mx);
		uint32_t g;
		do { // until 800 ms pass with no new step
			g = save_gen;
			struct timespec t;
			clock_gettime(CLOCK_REALTIME, &t);
			t.tv_nsec += 800 * 1000000L;
			t.tv_sec += t.tv_nsec / 1000000000L;
			t.tv_nsec %= 1000000000L;
			while (g == save_gen && pthread_cond_timedwait(&save_cv, &save_mx, &t) == 0)
				;
		} while (g != save_gen);
		pthread_mutex_unlock(&save_mx);
		FlushSettings();
	}
	return NULL;
}

// Low battery (DESIGN.md 5.12), while not charging: a toast at 10 % and again at 5 % (a ready-made picture, as the
// level HUD), and at 2 % a flag the app in front reads (api.c PWR_update): it quick-saves and powers off with the
// "แบตหมด" screen. An app that never takes it (its own loop: YouTube, PPSSPP …) is powered off by keymon 20 s later.
#define BATTERY_CAP_PATH "/sys/class/power_supply/axp2202-battery/capacity"
#define BATTERY_USB_PATH "/sys/class/power_supply/axp2202-usb/online"
#define BATTERY_OFF_PATH "/tmp/bos_battery_off"
#define LANG_PATH "/mnt/SDCARD/.userdata/shared/lang"
static void battery_toast(int pct) {
	char lang[8] = "th", pic[96];
	FILE* lf = fopen(LANG_PATH, "r");
	if (lf) {
		if (fscanf(lf, "%7s", lang) != 1 || strcmp(lang, "en"))
			snprintf(lang, sizeof(lang), "th");
		fclose(lf);
	}
	snprintf(pic, sizeof(pic), HUD_DIR "/bat_%02d_%s.png", pct, lang);
	if (access(pic, F_OK) != 0)
		return;
	FILE* f = fopen(HUD_MSG_PATH, "w");
	if (!f)
		return;
	fprintf(f,
			"{\"type\":\"default\",\"id\":\"com.brickos.battery\",\"duration\":3000,\"size\":0,"
			"\"x\":232,\"y\":76,\"w\":560,\"h\":76,\"message\":\" \",\"font\":\"\",\"bg\":\"%s\",\"icon\":\"\","
			"\"fontsize\":24,\"fontcolor\":\"FFFFFFFF\"}\n",
			pic);
	fclose(f);
}
// The battery log for สถิติ (DESIGN 6.11): "<time> <%> <charging>" every 5 min (on the clock's 5 min marks) and when
// the charger goes in or out; 7 days kept, trimmed once a day. Nothing runs while asleep: the page shows the gap.
#define BATTERY_LOG_PATH "/mnt/SDCARD/.userdata/shared/battery.log"
#define BATTERY_LOG_DAYS 7
static void battery_log_trim(time_t now) {
	FILE* in = fopen(BATTERY_LOG_PATH, "r");
	if (!in)
		return;
	FILE* out = fopen(BATTERY_LOG_PATH ".new", "w");
	if (!out) {
		fclose(in);
		return;
	}
	char line[64];
	long t;
	while (fgets(line, sizeof(line), in))
		if (sscanf(line, "%ld", &t) == 1 && t >= (long)now - BATTERY_LOG_DAYS * 86400L && t <= (long)now + 300)
			fputs(line, out);
	fclose(in);
	fclose(out);
	rename(BATTERY_LOG_PATH ".new", BATTERY_LOG_PATH);
}
static void battery_log(int cap, int usb) {
	static time_t last_slot, last_trim;
	static int last_usb = -1;
	time_t now = time(NULL), slot = now - now % 300;
	if (slot == last_slot && usb == last_usb)
		return;
	last_slot = slot, last_usb = usb;
	if (now - last_trim > 86400 || now < last_trim) {
		last_trim = now;
		battery_log_trim(now);
	}
	FILE* f = fopen(BATTERY_LOG_PATH, "a");
	if (!f)
		return;
	fprintf(f, "%ld %d %d\n", (long)now, cap > 100 ? 100 : cap, usb == 1);
	fclose(f);
}

static void battery_watch(void) { // once a second from watchFnSwitch; reads the battery every 10 s
	static int tick, warned = 100, off_wait = -1;
	if (off_wait >= 0) { // 2 % flag up: the app in front powers off; none took it in 20 s: keymon does
		if (access(BATTERY_OFF_PATH, F_OK) != 0)
			return; // taken
		if (++off_wait >= 20) {
			unlink(BATTERY_OFF_PATH);
			system("sync; /mnt/SDCARD/.system/bin/poweroff_next");
		}
		return;
	}
	if (++tick < 10)
		return;
	tick = 0;
	int cap = getInt(BATTERY_CAP_PATH), usb = getInt(BATTERY_USB_PATH);
	if (cap <= 0)
		return; // not readable
	battery_log(cap, usb);
	if (usb == 1 || cap > 10) {
		warned = 100; // charging or charged: warn again next time
		return;
	}
	if (cap <= 2) {
		FILE* f = fopen(BATTERY_OFF_PATH, "w");
		if (f)
			fclose(f);
		off_wait = 0;
		return;
	}
	int lvl = cap <= 5 ? 5 : 10;
	if (lvl < warned) {
		warned = lvl;
		battery_toast(lvl);
	}
}

static pthread_t fn_pt;
static void* watchFnSwitch(void* arg) {
	int fn_on, fn_was_on;

	fn_on = fn_was_on = getInt(FN_SWITCH_GPIO_PATH);
	SetFnMode(fn_on);

	while (!quit) {
		usleep(1000000);
		if (SettingsSavePending()) // a change made by anything else here (jack, mute, the FN switch)
			save_later();
		if (access(OSD_STATE_PATH, F_OK) == 0) // the quick panel is open: its live values
			osd_status_write();
		battery_watch();

		fn_on = getInt(FN_SWITCH_GPIO_PATH);
		if (fn_on >= 0 && fn_was_on != fn_on) {
			fn_was_on = fn_on;
			SetFnMode(fn_on);
			if (GetFnMode())
				buzz(2);
		}
	}

	return NULL;
}

// Open an input device and add it to epoll. Returns fd or -1.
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

// Close an input device and remove from epoll.
static void close_input_device(int index) {
	if (input_fds[index] < 0)
		return;
	epoll_ctl(epoll_fd, EPOLL_CTL_DEL, input_fds[index], NULL);
	close(input_fds[index]);
	input_fds[index] = -1;
}

// Scan /dev/input/ and open all event devices.
static void scan_input_devices(void) {
	char path[64];

	// Close all existing
	for (int i = 0; i < input_count; i++)
		close_input_device(i);
	input_count = 0;

	// Open all event devices that exist
	for (int i = 0; i < MAX_INPUT_DEVICES; i++) {
		snprintf(path, sizeof(path), INPUT_DIR "/event%d", i);
		int fd = open_input_device(path, i);
		input_fds[i] = fd;
		if (i >= input_count && fd >= 0)
			input_count = i + 1;
	}
}

// The bound button (BTN_ID, -1 = none) and whether it needs MENU held, read
// again whenever the marker changes (one port launch).
static int dpad_shortcut_btn = -1;
static int dpad_shortcut_mod = 0;
static struct stat dpad_shortcut_marker;

// 1 when a port runs and the shortcut is bound
static int dpad_shortcut_armed(void) {
	struct stat st;
	if (stat(PORTS_ACTIVE_PATH, &st) != 0)
		return 0;
	if (st.st_ino != dpad_shortcut_marker.st_ino || st.st_mtime != dpad_shortcut_marker.st_mtime) {
		dpad_shortcut_marker = st;
		int labels[SHORTCUT_COUNT];
		char path[256];
		const char* dir = getenv("USERDATA_PATH");
		dpad_shortcut_btn = -1;
		if (dir && EmuShortcuts_getPath(path, sizeof(path), dir, getenv("DEVICE")) && EmuShortcuts_read(path, labels))
			EmuShortcuts_fromLabel(labels[SHORTCUT_TOGGLE_DPAD_JOYSTICK], &dpad_shortcut_btn, &dpad_shortcut_mod);
	}
	return dpad_shortcut_btn >= 0;
}

// A BTN_ID went down: toggle the flags when it completes the shortcut. The
// press still reaches the port (keymon only listens), as in minarch.
static void dpad_shortcut_pressed(int btn_id, int menu_held) {
	if (!dpad_shortcut_armed() || btn_id != dpad_shortcut_btn || menu_held != dpad_shortcut_mod)
		return;
	if (access(INPUTD_JOYSTICK_PATH, F_OK) == 0) {
		unlink(INPUTD_JOYSTICK_PATH);
		unlink(INPUTD_NO_DPAD_PATH);
		buzz(2); // D-pad
	} else {
		mkdir(INPUTD_PATH, 0755);
		close(open(INPUTD_NO_DPAD_PATH, O_CREAT | O_WRONLY, 0644));
		close(open(INPUTD_JOYSTICK_PATH, O_CREAT | O_WRONLY, 0644));
		buzz(1); // Joystick
	}
}

// D-pad directions (bit per BTN_ID) from the hat, or from ABS_X/ABS_Y
// while the flags send the D-pad there, and L2/R2 from their axes; press edges
// go to dpad_shortcut_pressed.
static uint32_t abs_held = 0;
static void dpad_shortcut_abs(int fd, const struct input_event* ev, int menu_held) {
	uint32_t lo, hi;
	int v = ev->value;
	switch (ev->code) {
	case ABS_HAT0X:
	case ABS_X:
		lo = 1 << PAD_LEFT, hi = 1 << PAD_RIGHT;
		break;
	case ABS_HAT0Y:
	case ABS_Y:
		lo = 1 << PAD_UP, hi = 1 << PAD_DOWN;
		break;
	case ABS_Z:
	case ABS_RZ:
		lo = 0, hi = 1 << (ev->code == ABS_Z ? PAD_L2 : PAD_R2);
		break;
	default:
		return;
	}
	// the hat is -1/0/1, the stick and triggers count past half range
	int threshold = 0;
	if (ev->code != ABS_HAT0X && ev->code != ABS_HAT0Y) {
		struct input_absinfo info;
		threshold = ioctl(fd, EVIOCGABS(ev->code), &info) == 0 ? info.maximum / 2 : 0;
	}
	uint32_t held = (v < -threshold ? lo : 0) | (v > threshold ? hi : 0);
	uint32_t pressed = held & ~abs_held;
	abs_held = (abs_held & ~(lo | hi)) | held;
	for (int id = 0; pressed; id++, pressed >>= 1)
		if (pressed & 1)
			dpad_shortcut_pressed(id, menu_held);
}

static uint32_t now_ms(void) {
	struct timeval tod;
	gettimeofday(&tod, NULL);
	return tod.tv_sec * 1000 + tod.tv_usec / 1000;
}

int main(int argc, char* argv[]) {
	struct sigaction sa = {0};
	sa.sa_handler = on_term;
	sigaction(SIGTERM, &sa, NULL);

	InitSettings();
	SetSettingsSaveDeferred(1);
	pthread_create(&save_pt, NULL, &saveThread, NULL);
	pthread_create(&fn_pt, NULL, &watchFnSwitch, NULL);

	const char* device = getenv("DEVICE");
	int is_brick = device && strcmp(device, "brick") == 0;
	int is_brickpro = device && strcmp(device, "brickpro") == 0;
	// F1/F2: their own keys on the Brick Pro (KEY_F1/KEY_F2, joystick 11/12); on the Brick they are the stick clicks
	int code_f1 = is_brickpro ? KEY_F1 : is_brick ? BTN_THUMBL : -1;
	int code_f2 = is_brickpro ? KEY_F2 : is_brick ? BTN_THUMBR : -1;

	// Create epoll instance
	epoll_fd = epoll_create1(EPOLL_CLOEXEC);
	if (epoll_fd < 0) {
		perror("epoll_create1");
		return 1;
	}

	// Set up inotify on /dev/input/ for hotplug detection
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

	// Initial device scan
	memset(input_fds, -1, sizeof(input_fds));
	scan_input_devices();

	// Input state
	uint32_t val;
	uint32_t select_pressed = 0;
	uint32_t start_pressed = 0;

	// OSD trigger state (Menu long-press)
	uint32_t menu_pressed = 0;
	uint32_t menu_press_start = 0;
	int menu_long_fired = 0;
	// Brick Pro Home: the toggle is deferred (see CODE_HOME below); 0 = none due
	uint32_t home_toggle_at = 0;

	uint32_t up_pressed = 0;
	uint32_t up_just_pressed = 0;
	uint32_t up_repeat_at = 0;

	uint32_t down_pressed = 0;
	uint32_t down_just_pressed = 0;
	uint32_t down_repeat_at = 0;

	uint32_t then = now_ms();

	struct epoll_event events[16];
	struct input_event input_ev;

	while (!quit) {
		// Compute timeout: if a key is held, wake up for repeat; otherwise block longer
		int timeout_ms;
		uint32_t now = now_ms();
		if (menu_pressed && !menu_long_fired) {
			uint32_t remaining_lp = (menu_press_start + LONG_PRESS_MS > now) ? (menu_press_start + LONG_PRESS_MS - now) : 1;
			// Poll at most every 500 ms until the long-press threshold
			timeout_ms = (int)(remaining_lp < 500 ? remaining_lp : 500);
		} else if (up_pressed || down_pressed) {
			uint32_t next_repeat = up_pressed ? up_repeat_at : down_repeat_at;
			if (up_pressed && down_pressed)
				next_repeat = up_repeat_at < down_repeat_at ? up_repeat_at : down_repeat_at;
			int remaining = (int)(next_repeat - now);
			timeout_ms = remaining > 0 ? remaining : 1;
		} else if (home_toggle_at) {
			int remaining = (int)(home_toggle_at - now);
			timeout_ms = remaining > 0 ? remaining : 1;
		} else if (bos_key_pending(now) >= 0) {
			timeout_ms = bos_key_pending(now);
		} else {
			timeout_ms = 1000; // idle — wake up occasionally
		}

		int nfds = epoll_wait(epoll_fd, events, 16, timeout_ms);
		if (nfds < 0) {
			if (errno == EINTR)
				continue;
			break;
		}

		now = now_ms();
		if (now - then > (uint32_t)timeout_ms + STALE_INPUT_SLACK_MS) {
			// Ignore stale input after sleep
			select_pressed = 0;
			start_pressed = 0;
			menu_pressed = 0;
			menu_long_fired = 0;
			up_pressed = up_just_pressed = 0;
			down_pressed = down_just_pressed = 0;
			up_repeat_at = 0;
			down_repeat_at = 0;
			abs_held = 0;
			memset(bos_keys, 0, sizeof(bos_keys));
			// Drain all input fds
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
				// Hotplug event — drain inotify buffer and rescan devices
				char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
				while (read(inotify_fd, buf, sizeof(buf)) > 0)
					;
				scan_input_devices();
				continue;
			}

			// Input event from an event device
			int idx = tag & 0x00FFFFFF;
			if (idx >= MAX_INPUT_DEVICES || input_fds[idx] < 0)
				continue;

			while (read(input_fds[idx], &input_ev, sizeof(input_ev)) == sizeof(input_ev)) {
				if (input_ev.type == EV_SW) {
					if (input_ev.code == CODE_JACK)
						SetJack(input_ev.value);
				}
				val = input_ev.value;
				if (input_ev.type == EV_ABS && is_brick)
					dpad_shortcut_abs(input_fds[idx], &input_ev, menu_pressed);
				if (input_ev.type != EV_KEY || val > REPEAT)
					continue;
				if (val == PRESSED && is_brick)
					for (int id = 0; id < SHORTCUT_BUTTON_COUNT; id++)
						if (pad_codes[id] == input_ev.code)
							dpad_shortcut_pressed(id, menu_pressed);
				// Any other key pressed while MENU is held is a combo
				// (MENU+button game shortcut or binding, MENU+SELECT quit,
				// volume/brightness chords) — never pop the OSD on those.
				if (val == PRESSED && menu_pressed && input_ev.code != CODE_MENU2)
					menu_long_fired = 1;
				if (val != REPEAT) {
					int code = input_ev.code;
					int bk = code == CODE_HOME ? BOSKEY_HOME : code == code_f1 ? BOSKEY_F1 : code == code_f2 ? BOSKEY_F2 : -1;
					// in a game the F keys stay the game's (its own shortcuts; the Brick's L3/R3): HOME only there
					if (bk > BOSKEY_HOME && bos_in_game())
						bk = -1;
					if (bk >= 0)
						bos_key_event(bk, val == PRESSED, now, &home_toggle_at);
				}
				switch (input_ev.code) {
				case CODE_PLUS:
					up_pressed = up_just_pressed = val;
					if (val)
						up_repeat_at = now + REPEAT_DELAY_MS;
					break;
				case CODE_MINUS:
					down_pressed = down_just_pressed = val;
					if (val)
						down_repeat_at = now + REPEAT_DELAY_MS;
					break;
				case CODE_MENU0: // BTN_SELECT (314) — physical Select button
					select_pressed = val;
					break;
				case CODE_MENU1: // BTN_START (315) — physical Start button
					start_pressed = val;
					break;
				case CODE_MENU2: // BTN_MODE (316) — physical Menu button
					if (val == PRESSED) {
						menu_pressed = 1;
						menu_press_start = now;
						menu_long_fired = 0;
					} else if (val == RELEASED) {
						menu_pressed = 0;
						menu_long_fired = 0;
					}
					break;
				case CODE_HOME: // KEY_HOMEPAGE (172) — Brick Pro Home button
					// The original Brick has no Home button and never emits this;
					// on the Brick Pro a short press toggles the OSD. Menu long-press
					// (above) still works on both. Toggle on the RELEASE edge: once
					// the OSD is up, trimui_osdd grabs the virtual pad that carries
					// Home, so keymon never sees the closing press — the daemon
					// handles that itself (device/brickpro/trimui_osdd maps Home to
					// its cancel key, acting on button-up). Toggling on the press
					// edge let the daemon grab the pad mid-press and consume the
					// release of the very same press as a cancel, so the OSD
					// flashed and closed. Toggling on the release edge was not
					// enough either: the daemon also holds the pad open while
					// hidden and only discards its copy of the release once its
					// SDL loop has pumped it, while it polls /tmp/show_osdd every
					// 33 ms — so a show written at the release instant usually
					// activated the panel first, and the same release then closed
					// it (verified 2026-09-19 by injection: 9 of 10 taps flashed).
					// Defer the toggle by HOME_TOGGLE_DELAY_MS so the daemon has
					// discarded the release before the panel comes up. Repeat (2)
					// is filtered out above.
					// Brick OS: the toggle now comes from the key's tap or hold action (bos_key_event)
					break;
				default:
					break;
				}
			}
		}

		bos_key_tick(now, &home_toggle_at);

		// Deferred Brick Pro Home toggle (see CODE_HOME above)
		if (home_toggle_at && (int)(now - home_toggle_at) >= 0) {
			home_toggle_at = 0;
			toggle_osd();
		}

		// Check menu long-press threshold — trigger OSD (swallowed while a
		// frontend holds the suppress flag during button-bind capture)
		// Brick OS: MENU held is the Game Switcher (DESIGN.md 6.2, minarch); the quick menu stays on the Home key
		if (menu_pressed && !menu_long_fired && now - menu_press_start >= LONG_PRESS_MS) {
			menu_long_fired = 1;
		}

		// Handle key repeat for volume/brightness
		if (up_just_pressed || (up_pressed && now >= up_repeat_at)) {
			if (select_pressed) {
				val = GetBrightness();
				if (val < BRIGHTNESS_MAX)
					SetBrightness(++val);
				bos_hud("bri", val);
			} else if (start_pressed) {
				val = GetColortemp();
				if (val < COLORTEMP_MAX)
					SetColortemp(++val);
				bos_hud("ct", val);
			} else {
				if (GetSpeakerMute())
					SetSpeakerMute(0);
				val = GetVolume();
				if (val < VOLUME_MAX)
					SetVolume(++val);
				bos_hud("vol", val);
			}

			save_later();
			if (up_just_pressed)
				up_just_pressed = 0;
			else
				up_repeat_at += REPEAT_RATE_MS;
		}

		if (down_just_pressed || (down_pressed && now >= down_repeat_at)) {
			if (select_pressed) {
				val = GetBrightness();
				if (val > BRIGHTNESS_MIN)
					SetBrightness(--val);
				bos_hud("bri", val);
			} else if (start_pressed) {
				val = GetColortemp();
				if (val > COLORTEMP_MIN)
					SetColortemp(--val);
				bos_hud("ct", val);
			} else {
				if (GetSpeakerMute())
					SetSpeakerMute(0);
				val = GetVolume();
				if (val > VOLUME_MIN)
					SetVolume(--val);
				bos_hud("vol", val);
			}

			save_later();
			if (down_just_pressed)
				down_just_pressed = 0;
			else
				down_repeat_at += REPEAT_RATE_MS;
		}
	}

	// Cleanup
	for (int i = 0; i < input_count; i++)
		close_input_device(i);
	close(inotify_fd);
	close(epoll_fd);

	pthread_cancel(fn_pt);
	pthread_join(fn_pt, NULL);
	FlushSettings();
}
