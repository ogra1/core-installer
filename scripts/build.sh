#!/bin/bash
# build.sh - build core-installer and its dracut appliance initrd (M5).
#
# Usage:
#   scripts/build.sh              # Debug build + initrd (build/initrd.img)
#   scripts/build.sh --release    # Release build
#   scripts/build.sh --no-initrd  # binary only
#
# Environment:
#   CORE_INSTALLER_BIN  path to a prebuilt binary (skips cmake build)
#
# Output:
#   build/bin/core-installer   the installer binary
#   build/initrd.img           dracut initrd with the binary as /init

set -euo pipefail

SRC_DIR="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${SRC_DIR}/build"
MODULE_DIR="${SRC_DIR}/dracut/modules.d/99z-core-installer"

BUILD_TYPE=Debug
WITH_INITRD=1
for arg in "$@"; do
    case "$arg" in
        --release)   BUILD_TYPE=Release ;;
        --debug)     BUILD_TYPE=Debug ;;
        --no-initrd) WITH_INITRD=0 ;;
        *) echo "unknown option: $arg" >&2; exit 1 ;;
    esac
done

#---- 1. binary -------------------------------------------------------------
if [[ -n "${CORE_INSTALLER_BIN:-}" ]]; then
    echo "==> using prebuilt binary: ${CORE_INSTALLER_BIN}"
    BIN="${CORE_INSTALLER_BIN}"
else
    echo "==> cmake configure (${BUILD_TYPE})"
    cmake -S "${SRC_DIR}" -B "${BUILD_DIR}" -G Ninja \
        -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" > /dev/null
    echo "==> cmake build"
    cmake --build "${BUILD_DIR}" -j"$(nproc)"
    BIN="${BUILD_DIR}/bin/core-installer"
fi
[[ -x "$BIN" ]] || { echo "FATAL: binary missing: $BIN" >&2; exit 1; }
echo "==> binary: $BIN ($(du -h "$BIN" | cut -f1))"

[[ "$WITH_INITRD" == 1 ]] || exit 0

#---- 2. dracut initrd ------------------------------------------------------
# Preflight: the dracut *command* + module library live in the dracut-core
# package; dracut-install alone only ships the dracut-install binary.
if ! command -v dracut > /dev/null 2>&1; then
    echo "FATAL: 'dracut' not found. Install the full dracut package:" >&2
    echo "         sudo apt install dracut" >&2
    echo "       (dracut-install alone is not enough - it lacks /usr/bin/dracut" >&2
    echo "        and /usr/lib/dracut/modules.d)." >&2
    exit 1
fi

# Kernel version whose module tree to bundle. Defaults to the running
# kernel; override with CORE_KVER when building for a different kernel
# (e.g. the kernel that will actually boot the stick).
KVER="${CORE_KVER:-$(uname -r)}"
[[ -d "/lib/modules/${KVER}" ]] \
    || { echo "FATAL: no module tree for kernel ${KVER} (set CORE_KVER)" >&2; exit 1; }

# Kernel modules the appliance needs (mirrors the module's installkernel()).
# Built-in (=y) entries are skipped silently by dracut.
DRIVERS="drm drm_kms_helper drm_buddy drm_exec drm_suballoc_helper \
drm_gpuvm drm_ttm_helper drm_vram_helper drm_dma_helper \
virtio virtio_ring virtio_pci virtio_gpu virtio_input \
usbhid hid hid-generic xhci_pci ehci_pci uhci_hcd \
ahci sd_mod usb_storage nvme vfat nls_ascii ext4"

OUT="${BUILD_DIR}/initrd.img"
rm -f "$OUT"

# dracut only loads modules from /usr/lib/dracut/modules.d, so install our
# in-tree module there (idempotent).
INSTALL_MODDIR="/usr/lib/dracut/modules.d/99z-core-installer"
if [[ "$(readlink -f "$MODULE_DIR")" != "$(readlink -f "$INSTALL_MODDIR")" ]]; then
    echo "==> installing dracut module to ${INSTALL_MODDIR}"
    # The parent dir only exists with the full dracut package installed
    # (dracut-install alone ships just the dracut-install binary).
    mkdir -p "$(dirname "$INSTALL_MODDIR")"
    rm -rf "$INSTALL_MODDIR"
    cp -a "$MODULE_DIR" "$INSTALL_MODDIR"
fi

echo "==> dracut (kernel ${KVER})"
# --no-hostonly: generic initrd, no host-specific devices.
# --add z-core-installer: our appliance module (replaces /init). NOTE:
# dracut strips the leading two digits from module names, so the directory
# 99z-core-installer is addressed as "z-core-installer".
# --omit: keep the initrd minimal (no network/systemd-resolved bloat).
CORE_INSTALLER_BIN="$BIN" \
dracut --no-hostonly --force \
    --add-drivers "$DRIVERS" \
    --add z-core-installer \
    --omit "network systemd-networkd systemd-resolved" \
    --kver "$KVER" \
    "$OUT" 2>&1 | tail -5

[[ -f "$OUT" ]] || { echo "FATAL: dracut produced no $OUT" >&2; exit 1; }
echo "==> initrd: $OUT ($(du -h "$OUT" | cut -f1))"

#---- 3. sanity check -------------------------------------------------------
echo "==> initrd contents check:"
lsinitrd "$OUT" 2>/dev/null | grep -E ' (bin/core-installer|init|images)$|lib/modules/.*/(virtio_gpu|usbhid|ext4|vfat)\.ko' | head -12 \
    || echo "    (lsinitrd unavailable - skipping content check)"

echo "==> done."
