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

## Third-party sources (vendored)

The LVGL UI stack is **vendored** (pinned copies checked into the tree,
not submodules) so the repo is self-contained. `third_party/VERSIONS`
records the exact pins:

| Component | Repo | Pinned commit |
|---|---|---|
| `lv_port_linux` | https://github.com/lvgl/lv_port_linux | `a0c3027` (2026-12-08) |
| `lvgl` | https://github.com/lvgl/lvgl | `e6a0df5` (the lv_port_linux submodule pin, master post-9.6.0) |

Both are MIT-licensed. To reproduce the vendored tree from scratch
(e.g. after a fresh clone that lacks `third_party/`), run:

```sh
third_party/fetch-lv_port_linux.sh
```

It clones `lv_port_linux` at the pin, initialises the `lvgl` submodule
and re-checks it out at the explicit LVGL pin, then strips VCS metadata
and non-essential directories (`.git`, demos/docs/examples/tests, …) so
the result matches the checked-in tree. **Do not bump the pins without
re-running the QEMU UI tests** (see the note in `third_party/VERSIONS`).

## Kernel and kernel modules

The install stick boots a real Ubuntu kernel; the appliance initrd needs
that kernel's module tree at build time.

- **Where they come from**: the `linux-image-generic` package (Ubuntu
  26.04 archive) — `build-image.sh` takes the kernel from
  `/boot/vmlinuz-<kver>` (override with `--kernel PATH`), and
  `build.sh` takes the modules from `/lib/modules/<kver>`.
- **Which kernel version**: by default the *running* kernel
  (`uname -r`). When building in a container or for a stick that will
  boot a different kernel, set `CORE_KVER=<version>` so the module tree
  and vmlinuz match the kernel that will actually boot (both scripts
  fail early with a clear message if the tree is missing).
- **Which modules end up in the initrd**: an explicit, minimal list —
  `drm`, `drm_kms_helper`, `virtio_gpu`, `virtio_input`, `usbhid`,
  `hid-generic`, `usb_storage`, `nvme`, `vfat`, `nls_ascii`, `ext4`
  (plus automatically-resolved forward dependencies). Modules already
  built into the kernel (`=y`: e.g. `virtio_pci`, `xhci_pci`, `sd_mod`
  on recent kernels) are skipped by dracut silently. Deliberately NOT
  added: broad transport modules like `hid` (dracut would reverse-resolve
  and pull in every `hid-*` driver), and the dracut `--omit` list strips
  the systemd stack, heavy filesystems/RAID/crypto/LVM, plymouth and
  network modules — result ~74 modules / ~40 MB instead of ~86 MB.

## Testing

The QEMU/nested-VM test harness lives outside the repo (in the test
VM's `/root/qemu-harness`). The app carries env-gated test hooks
(`CORE_*`, see docs/USAGE.md#test-hooks) that the harness drives.