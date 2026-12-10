#include "ui_splash.h"
#include "api.h"
#include "defines.h"
#include "ui_draw.h"
#include "bos_ui.h"
#include "bos_tokens.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>

void BOS_uiSplash(SDL_Surface* s, const char* title);

// DESIGN 5.13 "App loading scene": the OS left its frame up (and its colours, words and icon in
// /tmp/bos_launch_scene): the app's first frame is that same frame, held until its page is drawn
static bool launchScene(SDL_Surface* s) {
	FILE* f = fopen("/tmp/bos_launch_scene", "r");
	if (!f)
		return false;
	unsigned bg = 0, col = 0, track = 0;
	char nm[192] = "", sub[192] = "", icon[64] = "";
	bool ok = fscanf(f, "%x %x %x\n", &bg, &col, &track) == 3 && fgets(nm, sizeof(nm), f) && fgets(sub, sizeof(sub), f) &&
			  fgets(icon, sizeof(icon), f);
	fclose(f);
	unlink("/tmp/bos_launch_scene");
	if (!ok)
		return false;
	nm[strcspn(nm, "\n")] = sub[strcspn(sub, "\n")] = icon[strcspn(icon, "\n")] = '\0';
	int isz = BOS_px(128);
	SDL_FillRect(s, NULL, SDL_MapRGBA(s->format, (bg >> 16) & 255, (bg >> 8) & 255, bg & 255, 255));
	BOS_icon(s, icon, col, 1, s->w / 2 - isz / 2, BOS_px(300) - isz / 2, isz);
	BOS_text(s, nm, 40, 700, BOS_C_TEXT, 1, (s->w - BOS_textW(nm, 40, 700)) / 2, BOS_px(430));
	BOS_text(s, sub, 26, 400, BOS_C_TEXT2, 1, (s->w - BOS_textW(sub, 26, 400)) / 2, BOS_px(488));
	BOS_rrect(s, (s->w - BOS_px(400)) / 2, BOS_px(552), BOS_px(400), BOS_px(8), BOS_px(4), track);
	return true;
}

void UI_showSplashScreen(SDL_Surface* screen, const char* title) {
	if (!launchScene(screen))
		BOS_uiSplash(screen, title);
	GFX_flip(screen);
}
