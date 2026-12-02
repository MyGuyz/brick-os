#!/bin/bash
#
# Build RetroArch (official release + retroarch-patches/, netplay timing only, no protocol change) for tg5040. It ships in
# SYSTEM/tg5040/retroarch and runs a game when the player picks RetroArch for a
# console or a game, or plays online across devices (DESIGN.md 7.10, 7.11).
# Pinned to a stable tag so netplay matches the PC / phone release of the same
# version; it only changes with a Brick OS update.
#
# Runs INSIDE the toolchain container (make build-prebuilt PLATFORM=tg5040 PREBUILT=retroarch).
#
set -eo pipefail

if [ "$PLATFORM" != "tg5040" ]; then
    echo "retroarch is built for tg5040 only (got '${PLATFORM}')" >&2
    exit 1
fi

RA_REPO=https://github.com/libretro/RetroArch
RA_TAG=v1.22.2
RA_COMMIT=69a4f0ea1e8aaf442ae4858f2e7f2b31a1776576
# menu pictures and fonts (only the Ozone menu's and the shared font)
ASSETS_REPO=https://github.com/libretro/retroarch-assets
ASSETS_COMMIT=76cc6cf03507429c5a136cb50d83a14e05430fcd

PREBUILTS_DIR="$(cd "$(dirname "$0")" && pwd)"
WORK="$PREBUILTS_DIR/work/retroarch"
OUT="$PREBUILTS_DIR/output/$PLATFORM/SYSTEM/$PLATFORM/retroarch"
HOST=aarch64-nextui-linux-gnu
git config --global --add safe.directory '*'

if [ "$(git -C "$WORK" rev-parse HEAD 2>/dev/null)" != "$RA_COMMIT" ]; then
    rm -rf "$WORK"
    git clone -q --depth 1 --branch "$RA_TAG" "$RA_REPO" "$WORK"
    [ "$(git -C "$WORK" rev-parse HEAD)" = "$RA_COMMIT" ] || { echo "$RA_TAG is not $RA_COMMIT" >&2; exit 1; }
fi
cd "$WORK"
git checkout -q -- .
# Brick OS fixes, host side only: the protocol is untouched, so the PC / phone release still joins
for p in "$PREBUILTS_DIR/retroarch-patches"/*.patch; do [ -f "$p" ] && git apply "$p"; done
make clean > /dev/null 2>&1 || true

export PKG_CONF_PATH=pkg-config
export CC=$HOST-gcc CXX=$HOST-g++ AR=$HOST-ar
export CFLAGS="-O2 -mcpu=cortex-a53" CXXFLAGS="-O2 -mcpu=cortex-a53"
./configure --host=$HOST --prefix=/usr \
    --disable-x11 --disable-wayland --disable-qt --disable-vulkan --disable-kms --disable-ffmpeg \
    --disable-pulse --disable-oss --disable-jack --disable-v4l2 --disable-cdrom --disable-discord \
    --disable-materialui --disable-xmb \
    --enable-sdl2 --enable-opengles --enable-egl --enable-alsa --enable-networking --enable-zlib \
    --enable-ozone --enable-rgui > /tmp/ra-configure.log 2>&1 || { tail -30 /tmp/ra-configure.log; exit 1; }
make -j"$(nproc)" > /tmp/ra-make.log 2>&1 || { grep -E "error" /tmp/ra-make.log | head -20; exit 1; }

mkdir -p "$OUT"
$HOST-strip -o "$OUT/retroarch" retroarch
cp COPYING "$OUT/LICENSE-retroarch.txt"

AW="$PREBUILTS_DIR/work/retroarch-assets"
if [ "$(git -C "$AW" rev-parse HEAD 2>/dev/null)" != "$ASSETS_COMMIT" ] || [ ! -d "$AW/xmb/monochrome/png" ]; then
    rm -rf "$AW"
    git clone -q --filter=blob:none --no-checkout "$ASSETS_REPO" "$AW"
    git -C "$AW" sparse-checkout set ozone xmb/monochrome/png pkg
    git -C "$AW" checkout -q "$ASSETS_COMMIT"
fi
rm -rf "$OUT/assets" && mkdir -p "$OUT/assets"
# Only what the Ozone menu draws: its fonts, the dark theme and the menu icons. Ozone takes its icons from
# xmb/monochrome/png (file_path_special.c: ASSETS_OZONE_ICONS), not ozone/png/icons; a missing one is a black box.
# Not the ~600 system logos for playlists (Brick OS lists the games), the other
# themes or the Wii U / Chinese fonts: the SD card's large clusters make every
# small file cost 128 KB.
mkdir -p "$OUT/assets/ozone/png" "$OUT/assets/xmb/monochrome/png" "$OUT/assets/pkg"
cp "$AW/ozone/regular.ttf" "$AW/ozone/bold.ttf" "$OUT/assets/ozone/"
cp -R "$AW/ozone/png/dark" "$AW/ozone/png/sidebar" "$OUT/assets/ozone/png/"
cp "$AW/ozone/png/"*.png "$OUT/assets/ozone/png/"
find "$AW/xmb/monochrome/png" -maxdepth 1 -name '[a-z]*.png' -exec cp {} "$OUT/assets/xmb/monochrome/png/" \;
cp "$AW/pkg/fallback-font.ttf" "$OUT/assets/pkg/"
find "$OUT/assets" -type f | wc -l
cp "$AW/COPYING" "$OUT/assets/LICENSE-assets.txt" 2>/dev/null || true
du -sh "$OUT/assets"
ls -la "$OUT"
