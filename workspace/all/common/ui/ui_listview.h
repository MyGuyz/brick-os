#ifndef UI_LISTVIEW_H
#define UI_LISTVIEW_H

#include <stdbool.h>
#include "sdl.h"
#include "ui_list.h"
#include "bos_ui.h"

// One row of a ListView, filled by the caller's provider. Lazy: requested
// only for rows the widget needs this frame (visible rows, plus the
// selected row for pill sizing and any row probed for is_header during
// input/scroll walks). May be called more than once per row per frame;
// string pointers must stay valid until the next get_row call or frame
// end (a static scratch buffer per provider is fine).
typedef struct {
	const char* label;		// required; NULL treated as ""
	SDL_Surface* icon;		// optional; provider picks variant via `selected`
	const char* annotation; // optional screen-right secondary text, outside the pill
	const char* badge;		// optional in-pill right-aligned text; reserves pill width
	int dim_from;			// optional: byte offset into label where a dimmed disambiguating suffix starts (e.g. a duplicate row's tag); 0 = none
	bool is_header;			// section header row: half-height gray label, not selectable
	// Brick OS look only (view.bos; DESIGN.md 5.6): all optional
	const char* sub;	  // a second line, 26 text2
	SDL_Surface* art;	  // a 64 picture before the name (rounded by the kit)
	const char* sq_icon;  // or a 56 squircle with this kit icon
	uint32_t sq_color;	  // its colour
	const char* pill;	  // a pill on the right
	uint32_t pill_bg;	  // 0: surface2
	uint32_t pill_fg;	  // 0: text
	bool chevron;		  // opens a page
	bool playing;		  // the ♪ bars: this one plays now
	bool danger;		  // the name in danger red
	bool accent;		  // the name in primary (an "add" row)
	const char* sq_text;  // or a squircle with these letters (a station's initials); colour from the name
	bool sq_raw;		  // sq_color as it is (not through สีไอคอน)
	uint32_t sq_icon_colour; // the squircle's glyph colour (0: white)
	bool art_wide;		  // the picture 16:9 (a video), the letters' squircle 3:2 (a channel logo)
	const char* right_icon; // a kit icon on the right (a tick, a plus, a download)
	uint32_t right_icon_colour;
	bool pill_dot;		  // a dot before the pill's text (สด)
	float progress;		  // > 0: a small bar on the right (a download)
	int toggle;			  // 1 a switch that is off, 2 on (DESIGN 5.6)
} ListViewRow;

typedef enum {
	LISTVIEW_NONE,
	LISTVIEW_ACTIVATED,
	LISTVIEW_BACK,
	LISTVIEW_MENU,
	LISTVIEW_BUTTON
} ListViewActionType;

typedef struct {
	ListViewActionType type;
	int index; // current selection (-1 when the list is empty)
	int btn;   // BTN_X or BTN_Y for LISTVIEW_BUTTON
} ListViewAction;

typedef struct {
	// -- config (caller fills; stable per screen/context) --
	const char* title; // menu bar title; NULL = caller draws its own chrome
	TTF_Font* font;	   // row font; NULL = font.large
	int count;		   // total rows, headers included
	void (*get_row)(void* ctx, int i, bool selected, ListViewRow* out);
	void* ctx;					// provider context (no globals needed)
	const void* list_id;		// content identity - change => glide snap + marquee
								// clear (see UI_listViewReset for the full reset)
	const char* empty_title;	// empty-state copy for count == 0; NULL = widget
								// draws no empty-state visual (caller may)
	const char* empty_subtitle; // optional second line
	const char* empty_y_label;	// optional Y-button label on the empty state
	char** empty_btn_pairs;		// optional centered button pairs for the empty
								// state (e.g. {"A", "NEW", NULL}); overrides the
								// default B/BACK (+ empty_y_label) set. Same
								// lifetime rule as hint_pairs.
	char** hint_pairs;			// UI_renderButtonHintBar pairs; NULL = caller draws.
								// The array must outlive the UI_listViewRender call
								// (function-scope or static; an if/else-branch-scoped
								// compound literal is dead by render time — UB).
	bool no_wrap;				// zero-init = wrapping ON
	bool no_lr_paging;			// zero-init = LEFT/RIGHT page-jump ON; set when the
								// caller claims LEFT/RIGHT for its own action (extras'
								// d-pad tab switch) so the widget doesn't also page
	int list_y_override;		// 0 = layout default; else band origin
	bool list_anchor_top;		// with list_y_override: rows start right under it (the leftover goes below)
	int max_width_override;		// 0 = layout default; else thumb-adjusted row width
	// -- Brick OS look (DESIGN.md 5.5-5.6): set bos and link $(BOS_UI_SRCS); everything below is translated text --
	bool bos;
	const char* bos_status;		// the status bar's title (NULL: title)
	const char* bos_title;		// the large title, NULL none
	const char* bos_sub;		// under it
	const char* bos_footer;		// under the group
	const char* bos_empty_icon; // the empty state's icon (kit name)
	const char* bos_empty_btn;	// a focused button under the empty state's text (A does it: the caller acts)
	int bos_row_h;				// mockup px, 0 = 96
	const BosHint* bos_hints;	// the hint bar (hint_pairs is not used)
	int bos_nhints;
	const BosHint* bos_left;
	int bos_nleft;
	BosGlide bos_pill, bos_scroll;
	// -- state (widget-owned; zero-init valid) --
	int selected;
	int scroll; // first visible row index
	ScrollTextState marquee;
	// -- internal (widget-private; zero-init valid) --
	bool input_pending;	  // selection changed since last render
	const void* drawn_id; // identity last rendered (defensive guard)
	int drawn_count;
	int prev_selected; // selection last rendered (header pre-target)
	int last_visible;  // rows drawn last frame (LEFT/RIGHT page size)
} ListView;

