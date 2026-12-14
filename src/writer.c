/* writer.c - the disk write engine (M4, DESIGN.md §6).
 *
 * Blocking write loop intended for a worker thread. Reads the source (raw or
 * xz-decoded) into a chunk buffer and writes it to the target block device,
 * reporting progress and honouring a cancel flag between chunks. fsyncs the
 * target on success.
 *
 * Safety (DESIGN.md §7): refuses to write to the boot disk or to the source
 * image's own device, re-checked here rather than trusting the target list.
 */

#include "writer.h"
#include "disks.h"
#include "xzstream.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Chunk size for read/write (DESIGN.md suggests 16-32 MiB). */
#define WRITE_CHUNK (16u * 1024 * 1024)

/*---- safety helpers ------------------------------------------------------*/

/* Extract the kernel device name from a /dev/... path (basename). Returns
 * false if the path is not under /dev/. */
static bool dev_path_basename(const char * path, char * out, size_t outlen)
{
	if(path == NULL || strncmp(path, "/dev/", 5) != 0) return false;
	const char * base = strrchr(path, '/');
	base = base ? base + 1 : path;
	if(base[0] == '\0') return false;
	snprintf(out, outlen, "%s", base);
	return true;
}

/* Resolve a /dev/... path (which may be a partition like /dev/sda1) to the
 * kernel name of its WHOLE parent disk, so we can compare against the boot
 * disk and the source device on equal terms. Uses the sysfs parent walk
 * (/sys/dev/block/<maj:min>/../..) with a name-prefix fallback. */
static bool resolve_to_disk_name(const char * path, char * out, size_t outlen)
{
	char base[32];
	if(!dev_path_basename(path, base, sizeof(base))) return false;

	/* Try the sysfs parent walk: read the device's major:minor and resolve
	 * the parent block dir. */
	char syspath[64];
	snprintf(syspath, sizeof(syspath), "/sys/dev/block/%s", base);
	/* /sys/dev/block is keyed by maj:min, not name; instead walk
	 * /sys/block/<name>/../.. if <name> is a partition. */
	char p[320];
	snprintf(p, sizeof(p), "/sys/block/%s/..", base);
	char resolved[288];
	if(realpath(p, resolved)) {
		const char * b = strrchr(resolved, '/');
		b = b ? b + 1 : resolved;
		if(b[0] != '\0') {
			snprintf(out, outlen, "%s", b);
			return true;
		}
	}

	/* Fallback: strip a trailing partition number (+ optional 'p'). */
	snprintf(out, outlen, "%s", base);
	size_t len = strlen(out);
	if(len >= 2) {
		char tmp[32];
		snprintf(tmp, sizeof(tmp), "%s", out);
		/* walk back over digits */
		size_t i = len;
		while(i > 0 && tmp[i - 1] >= '0' && tmp[i - 1] <= '9') i--;
		if(i < len && i >= 1) {
			/* there were trailing digits */
			out[i] = '\0';
			len = i;
			if(len >= 2 && out[len - 1] == 'p' &&
			   out[len - 2] >= '0' && out[len - 2] <= '9') {
				out[--len] = '\0';
			}
		}
	}
	return out[0] != '\0';
}

/* Safety check: the target must not be the boot disk, and must not be the
 * device the source image lives on. Returns true if safe to proceed.
 *
 * Only /dev/... targets are subject to the disk safety checks (a regular
 * file target — used in tests — is not dangerous and passes through). */
static bool safety_ok(const core_writer_cfg_t * cfg, char * err, size_t errlen)
{
	/* Non-/dev/ targets (regular files, for testing) skip the disk checks. */
	if(strncmp(cfg->dst_path, "/dev/", 5) != 0) {
		return true;
	}

	char target[32];
	if(!resolve_to_disk_name(cfg->dst_path, target, sizeof(target))) {
		snprintf(err, errlen, "cannot resolve target %s", cfg->dst_path);
		return false;
	}

	/* 1. Never write to the boot disk. */
	char boot[32] = "";
	if(core_boot_disk_name(boot, sizeof(boot)) &&
	   strcmp(target, boot) == 0) {
		snprintf(err, errlen,
			 "refusing to overwrite the boot disk /dev/%s", boot);
		return false;
	}

	/* 2. Never write to the source image's own device. */
	char srcdisk[32];
	if(resolve_to_disk_name(cfg->src_path, srcdisk, sizeof(srcdisk)) &&
	   strcmp(target, srcdisk) == 0) {
		snprintf(err, errlen,
			 "refusing to overwrite the source image's device "
			 "/dev/%s", srcdisk);
		return false;
	}

	return true;
}

/*---- the write loop ------------------------------------------------------*/

