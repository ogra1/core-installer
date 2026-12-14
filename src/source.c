/* source.c - source-image discovery (decision A).
 *
 * See source.h for the discovery order. The mount-scan is the appliance
 * path (no udev): we enumerate partitions from sysfs, mknod their device
 * nodes, and try read-only ext4/vfat mounts until one yields an image under /images/.
 */

#include "source.h"
#include "disks.h"
#include "xzstream.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/mount.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#define IMAGE_DIR "/images"
#define MAX_CANDIDATES 64

/*---- helpers ------------------------------------------------------------*/

static bool has_suffix(const char * s, const char * suf)
{
	size_t ls = strlen(s), lf = strlen(suf);
	return ls >= lf && strcmp(s + ls - lf, suf) == 0;
}

bool core_source_is_xz(const char * path)
{
	/* Decide by CONTENT, not filename: sniff the xz magic (FD 37 7A 58 5A
	 * 00). A raw .img misnamed .xz, or an .xz named .img, is handled
	 * correctly either way. Falls back to false for unreadable files. */
	return core_xz_is_xz_file(path);
}

/* stat a file, returning its size; false if not a regular file. */
static bool file_size(const char * path, uint64_t * out)
{
	struct stat st;
	if(stat(path, &st) != 0 || !S_ISREG(st.st_mode)) return false;
	*out = (uint64_t)st.st_size;
	return true;
}

/* Scan dir for *.img / *.img.xz. Returns the first found (fills *out). */
static bool scan_dir(const char * dir, core_source_t * out)
{
	DIR * d = opendir(dir);
	if(d == NULL) return false;

	struct dirent * ent;
	bool found = false;
	while((ent = readdir(d)) != NULL) {
		const char * n = ent->d_name;
		bool is_img = has_suffix(n, ".img");
		bool is_xzimg = has_suffix(n, ".img.xz");
		if(!is_img && !is_xzimg) continue;

		char path[512];
		snprintf(path, sizeof(path), "%.255s/%.127s", dir, n);

		uint64_t sz = 0;
		if(!file_size(path, &sz)) continue;

		snprintf(out->path, sizeof(out->path), "%.255s", path);
		snprintf(out->name, sizeof(out->name), "%.127s", n);
		out->bytes = sz;
		/* is_xz reflects the actual file CONTENT (magic bytes), not the
		 * filename, so a misnamed image is still handled correctly. */
		out->is_xz = core_source_is_xz(path);
		/* For xz, read the decompressed size from the block header so
		 * the UI can check the image fits on the target disk. */
		out->uncompressed_bytes =
			out->is_xz ? core_xz_uncompressed_size(path) : sz;
		found = true;
		break;
	}
	closedir(d);
	return found;
}

/*---- device-node creation (no udev) -------------------------------------*/

/* Ensure /dev/<name> exists, creating it from the sysfs major:minor.
 * `sysfs_dir` is the partition's sysfs directory (e.g. /sys/block/vda/vda2),
 * which carries the 'dev' file with its major:minor. */
static bool ensure_dev_node(const char * sysfs_dir, const char * name)
{
	char devpath[64];
	snprintf(devpath, sizeof(devpath), "/dev/%.31s", name);
	if(access(devpath, F_OK) == 0) return true;

	char p[352];
	snprintf(p, sizeof(p), "%.300s/dev", sysfs_dir);
	FILE * f = fopen(p, "r");
	if(f == NULL) return false;
	int maj = 0, min = 0;
	if(fscanf(f, "%d:%d", &maj, &min) != 2) {
		fclose(f);
		return false;
	}
	fclose(f);
	/* Whole disks and partitions are block devices (S_IFBLK). */
	if(mknod(devpath, S_IFBLK | 0600, makedev(maj, min)) != 0) {
		/* EEXIST is fine (race); anything else is fatal for this node. */
		return false;
	}
	return true;
}

/*---- mount-scan ----------------------------------------------------------*/

/* Try to mount devpath read-only at mnt and look for an image under /images/.
 * Returns true if an image was found (fills *out, sets mountpoint). */
