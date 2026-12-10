#include "boot_reveal.h"
#include "ui_draw.h"
#include "api.h"
#include <SDL2/SDL_image.h>
#include "config.h"
#include "defines.h"
#include "shortcuts.h"
#include "ui_menubar.h"
#include "ui_buttonhintbar.h"
#include "utils.h"
#include "brand.h"
#include <assert.h>
#include <msettings.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/types.h>
#include <unistd.h>

#include "content.h"
#include "display_helper.h"
#include "collcount.h"
#include "gameinfo.h"
#include "home_stats.h"
#include "gamelist.h"
#include "home.h"
#include "homeart.h"
#include "infoband_layout.h"
#include "gameswitcher.h"
#include "imgloader.h"
#include "launcher.h"
#include "menuart.h"
#include "menutabs.h"
#include "home_bos.h"
#include "ui_font.h"
#include "ui_contextmenu.h"
#include "ui_fade.h"
#include "ui_listview.h"
#include "recents.h"
#include "artloader.h"
#include "types.h"
#include "cpu_policy.h"
#include "../musicplayer/music_service_client.h"
#include "bos_keys.h"
#include "home_bos.h"
#include "bos_ui.h"

// Boot-phase stamps into the same file the launch scripts write, so a slow
// boot can be attributed (script phase vs GFX init vs content scan vs first
// frame) straight from /tmp/nextui_boottime on the device.
static void bootStamp(const char* tag) {
	FILE* file = fopen("/tmp/nextui_boottime", "a");
	if (!file)
		return;
	char uptime[64] = "?";
	FILE* up = fopen("/proc/uptime", "r");
	if (up) {
		if (fgets(uptime, sizeof(uptime), up))
			trimTrailingNewlines(uptime);
		fclose(up);
	}
	fprintf(file, "nextui %s %s\n", tag, uptime);
	fclose(file);
}

Directory* top;
Array* stack; // DirectoryArray

bool quit = false;
bool startgame = false;
ResumeState resume = {0};
RestoreState restore = {.depth = -1, .relative = -1};
static bool simple_mode = false;
static int animationdirection = 0;
// Brick OS motion (§5.7): the page of the frame last drawn (0: not one of ours), whether a launch from it may grow
// the focused picture, and that the launch's fade to black has been shown (nothing is drawn after it).
int bos_last_page = 0;
bool bos_zoom_ok = false;
bool bos_launched_out = false;
extern bool bos_app_scene; // an app's loading scene is up: it stays (the app carries on from it)

static void Menu_init(void) {
	stack = Array_new(); // array of open Directories
	Recents_init();
	Recents_setHasEmu(hasEmu);
	Recents_setHasM3u(hasM3u);
	Shortcuts_init();

	MenuTabs_init();
	char last_path[MAX_PATH] = "";
	if (exists(LAST_PATH))
		getFile(LAST_PATH, last_path, sizeof(last_path));
	MenuTabs_openRoot(MenuTabs_initialTab(last_path));
	loadLast(); // restore state when available
	// Brick OS: back from a game, loadLast has walked into the console's folder, which shows the old list page
	// (เกม draws only at the root). Pop back to the root and put เกม on that console and game instead.
	if (MenuTabs_current() == MENU_TAB_CONSOLES && stack->count > 1) {
		Directory* console = stack->items[1];
		char console_path[MAX_PATH], rom_path[MAX_PATH] = "";
		snprintf(console_path, sizeof(console_path), "%s", console->path);
		if (top->entries && top->selected >= 0 && top->selected < top->entries->count)
			snprintf(rom_path, sizeof(rom_path), "%s", ((Entry*)top->entries->items[top->selected])->path);
		while (stack->count > 1)
			closeDirectory();
		BosGames_restore(console_path, rom_path);
	}

	GameList_init(simple_mode);
}

static void Menu_quit(void) {
	Recents_quit();
	Shortcuts_quit();
	DirectoryArray_free(stack);
	MenuTabs_quit(); // the parked roots (never in the stack)

	UI_fadeCacheClear();
	ArtLoader_quit(); // the worker first: it decodes into surfaces the caches below would otherwise never see freed
	MenuArt_quit();
}

///////////////////////////////////////

static bool dirty = true;

