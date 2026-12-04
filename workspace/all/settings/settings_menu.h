#ifndef SETTINGS_MENU_H
#define SETTINGS_MENU_H

#include <pthread.h>
#include <stdbool.h>
#include "sdl.h"
#include "api.h"

// Forward declarations
struct SettingItem;
struct SettingsPage;

// ============================================
// Device Platform (shared across settings modules)
// ============================================

typedef enum {
	PLAT_UNKNOWN = 0,
	PLAT_TG5040,
	PLAT_TG5050,
	PLAT_MY355
} DevicePlatform;

// ============================================
// Item Types
// ============================================

typedef enum {
	ITEM_CYCLE,		 // left/right cycles through value labels
	ITEM_COLOR,		 // like CYCLE but also draws a color swatch
	ITEM_BUTTON,	 // A to press (e.g., "Reset to defaults")
	ITEM_SUBMENU,	 // A opens sub-page
	ITEM_STATIC,	 // display-only (e.g., About version info)
	ITEM_TEXT_INPUT, // A opens UIKeyboard_open()
} ItemType;

// ============================================
// Setting Item
// ============================================

typedef struct SettingItem {
	const char* name;
	const char* desc; // description shown at bottom when selected
	ItemType type;
	int visible; // 1=shown, 0=hidden (for device-conditional items)

	// ITEM_CYCLE
	const char** labels; // array of display strings
	int label_count;
	int current_idx;			// current selection index
	int (*get_value)(void);		// returns current value
	void (*set_value)(int val); // sets value
	int* values;				// maps idx -> actual value (NULL means idx=value)
	int a_cycles;				// 1 = A also steps to the next value (a two-value flip row)
	int def_idx;				// 1 + the default value's index: a changed value gets a dot (DESIGN 7.1a); 0 none
	void (*on_clear)(void);		// X clears the value (e.g. unbind); NULL = X does nothing

	// ITEM_BUTTON; on an ITEM_CYCLE, A calls it when set (e.g. capture a button)
	void (*on_press)(void);

	// ITEM_SUBMENU
	struct SettingsPage* submenu;

	// ITEM_STATIC
	char display_text[128];
	const char* (*get_display)(void); // dynamic display text getter

	// ITEM_TEXT_INPUT
	char text_value[128];
	void (*on_text_set)(const char* text);
	const char* (*get_text)(void); // returns current text value for display

	// Reset (shared by CYCLE items in a group)
	void (*on_reset)(void);

	// Custom draw (for WiFi/BT items with icons)
	void (*custom_draw)(SDL_Surface* screen, struct SettingItem* item,
						int x, int y, int w, int h, int selected);
	void* user_data; // for custom items (network/device info)
	int name_check;	 // 1 = a check mark right after the name (the connected WiFi network)
	// Brick OS layout (DESIGN §6.8): a free block drawn by custom_draw outside the group, a group header above a row,
	// a ธีมสี colour row (1 + THEME_FOCUS / PRIMARY / HINT: a dot from the theme; A opens the colour sheet), X's label
	int height;				 // mockup px of a free block (0 = a normal row)
	const char* header;		 // starts a new group with this small title above it
	int color_slot;
	uint32_t (*dot_color)(void); // ไฟ LED: a colour dot (after the get_display text, if any) and a chevron
	const char* clear_label; // X's hint (default "Clear")
	int cursor;				 // a free block's own focus (ธีมสี's cards)
	int keycaps;			 // the value is buttons: "MENU+R1" drawn as caps joined by "+", "MENU|Hold" adds a word
	int (*on_input)(struct SettingItem* it); // takes the D-pad before the list; 1 = used it
	int keybtn;  // ปุ่มพิเศษ (DESIGN §6.9b v7): 1 + BOSKEY_*; with keyhold, the slot this row shows; A opens its list
	int keyhold; // 0 กดคลิก, 1 กดค้าง
	// อัปเดต / แอปที่ปักหมุด (DESIGN §6.7a, §6.7b)
	const char* pill;		// a primary pill before the chevron ("ใหม่")
	int chevron;			// a chevron on a button row
	const char* lead_icon;	// an app tile (icon on surface2) before the name
	uint32_t lead_color;	// the tile icon's colour
	char note[16];			// small text before the value (a pin's place: "2")
	int lifted;				// จัดเรียง: lifted 12 px, ▲▼ in place of the value
	const char* a_label;	// the A / B hints, when not the usual ones ("" hides A)
	const char* b_label;
	const char* lhint_keys; // a left hint ("▲▼" ย้าย)
	const char* lhint_label;
	// ภาพปก (DESIGN §6.7d)
	const char* y_label;			   // Y's hint (the row's on_input takes Y)
	uint32_t value_rgb, value_rgb_hot; // a coloured value text (0 = the usual text2)
	const char* value_icon;			   // an icon before the value text
	int bar_pct;					   // 1 + percent: a progress bar before the value (0 = none)
	uint32_t name_rgb, name_rgb_hot;   // a coloured name (danger rows)
	SDL_Surface* lead_image;		   // a game's picture (fits 50x64) before the name
	int lead_frame;					   // no picture yet: an empty 50x64 frame with an image icon
} SettingItem;

