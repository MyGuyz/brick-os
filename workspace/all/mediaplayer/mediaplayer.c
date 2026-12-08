#include "bos_ui.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdbool.h>
#include <signal.h>
#include <msettings.h>

#include "api.h"
#include "audio_manager.h"

#include "ui_icons.h"

#include "ffplay_engine.h"
#include "module_common.h"
#include "module_menu.h"
#include "ui_splash.h"
#include "ui_draw.h"
#include "module_player.h"
#include "module_iptv.h"
#include "display_helper.h"
#include "iptv.h"
#include "iptv_curated.h"

// Global quit flag (volatile sig_atomic_t: written from the signal handler)
static volatile sig_atomic_t quit = false;
static SDL_Surface* screen;

static void sigHandler(int sig) {
	switch (sig) {
	case SIGINT:
	case SIGTERM:
		quit = true;
		ModuleCommon_requestQuit(); // the module loops check it
		// Terminate a running ffplay child too — the main loop is blocked
		// waiting on it and it would otherwise be orphaned. Async-signal-safe.
		FfplayEngine_signalStop();
		break;
	default:
		break;
	}
}

int main(int argc, char* argv[]) {
	(void)argc;
	(void)argv;

	screen = GFX_init(MODE_MAIN);
	PWR_pinToCores(CPU_CORE_PERFORMANCE);
	// Show splash screen immediately while subsystems initialize
	UI_showSplashScreen(screen, "Video");

	InitSettings();

	// TG5050: warm up audio codec while muted to prevent amplifier pop on first playback.
	// After reboot the codec is powered off — mixer writes don't reach the analog output
	// until the codec powers on, so the first PCM open would pop without this.
	if (strcmp(PLATFORM, "tg5050") == 0 && !AudioMgr_isMusicAudioOpen()) {
		SetRawVolume(0);
		SDL_InitSubSystem(SDL_INIT_AUDIO);
		SDL_AudioSpec want = {0};
		want.freq = 44100;
		want.format = AUDIO_S16SYS;
		want.channels = 2;
		want.samples = 1024;
		SDL_AudioDeviceID dev = SDL_OpenAudioDevice(NULL, 0, &want, NULL, 0);
		if (dev > 0)
			SDL_CloseAudioDevice(dev);
		SDL_QuitSubSystem(SDL_INIT_AUDIO);
		SetVolume(GetVolume());
	}

	// Initialize audio manager (detect sink, configure mixer, start watcher)
	AudioMgr_init();

	PAD_init();
	PWR_init();
	// No WIFI_init at startup - WiFi enabled on demand
	Icons_init();

	signal(SIGINT, sigHandler);
	signal(SIGTERM, sigHandler);

	// Initialize common module (global input handling)
	ModuleCommon_init();

	// Initialize IPTV (loads playlists + cached channels)
	IPTV_init();
	IPTV_curated_init();

	// Main application loop
	while (!quit) {
		// Run main menu - returns selected item or MENU_QUIT
		int selection = MenuModule_run(screen);

		if (selection == MENU_QUIT) {
			quit = true;
			continue;
		}

		// Run the selected module: its page slides in (DESIGN 5.7); a ดูต่อ card goes straight to the video
		ModuleExitReason reason = MODULE_EXIT_TO_MENU;
		if (selection != MENU_PLAY_PATH)
			BOS_pageMove(screen, BOS_TR_PUSH);

		switch (selection) {
		case MENU_LOCAL:
			reason = PlayerModule_run(screen);
			break;
		case MENU_IPTV:
			reason = IPTVModule_run(screen);
			break;
		case MENU_PLAY_PATH: // a ดูต่อ card on the home
			reason = PlayerModule_playPath(screen, MenuModule_pickedPath());
			break;
		}

		// TG5050: modules may have triggered display recovery (new screen surface)
		{
			SDL_Surface* ns = DisplayHelper_getReinitScreen();
			if (ns)
				screen = ns;
		}

		// Re-enable autosleep when returning to main menu
		ModuleCommon_setAutosleepDisabled(false);

		if (reason == MODULE_EXIT_QUIT) {
			quit = true;
		} else
			BOS_pageMove(screen, BOS_TR_POP); // back to the home
	}

	IPTVModule_cleanup();
	IPTV_curated_cleanup();
	ModuleCommon_quit();
	Icons_quit();

	AudioMgr_quit();
	QuitSettings();
	PWR_quit();
	PAD_quit();
	GFX_quit();

	return EXIT_SUCCESS;
}
