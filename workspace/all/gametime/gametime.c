#include <math.h>
#include <stdio.h>
#include <unistd.h>
#include <stdbool.h>
#include <msettings.h>

#include "ui_draw.h"
#include "defines.h"
#include "config.h"
#include "api.h"
#include "bos_ui.h"
#include "i18n.h"
#include "ui_listview.h"
#include <time.h>
#include "image_load.h"
#include "ui_buttonhintbar.h"
#include "ui_confirmdialog.h"
#include "ui_emptystate.h"
#include "ui_menubar.h"
#include "ui_list.h"
#include "ui_list_layout.h"
#include "ui_font.h"
#include "ui_splash.h"
#include "ui_quitrequest.h"
#include "utils.h"

#include <sqlite3.h>
#include <gametimedb.h>

struct ListLayout {
	int list_display_size_x;
	int list_display_size_y;
	int list_display_start_x;
	int list_display_start_y;
	SDL_Rect list_display_rect;

	int sub_title_x;
	int sub_title_y;

	int items_per_page;
	int num_pages;

	int up_y, down_y; // arrow strip centres (UI_listBlock)
} layout = {0};


#define BIG_PILL_SIZE 40
#define IMG_MARGIN 6

static SDL_Surface* screen;

static PlayActivities* play_activities;

// ---- the Brick OS pages (DESIGN 7.9) ----
static SDL_Surface** bosArt;	  // each game's picture, as it is (the kit rounds it)
static bool* bosArtTried;
static BosGlide gt_pill, gt_scroll;
static int gt_scroll_i = 0;

static void bosArtFree(void) {
	for (int i = 0; bosArt && i < play_activities->count; i++)
		if (bosArt[i]) {
			BOS_picForget(bosArt[i]);
			SDL_FreeSurface(bosArt[i]);
		}
	free(bosArt);
	free(bosArtTried);
	bosArt = NULL, bosArtTried = NULL;
}
static SDL_Surface* bosArtAt(int i) {
	if (!bosArt) {
		int n = play_activities->count > 0 ? play_activities->count : 1;
		bosArt = calloc(n, sizeof(SDL_Surface*));
		bosArtTried = calloc(n, sizeof(bool));
	}
	if (i < 0 || i >= play_activities->count)
		return NULL;
	if (!bosArtTried[i]) {
		bosArtTried[i] = true;
		const char* p = play_activities->play_activity[i]->rom->image_path;
		bosArt[i] = p && exists((char*)p) ? Image_load(p) : NULL;
	}
	return bosArt[i];
}

// 3 h 28 min / 17 min / 45 s
static const char* gt_dur(int sec, char* out, int n) {
	int h = sec / 3600, m = (sec % 3600) / 60;
	if (h > 0)
		snprintf(out, n, I18N_text("%d h %d min"), h, m);
	else if (m > 0)
		snprintf(out, n, I18N_text("%d min"), m);
	else
		snprintf(out, n, I18N_text("%d s"), sec);
	return out;
}

static void gt_row(void* ctx, int i, bool hot, ListViewRow* r) {
	(void)ctx, (void)hot;
	static char name[255], sb[128], tot[48];
	char av[48];
	PlayActivity* e = play_activities->play_activity[i];
	cleanName(name, e->rom->name);
	snprintf(sb, sizeof(sb), I18N_text("Average %s · %d times"), gt_dur(e->play_time_average, av, sizeof(av)), e->play_count);
	*r = (ListViewRow){.label = name, .sub = sb, .annotation = gt_dur(e->play_time_total, tot, sizeof(tot)), .art = bosArtAt(i)};
	if (!r->art)
		r->sq_icon = "game", r->sq_color = 0x48484A, r->sq_raw = true;
}

static void render_list_bos(int selected, bool confirm) {
	SDL_FillRect(screen, NULL, BOS_map(screen, BOS_theme()->bg));
	BOS_statusBar(screen, I18N_text("Game Time"));
	int top = BOS_px(BOS_BAR_H), gx = BOS_px(40), gw = screen->w - 2 * gx;
	char t[64], sb[96];
	snprintf(sb, sizeof(sb), I18N_text(play_activities->count == 1 ? "Total play time · %d game" : "Total play time · %d games"), play_activities->count);
	int y = top + BOS_largeTitle(screen, top, gt_dur(play_activities->play_time_total, t, sizeof(t)), sb);
	int bottom = screen->h - BOS_px(BOS_BAR_H) - BOS_px(12);
	BOS_groupRows(screen, &(SDL_Rect){gx, y, gw, bottom - y}, BOS_px(BOS_ROW_H), play_activities->count, selected, true,
				  &gt_scroll_i, &gt_pill, &gt_scroll, false, gt_row, NULL);
	BosHint h[] = {{"A", I18N_text("Details")}, {"B", I18N_text("Back")}, {"X", I18N_text("Delete")}};
	BOS_hintBar(screen, h, 3, NULL, 0);
	if (confirm) {
		char rom_name[255];
		cleanName(rom_name, play_activities->play_activity[selected]->rom->name);
		UI_renderConfirmDialog(screen, "Delete Record?", rom_name);
	}
}

