#pragma once

#include "sdl.h"

// -----------------------------------------------------------------------
// Menu type system
// -----------------------------------------------------------------------

// Guarded like MENU_CALLBACK_CODES_DEFINED below: ma_menu.h forward-declares
// the same typedef, and C99 forbids repeating a typedef.
#ifndef MENULIST_TYPEDEF_DEFINED
#define MENULIST_TYPEDEF_DEFINED
typedef struct MenuList MenuList;
#endif
typedef struct MenuItem MenuItem;
// MENU_CALLBACK_* codes come from minarch.h (guarded there so the netplay
// module sees the same values without pulling in this file's statics).
#ifndef MENU_CALLBACK_CODES_DEFINED
#define MENU_CALLBACK_CODES_DEFINED
enum {
	MENU_CALLBACK_NOP,
	MENU_CALLBACK_EXIT,
	MENU_CALLBACK_NEXT_ITEM,
};
#endif
typedef int (*MenuList_callback_t)(MenuList* list, int i);
struct MenuItem {
	char* name;
	char* desc;
	char** values;
	char* key; // optional, used by options
	int id;	   // optional, used by bindings
	int value;
	MenuList* submenu;
	MenuList_callback_t on_confirm;
	MenuList_callback_t on_change;
	int def;			// the default value (has_def): a changed one gets a dot (DESIGN.md 7.1a)
	signed char has_def;
};
// a section header row (DESIGN.md 7.1a): id MENU_HEAD_ID and no values; not focusable
#define MENU_HEAD_ID (-77)

enum {
	MENU_LIST,	// eg. save and main menu
	MENU_VAR,	// eg. frontend
	MENU_FIXED, // eg. emulator
	MENU_INPUT, // eg. renders like but MENU_VAR but handles input differently
};
struct MenuList {
	int type;
	int max_width; // cached on first draw
	char* title;   // menu bar text; desc becomes the section-wide bottom hint
	char* desc;
	char* category; // currently displayed category
	MenuItem* items;
	MenuList_callback_t on_confirm;
	MenuList_callback_t on_change;
};

// Public API: functions defined in ma_frontend_opts.c
int Menu_message(char* message, char** pairs);
int Menu_textDialog(const char* title, const char* text); // a text to read (translated), B closes
char* getSaveDesc(void);

// the categories of Options (DESIGN.md 7.1a)
int OptionPicture_openMenu(MenuList* list, int i);
int OptionPlay_openMenu(MenuList* list, int i);
int OptionEmulator_openMenu(MenuList* list, int i);
int OptionButtons_openMenu(MenuList* list, int i);
int OptionCheats_openMenu(MenuList* list, int i);
int OptionShaders_openMenu(MenuList* list, int i);
// the page a category opens, filled with the current values, for the right side while the focus is on the left
// (NULL: it has no rows, e.g. no cheat file); open is the category's on_confirm
MenuList* Options_preview(MenuList_callback_t open);
void Options_closed(void);	 // Options closed: ขั้นสูง folds again
void Options_save(int which); // 0 this console, 1 this game, 2 restore defaults; then the toast
