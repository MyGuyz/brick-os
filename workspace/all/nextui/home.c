// The Home tab: Brick OS's Home (home_bos.c, DESIGN.md 6.1) draws it and takes its input; this is its place in the
// launcher (which tab is up, what to rebuild).

#include "home.h"
#include "home_bos.h"

#include "launcher.h"
#include "menutabs.h"

bool Home_active(void) {
	return stack && stack->count == 1 && MenuTabs_current() == MENU_TAB_HOME;
}

void Home_reset(void) {
	HomeBos_reset();
	BosGames_reset();
}

void Home_quit(void) {
	HomeBos_quit();
}
