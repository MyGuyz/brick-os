#!/bin/sh
# Cover art downloads in the background (DESIGN.md 6.7d). Settings › ภาพปก adds games to queue.txt and starts this;
# it goes on after Settings closes, during a game, after sleep (waits for WiFi) and after a restart
# (MinUI.pak/launch.sh starts it again while games are left). One game at a time: scraper.elf --fetch, at low priority.
#   queue.txt    added by Settings, "<rom>\t<out png>\t<console tag>" a line
#   work.txt     the batch in hand (queue.txt moved here), done up to line <pos>
#   results.txt  "<done|notfound|error>\t<the queue line>" a finished game; Settings reads it
#   stop         Settings' "stop all": forget what is left
cd "$(dirname "$0")"
D=/mnt/SDCARD/.userdata/shared/.art
Q=$D/queue.txt W=$D/work.txt P=$D/pos R=$D/results.txt S=$D/stop
ST=/tmp/artd_status
T=$(printf '\t')

exec 9>/tmp/artd.lock
flock -n 9 || exit 0 # one job at a time; Settings asks the same lock whether it runs

online() { [ "$(cat /sys/class/net/wlan0/operstate 2>/dev/null)" = up ]; }

toast() { # the ready-made picture (the overlay's font has no Thai), in the middle, where the screenshot toast is
	lang=$(cat /mnt/SDCARD/.userdata/shared/lang 2>/dev/null)
	[ "$lang" = en ] || lang=th
	pic=/usr/trimui/osd/hud/art_done_$lang.png
	[ -f "$pic" ] || return
	set -- $(hexdump -s 16 -n 8 -e '8/1 "%u "' "$pic") # PNG IHDR: width, height (big-endian)
	w=$(($1 << 24 | $2 << 16 | $3 << 8 | $4)) h=$(($5 << 24 | $6 << 16 | $7 << 8 | $8))
	mkdir -p /tmp/trimui_osd
	printf '{"type":"default","id":"com.brickos.artd","duration":3000,"size":0,"x":%d,"y":608,"w":%d,"h":%d,"message":" ","font":"","bg":"%s","icon":"","fontsize":24,"fontcolor":"FFFFFFFF"}\n' \
		$(((1024 - w) / 2)) $w $h "$pic" > /tmp/trimui_osd/osd_toast_msg
}

got=0
while :; do
	if [ -f "$S" ]; then
		rm -f "$Q" "$W" "$P" "$S"
		: > "$R"
		got=0
		break
	fi
	if [ ! -f "$W" ]; then
		[ -s "$Q" ] || break
		mv "$Q" "$W"
		echo 0 > "$P"
	fi
	n=$(cat "$P" 2>/dev/null)
	n=${n:-0}
	line=$(sed -n "$((n + 1))p" "$W")
	if [ -z "$line" ]; then
		rm -f "$W" "$P"
		continue
	fi
	if ! online; then
		sleep 10
		continue
	fi
	rom=${line%%$T*} rest=${line#*$T}
	out=${rest%%$T*} tag=${rest#*$T}
	rm -f "$ST"
	nice -n 19 ./scraper.elf --fetch "$rom" --out "$out" --system "$tag" --status "$ST" > /dev/null 2>&1
	case $(cat "$ST" 2>/dev/null) in
	done*) r=done ;;
	notfound*) r=notfound ;;
	*) r=error ;;
	esac
	if [ $r = error ] && ! online; then # WiFi went (sleep, out of range): the same game again once it's back
		continue
	fi
	printf '%s\t%s\n' $r "$line" >> "$R"
	echo $((n + 1)) > "$P"
	got=$((got + 1)) # games finished, found or not: the toast says the batch is done
done
[ $got -gt 0 ] && toast

# Settings adds a line, then asks the lock: let the lock go first, then look once more, so a game added while this
# was ending is never left waiting
flock -u 9
exec 9>&-
[ -s "$Q" ] && exec sh "$0"
exit 0
