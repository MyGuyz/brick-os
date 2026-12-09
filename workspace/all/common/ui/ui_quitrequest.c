#include "ui_quitrequest.h"
#include "bos_ui.h"
#include "i18n.h"
#include "api.h"
#include "defines.h"

void UI_handleQuitRequest(SDL_Surface* screen, bool* quit, bool* dirty,
						  const char* title, const char* subtitle) {
	// MENU + SELECT requests quit — the same combo minarch uses to exit a game
	// (ma_input.c), reused here to exit an app / pak tool. Edge-triggered on the
	// moment the chord completes so it fires once (not once per held frame) and
	// beats keymon's 500 ms MENU long-press OSD toggle.
	if (!((PAD_isPressed(BTN_MENU) && PAD_justPressed(BTN_SELECT)) ||
		  (PAD_justPressed(BTN_MENU) && PAD_isPressed(BTN_SELECT))))
		return;

	PAD_reset();

	// the leave popup every app's B uses (DESIGN 5.7, backlog §7.4); it keeps auto-sleep and the power key working.
	// The box has the question only: `subtitle` ("Your settings are automatically saved") is not shown.
	(void)subtitle;
	if (BOS_askLeave(screen, I18N_text(title)))
		*quit = true;
	*dirty = true;
}
