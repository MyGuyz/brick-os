#!/bin/sh
# กลับไป Brick OS (DESIGN.md 7.11): the game running in RetroArch opens again in Brick OS from this moment.
# RetroArch is asked to quit (its network command), which writes <game>.state.auto as it closes; the one-shot
# /tmp/emu_switch makes emu-ra.sh start Brick OS from that state, and nextui opens the game straight away
# (/tmp/nextui_launch, as Launch Options does). Not in RetroArch: a toast says when it works.
STATUS_DIR=/tmp/trimui_osd/toggle_ra_back
mkdir -p $STATUS_DIR

toast() {
    fbw=$(cut -d, -f1 /sys/class/graphics/fb0/virtual_size 2>/dev/null)
    [ -n "$fbw" ] && [ "$fbw" -gt 0 ] 2>/dev/null || fbw=1024
    printf '{
    "type":"default",
    "id":"com.trimui.osd.msg.default",
    "duration":3000,
    "size":1,
    "x":'$(( (fbw - 400) / 2 ))',
    "y":608,
    "w":300,
    "h":80,
    "message":"%s",
    "font":"",
    "bg":"",
    "icon":"",
    "fontsize":24,
    "fontcolor":"FFFFFFFF"
}\n' "$1" > /tmp/trimui_osd/osd_toast_msg
}

if [ $# -eq 0 ]; then # the daemon asks for the state
    if [ -f /tmp/ra_running ]; then echo 1 > $STATUS_DIR/status; else echo 0 > $STATUS_DIR/status; fi
    exit 0
fi

if [ ! -f /tmp/ra_running ]; then
    echo 0 > $STATUS_DIR/status
    toast "For games running in RetroArch"
    exit 0
fi

ROM=$(cut -d'|' -f2- /tmp/ra_running)
echo bos > /tmp/emu_switch
printf '%s' "$ROM" > /tmp/nextui_launch
echo 0 > $STATUS_DIR/status
# RetroArch sends its own network command (busybox nc has no UDP); brick.cfg turns off "press quit twice"
export LD_LIBRARY_PATH=/mnt/SDCARD/.system/lib:/mnt/SDCARD/.system/shared/lib:/usr/trimui/lib:$LD_LIBRARY_PATH
cd /tmp && /mnt/SDCARD/.system/retroarch/retroarch --command QUIT > /dev/null 2>&1
