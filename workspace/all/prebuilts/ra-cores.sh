#!/bin/bash
#
# Cores for RetroArch (DESIGN.md 7.10, 7.11): the same commits as the libretro
# buildbot's stable/1.22.2 release, source unchanged, so the version string and
# the save states match a PC or phone running RetroArch 1.22.2 and netplay stays
# in sync. Brick OS's own cores (workspace/<platform>/cores) keep their patches
# (link cable, lockstep) and stay where they are.
# Each line: name | repo | commit (short, from the stable core's version string) |
#            build dir | make command | output .so
# Bump all of them together with RA_TAG in retroarch.sh.
#
# Runs INSIDE the toolchain container (make build-prebuilt PLATFORM=tg5040 PREBUILT=ra-cores).
#
set -eo pipefail

if [ "$PLATFORM" != "tg5040" ]; then
    echo "ra-cores are built for tg5040 only (got '${PLATFORM}')" >&2
    exit 1
fi

PREBUILTS_DIR="$(cd "$(dirname "$0")" && pwd)"
WORK="$PREBUILTS_DIR/work/ra-cores"
OUT="$PREBUILTS_DIR/output/$PLATFORM/SYSTEM/$PLATFORM/retroarch/cores"
git config --global --add safe.directory '*'
mkdir -p "$WORK" "$OUT"
H=aarch64-nextui-linux-gnu
# upstream makefiles know no tg5040 target: plain unix with the cross tools
P="platform=unix CC=$H-gcc CXX=$H-g++ AR=$H-ar"
# gpSP picks its dynarec from the platform name
PA="platform=arm64 CC=$H-gcc CXX=$H-g++ AR=$H-ar"

# pcsx_rearmed: DYNAREC=lightrec, the core's default and what the PC / phone releases run ("lightrec gpu=neon" in
# Steam RetroArch's log). Built with ari64 it emulated CPU timing differently, the two sides' states drifted and
# RetroArch re-sent the whole 4 MB state every few seconds: the stalls (Metal Slug X, 2026-12-02). Lightrec runs
# on 64-bit ARM but the core refuses it there unless ALLOW_LIGHTREC_ON_ARM is defined.
CORES='
fceumm|https://github.com/libretro/libretro-fceumm|5cd4a43|.|make -f Makefile.libretro '$P'|fceumm_libretro.so
snes9x|https://github.com/libretro/snes9x|5a40cd5|libretro|make '$P'|snes9x_libretro.so
gambatte|https://github.com/libretro/gambatte-libretro|6924c76|.|make -f Makefile.libretro '$P'|gambatte_libretro.so
gpsp|https://github.com/libretro/gpsp|74db5e5|.|make '"$PA"'|gpsp_libretro.so
mgba|https://github.com/libretro/mgba|c758314|.|make -f Makefile.libretro '$P'|mgba_libretro.so
genesis_plus_gx|https://github.com/libretro/Genesis-Plus-GX|46a5521|.|make -f Makefile.libretro '$P'|genesis_plus_gx_libretro.so
picodrive|https://github.com/libretro/picodrive|046e5ff|.|make -f Makefile.libretro '"$P"' ARCH=aarch64|picodrive_libretro.so
pcsx_rearmed|https://github.com/libretro/pcsx_rearmed|228c14e|.|env CFLAGS=-DALLOW_LIGHTREC_ON_ARM make -f Makefile.libretro '"$P"' ARCH=arm64 DYNAREC=lightrec|pcsx_rearmed_libretro.so
mednafen_pce_fast|https://github.com/libretro/beetle-pce-fast-libretro|7e9b257|.|make '$P'|mednafen_pce_fast_libretro.so
'

ONLY="${RA_CORES_ONLY:-}"
echo "$CORES" | while IFS='|' read -r name repo commit dir cmd so; do
    [ -n "$name" ] || continue
    [ -z "$ONLY" ] || [ "$ONLY" = "$name" ] || continue
    src="$WORK/$name"
    if [ ! -d "$src/.git" ]; then
        git clone -q --filter=blob:none "$repo" "$src"
    fi
    # 7-character hashes in the version string, as the buildbot's (netplay compares it)
    git -C "$src" config core.abbrev 7
    git -C "$src" checkout -q -f "$commit"
    git -C "$src" submodule update -q --init --recursive
    git -C "$src" clean -qfdx
    # our fixes on top of the release (ra-cores-patches/<core>/*.patch): emulation only, the version string stays
    for p in "$PREBUILTS_DIR/ra-cores-patches/$name"/*.patch; do
        [ -f "$p" ] && git -C "$src" apply "$p"
    done
    echo "== $name @ $commit"
    (cd "$src/$dir" && $cmd -j"$(nproc)" > "$WORK/$name.log" 2>&1) || { grep -E "error" "$WORK/$name.log" | head -10; exit 1; }
    $H-strip -o "$OUT/$so" "$src/$dir/$so"
done
ls -la "$OUT"
