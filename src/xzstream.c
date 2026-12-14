/* xzstream.c - streaming XZ/LZMA2 decoder (decision A).
 *
 * Uses liblzma's easy streaming API in sequential mode: we feed it the
 * compressed file in chunks and pull decoded bytes out. Progress is the
 * compressed bytes consumed so far over the total compressed size.
 */

#include "xzstream.h"

#include <lzma.h>
#include <stdlib.h>
#include <string.h>

#define XZ_MAGIC "\xfd""7zXZ"
#define XZ_MAGIC_LEN 6
#define XZ_IN_CHUNK (256 * 1024)   /* compressed bytes fed per step */
#define XZ_OUT_CHUNK (256 * 1024)  /* decoded bytes pulled per step */

struct core_xz_stream {
	lzma_stream strm;         /* liblzma streaming state */
	FILE * in;                /* compressed input */
	uint64_t consumed;        /* compressed bytes consumed so far (total) */
	uint64_t total;           /* total compressed size (0 if unknown) */
	uint64_t call_consumed;   /* compressed bytes consumed by the last read */
	bool done;                /* reached end of stream */
	uint8_t inbuf[XZ_IN_CHUNK];
};

/* Get the total compressed size from the FILE (fseek to end). */
static uint64_t file_size(FILE * f)
{
	if(f == NULL) return 0;
	long cur = ftell(f);
	if(cur < 0) return 0;
	if(fseek(f, 0, SEEK_END) != 0) return 0;
	long end = ftell(f);
	if(end < 0) return 0;
	fseek(f, cur, SEEK_SET);
	return (uint64_t)end;
}

core_xz_stream_t * core_xz_open(const char * path)
{
	if(path == NULL) return NULL;

	FILE * f = fopen(path, "rb");
	if(f == NULL) return NULL;

	/* Verify the xz magic before committing to a decoder. */
	char magic[XZ_MAGIC_LEN];
	if(fread(magic, 1, XZ_MAGIC_LEN, f) != XZ_MAGIC_LEN ||
	   memcmp(magic, XZ_MAGIC, XZ_MAGIC_LEN) != 0) {
		fclose(f);
		return NULL;
	}
	rewind(f);

	core_xz_stream_t * s = calloc(1, sizeof(*s));
	if(s == NULL) {
		fclose(f);
		return NULL;
	}
	s->in = f;
	s->total = file_size(f);

	lzma_ret ret = lzma_stream_decoder(&s->strm, UINT64_MAX,
					     LZMA_TELL_NO_CHECK |
					     LZMA_TELL_UNSUPPORTED_CHECK |
					     LZMA_CONCATENATED);
	if(ret != LZMA_OK) {
		fclose(f);
		free(s);
		return NULL;
	}
	s->strm.next_in = NULL; /* nothing fed yet */
	return s;
}

ssize_t core_xz_read(core_xz_stream_t * s, void * out, size_t outlen,
		     uint64_t * consumed)
{
	if(s == NULL || out == NULL || outlen == 0) return -1;
	if(s->done) {
		if(consumed != NULL) *consumed = 0;
		return 0;
	}

	uint8_t * dst = (uint8_t *)out;
	size_t dst_used = 0;
	uint64_t consumed_this_call = 0;

	while(dst_used < outlen) {
		/* (Re)point the output buffer at the current write position. */
		s->strm.next_out = dst + dst_used;
		s->strm.avail_out = outlen - dst_used;

		/* Feed compressed input if the decoder wants more. */
		if(s->strm.avail_in == 0 && !s->done) {
			size_t n = fread(s->inbuf, 1, XZ_IN_CHUNK, s->in);
			if(n == 0) {
				s->done = true; /* EOF */
			} else {
				s->strm.next_in = s->inbuf;
				s->strm.avail_in = n;
			}
		}

		uint64_t in_before = s->strm.avail_in;
		lzma_ret ret = lzma_code(&s->strm,
					   s->done ? LZMA_FINISH : LZMA_RUN);
		/* Compressed bytes consumed by this lzma_code call. */
		uint64_t used = in_before - s->strm.avail_in;
		s->consumed += used;
		consumed_this_call += used;

		if(ret != LZMA_OK && ret != LZMA_STREAM_END) {
			core_xz_close(s);
			if(consumed != NULL) *consumed = consumed_this_call;
			return -1;
		}

		size_t produced = outlen - dst_used - s->strm.avail_out;
		dst_used += produced;

		if(ret == LZMA_STREAM_END) {
			s->done = true;
			break;
		}
		/* No progress and no more input: stuck (defensive). */
		if(produced == 0 && s->strm.avail_in == 0 && s->done) break;
	}

	if(consumed != NULL) *consumed = consumed_this_call;
	return (ssize_t)dst_used;
}

