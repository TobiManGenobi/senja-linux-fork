#!/bin/bash
# ui-snap.sh - render Senja shell UI states to PNG on a plain host (no display/Wayland).
#
# Uses sde's built-in SDE_SNAPSHOT headless mode (wm.c:2570): builds a small `sde`
# with the host gcc (no musl/Rust/Wayland needed for snapshot), fetches the pinned
# fonts, renders each state to a .ppm, converts to .png under OUT/.
#
# Usage:
#   build/ui-snap.sh                 # default grid: dock, apps, spotlight, dark, menu
#   build/ui-snap.sh name:demo:size  # one state, e.g. build/ui-snap.sh menu:sMpD:1920x1080
#   OUT=/tmp/out build/ui-snap.sh    # custom output dir (default: out/snap)
#
# DEMO flags (wm.c:2601): f files, e editor, m monitor, s settings, a about,
#   t terminal(+SDE_CMD), p spotlight, M menu bar, D dark, d dock hover.
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=${OUT:-$ROOT/out/snap}
BUILD=/tmp/ui-snap-build
FONTDIR=/tmp/ui-snap-fonts
SDE=$BUILD/sde
FONT_COMMIT=97b86ff6f36da243cc5de16185f9e82eebec2970

mkdir -p "$OUT" "$BUILD" "$FONTDIR"

# --- fonts (pinned in build/versions.sh:81-89); sde expects these exact names (font.c:17)
if [ ! -f "$FONTDIR/Inter-Regular.ttf" ]; then
    ( cd "$FONTDIR"
      base="https://raw.githubusercontent.com/google/fonts/$FONT_COMMIT"
      curl -fsSL "$base/ofl/inter/Inter%5Bopsz,wght%5D.ttf" -o Inter.ttf
      curl -fsSL "$base/ofl/jetbrainsmono/JetBrainsMono%5Bwght%5D.ttf" -o JetBrainsMono.ttf
      cp Inter.ttf Inter-Regular.ttf;       cp Inter.ttf Inter-SemiBold.ttf
      cp JetBrainsMono.ttf JetBrainsMono-Regular.ttf
      cp JetBrainsMono.ttf JetBrainsMono-Bold.ttf )
fi

# --- build a snapshot-capable sde with host gcc (no WL/Rust: headless skips wl_init)
if [ ! -x "$SDE" ]; then
    make -C "$ROOT/desktop" BUILD="$BUILD" CC=gcc RUST_MODULES= >/dev/null 2>&1
fi

# --- default spec list
[ $# -gt 0 ] || set -- desk:d:1280x800  spotlight:p:1280x800  dark:D:1280x800  menu:sMpD:1920x1080

for spec in "$@"; do
    IFS=: read -r name demo size <<< "$spec"
    SDE_FONTDIR="$FONTDIR" SDE_SNAPSHOT="$OUT/$name.ppm" \
        SDE_DEMO="$demo" SDE_SIZE="${size:-1280x800}" "$SDE" 2>/dev/null
    ffmpeg -y -loglevel error -i "$OUT/$name.ppm" "$OUT/$name.png"
    rm -f "$OUT/$name.ppm"
    echo "wrote $OUT/$name.png"
done