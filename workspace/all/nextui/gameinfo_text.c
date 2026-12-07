// Text for the selected game's info line (when played, play time, RetroAchievements) and count labels.
// SDL-free, host-tested by common/tests/test_gameinfo_text.c.

#include "gameinfo_text.h"

#include <stdio.h>
#include <string.h>

// Brick OS: the UI language table (common/i18n.c); the host tests link no table, so this weak one passes English.
__attribute__((weak)) const char* I18N_text(const char* s) {
	return s;
}

void GameInfo_whenText(time_t now, time_t then, char* out, size_t size) {
	long d = (long)((now - then) / 86400);
	if (d < 0)
		d = 0;
	if (d == 0)
		snprintf(out, size, "%s", I18N_text("Today"));
	else if (d == 1)
		snprintf(out, size, "%s", I18N_text("Yesterday"));
	else if (d < 7)
		snprintf(out, size, I18N_text("%ld days ago"), d);
	else if (d < 14)
		snprintf(out, size, "%s", I18N_text("Last week"));
	else if (d < 30)
		snprintf(out, size, I18N_text("%ld weeks ago"), d / 7);
	else if (d < 60)
		snprintf(out, size, "%s", I18N_text("Last month"));
	else if (d < 365)
		snprintf(out, size, I18N_text("%ld months ago"), d / 30);
	else if (d < 730)
		snprintf(out, size, "%s", I18N_text("Last year"));
	else
		snprintf(out, size, I18N_text("%ld years ago"), d / 365);
}
