// wizard_ra.c - เล่นกับเพื่อน with other devices (DESIGN.md 7.10): RetroArch rooms.
#define _GNU_SOURCE // strcasestr
//
// The wizard's first page. สร้างห้อง / หาห้องออนไลน์ / ใส่ที่อยู่ห้อง hand the game to RetroArch (the PC / phone
// release core in SYSTEM/retroarch/cores) through two files netplay-prelaunch.sh reads: /tmp/netplay_ra (shell
// variables: RA_ROLE, RA_IP, RA_PORT, RA_MITM) and /tmp/netplay_ra.cfg (RetroArch settings for the room).
// กับ Brick ใกล้ ๆ goes on to the wizard's own pages (USB cable / hotspot / WiFi).
#include <dlfcn.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <sys/stat.h>
#include <zlib.h>
#include <msettings.h>
#include "api.h"
#include "bos_ui.h"
#include "cjson/cJSON.h"
#include "defines.h"
#include "i18n.h"
#include "ui_keyboard.h"
#include "ui_listview.h"
#include "utils.h"
#include "wizard.h"
#include "wizard_ra.h"

#define RA_PORT_DEFAULT 55435
#define RA_SETTINGS SHARED_USERDATA_PATH "/netplay_ra.txt"
#define RA_LOBBY_URL "http://lobby.libretro.com/list/"
#define RA_LOBBY_FILE "/tmp/ra_lobby.json"
#define RA_MAX_ROOMS 64

// ---- the game and the core ----
static char ra_exe[64];		  // the pak's core file name (EMU_EXE, from --caps core=)
static char ra_core_name[64]; // as RetroArch names it ("FCEUmm"), from the core itself
static char ra_core_ver[64];  // "(SVN) 5cd4a43"
static uint32_t ra_crc;		  // the game file's CRC32, 0 = not read (a big disc image)
static const char* ra_game;
static const char* ra_rom;

static void parseExe(const char* caps) {
	ra_exe[0] = 0;
	const char* c = caps ? strstr(caps, "core=") : NULL;
	if (!c)
		return;
	snprintf(ra_exe, sizeof(ra_exe), "%s", c + 5);
	ra_exe[strcspn(ra_exe, ",")] = 0;
	// GBA online plays mGBA whatever the pak runs (netplay-prelaunch.sh does the same): PC RetroArch ships mGBA,
	// not gpSP, and mGBA stays in sync with a PC (measured 2026-12-02); online play never touches Brick OS's states
	if (!strcmp(ra_exe, "gpsp"))
		snprintf(ra_exe, sizeof(ra_exe), "mgba");
}

static void corePath(char* out, size_t size) {
	snprintf(out, size, "%s/retroarch/cores/%s_libretro.so", SYSTEM_PATH, ra_exe);
}

bool WizRA_available(const WizArgs* a) {
	parseExe(a->caps);
	if (!ra_exe[0] || !a->rom || !a->rom[0])
		return false;
	char path[MAX_PATH];
	corePath(path, sizeof(path));
	return exists(path);
}

// The name and version RetroArch shows in its lobby come from the core (retro_get_system_info)
struct ra_sysinfo {
	const char* library_name;
	const char* library_version;
	const char* valid_extensions;
	bool need_fullpath;
	bool block_extract;
};
static void readCore(void) {
	ra_core_name[0] = ra_core_ver[0] = 0;
	char path[MAX_PATH];
	corePath(path, sizeof(path));
	void* h = dlopen(path, RTLD_LAZY | RTLD_LOCAL);
	if (!h)
		return;
	void (*info)(struct ra_sysinfo*) = (void (*)(struct ra_sysinfo*))dlsym(h, "retro_get_system_info");
	if (info) {
		struct ra_sysinfo si = {0};
		info(&si);
		snprintf(ra_core_name, sizeof(ra_core_name), "%s", si.library_name ? si.library_name : "");
		snprintf(ra_core_ver, sizeof(ra_core_ver), "%s", si.library_version ? si.library_version : "");
	}
	dlclose(h);
}

// RetroArch's content CRC is the file's CRC32 (checked against Steam RetroArch, 2026-12-01). A disc image is
// not read (too slow); its rooms are found by name.
static void readCrc(void) {
	ra_crc = 0;
	struct stat st;
	if (stat(ra_rom, &st) != 0 || st.st_size > 32 * 1024 * 1024)
		return;
	FILE* f = fopen(ra_rom, "rb");
	if (!f)
		return;
	unsigned char buf[65536];
	uLong crc = crc32(0L, Z_NULL, 0);
	size_t n;
	while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
		crc = crc32(crc, buf, (uInt)n);
	fclose(f);
	ra_crc = (uint32_t)crc;
}

// ---- the room settings the player keeps (public, password, name) and recent addresses ----
static struct {
	int pub;
	char password[64];
	char nick[32];
	char recent[3][48];
} rs;

static void settingsLoad(void) {
	memset(&rs, 0, sizeof(rs));
	rs.pub = 1;
	snprintf(rs.nick, sizeof(rs.nick), "Brick");
	FILE* f = fopen(RA_SETTINGS, "r");
	if (!f)
		return;
	char line[160];
	int nr = 0;
	while (fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\r\n")] = 0;
		if (!strncmp(line, "public=", 7))
			rs.pub = atoi(line + 7) != 0;
		else if (!strncmp(line, "password=", 9))
			snprintf(rs.password, sizeof(rs.password), "%s", line + 9);
		else if (!strncmp(line, "nick=", 5) && line[5])
			snprintf(rs.nick, sizeof(rs.nick), "%s", line + 5);
		else if (!strncmp(line, "recent=", 7) && nr < 3)
			snprintf(rs.recent[nr++], sizeof(rs.recent[0]), "%s", line + 7);
	}
	fclose(f);
}
static void settingsSave(void) {
	FILE* f = fopen(RA_SETTINGS, "w");
	if (!f)
		return;
	fprintf(f, "public=%d\npassword=%s\nnick=%s\n", rs.pub, rs.password, rs.nick);
	for (int i = 0; i < 3; i++)
		if (rs.recent[i][0])
			fprintf(f, "recent=%s\n", rs.recent[i]);
	fclose(f);
}
static void recentAdd(const char* addr) {
	char keep[3][48];
	int n = 0;
	snprintf(keep[n++], sizeof(keep[0]), "%s", addr);
	for (int i = 0; i < 3 && n < 3; i++)
		if (rs.recent[i][0] && strcmp(rs.recent[i], addr))
			snprintf(keep[n++], sizeof(keep[0]), "%s", rs.recent[i]);
	memset(rs.recent, 0, sizeof(rs.recent));
	for (int i = 0; i < n; i++)
		snprintf(rs.recent[i], sizeof(rs.recent[0]), "%s", keep[i]);
}

