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

/* Ensure /dev/<name> exists, creating it from the sysfs major:minor. */
static bool ensure_dev_node(const char * sysfs_block, const char * name)
{
	char devpath[64];
	snprintf(devpath, sizeof(devpath), "/dev/%.31s", name);
	if(access(devpath, F_OK) == 0) return true;

	char p[320];
	snprintf(p, sizeof(p), "%.255s/%.31s/dev", sysfs_block, name);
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
static bool try_mount_scan(const char * sysfs_block, const char * part_name,
			   const char * mnt, core_source_t * out)
{
	char devpath[64];
	snprintf(devpath, sizeof(devpath), "/dev/%.31s", part_name);
	if(!ensure_dev_node(sysfs_block, part_name)) return false;

	/* Try the filesystem types the stick data partition uses (DESIGN.md:
	 * vfat for the ESP, ext4 for the data partition). Read-only always. */
	static const char * fsts[] = { "ext4", "vfat", NULL };
	bool mounted = false;
	for(int i = 0; fsts[i] != NULL; i++) {
		if(mount(devpath, mnt, fsts[i], MS_RDONLY, NULL) == 0) {
			mounted = true;
			break;
		}
	}
	if(!mounted) return false;

	char imgdir[256];
	snprintf(imgdir, sizeof(imgdir), "%.127s%s", mnt, IMAGE_DIR);
	bool found = scan_dir(imgdir, out);

	/* Always unmount what we mounted (even on success: the writer re-mounts
	 * or keeps the path; for discovery we just need to know it exists). */
	umount(mnt);

	if(found) {
		snprintf(out->mountpoint, sizeof(out->mountpoint), "%s", mnt);
		return true;
	}
	return false;
}

/* Enumerate partitions from sysfs and mount-scan each (skipping the boot
 * disk's partitions). Returns true if an image was found. */
static bool mount_scan(core_source_t * out)
{
	const char * sysfs_block = "/sys/block";
	char mnt[] = "/tmp/coreinst-mnt"; /* scratch mountpoint (tmpfs-backed) */

	/* Never mount the boot disk (safety: the source must not be the
	 * running system's disk). */
	char boot[32] = "";
	bool have_boot = core_boot_disk_name(boot, sizeof(boot));

	DIR * d = opendir(sysfs_block);
	if(d == NULL) return false;

	struct dirent * ent;
	bool found = false;
	while((ent = readdir(d)) != NULL && !found) {
		const char * name = ent->d_name;
		if(name[0] == '.') continue;

		char base[320];
		snprintf(base, sizeof(base), "%.255s/%.31s", sysfs_block, name);

		/* Skip the boot disk itself and its partitions. */
		if(have_boot && strcmp(name, boot) == 0) continue;
		if(have_boot && strncmp(name, boot, strlen(boot)) == 0 &&
		   name[strlen(boot)] != '\0') {
			/* name starts with boot name (e.g. sda1 vs sda) */
			continue;
		}

		/* Only scan partitions (the data partition is a partition). */
		char p[320];
		snprintf(p, sizeof(p), "%.300s/partition", base);
		if(access(p, F_OK) != 0) continue;

		found = try_mount_scan(sysfs_block, name, mnt, out);
	}
	closedir(d);
	return found;
}

/*---- public API ----------------------------------------------------------*/

bool core_source_discover(core_source_t * out)
{
	if(out == NULL) return false;
	memset(out, 0, sizeof(*out));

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
	if(scan_dir(IMAGE_DIR, out)) return true;

	/* 4. Mount-scan of stick data partitions (appliance: stick not yet
	 *    mounted at /). */
	if(mount_scan(out)) return true;

	return false;
}
