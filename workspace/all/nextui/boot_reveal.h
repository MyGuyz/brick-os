// The boot wall breaking over Home (DESIGN.md 5.12): see boot_reveal.c
#ifndef BOOT_REVEAL_H
#define BOOT_REVEAL_H

#include "sdl.h"
#include <stdbool.h>

// At start, before GFX_init: the boot wall (show2) is up, so Home will take over from it; until then no frame of
// Home's reaches the screen
void BootReveal_begin(void);
// Each loop, first: true while Home must wait under the wall without presenting (the wall is building, or just built)
bool BootReveal_hold(SDL_Surface* screen);
// The wall is breaking over Home: draw every frame
bool BootReveal_active(void);
// Right before every present (GFX_setPresentHook): the black, the name and the wall or its pieces as GPU sprites
void BootReveal_draw(void);

#endif
