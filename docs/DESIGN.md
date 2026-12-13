# Ubuntu Core Graphical Installer — Design & Plan

Status: **DRAFT v0.1 — for review** (2026-12-13)
Scope: x86_64 only for the first iteration.

## 1. Goal

A minimal, self-contained bootable medium that installs an Ubuntu Core disk
image onto an internal disk of a target machine, using a small graphical
installer:

- **GUI**: LVGL 9 (DRM/KMS backend, evdev input), Yaru dark theme, Ubuntu
  font, Yaru symbolic icons.
- **Flow**: select target device → explicit destructive-overwrite
  confirmation → progress bar during the write → success/error screen.
- **Packaging**: the GUI runs from an initrd built with **dracut** on
  Ubuntu 26.04; the GUI is the default process of that initrd.
- **Bootable image**: x86_64 raw disk image with the most minimal GRUB
  setup possible, booting the Ubuntu kernel binary directly into the
  installer initrd.

Non-goals (v1): partitioning options (Core images are pre-partitioned and
are written verbatim), network install, ARM64, BIOS/CSM boot (see Open
Questions), encryption/TPM flows.

## 2. Boot media layout

The produced artifact is a single raw disk image (e.g.
`core-installer-x86_64.img`) that can be written to a USB stick and booted
on UEFI machines (and in QEMU/OVMF for testing):

```
+---------------------------------------------------------------+
| GPT disk label                                                 |
| +----------------------------+  +-----------------------------+|
| | p1: ESP, FAT32, 64 MiB     |  | p2: data, EXT4, rest of disk||
| |  /boot/grub/grub.cfg       |  |  /images/<core-image>.img   ||
| |  /boot/vmlinuz             |  |                             ||
| |  /boot/initrd.img          |  |                             ||
| +----------------------------+  +-----------------------------+|
+---------------------------------------------------------------+
```

- **p1 (ESP)** holds GRUB (EFI binary + minimal grub.cfg), the Ubuntu
  kernel (`vmlinuz` from `linux-image-generic`) and the installer initrd.
- **p2 (data, EXT4)** holds the Ubuntu Core image to be installed.
  EXT4 instead of FAT32 because Core images can exceed the FAT32 4 GiB
  file-size limit; GRUB reads EXT4 natively and the *installer itself*
  mounts p2 to read the source image.
- The installer discovers the source image by scanning mounted/known
  partitions for `*.img` under `/images/` (path configurable via grub
  cmdline `coreinst.image=` override).

Rationale for two partitions instead of embedding the image in the initrd:
keeps the initrd small (MBs, not GBs) and lets the same initrd install any
Core image placed on the stick.

## 3. Boot chain

```
UEFI firmware
  → GRUB (EFI, from ESP)
      menuentry: linux /boot/vmlinuz <cmdline>
                 initrd /boot/initrd.img
  → kernel boots, unpacks initrd
  → initrd /init  ==  core-installer binary (PID 1)
      mounts /proc /sys /dev, creates device nodes,
      runs the LVGL GUI, performs the write,
      then reboot(2)/poweroff(2)
```

Kernel cmdline (kept minimal):

```
loglevel=3 quiet [coreinst.image=/images/ubuntu-core.img] [coreinst.verify=1]
```

No `root=`, no systemd, no switch-root: the initrd *is* the system.

## 4. Initrd strategy (dracut)

- Built with **dracut 110** (Ubuntu 26.04 archive) via a custom module
  `99z-core-installer` (placed after `99base` so it can take over `/init`):
  - `module-setup.sh`: `check()` returns 255 (module only used when
    explicitly requested); `installkernel()` pulls in the required kernel
    modules (see below); `install()` installs the binary, fonts, icons.
  - The module installs the installer binary **as `/init`** (PID 1
    appliance model — "starts as the default process").
- dracut invocation (in `scripts/build.sh`):
  `dracut --force --no-hostonly --add "99z-core-installer" -f initrd.img ...`
  with an explicit driver list, since `--no-hostonly` would otherwise pull
  every module:
  - display: `drm`, `drm_kms_helper`, `simpledrm` (EFI framebuffer — gives
    a DRM device on virtually any UEFI machine without GPU drivers),
    plus optional `i915`/`amdgpu`/`virtio_gpu` (virtio for QEMU tests)
  - input: `usbhid`, `xhci_pci`, `ehci_pci`, `uhci_hcd`, `evdev`
  - storage: `ahci`, `nvme`, `usb_storage`, `sd_mod`
  - filesystems: `vfat`, `nls_ascii`, `ext4` (to mount the data partition)
