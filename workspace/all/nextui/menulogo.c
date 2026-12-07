// Console folder -> its logo: the user's <folder>/.media/logo.png, else the bundled res/menu/menu_logo_<id>.png.
// SDL-free, host-tested by common/tests/test_menulogo.c.

#include "menulogo.h"
#include "../common/folder_tag.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

static const struct {
	const char* tag;
	const char* id;
} tag_logos[] = {
	{"GB", "gb"},
	{"GBC", "gbc"},
	{"GBA", "gba"},
	{"MGBA", "gba"},
	{"SGB", "sgb"},
	{"FC", "fc"},
	{"FDS", "fds"},
	{"SFC", "sfc"},
	{"SUPA", "sfc"},
	{"N64", "n64"},
	{"NDS", "nds"},
	{"3DS", "3ds"},
	{"VB", "vb"},
	{"PKM", "pkm"},
	{"MD", "md"},
	{"SMS", "sms"},
	{"GG", "gg"},
	{"SG1000", "sg1000"},
	{"SEGACD", "segacd"},
	{"32X", "s32x"},
	{"DC", "dc"},
	{"DCX", "dcx"}, // Dreamcast Lite: the Dreamcast logo with a LITE badge
	{"PS", "ps"},
	{"PSX", "ps"}, // SwanStation, sharing the PlayStation logo
	{"PSP", "psp"},
	{"PCE", "pce"},
	{"NGP", "ngp"},
	{"NGPC", "ngpc"},
	{"WSC", "wsc"},
	{"LYNX", "lynx"},
	{"A2600", "a2600"},
	{"A5200", "a5200"},
	{"A7800", "a7800"},
	{"COLECO", "coleco"},
	{"P8", "p8"},
	{"PRBOOM", "prboom"},
	{"FBN", "fbn"},
	{"PORTS", "ports"},
	{"EXTRAS", "extras"},
	{"PUAE", "amiga"},
	{"CPC", "cpc"},
	{"C64", "c64"},
	{"C128", "c128"},
	{"PET", "pet"},
	{"PLUS4", "plus4"},
	{"VIC", "vic20"},
	{"MSX", "msx"},
	{"DOS", "dos"},
};

// GPGX serves several Sega systems from one tag: pick by the display name.
static const struct {
	const char* name_part;
	const char* id;
} gpgx_logos[] = {
	{"Genesis", "md"},
	{"Mega Drive", "md"},
	{"Master System", "sms"},
	{"Game Gear", "gg"},
	{"Sega CD", "segacd"},
	{"Mega-CD", "segacd"},
	{"SG-1000", "sg1000"},
};

const char* MenuLogo_idForFolder(const char* folder_name) {
	if (!folder_name)
		return NULL;
	char tag[16];
	if (!folderTag(folder_name, tag, sizeof(tag), 0))
		return NULL;

	if (strcasecmp(tag, "GPGX") == 0) {
		for (size_t i = 0; i < sizeof(gpgx_logos) / sizeof(gpgx_logos[0]); i++)
			if (strstr(folder_name, gpgx_logos[i].name_part))
				return gpgx_logos[i].id;
		return NULL;
	}
	for (size_t i = 0; i < sizeof(tag_logos) / sizeof(tag_logos[0]); i++)
		if (strcasecmp(tag, tag_logos[i].tag) == 0)
			return tag_logos[i].id;
	return NULL;
}

// Whether each console folder has its own logo, looked up once (an access() per folder) instead of every frame
#define USER_LOGO_SLOTS 64
static int user_logo_count = 0;

void MenuLogo_forget(void) {
	user_logo_count = 0;
}
