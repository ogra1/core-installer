# core-installer

Minimal graphical installer for Ubuntu Core disk images.

The installer is a small LVGL 9 application (DRM/KMS backend, evdev
input, Yaru dark theme, Ubuntu font) that runs as PID 1 from a dracut
initrd on Ubuntu 26.04. It lets you pick a target disk, confirms the
destructive overwrite explicitly, and writes a pre-partitioned Ubuntu
Core image with a progress bar.

The release artifact is a bootable x86_64 disk image (USB stick) with a
minimal GRUB (UEFI) setup that boots the Ubuntu kernel straight into the
installer initrd; the Core image to install lives on a data partition of
the same stick.

See [docs/DESIGN.md](docs/DESIGN.md) for the full design and
[docs/BUILD.md](docs/BUILD.md) for build instructions (both currently
draft — design under review).

## Status

Design phase — see docs/DESIGN.md (draft v0.1). No code yet.

## Layout

```
docs/            design + build documentation
src/             installer application (C, LVGL)
dracut/          dracut module that turns the binary into an initrd /init
assets/          source fonts/icons + attributions
third_party/     vendored lv_port_linux + LVGL (pinned, MIT)
scripts/         build, asset generation, image assembly, QEMU tests
```

## Workflow note

Development happens in an LXD container. After the initial commit, all
changes are delivered as uncommitted working-tree diffs (patch files in
`/root/`) for upstream review; nothing is committed inside the container.