core_write_result_t core_writer_run(core_writer_t * w, char * err_msg,
				    size_t err_msg_len)
{
	if(w == NULL || w->cfg == NULL || w->cfg->src_path == NULL ||
	   w->cfg->dst_path == NULL) {
		if(err_msg != NULL && err_msg_len > 0)
			snprintf(err_msg, err_msg_len, "invalid writer config");
		return CORE_WRITE_ERROR;
	}
	const core_writer_cfg_t * cfg = w->cfg;

	/* Safety re-check before touching the target. */
	if(!safety_ok(cfg, err_msg, err_msg_len)) {
		return CORE_WRITE_ERROR;
	}

	int src = -1, dst = -1;
	core_xz_stream_t * xz = NULL;
	core_write_result_t result = CORE_WRITE_ERROR;

	/* Open the source: xz stream or raw file. */
	if(cfg->src_is_xz) {
		xz = core_xz_open(cfg->src_path);
		if(xz == NULL) {
			if(err_msg != NULL && err_msg_len > 0)
				snprintf(err_msg, err_msg_len,
					 "cannot open xz source %s: %s",
					 cfg->src_path, strerror(errno));
			return CORE_WRITE_ERROR;
		}
	} else {
		src = open(cfg->src_path, O_RDONLY);
		if(src < 0) {
			if(err_msg != NULL && err_msg_len > 0)
				snprintf(err_msg, err_msg_len,
					 "cannot open source %s: %s",
					 cfg->src_path, strerror(errno));
			return CORE_WRITE_ERROR;
		}
	}

	/* Open the target for writing. O_CREAT|O_TRUNC so a missing test file
	 * is created (harmless on a block device, whose node already exists);
	 * O_TRUNC is a no-op on a block device since we write from offset 0.
	 * O_DIRECT is intentionally NOT used (the chunk buffer is not aligned);
	 * durability comes from the final fsync. O_SYNC is NOT used either (it
	 * would force a flush per write and crawl). */
	dst = open(cfg->dst_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if(dst < 0) {
		if(err_msg != NULL && err_msg_len > 0)
			snprintf(err_msg, err_msg_len,
				 "cannot open target %s: %s",
				 cfg->dst_path, strerror(errno));
		goto out;
	}

	char * buf = malloc(WRITE_CHUNK);
	if(buf == NULL) {
		if(err_msg != NULL && err_msg_len > 0)
			snprintf(err_msg, err_msg_len, "out of memory");
		goto out;
	}

	uint64_t done = 0;
	bool cancelled = false;
	bool io_error = false;

	for (;;) {
		if(w->cancel_requested != NULL && *w->cancel_requested) {
			cancelled = true;
			break;
		}

		/* Read one chunk from the source (decoded if xz). */
		ssize_t n;
		if(xz != NULL) {
			n = core_xz_read(xz, buf, WRITE_CHUNK, NULL);
		} else {
			n = read(src, buf, WRITE_CHUNK);
		}
		if(n < 0) {
			io_error = true;
			if(err_msg != NULL && err_msg_len > 0)
				snprintf(err_msg, err_msg_len,
					 "source read error: %s", strerror(errno));
			break;
		}
		if(n == 0) break; /* end of source */

		/* Write the chunk to the target (loop for partial writes). */
		size_t off = 0;
		while(off < (size_t)n) {
			ssize_t wr = write(dst, buf + off, (size_t)n - off);
			if(wr < 0) {
				io_error = true;
				if(err_msg != NULL && err_msg_len > 0)
					snprintf(err_msg, err_msg_len,
						 "target write error: %s",
						 strerror(errno));
				break;
			}
			off += (size_t)wr;
		}
		if(io_error) break;

		done += (uint64_t)n;
		if(w->progress != NULL) {
			w->progress(done, cfg->total_bytes, w->progress_user);
		}
	}

	/* Final size sanity check (only when the expected total is known). */
	if(!io_error && !cancelled && cfg->total_bytes > 0 &&
	   done != cfg->total_bytes) {
		io_error = true;
		if(err_msg != NULL && err_msg_len > 0)
			snprintf(err_msg, err_msg_len,
				 "size mismatch: wrote %llu of %llu bytes",
				 (unsigned long long)done,
				 (unsigned long long)cfg->total_bytes);
	}

	/* Durability: flush to the device on a clean finish. */
	if(!io_error && !cancelled && fsync(dst) != 0) {
		io_error = true;
		if(err_msg != NULL && err_msg_len > 0)
			snprintf(err_msg, err_msg_len, "fsync failed: %s",
				 strerror(errno));
	}

	if(cancelled) {
		result = CORE_WRITE_CANCELLED;
	} else if(io_error) {
		result = CORE_WRITE_ERROR;
	} else {
		result = CORE_WRITE_OK;
	}

	free(buf);
out:
	if(xz != NULL) core_xz_close(xz);
	if(src >= 0) close(src);
	if(dst >= 0) close(dst);
	return result;
}

core_write_result_t core_writer_verify(core_writer_t * w, char * err_msg,
				       size_t err_msg_len)
{
	if(w == NULL || w->cfg == NULL || w->cfg->src_path == NULL ||
	   w->cfg->dst_path == NULL) {
		if(err_msg != NULL && err_msg_len > 0)
			snprintf(err_msg, err_msg_len, "invalid verify config");
		return CORE_WRITE_ERROR;
	}
	const core_writer_cfg_t * cfg = w->cfg;

	int src = -1, dst = -1;
	core_xz_stream_t * xz = NULL;
	core_write_result_t result = CORE_WRITE_ERROR;

	/* Open the source fresh (xz stream decodes from the start; a raw file
	 * opens at offset 0). */
	if(cfg->src_is_xz) {
		xz = core_xz_open(cfg->src_path);
		if(xz == NULL) {
			if(err_msg != NULL && err_msg_len > 0)
				snprintf(err_msg, err_msg_len,
					 "cannot open xz source %s: %s",
					 cfg->src_path, strerror(errno));
			return CORE_WRITE_ERROR;
		}
	} else {
		src = open(cfg->src_path, O_RDONLY);
		if(src < 0) {
			if(err_msg != NULL && err_msg_len > 0)
				snprintf(err_msg, err_msg_len,
					 "cannot open source %s: %s",
					 cfg->src_path, strerror(errno));
			return CORE_WRITE_ERROR;
		}
	}

	/* Open the target read-only and rewind to the start. */
	dst = open(cfg->dst_path, O_RDONLY);
	if(dst < 0) {
		if(err_msg != NULL && err_msg_len > 0)
			snprintf(err_msg, err_msg_len,
				 "cannot open target %s: %s",
				 cfg->dst_path, strerror(errno));
		goto out;
	}
	if(lseek(dst, 0, SEEK_SET) != 0) {
		if(err_msg != NULL && err_msg_len > 0)
			snprintf(err_msg, err_msg_len,
				 "cannot rewind target: %s", strerror(errno));
		goto out;
	}

	char * sbuf = malloc(WRITE_CHUNK);
	char * dbuf = malloc(WRITE_CHUNK);
	if(sbuf == NULL || dbuf == NULL) {
		if(err_msg != NULL && err_msg_len > 0)
			snprintf(err_msg, err_msg_len, "out of memory");
		goto out;
	}

	uint64_t verified = 0;
	bool cancelled = false;
	bool io_error = false;

	for (;;) {
		if(w->cancel_requested != NULL && *w->cancel_requested) {
			cancelled = true;
			break;
		}

		/* Read one chunk from the source (decoded if xz). */
		ssize_t sn;
		if(xz != NULL) {
			sn = core_xz_read(xz, sbuf, WRITE_CHUNK, NULL);
		} else {
			sn = read(src, sbuf, WRITE_CHUNK);
		}
		if(sn < 0) {
			io_error = true;
			if(err_msg != NULL && err_msg_len > 0)
				snprintf(err_msg, err_msg_len,
					 "source read error: %s", strerror(errno));
			break;
		}

		/* Read the same number of bytes from the target. A short read
		 * here means the target is truncated relative to the source. */
		ssize_t dn = read(dst, dbuf, (size_t)sn);
		if(dn < 0) {
			io_error = true;
			if(err_msg != NULL && err_msg_len > 0)
				snprintf(err_msg, err_msg_len,
					 "target read error: %s", strerror(errno));
			break;
		}
		if(dn != sn) {
			/* Source ended (sn==0) but target still has data, or the
			 * target is shorter than the source. */
			if(err_msg != NULL && err_msg_len > 0)
				snprintf(err_msg, err_msg_len,
					 "size mismatch at offset %llu: source "
					 "has %zd more bytes than target",
					 (unsigned long long)verified,
					 sn - (dn > 0 ? dn : 0));
			io_error = true;
			break;
		}
		if(sn == 0) break; /* both ended cleanly: verified to the end */

		/* Byte-compare this chunk. On mismatch, locate the exact first
		 * differing byte so the error offset is precise (not just the
		 * chunk boundary). */
		if(memcmp(sbuf, dbuf, (size_t)sn) != 0) {
			uint64_t off = verified;
			for(ssize_t b = 0; b < sn; b++) {
				if(sbuf[b] != dbuf[b]) { off += (uint64_t)b; break; }
			}
			if(err_msg != NULL && err_msg_len > 0)
				snprintf(err_msg, err_msg_len,
					 "verification failed: data mismatch at "
					 "offset %llu",
					 (unsigned long long)off);
			io_error = true;
			break;
		}

		verified += (uint64_t)sn;
		if(w->progress != NULL) {
			w->progress(verified, cfg->total_bytes, w->progress_user);
		}
	}

	if(!io_error && !cancelled && cfg->total_bytes > 0 &&
	   verified != cfg->total_bytes) {
		io_error = true;
		if(err_msg != NULL && err_msg_len > 0)
			snprintf(err_msg, err_msg_len,
				 "size mismatch: verified %llu of %llu bytes",
				 (unsigned long long)verified,
				 (unsigned long long)cfg->total_bytes);
	}

	if(cancelled) {
		result = CORE_WRITE_CANCELLED;
	} else if(io_error) {
		result = CORE_WRITE_ERROR;
	} else {
		result = CORE_WRITE_OK;
	}

	free(sbuf);
	free(dbuf);
out:
	if(xz != NULL) core_xz_close(xz);
	if(src >= 0) close(src);
	if(dst >= 0) close(dst);
	return result;
}
