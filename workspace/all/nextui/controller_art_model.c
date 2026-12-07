// The Consoles tab's controller art: lookup and geometry. SDL-free, host-tested by
// common/tests/test_controller_art_model.c.

#include "controller_art_model.h"

#include <math.h>
#include <string.h>

#include "controller_art_table.h"
#include "menulogo.h"

// consoles drawn with another console's pad
static const struct {
	const char* id;
	const char* pad;
} reuse[] = {
	{"sgb", "sfc"},
	{"segacd", "md"},
	{"s32x", "md"},
	{"ngp", "ngpc"},
	{"c128", "c64"}, // the Competition Pro joystick
	{"plus4", "c64"},
	{"amiga", "c64"},
	{"fbn", "c64"}, // Arcade: the Competition Pro is an arcade stick
	{"dcx", "dc"},	// Dreamcast Lite
	// the computers and the keyboard-played systems: the VIC-20's keyboard (as nx-mobile)
	{"pet", "vic20"},
	{"cpc", "vic20"},
	{"msx", "vic20"},
	{"dos", "vic20"},
	{"prboom", "vic20"}, // Doom, a DOS game
	{"p8", "vic20"},	 // Pico-8, a fantasy computer
};

const PadTableRow* Pad_row(const char* id) {
	if (!id)
		return NULL;
	for (size_t i = 0; i < sizeof(pad_table) / sizeof(pad_table[0]); i++)
		if (strcmp(pad_table[i].id, id) == 0)
			return &pad_table[i];
	return NULL;
}

const char* Pad_idForFolder(const char* folder_name) {
	const char* id = MenuLogo_idForFolder(folder_name);
	if (!id)
		return NULL;
	for (size_t i = 0; i < sizeof(reuse) / sizeof(reuse[0]); i++)
		if (strcmp(reuse[i].id, id) == 0)
			id = reuse[i].pad;
	const PadTableRow* row = Pad_row(id);
	return row ? row->id : NULL;
}
