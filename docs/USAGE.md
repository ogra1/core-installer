# Usage guide

How to build an install stick, boot it, and run an installation — plus
the test hooks used by the automated test harness.

## 1. Build the install stick

On an Ubuntu 26.04 build environment (see docs/BUILD.md):

```sh
# 1. get a Ubuntu Core image (xz-compressed is fine - it stays
#    compressed on the stick and is decompressed inline while writing)
wget https://cdimage.ubuntu.com/ubuntu-core/26/stable/current/ubuntu-core26_pc_amd64.img.xz

# 2. build the stick (rebuilds the installer + initrd automatically)
sudo scripts/build-image.sh --image ubuntu-core26_pc_amd64.img.xz
```

This produces `build/core-installer-x86_64.img` — a GPT disk image:

- **p1 (ESP, FAT32)**: Ubuntu's pre-signed shim + signed GRUB, the
  Ubuntu kernel, and the appliance initrd. Secure Boot capable with
  zero custom signing (no MOK enrollment needed).
- **p2 (data, EXT4)**: the Core image under `/images/`.

The stick is auto-sized to the image (ESP from the real boot-content
sizes, data from the image size + headroom), so it fits small USB
sticks. Override the total with `--size MIB` if you want.

Write it to a USB stick:

```sh
sudo dd if=build/core-installer-x86_64.img of=/dev/sdX bs=4M status=progress oflag=sync
```

(or use any raw-image writer, e.g. GNOME Disks / balenaEtcher.)

## 2. Boot the target machine

Boot from the USB stick in **UEFI mode**. Secure Boot may be left
enabled — the stick's shim + GRUB are Ubuntu-signed. (Legacy BIOS boot
is not supported; Ubuntu Core itself expects UEFI.)

GRUB has no menu (timeout 0): it boots the kernel + installer initrd
directly. The initrd's `/init` IS the installer (PID 1 appliance — no
systemd, no shell).

## 3. Run the installation

1. **SELECT** — the installer auto-discovers the Core image on the
   stick's data partition (`/images/*.img[.xz]`) and shows it
   ("Source: <name> (decompressed size[, compressed size])"). The
   target list shows whole disks only (model + capacity); the install
   stick itself is hidden, and the boot disk is excluded. Disks too
   small for the image are filtered out. Pick a disk (mouse or arrow
   keys + focus ring) and press **Install…**.
   - With no source image found, Install is disabled and the screen
     explains why.
2. **CONFIRM** — "Overwrite /dev/sdX ?" with the disk model/size, a
   warning that all data will be lost, and the source info. **Install**
   (red) is required; Cancel/ESC goes back.
3. **WRITING** — progress bar with written/total, speed and ETA. The
   xz-compressed source is decompressed inline while writing. Cancel
   aborts cleanly (the disk is left partially written — as warned).
4. **DONE** — "Installation complete". Two actions:
   - **Verify** (recommended): re-reads the target disk and
     byte-compares it against the source ("Verifying installation —
     checking the image installed on /dev/sdX against the source").
     On mismatch it jumps to the error screen with the exact byte
     offset.
   - **Restart now**: syncs and reboots the machine.
   The install media is unmounted as soon as the write (or verify)
   finishes, so it is always safe to pull the stick from the DONE /
   ERROR screens.
5. Boot the fresh system from the target disk.

The ERROR screen shows the real failure message (I/O errors, verify
mismatches, missing media on retry) and offers **Restart**.

## 4. Test hooks (env-gated, development aid)

The binary honours a set of `CORE_*` environment variables used by the
QEMU/nested-VM test harness. They are harmless in production (nothing
sets them on a real stick) and are kept for v1 to preserve automated
testability:

| Variable | Effect |
|---|---|
| `CORE_DUMP_PPM=<path>` / `CORE_DUMP_FRAME=n` | dump the render buffer to a PPM after frame n |
| `CORE_GOTO_SCREEN=n` / `CORE_GOTO_FRAME=n` | jump to screen n (0=SELECT..5=ERROR) after frame n |
| `CORE_SELECT_DISK=n` | pre-select disk n on SELECT |
| `CORE_START_WRITE=1` / `CORE_WRITE_TARGET=/path` | start a write at startup / override the target |
| `CORE_CANCEL_WRITE=1` | cancel an in-flight write a few frames in |
| `CORE_NO_REBOOT=1` | Restart loops back to SELECT instead of rebooting |
| `CORE_FAKE_SYSFS=<path>` / `CORE_SHOW_ALL_DISKS=1` | alternate sysfs root for disk enumeration / show all disks |
| `CORE_IMAGE_DIR=<path>` / `CORE_SOURCE_IMAGE=<path>` | source discovery overrides |
| `CORE_DEBUG_SOURCE=1` | verbose source-discovery logging |

In the appliance initrd, kernel-cmdline args of the form
`coreinst.VAR=value` are exported as environment variables, so the
hooks can be driven from the GRUB/kernel command line in tests.

## 5. Troubleshooting

- **Stick doesn't boot**: check the machine boots UEFI (not CSM/legacy);
  the ESP layout is UEFI-only by design.
- **"No installation image found"**: the data partition must contain a
  `*.img` or `*.img.xz` directly under `/images/`. Re-run
  `build-image.sh --image ...` (it refuses to build an empty stick).
- **Secure Boot "Access Denied"**: the ESP must carry Ubuntu's
  pre-signed shim (`shim-signed` package) — a plain build environment
  without `shim-signed`/`grub-efi-amd64-signed` cannot produce a
  Secure-Boot-capable stick; `build-image.sh` warns about this.
- **Display blank on QEMU**: add `-vga none` (the app drives its own
  DRM device; the emulated VGA is not it). An SDL display works as-is —
  `gl=on` is fine to keep if your setup already uses it.