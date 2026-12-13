#!/bin/sh
# gen-fonts.sh - convert Ubuntu TTFs to LVGL font C arrays.
#
# Generates src/ui/fonts/lv_font_ubuntu_{r,m,l}_<size>.c, subset to ASCII
# plus a handful of symbols used by the installer UI. The generated files
# are checked into the tree so normal builds need no python/node.
#
# Requirements (build container only):
#   - lv_font_conv (https://github.com/lvgl/lv_font_conv), invoked via node
#   - source TTFs in assets/fonts/ (fonts-ubuntu package, UFL-1.0)
#
# Usage: scripts/gen-fonts.sh [lv_font_conv_dir]
#   lv_font_conv_dir defaults to /tmp/lvfont/lv_font_conv

set -eu

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CONV_DIR="${1:-/tmp/lvfont/lv_font_conv}"
OUT="$ROOT/src/ui/fonts"

if [ ! -f "$CONV_DIR/lv_font_conv.js" ]; then
    echo "error: lv_font_conv not found at $CONV_DIR" >&2
    echo "clone it: git clone https://github.com/lvgl/lv_font_conv.git $CONV_DIR" >&2
    exit 1
fi

mkdir -p "$OUT"

# ASCII printable + a few symbols used by the UI (middle dot, ellipsis,
# arrows, check/cross marks, degree, bullet).
RANGE='0x20-0x7E,0x00B7,0x2026,0x2022,0x2713,0x00B0,0x2013,0x2014'

# weight:source:size:output-name
gen() {
    weight="$1"; size="$2"
    echo "generating ubuntu-$weight ${size}px"
    node "$CONV_DIR/lv_font_conv.js" \
        --size "$size" \
        --bpp 4 \
        --no-compress \
        --format lvgl \
        --font "$ROOT/assets/fonts/Ubuntu-$weight.ttf" \
        -r "$RANGE" \
        --lv-include lvgl.h \
        --lv-font-name "lv_font_ubuntu_${weight}_${size}" \
        -o "$OUT/lv_font_ubuntu_${weight}_${size}.c"
}

# Regular: body text. Medium: headings/buttons. Light: large numbers.
for size in 12 14 16 20 24 32; do
    gen R "$size"
done
for size in 14 16 20 24 32; do
    gen M "$size"
done
for size in 32 48; do
    gen L "$size"
done

echo "done: $(ls "$OUT" | wc -l) font files in $OUT"