#!/bin/sh
# Appliance init for the core-installer initrd (M5, DESIGN.md decision B).
#
# This REPLACES dracut's stock /init (installed by 80base, which sorts
# before this module). No switch-root, no systemd, no udev: the installer
# binary runs as PID 1. /proc, /sys and /dev are mounted here; kernel
# modules are loaded from the initrd's module tree; device nodes for block
# devices and DRM/input are created from sysfs by the binary itself
# (source.c: ensure_dev_node).
#
# Kernel command line: `coreinst.KEY=VALUE` tokens are exported as `KEY=VALUE`
# for the installer's test hooks (same convention as the nested-QEMU harness).

export PATH=/usr/sbin:/usr/bin:/sbin:/bin

#---- pseudo filesystems ---------------------------------------------------
if [ ! -d /proc/self ]; then
    mkdir -m 0755 -p /proc
    mount -t proc proc /proc
fi
if [ ! -d /sys/kernel ]; then
    mkdir -m 0755 -p /sys
    mount -t sysfs sysfs /sys
fi
if ! grep -q ' /dev ' /proc/mounts 2>/dev/null; then
    mkdir -m 0755 -p /dev
    mount -t devtmpfs -o mode=0755 devtmpfs /dev 2>/dev/null \
        || mount -t tmpfs tmpfs /dev
fi
mkdir -m 0755 -p /tmp /run /images

#---- kernel modules -------------------------------------------------------
# dracut's installkernel() already pulled the needed modules (plus deps)
# into /lib/modules/<kver>; modprobe resolves the dependency order.
KVER=$(uname -r)
for m in virtio_pci virtio_gpu virtio_input \
         drm drm_kms_helper \
         hid usbhid hid-generic usbkbd usbmouse \
         xhci_pci ehci_pci uhci_hcd \
         ahci libahci sd_mod usb_storage uas nvme \
         mmc_block sdhci sdhci-pci sdhci-acpi sdhci-pltfm \
         vfat nls_ascii ext4; do
    modprobe $m 2>/dev/null
done

#---- test hooks from the kernel command line ------------------------------
for a in $(cat /proc/cmdline 2>/dev/null); do
    case "$a" in
        coreinst.*) export "${a#coreinst.}" ;;
    esac
done

echo "=== core-installer appliance init (dracut) ==="

#---- run the installer as PID 1 -------------------------------------------
/bin/core-installer
rc=$?

echo "=== core-installer exited (rc=$rc); dropping to shell ==="
exec setsid sh -c 'exec sh <> /dev/console >&0 2>&0'
