# core-installer

Minimal graphical installer for Ubuntu Core disk images.

The installer is a small (~7.5MB) LVGL 9 application (DRM/KMS backend, evdev
input, Yaru dark theme, Ubuntu font) that runs as PID 1 from a dracut
appliance initrd. It discovers the Ubuntu Core image on the install
stick, lets you pick a target disk (whole disks only, boot media
hidden), confirms the destructive overwrite explicitly, writes the
image with a progress bar, and offers a post-write verification pass
that byte-compares the installed result against the source.

The release artifact is a bootable x86_64 USB stick image (GPT: ESP +
data partition) that boots via UEFI — including with Secure Boot enabled
(Ubuntu's pre-signed shim + signed GRUB, zero custom signing) — and
carries the Core image to install on its data partition.

## Screenshots
<img width="2794" height="1754" alt="image" src="https://github.com/user-attachments/assets/112f90f5-cda1-4b28-98fa-897d0c6933db" />
<img width="2794" height="1754" alt="image" src="https://github.com/user-attachments/assets/6ab38340-d11e-40bf-8205-a125caf102c1" />
<img width="2794" height="1754" alt="image" src="https://github.com/user-attachments/assets/97500fe5-667d-4ef0-8e9b-1da3776d30b1" />
<img width="2794" height="1754" alt="image" src="https://github.com/user-attachments/assets/2806213c-dee8-4b36-8988-ea455613f089" />
<img width="2794" height="1754" alt="image" src="https://github.com/user-attachments/assets/e33c4a57-8f81-4ed0-8400-63d054a05a5b" />





## Status

**v1** — feature-complete and pre-production-clean (2026-12-14).
Licensed under the **Apache License 2.0** (see [LICENSE](LICENSE));
third-party components and their licenses are listed in
[assets/ATTRIBUTIONS.md](assets/ATTRIBUTIONS.md).
Validated end-to-end: real hardware installs (incl. a Secure Boot
machine), byte-for-byte verified writes in a nested-QEMU harness, full
UI flow driven by automated keyboard/mouse input.

## Quickstart

```sh
# build the installer binary + appliance initrd
scripts/build.sh

# build the bootable install stick (rebuilds the app by default)
sudo scripts/build-image.sh --image /path/to/ubuntu-core.img

# write it to a USB stick, boot the target machine from it (UEFI),
# pick the target disk, confirm, install, then Verify + Restart.
```

See [CHANGELOG.md](CHANGELOG.md) for the release history,
[docs/USAGE.md](docs/USAGE.md) for the full usage guide,
[docs/BUILD.md](docs/BUILD.md) for build instructions and
[docs/DESIGN.md](docs/DESIGN.md) for the design (all milestones
implemented).

## Layout

```
docs/            usage + build + design documentation
src/             installer application (C, LVGL)
  main.c         PID 1 entry: mounts, device nodes, app start
  disks.c/h      sysfs block-device enumeration (whole disks only)
  source.c/h     source-image discovery + mount handling
  xzstream.c/h   inline xz decompression while writing
  writer.c/h     write engine + verify engine (worker thread)
  ui/            app state machine, Yaru theme, generated assets/fonts
dracut/          dracut module that turns the binary into an initrd /init
assets/          source SVGs/fonts + the Ubuntu logo vector + cursors
third_party/     vendored lv_port_linux + LVGL (pinned, MIT)
scripts/         build, asset generation, stick assembly, cursor gen
```

## Workflow note

Development happens in an LXD container. Changes are delivered as
uncommitted working-tree diffs (patch files in `/root/`) for upstream
review; nothing is committed inside the container.