// ============================================
// Settings Page
// ============================================

typedef struct SettingsPage {
	const char* title;
	SettingItem* items; // array of items
	int item_count;
	int selected;
	int scroll;
	int is_list; // 1=category list (shrink pills), 0=settings (full-width pills)
	int sections; // the group headers are sections (DESIGN 7.1a): L1/R1 jump, the description under the rows
	int led_preview; // ไฟ LED pages: the lights show the user's own settings while this page is open

	// Lifecycle callbacks (for WiFi/BT pages)
	void (*on_show)(struct SettingsPage* page);
	void (*on_hide)(struct SettingsPage* page);
	void (*on_tick)(struct SettingsPage* page); // called each frame for dynamic updates

	// Dynamic items (WiFi/BT)
	int dynamic_start;		// index where dynamic items begin (-1 if none)
	int max_items;			// allocated capacity of items array
	pthread_rwlock_t lock;	// reader/writer lock for thread safety
	int needs_layout;		// flag: scanner thread updated items
	int input_blocked;		// flag: block value cycling (e.g. async toggle in progress)
	const char* status_msg; // transient message rendered below items (e.g. "Scanning...")
	SDL_Surface* screen;	// screen surface for overlay rendering (set by main app)
} SettingsPage;

// ============================================
// Menu System API
// ============================================

// Page stack management
void settings_menu_init(void);
// B on the first page asks "ออกจาก <app> ไหม" before leaving (DESIGN 7.7); NULL (the default): it leaves at once
void settings_menu_askOnLeave(const char* app);
void settings_menu_push(SettingsPage* page);
void settings_menu_pop(void);
SettingsPage* settings_menu_current(void);

void settings_menu_handle_input(bool* quit, bool* dirty);

// True while the list-mode selection pill is mid-glide — the host loop must
// keep the screen dirty until it settles.
bool settings_menu_glide_active(void);


// Render the current page
void settings_menu_render(SDL_Surface* screen, IndicatorType show_setting);
void settings_menu_before_render(SDL_Surface* screen); // Brick OS: before the screen is cleared for a new frame

// Sync a CYCLE item's current_idx from its get_value callback
void settings_item_sync(SettingItem* item);

// Get the visible item count for a page
int settings_page_visible_count(SettingsPage* page);

// Get visible item by visible index (skipping hidden items)
SettingItem* settings_page_visible_item(SettingsPage* page, int visible_idx);

// Map actual index to visible index
int settings_page_actual_to_visible(SettingsPage* page, int actual_idx);

// Reset all items in a page to defaults
void settings_page_reset_all(SettingsPage* page);

// Initialize a page's rwlock (call for pages with dynamic items)
void settings_page_init_lock(SettingsPage* page);

// ============================================
// Async op helpers (shared by WiFi/BT toggle + action wait loops)
// ============================================

