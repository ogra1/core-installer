# Ubuntu Core Graphical Installer — Design & Plan

Status: **IMPLEMENTED — v1** (all milestones M0-M7 done, 2026-12-14).
Originally drafted 2026-12-13 as v0.1 for review; the open questions in
section 11 were all resolved as proposed (see below) and the design was
built as written, with the additions noted inline.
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
| | p1: ESP, FAT32 (auto-sized)| | p2: data, EXT4, rest of disk||
| |  EFI/BOOT/BOOTX64.EFI      | |  /images/<core-image>.img[.xz]||
| |  EFI/ubuntu/grub{.cfg,x64} | |                             ||
| |  boot/vmlinuz+initrd.img   | |                             ||
| +----------------------------+  +-----------------------------+|
+---------------------------------------------------------------+
```

- **p1 (ESP)** holds Ubuntu's pre-signed shim (`EFI/BOOT/BOOTX64.EFI`)
  + signed GRUB (`EFI/ubuntu/grubx64.efi`, config at the hardwired
  `EFI/ubuntu/grub.cfg` — the Secure Boot path, zero custom signing),
  the Ubuntu kernel (`vmlinuz`) and the installer initrd. The ESP is
  auto-sized from the real boot-content sizes (kernel + initrd + shim +
  2x GRUB), not a fixed 64 MiB.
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
   - Buttons: `Install…` (accent, opens confirmation; disabled with a
     clear message when no source image is found). (No Quit button in
     the shipped v1 — the appliance has nothing to quit to.)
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
     `Verify` (optional post-write check, see below) and `Restart now`
     (sync + reboot(2)). The install media is unmounted once the write
     finishes, so it is safe to pull the stick here.
   - Error: error icon + the real failure message (I/O errors, verify
     mismatches with the exact byte offset, missing media on retry),
     `Restart` button.
5. **Verify** (added after the original design — M7)
   - "Verifying installation": re-reads the TARGET disk and
     byte-compares it against the source (16 MiB chunks, progress bar,
     cancel-safe). On success back to DONE; on mismatch the ERROR screen
     names the first differing byte offset.

State machine: `SELECT → CONFIRM → WRITING → DONE → (VERIFY) → DONE|ERROR`,
implemented as LVGL screens with a tiny app-state struct; the writer
(and the verify pass) run in worker threads and post progress/results to
the UI thread via `lv_async_call` (LVGL is not thread-safe).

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

- `open(src, O_RDONLY)`, `open(dst, O_WRONLY)`, loop:
  `read()` into a 16 MiB buffer → `write()` → progress callback
  `(bytes_done, bytes_total)` → UI update. Sources may be `.img.xz`:
  decompressed INLINE while writing (`xzstream.c`, stream-decode;
  progress = compressed bytes consumed / total).
- On completion: `fsync(dst)`, close.
- **Verify pass** (decided: byte-compare, user-triggered from the DONE
  screen — not a cmdline flag): `core_writer_verify()` re-opens source
  + target read-only and byte-compares chunk-by-chunk; reports the
  exact first-mismatch offset on failure.
- Cancel: flag checked between chunks; a user cancel is surfaced as
  such (not an error); a partial write stays on disk (the confirmation
  dialog already warned).
- Progress callback is throttled to ~10 Hz for the UI. A safety
  re-check (target still present, still the confirmed disk) runs right
  before the write starts.

## 7. Safety measures (v1)

1. **Whole disks only** as targets (decided F): partitions are never
   offered; the list shows whole disks with model + capacity.
2. **Never offer the install stick as a target**: the appliance initrd
   has no root block device, so the disk holding the discovered source
   image IS the stick and is excluded from the list (plus the boot disk
   when detectable).
3. **Never write to the source image's own device** (same check).
4. Confirmation dialog is mandatory ("Overwrite /dev/sdX ?", model +
   size, "All data on it will be lost."); Cancel has the arrival focus.
5. Target list shows model + capacity so a same-size wrong disk is
   at least visible; disks too small for the image are filtered out.
6. The source partition is unmounted as soon as the write/verify
   finishes, so pulling the media at DONE/ERROR is always safe.
7. (Deferred, noted) optional "type INSTALL to confirm" hardening —
   skipped for v1 minimalism unless requested.

## 8. Repository layout & build system

```
core-installer/
├── README.md                  # overview + quickstart
├── docs/
│   ├── DESIGN.md              # this document
│   ├── BUILD.md               # build instructions
│   └── USAGE.md               # stick building, booting, install flow
├── CMakeLists.txt             # top-level build (LVGL via add_subdirectory)
├── src/
│   ├── main.c                 # PID 1: mounts, device nodes, app start
│   ├── disks.c/.h             # sysfs block-device enumeration
│   ├── source.c/.h            # source-image discovery + mount handling
│   ├── xzstream.c/.h          # inline xz decompression
│   ├── writer.c/.h            # write engine + verify engine
│   └── ui/
│       ├── app.c/.h           # state machine, screens
│       ├── theme_yaru.c/.h    # Yaru dark palette + widget styles
│       ├── assets/            # generated C arrays (icons, logo, cursor)
│       └── fonts/             # generated lv_font_ubuntu_*.c (checked in)
├── dracut/
│   └── modules.d/99z-core-installer/
├── assets/
│   ├── icons/                 # source SVGs (from yaru-theme-icon)
│   ├── fonts/                 # Ubuntu TTFs (from fonts-ubuntu)
│   ├── cursors/               # mouse-pointer source/render
│   ├── ubuntu_logo.svg        # Ubuntu logo tag (vector source)
│   └── ATTRIBUTIONS.md        # license/provenance notes
├── third_party/
│   ├── lv_port_linux/         # vendored @ a0c3027 (MIT)
│   └── lvgl/                  # vendored @ e6a0df5 (MIT, = lv_port_linux pin)
└── scripts/
    ├── build.sh               # binary + dracut initrd
    ├── build-image.sh         # assemble bootable stick (ESP+data, Secure Boot)
    ├── gen-fonts.sh           # TTF → lv_font C (subset ASCII)
    ├── gen-icons.sh           # SVG → PNG
    ├── gen-icons-c.sh         # PNG → LVGL C arrays
    ├── gen-cursor.py          # mouse-pointer asset from its vector definition
    └── png2c.py               # single PNG → LVGL C array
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

