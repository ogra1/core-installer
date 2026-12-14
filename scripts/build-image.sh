#!/bin/bash
# build-image.sh - assemble the bootable Ubuntu Core install stick (M6).
#
# Produces a raw GPT disk image (DESIGN.md section 2):
#   p1: ESP,  FAT32, 64 MiB  - GRUB EFI + /boot/vmlinuz + /boot/initrd.img
#   p2: data, EXT4, rest     - /images/<core-image>.img[.xz]  (the source)
#
# UEFI-only (decision C). GRUB boots the kernel + our dracut appliance
# initrd; the initrd's /init (core-installer) then mount-scans for the
# source image under /images/ on the data partition (decision A).
#
# Usage:
#   scripts/build-image.sh [options]
#     --initrd PATH     dracut initrd (default: build/initrd.img)
#     --kernel PATH     kernel image (default: /boot/vmlinuz-<CORE_KVER or
#                       uname -r>)
#     --image PATH      Core image (.img/.img.xz) to place in /images/
#                       (REQUIRED - the stick is useless without a source)
#     --size MiB        total image size (default: 4096)
#     --out PATH        output image (default: build/core-installer-stick.img)
#
# Requires (all in Ubuntu 26.04 archive): sgdisk dosfstools e2fsprogs
# mtools grub-efi-amd64-bin. Run as root (loop mounts + mkfs).

set -euo pipefail

SRC_DIR="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${SRC_DIR}/build"

INITRD="${BUILD_DIR}/initrd.img"
KERNEL=""
IMAGE=""
SIZE_MIB=4096
OUT="${BUILD_DIR}/core-installer-stick.img"
DATA_LABEL="COREDATA"
ESP_LABEL="COREESP"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --initrd) INITRD="$2"; shift 2 ;;
        --kernel) KERNEL="$2"; shift 2 ;;
        --image)  IMAGE="$2"; shift 2 ;;
        --size)   SIZE_MIB="$2"; shift 2 ;;
        --out)    OUT="$2"; shift 2 ;;
        *) echo "unknown option: $1" >&2; exit 1 ;;
    esac
done

[[ $EUID -eq 0 ]] || { echo "FATAL: must run as root (loop mounts)" >&2; exit 1; }
[[ -f "$INITRD" ]] || { echo "FATAL: initrd not found: $INITRD (run scripts/build.sh first)" >&2; exit 1; }

# A source image is REQUIRED: a stick with an empty /images/ cannot install
# anything (the installer would just show "no installation image found").
# Fail early rather than building a useless stick.
if [[ -z "$IMAGE" ]]; then
    echo "FATAL: --image PATH is required (the Core image to install)." >&2
    echo "       Download one from https://cdimage.ubuntu.com/ubuntu-core/" >&2
    echo "       e.g.:  --image ubuntu-core-24.pc+24-amd64.img.xz" >&2
    exit 1
fi
[[ -f "$IMAGE" ]] || { echo "FATAL: --image not found: $IMAGE" >&2; exit 1; }
case "$IMAGE" in
    *.img|*.img.xz) ;;
    *) echo "WARNING: --image '$IMAGE' does not end in .img or .img.xz;" >&2
       echo "         the installer only auto-discovers *.img / *.img.xz." >&2 ;;
esac

# Default kernel: prefer the CORE_KVER tree's image, else running kernel.
if [[ -z "$KERNEL" ]]; then
    KVER="${CORE_KVER:-$(uname -r)}"
    for cand in "/boot/vmlinuz-${KVER}" "/boot/vmlinuz"; do
        [[ -f "$cand" ]] && KERNEL="$cand" && break
    done
fi
[[ -n "$KERNEL" && -f "$KERNEL" ]] || { echo "FATAL: kernel not found (set --kernel or CORE_KVER)" >&2; exit 1; }

GRUB_EFI_DIR="/usr/lib/grub/x86_64-efi"
[[ -d "$GRUB_EFI_DIR" ]] || { echo "FATAL: $GRUB_EFI_DIR missing (install grub-efi-amd64-bin)" >&2; exit 1; }

WORK="$(mktemp -d /tmp/coreinst-stick.XXXXXX)"
MNT_ESP="$WORK/esp"
MNT_DATA="$WORK/data"
LOOP=""
cleanup() {
    set +e
    umount "$MNT_ESP" 2>/dev/null
    umount "$MNT_DATA" 2>/dev/null
    [[ -n "$LOOP" ]] && losetup -d "$LOOP" 2>/dev/null
    rm -rf "$WORK"
}
trap cleanup EXIT

echo "==> inputs:"
echo "    kernel: $KERNEL"
echo "    initrd: $INITRD"
echo "    image:  ${IMAGE:-<none, add later>}"
echo "    size:   ${SIZE_MIB} MiB"
echo "    out:    $OUT"

#---- 1. raw image + GPT partitions ----------------------------------------
echo "==> creating ${SIZE_MIB} MiB raw image"
truncate -s "${SIZE_MIB}MiB" "$OUT"

