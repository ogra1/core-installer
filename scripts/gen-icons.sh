#!/bin/sh
# gen-icons.sh - render Yaru symbolic SVGs to PNGs for LVGL.
#
# Generates src/ui/assets/<name>_<size>.png from assets/icons/*.svg.
# Symbolic icons are monochrome; they get recolored at runtime via LVGL
# styles, so one asset per icon/size suffices. The PNGs are checked into
# the tree so normal builds need no rsvg.
#
# Requirements (build container only): rsvg-convert (librsvg2-bin).
#
# Usage: scripts/gen-icons.sh [sizes...]   (default: 16 24 32)

set -eu

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SRC="$ROOT/assets/icons"
OUT="$ROOT/src/ui/assets"

command -v rsvg-convert >/dev/null 2>&1 || { echo "error: rsvg-convert not found" >&2; exit 1; }

mkdir -p "$OUT"

SIZES="${*:-16 24 32}"

for svg in "$SRC"/*.svg; do
    name="$(basename "$svg" .svg)"
    for size in $SIZES; do
        rsvg-convert -w "$size" -h "$size" "$svg" -o "$OUT/${name}_${size}.png"
        echo "rendered ${name}_${size}.png"
    done
done

echo "done: $(ls "$OUT" | wc -l) PNGs in $OUT"