## 9. Testing strategy (as built)

Testing happens in a dedicated test VM (`26-04-test-vm`, LXD, `/dev/kvm`)
that runs a **nested-QEMU harness** (`/root/qemu-harness`, outside the
repo):

- The app runs as PID 1 in a nested QEMU guest (dracut initrd, virtio
  GPU/keyboard/tablet), with a scratch qcow2 as the install target —
  real block-device writes verified **byte-for-byte** against the source.
- **Input automation**: QMP `input-send-event` (virtio-keyboard keys,
  virtio-tablet absolute pointer move/click) + VNC; screenshots via QMP
  `screendump` (PPM → PNG). The full UI flow (SELECT → CONFIRM →
  WRITING → DONE → VERIFY) was driven and captured end-to-end.
- **Secure Boot** boot verified (q35 + OVMF secboot CODE + `.ms.fd`
  VARS with the Microsoft CA).
- The app's env-gated `CORE_*` test hooks (docs/USAGE.md#test-hooks)
  drive screens/writes/sysfs without manual input; kernel-cmdline
  `coreinst.VAR=value` args are exported by the appliance init.
- Real-hardware validation: successful installs on physical machines,
  including a Secure-Boot-enabled UEFI machine.

## 10. Milestones (each = one reviewable patch)

All milestones are DONE (verified as noted):

| # | Deliverable | Verification | Status |
|---|-------------|--------------|--------|
| M0 | Repo skeleton + this design doc + README | review | done |
| M1 | Vendored LVGL/lv_port_linux + CMake build | builds in container | done |
| M2 | Yaru theme + Ubuntu font + icon pipeline + screens | QEMU screendump of each screen | done |
| M3 | Disk enumeration + target-list UI (real sysfs data) | QEMU with scratch disks, screenshot review | done |
| M4 | Writer engine + confirm + progress + done/error flow | full install onto scratch disk, byte-for-byte match | done |
| M5 | dracut module, initrd with binary as /init, device-node creation | QEMU boots into GUI as PID 1 | done |
| M6 | `build-image.sh`: ESP+data stick, UEFI + Secure Boot, auto-size | real-hardware install + QEMU/OVMF (incl. Secure Boot) | done |
| M7 | Verify pass + hide install stick from targets | e2e + unit tests (good/corrupt/truncated) | done |

(BIOS boot was considered for M7 and consciously dropped — Ubuntu Core
itself expects UEFI + Secure Boot.)

Workflow (per house rules): **no commits inside the container after M0**;
each milestone lands as an uncommitted working-tree change plus a
`git diff` patch file in `/root/core-installer-<topic>.diff` for you to
pull, apply and commit upstream; you re-sync the container afterwards.

## 11. Open questions — ALL RESOLVED (as proposed)

- **A. Source image location**: RESOLVED — second EXT4 partition on the
  boot stick (`/images/*.img[.xz]`, auto-discovered; `.xz` decompressed
  inline while writing).
- **B. Initrd model**: RESOLVED — PID-1 appliance (binary is `/init`,
  no systemd/udev; device nodes created from sysfs).
- **C. Boot mode**: RESOLVED — **UEFI-only**, and BIOS boot was
  consciously dropped for v1 (Ubuntu Core itself expects UEFI + Secure
  Boot). Secure Boot works via Ubuntu's pre-signed shim + signed GRUB.
- **D. Third-party vendoring**: RESOLVED — vendored pinned copies
  (`third_party/VERSIONS`), self-contained tree.
- **E. Linking**: RESOLVED — dynamic glibc (dracut ships the libs).
- **F. Test image**: RESOLVED — real Ubuntu Core images from
  cdimage.ubuntu.com (26/stable amd64) for e2e; synthetic images for
  early milestones.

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