// ---- what netplay-prelaunch.sh reads ----
static void shq(FILE* f, const char* key, const char* v) { // KEY='value' with ' escaped
	fprintf(f, "%s='", key);
	for (const char* p = v; *p; p++)
		if (*p == '\'')
			fputs("'\\''", f);
		else
			fputc(*p, f);
	fputs("'\n", f);
}
static void cfgq(FILE* f, const char* key, const char* v) { // RetroArch: key = "value" (no " inside)
	fprintf(f, "%s = \"", key);
	for (const char* p = v; *p; p++)
		if (*p != '"' && *p != '\n')
			fputc(*p, f);
	fputs("\"\n", f);
}
static bool writeRoom(const char* role, const char* ip, int port, const char* mitm, const char* password, bool pub) {
	FILE* f = fopen("/tmp/netplay_ra.cfg", "w");
	if (!f)
		return false;
	cfgq(f, "netplay_nickname", rs.nick);
	cfgq(f, "netplay_password", password ? password : "");
	if (!strcmp(role, "host")) {
		cfgq(f, "netplay_public_announce", pub ? "true" : "false");
		cfgq(f, "netplay_use_mitm_server", pub ? "true" : "false"); // a public room plays through the relay
	} else {
		cfgq(f, "netplay_public_announce", "false");
		cfgq(f, "netplay_use_mitm_server", "false");
	}
	fclose(f);
	f = fopen("/tmp/netplay_ra", "w");
	if (!f)
		return false;
	char p[16];
	snprintf(p, sizeof(p), "%d", port);
	shq(f, "RA_ROLE", role);
	shq(f, "RA_IP", ip ? ip : "");
	shq(f, "RA_PORT", p);
	shq(f, "RA_MITM", mitm ? mitm : "");
	fclose(f);
	return true;
}

// ---- shared drawing ----
static ListView lv;
static const char* T(const char* s) { return I18N_text(s); }

static bool ensureWifi(void) { // the wizard's own WiFi page when not connected (B returns false)
	WizSession tmp;
	memset(&tmp, 0, sizeof(tmp));
	return wiz_wifi_ensure_connected(&tmp) == 0;
}
static void localIp(char* out, size_t size) {
	out[0] = 0;
	struct ifaddrs *ifs, *i;
	if (getifaddrs(&ifs) != 0)
		return;
	for (i = ifs; i; i = i->ifa_next)
		if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET && !strcmp(i->ifa_name, "wlan0")) {
			inet_ntop(AF_INET, &((struct sockaddr_in*)i->ifa_addr)->sin_addr, out, size);
			break;
		}
	freeifaddrs(ifs);
}

// A message card: the reason, what to do, then two choices (DESIGN 7.10 เข้าไม่ได้). 1 the second choice, 0 back.
static int askCard(const char* icon, uint32_t colour, const char* title, const char* body, const char* first,
				   const char* second) {
	int sel = 0;
	bool dirty = true;
	while (1) {
		GFX_startFrame();
		PAD_poll();
		if (second && (PAD_justPressed(BTN_UP) || PAD_justPressed(BTN_DOWN)))
			sel = !sel, dirty = true;
		if (PAD_justPressed(BTN_B))
			return 0;
		if (PAD_justPressed(BTN_A))
			return sel;
		PWR_update(&dirty, NULL, NULL, NULL);
		if (!dirty) {
			GFX_sync();
			continue;
		}
		dirty = false;
		SDL_Surface* s = wiz_screen;
		const BosTheme* th = BOS_theme();
		SDL_FillRect(s, NULL, BOS_map(s, BOS_C_BG));
		BOS_statusBar(s, T("Play together"));
		int cx = s->w / 2, y = BOS_px(110), ic = BOS_px(96);
		BOS_icon(s, icon, colour, 1, cx - ic / 2, y, ic);
		y += ic + BOS_px(18);
		BOS_text(s, title, 48, 700, BOS_C_TEXT, 1, cx - BOS_textW(title, 48, 700) / 2, y);
		y += BOS_lineH(48) + BOS_px(14);
		char line[256];
		const char* p = body;
		while (*p) { // centred lines split at '\n'
			size_t n = strcspn(p, "\n");
			snprintf(line, sizeof(line), "%.*s", (int)n, p);
			BOS_text(s, line, 30, 400, BOS_C_TEXT2, 1, cx - BOS_textW(line, 30, 400) / 2, y);
			y += BOS_lineH(30) + BOS_px(6);
			p += n;
			if (*p)
				p++;
		}
		y += BOS_px(28);
		int gx = BOS_px(40), gw = s->w - 2 * gx, rh = BOS_px(96);
		int nrows = second ? 2 : 1;
		BOS_rrect(s, gx, y, gw, nrows * rh, BOS_px(24), th->surface);
		const char* rows[2] = {first, second};
		for (int i = 0; i < nrows; i++) {
			int ry = y + i * rh;
			if (i == sel)
				BOS_rrect(s, gx - BOS_px(8), ry - BOS_px(2), gw + BOS_px(16), rh + BOS_px(4), BOS_px(20), th->focus);
			BOS_textMid(s, rows[i], 40, i == sel ? 600 : 500, i == sel ? th->onfocus : BOS_C_TEXT, 1, gx + BOS_px(28),
						ry + rh / 2);
		}
		BosHint h[2] = {{"A", T("Select")}, {"B", T("Back")}}; // the first is drawn rightmost (DESIGN 5.2)
		BOS_hintBar(s, h, 2, NULL, 0);
		GFX_flip(s);
	}
}

