// Main-menu art (res/menu/*.png: console logos, tool icons; or a user's console logo by its absolute path), loaded
// once and pre-scaled to the box it is drawn in, so the render loop only blits.

#include "menuart.h"
#include "area_scale.h"
#include "artloader.h"

#include "defines.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "api.h"
#include "image_probe.h"

// room for every bundled logo and icon (res/menu: 45 + 15) at a view's box and then some (a few views' boxes); the
// surfaces are small (a Grid logo at most ~120 KB)
#define MENUART_SLOTS 96
#define MENUART_RETRY_MS 10000 // a remembered failed load is tried again after this (out of memory then, not now)

typedef struct {
	char file[MAX_PATH];
	int box_w;
	int box_h;
	SDL_Surface* surface; // NULL = a remembered failed load
	Uint32 failed_at;	  // the failed load's SDL_GetTicks (MENUART_RETRY_MS)
	unsigned int stamp;	  // last use; the lowest (least recently used) is evicted
	bool used;
} MenuArtSlot;

static MenuArtSlot slots[MENUART_SLOTS];
static unsigned int next_stamp = 0;


static SDL_Surface* store(const char* file, int box_w, int box_h, SDL_Surface* surface);

void MenuArt_quit(void) {
	for (int i = 0; i < MENUART_SLOTS; i++) {
		if (slots[i].surface)
			GFX_freeSurfaceAndTexture(slots[i].surface);
	}
	memset(slots, 0, sizeof(slots));
	next_stamp = 0;
}
