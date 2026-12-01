#!/bin/sh
# emu-ra.sh - Brick OS or RetroArch for this game (DESIGN.md 7.11).
#
# Source (don't exec) from an emulator pak's launch.sh right before its
# minarch.elf line, with EMU_EXE / EMU_TAG / ROM set. Brick OS (minarch) is the
# default. RetroArch runs the game when:
#   - the in-game menu asked for a switch (/tmp/emu_switch: ra | bos, one launch), or
#   - the game's own choice says so ($SHARED_USERDATA_PATH/.emu/<TAG>/<rom file>: ra | bos), or
#   - the console's choice says so ($SHARED_USERDATA_PATH/.emu/<TAG>.txt: ra; Settings writes it),
# and RetroArch has a core for this pak (SYSTEM/retroarch/cores/<EMU_EXE>_libretro.so).
# Our own netplay (NETPLAY_ROLE set by netplay-prelaunch.sh) always stays in Brick OS.
# On RetroArch it exits the sourcing launch.sh when RetroArch quits.
RA_DIR="$SYSTEM_PATH/retroarch"
RA_CORE="$RA_DIR/cores/${EMU_EXE}_libretro.so"
EMU_CHOICE=""
if [ -f /tmp/emu_switch ]; then
	EMU_CHOICE=$(cat /tmp/emu_switch)
	rm -f /tmp/emu_switch
fi
if [ -z "$EMU_CHOICE" ] && [ -f "$SHARED_USERDATA_PATH/.emu/$EMU_TAG/$(basename "$ROM")" ]; then
	EMU_CHOICE=$(cat "$SHARED_USERDATA_PATH/.emu/$EMU_TAG/$(basename "$ROM")")
fi
if [ -z "$EMU_CHOICE" ]; then
	EMU_CHOICE=$(cat "$SHARED_USERDATA_PATH/.emu/$EMU_TAG.txt" 2>/dev/null)
fi
if [ "$EMU_CHOICE" = ra ] && [ -f "$RA_CORE" ] && [ -x "$RA_DIR/run.sh" ] && [ -z "${NETPLAY_ROLE:-}" ]; then
	"$RA_DIR/run.sh" "$RA_CORE" "$ROM"
	exit 0
fi
