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
# Online play (DESIGN 7.10; RA_NETPLAY=host|client, set by netplay-prelaunch.sh) runs the PC / phone release
# core: its states can't load in Brick OS's core, so they stay in /tmp and never become the resume point; a
# client plays on a copy of its save (the host's game decides it), as our own netplay does
NP_DIR=/tmp/ra-netplay
if [ -n "${RA_NETPLAY:-}" ]; then
	rm -rf "$NP_DIR"
	mkdir -p "$NP_DIR/states"
	STATES="$NP_DIR/states"
	if [ "$RA_NETPLAY" = client ]; then
		mkdir -p "$NP_DIR/saves"
		REAL_SAVES="$SAVES"
		SAVES="$NP_DIR/saves"
	fi
fi
mkdir -p "$CFG_DIR" "$SAVES" "$STATES" "$CFG_DIR/system"

# the player's own settings, made once; brick.cfg is laid over it each launch
[ -f "$CFG_DIR/retroarch.cfg" ] || cp "$RA_DIR/brick.cfg" "$CFG_DIR/retroarch.cfg"

# Core options: the player's own file; online play has its own one (one file for all cores, global_core_options
# below), so the release cores' settings never mix with the player's and both sides start from the defaults.
OPTS_FILE="$CFG_DIR/retroarch-core-options.cfg"
[ -n "${RA_NETPLAY:-}" ] && OPTS_FILE="$CFG_DIR/retroarch-core-options-netplay.cfg"

# per-launch paths (quoted values, so names with spaces are fine). RetroArch keeps the FIRST value of a key that
# a file repeats (config_file.c): every key here once.
PATHS=/tmp/ra-paths.cfg
cat > "$PATHS" <<EOF
savefile_directory = "$SAVES"
savestate_directory = "$STATES"
system_directory = "$SDCARD_PATH/Bios/$EMU_TAG"
libretro_directory = "$(dirname "$CORE")"
assets_directory = "$RA_DIR/assets"
core_options_path = "$OPTS_FILE"
global_core_options = "$([ -n "${RA_NETPLAY:-}" ] && echo true || echo false)"
screenshot_directory = "$SDCARD_PATH/Screenshots"
EOF
# the auto-resume state is shared with Brick OS (same folder and name): RetroArch writes it when the game
# closes, and reads it only when the game was switched over from Brick OS (RA_RESUME=1, set by emu-ra.sh)
if [ -n "${RA_NETPLAY:-}" ]; then
	echo 'savestate_auto_save = "false"' >> "$PATHS"
else
	echo 'savestate_auto_save = "true"' >> "$PATHS"
fi
# a picture of the moment beside each state (<state>.png): เล่นต่อ shows it (below)
echo 'savestate_thumbnail_enable = "true"' >> "$PATHS"
if [ "${RA_RESUME:-0}" = 1 ]; then
	echo 'savestate_auto_load = "true"' >> "$PATHS"
else
	echo 'savestate_auto_load = "false"' >> "$PATHS"
fi
# ---- Brick OS's save / state formats (ตั้งค่า › ในเกม › รูปแบบเซฟ / รูปแบบบันทึกสถานะ) ----
# RetroArch names files <game>.srm, <game>.state.auto, <game>.state, <game>.state1..8. With Brick OS's default
# formats (Retroarch uncompressed) minarch uses those very names. With another format the files are copied to
# RetroArch's names before the game and back after it, so both emulators always use the same saves.
BASE=$(basename "$ROM")
NAME=${BASE%.*}
SETTINGS="$SHARED_USERDATA_PATH/minuisettings.txt"
SAVE_FMT=$(sed -n 's/^saveFormat=//p' "$SETTINGS" 2>/dev/null)
STATE_FMT=$(sed -n 's/^stateFormat=//p' "$SETTINGS" 2>/dev/null)
[ -n "$SAVE_FMT" ] || SAVE_FMT=3   # config.h SAVE_FORMAT_*: 0 Game.ext.sav, 1 .srm zipped, 2 Game.sav, 3 .srm
[ -n "$STATE_FMT" ] || STATE_FMT=4 # STATE_FORMAT_*: 0 .stN, 1 .state.N zipped, 2 .state.N, 3 .stateN zipped, 4 .stateN
[ "$SAVE_FMT" = 1 ] && echo 'savefile_compression = "true"' >> "$PATHS" || echo 'savefile_compression = "false"' >> "$PATHS"
case "$STATE_FMT" in
1 | 3) echo 'savestate_file_compression = "true"' >> "$PATHS" ;;
*) echo 'savestate_file_compression = "false"' >> "$PATHS" ;;
esac
# Brick OS's name for the save, or "" when it is RetroArch's own
case "$SAVE_FMT" in
0) BOS_SAVE="$SAVES/$BASE.sav" ;;
2) BOS_SAVE="$SAVES/$NAME.sav" ;;
*) BOS_SAVE="" ;;
esac
# slot n (0-8, auto) under RetroArch's name / Brick OS's name ("" = the same)
ra_state() { case "$1" in auto) echo "$STATES/$NAME.state.auto" ;; 0) echo "$STATES/$NAME.state" ;; *) echo "$STATES/$NAME.state$1" ;; esac; }
bos_state() {
	case "$STATE_FMT" in
	0) [ "$1" = auto ] && echo "$STATES/$BASE.st9" || echo "$STATES/$BASE.st$1" ;;
	1 | 2) [ "$1" = auto ] && echo "$STATES/$NAME.state.auto" || echo "$STATES/$NAME.state.$1" ;;
	*) echo "" ;;
	esac
}
SLOTS="0 1 2 3 4 5 6 7 8 auto"
# in: Brick OS's file -> RetroArch's name; a file already there under RetroArch's name is kept aside (.bos-keep)
swap_in() { # $1 Brick OS name, $2 RetroArch name
	[ -n "$1" ] && [ "$1" != "$2" ] || return 0
	[ -f "$2" ] && mv -f "$2" "$2.bos-keep"
	[ -f "$1" ] && cp -f "$1" "$2"
}
swap_out() { # back: RetroArch's file -> Brick OS's name, then the kept file returns
	[ -n "$1" ] && [ "$1" != "$2" ] || return 0
	[ -f "$2" ] && mv -f "$2" "$1"
	[ -f "$2.bos-keep" ] && mv -f "$2.bos-keep" "$2"
	return 0
}
if [ "${RA_NETPLAY:-}" = client ]; then # the copy: under RetroArch's name, from either name
	if [ -n "$BOS_SAVE" ] && [ -f "$BOS_SAVE" ]; then
		cp -f "$BOS_SAVE" "$SAVES/$NAME.srm"
	elif [ -f "$REAL_SAVES/$NAME.srm" ]; then
		cp -f "$REAL_SAVES/$NAME.srm" "$SAVES/$NAME.srm"
	fi
	BOS_SAVE=""
