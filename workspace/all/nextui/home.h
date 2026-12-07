#ifndef HOME_H
#define HOME_H

#include <stdbool.h>

bool Home_active(void); // stack->count == 1 && MenuTabs_current() == MENU_TAB_HOME
// Data changed (pins, rescan, menu show): Home and เกม rebuild on their next use.
void Home_reset(void);
void Home_quit(void);

#endif
