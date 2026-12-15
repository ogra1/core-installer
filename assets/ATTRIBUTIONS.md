# Attributions & third-party licenses

core-installer itself is licensed under the **Apache License 2.0** (see
the `LICENSE` file at the repository root). It incorporates the
following third-party components, each under its own license:

## Vendored software (third_party/)

| Component | License | Copyright | Pinned at |
|---|---|---|---|
| [lv_port_linux](https://github.com/lvgl/lv_port_linux) | MIT | (c) 2019 Littlev Graphics Library | `a0c3027` (2026-12-08) |
| [LVGL](https://github.com/lvgl/lvgl) | MIT | (c) 2025 LVGL Kft | `e6a0df5` (lv_port_linux submodule pin) |

Both are vendored as pinned copies (see `third_party/VERSIONS`); the
MIT license texts are retained in the vendored trees
(`third_party/lv_port_linux/LICENSE`,
`third_party/lv_port_linux/lvgl/LICENCE.txt`). Reproduce the vendored
tree with `third_party/fetch-lv_port_linux.sh`.

The MIT license is compatible with Apache-2.0: it permits redistribution
and use under a different (including copyleft-free) license as long as
the MIT copyright and permission notice are retained — which the
vendored LICENSE files above do.

## Fonts (assets/fonts/)

| Component | License | Source |
|---|---|---|
| Ubuntu font family (Ubuntu-R/M/L.ttf) | Ubuntu Font Licence 1.0 (UFL-1.0) | `fonts-ubuntu` package (Ubuntu 26.04) |

The UFL-1.0 permits embedding and redistribution (including in system
fonts) provided the font is not modified in a way that removes the
notice; the generated LVGL font C files are subsets of the unmodified
typeface. Canonical license text:
https://font.ubuntu.com/ufl/ (also shipped in the `fonts-ubuntu`
package as `/usr/share/doc/fonts-ubuntu/copyright`).

## Icons (assets/icons/)

| Component | License | Source |
|---|---|---|
| Yaru symbolic icons (SVG) | GNU GPL-3.0 (with the Icon Theme License exception) / see package copyright | `yaru-theme-icon` package (Ubuntu 26.04), `/usr/share/icons/Yaru/scalable/` |

The Yaru icon theme is distributed under the GNU GPL-3.0 with a special
**Icon Theme License exception** (same model as the GNOME icon themes):
the icons themselves may be used under the terms described in the
theme's copyright file, and rendering them to PNG for use in an
application does not place the application under the GPL. The rendered
PNGs/SVGs in `assets/icons/` are unmodified copies of the symbolic
icons. Canonical text: `/usr/share/doc/yaru-theme-icon/copyright` in
the `yaru-theme-icon` package.

## Bootloader components (on the install stick, not in this repo)

The install stick produced by `scripts/build-image.sh` includes:

| Component | License | Source |
|---|---|---|
| Ubuntu shim (`shimx64.efi.signed`) | Redistributable per Canonical's shim packaging | `shim-signed` package |
| Signed GRUB (`grubx64.efi.signed`) | GPL-3.0 (GRUB), redistributed signed by Canonical | `grub-efi-amd64-signed` package |
| Ubuntu kernel (`vmlinuz`) | GPL-2.0 | `linux-image-generic` package |

These are unmodified, pre-signed binaries redistributed by Ubuntu; they
are placed on the ESP at build time and are **not** part of this
repository's source or its Apache-2.0 licensing.

## Ubuntu logo (assets/ubuntu_logo.svg)

The Ubuntu logo / "circles of friends" is a trademark of Canonical
Ltd. and is used here unmodified, solely to identify Ubuntu Core
images, in accordance with Canonical's trademark guidelines. It is not
licensed under the Apache-2.0 license of this repository.