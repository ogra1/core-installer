#!/bin/bash
# build-image.sh - assemble the bootable Ubuntu Core install stick (M6).
#
# Produces a raw GPT disk image (DESIGN.md section 2):
#   p1: ESP,  FAT32, sized   - shim + signed GRUB + /boot/vmlinuz + initrd
#   p2: data, EXT4, rest     - /images/<core-image>.img[.xz]  (the source)
#
# UEFI-only (decision C) and SECURE-BOOT capable: the ESP carries Ubuntu's
# pre-signed shim + signed GRUB (no custom signing, no MOK enrollment), with
# our config at the hardwired EFI/ubuntu/grub.cfg. GRUB boots the kernel +
# our dracut appliance initrd; the initrd's /init (core-installer) then
# mount-scans for the source image under /images/ (decision A).
#
# Usage:
#   scripts/build-image.sh [options]
#     --initrd PATH     dracut initrd (default: build/initrd.img)
#     --kernel PATH     kernel image (default: /boot/vmlinuz-<CORE_KVER or
#                       uname -r>)
#     --image PATH      Core image (.img/.img.xz) to place in /images/
#                       (REQUIRED - the stick is useless without a source)
#     --size MiB        total image size (default: auto-sized from --image:
#                       ESP (kernel+initrd+bootloaders+headroom, min 64 MiB)
#                       + image size + 64 MiB headroom + 8 MiB)
#     --out PATH        output image (default: build/core-installer-stick.img)
#
# Requires (all in Ubuntu 26.04 archive): sgdisk dosfstools e2fsprogs
# mtools shim-signed grub-efi-amd64-signed. Run as root (loop mounts + mkfs).

set -euo pipefail

SRC_DIR="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${SRC_DIR}/build"

INITRD="${BUILD_DIR}/initrd.img"
KERNEL=""
IMAGE=""
SIZE_MIB=0            # 0 = auto-size from the source image (see below)
OUT="${BUILD_DIR}/core-installer-stick.img"
DATA_LABEL="COREDATA"
ESP_LABEL="COREESP"
ESP_MIB=0             # ESP size; computed below from kernel+initrd+bootloaders
NO_BUILD=0
INITRD_EXPLICIT=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --initrd)   INITRD="$2"; INITRD_EXPLICIT=1; shift 2 ;;
        --kernel)   KERNEL="$2"; shift 2 ;;
        --image)    IMAGE="$2"; shift 2 ;;
        --size)     SIZE_MIB="$2"; shift 2 ;;  # explicit total size (MiB)
        --out)      OUT="$2"; shift 2 ;;
        --no-build) NO_BUILD=1; shift ;;
        *) echo "unknown option: $1" >&2; exit 1 ;;
    esac
done

# ---- 0. Ensure the installer binary + initrd are up to date --------------
# By default, rebuild the app + dracut initrd first so the stick always
# carries the CURRENT installer (avoids testing a stale initrd). Skip with
# --no-build, or when an explicit --initrd is given (user manages it).
if [[ "$NO_BUILD" != 1 && "$INITRD_EXPLICIT" != 1 ]]; then
    echo "==> building installer + initrd (scripts/build.sh; --no-build to skip)"
    "${SRC_DIR}/scripts/build.sh" || {
        echo "FATAL: scripts/build.sh failed" >&2; exit 1; }
fi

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

# ---- Resolve kernel + Secure Boot bootloader paths ----------------------
# (Moved up so the ESP can be sized from the real file sizes below.)
if [[ -z "$KERNEL" ]]; then
    KVER="${CORE_KVER:-$(uname -r)}"
    for cand in "/boot/vmlinuz-${KVER}" "/boot/vmlinuz"; do
        [[ -f "$cand" ]] && KERNEL="$cand" && break
    done
fi
[[ -n "$KERNEL" && -f "$KERNEL" ]] || {
    echo "FATAL: kernel not found (set --kernel or CORE_KVER)" >&2; exit 1; }

# Secure Boot: Ubuntu's PRE-SIGNED shim + signed GRUB (no custom signing,
# no MOK enrollment). shimx64.efi.signed.latest is signed by
# Microsoft+Canonical (trusted in every UEFI firmware db); the signed
# grubx64.efi is signed by Canonical. The signed GRUB looks for its config
# at the HARDWIRED path EFI/ubuntu/grub.cfg on the ESP.
SHIM_EFI="/usr/lib/shim/shimx64.efi.signed.latest"
SIGNED_GRUB_EFI="/usr/lib/grub/x86_64-efi-signed/grubx64.efi.signed"
[[ -f "$SHIM_EFI" ]] || {
    echo "FATAL: signed shim not found: $SHIM_EFI" >&2
    echo "       Install it: sudo apt install shim-signed" >&2
    exit 1; }
