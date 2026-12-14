/* source.h - source-image discovery for the installer (decision A).
 *
 * The install source is an Ubuntu Core disk image (plain .img or .img.xz)
 * living under /images/ on the USB stick's data partition. The appliance
 * has no udev/systemd, so discovery is done by the binary itself:
 *
 *   1. An explicit path from the kernel command line (coreinst.image=...,
 *      passed through as an environment variable by the init /init).
 *   2. A test-hook directory (CORE_IMAGE_DIR) — scans <dir> for .img and .img.xz files.
 *   3. A mount-scan: enumerate block partitions from sysfs, create device
 *      nodes (mknod), try read-only ext4/vfat mounts, and look for
 *      /images/ for .img and .img.xz files. The boot disk is never mounted.
 *
 * The first match wins; .img and .img.xz are both accepted (xz is decoded
 * inline at write time, see xzstream.h).
 */

#ifndef SOURCE_H
#define SOURCE_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
	char path[256];    /* full path to the image file on the (mounted) stick */
	char name[128];    /* basename, for display */
	uint64_t bytes;    /* file size on the stick (compressed if .xz) */
	uint64_t uncompressed_bytes; /* DECOMPRESSED image size (what must fit on
				      * the target); 0 if unknown or not xz. For
				      * .xz this is read from the block header
				      * without decoding (best-effort). */
	bool is_xz;        /* true if the file is xz-compressed */
	char mountpoint[128]; /* where the containing partition is mounted ("" if
			       * the path was given directly, not discovered) */
	char mount_device[64]; /* the block device mounted at mountpoint (e.g.
				* /dev/vda2); "" if not discovered via mount-scan */
} core_source_t;

/**
 * Discover the install source image.
 *
 * Returns true and fills *out on success; false if no image was found
 * (the UI then shows an error state).
 *
 * Test hooks (debug builds):
 *   CORE_SOURCE_IMAGE=/path   use this exact file (skip discovery)
 *   CORE_IMAGE_DIR=/path      scan <path>/.img or .img.xz (skip mount-scan)
 */
bool core_source_discover(core_source_t * out);

/** True if path ends in .xz and has the xz magic. */
bool core_source_is_xz(const char * path);

/**
 * Unmount the partition a discovered source image lives on (if any).
 *
 * Call this once the install write has finished and the source image is no
 * longer being read, so the install media (USB stick / SD card) can be
 * removed safely: leaving the data partition mounted while the media is
 * pulled would give the kernel a live mount on a vanished block device
 * (I/O errors / hangs / warnings). Idempotent and safe to call when the
 * source was not discovered via mount-scan (mountpoint == "").
 */
void core_source_unmount(core_source_t * src);

#endif /* SOURCE_H */