// ---- 1. เล่นกับเพื่อน ----
static bool avail;
enum { R_HOST, R_LOBBY, R_ADDR, R_NEAR };
static int startRows[4], nStart;
static void startRow(void* ctx, int i, bool hot, ListViewRow* r) {
	(void)ctx, (void)hot;
	static const char* label[4] = {"Create a room", "Find a room", "Enter a room address", "With a Brick nearby"};
	static const char* sub[4] = {"Friends join from a PC, a phone or another device", "On this Wi-Fi and online",
								 "The IP or code a friend sent", "USB-C cable / hotspot (as before)"};
	static const char* icon[4] = {"plus", "globe", "link", "users"};
	static const uint32_t col[4] = {BOS_C_PRIMARY, BOS_C_OK, 0xBF5AF2, 0xFF9F0A};
	int k = startRows[i];
	r->label = T(label[k]);
	r->sub = T(sub[k]);
	r->sq_icon = icon[k];
	r->sq_color = col[k];
	r->chevron = true;
}

// ---- 2. สร้างห้อง ----
static void hostRow(void* ctx, int i, bool hot, ListViewRow* r) {
	(void)ctx, (void)hot;
	switch (i) {
	case 0:
		r->label = T("Let others see the room");
		r->sub = T("Listed in RetroArch's rooms, played through the relay");
		r->sq_icon = "globe", r->sq_color = BOS_C_OK;
		r->toggle = rs.pub ? 2 : 1;
		break;
	case 1:
		r->label = T("Password");
		r->sq_icon = "lock", r->sq_color = 0x8E8E93;
		r->pill = rs.password[0] ? "••••" : T("None");
		r->chevron = true;
		break;
	case 2:
		r->label = T("Name in the room");
		r->sq_icon = "user", r->sq_color = BOS_C_PRIMARY;
		r->pill = rs.nick;
		r->chevron = true;
		break;
	default:
		r->label = T("Open the room");
		r->sq_icon = "play", r->sq_color = BOS_C_PRIMARY;
		break;
	}
}

// ---- 3. ห้องพร้อมแล้ว (before the game: a friend joins while it runs) ----
static int roomInfo(void) { // 1 start, 0 back
	char ip[32];
	localIp(ip, sizeof(ip));
	bool dirty = true;
	while (1) {
		GFX_startFrame();
		PAD_poll();
		if (PAD_justPressed(BTN_B))
			return 0;
		if (PAD_justPressed(BTN_START) || PAD_justPressed(BTN_A))
			return 1;
		PWR_update(&dirty, NULL, NULL, NULL);
		if (!dirty) {
			GFX_sync();
			continue;
		}
		dirty = false;
		SDL_Surface* s = wiz_screen;
		const BosTheme* th = BOS_theme();
		SDL_FillRect(s, NULL, BOS_map(s, BOS_C_BG));
		BOS_statusBar(s, T("Play together"));
		char sub[160];
		snprintf(sub, sizeof(sub), "%s · %s", ra_game, T(rs.pub ? "Public room" : "Private room"));
		int y = BOS_px(64) + BOS_largeTitle(s, BOS_px(64), T("The room is ready"), sub);
		int gx = BOS_px(40), gw = s->w - 2 * gx, ch = BOS_px(220);
		BOS_rrect(s, gx, y, gw, ch, BOS_px(24), th->surface);
		int tx = gx + BOS_px(32), ty = y + BOS_px(26);
		if (rs.pub) {
			BOS_text(s, T("Tell your friend: RetroArch › Netplay › find the room named"), 26, 400, BOS_C_TEXT2, 1, tx, ty);
			BOS_text(s, rs.nick, 64, 700, BOS_C_TEXT, 1, tx, ty + BOS_px(40));
		} else {
			BOS_text(s, T("Tell your friend (same Wi-Fi): RetroArch › Netplay › connect to"), 26, 400, BOS_C_TEXT2, 1, tx,
					 ty);
			BOS_text(s, ip[0] ? ip : "—", 64, 700, BOS_C_TEXT, 1, tx, ty + BOS_px(40));
		}
		char need[200];
		snprintf(need, sizeof(need), T("Your friend needs the same game file and the %s core"), ra_core_name);
		BOS_text(s, need, 26, 400, BOS_C_TEXTOFF, 1, tx, ty + BOS_px(140));
		BOS_text(s, T("The game starts now; your friend joins while it runs"), 26, 400, BOS_C_TEXTOFF, 1, gx + BOS_px(28),
				 y + ch + BOS_px(14));
		BosHint h[1] = {{"B", T("Back")}};
		BosHint l[1] = {{"START", T("Start the game")}};
		BOS_hintBar(s, h, 1, l, 1);
		GFX_flip(s);
	}
}

// ---- 4. หาห้องออนไลน์ ----
typedef struct {
	char user[48], country[8], frontend[48], ip[48], mitm_ip[48], mitm_session[48], game[96], core[48];
	int port, mitm_port, host_method;
	bool password, connectable, ok, lan; // lan: answered on this Wi-Fi, joined at its own address
	enum { WHY_NONE, WHY_GAME, WHY_CORE, WHY_FILE, WHY_CORE_VER, WHY_CLOSED } why; // why it can't be joined
	const char* sub;
	char subbuf[400];
} Room;
static Room rooms[RA_MAX_ROOMS];
static int nrooms, nok;
static int lobbyMap[RA_MAX_ROOMS + 2], nlobby; // list rows -> rooms (-1: the header "Same Wi-Fi", -2: "Online")