[[ -f "$SIGNED_GRUB_EFI" ]] || {
    echo "FATAL: signed GRUB not found: $SIGNED_GRUB_EFI" >&2
    echo "       Install it: sudo apt install grub-efi-amd64-signed" >&2
    exit 1; }

# ---- Size the ESP from the real kernel + initrd + bootloader sizes -------
# The ESP holds: vmlinuz + initrd.img + shim (BOOTX64.EFI) + the signed GRUB
# (twice: EFI/ubuntu/ and EFI/BOOT/) + grub.cfg. The initrd in particular
# grows with the driver set, so a fixed 64 MiB ESP can overflow (it did with
# a 41 MiB initrd + 17 MiB kernel). Compute it, with FAT32 headroom, min 64.
ESP_CONTENT_BYTES=$(( $(stat -c %s "$KERNEL") + $(stat -c %s "$INITRD") \
                   + $(stat -c %s "$SHIM_EFI") + 2 * $(stat -c %s "$SIGNED_GRUB_EFI") ))
ESP_CONTENT_MIB=$(( (ESP_CONTENT_BYTES + 1048575) / 1048576 ))
# x1.5 for FAT32 cluster/FAT-table overhead + 8 MiB slack; floor at 64 MiB.
ESP_MIB=$(( ESP_CONTENT_MIB * 3 / 2 + 8 ))
[[ "$ESP_MIB" -ge 64 ]] || ESP_MIB=64
echo "==> ESP sized: ${ESP_CONTENT_MIB} MiB content (kernel+initrd+shim+grub) => ${ESP_MIB} MiB partition"

# ---- Auto-size the stick from the source image (unless --size given) ----
# The data partition holds the source image AS-IS (a .xz stays compressed),
# so it only needs to fit the COMPRESSED file. Size = ESP + image + headroom,
# rounded up to whole MiB. This lets a small stick (e.g. an old 1 GB one)
# carry a heavily-compressed Core image instead of demanding a fixed 4 GB.
if [[ "$SIZE_MIB" == 0 ]]; then
    IMG_BYTES=$(stat -c %s "$IMAGE")
    IMG_MIB=$(( (IMG_BYTES + 1048575) / 1048576 ))   # round up to MiB
    # +64 MiB headroom for the EXT4 filesystem overhead + README + slack.
    DATA_MIB=$(( IMG_MIB + 64 ))
    # +8 MiB for the GPT headers / partition alignment / protective MBR.
    SIZE_MIB=$(( ESP_MIB + DATA_MIB + 8 ))
    echo "==> auto-sized: image ${IMG_MIB} MiB + ${DATA_MIB} MiB data + ESP => ${SIZE_MIB} MiB total"
fi
[[ "$SIZE_MIB" -ge $(( ESP_MIB + 16 )) ]] || {
    echo "FATAL: computed size ${SIZE_MIB} MiB is too small (ESP alone is ${ESP_MIB})" >&2
    exit 1
}

WORK="$(mktemp -d /tmp/coreinst-stick.XXXXXX)"
MNT_ESP="$WORK/esp"
MNT_DATA="$WORK/data"
LOOP=""

# Unmount + detach every loop device backed by the given image file
# (whole-disk AND the partition loop devices that --partscan creates).
# Used both for pre-flight cleaning of stale devices from crashed runs and
# in cleanup. A loop that is still MOUNTED cannot be detached (EBUSY), so we
# unmount anything mounted on the loop or its partitions first.
detach_loops_for() {
    local img="$1" lp dev mp
    # `losetup -j IMG` lists loop devices backed by IMG (incl. partitions).
    for lp in $(losetup -j "$img" 2>/dev/null | cut -d: -f1); do
        # Unmount any filesystem mounted on this loop or its partitions
        # (a mounted loop cannot be detached: EBUSY). findmnt -S matches the
        # source device; loop over partitions loop0p1..loop0p8.
        for dev in "$lp" "${lp}p1" "${lp}p2" "${lp}p3" "${lp}p4" \
                   "${lp}p5" "${lp}p6" "${lp}p7" "${lp}p8"; do
            [[ -b "$dev" ]] || continue
            mp=$(findmnt -rn -S "$dev" -o TARGET 2>/dev/null | head -1)
            [[ -n "$mp" ]] && { umount "$mp" 2>/dev/null || umount -l "$mp" 2>/dev/null; }
        done
        losetup -d "$lp" 2>/dev/null
    done
}