// the last 7 days of one game, minutes per day (today last)
static void gt_week(int rom_id, int mins[7]) {
	memset(mins, 0, 7 * sizeof(int));
	sqlite3* db = play_activity_db_open();
	if (!db)
		return;
	time_t now = time(NULL);
	struct tm lt;
	localtime_r(&now, &lt);
	lt.tm_hour = 0, lt.tm_min = 0, lt.tm_sec = 0;
	time_t today = mktime(&lt), from = today - 6 * 86400;
	sqlite3_stmt* st = NULL;
	if (sqlite3_prepare_v2(db, "SELECT created_at, play_time FROM play_activity WHERE rom_id = ? AND created_at >= ?", -1, &st,
						   NULL) == SQLITE_OK) {
		sqlite3_bind_int(st, 1, rom_id);
		sqlite3_bind_int64(st, 2, (sqlite3_int64)from);
		while (sqlite3_step(st) == SQLITE_ROW) {
			time_t at = (time_t)sqlite3_column_int64(st, 0);
			int d = (int)((at - from) / 86400);
			if (d >= 0 && d < 7)
				mins[d] += sqlite3_column_int(st, 1) / 60;
		}
		sqlite3_finalize(st);
	}
	play_activity_db_close(db);
}

// ---- the สถิติ page (DESIGN 6.11, style A of design/v3-Stats.html): play time and battery cards ----
#define ST_BAT_LOG "/mnt/SDCARD/.userdata/shared/battery.log"
#define ST_GAP 900 // no log for longer than this (asleep, off): the line breaks
typedef struct {
	long t;
	short pct;
	char usb;
} StBat;
static StBat* st_bat;
static int st_bat_n, st_bat_cap;
static uint32_t st_bat_read; // SDL ticks of the last read (0 = never)

static void st_bat_add(long t, int p, int u) {
	if (st_bat_n == st_bat_cap) {
		st_bat_cap = st_bat_cap ? st_bat_cap * 2 : 1024;
		st_bat = realloc(st_bat, st_bat_cap * sizeof(StBat));
	}
	st_bat[st_bat_n++] = (StBat){t, (short)(p < 0 ? 0 : p > 100 ? 100 : p), (char)(u != 0)};
}
// keymon's log (5 min marks + charger in / out), then "now" from the battery itself
static void st_bat_load(int pct, bool chg) {
	st_bat_n = 0;
	FILE* f = fopen(ST_BAT_LOG, "r");
	if (f) {
		long t, prev = 0;
		int p, u;
		while (fscanf(f, "%ld %d %d", &t, &p, &u) == 3) {
			if (t < prev) // the clock was set back: start over from there
				st_bat_n = 0;
			prev = t;
			st_bat_add(t, p, u);
		}
		fclose(f);
	}
	long now = (long)time(NULL);
	if (st_bat_n && st_bat[st_bat_n - 1].t > now) // the clock was set back since: nothing after now
		while (st_bat_n && st_bat[st_bat_n - 1].t > now)
			st_bat_n--;
	st_bat_add(now, pct, chg);
	st_bat_read = SDL_GetTicks();
}

// minutes to empty (or to full while charging) from the last stretch in the same state; -1 = too little to say
static int st_bat_estimate(bool chg) {
	int last = st_bat_n - 1, i = last;
	long now = st_bat[last].t;
	while (i > 0 && st_bat[i - 1].usb == chg && st_bat[i].t - st_bat[i - 1].t <= ST_GAP && now - st_bat[i - 1].t <= 3600)
		i--;
	long span = now - st_bat[i].t;
	int d = chg ? st_bat[last].pct - st_bat[i].pct : st_bat[i].pct - st_bat[last].pct;
	if (span < (chg ? 900 : 1800) || d <= 0)
		return -1;
	return (int)((long)(chg ? 100 - st_bat[last].pct : st_bat[last].pct) * span / 60 / d);
}

static uint32_t st_mix(uint32_t a, uint32_t b, float k) { // k of a over b
	int r = (int)(((a >> 16) & 255) * k + ((b >> 16) & 255) * (1 - k));
	int g = (int)(((a >> 8) & 255) * k + ((b >> 8) & 255) * (1 - k));
	int bl = (int)((a & 255) * k + (b & 255) * (1 - k));
	return (uint32_t)(r << 16 | g << 8 | bl);
}