- **Device nodes without udev**: the initrd contains no systemd/udev, so
  the binary creates the nodes it needs itself by scanning sysfs
  (`/sys/class/drm`, `/sys/class/input`, `/sys/block`, …) and calling
  `mknod(2)` with the major:minor from sysfs (~150 lines, no extra
  daemon). Fallback if this proves fragile: busybox `mdev` via dracut's
  busybox module (kept as plan B, not in v1).
- Linking: **dynamic** against glibc; dracut copies the binary's shared
  library dependencies (incl. `ld.so`) into the initrd. The initrd is
  built on the same 26.04 userspace it boots, so no loader mismatch.
  (Static linking is the fallback if we hit issues — Open Question E.)

## 5. Installer application

Single C program, LVGL 9, built against the `lv_port_linux` port glue
(DRM display backend `src/lib/display_backends/drm.c`, evdev input
backend `src/lib/indev_backends/evdev.c`).

- **Renderer**: LVGL software renderer on top of DRM/KMS (no GL/EGL
  dependency — works on simpledrm/bochs/virtio without 3D, keeps the
  initrd small).
- **Input**: evdev (USB mouse/keyboard/touchscreen auto-discovered).
- **Resolution**: works at 800×480 … 1920×1080; layout uses LVGL
  flex/grid so it adapts.

### 5.1 Screens

1. **Welcome / target selection**
   - Header: "Install Ubuntu Core" + Ubuntu wordmark-ish accent.
   - Source image info row: discovered image (filename, size) — or a
     clear error state if none found.
   - List of candidate target disks: icon (`drive-harddisk-symbolic`),
     model, capacity, transport (sata/nvme/usb/mmc), removable flag.
     Boot-media disks are **excluded/greyed out** (see §7).
   - Buttons: `Install…` (accent, opens confirmation), `Quit` (poweroff).
2. **Confirmation dialog** (modal, Yaru `dialog-*` styling)
   - Destructive warning: "You are about to overwrite **/dev/sda**
     (Samsung SSD 970 EVO, 500 GB). **All data on it will be lost.**"
   - The source image name/size is shown too.
   - Buttons: `Cancel` (default focus) / `Install` (destructive red
     `#c7162b`). No countdown; explicit click required.
3. **Progress**
   - Large determinate progress bar (accent `#E95420`), percentage,
     written/total bytes, average speed, ETA.
   - `Cancel` button (kills the write; leaves the disk partially
     overwritten — the dialog warned about this).
4. **Done / Error**
   - Success: check icon, "Ubuntu Core installed successfully",
     `Restart now` button (reboot(2)).
   - Error: error icon, short message + last writer log lines,
     `Restart` button.

State machine: `SELECT → CONFIRM → WRITING → DONE|ERROR`, implemented as
LVGL screens with a tiny app-state struct; the writer runs in a worker
thread and posts progress events to the UI thread (LVGL is not
thread-safe; use an LVGL timer/event queue hand-off).

### 5.2 Yaru dark theme

Palette extracted from the real `Yaru-dark` GTK theme
(`/usr/share/themes/Yaru-dark/gtk-3.0/gtk.gresource`, yaru-theme-gtk
package) — recorded in `src/ui/theme_yaru.c`:

| Role                | Value     |
|---------------------|-----------|
| window bg           | `#2c2c2c` |
| view/base bg        | `#272727` |
| card/hover bg       | `#343434` |
| text fg             | `#F7F7F7` |
| insensitive fg      | `#929292` |
| accent (selected)   | `#E95420` |
| accent fg           | `#FFFFFF` |
| destructive         | `#c7162b` |
| warning             | `#f99b11` |
| borders             | `#181818` / `#3d3d3d` |

Widget styling follows Yaru conventions: ~6 px corner radius, flat-ish
buttons with 1 px border, accent-filled primary buttons, generous
padding. Implemented as an `lv_theme_t` subclass (`theme_yaru.c`) applied
on top of `lv_theme_default`.

### 5.3 Fonts

- **Ubuntu font** (fonts-ubuntu package): `Ubuntu-R.ttf` (regular),
  `Ubuntu-M.ttf` (medium, headings/buttons), `Ubuntu-L.ttf` (light, big
  numbers optional). Licensed under the Ubuntu Font Licence 1.0.
- Converted to LVGL font format at build time
  (`scripts/gen-fonts.sh`, `lv_font_convert.py`), **subset to ASCII** +
  a few symbols (·, …, arrows) to keep the binary small. Generated
  `lv_font_ubuntu_*.c` files are checked into the tree (deterministic
  builds, no python needed to build).