// Spawn fn on a worker thread and block on the standard cancellable loading
// overlay (title + "Press B to cancel") until *done is set or B is pressed
// (the worker keeps running after cancel; it owns clearing *busy).
// No-ops when *busy is already set. Replicates the former wifi/bt toggle loops.
// `screen` is the destination surface for the overlay: callers invoked from a
// pushed submenu (e.g. bt_run_action) must pass their owning page's screen,
// not settings_menu_current()->screen, since a submenu's own screen is unset.
void settings_run_async(SDL_Surface* screen, const char* title,
						void* (*fn)(void*), void* arg,
						volatile int* done, volatile int* busy);

// Sleep in 100ms slices while *running and (!wake || !*wake).
void settings_scanner_sleep(int seconds, volatile int* running, volatile int* wake);

// ============================================
// Helper macros for item initialization
// ============================================

#define ITEM_CYCLE_INIT(_name, _desc, _labels, _lcount, _values, _get, _set, _reset) \
	{.name = (_name), .desc = (_desc), .type = ITEM_CYCLE, .visible = 1, .labels = (_labels), .label_count = (_lcount), .current_idx = 0, .get_value = (_get), .set_value = (_set), .values = (_values), .on_press = NULL, .submenu = NULL, .display_text = {0}, .get_display = NULL, .text_value = {0}, .on_text_set = NULL, .get_text = NULL, .on_reset = (_reset), .custom_draw = NULL, .user_data = NULL}

#define ITEM_COLOR_INIT(_name, _desc, _labels, _lcount, _values, _get, _set, _reset) \
	{.name = (_name), .desc = (_desc), .type = ITEM_COLOR, .visible = 1, .labels = (_labels), .label_count = (_lcount), .current_idx = 0, .get_value = (_get), .set_value = (_set), .values = (_values), .on_press = NULL, .submenu = NULL, .display_text = {0}, .get_display = NULL, .text_value = {0}, .on_text_set = NULL, .get_text = NULL, .on_reset = (_reset), .custom_draw = NULL, .user_data = NULL}

#define ITEM_BUTTON_INIT(_name, _desc, _on_press) \
	{.name = (_name), .desc = (_desc), .type = ITEM_BUTTON, .visible = 1, .labels = NULL, .label_count = 0, .current_idx = 0, .get_value = NULL, .set_value = NULL, .values = NULL, .on_press = (_on_press), .submenu = NULL, .display_text = {0}, .get_display = NULL, .text_value = {0}, .on_text_set = NULL, .get_text = NULL, .on_reset = NULL, .custom_draw = NULL, .user_data = NULL}

#define ITEM_SUBMENU_INIT(_name, _desc, _submenu) \
	{.name = (_name), .desc = (_desc), .type = ITEM_SUBMENU, .visible = 1, .labels = NULL, .label_count = 0, .current_idx = 0, .get_value = NULL, .set_value = NULL, .values = NULL, .on_press = NULL, .submenu = (_submenu), .display_text = {0}, .get_display = NULL, .text_value = {0}, .on_text_set = NULL, .get_text = NULL, .on_reset = NULL, .custom_draw = NULL, .user_data = NULL}

#define ITEM_STATIC_INIT(_name, _desc, _get_display) \
	{.name = (_name), .desc = (_desc), .type = ITEM_STATIC, .visible = 1, .labels = NULL, .label_count = 0, .current_idx = 0, .get_value = NULL, .set_value = NULL, .values = NULL, .on_press = NULL, .submenu = NULL, .display_text = {0}, .get_display = (_get_display), .text_value = {0}, .on_text_set = NULL, .get_text = NULL, .on_reset = NULL, .custom_draw = NULL, .user_data = NULL}

#define ITEM_TEXT_INPUT_INIT(_name, _desc, _get_text, _on_text_set) \
	{.name = (_name), .desc = (_desc), .type = ITEM_TEXT_INPUT, .visible = 1, .labels = NULL, .label_count = 0, .current_idx = 0, .get_value = NULL, .set_value = NULL, .values = NULL, .on_press = NULL, .submenu = NULL, .display_text = {0}, .get_display = NULL, .text_value = {0}, .on_text_set = (_on_text_set), .get_text = (_get_text), .on_reset = NULL, .custom_draw = NULL, .user_data = NULL}

#endif // SETTINGS_MENU_H