// the battery line over the `span` seconds up to now, in (x, y, w, h); charging stretches as a strip under it
static void st_bat_graph(int x, int y, int w, int h, long span, uint32_t col) {
	uint32_t card = BOS_theme()->surface, area = BOS_map(screen, st_mix(col, card, 0.22f));
	uint32_t line = BOS_map(screen, col), strip = BOS_map(screen, st_mix(BOS_C_OK, card, 0.55f));
	for (int g = 1; g <= 3; g++) { // dashed lines at 25 / 50 / 75 %
		int gy = y + h - h * g / 4;
		for (int dx = 0; dx < w; dx += BOS_px(10))
			SDL_FillRect(screen, &(SDL_Rect){x + dx, gy, BOS_px(4), BOS_px(2)}, BOS_map(screen, BOS_C_SURFACE2));
	}
	long now = st_bat[st_bat_n - 1].t, t0 = now - span;
	int th = BOS_px(2); // half the line's width
	for (int pass = 0; pass < 2; pass++) // the areas first, then the line over them
		for (int i = 1; i < st_bat_n; i++) {
			StBat a = st_bat[i - 1], b = st_bat[i];
			if (b.t < t0 || b.t - a.t > ST_GAP || b.t <= a.t)
				continue;
			int x0 = x + (int)((double)(a.t - t0) * w / span), x1 = x + (int)((double)(b.t - t0) * w / span);
			int prev = -1;
			for (int px = x0 < x ? x : x0; px <= x1 && px < x + w; px++) {
				float k = x1 > x0 ? (float)(px - x0) / (x1 - x0) : 1;
				int py = y + h - (int)((a.pct + (b.pct - a.pct) * k) * h / 100);
				if (pass == 0) {
					SDL_FillRect(screen, &(SDL_Rect){px, py, 1, y + h - py}, area);
					if (a.usb && b.usb)
						SDL_FillRect(screen, &(SDL_Rect){px, y + h + BOS_px(6), 1, BOS_px(6)}, strip);
				} else {
					int lo = prev < 0 ? py : (prev < py ? prev : py), hi = prev < 0 ? py : (prev > py ? prev : py);
					SDL_FillRect(screen, &(SDL_Rect){px, lo - th, 1, hi - lo + 2 * th}, line);
				}
				prev = py;
			}
		}
	int dy = y + h - st_bat[st_bat_n - 1].pct * h / 100, r = BOS_px(10);
	BOS_rrect(screen, x + w - r, dy - r, 2 * r, 2 * r, r, BOS_C_BG);
	BOS_rrect(screen, x + w - BOS_px(7), dy - BOS_px(7), BOS_px(14), BOS_px(14), BOS_px(7), col);
}