### 5.4 Icons

- Source: **Yaru symbolic SVGs** (yaru-theme-icon package), e.g.
  `drive-harddisk-symbolic`, `computer-symbolic`, `video-display-symbolic`,
  `system-run-symbolic`, `edit-clear-symbolic`, dialog warning/error.
  License noted in `assets/ATTRIBUTIONS.md`.
- Build-time conversion (`scripts/gen-icons.sh`): render the needed SVGs
  to 16/24/32 px **PNG** (rsvg-convert/ImageMagick in the build
  container); LVGL decodes PNG natively (lodepng). Symbolic icons are
  recolored at runtime via LVGL styles to the theme fg color — matching
  Yaru symbolic-icon behavior — so one monochrome asset per icon suffices.
- Checked-in generated PNGs under `src/ui/assets/` (same rationale as
  fonts).

## 6. Write engine (`src/writer.c`)

Deliberately not a `dd` subprocess — a small C engine so progress is
exact and cancel is clean:

- `open(src, O_RDONLY)`, `open(dst, O_WRONLY|O_EXCL-ish)`, loop:
  `read()` into a 16–32 MiB buffer → `write()` → progress callback
  `(bytes_done, bytes_total)` → UI update.
- On completion: `fsync(dst)`, close; optional **verify pass**
  (`coreinst.verify=1`): re-read and compare (byte-compare or SHA-256 —
  decision deferred to M4; byte-compare is simplest and fast enough).
- Cancel: flag checked between chunks; partial write is surfaced as an
  error state (the confirmation dialog already warned).
- Progress callback is throttled to ~10 Hz for the UI.

## 7. Safety measures (v1)

1. **Never offer the boot medium as a target**: enumerate partitions of
   the running system (the initrd knows its own block devices); exclude
   any disk that contains the ESP/data partitions or the running root.
   Identified by sysfs `dev` major:minor of all partitions of each disk.
2. **Never write to the source image's own device** (same check).
3. Confirmation dialog is mandatory; `Cancel` has default focus.
4. Target list shows model + capacity so a same-size wrong disk is
   at least visible.
5. (Deferred, noted) optional "type INSTALL to confirm" hardening —
   skipped for v1 minimalism unless requested.

## 8. Repository layout & build system

```
core-installer/
├── README.md                  # build & usage quickstart
├── docs/
│   ├── DESIGN.md              # this document
│   └── BUILD.md               # detailed build instructions
├── CMakeLists.txt             # top-level build (LVGL via add_subdirectory)
├── src/
│   ├── main.c                 # PID 1: mounts, device nodes, app start
│   ├── disks.c/.h             # sysfs block-device enumeration
│   ├── writer.c/.h            # write engine + progress
│   └── ui/
│       ├── app.c/.h           # state machine, screens
│       ├── theme_yaru.c/.h    # Yaru dark palette + widget styles
│       ├── assets/            # generated PNG icons (checked in)
│       └── fonts/             # generated lv_font_ubuntu_*.c (checked in)
├── dracut/
│   └── modules.d/99z-core-installer/
│       ├── module-setup.sh
│       └── install.sh
├── assets/
│   ├── icons/                 # source SVGs (from yaru-theme-icon)
│   ├── fonts/                 # Ubuntu TTFs (from fonts-ubuntu)
│   └── ATTRIBUTIONS.md        # license/provenance notes
├── third_party/
│   ├── lv_port_linux/         # vendored @ a0c3027 (MIT)
│   └── lvgl/                  # vendored @ e6a0df5 (MIT, = lv_port_linux pin)
└── scripts/
    ├── build.sh               # binary + dracut initrd
    ├── gen-fonts.sh           # TTF → lv_font C (subset ASCII)
    ├── gen-icons.sh           # SVG → PNG
    ├── build-image.sh         # assemble bootable .img (ESP+data+grub)
    └── test-qemu.sh           # OVMF boot + QMP screendump harness
```

- **Third-party policy**: `lv_port_linux` (MIT) and LVGL (MIT) are
  **vendored** at exact pinned commits (recorded in `third_party/VERSIONS`)
  rather than git submodules, so the tree is self-contained for anyone
  pulling patches. (Open Question D — submodule alternative.)
- **Build**: CMake (matches the LVGL port). `scripts/build.sh` drives:
  asset generation (if requested) → cmake build → dracut initrd →
  `build-image.sh` → `.img`.
