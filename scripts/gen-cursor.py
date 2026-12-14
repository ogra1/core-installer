#!/usr/bin/env python3
"""gen-cursor.py - regenerate assets/cursors/arrow_shadow.png (the mouse
pointer): the Yaru default-cursor look, rendered crisply.

The pointer is defined here as a clean VECTOR polygon (slim classic arrow,
tip at pixel (7,6)) and rendered at 8x supersampling, then Lanczos-downscaled
ONCE to the 38x38 display size. LVGL therefore draws it 1:1 with smooth
antialiased edges - no runtime resampling, no stair-stepping (the old
hand-pixellied raster had a jagged upper-right diagonal edge).

Style (matches the user's desktop Yaru cursor, measured from a screenshot):
  - fill:    black
  - outline: thin white ring (~1px) OUTSIDE the fill
  - shadow:  subtle black drop shadow, offset down-right, Gaussian-blurred

The tip stays at (7,6), so app.c's hot-spot translate (-7,-6) is unchanged.

Usage: scripts/gen-cursor.py [out.png]
  default out: assets/cursors/arrow_shadow.png (overwrites in place)
After regenerating, run:
  python3 scripts/png2c.py assets/cursors/arrow_shadow.png \
      img_arrow_shadow src/ui/assets/arrow_shadow.c
"""
import sys
from PIL import Image, ImageDraw, ImageFilter

W = H = 38                      # canvas / display size (px)
SS = 8                          # supersampling factor
FILL = (0, 0, 0, 255)           # black fill
OUTLINE = (255, 255, 255, 255)  # white outline ring
SIGMA = 1.0                     # drop-shadow blur radius (smaller = tighter)
SHADOW_DX, SHADOW_DY = 1, 2     # shadow offset (down-right)
TIP = (7, 6)                    # arrow tip pixel = hot spot (app.c must match)

# Slim classic pointer outline, canvas coordinates (tip first, clockwise):
# narrow body, long right edge (the hypotenuse), small tail with a notch.
ARROW = [
    (7, 6),     # tip (hot spot)
    (7, 28),    # bottom of the left edge
    (12, 23),   # notch in
    (15, 30),   # tail bottom-left
    (18, 29),   # tail bottom-right
    (15, 22),   # notch out
    (21, 21),   # right point of the head
]


def render(out_path):
    n = W * SS

    # 1) silhouette drawn DIRECTLY at SS resolution (drawing at 1x and
    #    upscaling would fatten the body after smoothing).
    sil_ss = Image.new("L", (n, n), 0)
    ImageDraw.Draw(sil_ss).polygon([(x * SS, y * SS) for x, y in ARROW],
                                   fill=255)

    # 2) white outline ring = 1 display px dilation OUTSIDE the fill.
    dilated = sil_ss.filter(ImageFilter.MaxFilter(int(2.4 * SS) | 1))
    not_fill = sil_ss.point(lambda v: 0 if v > 128 else 255)
    ring_ss = Image.composite(dilated, Image.new("L", (n, n), 0), not_fill)

    # 3) subtle drop shadow: silhouette offset down-right + Gaussian blur.
    shadow = Image.new("L", (n, n), 0)
    shadow.paste(sil_ss, (SHADOW_DX * SS, SHADOW_DY * SS))
    shadow = shadow.filter(ImageFilter.GaussianBlur(SIGMA * SS))

    # 4) composite: shadow (bottom) -> white ring -> black fill (top).
    #    Downscale ONCE at the end: downscaling a full-res RGBA composite
    #    would ring (black/white checkerboard inside the arrow); the internal
    #    ring/fill boundary is SS px wide here, so it stays crisp.
    fill_c = Image.new("RGBA", (n, n), FILL)
    out_c = Image.new("RGBA", (n, n), OUTLINE)
    arrow_ss = Image.new("RGBA", (n, n), (0, 0, 0, 0))
    arrow_ss = Image.composite(out_c, arrow_ss, ring_ss)
    arrow_ss = Image.composite(fill_c, arrow_ss, sil_ss)

    sh_layer = Image.merge("RGBA",
                           (*Image.new("RGB", (n, n), (0, 0, 0)).split(),
                            shadow))
    img = Image.new("RGBA", (n, n), (0, 0, 0, 0))
    img = Image.alpha_composite(img, sh_layer)
    img = Image.alpha_composite(img, arrow_ss)
    img = img.resize((W, H), Image.LANCZOS)

    # 5) align the hot spot: app.c translates by (-TIP) so the arrow tip must
    #    be the first opaque pixel at exactly TIP. The ring dilation can push
    #    the first-opaque pixel 1px up-left of the fill tip; shift the whole
    #    image so the first opaque (alpha>=128) pixel lands exactly on TIP.
    px = img.load()
    first = None
    for y in range(H):
        for x in range(W):
            if px[x, y][3] >= 128:
                first = (x, y)
                break
        if first:
            break
    if first is not None and first != TIP:
        dx, dy = TIP[0] - first[0], TIP[1] - first[1]
        shifted = Image.new("RGBA", (W, H), (0, 0, 0, 0))
        shifted.paste(img, (dx, dy))
        img = shifted

    img.save(out_path)

    # sanity: report the tip (first alpha>=128 pixel scanning top-left).
    px = img.load()
    tip = None
    for y in range(H):
        for x in range(W):
            if px[x, y][3] >= 128:
                tip = (x, y)
                break
        if tip:
            break
    print("wrote", out_path, img.size, "tip:", tip, "(expected", TIP, ")")


if __name__ == "__main__":
    base = "/root/core-installer/assets/cursors/arrow_shadow.png"
    render(sys.argv[1] if len(sys.argv) > 1 else base)