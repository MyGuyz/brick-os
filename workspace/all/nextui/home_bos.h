#ifndef HOME_BOS_H
#define HOME_BOS_H

// Brick OS Home (DESIGN.md 6.1): drawn whole when Layouts > Home layout is Grid.

#include <stdbool.h>

#include "sdl.h"
#include "types.h"

typedef enum {
	HOMEBOS_UNHANDLED, // the caller's own handlers see the press (SELECT, START, the F keys)
	HOMEBOS_HANDLED,
	HOMEBOS_SEARCH,	  // Y: the caller opens search
	HOMEBOS_SWITCHER, // MENU held: the caller opens the Game Switcher
	HOMEBOS_OPTIONS,  // MENU tapped on a game: the caller opens its options (HomeBos_focusedGame)
} HomeBosInput;

bool HomeBos_active(void); // Home is showing in the Brick OS layout
void HomeBos_reset(void);  // rebuild the cards and counts on the next frame
void HomeBos_render(SDL_Surface* screen);
bool HomeBos_animating(void);
bool HomeBos_videoPlaying(void); // a video cover is playing: keep the loop at 60 fps (no idle slow-down)
bool HomeBos_videoTick(void);	 // its new frame is in its sprite: show the screen again as it is (PLAT_GPU_Flip)
bool HomeBos_pending(void);                 // the page just drawn is still waiting for a picture
int HomeBos_page(void);						// 1 Home, 2 แอปทั้งหมด (page changes slide, nextui.c)
const SDL_Rect* HomeBos_launchRect(void);
// the game loading scene (DESIGN 5.13), blocking; false: ภาพเคลื่อนไหว ปิด (nothing shown)
bool HomeBos_launchScene(SDL_Surface* s, const char* rom, const char* name, const SDL_Rect* from); // the focused cover or tile of the page last drawn, NULL if none
bool HomeBos_appScene(SDL_Surface* s, const char* pak, const SDL_Rect* from); // an app (pak) starts: its loading scene, left on the screen
int BosGames_page(void);					// 10 the wheel, 11 a console's games
HomeBosInput HomeBos_handleInput(unsigned long now, bool* dirty, bool tap_menu);
void HomeBos_quit(void);
Entry* HomeBos_focusedGame(void); // the เล่นต่อ card in focus, NULL on the app row



// สลับเกม (DESIGN.md 6.5)
#include <time.h>
typedef struct {
	char path[512];	   // the ROM
	char name[256];
	char preview[512]; // its resume frame, "" for none
	int seconds;	   // play time, 0 unknown
} BosSwitchCard;
// cards: sel-2 .. sel+2 (NULL where there is none); count 0 draws the empty state
void BosSwitcher_render(SDL_Surface* screen, const BosSwitchCard* const cards[5], int sel, int count, bool playing,
						time_t saved_at, bool from_game);
bool BosSwitcher_animating(void);

// เกม (DESIGN.md 6.3): the Consoles tab drawn as consoles | games
typedef enum { BOSGAMES_UNHANDLED, BOSGAMES_HANDLED, BOSGAMES_SEARCH, BOSGAMES_HOME, BOSGAMES_OPTIONS, BOSGAMES_SWITCHER } BosGamesInput;
bool BosGames_active(void);
void BosGames_reset(void);
void BosGames_openConsole(const char* console_path); // Home's Ports: เกม on that console's games, B back to Home
void BosGames_restore(const char* console_path, const char* rom_path); // เกม on this console's games, on this game
void BosGames_render(SDL_Surface* screen);
bool BosGames_animating(void);
BosGamesInput BosGames_handleInput(unsigned long now, bool* dirty, bool tap_menu, bool tap_select);
Entry* BosGames_focusedGame(void); // step 2's focused game, else NULL
// Y (DESIGN §6.4b): the keyboard, then its results as เกม's step 2 (from_home: เกม opens, B goes back to Home).
// false when nothing was typed: the page stays as it is.
bool BosGames_search(bool from_home, bool* dirty);
void BosGames_endSearch(void); // leaving เกม: the results go, the page is as it was before Y
// ปุ่มพิเศษ (DESIGN.md §6.9b)
bool BosPick_poll(bool* dirty); // a pick Settings asked for: starts it; true while picking
int BosAction_poll(bool* dirty); // an action keymon left: 0 none, 1 run, 2 open the Game Switcher
#endif