- Build deps (container): `build-essential cmake git python3 python3-venv
  libdrm-dev libgbm-dev libglib2.0-dev librsvg2-bin fonts-ubuntu
  yaru-theme-icon grub-efi-amd64-bin dosfstools e2fsprogs gdisk
  qemu-system-x86 ovmf dracut`.

## 9. Testing strategy

All testing happens headless in the `core-installer` LXD container:

- **QEMU + OVMF** boot of the generated `.img` with two extra scratch
  disks (`-drive` qcow2/raw files) as install targets.
- No display server in the container: use QEMU **VNC + QMP `screendump`**
  to capture PNG screenshots of the running GUI; `scripts/test-qemu.sh`
  automates: boot → wait → screendump → (optionally) send input via QMP
  `input-send-event`/VNC → assert on screenshots.
- Write correctness verified by SHA-256 of target disk after install vs.
  source image.
- TCG emulation only (no KVM in container) — slow but sufficient for UI
  and logic tests.

## 10. Milestones (each = one reviewable patch)

| # | Deliverable | Verification |
|---|-------------|--------------|
| M0 | Repo skeleton + this design doc + README | review (now) |
| M1 | Vendored LVGL/lv_port_linux + CMake build of a trivial DRM "hello" app | builds in container |
| M2 | Yaru theme + Ubuntu font + icon pipeline + static screen mockups | QEMU screendump of each screen |
| M3 | Disk enumeration + target-list UI (real sysfs data) | QEMU with 2 scratch disks, screenshot review |
| M4 | Writer engine + confirm + progress + done/error flow | full install onto scratch disk in QEMU, sha256 match |
| M5 | dracut module, initrd with binary as /init, device-node creation | QEMU boots into GUI as PID 1 |
| M6 | `build-image.sh`: ESP+GRUB+kernel+initrd+data partition, end-to-end | USB-stick image boots & installs a real Core image in QEMU |
| M7 | Hardening & polish (verify pass, error UX, BIOS boot if wanted) | as per items |

Workflow (per house rules): **no commits inside the container after M0**;
each milestone lands as an uncommitted working-tree change plus a
`git diff` patch file in `/root/core-installer-<topic>.diff` for you to
pull, apply and commit upstream; you re-sync the container afterwards.

## 11. Open questions (need your input)

- **A. Source image location**: proposed = second EXT4 partition on the
  boot stick (`/images/*.img`, auto-discovered). Alternative: fixed
  kernel-cmdline path only, or network fetch (adds complexity). OK?
- **B. Initrd model**: proposed = PID-1 appliance (our binary is `/init`,
  no systemd/udev/shell in the initrd — most minimal, matches "starts as
  the default process"). Alternative = systemd-based initrd with the GUI
  as default unit (more robust device handling via udev, but heavier and
  less "default process"-like). OK with the appliance model?
- **C. Boot mode**: proposed = **UEFI-only** (most minimal GRUB setup,
  matches "most minimal possible"). Adding BIOS/CSM boot (grub-pc +
  hybrid MBR) is possible later (M7). OK?
- **D. Third-party vendoring**: proposed = vendored pinned copies
  (self-contained tree). Alternative = git submodules. OK?
- **E. Linking**: proposed = dynamic glibc (dracut ships the libs).
  Static (musl or glibc-static) as fallback. OK?
- **F. Test image**: for M4/M6 I propose downloading a real Ubuntu Core
  image (e.g. core24 pc, ~1.5–2 GB) for the end-to-end test; synthetic
  images for early milestones. Any preference (core22/core24/classic
  model, channel)?

## 12. References / pinned versions

- lv_port_linux: https://github.com/lvgl/lv_port_linux @ `a0c3027`
  (2026-12-08, MIT) — DRM backend `src/lib/display_backends/drm.c`,
  evdev backend `src/lib/indev_backends/evdev.c`.
- LVGL: pinned by lv_port_linux at `e6a0df5` (master, post-9.6.0; MIT).
  Latest stable tag: v9.6.0 `80ca777`. We use the lv_port_linux pin for
  known-good glue compatibility.
- dracut 110-11ubuntu0.1 (Ubuntu 26.04 archive).
- Yaru palette source: `yaru-theme-gtk` / `yaru-theme-icon` packages
  (Yaru-dark gresource; icons from `/usr/share/icons/Yaru/scalable/`).
- Ubuntu font: `fonts-ubuntu` package (Ubuntu-R/M/L.ttf), UFL-1.0.
- Kernel: `linux-image-generic` (Ubuntu 26.04 archive).