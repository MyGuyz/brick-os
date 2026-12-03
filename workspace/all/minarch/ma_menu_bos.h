#ifndef MA_MENU_BOS_H
#define MA_MENU_BOS_H
// The in-game menu drawn with the Brick OS kit (DESIGN.md 7.1)
#include <SDL2/SDL.h>
#include <stdbool.h>
#include <time.h>
#include "bos_ui.h"

#define MENU_BOS_ITEMS 6
#define MENU_BOS_SLOTS 8

typedef struct {
	const char* title;					// the status bar's title (the game)
	const char* game;					// under the picture
	const char* console;				// under the game's name
	const char* items[MENU_BOS_ITEMS];	// translated, the rows shown
	int kind[MENU_BOS_ITEMS];			// each row's action (its icon): 0 continue … 4 open in RetroArch, 5 quit
	int nitems;
	bool item_off[MENU_BOS_ITEMS];		// not available now (netplay: save, load)
	int selected;
	const char* disc;					// "แผ่น 2" when there is more than one, else NULL
	bool slots;							// save / load focused: the slot instead of the game
	int slot;							// 0-7
	bool slot_used[MENU_BOS_SLOTS];
	bool save_exists;
	const char* preview_path;			// the slot's picture, NULL when there is none
	time_t save_time;
	const char* pic_title;				// under the picture instead of the game (เปิดใน RetroArch), or NULL
	const char* pic_sub;
	const BosHint* hints;
	int nhints;
	const BosHint* left_hints;
	int nleft;
} MenuBosView;

void MenuBos_open(SDL_Surface* frame, int w, int h); // the paused frame: the blurred backdrop and the picture
void MenuBos_close(void);
void MenuBos_render(SDL_Surface* s, const MenuBosView* v);
bool MenuBos_moving(void); // the focus is still gliding: draw again


// ---- the options pages (DESIGN.md 7.1, board v2-GameMenuOptions): Settings' two columns over the paused game ----
enum { MB_ROW_NONE, MB_ROW_TEXT, MB_ROW_CYCLE, MB_ROW_TOGGLE, MB_ROW_SLIDER, MB_ROW_NAV, MB_ROW_BIND, MB_ROW_HEAD };
typedef struct {
	const char* name;  // translated
	const char* value; // translated value text (or the number for a slider)
	int kind;
	bool on;		   // a toggle's state
	float frac;		   // a slider's place, 0..1
	bool changed;	   // not the default: a dot (DESIGN.md 7.1a)
} MenuBosRow;

typedef struct {
	const char* const* left;	// the left column: the parent page's rows (translated)
	const char* const* left_icons; // their icons (the Options page), or NULL
	const uint32_t* left_colors;
	int nleft;
	int left_sel;				// the open row
	bool left_focused;			// at the Options page itself: the focus is on the left
	const char* head;			// the right column's large title
	const char* head_desc;		// with the focus on the left: what the row holds
	const MenuBosRow* rows;
	int nrows;
	int sel;					// the focused row (-1: the focus is on the left)
	int* scroll;				// the first row in view (kept by the caller, per page)
	const char* desc;			// under the rows: the focused row's description
	const BosHint* hints;
	int nhints;
	const BosHint* left_hints;
	int nleft_hints;
	const char* prompt;			// binding a button: the row's name (a sheet over the page), else NULL
} MenuBosOptView;
void MenuBos_renderOptions(SDL_Surface* s, const MenuBosOptView* v);
bool MenuBos_optMoving(void); // a glide, a scrolling name or a toast: draw again
bool MenuBos_optDescLong(const char* desc); // more than the two lines under the rows: Y reads it all

// ---- X บันทึก… (DESIGN.md 7.1a): a card of rows with a sub line over `under`, dimmed ----
void MenuBos_renderSheet(SDL_Surface* s, SDL_Surface* under, const char* title, const char* sub, const char* const* names,
						 const char* const* subs, int n, int sel, const BosHint* hints, int nhints);

// ---- "done" (board v2-GameMenuToast): a pill over the options page for 1.8 s, no button ----
void MenuBos_toast(const char* text);

// ---- a message (board v2-GameMenuMessage): a card over `under` (the screen as it was; NULL: the backdrop) dimmed.
// icon NULL: a text to read, from the left; else the icon in a icon_bg circle and the text centred ----
void MenuBos_renderDialog(SDL_Surface* s, SDL_Surface* under, const char* icon, uint32_t icon_bg, const char* title,
						  const char* body, const BosHint* hints, int nhints);

// ---- achievements (boards v2-GameMenuAch*): the list left, the focused one in full on the right ----
typedef struct {
	const char* title;
	const char* desc;
	int points;
	bool unlocked;
	bool muted;
	SDL_Surface* badge; // RetroAchievements' picture (its cache owns it), NULL while it downloads
	const char* state;	// "ได้เมื่อ …", "ทำไปแล้ว 31/50", "ยังไม่ได้"
	float progress;		// 0..1, < 0: none
	float rarity;		// % of players who have it, 0: unknown
	const char* tag;	// its type (translated) or NULL
} MenuBosAch;
typedef struct {
	const MenuBosAch* rows;
	int n;
	int sel;
	int* scroll;
	int got, total, pts_got, pts_total;
	bool locked_only;
	const BosHint* hints;
	int nhints;
	const BosHint* left_hints;
	int nleft;
} MenuBosAchView;
void MenuBos_renderAch(SDL_Surface* s, const MenuBosAchView* v);
bool MenuBos_achMoving(void);
void MenuBos_achDone(void); // frees the badges' rounded copies
#endif