#define IDLE_TIMEOUT_MS 3000 // 3 seconds of no input
#define IDLE_FRAME_MS 100	 // ~10 FPS when idle
#define PREFETCH_IDLE_MS 8	 // of an idle 16 ms slot, what building ahead may use (the rest sleeps)
#define PREFETCH_MARGIN_MS 2 // a dirty frame's leftover kept free, so the next frame's input and render start on time
static uint32_t last_active_input = 0;

// CPU frequency policy: full range through the boot-time init, the menu cap
// while navigating, a lower cap when idle. Pure state machine in cpu_policy.c;
// this is the only place it touches the hardware.
static CPUPolicy cpu_policy;
static bool cpu_policy_started = false;
static bool cpuBootDone(void) {
	return exists(CPU_POLICY_BOOT_MARKER);
}
static void startCPUPolicy(bool boot_done);
static void applyCPUPolicy(CPUPolicyAction action) {
	// Big core (tg5050): online for the boot phase, offline for the rest of the
	// launcher's life — see PLAT_setBigCoreOnline. Order matters: online before
	// driving its policy, drive it (harmless once gone) before taking it down.
	switch (action) {
	case CPU_POLICY_SET_AUTO:
		PLAT_setBigCoreOnline(true);
		PWR_setCPUSpeedAuto();
		break;
	case CPU_POLICY_SET_MENU:
		PWR_setCPUSpeed(CPU_SPEED_MENU);
		PLAT_setBigCoreOnline(false);
		break;
	case CPU_POLICY_SET_IDLE:
		PWR_setCPUSpeed(CPU_SPEED_MENU_IDLE);
		PLAT_setBigCoreOnline(false);
		break;
	case CPU_POLICY_KEEP:
		break;
	}
}
static void startCPUPolicy(bool boot_done) {
	// GFX_init's 1 s startup boost would otherwise restore the pre-boost cap
	// under the policy's full-range boot phase (seen as a 0.4 s dip to the
	// menu cap right before the first frame).
	GFX_endStartupBoost();
	applyCPUPolicy(CPUPolicy_start(&cpu_policy, SDL_GetTicks(), boot_done));
	cpu_policy_started = true;
}

SDL_Surface* screen = NULL;
static SDL_Surface* blackBG = NULL;

// Game list screen (input + render) lives in gamelist.c

// Crop away the top menu-bar strip of a captured full-screen surface, returning
// just the content region below it. The vertical (game switcher) screen
// transition slides these cropped pages so they carry no menu bar of their own —
// the fixed LAYER_OVERLAY bar owns the top strip and stays put while only the
// content beneath it slides. Caller frees the returned surface.
static SDL_Surface* cropBelowMenuBar(SDL_Surface* src, int bar_h) {
	if (!src || bar_h < 0 || bar_h >= src->h)
		return NULL;
	int cw = src->w;
	int ch = src->h - bar_h;
	SDL_Surface* out = SDL_CreateRGBSurfaceWithFormat(
		0, cw, ch, 32, SDL_PIXELFORMAT_ARGB8888);
	if (!out)
		return NULL;
	SDL_SetSurfaceBlendMode(src, SDL_BLENDMODE_NONE);
	SDL_BlitSurface(src, &(SDL_Rect){0, bar_h, cw, ch}, out, NULL);
	SDL_SetSurfaceBlendMode(out, SDL_BLENDMODE_NONE);
	return out;
}

