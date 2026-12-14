/* writer.h - the disk write engine (M4, DESIGN.md §6).
 *
 * A small C engine (not a dd subprocess) so progress is exact and cancel is
 * clean. Runs synchronously in a worker thread; the caller posts progress and
 * the final result to the UI thread (LVGL is not thread-safe — see app.c).
 *
 * Supports both source formats:
 *   - raw .img        : read() -> write()
 *   - xz .img.xz      : stream-decode via xzstream -> write()
 * The format is decided by the caller (core_source_t.is_xz, which is sniffed
 * from the file's magic bytes, not its name).
 */

#ifndef WRITER_H
#define WRITER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** Outcome of a write. */
typedef enum {
	CORE_WRITE_OK,        /* image written + fsynced */
	CORE_WRITE_CANCELLED, /* user cancelled; disk left partially written */
	CORE_WRITE_ERROR,     /* I/O or safety error */
} core_write_result_t;

/** Configuration for one write. */
typedef struct {
	const char * src_path;   /* source image file (raw or xz) */
	const char * dst_path;   /* target block device, e.g. /dev/sda */
	bool        src_is_xz;   /* decode src as xz while writing */
	uint64_t    total_bytes; /* expected DECOMPRESSED output size (for
				  * progress + a final size sanity check); 0 if
				  * unknown (progress then reports bytes only) */
} core_writer_cfg_t;

/** Progress callback. bytes_done/bytes_total are the DECOMPRESSED bytes
 *  written so far / the expected total (total may be 0 if unknown). Called
 *  from the worker thread — the caller is responsible for marshalling to the
 *  UI thread and throttling. */
typedef void (*core_write_progress_cb)(uint64_t bytes_done,
				       uint64_t bytes_total,
				       void * user_data);

/** State for one write; pass to core_writer_run(). */
typedef struct {
	const core_writer_cfg_t * cfg;
	core_write_progress_cb    progress;
	void *                    progress_user;
	/* Set to true by the UI thread to request cancellation; checked between
	 * chunks. Must be volatile-safe (the writer reads it from its thread). */
	volatile bool *           cancel_requested;
} core_writer_t;

/**
 * Run the write to completion (blocking). Intended to be called from a worker
 * thread. Returns the outcome; on CORE_WRITE_ERROR, *err_msg (if non-NULL)
 * receives a short human-readable message (buf must hold >= 128 bytes).
 *
 * Safety: refuses to write to the boot disk or to the source image's own
 * device (re-checked here, not just filtered in the target list).
 */
core_write_result_t core_writer_run(core_writer_t * w, char * err_msg,
				    size_t err_msg_len);

/**
 * Verify a completed write (blocking). Re-reads the source image (decoded if
 * xz) and the target from offset 0 and byte-compares them chunk by chunk,
 * reporting progress through the same callback. Use after core_writer_run()
 * returned CORE_WRITE_OK to confirm what landed on disk matches the source
 * (catches silent corruption / bad media).
 *
 * Returns CORE_WRITE_OK if every byte matches, CORE_WRITE_ERROR on a
 * mismatch / I/O error / size discrepancy (*err_msg gets a short message),
 * or CORE_WRITE_CANCELLED if cancel_requested is set. The source must be
 * readable (for a mount-scanned source, re-mount it first - see app.c).
 */
core_write_result_t core_writer_verify(core_writer_t * w, char * err_msg,
				       size_t err_msg_len);

#endif /* WRITER_H */
