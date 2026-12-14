/* disks.c - block-device enumeration from sysfs (M3).
 *
 * Appliance context (decision B): no systemd/udev, so everything comes
 * straight from sysfs:
 *   - candidates: /sys/block/<name> with size > 0
 *   - partitions: a 'partition' file in the directory marks a partition
 *   - virtual devices: loop/ram/zram/dm-/sr prefixes (and size-0 entries)
 *   - optical drives: SCSI device type 5 (CD/DVD), or read-only devices
 *   - model: device/model (NVMe), else device/vendor + device/model (SCSI/SATA)
 *   - boot disk: the device the root filesystem is mounted from, resolved
 *     by matching the root's major:minor against sysfs 'dev' files
 *     (works without /dev/disk symlinks).
 *
 * Test hooks: CORE_FAKE_SYSFS=/path (alternate sysfs root),
 * CORE_SHOW_ALL_DISKS=1 (keep the boot disk in the list).
 */

#include "disks.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define SYSFS_BLOCK "/sys/block"

/* Minimum capacity for a candidate install target. A Ubuntu Core image is
 * hundreds of MB compressed / GBs uncompressed, so anything smaller is never
 * a valid target — this filters out tiny cloud-init/seed/config disks (which
 * report a small but NONZERO size, so the plain ==0 check misses them).
 * 16 MiB is far above any seed disk and far below any real target. */
#define MIN_TARGET_BYTES (16ULL * 1024 * 1024)

/*---- small sysfs helpers ------------------------------------------------*/