static bool try_mount_scan(const char * sysfs_dir, const char * part_name,
			   const char * mnt, core_source_t * out)
{
	char devpath[64];
	snprintf(devpath, sizeof(devpath), "/dev/%.31s", part_name);
	if(!ensure_dev_node(sysfs_dir, part_name)) return false;

	/* Try the filesystem types the stick data partition uses (DESIGN.md:
	 * vfat for the ESP, ext4 for the data partition). Read-only always. */
	static const char * fsts[] = { "ext4", "vfat", NULL };
	bool mounted = false;
	bool dbg = getenv("CORE_DEBUG_SOURCE") != NULL;
	for(int i = 0; fsts[i] != NULL; i++) {
		int r = mount(devpath, mnt, fsts[i], MS_RDONLY, NULL);
		if(dbg)
			fprintf(stderr, "[source] mount %s -> %s: %d (%s)\n",
				devpath, fsts[i], r, r == 0 ? "ok" : strerror(errno));
		if(r == 0) {
			mounted = true;
			break;
		}
	}
	if(!mounted) return false;

	char imgdir[256];
	snprintf(imgdir, sizeof(imgdir), "%.127s%s", mnt, IMAGE_DIR);
	bool found = scan_dir(imgdir, out);

	if(found) {
		/* KEEP the partition mounted: the writer reads the source image
		 * through this mountpoint for the whole install session. The
		 * mount is read-only and the stick stays inserted, so this is
		 * safe for the appliance lifetime. Record where + what so the
		 * mount can be tracked / re-established if ever needed. */
		snprintf(out->mountpoint, sizeof(out->mountpoint), "%s", mnt);
		snprintf(out->mount_device, sizeof(out->mount_device), "%s", devpath);
		if(dbg)
			fprintf(stderr, "[source] keeping %s mounted at %s\n",
				devpath, mnt);
		return true;
	}

	/* No image here: unmount and keep scanning other partitions. */
	umount(mnt);
	return false;
}

/* Enumerate partitions from sysfs and mount-scan each for an /images/
 * directory. Returns true if an image was found.
 *
 * NOTE: unlike the target-disk enumeration (disks.c), the source scan does
 * NOT skip the boot disk. In the appliance model (decision B) the initrd
 * runs from RAM and the install source lives on the boot stick's data
 * partition (decision A) - so the boot stick's partitions are exactly where
 * we WANT to look. Target-side safety (never install onto the running
 * system's disk) is handled separately in disks.c. */
/* Try to mount-scan a single partition (given its sysfs dir + name). */
static bool scan_partition(const char * sysfs_dir, const char * part_name,
			   const char * mnt, core_source_t * out, bool dbg)
{
	if(dbg) fprintf(stderr, "[source] scanning partition %s\n", part_name);
	return try_mount_scan(sysfs_dir, part_name, mnt, out);
}

/* Enumerate partitions from sysfs and mount-scan each for an /images/
 * directory. Returns true if an image was found.
 *
 * sysfs layout: /sys/block/<disk>/ holds whole disks (vda, sda, nvme0n1);
 * their partitions are subdirectories /sys/block/<disk>/<disk><N>, each
 * carrying a 'partition' file. We must descend one level to find them.
 *
 * NOTE: unlike the target-disk enumeration (disks.c), the source scan does
 * NOT skip the boot disk. In the appliance model (decision B) the initrd
 * runs from RAM and the install source lives on the boot stick's data
 * partition (decision A) - so the boot stick's partitions are exactly where
 * we WANT to look. Target-side safety (never install onto the running
 * system's disk) is handled separately in disks.c. */
