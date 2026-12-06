#!/usr/bin/env python3
"""Make video-cover clips (DESIGN 6.3c) from scraped videos, on the PC (needs ffmpeg on PATH).

  python3 make-video-previews.py [--fps 60] <console tag> <out folder> <video> [<video> ...]
  python3 make-video-previews.py SFC out "F:/128/snes/.../Chrono Trigger_screenscraper_video_arrm.mp4"

Each clip becomes <out>/<name>.mp4 (name = the video's file name up to "_screenscraper", or the whole name; rename
it to the rom's name before copying it to <rom folder>/.media/videos/). It is cut to 12 s from second 3, without
sound, at the console's own picture size and 30 fps (--fps 60: smoother, about 1.7 times the CPU on the Brick:
~47 % instead of ~28 % for SNES while it plays): small to store, cheap to decode, and sharp (the Brick doubles
each pixel, then scales).
"""
import os
import subprocess
import sys

# the console's picture (width, height); scraped videos are usually 640 x 480, a 2x+ blow-up of this
SIZE = {
    "FC": (256, 240), "NES": (256, 240), "FDS": (256, 240), "SFC": (256, 224), "SNES": (256, 224),
    "GB": (160, 144), "GBC": (160, 144), "GBA": (240, 160), "MD": (320, 224), "GG": (160, 144),
    "SMS": (256, 192), "PCE": (256, 224), "PS": (320, 240), "N64": (320, 240), "FBN": (320, 240),
    "NGP": (160, 152), "WS": (224, 144),
}


def main():
    args, fps = sys.argv[1:], 30
    if args[:1] == ["--fps"] and len(args) > 1:
        fps, args = int(args[1]), args[2:]
    if len(args) < 3 or args[0].upper() not in SIZE:
        sys.exit(__doc__ + "\nconsole tags: " + " ".join(SIZE))
    w, h = SIZE[args[0].upper()]
    out = args[1]
    os.makedirs(out, exist_ok=True)
    for src in args[2:]:
        name = os.path.splitext(os.path.basename(src))[0].split("_screenscraper")[0]
        dst = os.path.join(out, name + ".mp4")
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-ss", "3", "-t", "12", "-i", src, "-an",
                        "-vf", f"scale={w}:{h}:flags=area,fps={fps}", "-c:v", "libx264", "-profile:v", "main",
                        "-preset", "slow", "-crf", "20", "-pix_fmt", "yuv420p", "-movflags", "+faststart", dst],
                       check=True)
        print(f"{dst}  {os.path.getsize(dst) // 1024} KB")


if __name__ == "__main__":
    main()