// "วันนี้ 14:50" / "เมื่อวาน 14:50" / "9 ธ.ค. 14:50"
static void st_when(long t, char* out, int n) {
	static const char* mon[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
	time_t now = time(NULL), at = (time_t)t;
	struct tm a, b;
	localtime_r(&at, &a);
	localtime_r(&now, &b);
	b.tm_hour = b.tm_min = b.tm_sec = 0;
	time_t today = mktime(&b);
	if (at >= today)
		snprintf(out, n, "%s %02d:%02d", I18N_text("Today"), a.tm_hour, a.tm_min);
	else if (at >= today - 86400)
		snprintf(out, n, "%s %02d:%02d", I18N_text("Yesterday"), a.tm_hour, a.tm_min);
	else
		snprintf(out, n, "%d %s %02d:%02d", a.tm_mday, I18N_text(mon[a.tm_mon]), a.tm_hour, a.tm_min);
}

typedef struct {
	int sec[7], total, before, today, future_from; // future_from: the first day still to come (7 = none)
	int top_n, top_i[3], top_sec[3];				// the week's top games: index in play_activities
	time_t from;
} StWeek;
static StWeek st_wk;
static int st_back = -1; // the week st_wk holds (0 = this week)

static void st_week_load(int back) {
	StWeek* w = &st_wk;
	memset(w, 0, sizeof(*w));
	w->today = -1, w->future_from = 7;
	time_t now = time(NULL);
	struct tm lt;
	localtime_r(&now, &lt);
	int wd = (lt.tm_wday + 6) % 7; // Monday first
	lt.tm_mday -= wd + 7 * back;
	lt.tm_hour = lt.tm_min = lt.tm_sec = 0;
	lt.tm_isdst = -1;
	w->from = mktime(&lt);
	if (back == 0)
		w->today = wd, w->future_from = wd + 1;
	st_back = back;
	sqlite3* db = play_activity_db_open();
	if (!db)
		return;
	enum { MAXG = 256 };
	int ids[MAXG], secs[MAXG], ng = 0;
	sqlite3_stmt* st = NULL;
	if (sqlite3_prepare_v2(db, "SELECT rom_id, created_at, play_time FROM play_activity WHERE created_at >= ? AND created_at < ?",
						   -1, &st, NULL) == SQLITE_OK) {
		sqlite3_bind_int64(st, 1, (sqlite3_int64)(w->from - 7 * 86400));
		sqlite3_bind_int64(st, 2, (sqlite3_int64)(w->from + 7 * 86400));
		while (sqlite3_step(st) == SQLITE_ROW) {
			int id = sqlite3_column_int(st, 0), sec = sqlite3_column_int(st, 2);
			time_t at = (time_t)sqlite3_column_int64(st, 1);
			if (at < w->from) {
				w->before += sec;
				continue;
			}
			int d = (int)((at - w->from) / 86400);
			w->sec[d > 6 ? 6 : d] += sec;
			w->total += sec;
			int g = 0;
			while (g < ng && ids[g] != id)
				g++;
			if (g == ng && ng < MAXG)
				ids[ng] = id, secs[ng++] = 0;
			if (g < ng)
				secs[g] += sec;
		}
		sqlite3_finalize(st);
	}
	play_activity_db_close(db);
	for (int k = 0; k < 3; k++) { // the three most, each found in the app's list (its name and picture)
		int best = -1;
		for (int g = 0; g < ng; g++)
			if (secs[g] > 0 && (best < 0 || secs[g] > secs[best]))
				best = g;
		if (best < 0)
			break;
		for (int i = 0; i < play_activities->count; i++)
			if (play_activities->play_activity[i]->rom->id == ids[best]) {
				w->top_i[w->top_n] = i, w->top_sec[w->top_n++] = secs[best];
				break;
			}
		secs[best] = 0;
	}
}

// "สัปดาห์นี้ · 7–13 ธ.ค." / "สัปดาห์ที่แล้ว · 30 พ.ย.–6 ธ.ค."
static void st_week_label(char* out, int n) {
	static const char* mon[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
	char nm[64];
	if (st_back == 0)
		snprintf(nm, sizeof(nm), "%s", I18N_text("This week"));
	else if (st_back == 1)
		snprintf(nm, sizeof(nm), "%s", I18N_text("Last week"));
	else
		snprintf(nm, sizeof(nm), I18N_text("%d weeks ago"), st_back);
	time_t a = st_wk.from, b = st_wk.from + 6 * 86400 + 3600;
	struct tm ta, tb;
	localtime_r(&a, &ta);
	localtime_r(&b, &tb);
	if (ta.tm_mon == tb.tm_mon)
		snprintf(out, n, "%s · %d–%d %s", nm, ta.tm_mday, tb.tm_mday, I18N_text(mon[tb.tm_mon]));
	else
		snprintf(out, n, "%s · %d %s–%d %s", nm, ta.tm_mday, I18N_text(mon[ta.tm_mon]), tb.tm_mday, I18N_text(mon[tb.tm_mon]));
}

static const char* st_dur(int sec, char* out, int n) { // as gt_dur, but nothing reads "0 min"
	if (sec < 60) {
		snprintf(out, n, I18N_text("%d min"), 0);
		return out;
	}
	return gt_dur(sec, out, n);
}

static void st_card_play(int x, int y, int w, int h) {
	char t[160], d[64];
	StWeek* k = &st_wk;
	BOS_rrect(screen, x, y, w, h, BOS_px(24), BOS_theme()->surface);
	int in = BOS_px(28), cx = x + in, cw = w - 2 * in;
	BOS_text(screen, I18N_text("Play time"), 26, 600, BOS_C_TEXT2, 1, cx, y + BOS_px(20));
	BOS_text(screen, st_dur(k->total, d, sizeof(d)), 48, 700, BOS_C_TEXT, 1, cx, y + BOS_px(52));
	int diff = k->total - k->before;
	if (diff >= 60 || diff <= -60)
		snprintf(t, sizeof(t), I18N_text(diff > 0 ? "%s more than the week before" : "%s less than the week before"),
				 st_dur(diff > 0 ? diff : -diff, d, sizeof(d)));
	else
		snprintf(t, sizeof(t), "%s", I18N_text("Same as the week before"));
	char f[160];
	BOS_fit(t, 24, 400, cw, f, sizeof(f));
	BOS_text(screen, f, 24, 400, BOS_C_TEXT2, 1, cx, y + BOS_px(116));
	// the days
	static const char* dn[7] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
	int bw = BOS_px(34), gap = (cw - 7 * bw) / 6, by = y + BOS_px(160), bh = BOS_px(120), mx = 3600;
	for (int i = 0; i < 7; i++)
		if (k->sec[i] > mx)
			mx = k->sec[i];
	for (int i = 0; i < 7; i++) {
		int bx = cx + i * (bw + gap);
		bool future = i >= k->future_from, today = i == k->today;
		BOS_rrect(screen, bx, by, bw, bh, BOS_px(10), 0x242428);
		if (!future && k->sec[i] > 0) {
			int v = (int)((long)k->sec[i] * bh / mx);
			if (v < BOS_px(8))
				v = BOS_px(8);
			BOS_rrect(screen, bx, by + bh - v, bw, v, BOS_px(10), today ? BOS_theme()->primary : BOS_C_SECONDARY);
		}
		const char* l = I18N_text(dn[i]);
		BOS_text(screen, l, 22, today ? 700 : 500, future ? BOS_C_TEXTOFF : today ? BOS_C_TEXT : BOS_C_TEXT2, 1,
				 bx + (bw - BOS_textW(l, 22, today ? 700 : 500)) / 2, by + bh + BOS_px(6));
	}
	// the top three
	int ty = by + bh + BOS_px(52), rh = BOS_px(46), sq = BOS_px(34);
	if (k->top_n == 0)
		BOS_text(screen, I18N_text("Nothing played this week"), 26, 400, BOS_C_TEXT2, 1, cx, ty + BOS_px(4));
	for (int i = 0; i < k->top_n; i++) {
		int ry = ty + i * rh, idx = k->top_i[i];
		SDL_Surface* a = bosArtAt(idx);
		SDL_Surface* p = a ? BOS_picRounded(a, sq, sq, BOS_px(9)) : NULL;
		if (p)
			BOS_blit(p, screen, cx, ry, 1);
		else {
			BOS_rrect(screen, cx, ry, sq, sq, BOS_px(9), 0x48484A);
			BOS_icon(screen, "game", BOS_C_TEXT, 1, cx + BOS_px(5), ry + BOS_px(5), sq - BOS_px(10));
		}
		snprintf(d, sizeof(d), "%d:%02d", k->top_sec[i] / 3600, (k->top_sec[i] % 3600) / 60);
		int dw = BOS_textW(d, 26, 600);
		BOS_text(screen, d, 26, 600, BOS_C_TEXT2, 1, cx + cw - dw, ry + (sq - BOS_lineH(26)) / 2);
		char name[255];
		cleanName(name, play_activities->play_activity[idx]->rom->name);
		BOS_fit(name, 26, 500, cw - sq - BOS_px(14) - dw - BOS_px(16), t, sizeof(t));
		BOS_text(screen, t, 26, 500, BOS_C_TEXT, 1, cx + sq + BOS_px(14), ry + (sq - BOS_lineH(26)) / 2);
	}
}

static uint32_t st_pct_col(int pct, bool chg) {
	return chg ? BOS_C_OK : pct <= 10 ? BOS_C_DANGER : pct <= 20 ? BOS_C_WARN : BOS_C_OK;
}
// the battery's now: "78 %" (+ the bolt) and the line under it; returns the y under them
static int st_bat_head(int cx, int y, int cw, int pct, bool chg) {
	char t[96], d[64];
	snprintf(t, sizeof(t), "%d %%", pct);
	uint32_t pc = !chg && pct <= 20 ? st_pct_col(pct, chg) : BOS_C_TEXT;
	BOS_text(screen, t, 48, 700, pc, 1, cx, y);
	if (chg)
		BOS_icon(screen, "bolt", BOS_C_OK, 1, cx + BOS_textW(t, 48, 700) + BOS_px(8), y + BOS_px(10), BOS_px(40));
	int est = st_bat_estimate(chg);
	t[0] = 0;
	if (chg && pct >= 100)
		snprintf(t, sizeof(t), "%s", I18N_text("Fully charged"));
	else if (est > 0)
		snprintf(t, sizeof(t), I18N_text(chg ? "Full in about %s" : "About %s left"), st_dur(est * 60, d, sizeof(d)));
	if (t[0]) {
		char f[96];
		BOS_fit(t, 24, 400, cw, f, sizeof(f));
		BOS_text(screen, f, 24, 400, chg ? BOS_C_OK : BOS_C_TEXT2, 1, cx, y + BOS_px(64));
	}
	return y + BOS_px(104);
}

static void st_card_battery(int x, int y, int w, int h, int pct, bool chg) {
	char t[128], d[48];
	BOS_rrect(screen, x, y, w, h, BOS_px(24), BOS_theme()->surface);
	int in = BOS_px(28), cx = x + in, cw = w - 2 * in;
	BOS_text(screen, I18N_text("Battery"), 26, 600, BOS_C_TEXT2, 1, cx, y + BOS_px(20));
	st_bat_head(cx, y + BOS_px(52), cw, pct, chg);
	int gy = y + BOS_px(170), gh = BOS_px(190);
	st_bat_graph(cx, gy, cw, gh, 86400, st_pct_col(pct, chg));
	if (st_bat_n < 3)
		BOS_text(screen, I18N_text("Logging every 5 min from now"), 22, 400, BOS_C_TEXTOFF, 1, cx, gy + gh / 2 - BOS_px(14));
	int ly = gy + gh + BOS_px(18);
	const char* l[3] = {I18N_text("24 h ago"), I18N_text("12 h"), I18N_text("Now")};
	BOS_text(screen, l[0], 22, 400, BOS_C_TEXTOFF, 1, cx, ly);
	BOS_text(screen, l[1], 22, 400, BOS_C_TEXTOFF, 1, cx + (cw - BOS_textW(l[1], 22, 400)) / 2, ly);
	BOS_text(screen, l[2], 22, 400, BOS_C_TEXTOFF, 1, cx + cw - BOS_textW(l[2], 22, 400), ly);
	if (st_bat_n > 1) { // the last full charge (the log only: "now" is not a charge that was seen)
		int i = st_bat_n - 2;
		while (i >= 0 && st_bat[i].pct < 100)
			i--;
		if (i >= 0) {
			st_when(st_bat[i].t, d, sizeof(d));
			snprintf(t, sizeof(t), I18N_text("Last full charge %s"), d);
		} else
			snprintf(t, sizeof(t), "%s", I18N_text("Not fully charged in 7 days"));
		char f[128];
		BOS_fit(t, 24, 400, cw, f, sizeof(f));
		BOS_text(screen, f, 24, 400, BOS_C_TEXT2, 1, cx, y + h - BOS_px(56));
	}
}

static int st_focus = 0; // 0 play time, 1 battery
static void st_now(int* pct, bool* chg) {
	int c = 0, p = 0;
	PLAT_getBatteryStatusFine(&c, &p);
	*pct = p < 0 ? 0 : p > 100 ? 100 : p;
	FILE* f = fopen("/sys/class/power_supply/axp2202-usb/online", "r"); // plugged in counts, also once full
	int usb = 0;
	if (f) {
		if (fscanf(f, "%d", &usb) != 1)
			usb = 0;
		fclose(f);
	}
	*chg = c != 0 || usb == 1;
	if (!st_bat_read || SDL_GetTicks() - st_bat_read > 30000) // keymon adds a line every 5 min
		st_bat_load(*pct, *chg);
	else
		st_bat[st_bat_n - 1] = (StBat){(long)time(NULL), (short)*pct, (char)*chg};
}

static void render_stats_bos(void) {
	int pct;
	bool chg;
	st_now(&pct, &chg);
	SDL_FillRect(screen, NULL, BOS_map(screen, BOS_theme()->bg));
	BOS_statusBar(screen, I18N_text("Stats"));
	int top = BOS_px(BOS_BAR_H);
	char wl[96];
	st_week_label(wl, sizeof(wl));
	int y = top + BOS_largeTitle(screen, top, I18N_text("Stats"), wl);
	int x = BOS_px(40), gap = BOS_px(16), cw = (screen->w - 2 * x - gap) / 2;
	int bottom = screen->h - BOS_px(BOS_BAR_H) - BOS_px(22), ch = bottom - y;
	st_card_play(x, y, cw, ch);
	st_card_battery(x + cw + gap, y, cw, ch, pct, chg);
	int fx = st_focus ? x + cw + gap : x, o = BOS_px(6), r = BOS_px(5);
	BOS_ring(screen, fx - o - r, y - o - r, cw + 2 * (o + r), ch + 2 * (o + r), BOS_px(24) + o + r, r, BOS_theme()->focus);
	BosHint h[] = {{"A", I18N_text(st_focus ? "7 days" : "By game")}, {"B", I18N_text("Back")}};
	BosHint l[] = {{"L1 R1", I18N_text("Week")}};
	BOS_hintBar(screen, h, 2, l, 1);
}

// A on แบตเตอรี่: the same graph over 7 days, full width, the day letters under it
static void render_battery7_bos(void) {
	int pct;
	bool chg;
	st_now(&pct, &chg);
	SDL_FillRect(screen, NULL, BOS_map(screen, BOS_theme()->bg));
	BOS_statusBar(screen, I18N_text("Stats"));
	int top = BOS_px(BOS_BAR_H);
	int y = top + BOS_largeTitle(screen, top, I18N_text("Battery"), I18N_text("Last 7 days"));
	int x = BOS_px(40), w = screen->w - 2 * x, bottom = screen->h - BOS_px(BOS_BAR_H) - BOS_px(12);
	BOS_rrect(screen, x, y, w, bottom - y, BOS_px(24), BOS_theme()->surface);
	int in = BOS_px(28), cx = x + in, cw = w - 2 * in;
	int gy = st_bat_head(cx, y + BOS_px(20), cw, pct, chg) + BOS_px(10), gh = bottom - gy - BOS_px(70);
	st_bat_graph(cx, gy, cw, gh, 7 * 86400L, st_pct_col(pct, chg));
	static const char* wd[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
	time_t now = time(NULL);
	for (int d = 0; d < 7; d++) { // each day's letter under its middle
		time_t at = now - (6 - d) * 86400L - 43200;
		struct tm lt;
		localtime_r(&at, &lt);
		const char* l = I18N_text(wd[lt.tm_wday]);
		int mx = cx + (int)((d + 0.5) * cw / 7);
		BOS_text(screen, l, 22, 400, BOS_C_TEXTOFF, 1, mx - BOS_textW(l, 22, 400) / 2, gy + gh + BOS_px(20));
	}
	BosHint h[] = {{"B", I18N_text("Back")}};
	BOS_hintBar(screen, h, 1, NULL, 0);
}

// board v2-ToolsGameTimeDetail: the picture 300 left; the name 48/700, the console and last play, three stat cards,
// then the last 7 days as bars (today in primary)
static void render_detail_bos(int i, bool confirm) {
	SDL_FillRect(screen, NULL, BOS_map(screen, BOS_theme()->bg));
	BOS_statusBar(screen, I18N_text("Game Time"));
	PlayActivity* e = play_activities->play_activity[i];
	int top = BOS_px(BOS_BAR_H), x = BOS_px(40), y = top + BOS_px(12), pw = BOS_px(300);
	SDL_Surface* a = bosArtAt(i);
	SDL_Surface* p = a ? BOS_picRounded(a, pw, pw, BOS_px(24)) : NULL;
	if (p)
		BOS_blit(p, screen, x, y, 1);
	else {
		BOS_rrect(screen, x, y, pw, pw, BOS_px(24), BOS_theme()->surface);
		int ic = BOS_px(120);
		BOS_icon(screen, "game", BOS_C_TEXT2, 1, x + (pw - ic) / 2, y + (pw - ic) / 2, ic);
	}
	int rx = x + pw + BOS_px(36), rw = screen->w - BOS_px(40) - rx, ry = y;
	char name[255], t[192];
	cleanName(name, e->rom->name);
	BOS_fit(name, 48, 700, rw, t, sizeof(t));
	BOS_text(screen, t, 48, 700, BOS_C_TEXT, 1, rx, ry);
	ry += BOS_lineH(48);
	if (e->last_played_at && e->last_played_at[0]) {
		snprintf(t, sizeof(t), I18N_text("Last played %.10s"), e->last_played_at);
		BOS_text(screen, t, 28, 400, BOS_C_TEXT2, 1, rx, ry);
	}
	ry += BOS_lineH(28) + BOS_px(22);
	// three cards
	char v[3][48];
	if (e->play_time_total >= 3600) // a card is narrow: 3:28 h
		snprintf(v[0], 48, I18N_text("%d:%02d h"), e->play_time_total / 3600, (e->play_time_total % 3600) / 60);
	else
		gt_dur(e->play_time_total, v[0], 48);
	gt_dur(e->play_time_average, v[1], 48);
	snprintf(v[2], 48, I18N_text("%d times"), e->play_count);
	const char* k[3] = {I18N_text("Total"), I18N_text("Average"), I18N_text("Played")};
	int cw = (rw - 2 * BOS_px(14)) / 3, ch = BOS_px(96);
	for (int c = 0; c < 3; c++) {
		int cx = rx + c * (cw + BOS_px(14));
		BOS_rrect(screen, cx, ry, cw, ch, BOS_px(20), BOS_theme()->surface);
		BOS_text(screen, k[c], 24, 400, BOS_C_TEXT2, 1, cx + BOS_px(18), ry + BOS_px(12));
		BOS_fit(v[c], 32, 700, cw - BOS_px(30), t, sizeof(t));
		BOS_text(screen, t, 32, 700, BOS_C_TEXT, 1, cx + BOS_px(18), ry + BOS_px(44));
	}
	ry += ch + BOS_px(26);
	// the week
	int mins[7];
	gt_week(e->rom->id, mins);
	int bottom = screen->h - BOS_px(BOS_BAR_H) - BOS_px(12), bh = bottom - ry;
	if (bh > BOS_px(300))
		bh = BOS_px(300);
	BOS_rrect(screen, rx, ry, rw, bh, BOS_px(24), BOS_theme()->surface);
	BOS_text(screen, I18N_text("Last 7 days"), 26, 400, BOS_C_TEXT2, 1, rx + BOS_px(24), ry + BOS_px(18));
	int mx = 1;
	for (int d = 0; d < 7; d++)
		if (mins[d] > mx)
			mx = mins[d];
	int gx = rx + BOS_px(24), gw = rw - BOS_px(48), colw = (gw - 6 * BOS_px(18)) / 7;
	int base = ry + bh - BOS_px(16) - BOS_lineH(24) - BOS_px(8), tall = base - (ry + BOS_px(18) + BOS_lineH(26) + BOS_px(12));
	time_t now = time(NULL);
	static const char* wd[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
	for (int d = 0; d < 7; d++) {
		int h = mins[d] * tall / mx;
		if (h < BOS_px(6))
			h = BOS_px(6);
		int cx = gx + d * (colw + BOS_px(18));
		BOS_rrect(screen, cx, base - h, colw, h, BOS_px(10), d == 6 ? BOS_theme()->primary : BOS_theme()->surface2);
		time_t at = now - (6 - d) * 86400;
		struct tm lt;
		localtime_r(&at, &lt);
		const char* l = I18N_text(wd[lt.tm_wday]);
		BOS_text(screen, l, 24, 400, BOS_C_TEXT2, 1, cx + (colw - BOS_textW(l, 24, 400)) / 2, base + BOS_px(8));
	}
	BosHint h[] = {{"B", I18N_text("Back")}, {"X", I18N_text("Delete")}};
	BOS_hintBar(screen, h, 2, NULL, 0);
	if (confirm)
		UI_renderConfirmDialog(screen, "Delete Record?", name);
}

void initLayout() {
	// unscaled
	int hw = screen->w;
	int hh = screen->h;

	// the title. just leave the default padding all around
	layout.sub_title_x = SCALE1(PADDING);
	layout.sub_title_y = SCALE1(PADDING);

	// the main list (LIST-LAYOUT §10.1/§10.2): a rich list, so the thumbnail's left edge sits on the list text
	// start (14 dp, the title's x) with the capsule its image margin left of that; the row ends PADDING short
	// of the right edge. Rows sit in the standard block: equal half-row arrow strips above and below, centred
	// between the title's letters and the hint icons.
	int row_h = SCALE1(BIG_PILL_SIZE);
	UIListBlock block = UI_listBlock(UI_pageTitleBandTop(), UI_buttonHintIconTop(hh), row_h, 0);
	layout.list_display_start_x = UI_listTextX() - SCALE1(IMG_MARGIN) / 2;
	if (layout.list_display_start_x < 0)
		layout.list_display_start_x = 0;
	layout.list_display_start_y = block.top;
	layout.list_display_size_x = hw - SCALE1(PADDING) - layout.list_display_start_x;
	layout.list_display_size_y = block.rows * row_h;
	layout.up_y = block.up_y;
	layout.down_y = block.down_y;

	layout.list_display_rect.x = layout.list_display_start_x,
	layout.list_display_rect.y = layout.list_display_start_y,
	layout.list_display_rect.w = layout.list_display_size_x,
	layout.list_display_rect.h = layout.list_display_size_y;

	layout.items_per_page = block.rows > 0 ? block.rows : 1;
	layout.num_pages = (int)ceil((double)play_activities->count / (double)layout.items_per_page);
}

int main(int argc, char* argv[]) {
	(void)argc;
	(void)argv;
	screen = GFX_init(MODE_MAIN);
	UI_showSplashScreen(screen, "Stats");

	InitSettings();
	PAD_init();
	PWR_init();

	setup_signal_handlers();

	play_activities = play_activity_find_all();
	LOG_debug("found %d roms\n", play_activities->count);

	int count = play_activities->count;

	initLayout();
	int selected = 0;
	int start = 0;
	int end = MIN(count, layout.items_per_page);

	bool confirm_delete = false;
	bool detail = false, list = false, bat7 = false; // สถิติ -> the game list -> a game
	bool dirty = true;
	IndicatorType show_setting = INDICATOR_NONE;
	while (!app_quit) {
		GFX_startFrame();
		PAD_poll();
		// MENU + SELECT exits (same combo as in-game and the other pak tools).
		bool req_quit = false;
		UI_handleQuitRequest(screen, &req_quit, &dirty, "Exit Game Tracker?", NULL);
		if (req_quit)
			app_quit = true;

		if (confirm_delete) {
			if (PAD_justPressed(BTN_A)) {
				play_activity_delete(play_activities->play_activity[selected]->rom->id);

				// reload the list; free images before the activities they index
				bosArtFree();
				detail = false;
				free_play_activities(play_activities);
				play_activities = play_activity_find_all();
				count = play_activities->count;
				initLayout();

				if (selected >= count)
					selected = MAX(0, count - 1);
				start = MIN(start, MAX(0, count - layout.items_per_page));
				if (selected < start)
					start = selected;
				end = MIN(count, start + layout.items_per_page);

				confirm_delete = false;
				st_back = -1; // the week's totals change with it
				if (count == 0)
					list = false;
				dirty = true;
			} else if (PAD_justPressed(BTN_B)) {
				confirm_delete = false;
				dirty = true;
			}
		} else if (bat7) {
			if (PAD_justPressed(BTN_B)) {
				bat7 = false;
				dirty = true;
			}
		} else if (!list) { // สถิติ: the two cards
			if (PAD_justPressed(BTN_LEFT) || PAD_justPressed(BTN_RIGHT)) {
				int to = PAD_justPressed(BTN_LEFT) ? 0 : 1;
				if (to == st_focus)
					BOS_bump(to ? 1 : -1);
				st_focus = to;
				dirty = true;
			} else if (PAD_justPressed(BTN_A)) {
				if (st_focus)
					bat7 = true;
				else if (count > 0)
					list = true;
				dirty = true;
			} else if (PAD_justPressed(BTN_L1)) {
				st_week_load(st_back + 1);
				dirty = true;
			} else if (PAD_justPressed(BTN_R1)) {
				if (st_back > 0)
					st_week_load(st_back - 1);
				else
					BOS_bump(1);
				dirty = true;
			} else if (PAD_justPressed(BTN_B)) {
				app_quit = BOS_askQuit(screen, "Stats"); // the first page: ask first (DESIGN 7.7)
				dirty = true;
			}
		} else if (detail) {
			if (PAD_justPressed(BTN_B)) {
				detail = false;
				dirty = true;
			} else if (PAD_justPressed(BTN_X)) {
				confirm_delete = true;
				dirty = true;
			}
		} else if (count > 0) {
			if (PAD_justPressed(BTN_A)) {
				detail = true;
				dirty = true;
			} else if (PAD_justRepeated(BTN_UP) && selected == 0 && !PAD_justPressed(BTN_UP)) {
				BOS_bump(-1); // held at the top: it stops there and knocks; a fresh press wraps (DESIGN 5.7)
				dirty = true;
			} else if (PAD_justRepeated(BTN_DOWN) && selected == count - 1 && !PAD_justPressed(BTN_DOWN)) {
				BOS_bump(1);
				dirty = true;
			} else if (PAD_justRepeated(BTN_UP)) {
				selected -= 1;
				if (selected < 0) {
					selected = count - 1;
					start = MAX(0, count - layout.items_per_page);
					end = count;
				} else if (selected < start) {
					start -= 1;
					end -= 1;
				}
				dirty = true;
			} else if (PAD_justRepeated(BTN_DOWN)) {
				selected += 1;
				if (selected >= count) {
					selected = 0;
					start = 0;
					end = MIN(count, layout.items_per_page);
				} else if (selected >= end) {
					start += 1;
					end += 1;
				}
				dirty = true;
			} else if (PAD_pageNav(&selected, count, layout.items_per_page) > 0) { // L2 / R2 (DESIGN 7.7)
				if (selected < start)
					start = selected;
				else if (selected >= end)
					start = selected - layout.items_per_page + 1;
				start = MAX(0, start);
				end = MIN(count, start + layout.items_per_page);
				dirty = true;
			} else if (PAD_justPressed(BTN_X)) {
				confirm_delete = true;
				dirty = true;
			} else if (PAD_justPressed(BTN_B)) {
				list = false; // back to สถิติ
				dirty = true;
			}
		}

		PWR_update(&dirty, &show_setting, NULL, NULL);

		if (UI_statusBarChanged())
			dirty = true;

		if (BOS_glideMoving(&gt_pill) || BOS_glideMoving(&gt_scroll) || BOS_bumpActive())
			dirty = true;
		if (st_back < 0)
			st_week_load(0);
		if (dirty) {
			BOS_pageDepth(screen, bat7 ? 1 : !list ? 0 : detail ? 2 : 1); // pages slide in over the one before (DESIGN 5.7)
			if (bat7)
				render_battery7_bos();
			else if (!list)
				render_stats_bos();
			else if (detail)
				render_detail_bos(selected, confirm_delete);
			else
				render_list_bos(selected, confirm_delete);
			GFX_flip(screen);
			dirty = false;
		} else
			GFX_sync();
	}

	bosArtFree();
	free_play_activities(play_activities);

	QuitSettings();
	PWR_quit();
	PAD_quit();
	GFX_quit();

	return EXIT_SUCCESS;
}