uint64_t core_xz_total(const core_xz_stream_t * s)
{
	return (s != NULL) ? s->total : 0;
}

/* Best-effort uncompressed size from the first xz Block header, using
 * liblzma's own stream- and block-header decoders (no hand-rolled parsing).
 * Returns the size in bytes, or 0 if it cannot be determined (the compressor
 * did not store it, or this is not a readable single-block xz). */
/* Largest tail window (bytes) we read to locate the Index chunk. The Index
 * holds one record per Block; a few MiB covers images with tens of thousands of
 * blocks. If the Index is larger than this we give up (return 0) rather than
 * read the whole file. */
#define XZ_INDEX_WINDOW (4u * 1024 * 1024)
/* Cap on the memory liblzma may use to decode the Index. */
#define XZ_INDEX_MEMLIMIT (64u * 1024 * 1024)

uint64_t core_xz_uncompressed_size(const char * path)
{
	if(path == NULL) return 0;

	FILE * f = fopen(path, "rb");
	if(f == NULL) return 0;
	if(fseek(f, 0, SEEK_END) != 0) {
		fclose(f);
		return 0;
	}
	long file_size = ftell(f);
	fclose(f);
	if(file_size < (long)LZMA_STREAM_HEADER_SIZE) return 0;

	/* Read only the tail window: the Index chunk lives just before the
	 * 12-byte Stream Footer at the end of the file. */
	long win_start = (file_size > (long)XZ_INDEX_WINDOW) ?
		file_size - (long)XZ_INDEX_WINDOW : 0;
	long win_len = file_size - win_start;

	uint8_t * buf = malloc((size_t)win_len);
	if(buf == NULL) return 0;

	f = fopen(path, "rb");
	if(f == NULL) {
		free(buf);
		return 0;
	}
	if(fseek(f, win_start, SEEK_SET) != 0 ||
	   fread(buf, 1, (size_t)win_len, f) != (size_t)win_len) {
		fclose(f);
		free(buf);
		return 0;
	}
	fclose(f);

	/* Verify the xz magic at the very start of the file (only when our
	 * window includes offset 0; otherwise trust the extension/caller). */
	if(win_start == 0) {
		static const uint8_t magic[6] =
			{ 0xFD, 0x37, 0x7A, 0x58, 0x5A, 0x00 };
		if(memcmp(buf, magic, 6) != 0) {
			free(buf);
			return 0;
		}
	}

	/* The Index chunk is the last chunk before the 12-byte Stream Footer
	 * and begins with a 0x00 byte (the Index Chunk Type Indicator). Scan
	 * backward for a 0x00 and let lzma_index_buffer_decode validate each
	 * candidate (it rejects anything that is not a real Index). */
	uint64_t result = 0;
	for(long p = win_len - 12 - 1; p >= 0; p--) {
		if(buf[p] != 0x00) continue;

		lzma_index * idx = NULL;
		uint64_t memlimit = XZ_INDEX_MEMLIMIT;
		size_t pos = (size_t)p;
		lzma_ret r = lzma_index_buffer_decode(&idx, &memlimit, NULL,
						      buf, &pos,
						      (size_t)win_len);
		if(r == LZMA_OK && idx != NULL) {
			lzma_vli u = lzma_index_uncompressed_size(idx);
			if(u != LZMA_VLI_UNKNOWN) result = (uint64_t)u;
			lzma_index_end(idx, NULL);
			break;
		}
		if(idx != NULL) lzma_index_end(idx, NULL);
	}

	free(buf);
	return result;
}

bool core_xz_is_xz_file(const char * path)
{
	if(path == NULL) return false;
	FILE * f = fopen(path, "rb");
	if(f == NULL) return false;
	char magic[XZ_MAGIC_LEN];
	size_t n = fread(magic, 1, XZ_MAGIC_LEN, f);
	fclose(f);
	return n == XZ_MAGIC_LEN && memcmp(magic, XZ_MAGIC, XZ_MAGIC_LEN) == 0;
}

void core_xz_close(core_xz_stream_t * s)
{
	if(s == NULL) return;
	lzma_end(&s->strm);
	if(s->in != NULL) fclose(s->in);
	free(s);
}
