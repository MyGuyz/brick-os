#include "ui_contextmenu.h"
#include "ui_list.h"
#include "ui_accent.h"
#include "ui_draw.h"
#include "api.h"
#include "bos_ui.h"
#include "defines.h"
#include <string.h>

void BOS_uiSheet(SDL_Surface* s, const char* const* labels, int n, int sel);
int BOS_uiSheetCols(int n);
int BOS_uiSheetTop(int h, int n);

static ContextMenuItem cm_items[CONTEXTMENU_MAX_ITEMS];
static int cm_count;
static int cm_selected;
static bool cm_open;
static int cm_close_guard; // counts down frames after close to prevent reopen
static bool cm_slide;		// opened, not drawn yet: it slides up first (DESIGN 5.7)

void ContextMenu_open(ContextMenuItem* items, int count) {
	if (count > CONTEXTMENU_MAX_ITEMS)
		count = CONTEXTMENU_MAX_ITEMS;
	memcpy(cm_items, items, count * sizeof(ContextMenuItem));
	cm_count = count;
	cm_selected = 0;
	cm_open = true;
	cm_slide = true;
}

ContextMenuResult ContextMenu_handleInput(void) {
	ContextMenuResult result = {CONTEXTMENU_NONE, -1};

	// Tick close guard (once per frame via this call)
	if (cm_close_guard > 0) {
		cm_close_guard--;
		return result;
	}

	if (!cm_open)
		return result;

	// MENU closes on the RELEASE edge: the release is what re-triggers
	// PAD_tappedMenu in the game list, so it must land inside the close-guard
	// window — closing on the press meant the release arrived frames after
	// the guard expired and instantly reopened the menu (broken toggle).
	if (PAD_justPressed(BTN_B) || PAD_justReleased(BTN_MENU)) {
		result.action = CONTEXTMENU_CANCEL;
		cm_open = false;
		cm_close_guard = 2;
		GFX_clearLayers(LAYER_OVERLAY);
		return result;
	}

	if (cm_count == 0)
		return result;

	if (PAD_justPressed(BTN_A)) {
		result.action = CONTEXTMENU_SELECTED;
		result.id = cm_items[cm_selected].id;
		cm_open = false;
		cm_close_guard = 2;
		GFX_clearLayers(LAYER_OVERLAY);
		return result;
	}

	if (BOS_uiSheetCols(cm_count) == 2) { // the sheet's two columns
		PAD_gridNav(&cm_selected, cm_count, 2);
	} else
		PAD_navigateMenu(&cm_selected, cm_count);

	return result;
}

// The sheet slides up from the hint bar over the dimmed page, 220 ms (DESIGN 5.7). The GPU moves it: the dim is
// one pixel stretched, the sheet and the hint bar are views into the finished picture, so nothing is drawn again
// and the page under it is not touched. Blocking, like every opening move.
static void slideUp(SDL_Surface* surf, int n) {
	int ms = BOS_motionMs(220);
	if (ms <= 0)
		return;
	int sw = surf->w, sh = surf->h;
	int top = BOS_uiSheetTop(sh, n), bottom = sh - BOS_px(BOS_BAR_H), h = bottom - top;
	if (top < 0 || h <= 0)
		return;
	SDL_Surface* dim = SDL_CreateRGBSurface(SDL_SWSURFACE, 1, 1, 32, 0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000);
	SDL_Surface* sheet = SDL_CreateRGBSurfaceFrom((Uint8*)surf->pixels + top * surf->pitch, sw, h, 32, surf->pitch,
												  0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000);
	SDL_Surface* bar = SDL_CreateRGBSurfaceFrom((Uint8*)surf->pixels + bottom * surf->pitch, sw, sh - bottom, 32,
												surf->pitch, 0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000);
	// the sheet's last row: stretched under it while it rises past its place, so no gap opens above the bar
	SDL_Surface* tail = SDL_CreateRGBSurfaceFrom((Uint8*)surf->pixels + (bottom - 1) * surf->pitch, sw, 1, 32,
												 surf->pitch, 0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000);
	if (dim && sheet && bar && tail) {
		// the page as drawn this frame (its GPU pictures put into it under a sheet) onto the glass first: the frames
		// below only composite, and the screen's texture may still hold an older frame or only a band of one
		SDL_Surface* scr = GFX_getScreen();
		GFX_clearLayers(LAYER_OVERLAY);
		if (scr)
			GFX_flip(scr);
		uint32_t t0 = SDL_GetTicks();
		for (;;) {
			float t = (float)(SDL_GetTicks() - t0) / (float)ms;
			if (t >= 1)
				break;
			float e = BOS_ease(t);
			int y = top + (int)(h * (1 - BOS_easeBack(t, 0.9f))); // ~3 % past its place, then back (§5.7)
			GFX_clearLayers(LAYER_OVERLAY);
			*(Uint32*)dim->pixels = (Uint32)(153 * e) << 24; // the dim deepens to 60 % black as it comes
			GFX_drawOnLayer(dim, 0, 0, sw, bottom, 1.0f, false, LAYER_OVERLAY);
			GFX_drawOnLayer(sheet, 0, y, sw, h, 1.0f, false, LAYER_OVERLAY); // the bar hides what hangs below
			if (y < top)
				GFX_drawOnLayer(tail, 0, y + h, sw, top - y, 1.0f, false, LAYER_OVERLAY);
			GFX_drawOnLayer(bar, 0, bottom, sw, sh - bottom, 1.0f, false, LAYER_OVERLAY);
			PLAT_GPU_Flip();
		}
	}
	if (dim)
		SDL_FreeSurface(dim);
	if (sheet)
		SDL_FreeSurface(sheet);
	if (bar)
		SDL_FreeSurface(bar);
	if (tail)
		SDL_FreeSurface(tail);
}

void ContextMenu_render(SDL_Surface* screen) {
	if (!cm_open || cm_count == 0)
		return;

	int sw = screen->w;
	int sh = screen->h;

	// Render onto an ARGB surface, then blit to LAYER_OVERLAY (on top of everything)
	static SDL_Surface* surf = NULL;
	if (!surf || surf->w != sw || surf->h != sh) {
		if (surf)
			SDL_FreeSurface(surf);
		surf = SDL_CreateRGBSurface(SDL_SWSURFACE, sw, sh, 32,
									0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000);
		if (!surf)
			return;
	}

	const char* labels[CONTEXTMENU_MAX_ITEMS];
	for (int i = 0; i < cm_count; i++)
		labels[i] = cm_items[i].label;
	BOS_uiSheet(surf, labels, cm_count, cm_selected);
	if (cm_slide) {
		cm_slide = false;
		slideUp(surf, cm_count);
	}
	GFX_clearLayers(LAYER_OVERLAY);
	GFX_drawOnLayer(surf, 0, 0, sw, sh, 1.0f, false, LAYER_OVERLAY);
}


bool ContextMenu_isOpen(void) {
	return cm_open || cm_close_guard > 0;
}