// The emulators of one console as RetroArch names them: a room on another one of ours is listed (it can't be
// joined, and says which emulator it needs), so a friend's room never just goes missing (DESIGN.md 7.10 หาห้อง)
static const char* const consoles[][9] = {
	{"PCSX-ReARMed", "Beetle PSX", "Beetle PSX HW", "SwanStation", "DuckStation", "Mednafen PSX", "Mednafen PSX HW"},
	{"FCEUmm", "Nestopia", "Nestopia UE", "Mesen", "QuickNES", "bnes"},
	{"Snes9x", "Snes9x 2010", "Snes9x 2005", "Snes9x 2005 Plus", "Snes9x 2002", "bsnes", "bsnes-hd beta", "Mesen-S",
	 "Beetle Supafaust"},
	{"gpSP", "mGBA", "VBA-M", "VBA Next", "Beetle GBA", "Meteor"},
	{"Gambatte", "SameBoy", "mGBA", "Gearboy", "TGB Dual", "VBA-M", "Emux GB"},
	{"Genesis Plus GX", "Genesis Plus GX Wide", "PicoDrive", "BlastEm", "ClownMDEmu"},
	{"Beetle PCE Fast", "Beetle PCE", "Beetle SuperGrafx", "Geargrafx"},
	{"FinalBurn Neo", "FB Alpha", "MAME 2003-Plus", "MAME 2003", "MAME 2010", "MAME"},
	{"Stella", "Stella 2014"},
	{"Gearsystem", "SMS Plus GX", "Genesis Plus GX", "PicoDrive"},
	{"Beetle NeoPop", "RACE"},
	{"Beetle WonderSwan", "Beetle Cygne"},
	{"Handy", "Beetle Lynx"},
};
static bool sameConsole(const char* core) {
	if (!strcasecmp(core, ra_core_name))
		return true;
	for (size_t g = 0; g < sizeof(consoles) / sizeof(consoles[0]); g++) {
		bool ours = false, theirs = false;
		for (int k = 0; k < 9 && consoles[g][k]; k++) {
			ours |= !strcasecmp(consoles[g][k], ra_core_name);
			theirs |= !strcasecmp(consoles[g][k], core);
		}
		if (ours && theirs)
			return true;
	}
	return false;
}

// RetroArch's "frontend": "win32 x64", "android ARMv8", "darwin ARMv8" (iPhone / iPad, and Apple-chip Macs: the
// same name), "darwin x64" (Mac), "unix ARMv8" (Linux handhelds)...
static const char* devIcon(const char* fe) {
	if (strcasestr(fe, "android") || strcasestr(fe, "ios") || (strcasestr(fe, "darwin") && strcasestr(fe, "ARM")))
		return "user";
	if (strcasestr(fe, "ARM"))
		return "pad";
	return "display";
}
static const char* devWord(const char* fe) {
	if (strcasestr(fe, "android"))
		return "Android";
	if (strcasestr(fe, "ios") || (strcasestr(fe, "darwin") && strcasestr(fe, "ARM")))
		return "iOS";
	if (strcasestr(fe, "darwin") || strcasestr(fe, "mac") || strcasestr(fe, "osx")) // before "win": darWIN
		return "Mac";
	if (strcasestr(fe, "win"))
		return "Windows";
	if (strcasestr(fe, "mac") || strcasestr(fe, "osx"))
		return "Mac";
	return "Linux";
}
static const char* jstr(cJSON* o, const char* k) {
	cJSON* v = cJSON_GetObjectItemCaseSensitive(o, k);
	return cJSON_IsString(v) && v->valuestring ? v->valuestring : "";
}
static int jnum(cJSON* o, const char* k) {
	cJSON* v = cJSON_GetObjectItemCaseSensitive(o, k);
	return cJSON_IsNumber(v) ? v->valueint : 0;
}
static bool jbool(cJSON* o, const char* k) {
	return cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, k));
}

// A disc image (no CRC read): the room's game name against ours without " (Track 1)" and the like
static bool sameName(const char* room) {
	char base[160];
	snprintf(base, sizeof(base), "%s", ra_game);
	char* t = strcasestr(base, " (Track");
	if (t)
		*t = 0;
	return room[0] && (strcasestr(room, base) || strcasestr(base, room));
}

static void showBusy(const char* text) {
	SDL_Surface* s = wiz_screen;
	SDL_FillRect(s, NULL, BOS_map(s, BOS_C_BG));
	BOS_statusBar(s, T("Play together"));
	BOS_textMid(s, text, 40, 600, BOS_C_TEXT, 1, (s->w - BOS_textW(text, 40, 600)) / 2, s->h / 2);
	GFX_flip(s);
}

// Can it be joined, and the row's second line
static void roomVerdict(Room* r, uint32_t crc, const char* core_ver) {
	bool same_crc = ra_crc && crc ? crc == ra_crc : sameName(r->game);
	bool relay = r->host_method == 3 && r->mitm_ip[0];
	r->why = !same_crc && !sameName(r->game)		   ? WHY_GAME
			 : strcasecmp(r->core, ra_core_name)		   ? WHY_CORE
			 : !same_crc								   ? WHY_FILE // the name matches, the file is another dump
			 : strcmp(core_ver, ra_core_ver)			   ? WHY_CORE_VER
			 : !r->connectable && !relay && !r->lan ? WHY_CLOSED
													   : WHY_NONE;
	r->ok = r->why == WHY_NONE;
	r->sub = r->subbuf;
	if (r->ok) { // the Wi-Fi's rooms sit under their own heading: the device only
		if (r->lan)
			snprintf(r->subbuf, sizeof(r->subbuf), "%s%s%s", devWord(r->frontend), r->password ? " · " : "",
					 r->password ? T("Password") : "");
		else
			snprintf(r->subbuf, sizeof(r->subbuf), "%s · %s%s%s", devWord(r->frontend), r->country,
					 r->password ? " · " : "", r->password ? T("Password") : "");
		return;
	}
	char why[320];
	if (r->why == WHY_GAME)
		snprintf(why, sizeof(why), T("Playing %s"), r->game);
	else if (r->why == WHY_CORE)
		snprintf(why, sizeof(why), T("Uses %s (the Brick uses %s)"), r->core, ra_core_name);
	else
		snprintf(why, sizeof(why), "%s", T(r->why == WHY_FILE		  ? "A different game file"
										 : r->why == WHY_CORE_VER ? "A different core version"
																  : "Your friend's network is closed"));
	snprintf(r->subbuf, sizeof(r->subbuf), "%s: %s", T("Can't join"), why);
}

