# Changelog

All notable changes to core-installer. The project follows a
milestone-based development history (M0-M18); each milestone landed as
one or more upstream commits.

## [1.0.0] - 2026-12-14

First stable release. A complete, bootable graphical installer for
Ubuntu Core disk images: pick a target disk, confirm the destructive
overwrite, write the image (raw or inline-xz-decompressed), optionally
verify the installed result byte-for-byte, and reboot into the fresh
system. Validated on real hardware (including a Secure Boot machine)
and end-to-end in a nested-QEMU harness with automated input.

### Milestone history

#### M0-M2 — Skeleton, vendored UI stack, full Yaru GUI
- Repo skeleton: design doc, README, build docs, vendored third-party
  pins (`third_party/VERSIONS`) + `fetch-lv_port_linux.sh` to reproduce
  the vendored LVGL tree from scratch.
- Vendored `lv_port_linux` (DRM/KMS display + evdev input) and LVGL
  9.6, built via CMake.
- Complete installer UI: Yaru dark theme, Ubuntu font, Yaru symbolic
  icons, full-screen wallpaper, card-based dialogs, mouse cursor with
  drop shadow, keyboard navigation (arrows/Tab/Enter/Space/Esc) with a
  visible focus ring, five screens (SELECT / CONFIRM / WRITING / DONE /
  ERROR) with card-slide transitions.

#### M3 — Real disk enumeration + source discovery
- Block-device enumeration from sysfs (no udev): whole disks only,
  model + capacity, boot disk and too-small disks filtered out.
- Source-image auto-discovery on the stick's data partition
  (`/images/*.img[.xz]`), magic-number compression detection, xz
  uncompressed-size probe, fit-check against candidate disks.
- Dynamic CONFIRM dialog (target disk model/size + source info).

#### M4 — Real write engine
- `writer.c`: worker-thread write engine with exact progress, speed and
  ETA, clean cancel, and a safety re-check before writing. Byte-for-byte
  verified against scratch targets.
- Inline xz decompression while writing (`xzstream.c`, stream decode).

#### M5 — Appliance initrd
- dracut module turning the binary into an initrd `/init` (PID 1
  appliance — no systemd/udev; device nodes created from sysfs).
- Lean initrd: ~74 modules / ~40 MB (explicit driver list + aggressive
  `--omit` of the systemd stack, heavy filesystems, plymouth, network).

#### M6 — Bootable install stick
- `scripts/build-image.sh`: GPT image (auto-sized ESP + data partition)
  carrying the Core image under `/images/`; auto-builds the installer
  first; stale loop/mount cleanup; `--image` required.
- UEFI boot with **Secure Boot** support via Ubuntu's pre-signed shim +
  signed GRUB (zero custom signing, no MOK enrollment); config at the
  hardwired `EFI/ubuntu/grub.cfg`.
- No GRUB menu (timeout 0); ESP auto-sized from real boot content; data
  partition auto-sized from the image.
- No-source guard (Install disabled + clear message), source partition
  unmounted after write/verify (media always safe to pull), real
  `reboot(2)` on Restart.

#### M7 — Verify pass + install-stick hiding
- Post-write **Verify**: re-reads the target disk and byte-compares it
  against the source (16 MiB chunks, progress, cancel-safe); on
  mismatch reports the exact first-differing byte offset.
- The install stick (disk holding the source image) is hidden from the
  target list.

#### M8-M18 — Polish, fixes, docs (pre-v1)
- Verify-dialog re-wording ("Verifying installation" — it checks the
  installed result, not the source); stale "M2 mockup" comments removed;
  test hooks confirmed kept (env-gated, harmless).
- Cursor: hot-spot fix (tip lands exactly on the pointer via translate),
  then restyled to the Yaru default look — slim geometry, smooth
  supersampled edges, subtle shadow, black fill + white outline;
  reproducible via `scripts/gen-cursor.py`.
- Disk-list scrolling: scrollbar styling fixed (was never drawn), focus
  scrolls the selected row into view, scrollbar sits beside the rows.
- CONFIRM-dialog stray-scrollbar regression fixed (scrollbar style no
  longer applied globally).
- Ubuntu logo tag re-rendered crisply from its vector source at exactly
  the display size (no runtime downscale).
- Cleanup: `gen-cursor.py` rewritten to the final recipe; unused
  `ubuntu_logo_64.png` removed.
- Docs brought up to date for v1: README (status + quickstart),
  BUILD.md (real deps/scripts, vendoring + retrieval, kernel/modules),
  DESIGN.md (implemented status, resolved decisions, as-built
  testing), and a new USAGE.md (stick building, booting, install flow,
  test hooks, troubleshooting).

### Known limitations (v1)
- x86_64 + UEFI only (no BIOS/CSM boot — Ubuntu Core itself expects
  UEFI; Secure Boot supported).
- Whole-disk installs only (Core images are pre-partitioned and written
  verbatim; no partitioning options).
- No network install, no encryption/TPM flows.