else
	swap_in "$BOS_SAVE" "$SAVES/$NAME.srm"
fi
[ -n "${RA_NETPLAY:-}" ] && SLOTS="" # its states live in /tmp: nothing to rename or picture
for n in $SLOTS; do swap_in "$(bos_state $n)" "$(ra_state $n)"; done
# the room (netplay-prelaunch.sh writes it from the wizard's pages)
[ -n "${RA_NETPLAY:-}" ] && [ -f /tmp/netplay_ra.cfg ] && cat /tmp/netplay_ra.cfg >> "$PATHS"
# Online play stalled every few seconds on PS1 (user, Metal Slug X, 2026-12-02). Two causes measured:
# - Wi-Fi power saving was on: pings to the PC jumped to 98 ms (12 ms at most with it off). Off for the session.
# - a late input makes RetroArch rewind and replay frames, heavy for PS1 (86 % of a core at 2.0 GHz): 1-2 frames
#   of input delay (16-33 ms) leaves far fewer replays.
# The session logs in full (/tmp/nx-logs/retroarch.txt) to show a desync if there is one.
NP_PSAVE=""
NP_V=""
if [ -n "${RA_NETPLAY:-}" ]; then
	NP_PSAVE=$(iw dev wlan0 get power_save 2>/dev/null | sed -n 's/.*: //p')
	iw dev wlan0 set power_save off 2>/dev/null
	if [ "$CORE_NAME" = pcsx_rearmed ]; then
		# PS1 (Metal Slug X, 2026-12-02): a rewind (a late input replayed) moved the PC release's timers a few
		# cycles, so the screens parted. Ours is fixed (ra-cores-patches/pcsx_rearmed); the PC's isn't, so it must
		# never rewind: 4-6 frames of input delay (67-100 ms; it's the PC player who feels it: each side's delay is the
		# time it has for the other side's input) get each input there before it's needed. Brick Wi-Fi,
		# power saving off: 3-14 ms, but ~5 % of pings 110 ms; a late Brick input showed on the PC as a menu cursor
		# moving twice and snapping back (user, 2026-12-02). That was mostly RetroArch itself (retroarch-patches):
		# a host never used its delay and let the PC run 15 frames ahead. A host hands its delay to who joins, so
		# hosting on the Brick covers both sides.
		# No sync check: the PS1 state carries the build and a save count, its CRC never matches the PC's,
		# and every check re-sent the 4 MB state (the stalls).
		echo 'netplay_input_latency_frames_min = "4"' >> "$PATHS"
		echo 'netplay_input_latency_frames_range = "2"' >> "$PATHS"
		echo 'netplay_check_frames = "0"' >> "$PATHS"
	else
		# 2, not 1: Ice Climber's menu showed a Brick press twice on the PC (user, 2026-12-02)
		echo 'netplay_input_latency_frames_min = "2"' >> "$PATHS"
		echo 'netplay_input_latency_frames_range = "2"' >> "$PATHS"
	fi
	# RetroArch saves the whole state every frame to be able to replay (PS1: ~4 MB) and a slow side makes the
	# other wait ("running fast" stall). Measured Metal Slug X hosting: ~75 % of a core, schedutil dipping to
	# 1.6 GHz between the heavy frames, 49-55 C (trips at 58 / 63): the clock stays at 1.8 GHz or more
	# (set below, once the launcher's 1.0 GHz cap is lifted: a floor above the cap is refused)
	NP_V="-v"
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
	# a special key's action (HOLD HOME, F1, F2) keymon left for the app: RetroArch has none of them, and a
	# leftover would fire in the next Brick OS game (gap 4)
	rm -f /tmp/stay_awake /tmp/ra_running /tmp/sleepmon_freeze /tmp/bos_action
}
trap cleanup EXIT INT TERM HUP QUIT
echo 1 > /tmp/stay_awake
# The launcher hands every pak a 1.0 GHz cap and the pak sets its own clock (MinUI.pak/launch.sh); minarch does,
# RetroArch doesn't: PS1 ran CPU-bound at 1.0 GHz and online play stalled (user, Metal Slug X). The whole range
# here (schedutil picks); the launcher puts the cap back after the game.
CPU=/sys/devices/system/cpu/cpu0/cpufreq
cat $CPU/cpuinfo_max_freq > $CPU/scaling_max_freq 2>/dev/null
if [ -n "${RA_NETPLAY:-}" ]; then # online play: the floor (see above)
	cat $CPU/scaling_min_freq > /tmp/ra-np-minfreq 2>/dev/null
	echo 1800000 > $CPU/scaling_min_freq 2>/dev/null