static bool mount_scan(core_source_t * out)
{
	const char * sysfs_block = "/sys/block";
	char mnt[] = "/tmp/coreinst-mnt"; /* scratch mountpoint (tmpfs-backed) */

	/* The mountpoint must exist before mount(2); /tmp is tmpfs in the
	 * appliance but the subdir is not created for us. */
	mkdir(mnt, 0755);
	bool dbg = getenv("CORE_DEBUG_SOURCE") != NULL;
	if(dbg) fprintf(stderr, "[source] mount_scan: scanning %s\n", sysfs_block);

	DIR * d = opendir(sysfs_block);
	if(d == NULL) { if(dbg) fprintf(stderr, "[source] mount_scan: opendir failed\n"); return false; }

	bool found = false;
	struct dirent * ent;
	while((ent = readdir(d)) != NULL && !found) {
		const char * name = ent->d_name;
		if(name[0] == '.') continue;

		char base[320];
		snprintf(base, sizeof(base), "%.255s/%.31s", sysfs_block, name);

		/* A top-level entry may itself be a partition (rare) or a whole
		 * disk. Check for a 'partition' file first. */
		char p[320];
		snprintf(p, sizeof(p), "%.300s/partition", base);
		if(access(p, F_OK) == 0) {
			found = scan_partition(base, name, mnt, out, dbg);
			continue;
		}

		/* Otherwise descend into the disk's partition subdirectories. */
		DIR * dd = opendir(base);
		if(dd == NULL) continue;
		struct dirent * pent;
		while((pent = readdir(dd)) != NULL && !found) {
			const char * pn = pent->d_name;
			if(pn[0] == '.') continue;
			char pp[352];
			snprintf(pp, sizeof(pp), "%.300s/%.31s/partition", base, pn);
			if(access(pp, F_OK) != 0) continue; /* not a partition */
			/* Partition's sysfs dir is <base>/<pn>. */
			char pdbuf[352];
			snprintf(pdbuf, sizeof(pdbuf), "%.300s/%.31s", base, pn);
			found = scan_partition(pdbuf, pn, mnt, out, dbg);
		}
		closedir(dd);
	}
	closedir(d);
	return found;
}

/*---- public API ----------------------------------------------------------*/

bool core_source_discover(core_source_t * out)
{
	if(out == NULL) return false;
	memset(out, 0, sizeof(*out));
	bool dbg = getenv("CORE_DEBUG_SOURCE") != NULL;
	if(dbg) fprintf(stderr, "[source] discover: start\n");

	/* 1. Explicit path (grub coreinst.image= via env, or test hook). */
	const char * explicit_path = getenv("CORE_SOURCE_IMAGE");
	if(explicit_path != NULL && explicit_path[0] != '\0') {
		uint64_t sz = 0;
		if(file_size(explicit_path, &sz)) {
			snprintf(out->path, sizeof(out->path), "%s", explicit_path);
			const char * base = strrchr(explicit_path, '/');
			base = base ? base + 1 : explicit_path;
			snprintf(out->name, sizeof(out->name), "%s", base);
			out->bytes = sz;
			out->is_xz = core_source_is_xz(explicit_path);
			out->uncompressed_bytes = out->is_xz ?
				core_xz_uncompressed_size(explicit_path) : sz;
			return true;
		}
	}

	/* 2. Test-hook directory. */
	const char * imgdir = getenv("CORE_IMAGE_DIR");
	if(imgdir != NULL && imgdir[0] != '\0') {
		if(scan_dir(imgdir, out)) return true;
	}

	/* 3. The local /images/ directory. In the appliance the stick's data
	 *    partition is mounted and /images/ lives on the running root; this
	 *    also covers running the binary directly on a system that already
	 *    has /images/ (no mounting needed). */
	if(dbg) fprintf(stderr, "[source] discover: trying local %s\n", IMAGE_DIR);
	if(scan_dir(IMAGE_DIR, out)) { if(dbg) fprintf(stderr, "[source] discover: found via local %s\n", IMAGE_DIR); return true; }

	/* 4. Mount-scan of stick data partitions (appliance: stick not yet
	 *    mounted at /). */
	if(dbg) fprintf(stderr, "[source] discover: trying mount_scan\n");
	if(mount_scan(out)) { if(dbg) fprintf(stderr, "[source] discover: found via mount_scan\n"); return true; }

	if(dbg) fprintf(stderr, "[source] discover: NOT FOUND\n");
	return false;
}

void core_source_unmount(core_source_t * src)
{
	if(src == NULL) return;
	if(src->mountpoint[0] == '\0') return; /* not mount-scanned */

	bool dbg = getenv("CORE_DEBUG_SOURCE") != NULL;
	if(umount(src->mountpoint) != 0) {
		if(dbg)
			fprintf(stderr, "[source] unmount %s failed: %s\n",
				src->mountpoint, strerror(errno));
		/* Lazy-detach as a fallback so a busy mount still goes away
		 * (the media can then be removed without a live mount). */
		if(umount2(src->mountpoint, MNT_DETACH) != 0 && dbg)
			fprintf(stderr, "[source] lazy unmount %s failed: %s\n",
				src->mountpoint, strerror(errno));
	} else if(dbg) {
		fprintf(stderr, "[source] unmounted %s\n", src->mountpoint);
	}

	src->mountpoint[0] = '\0';
	src->mount_device[0] = '\0';
}