// Rooms on this Wi-Fi: RetroArch answers a broadcast "RANQ" on its port with an ad (netplay_frontend.c
// struct ad_packet, 688 bytes), with or without the relay or the public list, so a PC room at home is joined
// at its own address (2026-12-03: a PC room without the relay was listed but could only be joined by typing it)
#define RA_AD_SIZE 688
static uint32_t rd32(const unsigned char* b) { return (uint32_t)b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3]; }
static void lanDiscover(void) {
	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (fd < 0)
		return;
	int on = 1;
	setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &on, sizeof(on));
	uint32_t q = htonl(0x52414E51); // RANQ
	uint32_t start = SDL_GetTicks();
	for (int ask = 0; SDL_GetTicks() - start < 900;) {
		if (ask < 2 && SDL_GetTicks() - start >= (uint32_t)ask * 400) { // twice: a broadcast can be lost
			struct sockaddr_in to = {0};
			to.sin_family = AF_INET;
			to.sin_port = htons(RA_PORT_DEFAULT);
			to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
			sendto(fd, &q, sizeof(q), 0, (struct sockaddr*)&to, sizeof(to));
			struct ifaddrs *ifs, *i; // and each network's own broadcast address: some routers drop 255.255.255.255
			if (!getifaddrs(&ifs)) {
				for (i = ifs; i; i = i->ifa_next)
					if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET && (i->ifa_flags & IFF_BROADCAST) &&
						!(i->ifa_flags & IFF_LOOPBACK) && i->ifa_broadaddr) {
						to.sin_addr = ((struct sockaddr_in*)i->ifa_broadaddr)->sin_addr;
						sendto(fd, &q, sizeof(q), 0, (struct sockaddr*)&to, sizeof(to));
					}
				freeifaddrs(ifs);
			}
			ask++;
		}
		struct pollfd pf = {fd, POLLIN, 0};
		if (poll(&pf, 1, 50) <= 0)
			continue;
		unsigned char b[RA_AD_SIZE + 16];
		struct sockaddr_in from;
		socklen_t fl = sizeof(from);
		ssize_t n = recvfrom(fd, b, sizeof(b), 0, (struct sockaddr*)&from, &fl);
		if (n != RA_AD_SIZE || rd32(b) != 0x52414E53 || nrooms >= RA_MAX_ROOMS) // RANS
			continue;
		char ip[48], core[33], ver[33];
		inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
		int port = (int)rd32(b + 8);
		snprintf(core, sizeof(core), "%.32s", (char*)b + 80);
		snprintf(ver, sizeof(ver), "%.32s", (char*)b + 112);
		if (!sameConsole(core)) // another console: not listed
			continue;
		bool dup = false; // the same room answering both broadcasts
		for (int k = 0; k < nrooms; k++)
			dup |= rooms[k].lan && !strcmp(rooms[k].ip, ip) && rooms[k].port == port;
		if (dup)
			continue;
		Room* r = &rooms[nrooms++];
		memset(r, 0, sizeof(*r));
		r->lan = r->connectable = true;
		snprintf(r->user, sizeof(r->user), "%.32s", (char*)b + 16);
		snprintf(r->frontend, sizeof(r->frontend), "%.32s", (char*)b + 48);
		snprintf(r->game, sizeof(r->game), "%.95s", (char*)b + 176);
		snprintf(r->ip, sizeof(r->ip), "%s", ip);
		snprintf(r->core, sizeof(r->core), "%s", core);
		r->port = port > 0 ? port : RA_PORT_DEFAULT;
		r->password = rd32(b + 12) != 0;
		roomVerdict(r, rd32(b + 4), ver);
	}
	close(fd);
}
static bool lanHas(const char* user, const char* game) { // a list room that is one of ours on this Wi-Fi
	for (int k = 0; k < nrooms; k++)
		if (rooms[k].lan && !strcmp(rooms[k].user, user) && !strcmp(rooms[k].game, game))
			return true;
	return false;
}

