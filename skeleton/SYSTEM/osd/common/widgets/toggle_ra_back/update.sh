#!/bin/sh
# lit while a game runs in RetroArch (run.sh writes /tmp/ra_running)
mkdir -p /tmp/trimui_osd/toggle_ra_back/
if [ -f /tmp/ra_running ]; then
    echo 1 > /tmp/trimui_osd/toggle_ra_back/status
else
    echo 0 > /tmp/trimui_osd/toggle_ra_back/status
fi
