// The boot wall breaking over Home (DESIGN.md 5.12): see boot_reveal.c
#ifndef BOOT_REVEAL_H
#define BOOT_REVEAL_H

#include "sdl.h"
#include <stdbool.h>

// At start: the boot wall (show2) is up, so Home will take over from it
void BootReveal_begin(void);
// Each loop, first: true while Home must wait under the wall without presenting (the wall is building, or just built)
bool BootReveal_hold(SDL_Surface* screen);
// The wall is breaking over Home: draw every frame
bool BootReveal_active(void);
// Right before the frame's flip: the black, the name and the wall or its pieces as GPU sprites over Home
void BootReveal_draw(SDL_Surface* screen);

#endif
