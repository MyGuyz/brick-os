#!/bin/sh
# Brick OS YouTube: YTC (github.com/MyGuyz/ytc, Thai build). The app lives in this pak;
# everything it saves (settings, favorites, history, downloads) lives in .userdata so
# a system update keeps it.
cd "$(dirname "$0")/ytc"
DATA=/mnt/SDCARD/.userdata/shared/ytc
mkdir -p "$DATA/config"
rm -rf /mnt/SDCARD/.userdata/shared/youtube   # Brick OS 0.3-0.4's yt-dlp app and its 200 MB engine
cp -f config/clients.json "$DATA/config/clients.json"     # client fingerprints ship with the app
[ -f "$DATA/config/settings.json" ] || cp -f config/settings.json "$DATA/config/settings.json"

# YouTube speaks the OS language (Settings > language; Thai when unset, as the OS). YTC keeps its language as
# "lang": the place of that code in data/lang/languages.json (0 = en). Set on every start, so the OS wins.
OSLANG=$(cat /mnt/SDCARD/.userdata/shared/lang 2>/dev/null)
[ -n "$OSLANG" ] || OSLANG=th
LANGIDX=$(grep -o '"code": *"[a-z]*"' data/lang/languages.json | grep -n "\"$OSLANG\"" | cut -d: -f1)
if [ -n "$LANGIDX" ]; then
	LANGIDX=$((LANGIDX - 1))
	if grep -q '"lang": *[0-9]*' "$DATA/config/settings.json"; then
		sed -i "s/\"lang\": *[0-9]*/\"lang\": $LANGIDX/" "$DATA/config/settings.json"
	else
		sed -i "0,/{/s//{\n  \"lang\": $LANGIDX,/" "$DATA/config/settings.json"
	fi
fi
export YTC_CONFIG="$DATA/config/clients.json"
export YTC_MAXHEIGHT=480
export YTC_QUALITY_CEIL=720    # the A133P decodes in software: 1080p drops frames
export YTC_VIEW=4              # TV view: icon rail + rows of tiles
export HOME="$DATA"
export YTC_FONTS=/mnt/SDCARD/.system/res/font1.ttf:/mnt/SDCARD/.system/res/font1-world.ttf   # every other language
export SDL_NOMOUSE=1
export LD_LIBRARY_PATH="$PWD/libs.aarch64:$LD_LIBRARY_PATH"
[ -f /mnt/SDCARD/.system/shared/bin/nx_ca_bundle.sh ] && . /mnt/SDCARD/.system/shared/bin/nx_ca_bundle.sh

# Face buttons by label, as in the rest of the OS (Settings > System > Button layout).
# The Brick's pad reports as an Xbox 360 controller, which SDL maps by position
# (south = A), so on the Nintendo-labelled Brick A and B came out swapped.
NX_BUTTON_LAYOUT=nintendo
[ -f "$SYSTEM_PATH/bin/nx_button_layout.sh" ] && . "$SYSTEM_PATH/bin/nx_button_layout.sh"
if [ "$NX_BUTTON_LAYOUT" = xbox ]; then face="a:b0,b:b1,x:b2,y:b3"; else face="a:b1,b:b0,x:b3,y:b2"; fi
echo "030000005e0400008e02000014010000,Brick,$face,back:b6,start:b7,guide:b8,leftshoulder:b4,rightshoulder:b5,leftstick:b9,rightstick:b10,lefttrigger:a2,righttrigger:a5,leftx:a0,lefty:a1,rightx:a3,righty:a4,dpup:h0.1,dpdown:h0.4,dpleft:h0.8,dpright:h0.2,platform:Linux," > "$DATA/config/gamepad.txt"
export YTC_GAMEPADDB_LOCAL="$DATA/config/gamepad.txt"

# Power button: tap = sleep, or screen off with the sound still playing while a video
# plays (sleepmon reads YTC's media flag); hold = power off.
export YTC_MEDIA_FLAG=/tmp/bos_media_playing YTC_SCREEN_OFF_FLAG=/tmp/bos_screen_off
rm -f "$YTC_MEDIA_FLAG" "$YTC_SCREEN_OFF_FLAG"
sleepmon.elf &

# YouTube's sound in the background (DESIGN.md 7.5c): if it is playing, reopen its clip. The sound plays on while
# YouTube starts and finds the clip's stream; YouTube stops it the moment its own player starts, at the second the
# sound got to (2026-11-24, the user's ask: no long silence on the way in).
BG=/tmp/ytbg
unset YTC_RESUME_ID
if [ -f $BG/pid ] && kill -0 "$(cat $BG/pid)" 2>/dev/null; then
	YTC_RESUME_ID=$(sed -n 's/^id=//p' $BG/state 2>/dev/null)
	[ -n "$YTC_RESUME_ID" ] && export YTC_RESUME_ID
fi
rm -f $BG/req

./ytc.aarch64 > "${LOGS_PATH:-/tmp}/youtube.txt" 2>&1

# The clip was handed over (ฟังเบื้องหลัง, or leaving while it played): play its sound on, detached, after
# stopping the music service's own song so the two never play at once
if [ -f $BG/req ]; then
	if [ -f $BG/pid ] && kill -0 "$(cat $BG/pid)" 2>/dev/null; then   # never two: the old sound goes first
		echo stop > $BG/cmd
		i=0
		while [ -f $BG/pid ] && [ $i -lt 30 ]; do sleep 0.1; i=$((i + 1)); done
		[ -f $BG/pid ] && kill -9 "$(cat $BG/pid)" 2>/dev/null
		rm -f $BG/pid $BG/state
	fi
	musicplayerctl.elf stop > /dev/null 2>&1
	# the music service shows it to the status bar, the HOME panel and Music (it exits after 3 idle minutes)
	pidof musicplayerd.elf > /dev/null || musicplayerd.elf < /dev/null > /dev/null 2>&1 &
	./ytc.aarch64 --bg $BG/req > /tmp/ytbg.log 2>&1 &
	echo "YouTube keeps playing · HOME to control" > /tmp/bos_toast   # Home shows it once
fi

killall sleepmon.elf 2>/dev/null
rm -f "$YTC_MEDIA_FLAG" "$YTC_SCREEN_OFF_FLAG"