int main(int argc, char* argv[]) {
	// Must precede autoResume(): that path returns before the rest of init, so
	// a stale flag would ride into the auto-resumed game as a silent netplay
	// launch. Stale = a previous launch never consumed it.
	unlink(NETPLAY_LAUNCH_PATH);
	unlink("/tmp/bos_launch_scene"); // an app that did not take its loading scene (DESIGN 5.13): the next one must not

	if (autoResume()) {
		// a Launch Options request left behind must not fire after the resumed game
		unlink(PENDING_LAUNCH_PATH);
		return 0; // nothing to do
	}

	// Lift the CPU cap before InitSettings, not just inside GFX_init: on tg5050
	// the settings library alone is ~0.45s of the ~1s start-to-first-frame.
	GFX_startStartupBoost(MODE_MAIN);
	// Fresh boot: take over from that 1 s boost right away and run the whole
	// start-up (InitSettings, GFX_init, menu init incl. a first-boot ROM
	// rescan) at full range — on tg5050 GFX_init alone outlasts the boost,
	// which showed as a 0.8 s dip to the floor before the first frame. A
	// relaunch (marker present) keeps the boost and caps at its first frame.
	if (!cpuBootDone())
		startCPUPolicy(false);

	simple_mode = exists(SIMPLE_MODE_PATH);
	Content_setSimpleMode(simple_mode);

	bootStamp("start");
	InitSettings();

	// back from a game that left its last frame up (MENU+SELECT into the
	// switcher, Quit from the in-game menu): start on that picture instead of a
	// black screen; the switcher opens on the same one
	SDL_Surface* held_frame = NULL;
	if (exists(HELD_FRAME_PATH)) {
		char frame_path[MAX_PATH];
		getFile(HELD_FRAME_PATH, frame_path, sizeof(frame_path));
		unlink(HELD_FRAME_PATH);
		SDL_Surface* image = IMG_Load(frame_path); // the menu's BMP, or a state's PNG named .bmp
		if (exactMatch(frame_path, HELD_FRAME_BMP))
			unlink(HELD_FRAME_BMP);
		if (image) {
			held_frame = SDL_ConvertSurfaceFormat(image, SDL_PIXELFORMAT_ARGB8888, 0);
			SDL_FreeSurface(image);
			if (held_frame)
				SDL_SetSurfaceBlendMode(held_frame, SDL_BLENDMODE_NONE);
		}
	}
	PLAT_setClearImage(held_frame);
	GameSwitcher_setHeldFrame(held_frame != NULL);

	BootReveal_begin(); // before the window: its first frames are held back while the boot wall is up
	screen = GFX_init(MODE_MAIN);
	bootStamp("after gfx init");

	PAD_init();
	BOS_sfxInit();
	PAD_repeatAccel = 1; // a long hold races through a long list
	VIB_init();
	PWR_init();
	if (!HAS_POWER_BUTTON && !simple_mode)
		PWR_disableSleep();
	// Music left playing in the background (START in the Music Player): a power
	// tap only turns the screen off, since a real sleep would pause it
	PWR_setScreenOffCheck(MusicService_isPlaying);

	initImageLoaderPool();
	GameInfo_init();
	HomeStats_init();
	CollCount_init();
	Menu_init();
	// Launch Options' Launch: the pak script left a ROM to start. This needs Menu_init (Recents, the tabs and
	// loadLast's restored list, which Entry_open uses to save the return position) but nothing after it, so
	// leave right here, the way the main loop's exit leaves for a launch: no Home_reset (it would queue worker
	// jobs for a menu never shown), no game switcher, no first frame, and above all no backgrounded
	// "gametimectl.elf stop_all", which could land after openRom's "start" and drop this game's play time.
	if (pendingLaunch()) {
		GFX_quit();
		_exit(0);
	}
	Home_reset(); // Continue and the pins for this menu show (nextui restarts after every game); the stats are
				  // requested when Home is first shown
	bootStamp("after menu init");
	GameSwitcher_init();
	int lastScreen = SCREEN_OFF;
	int currentScreen = CFG_getDefaultView();
	// ปุ่มพิเศษ (DESIGN §6.9b): the old F1/F2 tool settings become the keys' tap actions, once
	BosKeys_migrate(CFG_getFn1Tool(), CFG_getFn2Tool());

	if (GameSwitcher_shouldStartInSwitcher())
		currentScreen = SCREEN_GAMESWITCHER;

	// add a nice fade into the game switcher; back on a held frame, no fade in
	// from black either (the views fade in from SCREEN_OFF only)
	if (currentScreen == SCREEN_GAMESWITCHER || held_frame)
		lastScreen = SCREEN_GAME;

	// make sure we have no running games logged as active anymore (we might be
	// launching back into the UI here) — backgrounded: it finishes long before
	// a human can navigate to a game, and waiting on it held up the first frame
	system("gametimectl.elf stop_all &");

	GFX_setVsync(VSYNC_STRICT);

	PAD_reset();
	GFX_clearLayers(LAYER_ALL);
	GFX_clear(screen);

	IndicatorType show_setting = INDICATOR_NONE;

	folderbgbmp = NULL;

	blackBG = SDL_CreateRGBSurfaceWithFormat(
		0, screen->w, screen->h, screen->format->BitsPerPixel,
		screen->format->format);
	if (blackBG)
		SDL_FillRect(blackBG, NULL, SDL_MapRGBA(screen->format, 0, 0, 0, 255));

	while (!quit) {
		GFX_startFrame();
		unsigned long now = SDL_GetTicks();
		if (BootReveal_hold(screen)) { // the boot wall (show2) is up: Home waits under it, not presenting
			SDL_Delay(16);
			continue;
		}
		if (BootReveal_active())
			dirty = true; // the wall breaking over Home: every frame

		PAD_poll();
		GameSwitcher_setShown(currentScreen == SCREEN_GAMESWITCHER); // its input reads its layout (List or not)

		if (PAD_anyPressed())
			last_active_input = SDL_GetTicks();
		if (cpu_policy_started) // idle drop / wake / end of boot phase, before this frame renders
			applyCPUPolicy(CPUPolicy_update(&cpu_policy, now, PAD_anyPressed(), cpuBootDone));

		// External pak-launch request: a file naming a pak directory, written
		// by something outside nextui (the OSD Music widget asks for the Music
		// Player this way). Consumed here so the pak goes through the same
		// in-place launch as the F1/F2 shortcuts and nextui exits cleanly
		// instead of being killed around a hand-written /tmp/next.
		if (exists(OPEN_PAK_REQUEST_PATH)) {
			char pak_path[MAX_PATH] = {0};
			FILE* request = fopen(OPEN_PAK_REQUEST_PATH, "r");
			if (request) {
				if (!fgets(pak_path, sizeof(pak_path), request))
					pak_path[0] = '\0';
				fclose(request);
			}
			unlink(OPEN_PAK_REQUEST_PATH);
			pak_path[strcspn(pak_path, "\r\n")] = '\0';
			char launch_path[MAX_PATH];
			if (pak_path[0] == '/' && snprintf(launch_path, sizeof(launch_path), "%s/launch.sh", pak_path) < (int)sizeof(launch_path) && exists(launch_path))
				openPakInPlace(pak_path);
		}

		// ปุ่มพิเศษ: an action other than สลับเกม waiting while the switcher shows runs from the list
		if (currentScreen == SCREEN_GAMESWITCHER && access(BOS_ACTION_PATH, F_OK) == 0) {
			char bos_v[BOS_KEY_VAL];
			BosKeys_readFile(BOS_ACTION_PATH, bos_v, sizeof(bos_v));
			if (strcmp(bos_v, "sys:switcher")) {
				currentScreen = SCREEN_GAMELIST;
				dirty = true;
			} else
				unlink(BOS_ACTION_PATH);
		}
		if (currentScreen == SCREEN_GAMESWITCHER && access(BOS_PICK_PATH, F_OK) == 0) {
			currentScreen = SCREEN_GAMELIST;
			dirty = true;
		}

		// Handle context menu input (consumes input when open)
		if (ContextMenu_isOpen()) {
			// Keep long-press state machine ticking so it doesn't fire on stale state after close
			PAD_longPressedMenu(now);
			PAD_tappedMenu(now);

			ContextMenuResult cmr = ContextMenu_handleInput();
			if (cmr.action == CONTEXTMENU_SELECTED) {
				GameList_runContextAction(cmr.id); // may run a blocking modal
				dirty = true;
			} else if (cmr.action != CONTEXTMENU_NONE) {
				GameList_contextMenuClosed(); // drop Home's entry copy
				dirty = true;				  // redraw underlying screen after close
			} else if (PAD_anyJustPressed() || PAD_justRepeated(BTN_UP) ||
					   PAD_justRepeated(BTN_DOWN)) {
				// Redraw overlay only when navigating (selection changed).
				// ContextMenu_handleInput moves cm_selected via PAD_navigateMenu,
				// which fires on PAD_justRepeated — a held direction changed the
				// selection with no redraw until the next unrelated dirty event.
				dirty = true;
			}
		}

		// the menu's close guard (ContextMenu_isOpen stays true a few frames after it closed) ran out: one more frame, so
		// what a List leaves off under the menu (its info band: renderInfoBand) comes back
		{
			static bool cm_was_open = false;
			bool cm_now = ContextMenu_isOpen();
			if (cm_was_open && !cm_now)
				dirty = true;
			cm_was_open = cm_now;
		}

		PWR_update(&dirty, &show_setting, NULL, NULL);

		if (UI_statusBarChanged())
			dirty = true;

		// Check if a thumbnail finished loading asynchronously
		if (thumbCheckAsyncLoaded())
			dirty = true;
		// Game info (play time, achievements) finished on its worker
		if (GameInfo_checkAsyncLoaded())
			dirty = true;
		// A collection's game count finished on its worker
		if (CollCount_checkAsyncLoaded())
			dirty = true;
		// Home: a picture finished loading, or the stats card's numbers arrived
		if (HomeArt_checkAsyncLoaded())
			dirty = true;
		if (HomeStats_checkAsyncLoaded())
			dirty = true;

		int gsanimdir = ANIM_NONE;

		if (currentScreen == SCREEN_GAMESWITCHER) {
			GameSwitcherResult gsr = GameSwitcher_handleInput(now);
			if (gsr.dirty)
				dirty = true;
			if (gsr.folderbgchanged)
				requestBackgroundReupload();
			if (gsr.startgame)
				startgame = true;
			if (gsr.screen != SCREEN_GAMESWITCHER) {
				currentScreen = gsr.screen;
				if (currentScreen == SCREEN_GAMELIST) {
					animationdirection = SLIDE_DOWN;
					// the switcher's readyResume clobbered the shared resume
					// state; recompute it for the list's own selection so the
					// hint bar doesn't show a stale RESUME
					readyResume(top->selected >= 0 && top->selected < top->entries->count
									? top->entries->items[top->selected]
									: NULL);
				}
			}
			gsanimdir = gsr.gsanimdir;
		} else if (!ContextMenu_isOpen()) {
			GameListResult glr =
				GameList_handleInput(now, currentScreen, show_setting, &dirty);
			currentScreen = glr.screen;
			if (glr.animdir != ANIM_NONE)
				animationdirection = glr.animdir;
			if (glr.folderbgchanged)
				requestBackgroundReupload();
		}

		// TG5050: search keyboard may have triggered display recovery (new screen surface)
		{
			SDL_Surface* ns = DisplayHelper_getReinitScreen();
			if (ns) {
				screen = ns;
				dirty = true;
			}
		}

		GameSwitcher_setShown(currentScreen == SCREEN_GAMESWITCHER);
		int drawScreen = currentScreen;

		// Keep redrawing while a page moves or a picture loads. Settled, nothing redraws.
		if (drawScreen == SCREEN_GAMELIST && !ContextMenu_isOpen() &&
			(HomeBos_active() ? HomeBos_animating() : BosGames_active() && BosGames_animating()))
			dirty = true;
		if (drawScreen == SCREEN_GAMESWITCHER && BosSwitcher_animating())
			dirty = true; // สลับเกม: the cover row slides, a picture loads

		if (BOS_motionBusy())
			dirty = true;
		int bos_page = 0; // which of Brick OS's pages this frame is
		if (!startgame) {
			if (ContextMenu_isOpen())
				bos_page = bos_last_page; // a sheet over the page: the same page
			else if (drawScreen == SCREEN_GAMESWITCHER)
				bos_page = 20;
			else if (HomeBos_active())
				bos_page = HomeBos_page();
			else if (BosGames_active())
				bos_page = BosGames_page();
		}
		// a page change under way: its two pictures are moved, the page itself is not drawn again until it lands.
		// Any press ends it at once.
		bool trans_only = BOS_transMoving();
		if (trans_only && (PAD_anyJustPressed() || startgame || quit)) {
			BOS_transCancel();
			trans_only = false;
			dirty = true;
		}
		if (bos_launched_out)
			dirty = trans_only = false; // the launch went to black: it stays black

		if (trans_only) {
			if (!BOS_transFrameOnly(screen))
				dirty = true;
			GFX_flip(screen);
		} else if (dirty) {
			static bool bos_arrived = false;
			bool bos_held = false;
			if (bos_page && bos_last_page && bos_page != bos_last_page && animationdirection == ANIM_NONE)
				BOS_transBegin(screen,
							   bos_page == 20 || bos_last_page == 20 ? BOS_TR_FADE
							   : bos_page > bos_last_page			 ? BOS_TR_PUSH
																	 : BOS_TR_POP,
							   NULL);
			else if (!bos_arrived && bos_page && bos_page != 20 && !held_frame)
				// the first page fades up from black; back from what Home opened, that shrinks into its tile (§5.7)
				BOS_transBegin(screen,
							   HomeBos_active() && MenuTabs_savedHomeLaunch() && !BootReveal_active() ? BOS_TR_SHRINK
																									: BOS_TR_ARRIVE,
							   NULL);
			bos_arrived = true;
			bos_last_page = bos_page;
			bos_zoom_ok = bos_page && bos_page != 20 && !ContextMenu_isOpen();
			SDL_Surface* tmpOldScreen = NULL;
			bool frame_animated = animationdirection != ANIM_NONE;
			if (animationdirection != ANIM_NONE) {
				tmpOldScreen = GFX_captureRendererToSurface();
				if (tmpOldScreen)
					SDL_SetSurfaceBlendMode(tmpOldScreen, SDL_BLENDMODE_BLEND);
			}
			PLAT_spritesClear(); // after the capture above: the outgoing frame keeps its sprites

			if (lastScreen == SCREEN_GAME || lastScreen == SCREEN_OFF) {
				GFX_clearLayers(LAYER_ALL);
				if (blackBG)
					GFX_drawOnLayer(blackBG, 0, 0, screen->w, screen->h, 1.0f, 0,
									LAYER_BACKGROUND);
			} else {
				GFX_clearLayers(LAYER_TRANSITION);
				if (lastScreen != SCREEN_GAMELIST)
					GFX_clearLayers(LAYER_THUMBNAIL);
				GFX_clearLayers(LAYER_SCROLLTEXT);
				GFX_clearLayers(LAYER_OVERLAY);
			}
			// Brick OS pages fill the whole screen themselves
			bool bos_fills = drawScreen == SCREEN_GAMELIST && !startgame && (HomeBos_active() || BosGames_active());
			if (!bos_fills)
				GFX_clear(screen);
			BOS_sfxFlush(); // the press's sound before the frame is drawn, not after

			// Home, เกม and สลับเกม draw their own status bar; anything else (a launch's last frame) gets the plain one
			int ow = 0;
			if (!(drawScreen == SCREEN_GAMELIST && bos_fills) && drawScreen != SCREEN_GAMESWITCHER)
				ow = UI_renderMenuBar(screen, NULL);

			// capture menu bar for fixed overlay during animation
			SDL_Surface* menuBarSurface = NULL;
			if (animationdirection != ANIM_NONE)
				menuBarSurface = UI_captureMenuBar(screen);

			if (startgame) {
				// a resume leaves the last frame for minarch's screenshot to replace: a
				// black hidden flip here is what the display shows once nextui exits
				if (!Launcher_isResumeLaunch()) {
					GFX_clearLayers(LAYER_ALL);
					GFX_clear(screen);
					GFX_flipHidden();
				}
			} else if (drawScreen == SCREEN_GAMESWITCHER) {
				GameSwitcher_render(lastScreen, blackBG, gsanimdir, ow);
				lastScreen = SCREEN_GAMESWITCHER;
			} else {
				GameList_render(screen, lastScreen, show_setting, blackBG);
				lastScreen = SCREEN_GAMELIST;
			}

			if (animationdirection != ANIM_NONE) {
				if (CFG_getMenuTransitions()) {
					if (lastScreen != SCREEN_GAMESWITCHER) {
						if (blackBG)
							GFX_drawOnLayer(blackBG, 0, 0, screen->w, screen->h, 1.0f, 0,
											LAYER_BACKGROUND);
						requestBackgroundReupload();
					}
					GFX_clearLayers(LAYER_TRANSITION);
					GFX_clearLayers(LAYER_THUMBNAIL);
					if (menuBarSurface)
						GFX_drawOnLayer(menuBarSurface, 0, 0, screen->w,
										menuBarSurface->h, 1.0f, 0, LAYER_OVERLAY);
					GFX_flipHidden();
					SDL_Surface* tmpNewScreen = GFX_captureRendererToSurface();
					if (tmpNewScreen) {
						SDL_SetSurfaceBlendMode(tmpNewScreen, SDL_BLENDMODE_BLEND);
						GFX_clearLayers(LAYER_THUMBNAIL);
						// The captured page already holds the list's info lines (LAYER_OVERLAY); keep
						// only the fixed menu bar on that layer while the pages slide.
						GFX_clearLayers(LAYER_OVERLAY);
						if (menuBarSurface)
							GFX_drawOnLayer(menuBarSurface, 0, 0, screen->w,
											menuBarSurface->h, 1.0f, 0, LAYER_OVERLAY);
						if (animationdirection == SLIDE_LEFT)
							GFX_animateSlidePages(
								tmpOldScreen, 0, 0, 0 - FIXED_WIDTH, 0,
								tmpNewScreen, FIXED_WIDTH, 0, 0, 0,
								FIXED_WIDTH, FIXED_HEIGHT, 250, LAYER_THUMBNAIL);
						if (animationdirection == SLIDE_RIGHT)
							GFX_animateSlidePages(
								tmpOldScreen, 0, 0, FIXED_WIDTH, 0,
								tmpNewScreen, 0 - FIXED_WIDTH, 0, 0, 0,
								FIXED_WIDTH, FIXED_HEIGHT, 250, LAYER_THUMBNAIL);
						if (animationdirection == SLIDE_DOWN ||
							animationdirection == SLIDE_UP) {
							// Vertical (game switcher) transitions must hold the
							// top menu bar fixed, matching the horizontal folder
							// slides. Horizontal works because each sliding page's
							// own menu bar never leaves the top strip the fixed
							// LAYER_OVERLAY bar covers; a vertical slide would drag
							// those bars down through the content region where the
							// overlay no longer masks them. So slide only the
							// region *below* the bar and let the fixed overlay own
							// the top strip.
							int bar_h = SCALE1(BUTTON_SIZE) +
										SCALE1(BUTTON_MARGIN * 2);
							SDL_Surface* oldContent =
								cropBelowMenuBar(tmpOldScreen, bar_h);
							SDL_Surface* newContent =
								cropBelowMenuBar(tmpNewScreen, bar_h);
							if (oldContent && newContent) {
								int cw = newContent->w;
								int ch = newContent->h;
								if (animationdirection == SLIDE_UP)
									GFX_animateSlidePages(
										oldContent, 0, bar_h, 0, bar_h - ch,
										newContent, 0, bar_h + ch, 0, bar_h,
										cw, ch, 250, LAYER_THUMBNAIL);
								else
									GFX_animateSlidePages(
										oldContent, 0, bar_h, 0, bar_h + ch,
										newContent, 0, bar_h - ch, 0, bar_h,
										cw, ch, 250, LAYER_THUMBNAIL);
							}
							if (oldContent)
								SDL_FreeSurface(oldContent);
							if (newContent)
								SDL_FreeSurface(newContent);
						}
						GFX_clearLayers(LAYER_THUMBNAIL);
						GFX_clearLayers(LAYER_OVERLAY);
						SDL_FreeSurface(tmpNewScreen);
					}
				}
				// animation done
				animationdirection = ANIM_NONE;
			}
			if (menuBarSurface)
				SDL_FreeSurface(menuBarSurface);

			if (lastScreen == SCREEN_GAMELIST) {
				updateBackgroundLayer(blackBG);

				GFX_clearLayers(LAYER_TRANSITION);
				GFX_clearLayers(LAYER_SCROLLTEXT);
			}
			if (ContextMenu_isOpen()) {
				GFX_clearLayers(LAYER_SCROLLTEXT);
				ContextMenu_render(screen);
			}
			if (!startgame) {								  // dont flip if game gonna start
				if (ContextMenu_isOpen() || BOS_transActive() || frame_animated || !bos_fills)
					BOS_partialCancel();
				bos_held = HomeBos_pending() && BOS_transHold(screen, 150);
				BOS_transTarget(HomeBos_active() ? HomeBos_launchRect() : NULL);
				if (!bos_held)
					BOS_transFrame(screen);
				GFX_flip(screen);
				static bool first_frame_stamped = false;
				if (!first_frame_stamped) {
					first_frame_stamped = true;
					bootStamp("first frame");
					// An install / update screen (boot.sh's show2, no boot wall) stays over everything until now: close
					// it and draw once more, so Home replaces its last frame. Lost with the boot wall (c551c521): after
					// 0.9.7's update "Updating Brick OS" stayed over Home until a press opened something.
					if (!BootReveal_active()) {
						system("killall -9 show2.elf > /dev/null 2>&1");
						dirty = true;
					}

					if (held_frame) { // the screen nextui drew is up: the held picture is done
						PLAT_setClearImage(NULL);
						SDL_FreeSurface(held_frame);
						held_frame = NULL;
					}
					if (!cpu_policy_started)
						startCPUPolicy(cpuBootDone());
				}
			}

			if (tmpOldScreen)
				SDL_FreeSurface(tmpOldScreen);

			if (BOS_transActive() && !BOS_transMoving() && !bos_held)
				BOS_transCancel(); // this frame was never shown (a game starting): no move to make
			dirty = false;
		} else if (backgroundLayerPending()) {
			updateBackgroundLayer(blackBG);
			if (getNeedDraw()) { // flush layer changes to the screen
				PLAT_GPU_Flip();
				setNeedDraw(0);
			}
			dirty = false;
		} else {
			// want to draw only if needed. getNeedDraw() is an SDL atomic, so it
			// needs no locking — holding the loader queue mutexes here (across the
			// idle SDL_Delay below) only blocked the worker threads from dequeuing
			// pending thumbnail/background loads for up to IDLE_FRAME_MS. A video cover's new frame is only its
			// sprite's picture: the screen shown again as it is.
			bool video_frame = drawScreen == SCREEN_GAMELIST && !ContextMenu_isOpen() && HomeBos_videoTick();
			if (video_frame || getNeedDraw()) {
				PLAT_GPU_Flip();
				setNeedDraw(0);
			} else {
				unsigned long elapsed = SDL_GetTicks() - now;
				int frame_target =
					(!HomeBos_videoPlaying() && SDL_GetTicks() - last_active_input > IDLE_TIMEOUT_MS)
						? IDLE_FRAME_MS
						: 16;
				if (elapsed < frame_target)
					SDL_Delay(frame_target - elapsed);
			}
		}

		// animation does not carry over between loops, this should only ever be set
		// by input handling and directly consumed by the following render pass
		assert(animationdirection == ANIM_NONE);

		// handle HDMI change
		static int had_hdmi = -1;
		int has_hdmi = GetHDMI();
		if (had_hdmi == -1)
			had_hdmi = has_hdmi;
		if (has_hdmi != had_hdmi) {
			had_hdmi = has_hdmi;

			Entry* entry = top->selected >= 0 && top->selected < top->entries->count
							   ? top->entries->items[top->selected]
							   : NULL;
			LOG_info("restarting after HDMI change... (%s)\n",
					 entry ? entry->path : "no selection");
			if (entry)
				saveLast(entry->path);
			sleep(4);
			quit = true;
		}
	}

	// External launches replace this process, so the OS can reclaim its memory,
	// descriptors, and worker threads. The parent reads /tmp/next only after exit.
	if (startgame || exists("/tmp/next")) {
		BOS_sfxQuit(450); // the launch chime ends before the game takes the speaker
		// a resume: minarch puts the state's screenshot up over this frame,
		// so leaving it there skips a black flash between the two
		if (Launcher_isResumeLaunch()) {
			// DRM (tg5050): the screen goes black when the display is released, so a
			// child keeps this frame up instead; GFX_quit would take it down
			if (PLAT_holdDisplayOnExit())
				_exit(0);
			PLAT_keepScreenOnQuit();
		} else if (bos_app_scene)
			PLAT_keepScreenOnQuit();
		GFX_quit();
		unlink(BOS_LASTFRAME_PATH); // the launcher's own frame: an app that leaves none shrinks a black panel home
		_exit(0);
	}

	Menu_quit();
	BOS_sfxQuit(200);
	PWR_quit();
	PAD_quit();

	Home_quit();
	UIFont_quit(); // before GFX_quit: TTF fonts close while the TTF state is intact

	// Cleanup worker threads and their synchronization primitives
	GameInfo_quit();
	HomeStats_quit();
	HomeArt_quit();
	CollCount_quit(); // writes the count cache when it changed
	cleanupImageLoaderPool();

	GFX_quit(); // Cleanup video subsystem first to stop GPU threads

	// Now safe to free surfaces after GPU threads are stopped
	if (blackBG)
		SDL_FreeSurface(blackBG);
	if (folderbgbmp)
		SDL_FreeSurface(folderbgbmp);
	if (thumbbmp)
		SDL_FreeSurface(thumbbmp);

	// Stop the rumble thread before QuitSettings() munmaps the libmsettings
	// shared memory it polls (GetRumble()), or its next poll segfaults.
	VIB_quit();
	QuitSettings();
}