#ifndef WIZARD_RA_H
#define WIZARD_RA_H
// เล่นกับเพื่อน with other devices (DESIGN.md 7.10): RetroArch rooms. See wizard_ra.c.
#include <stdbool.h>
#include "wizard.h"

// RetroArch can play this game online: the pak's core (--caps core=) is in SYSTEM/retroarch/cores
bool WizRA_available(const WizArgs* a);
// The wizard's first page and the room pages. 1: a room was chosen (/tmp/netplay_ra written, the wizard exits 0),
// 0 with *back_to_role: "with a Brick nearby" (the wizard's own pages), -1: the player left.
int WizRA_run(const WizArgs* a, bool* back_to_role);

#endif