// Input: UP/DOWN PAD_justRepeated, wraps unless no_wrap, skips headers.
// LEFT/RIGHT (unless no_lr_paging) and L2/R2 page by the visible window, clamped. A => ACTIVATED{index},
// B => BACK, MENU tap => MENU{index}, X/Y => BUTTON{btn,index}. Everything
// else untouched, NONE returned. When the list is empty, B/MENU/X/Y still
// report (index -1) so apps keep their empty-state actions, and A reports
// BUTTON{BTN_A, -1} (empty states may advertise an A action, e.g. "NEW").
ListViewAction UI_listViewHandleInput(ListView* v);

// Jump the selection to the start of the adjacent first-letter group, for fast
// navigation of long alphabetically-sorted lists (wired to L1/R1 by callers).
// dir > 0 -> first row of the next letter; dir < 0 -> first row of the previous
// letter. Returns true if the cursor moved; no-op at the ends or on an
// empty/single-row list. Only meaningful for label-sorted lists.
bool UI_listViewJumpInitial(ListView* v, int dir);

// Render one frame. Does NOT clear the screen - callers GFX_clear first.
void UI_listViewRender(ListView* v, SDL_Surface* screen);

// The app's single dirty term: pending input, travelling pill, or a marquee
// that needs a main-surface render. Steady GPU marquee scrolling is NOT
// busy - drive it with UI_listViewTickIdle from the idle branch.
bool UI_listViewBusy(ListView* v);

// Idle marquee tick: activate-after-delay + animate. Call in the idle
// (non-dirty) branch of the main loop.
void UI_listViewTickIdle(ListView* v);

// Explicit content change: snap glide, selected=0, scroll=0, marquee clear.
// Callers that relocate the cursor after a content change call this first,
// then assign v->selected.
void UI_listViewReset(ListView* v, int count, const void* list_id);

// ---- Brick OS lists outside a ListView (bos_list.c; apps that link $(BOS_UI_SRCS)) ----
// A group of rows in area, rows from get(); the focus (focused) or the open row (not focused) at sel.
int BOS_groupRows(SDL_Surface* s, const SDL_Rect* area, int rh, int count, int sel, bool focused, int* scroll,
				  BosGlide* pill, BosGlide* scr, bool snap, void (*get)(void* ctx, int i, bool hot, ListViewRow* r),
				  void* ctx);
// Two columns: a list left (380), a large title and a group right; the focus in one of them.
typedef struct {
	const char* status;
	int nleft, left_sel;
	int* left_scroll;
	const char* title, *sub;
	const char* note; // the right side's text when it has no rows
	int nright, right_sel;
	int* right_scroll;
	bool right_focused;
	void (*get_left)(void* ctx, int i, bool hot, ListViewRow* r);
	void (*get_right)(void* ctx, int i, bool hot, ListViewRow* r);
	void* ctx;
	const BosHint* hints;
	int nhints;
	const BosHint* lhints;
	int nlhints;
} BosColumnsView;
void BOS_columns(SDL_Surface* s, const BosColumnsView* v);
bool BOS_columnsMoving(void);

#endif // UI_LISTVIEW_H