# GPT: p1 = ESP (64 MiB, EFI System type ef00), p2 = data (rest, Linux fs
# 8300). sgdisk creates the GPT + partitions + protective MBR.
sgdisk --zap-all "$OUT" > /dev/null
sgdisk --new=1:0:+64MiB --typecode=1:ef00 \
       --new=2:0:0      --typecode=2:8300 \
       --set-alignment=1 "$OUT" > /dev/null
sgdisk --print "$OUT" | grep -E 'Number|^ [0-9]' | head -6

#---- 2. loop device + filesystems -----------------------------------------
LOOP=$(losetup --find --show --partscan "$OUT")
sleep 1
# partscan creates ${LOOP}p1 / ${LOOP}p2 (or ${LOOP}1/2); detect.
P1="${LOOP}p1"; [[ -b "$P1" ]] || P1="${LOOP}1"
P2="${LOOP}p2"; [[ -b "$P2" ]] || P2="${LOOP}2"
[[ -b "$P1" && -b "$P2" ]] || { echo "FATAL: partitions not found under $LOOP" >&2; exit 1; }

echo "==> mkfs: $P1 (FAT32, label $ESP_LABEL), $P2 (EXT4, label $DATA_LABEL)"
mkfs.fat -n "$ESP_LABEL" -F 32 "$P1" > /dev/null
mkfs.ext4 -L "$DATA_LABEL" -q "$P2"

mkdir -p "$MNT_ESP" "$MNT_DATA"
mount "$P1" "$MNT_ESP"
mount "$P2" "$MNT_DATA"

#---- 3. grub.cfg + GRUB EFI bootloader -----------------------------------
# GRUB loads its config from $prefix/grub.cfg AFTER its modules (incl.
# `normal`, which provides `menuentry`) are loaded. We set the prefix to the
# ESP's /boot/grub via grub-mkimage -p. NOTE: do NOT use grub-mkimage -c
# (early config) for the menu - the early config runs before `normal` is
# loaded, so `menuentry` is undefined and the menu fails to parse.
# The ESP is always gpt1 in our stick layout, so (hd0,gpt1) is a safe prefix.
echo "==> writing grub.cfg"
mkdir -p "$MNT_ESP/EFI/BOOT" "$MNT_ESP/boot" "$MNT_ESP/boot/grub"
cat > "$MNT_ESP/boot/grub/grub.cfg" <<EOF
set timeout=3
set default=0

menuentry "Install Ubuntu Core" {
    linux /boot/vmlinuz loglevel=3 quiet
    initrd /boot/initrd.img
}

menuentry "Install Ubuntu Core (serial console)" {
    linux /boot/vmlinuz loglevel=3 console=ttyS0,115200
    initrd /boot/initrd.img
}
EOF

echo "==> building GRUB EFI bootloader (grub-mkimage, prefix -> ESP /boot/grub)"
# NOTE: GRUB's ext2 module is the ext2/3/4 driver (there is no separate ext4
# module). -m moddep.lst lets GRUB resolve module dependencies.
GRUB_MODULES="part_gpt part_msdos fat ext2 linux normal search search_fs_uuid search_label configfile loadenv echo"
grub-mkimage -O x86_64-efi \
    -d "$GRUB_EFI_DIR" \
    -m "$GRUB_EFI_DIR/moddep.lst" \
    -p '(hd0,gpt1)/boot/grub' \
    -o "$WORK/BOOTX64.EFI" \
    $GRUB_MODULES
cp "$WORK/BOOTX64.EFI" "$MNT_ESP/EFI/BOOT/BOOTX64.EFI"

#---- 4. kernel + initrd onto the ESP -------------------------------------
echo "==> copying kernel + initrd to ESP /boot/"
cp "$KERNEL" "$MNT_ESP/boot/vmlinuz"
cp "$INITRD" "$MNT_ESP/boot/initrd.img"

#---- 6. /images/ on the data partition + the source image -----------------
echo "==> preparing /images/ on data partition"
mkdir -p "$MNT_DATA/images"
echo "    copying $IMAGE -> /images/"
cp "$IMAGE" "$MNT_DATA/images/"

sync
umount "$MNT_ESP"
umount "$MNT_DATA"

echo "==> done: $OUT ($(du -h "$OUT" | cut -f1))"
echo "    Boot in QEMU/OVMF (UEFI) with:"
echo "      qemu-system-x86_64 -enable-kvm -m 1024 -smp 2 \\"
echo "        -drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd \\"
echo "        -drive if=pflash,format=raw,file=OVMF_VARS.fd \\"
echo "        -drive file=$OUT,format=raw,if=virtio \\"
echo "        -device virtio-gpu-pci,xres=1280,yres=800 \\"
echo "        -device virtio-keyboard-pci -device virtio-tablet-pci \\"
echo "        -vga none -display vnc=:1"
echo "    (OVMF_VARS.fd = a writable copy of /usr/share/OVMF/OVMF_VARS_4M.fd)"