fi
echo retroarch > /tmp/sleepmon_freeze
sleepmon.elf &
touch /tmp/ra_start
"$RA_DIR/retroarch" -c "$CFG_DIR/retroarch.cfg" --appendconfig "$RA_DIR/brick.cfg|$PATHS" \
	-L "$CORE" "$ROM" $NP_V "$@" > "$LOGS_PATH/retroarch.txt" 2>&1 &
RA_PID=$!
# Powering off (the power key held, sleep past the timeout, the HOME panel's power off) or a flat battery
# (keymon's 2 % flag, which the app in front takes by removing it): RetroArch is asked to quit, which writes
# <game>.state.auto, as minarch saves before it powers off
(
	while kill -0 $RA_PID 2>/dev/null; do
		if [ -f /tmp/bos_battery_off ]; then
			rm -f /tmp/bos_battery_off
			touch /tmp/poweroff
		fi
		if [ -f /tmp/poweroff ]; then
			kill -TERM $RA_PID
			break
		fi
		sleep 1
	done
) &
WATCH=$!
wait $RA_PID
STATUS=$?
kill $WATCH 2>/dev/null

# Every state RetroArch saved this time gets its picture where Brick OS keeps them: <shared>/.minui/<TAG>/
# <rom file>.<slot>.bmp (slot 0-8; the auto state is 9), shown by เล่นต่อ, the switcher and บันทึก / โหลด; and
# <rom file>.txt names the last slot saved, as minarch writes it. RetroArch's pictures are PNG data: Brick OS reads
# them whatever the name says. The auto state is saved last, as the game closes.
MINUI="$SHARED_USERDATA_PATH/.minui/$EMU_TAG"
FRESH=0
for n in $SLOTS; do
	THUMB="$(ra_state $n).png"
	if [ -f "$THUMB" ] && [ "$THUMB" -nt /tmp/ra_start ]; then
		[ "$n" = auto ] && slot=9 || slot=$n
		mkdir -p "$MINUI"
		mv -f "$THUMB" "$MINUI/$BASE.$slot.bmp"
		echo $slot > "$MINUI/$BASE.txt"
		[ $slot = 9 ] && FRESH=1
	fi
	rm -f "$THUMB" # an older picture RetroArch left: Brick OS keeps its own
done
# then the files go back to Brick OS's names
swap_out "$BOS_SAVE" "$SAVES/$NAME.srm"
for n in $SLOTS; do swap_out "$(bos_state $n)" "$(ra_state $n)"; done
# powered off mid-game: the next start opens the game again (nextui's autoResume, as after minarch)
if [ -f /tmp/poweroff ] && [ $FRESH = 1 ]; then
	echo "${ROM#$SDCARD_PATH}" > "$SHARED_USERDATA_PATH/.minui/auto_resume.txt"
fi
rm -f /tmp/ra_start
[ -n "${RA_NETPLAY:-}" ] && rm -rf "$NP_DIR" /tmp/netplay_ra.cfg
[ "$NP_PSAVE" = on ] && iw dev wlan0 set power_save on 2>/dev/null # as it was
if [ -f /tmp/ra-np-minfreq ]; then
	cat /tmp/ra-np-minfreq > /sys/devices/system/cpu/cpu0/cpufreq/scaling_min_freq 2>/dev/null
	rm -f /tmp/ra-np-minfreq
fi
exit $STATUS