static bool lobbyFetch(void) {
	showBusy(T("Finding rooms…"));
	nrooms = 0;
	lanDiscover();
	int lan = nrooms;
	unlink(RA_LOBBY_FILE);
	if (system("wget -q -T 10 -O " RA_LOBBY_FILE " " RA_LOBBY_URL) != 0)
		return lan > 0; // no internet: this Wi-Fi's rooms still
	FILE* f = fopen(RA_LOBBY_FILE, "rb");
	if (!f)
		return lan > 0;
	fseek(f, 0, SEEK_END);
	long len = ftell(f);
	fseek(f, 0, SEEK_SET);
	if (len <= 0 || len > 4 * 1024 * 1024) {
		fclose(f);
		return lan > 0;
	}
	char* buf = malloc(len + 1);
	if (!buf) {
		fclose(f);
		return lan > 0;
	}
	size_t got = fread(buf, 1, len, f);
	fclose(f);
	buf[got] = 0;
	cJSON* root = cJSON_Parse(buf);
	free(buf);
	if (!cJSON_IsArray(root)) {
		cJSON_Delete(root);
		return lan > 0;
	}
	cJSON* it;
	cJSON_ArrayForEach(it, root) {
		cJSON* f2 = cJSON_GetObjectItemCaseSensitive(it, "fields");
		if (!f2 || nrooms >= RA_MAX_ROOMS)
			continue;
		if (!sameConsole(jstr(f2, "core_name"))) // another console: not listed
			continue;
		uint32_t crc = (uint32_t)strtoul(jstr(f2, "game_crc"), NULL, 16);
		if (!(ra_crc && crc == ra_crc) && !sameName(jstr(f2, "game_name"))) // online: this game's rooms only
			continue;
		if (lanHas(jstr(f2, "username"), jstr(f2, "game_name"))) // already listed at its home address
			continue;
		Room* r = &rooms[nrooms++];
		memset(r, 0, sizeof(*r));
		snprintf(r->user, sizeof(r->user), "%s", jstr(f2, "username"));
		snprintf(r->country, sizeof(r->country), "%s", jstr(f2, "country"));
		for (char* c = r->country; *c; c++)
			*c = (char)toupper((unsigned char)*c);
		snprintf(r->frontend, sizeof(r->frontend), "%s", jstr(f2, "frontend"));
		snprintf(r->ip, sizeof(r->ip), "%s", jstr(f2, "ip"));
		snprintf(r->mitm_ip, sizeof(r->mitm_ip), "%s", jstr(f2, "mitm_ip"));
		snprintf(r->mitm_session, sizeof(r->mitm_session), "%s", jstr(f2, "mitm_session"));
		snprintf(r->game, sizeof(r->game), "%s", jstr(f2, "game_name"));
		snprintf(r->core, sizeof(r->core), "%s", jstr(f2, "core_name"));
		r->port = jnum(f2, "port");
		r->mitm_port = jnum(f2, "mitm_port");
		r->host_method = jnum(f2, "host_method");
		r->password = jbool(f2, "has_password");
		r->connectable = jbool(f2, "connectable");
		roomVerdict(r, crc, jstr(f2, "core_version"));
	}
	cJSON_Delete(root);
	return true;
}
static void lobbyBuild(void) { // Same Wi-Fi, then Online; in each the rooms that can be joined first
	nlobby = nok = 0;
	for (int group = 0; group < 2; group++) {
		int added = 0;
		for (int pass = 0; pass < 2; pass++)
			for (int i = 0; i < nrooms; i++) {
				Room* r = &rooms[i];
				if (r->lan != (group == 0) || r->ok != (pass == 0))
					continue;
				if (!added++)
					lobbyMap[nlobby++] = group == 0 ? -1 : -2;
				lobbyMap[nlobby++] = i;
				nok += r->ok;
			}
	}
}
static void lobbyReset(void) { // the focus on the first room, not on a group's heading
	UI_listViewReset(&lv, nlobby, rooms);
	lv.selected = nlobby > 1 ? 1 : 0;
}
static void lobbyRow(void* ctx, int i, bool hot, ListViewRow* r) {
	(void)ctx, (void)hot;
	int k = lobbyMap[i];
	if (k < 0) {
		r->label = T(k == -1 ? "Same Wi-Fi" : "Online");
		r->is_header = true;
		return;
	}
	Room* m = &rooms[k];
	r->label = m->user[0] ? m->user : "?";
	r->sub = m->sub;
	r->sq_icon = m->ok ? devIcon(m->frontend) : "lock";
	r->sq_color = m->ok ? BOS_C_PRIMARY : BOS_C_SURFACE2;
	r->sq_raw = true;
	r->sq_icon_colour = m->ok ? 0 : BOS_C_TEXT2;
}

// ---- 5. ใส่ที่อยู่ห้อง: the number pad (the user's choice for this page) ----
// A friend's room password is asked by RetroArch itself as it joins (1.22.2 has no way to pass it in)
static int addressPad(char* out, size_t size) { // 1 join, 0 back
	static const char* keys[4][4] = {{"1", "2", "3", "⌫"}, {"4", "5", "6", "."}, {"7", "8", "9", ":"}, {"", "0", "", "OK"}};
	char in[48] = "";
	if (rs.recent[0][0])
		snprintf(in, sizeof(in), "%s", rs.recent[0]);
	int row = 0, col = 0;
	bool dirty = true;
	while (1) {
		GFX_startFrame();
		PAD_poll();
		if (PAD_justRepeated(BTN_UP))
			row = (row + 3) % 4, dirty = true;
		if (PAD_justRepeated(BTN_DOWN))
			row = (row + 1) % 4, dirty = true;
		int step = 1; // the empty corners are passed over in the direction of the move (left: leftwards)
		if (PAD_justRepeated(BTN_LEFT))
			col = (col + 3) % 4, step = 3, dirty = true;
		if (PAD_justRepeated(BTN_RIGHT))
			col = (col + 1) % 4, dirty = true;
		while (!keys[row][col][0])
			col = (col + step) % 4;
		if (PAD_justPressed(BTN_B))
			return 0;
		bool del = PAD_justRepeated(BTN_Y), go = PAD_justPressed(BTN_START);

		if (PAD_justPressed(BTN_A)) {
			const char* k = keys[row][col];
			if (!strcmp(k, "⌫"))
				del = true;
			else if (!strcmp(k, "OK"))
				go = true;
			else if (strlen(in) + 1 < sizeof(in))
				strcat(in, k);
			dirty = true;
		}
		if (del && in[0])
			in[strlen(in) - 1] = 0, dirty = true;
		if (go && in[0]) {
			snprintf(out, size, "%s", in);
			return 1;
		}
		PWR_update(&dirty, NULL, NULL, NULL);
		if (!dirty) {
			GFX_sync();
			continue;
		}
		dirty = false;
		SDL_Surface* s = wiz_screen;
		const BosTheme* th = BOS_theme();
		SDL_FillRect(s, NULL, BOS_map(s, BOS_C_BG));
		BOS_statusBar(s, T("Play together"));
		int y = BOS_px(64) + BOS_largeTitle(s, BOS_px(64), T("Enter a room address"),
											   T("Your friend's IP (same Wi-Fi, or an open port)"));
		int gx = BOS_px(40), gw = s->w - 2 * gx;
		BOS_rrect(s, gx, y, gw, BOS_px(80), BOS_px(20), th->surface);
		int tw = BOS_text(s, in, 40, 500, BOS_C_TEXT, 1, gx + BOS_px(24), y + BOS_px(14));
		SDL_FillRect(s, &(SDL_Rect){gx + BOS_px(26) + tw, y + BOS_px(18), BOS_px(3), BOS_px(44)},
					 BOS_map(s, th->primary));
		// RetroArch hosts through the relay by default, and a relay room has no address to type (measured: such a
		// PC listens on no port at all): say where those rooms are
		BOS_text(s, T("A room made through the relay (RetroArch's default) has no address: find it in Find an online room"),
				 26, 400, BOS_C_TEXT2, 1, gx, y + BOS_px(132));
		if (rs.recent[0][0]) {
			char rec[200] = "";
			snprintf(rec, sizeof(rec), "%s %s%s%s%s%s", T("Used lately:"), rs.recent[0], rs.recent[1][0] ? " · " : "",
					 rs.recent[1], rs.recent[2][0] ? " · " : "", rs.recent[2]);
			BOS_text(s, rec, 26, 400, BOS_C_TEXTOFF, 1, gx, y + BOS_px(90));
		}
		// the pad, along the bottom as the keyboard sits
		int bh = BOS_px(64) + 4 * BOS_px(62) + 3 * BOS_px(8) + BOS_px(30), by = s->h - bh;
		SDL_FillRect(s, &(SDL_Rect){0, by, s->w, bh - BOS_px(64)}, BOS_map(s, 0x121214));
		int kw = (s->w - BOS_px(48) - 3 * BOS_px(8)) / 4, kh = BOS_px(62);
		for (int r = 0; r < 4; r++)
			for (int c = 0; c < 4; c++) {
				const char* k = keys[r][c];
				if (!k[0])
					continue;
				int x = BOS_px(24) + c * (kw + BOS_px(8)), yy = by + BOS_px(16) + r * (kh + BOS_px(8));
				bool hot = r == row && c == col, ok = !strcmp(k, "OK");
				BOS_rrect(s, x, yy, kw, kh, BOS_px(14), hot ? th->focus : ok ? th->primary : BOS_C_SURFACE2);
				const char* lab = ok ? T("Join") : k;
				BOS_textMid(s, lab, 34, hot ? 600 : 500, hot ? th->onfocus : BOS_C_TEXT, 1,
							x + (kw - BOS_textW(lab, 34, hot ? 600 : 500)) / 2, yy + kh / 2);
			}
		BosHint h[3] = {{"A", T("Type")}, {"B", T("Back")}, {"Y", T("Delete")}}; // A rightmost
		BosHint l[1] = {{"START", T("Join")}};
		BOS_hintBar(s, h, 3, l, 1);
		GFX_flip(s);
	}
}

