#!/usr/bin/env python3
"""gen-cursor.py - regenerate assets/cursors/arrow_shadow.png (the mouse
pointer) with smooth antialiased edges and a tighter drop shadow.

The committed asset is a hand-pixellied 38x38 raster; its upper-right
diagonal edge shows visible stair-stepping. This script does MINIMAL
surgery on the approved asset:

  1. Split the asset into the ARROW layer (alpha >= 128: thin white outline
     + black fill, exactly as approved) and the old SHADOW (0 < alpha < 128).
  2. Smooth the arrow layer's edges: upscale 8x (BICUBIC) then Lanczos
     downscale -> the hard 1px stair-step edges become antialiased, while the
     white-outline / black-fill colours and the tip position are preserved.
  3. Rebuild a TIGHTER drop shadow from the smoothed arrow silhouette
     (smaller blur SIGMA + smaller offset than the original).

The tip stays at (7,6), so app.c's hot-spot translate (-7,-6) is unchanged.

Usage: scripts/gen-cursor.py [in.png] [out.png]
  in.png  default assets/cursors/arrow_shadow.png (silhouette + colours source)
  out.png default assets/cursors/arrow_shadow.png (overwrites in place)
After regenerating, run:
  python3 scripts/png2c.py assets/cursors/arrow_shadow.png \
      img_arrow_shadow src/ui/assets/arrow_shadow.c
"""
import sys
from PIL import Image, ImageFilter

W = H = 38          # canvas / display size (px)
SS = 8              # supersampling factor
SIGMA = 1.1         # drop-shadow blur radius (smaller = tighter)
SHADOW_DX, SHADOW_DY = 1, 2   # shadow offset (down-right; tighter than before)
TIP = (7, 6)        # arrow tip pixel = hot spot (app.c translate must match)


def render(in_path, out_path):
    src = Image.open(in_path).convert("RGBA")
    sp = src.load()
    n = W * SS

    # 1) arrow silhouette = alpha >= 128 (the approved thin white outline +
    #    black fill). We keep its exact shape; only the OUTER edge is smoothed.
    sil = Image.new("L", (W, H), 0)
    sil_px = sil.load()
    for y in range(H):
        for x in range(W):
            if sp[x, y][3] >= 128:
                sil_px[x, y] = 255

    # 2) build the arrow at SS resolution: smooth the silhouette (BICUBIC up),
    #    a crisp 1px white ring OUTSIDE it (dilate - fill), black fill inside.
    #    The internal white/black boundary is 1 display px = SS px wide here,
    #    so it stays crisp after the final downscale; only the outer edge
    #    (arrow-vs-transparent) gets antialiased by that downscale.
    sil_ss = sil.resize((n, n), Image.BICUBIC)
    dilated = sil_ss.filter(ImageFilter.MaxFilter(2 * SS + 1))      # +1px ring
    not_fill = sil_ss.point(lambda v: 0 if v > 128 else 255)        # 0 inside
    ring_ss = Image.composite(dilated, Image.new("L", (n, n), 0), not_fill)

    white = Image.new("RGBA", (n, n), (255, 255, 255, 255))
    black = Image.new("RGBA", (n, n), (0, 0, 0, 255))
    arrow_ss = Image.new("RGBA", (n, n), (0, 0, 0, 0))
    arrow_ss = Image.composite(white, arrow_ss, ring_ss)            # ring
    arrow_ss = Image.composite(black, arrow_ss, sil_ss)             # fill

    # 3) tighter drop shadow: silhouette offset down-right + Gaussian blur.
    shadow_big = Image.new("L", (n, n), 0)
    shadow_big.paste(sil_ss, (SHADOW_DX * SS, SHADOW_DY * SS))
    shadow_big = shadow_big.filter(ImageFilter.GaussianBlur(SIGMA * SS))
    sh_layer = Image.merge("RGBA",
                           (*Image.new("RGB", (n, n), (0, 0, 0)).split(),
                            shadow_big))

    # composite shadow (bottom) + arrow (top), then downscale once.
    img = Image.new("RGBA", (n, n), (0, 0, 0, 0))
    img = Image.alpha_composite(img, sh_layer)
    img = Image.alpha_composite(img, arrow_ss)
    img = img.resize((W, H), Image.LANCZOS)

    # 4) align the hot spot: app.c translates by (-TIP) so the arrow tip must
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
    in_p = sys.argv[1] if len(sys.argv) > 1 else base
    out_p = sys.argv[2] if len(sys.argv) > 2 else base
    render(in_p, out_p)