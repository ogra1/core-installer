# Build instructions (draft — will grow with the milestones)

Target build environment: Ubuntu 26.04 (the `core-installer` LXD
container). Everything is built from source against pinned, vendored
third-party code in `third_party/`.

## Build dependencies

```sh
apt install -y build-essential cmake git python3 python3-venv \
  libdrm-dev libgbm-dev libglib2.0-dev \
  librsvg2-bin \
  fonts-ubuntu yaru-theme-icon \
  grub-efi-amd64-bin dosfstools e2fsprogs gdisk \
  qemu-system-x86 ovmf dracut
```

## Planned scripts (not implemented yet)

- `scripts/build.sh` — build the installer binary + dracut initrd.
- `scripts/gen-fonts.sh` — convert Ubuntu TTFs (subset ASCII) to
  `src/ui/fonts/lv_font_ubuntu_*.c` via LVGL's font converter.
- `scripts/gen-icons.sh` — render Yaru symbolic SVGs to PNGs under
  `src/ui/assets/`.
- `scripts/build-image.sh` — assemble the bootable x86_64 image
  (GPT: ESP with GRUB+kernel+initrd, EXT4 data partition with the Core
  image).
- `scripts/test-qemu.sh` — boot the image in QEMU/OVMF with scratch
  target disks and capture GUI screenshots via QMP screendump.

## Patch workflow

Changes are developed in the container but **not committed**; each chunk
is delivered as a `git diff` patch (in `/root/`) for review and upstream
commit, then re-synced.