// ---- the pages ----
int WizRA_run(const WizArgs* a, bool* back_to_role) {
	*back_to_role = false;
	ra_game = a->game;
	ra_rom = a->rom;
	avail = WizRA_available(a);
	if (avail) {
		uint32_t t0 = SDL_GetTicks();
		readCore();
		uint32_t t1 = SDL_GetTicks();
		readCrc();
		fprintf(stderr, "[RA] core %s %s: %u ms, crc %08X: %u ms\n", ra_core_name, ra_core_ver, t1 - t0, ra_crc,
				SDL_GetTicks() - t1);
		if (!ra_core_name[0])
			avail = false;
	}
	settingsLoad();
	nStart = 0;
	if (avail) {
		startRows[nStart++] = R_HOST;
		startRows[nStart++] = R_LOBBY;
		startRows[nStart++] = R_ADDR;
	}
	startRows[nStart++] = R_NEAR;

	enum { P_START, P_HOST, P_LOBBY } page = P_START;
	char sub[160];
	snprintf(sub, sizeof(sub), "%s · %s", ra_game, T(avail ? "Plays with other devices" : "Brick only"));
	UI_listViewReset(&lv, nStart, startRows);
	bool dirty = true;
	while (1) {
		GFX_startFrame();
		PAD_poll();
		ListViewAction act = UI_listViewHandleInput(&lv);
		if (page == P_START) {
			if (act.type == LISTVIEW_BACK) {
				if (BOS_askQuit(wiz_screen, "Netplay"))
					return -1;
				dirty = true;
			} else if (act.type == LISTVIEW_ACTIVATED) {
				int k = startRows[act.index];
				if (k == R_NEAR) {
					*back_to_role = true;
					return 0;
				}
				if (!ensureWifi()) {
					dirty = true;
					continue;
				}
				if (k == R_HOST) {
					page = P_HOST;
					UI_listViewReset(&lv, 4, &page);
				} else if (k == R_LOBBY) {
					if (!lobbyFetch()) {
						askCard("warn", BOS_C_WARN, T("Can't load the rooms"), T("Check the Wi-Fi, then try again"),
								T("Back"), NULL);
					} else {
						lobbyBuild();
						page = P_LOBBY;
						lobbyReset();
					}
				} else if (k == R_ADDR) {
					char addr[48];
					if (addressPad(addr, sizeof(addr))) {
						char ip[48];
						int port = RA_PORT_DEFAULT;
						snprintf(ip, sizeof(ip), "%s", addr);
						char* colon = strchr(ip, ':');
						if (colon) {
							*colon = 0;
							port = atoi(colon + 1) > 0 ? atoi(colon + 1) : RA_PORT_DEFAULT;
						}
						recentAdd(addr);
						settingsSave();
						if (writeRoom("client", ip, port, NULL, "", false)) // RetroArch asks for a room password itself
							return 1;
					}
				}
				dirty = true;
			}
		} else if (page == P_HOST) {
			if (act.type == LISTVIEW_BACK) {
				page = P_START;
				UI_listViewReset(&lv, nStart, startRows);
				dirty = true;
			} else if (act.type == LISTVIEW_ACTIVATED || PAD_justPressed(BTN_START)) {
				int i = act.type == LISTVIEW_ACTIVATED ? act.index : 3;
				if (i == 0)
					rs.pub = !rs.pub;
				else if (i == 1) {
					char* v = UIKeyboard_openWith(T("Password"), rs.password, 0);
					snprintf(rs.password, sizeof(rs.password), "%s", v ? v : ""); // empty: no password
					free(v);
				} else if (i == 2) {
					char* v = UIKeyboard_openWith(T("Name in the room"), rs.nick, 0);
					if (v && v[0])
						snprintf(rs.nick, sizeof(rs.nick), "%s", v);
					free(v);
				} else {
					settingsSave();
					if (roomInfo() && writeRoom("host", NULL, RA_PORT_DEFAULT, NULL, rs.password, rs.pub))
						return 1;
				}
				settingsSave();
				dirty = true;
			}
		} else { // P_LOBBY
			if (act.type == LISTVIEW_BACK) {
				page = P_START;
				UI_listViewReset(&lv, nStart, startRows);
				dirty = true;
			} else if (act.type == LISTVIEW_BUTTON && act.btn == BTN_Y) { // refresh
				lobbyFetch();
				lobbyBuild();
				lobbyReset();
				dirty = true;
			} else if (nlobby == 0 && PAD_justPressed(BTN_A)) { // no rooms: สร้างห้องเอง
				page = P_HOST;
				UI_listViewReset(&lv, 4, &page);
				dirty = true;
			} else if (act.type == LISTVIEW_ACTIVATED && act.index >= 0 && lobbyMap[act.index] >= 0) {
				Room* r = &rooms[lobbyMap[act.index]];
				bool go = r->ok;
				if (!r->ok) {
					char body[300];
					const char* title = T("Can't join");
					if (r->why == WHY_CORE_VER)
						title = T("A different core version"),
						snprintf(body, sizeof(body), T("If you play on, the two games drift apart.\nAsk your friend to update the %s core in RetroArch\n(Online Updater › Update Installed Cores)"), ra_core_name);
					else if (r->why == WHY_GAME)
						snprintf(body, sizeof(body), "%s\n%s", T("Your friend is playing:"), r->game);
					else if (r->why == WHY_CORE)
						title = T("A different emulator"),
						snprintf(body, sizeof(body), T("Your friend's room uses %s.\nAsk them to load the game with the %s core in RetroArch\n(Load Core), then open the room again"), r->core, ra_core_name);
					else if (r->why == WHY_FILE)
						title = T("A different game file"),
						snprintf(body, sizeof(body), "%s", T("Your friend's file of this game is another version.\nBoth of you need the same file"));
					else
						title = T("Your friend's network is closed"),
						snprintf(body, sizeof(body), "%s", T("Your friend's room can't be reached from the internet.\nAsk them to turn on the relay, or play on the same Wi-Fi"));
					bool can_try = r->why == WHY_CORE_VER || r->why == WHY_CLOSED; // the others can't work: only back
					go = askCard("warn", BOS_C_WARN, title, body, T("Back to the rooms"),
								 can_try ? T("Try to join anyway") : NULL) == 1;
				}
				if (go) { // a room with a password: RetroArch asks for it as it joins
					bool relay = r->host_method == 3 && r->mitm_ip[0];
					if (writeRoom("client", relay ? r->mitm_ip : r->ip, relay ? r->mitm_port : r->port,
								  relay ? r->mitm_session : NULL, "", false))
						return 1;
				}
				dirty = true;
			}
		}
		PWR_update(&dirty, NULL, NULL, NULL);
		if (UI_listViewBusy(&lv))
			dirty = true;
		if (!dirty) {
			UI_listViewTickIdle(&lv);
			GFX_sync();
			continue;
		}
		dirty = false;
		GFX_clear(wiz_screen);
		lv.title = "Play together";
		lv.font = font.large;
		lv.no_lr_paging = page == P_HOST;
		static char lobby_sub[400];
		static char* start_hints[] = {"B", "CANCEL", "A", "SELECT", NULL};
		static char* host_hints[] = {"B", "BACK", "A", "SELECT", NULL};
		static char* lobby_hints[] = {"Y", "SEARCH AGAIN", "B", "BACK", "A", "JOIN", NULL};
		static char* lobby_empty_hints[] = {"Y", "SEARCH AGAIN", "B", "BACK", "A", "CREATE ROOM", NULL};
		static char lobby_empty_sub[640];
		lv.bos_empty_btn = NULL;
		lv.empty_btn_pairs = NULL;
		if (page == P_START) {
			lv.bos_title = T("Play with friends");
			lv.bos_sub = sub;
			lv.bos_footer = avail ? NULL : T("This console can't play with a PC or a phone: the two chips run the game differently");
			lv.count = nStart;
			lv.get_row = startRow;
			lv.list_id = startRows;
			lv.hint_pairs = start_hints;
		} else if (page == P_HOST) {
			lv.bos_title = T("Create a room");
			lv.bos_sub = ra_game;
			lv.bos_footer = T("A different internet works too: the relay connects you");
			lv.count = 4;
			lv.get_row = hostRow;
			lv.list_id = &page;
			lv.hint_pairs = host_hints;
		} else {
			if (nok)
				snprintf(lobby_sub, sizeof(lobby_sub), T("%s · %d rooms you can join"), ra_game, nok);
			else
				snprintf(lobby_sub, sizeof(lobby_sub), T(nlobby ? "%s · No room you can join" : "%s · No rooms yet"), ra_game);
			snprintf(lobby_empty_sub, sizeof(lobby_empty_sub), T("Searched this Wi-Fi and online.\nAsk your friend to open a room in RetroArch with the %s core,\nor create a room and send your friend its name"), ra_core_name);
			lv.bos_title = T("Find a room");
			lv.bos_sub = lobby_sub;
			lv.bos_footer = NULL;
			lv.empty_title = T("No one has opened a room for this game");
			lv.empty_subtitle = lobby_empty_sub;
			lv.bos_empty_icon = "users";
			lv.bos_empty_btn = T("Create a room yourself");
			lv.empty_btn_pairs = lobby_empty_hints;
			lv.count = nlobby;
			lv.get_row = lobbyRow;
			lv.list_id = rooms;
			lv.hint_pairs = lobby_hints;
		}
		UI_listViewRender(&lv, wiz_screen);
		GFX_flip(wiz_screen);
	}
}
