# Build instructions

Target build environment: Ubuntu 26.04 (the `core-installer` LXD
container). Everything is built from source against pinned, vendored
third-party code in `third_party/` (see `third_party/VERSIONS`).

## Build dependencies

```sh
apt install -y build-essential cmake git python3 python3-pil \
  libdrm-dev \
  librsvg2-bin \
  fonts-ubuntu yaru-theme-icon \
  grub-efi-amd64-bin shim-signed grub-efi-amd64-signed \
  dosfstools e2fsprogs gdisk \
  dracut
```

Notes:
- `python3-pil` (Pillow) is needed by the asset generators
  (`png2c.py`, `gen-cursor.py`).
- `shim-signed` + `grub-efi-amd64-signed` provide Ubuntu's pre-signed
  bootloader for the Secure Boot-capable stick (no custom signing, no
  MOK enrollment). `build-image.sh` checks for them and prints install
  hints if missing.
- `qemu-system-x86` + `ovmf` are only needed for the QEMU test harness
  (not for building the stick).
- `libgbm-dev`/`libglib2.0-dev` are no longer required (the app uses
  the DRM dumb-buffer backend only).

## Scripts

All scripts live in `scripts/` and are safe to re-run.

### `build.sh` — installer binary + appliance initrd

```sh
scripts/build.sh              # Debug build + dracut initrd
scripts/build.sh --release    # Release build
scripts/build.sh --no-initrd  # binary only (no dracut step)
```

Outputs `build/bin/core-installer` and `build/initrd.img` (dracut
appliance initrd with the binary as `/init`, PID 1). Set `CORE_KVER`
if the running kernel's module tree is not available (e.g. building in
a container for a different kernel). `CORE_INSTALLER_BIN` skips the
cmake build and packages a prebuilt binary.

### `build-image.sh` — bootable install stick

```sh
sudo scripts/build-image.sh --image /path/to/ubuntu-core.img[.xz]
```

`--image` is REQUIRED (the stick is useless without a source). Other
options: `--initrd PATH` (default `build/initrd.img`; passing it
explicitly skips the auto-build), `--kernel PATH`, `--size MIB`
(override the auto-sized total), `--out PATH`, `--no-build`.

By default it runs `build.sh` first so the stick always carries the
current installer. It assembles a GPT image: p1 ESP (FAT32, auto-sized
from the real kernel+initrd+shim+GRUB content) with Ubuntu's pre-signed
shim + signed GRUB (Secure Boot capable, config at the hardwired
`EFI/ubuntu/grub.cfg`), p2 data (EXT4, auto-sized from the image size
+ headroom) holding `/images/<core-image>`. Must run as root (loop
mounts); stale loops/mounts from crashed runs are cleaned up in a
pre-flight pass.

### Asset generators (checked-in outputs; rerun only when sources change)

- `gen-fonts.sh` — Ubuntu TTFs → `src/ui/fonts/lv_font_ubuntu_*.c`
  (ASCII subset).
- `gen-icons.sh` + `gen-icons-c.sh` — Yaru symbolic SVGs
  (`assets/icons/*.svg`) → PNGs → `src/ui/assets/icons.c/h`.
- `png2c.py` — single PNG → LVGL C array (used for the logo + cursor).
- `gen-cursor.py` — regenerates the mouse-pointer asset
  (`assets/cursors/arrow_shadow.png`) from its vector definition;
  follow with `png2c.py` to refresh `arrow_shadow.c`.

The Ubuntu logo tag is pre-rendered from `assets/ubuntu_logo.svg` at
exactly its display size (32x55) so LVGL draws it 1:1 (no runtime
resampling).

## Testing

The QEMU/nested-VM test harness lives outside the repo (in the test
VM's `/root/qemu-harness`). The app carries env-gated test hooks
(`CORE_*`, see docs/USAGE.md#test-hooks) that the harness drives.