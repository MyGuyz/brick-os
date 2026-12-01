#!/bin/sh
# Run one game in RetroArch (DESIGN.md 7.11): run.sh <core.so> <rom> [more retroarch args]
# Called from an emulator pak's launch.sh with EMU_TAG set. Saves and states are
# Brick OS's own files (same folders and names as minarch's default .srm format),
# so a game can move between Brick OS and RetroArch and keep its progress.
RA_DIR=$(dirname "$0")
CORE="$1"
ROM="$2"
shift 2

CORE_NAME=$(basename "$CORE" .so)
CORE_NAME=${CORE_NAME%_libretro}
CFG_DIR="$USERDATA_PATH/retroarch"
if [ -z "${EMU_TAG:-}" ]; then # never "<shared>/-<core>": the saves would split from Brick OS's
	echo "run.sh: EMU_TAG is not set" >&2
	exit 1
fi
SAVES="$SDCARD_PATH/Saves/$EMU_TAG"
STATES="$SHARED_USERDATA_PATH/$EMU_TAG-$CORE_NAME"
mkdir -p "$CFG_DIR" "$SAVES" "$STATES" "$CFG_DIR/system"

# the player's own settings, made once; brick.cfg is laid over it each launch
[ -f "$CFG_DIR/retroarch.cfg" ] || cp "$RA_DIR/brick.cfg" "$CFG_DIR/retroarch.cfg"

# per-launch paths (quoted values, so names with spaces are fine)
PATHS=/tmp/ra-paths.cfg
cat > "$PATHS" <<EOF
savefile_directory = "$SAVES"
savestate_directory = "$STATES"
system_directory = "$SDCARD_PATH/Bios/$EMU_TAG"
libretro_directory = "$(dirname "$CORE")"
assets_directory = "$RA_DIR/assets"
core_options_path = "$CFG_DIR/retroarch-core-options.cfg"
screenshot_directory = "$SDCARD_PATH/Screenshots"
EOF
# the auto-resume state is shared with Brick OS (same folder and name): RetroArch writes it when the game
# closes, and reads it only when the game was switched over from Brick OS (RA_RESUME=1, set by emu-ra.sh)
echo 'savestate_auto_save = "true"' >> "$PATHS"
# a picture of the moment beside each state (<state>.png): เล่นต่อ shows it (below)
echo 'savestate_thumbnail_enable = "true"' >> "$PATHS"
if [ "${RA_RESUME:-0}" = 1 ]; then
	echo 'savestate_auto_load = "true"' >> "$PATHS"
else
	echo 'savestate_auto_load = "false"' >> "$PATHS"
fi
# cores update with Brick OS only, unless the player turned that off (DESIGN 7.11)
if [ "$(cat "$USERDATA_PATH/ra_core_updates" 2>/dev/null)" != "1" ]; then
	echo 'menu_show_core_updater = "false"' >> "$PATHS"
fi

export HOME="$CFG_DIR"
# the pad as a game controller, Nintendo layout (A right, B bottom), as PPSSPP's
export SDL_GAMECONTROLLERCONFIG="030000005e0400008e02000014010000,TRIMUI Player1,a:b1,b:b0,back:b6,dpdown:h0.4,dpleft:h0.8,dpright:h0.2,dpup:h0.1,guide:b8,leftshoulder:b4,leftstick:b9,lefttrigger:a2,leftx:a0,lefty:a1,rightshoulder:b5,rightstick:b10,righttrigger:a5,rightx:a3,righty:a4,start:b7,x:b3,y:b2,platform:Linux,"
mkdir -p "$LOGS_PATH"
echo "$CORE|$ROM" > /tmp/ra_running
# the power button: sleepmon.elf (as PSP.pak), told to sleep the way Brick OS does (screen off, RetroArch paused,
# deep sleep after the Settings timeout) instead of going straight to deep sleep, which rebooted the Brick
cleanup() {
	killall sleepmon.elf 2>/dev/null
	rm -f /tmp/stay_awake /tmp/ra_running /tmp/sleepmon_freeze
}
trap cleanup EXIT INT TERM HUP QUIT
echo 1 > /tmp/stay_awake
echo retroarch > /tmp/sleepmon_freeze
sleepmon.elf &
touch /tmp/ra_start
"$RA_DIR/retroarch" -c "$CFG_DIR/retroarch.cfg" --appendconfig "$RA_DIR/brick.cfg|$PATHS" \
	-L "$CORE" "$ROM" "$@" > "$LOGS_PATH/retroarch.txt" 2>&1
STATUS=$?

# เล่นต่อ (Home, the switcher) shows <shared>/.minui/<TAG>/<rom file>.<slot>.bmp of the slot in <rom file>.txt, which
# minarch writes when it saves on quit. RetroArch saved <game>.state.auto as it closed: point เล่นต่อ at it (slot 9)
# with RetroArch's picture of that moment (PNG data: Home reads it whatever the name says).
BASE=$(basename "$ROM")
NAME=${BASE%.*}
THUMB="$STATES/$NAME.state.auto.png"
if [ -f "$THUMB" ] && [ "$THUMB" -nt /tmp/ra_start ]; then
	MINUI="$SHARED_USERDATA_PATH/.minui/$EMU_TAG"
	mkdir -p "$MINUI"
	mv -f "$THUMB" "$MINUI/$BASE.9.bmp"
	echo 9 > "$MINUI/$BASE.txt"
fi
rm -f /tmp/ra_start
exit $STATUS
