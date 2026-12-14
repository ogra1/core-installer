/* disks.h - block-device enumeration for the target-disk list (M3).
 *
 * Reads /sys/block directly (no udev/systemd, per appliance decision B).
 * Whole disks only: partitions, loop/ram/zram/dm devices and size-0
 * entries are filtered out, and so is the disk the installer itself booted
 * from (its root filesystem's backing device), so the running system can
 * never be offered as an install target.
 */

#ifndef DISKS_H
#define DISKS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
	char name[32];     /* kernel device name, e.g. "nvme0n1" */
	char path[64];     /* /dev node, e.g. "/dev/nvme0n1" */
	char model[64];    /* trimmed device model, "" if unknown */
	uint64_t bytes;    /* capacity in bytes */
	bool removable;    /* sysfs 'removable' flag (USB sticks etc.) */
} core_disk_t;

#define CORE_MAX_DISKS 32

/**
 * Enumerate candidate install-target disks.
 *
 * Returns the number of disks written into out[] (max max_disks, <= 0 on
 * error). Disks are sorted by device name.
 *
 * `exclude_disk` is a whole-disk kernel name (e.g. "sda") that must NOT be
 * offered as a target, or NULL/"" for none. The appliance uses this to hide
 * the install stick: in the initrd there is no root block device, so
 * find_boot_disk() cannot detect the boot disk; the caller instead passes the
 * disk holding the discovered source image (which IS the install stick).
 *
 * Test hooks (debug builds):
 *   CORE_FAKE_SYSFS=/path   read <path>/block instead of /sys/block
 *   CORE_SHOW_ALL_DISKS=1   do not hide the boot disk
 */
int core_disks_enumerate(core_disk_t * out, size_t max_disks,
			 const char * exclude_disk);

/**
 * Resolve a block-device path or kernel name (e.g. "/dev/vda2", "nvme0n1p1")
 * to its WHOLE-disk kernel name (e.g. "vda", "nvme0n1"). Used to identify the
 * disk holding the install source so it can be excluded from the target list.
 * Returns true on success (name filled), false if it cannot be resolved.
 */
bool core_disk_whole_name(const char * dev, char * name, size_t namelen);

/**
 * Human-readable capacity, e.g. "465 GB", "500.1 GB", "29.7 GB".
 * Writes into buf; returns buf.
 */
char * core_fmt_size(uint64_t bytes, char * buf, size_t buflen);

/**
 * Kernel name of the disk the running system booted from (the root
 * filesystem's backing whole disk), e.g. "nvme1n1". Used by the source
 * discovery to avoid mounting the boot disk. Returns false if it cannot be
 * determined (then the caller should not skip anything).
 */
bool core_boot_disk_name(char * name, size_t namelen);

/**
 * True if `disk` is large enough to hold an image of `image_bytes` bytes.
 * Used to filter out target disks too small for the discovered source image
 * (e.g. cloud-init seed disks). Returns true if image_bytes is 0 (unknown),
 * so an unknown image size never hides disks.
 */
bool core_disk_fits(const core_disk_t * disk, uint64_t image_bytes);

#endif /* DISKS_H */