/* Read the first line of a sysfs file; returns false if unreadable. */
static bool read_line(const char * path, char * buf, size_t buflen)
{
	FILE * f = fopen(path, "r");
	if(f == NULL) return false;
	if(fgets(buf, (int)buflen, f) == NULL) {
		fclose(f);
		return false;
	}
	fclose(f);
	/* strip trailing newline */
	size_t n = strlen(buf);
	while(n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = '\0';
	return true;
}

static bool read_u64(const char * path, uint64_t * out)
{
	char buf[64];
	if(!read_line(path, buf, sizeof(buf))) return false;
	char * end = NULL;
	unsigned long long v = strtoull(buf, &end, 10);
	if(end == buf) return false;
	*out = (uint64_t)v;
	return true;
}

static bool path_exists(const char * path)
{
	struct stat st;
	return stat(path, &st) == 0;
}

/* Trim leading/trailing whitespace in place (sysfs model strings are
 * right-padded, e.g. "QEMU HARDDISK    "). */
static void trim(char * s)
{
	char * start = s;
	while(*start && isspace((unsigned char)*start)) start++;
	if(start != s) memmove(s, start, strlen(start) + 1);
	size_t n = strlen(s);
	while(n > 0 && isspace((unsigned char)s[n - 1])) s[--n] = '\0';
}

/*---- virtual-device filter ----------------------------------------------*/

static bool is_virtual_name(const char * name)
{
	/* Loop/backing-file devices, other virtual block devices, and optical
	 * drives are never install targets. */
	return strncmp(name, "loop", 4) == 0
	    || strncmp(name, "ram", 3) == 0
	    || strncmp(name, "zram", 4) == 0
	    || strncmp(name, "dm-", 3) == 0
	    || strncmp(name, "sr", 2) == 0;   /* SCSI CD/DVD (sr0, sr1, ...) */
}

/* True for optical drives: SCSI device type 5 (CD/DVD) is authoritative;
 * the 'ro' flag and the sr* name are fallbacks for odd topologies. */
static bool is_optical(const char * base)
{
	char p[320];
	snprintf(p, sizeof(p), "%s/device/type", base);
	uint64_t type = 0;
	if(read_u64(p, &type) && type == 5) return true;

	snprintf(p, sizeof(p), "%s/ro", base);
	uint64_t ro = 0;
	if(read_u64(p, &ro) && ro != 0) return true;

	return false;
}

/*---- model --------------------------------------------------------------*/

/* Best-effort device model from sysfs. NVMe exposes device/model; SCSI/SATA
 * expose vendor + model (concatenated). Falls back to "" (row then shows
 * just the /dev node). */
static void get_model(const char * base, char * out, size_t outlen)
{
	out[0] = '\0';
	char p[128];

	snprintf(p, sizeof(p), "%s/device/model", base);
	if(read_line(p, out, outlen)) {
		trim(out);
		if(out[0] != '\0') return;
	}

	char vendor[64] = "";
	snprintf(p, sizeof(p), "%s/device/vendor", base);
	if(read_line(p, vendor, sizeof(vendor))) {
		trim(vendor);
		snprintf(p, sizeof(p), "%s/device/model", base);
		char model[64] = "";
		if(read_line(p, model, sizeof(model))) {
			trim(model);
			if(vendor[0] != '\0' && model[0] != '\0') {
				snprintf(out, outlen, "%s %s", vendor, model);
			} else if(model[0] != '\0') {
				snprintf(out, outlen, "%s", model);
			} else {
				snprintf(out, outlen, "%s", vendor);
			}
			trim(out);
			return;
		}
	}
}

/*---- boot-disk detection ------------------------------------------------*/

/* Like resolve_to_whole_disk but starts from a device NAME (basename of a
 * /dev path) instead of a major:minor. */
static bool resolve_to_whole_disk_from_name(const char * sysfs_block,
					    const char * part_name,
					    char * name, size_t namelen)
{
	/* Prefer the sysfs parent walk: <sysfs_block>/<part>/../.. */
	char up[320];
	snprintf(up, sizeof(up), "%s/%s/../..", sysfs_block, part_name);
	char diskpath[288];
	if(realpath(up, diskpath)) {
		const char * base = strrchr(diskpath, '/');
		base = base ? base + 1 : diskpath;
		if(base[0] != '\0' && !isdigit((unsigned char)base[0])) {
			snprintf(name, namelen, "%.31s", base);
			return true;
		}
	}
	/* Fallback: strip trailing partition digits (+ optional 'p'). */
	snprintf(name, namelen, "%.31s", part_name);
	size_t len = strlen(name);
	if(len >= 2 && isdigit((unsigned char)name[len - 1])) {
		while(len > 0 && isdigit((unsigned char)name[len - 1])) name[--len] = '\0';
		if(len >= 2 && name[len - 1] == 'p' && isdigit((unsigned char)name[len - 2])) {
			name[--len] = '\0';
		}
	}
	return name[0] != '\0';
}

bool core_disk_whole_name(const char * dev, char * name, size_t namelen)
{
	if(dev == NULL || name == NULL || namelen == 0) return false;
	/* Accept a full /dev path or a bare kernel name; use the basename. */
	const char * base = strrchr(dev, '/');
	base = base ? base + 1 : dev;
	if(base[0] == '\0') return false;

	const char * sysfs_block = SYSFS_BLOCK;
	const char * fake = getenv("CORE_FAKE_SYSFS");
	if(fake != NULL && fake[0] != '\0') {
		static char p[288];
		snprintf(p, sizeof(p), "%s/block", fake);
		sysfs_block = p;
	}
	return resolve_to_whole_disk_from_name(sysfs_block, base, name, namelen);
}

/* Find the kernel name of the block device the root filesystem lives on.
 * Returns false if it cannot be determined (then nothing is hidden). */
static bool find_boot_disk(char * name, size_t namelen)
{
	const char * sysfs_block = SYSFS_BLOCK;
	const char * fake = getenv("CORE_FAKE_SYSFS");
	if(fake != NULL && fake[0] != '\0') {
		static char p[288];
		snprintf(p, sizeof(p), "%s/block", fake);
		sysfs_block = p;
	}

	/* Parse /proc/mounts for the root entry. The device field is a PATH
	 * (e.g. /dev/nvme1n1p1), not a major:minor, so resolve the path's
	 * basename to a whole-disk name directly. */
	FILE * f = fopen("/proc/mounts", "r");
	if(f == NULL) return false;
	char line[512];
	bool found = false;
	while(fgets(line, sizeof(line), f) != NULL) {
		/* format: <device> <mountpoint> <fstype> ... */
		char dev[128], mnt[128];
		if(sscanf(line, "%127s %127s", dev, mnt) != 2) continue;
		if(strcmp(mnt, "/") != 0) continue;
		/* Only real block-device paths (/dev/...) qualify; skip rootfs/tmpfs/etc. */
		if(strncmp(dev, "/dev/", 5) != 0) continue;
		const char * base = strrchr(dev, '/');
		base = base ? base + 1 : dev;
		if(base[0] == '\0') continue;

		/* If it is already a whole disk in sysfs, use it. */
		char probe[320];
		snprintf(probe, sizeof(probe), "%.255s/%.31s/partition", sysfs_block, base);
		if(!path_exists(probe)) {
			snprintf(probe, sizeof(probe), "%.255s/%.31s/size", sysfs_block, base);
			uint64_t sz = 0;
			if(read_u64(probe, &sz) && sz > 0) {
				snprintf(name, namelen, "%.31s", base);
				found = true;
				break;
			}
		}
		/* Otherwise it is a partition (or unknown): strip to whole disk. */
		if(resolve_to_whole_disk_from_name(sysfs_block, base, name, namelen)) {
			found = true;
			break;
		}
	}
	fclose(f);
	return found;
}

bool core_boot_disk_name(char * name, size_t namelen)
{
	return find_boot_disk(name, namelen);
}

bool core_disk_fits(const core_disk_t * disk, uint64_t image_bytes)
{
	if(disk == NULL) return false;
	/* An unknown image size (0) must never hide disks. */
	if(image_bytes == 0) return true;
	return disk->bytes >= image_bytes;
}


/*---- public API ---------------------------------------------------------*/

int core_disks_enumerate(core_disk_t * out, size_t max_disks,
			 const char * exclude_disk)
{
	if(out == NULL || max_disks == 0) return 0;

	const char * sysfs_block = SYSFS_BLOCK;
	const char * fake = getenv("CORE_FAKE_SYSFS");
	if(fake != NULL && fake[0] != '\0') {
		static char p[288];
		snprintf(p, sizeof(p), "%s/block", fake);
		sysfs_block = p;
	}

	bool show_all = false;
	const char * show_all_env = getenv("CORE_SHOW_ALL_DISKS");
	if(show_all_env != NULL && atoi(show_all_env) != 0) show_all = true;

	char boot_name[32] = "";
	bool have_boot = false;
	if(!show_all) {
		have_boot = find_boot_disk(boot_name, sizeof(boot_name));
	}

	int count = 0;
	DIR * d = opendir(sysfs_block);
	if(d == NULL) return 0;

	struct dirent * ent;
	while((ent = readdir(d)) != NULL && (size_t)count < max_disks) {
		const char * name = ent->d_name;
		if(name[0] == '.') continue;
		if(is_virtual_name(name)) continue;

		char base[288];
		snprintf(base, sizeof(base), "%.255s/%.31s", sysfs_block, name);

		/* Partitions carry a 'partition' file; whole disks do not. */
		char p[320];
		snprintf(p, sizeof(p), "%s/partition", base);
		if(path_exists(p)) continue;

		/* Optical drives (DVD/BD) are not install targets. */
		if(is_optical(base)) continue;

		uint64_t sectors = 0;
		snprintf(p, sizeof(p), "%s/size", base);
		if(!read_u64(p, &sectors)) continue;
		/* Skip empty and too-small devices (seed/config disks). */
		uint64_t bytes = sectors * 512ULL;
		if(bytes < MIN_TARGET_BYTES) continue;

		/* Hide the disk we booted from, and the caller-supplied exclude
		 * disk (the install stick in the appliance case - see disks.h).
		 * CORE_SHOW_ALL_DISKS=1 reveals everything for testing. */
		if(!show_all) {
			if(have_boot && strcmp(name, boot_name) == 0) continue;
			if(exclude_disk != NULL && exclude_disk[0] != '\0' &&
			   strcmp(name, exclude_disk) == 0) continue;
		}

		core_disk_t * dk = &out[count];
		memset(dk, 0, sizeof(*dk));
		snprintf(dk->name, sizeof(dk->name), "%.31s", name);
		snprintf(dk->path, sizeof(dk->path), "/dev/%.31s", name);

		get_model(base, dk->model, sizeof(dk->model));

		snprintf(p, sizeof(p), "%s/removable", base);
		uint64_t rem = 0;
		dk->removable = read_u64(p, &rem) && rem != 0;

		/* sysfs 'size' is in 512-byte sectors (already computed above). */
		dk->bytes = bytes;
		count++;
	}
	closedir(d);

	/* Stable order: sort by device name (insertion sort, tiny array). */
	for(int i = 1; i < count; i++) {
		core_disk_t key = out[i];
		int j = i - 1;
		while(j >= 0 && strcmp(out[j].name, key.name) > 0) {
			out[j + 1] = out[j];
			j--;
		}
		out[j + 1] = key;
	}

	return count;
}

char * core_fmt_size(uint64_t bytes, char * buf, size_t buflen)
{
	if(buflen == 0) return buf;
	/* Use decimal GB (as disk vendors and GNOME Disks do): 1 GB = 1e9 bytes. */
	if(bytes >= 1000ULL * 1000ULL * 1000ULL) {
		/* One decimal for < 100 GB, none above (keeps rows compact). */
		if(bytes < 100ULL * 1000ULL * 1000ULL * 1000ULL) {
			snprintf(buf, buflen, "%.1f GB", (double)bytes / 1e9);
	 } else {
			snprintf(buf, buflen, "%.0f GB", (double)bytes / 1e9);
		}
	} else if(bytes >= 999500ULL) {
		/* >= ~1000 KB rounds to 1.0 MB; use the MB tier to avoid a
		 * "1000 KB" display. */
		snprintf(buf, buflen, "%.1f MB", (double)bytes / 1e6);
	} else if(bytes >= 1000ULL) {
		/* Sub-MB sizes (e.g. a highly-compressed xz) must not round to
		 * "0 MB" — show KB instead. */
		snprintf(buf, buflen, "%.0f KB", (double)bytes / 1e3);
	} else {
		snprintf(buf, buflen, "%llu B", (unsigned long long)bytes);
	}
	return buf;
}
