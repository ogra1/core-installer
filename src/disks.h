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
 * Test hooks (debug builds):
 *   CORE_FAKE_SYSFS=/path   read <path>/block instead of /sys/block
 *   CORE_SHOW_ALL_DISKS=1   do not hide the boot disk
 */
int core_disks_enumerate(core_disk_t * out, size_t max_disks);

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

#endif /* DISKS_H */
