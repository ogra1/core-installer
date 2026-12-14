/* xzstream.h - streaming XZ/LZMA2 decoder for the installer (decision A).
 *
 * Decodes an .img.xz source image while it is being written, so the stick
 * only ever holds the compressed image. Progress is reported as compressed
 * bytes consumed / total compressed size (the compressed stream is what we
 * read from the stick, so this is the honest progress metric).
 *
 * Built on liblzma's streaming API (system library; dracut copies it into
 * the initrd per the dynamic-linking decision).
 */

#ifndef XZSTREAM_H
#define XZSTREAM_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

/* Opaque streaming decoder over a FILE*. */
typedef struct core_xz_stream core_xz_stream_t;

/** Open a decoder for an xz-compressed file. Returns NULL on error
 *  (unreadable file, or not a valid xz stream). */
core_xz_stream_t * core_xz_open(const char * path);

/** Decode the next chunk into out[] (up to outlen bytes).
 *  Returns bytes decoded (>0), 0 at end of stream, or <0 on error.
 *  *consumed (optional, may be NULL) receives the compressed bytes
 *  consumed for this chunk, for progress reporting. */
ssize_t core_xz_read(core_xz_stream_t * s, void * out, size_t outlen,
		     uint64_t * consumed);

/** Total compressed size in bytes (for progress = consumed / total),
 *  or 0 if unknown. */
uint64_t core_xz_total(const core_xz_stream_t * s);

/** True if the file at path starts with the xz magic (FD 37 7A 58 5A 00). */
bool core_xz_is_xz_file(const char * path);

/**
 * Best-effort UNCOMPRESSED size of an xz file, read from the first block's
 * header WITHOUT decoding the stream. Returns the size in bytes, or 0 if it
 * cannot be determined (the compressor did not store it, or the file is not
 * a readable single-block xz). Useful for a pre-write "does it fit on the
 * target?" check. For multi-block archives this returns only the first
 * block's size (Ubuntu Core images are single-block, so this is exact).
 */
uint64_t core_xz_uncompressed_size(const char * path);

/** Free the decoder. */
void core_xz_close(core_xz_stream_t * s);

#endif /* XZSTREAM_H */