cleanup() {
    set +e
    # Unmount our mountpoints (lazy fallback if busy), then any loop backed
    # by the output image, then remove the work dir.
    umount "$MNT_ESP" 2>/dev/null || umount -l "$MNT_ESP" 2>/dev/null
    umount "$MNT_DATA" 2>/dev/null || umount -l "$MNT_DATA" 2>/dev/null
    [[ -n "$LOOP" ]] && losetup -d "$LOOP" 2>/dev/null
    detach_loops_for "$OUT"
    rm -rf "$WORK"
}
# EXIT covers normal exit + errors; INT/TERM/HUP ensure cleanup also runs if
# the build is interrupted (Ctrl-C, kill), so we never leave stale loops.
trap cleanup EXIT
trap 'cleanup; exit 130' INT
trap 'cleanup; exit 143' TERM
trap 'cleanup; exit 129' HUP

# ---- Pre-flight: clean stale loops/mounts from a previous (crashed) run --
# A prior interrupted run can leave loop devices + mounts pointing at $OUT,
# which would make mkfs prompt or fail. Detach them up front.
if losetup -j "$OUT" 2>/dev/null | grep -q .; then
    echo "==> pre-flight: detaching stale loop devices for $OUT"
    detach_loops_for "$OUT"
fi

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
sgdisk --new=1:0:+${ESP_MIB}MiB --typecode=1:ef00 \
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
# -F forces even if a stale filesystem signature is present (avoids the
# interactive "Proceed anyway?" prompt that would hang a non-tty build).
mkfs.ext4 -F -L "$DATA_LABEL" -q "$P2"

mkdir -p "$MNT_ESP" "$MNT_DATA"
mount "$P1" "$MNT_ESP"
mount "$P2" "$MNT_DATA"

#---- 3. Secure Boot bootloader (shim + signed GRUB) + grub.cfg -----------
# Layout (matches Ubuntu's own secure-boot removable media):
#   EFI/BOOT/BOOTX64.EFI   = signed shim (firmware trusts it via MS CA)
#   EFI/ubuntu/grubx64.efi = signed GRUB (shim trusts it via Canonical CA)
#   EFI/BOOT/grubx64.efi   = signed GRUB too (shim's removable-media
#                            fallback looks here; omitting it causes a
#                            "Failed to open \EFI\BOOT\grubx64.efi" loop)
#   EFI/ubuntu/grub.cfg    = OUR config. The signed GRUB has NO built-in
#                            prefix; it looks for its config at the
#                            HARDWIRED path EFI/ubuntu/grub.cfg. (This is
#                            why a custom grub-mkimage GRUB was unnecessary.)
# Do NOT place fbx64.efi/mmx64.efi next to the shim: shim would pick the
# fallback loader (alphabetical) instead of the real GRUB -> reset loop.
echo "==> writing EFI/ubuntu/grub.cfg"
mkdir -p "$MNT_ESP/EFI/BOOT" "$MNT_ESP/EFI/ubuntu" "$MNT_ESP/boot"
# No menu: boot straight into the installer. timeout=0 makes GRUB execute
# the default entry immediately without displaying/waiting on a menu. The
# serial-console entry is kept as a fallback for headless/debug boots.
cat > "$MNT_ESP/EFI/ubuntu/grub.cfg" <<EOF
set timeout=0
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

echo "==> installing signed shim + signed GRUB (Secure Boot, no enrollment)"
cp "$SHIM_EFI"       "$MNT_ESP/EFI/BOOT/BOOTX64.EFI"
cp "$SIGNED_GRUB_EFI" "$MNT_ESP/EFI/ubuntu/grubx64.efi"
cp "$SIGNED_GRUB_EFI" "$MNT_ESP/EFI/BOOT/grubx64.efi"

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
echo "    Boot in QEMU/OVMF (UEFI, Secure Boot) with:"
echo "      qemu-system-x86_64 -enable-kvm -m 1024 -smp 2 -machine q35 \\"
echo "        -drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.secboot.fd \\"
echo "        -drive if=pflash,format=raw,file=OVMF_VARS.ms.fd \\"
echo "        -drive file=$OUT,format=raw,if=virtio \\"
echo "        -device virtio-gpu-pci,xres=1280,yres=800 \\"
echo "        -device virtio-keyboard-pci -device virtio-tablet-pci \\"
echo "        -vga none -display vnc=:1"
echo "    NOTE: use the .ms.fd OVMF_VARS (Microsoft CA enrolled) so Secure"
echo "    Boot trusts the shim; plain OVMF_VARS_4M.fd will NOT boot it."
echo "    (OVMF_VARS.ms.fd = a writable copy of /usr/share/OVMF/OVMF_VARS_4M.ms.fd)"
