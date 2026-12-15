#!/bin/bash
# 99z-core-installer dracut module (M5, DESIGN.md section 4).
#
# Turns a dracut initrd into the core-installer appliance: the installer
# binary becomes /init (PID 1, decision B). The module sorts after 80base,
# so it REPLACES the stock /init with our own appliance init.
#
# Only used when explicitly requested:
#   dracut --add-drivers ... --add 99z-core-installer ...
# (check() returns 255 => "usable, but never auto-selected").

# called by dracut
check() {
    # Module is only pulled in via --add; never auto-selected.
    return 255
}

# called by dracut
depends() {
    # base provides /proc,/sys,/dev mounts, dracut-lib.sh and the module
    # loader; busybox gives us a shell for the emergency fallback. NOTE:
    # dracut resolves dependency names with the leading two digits
    # stripped, so "80base" is addressed as "base" and "81busybox" as
    # "busybox". Ordering is still by directory name (80 < 81 < 99).
    echo "base busybox"
    return 0
}

# called by dracut: kernel modules the appliance needs.
#
# The list mirrors DESIGN.md section 4 plus the virtio-gpu chain proven in
# the nested-QEMU harness. Modules that are built into the kernel (=y) are
# silently skipped by instmods (-o), so the list is safe across kernels.
installkernel() {
    # Only =m modules; built-in (=y) entries are skipped by instmods. Do NOT
    # add broad transport modules like `hid` - dracut would reverse-resolve
    # and pull in every hid-* device driver (~150 modules). Forward deps
    # (usbhid -> hid) are resolved automatically.
    hostonly='' instmods \
        drm drm_kms_helper \
        virtio_gpu virtio_input usbhid hid hid-generic usbkbd usbmouse \
        usb_storage uas nvme ahci libahci \
        mmc_block sdhci sdhci-pci sdhci-acpi sdhci-pltfm \
        vfat nls_ascii ext4
    return 0
}

# called by dracut: userspace payload.
install() {
    local _bin="${CORE_INSTALLER_BIN:-}"

    # Locate the installer binary: explicit override, else the build tree,
    # else $PATH.
    if [[ -z "$_bin" ]]; then
        for _cand in \
            "${dracutsysrootdir}${PWD}/build/bin/core-installer" \
            "${PWD}/build/bin/core-installer"; do
            [[ -x "$_cand" ]] && _bin="$_cand" && break
        done
    fi
    [[ -z "$_bin" ]] && _bin=$(command -v core-installer) || true
    [[ -n "$_bin" && -x "$_bin" ]] \
        || dfatal "core-installer binary not found (set CORE_INSTALLER_BIN)"

    # The appliance init (replaces 80base's /init, which sorts earlier).
    # inst() skips existing destinations, so remove first.
    rm -f "${initdir}/init"
    inst_script "$moddir/init.sh" "/init"

    # The installer itself, with its shared-library closure (dynamic glibc,
    # decision E).
    inst "$_bin" "/bin/core-installer"

    # /images is where the stick's data partition gets mounted for source
    # discovery (decision A); source.c also mount-scans, but the mountpoint
    # must exist either way.
    mkdir -m 0755 -p "${initdir}/images"

    return 0
}
