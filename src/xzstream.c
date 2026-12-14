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
uint64_t core_xz_uncompressed_size(const char * path)
{
	if(path == NULL) return 0;
	FILE * f = fopen(path, "rb");
	if(f == NULL) return 0;

	/* Read enough for the stream header + first Block header. */
	uint8_t buf[128];
	size_t n = fread(buf, 1, sizeof(buf), f);
	fclose(f);
	if(n < LZMA_STREAM_HEADER_SIZE) return 0;

	static const uint8_t magic[6] = { 0xFD, 0x37, 0x7A, 0x58, 0x5A, 0x00 };
	if(memcmp(buf, magic, 6) != 0) return 0;

	/* Decode the stream header to get the integrity-check type (the Block
	 * header decoder needs it). */
	lzma_stream_flags sflags;
	memset(&sflags, 0, sizeof(sflags));
	if(lzma_stream_header_decode(&sflags, buf) != LZMA_OK) return 0;

	/* The first Block header begins right after the stream header. Its
	 * first byte encodes the header size (0x00 would mean Index, not a
	 * Block). */
	size_t off = LZMA_STREAM_HEADER_SIZE;
	if(off >= n) return 0;
	uint8_t first = buf[off];
	if(first == 0x00) return 0; /* Index/stop, not a Block */

	uint32_t header_size = lzma_block_header_size_decode(first);
	if(off + header_size > n) return 0; /* truncated */

	lzma_block block;
	memset(&block, 0, sizeof(block));
	block.header_size = header_size;
	block.check = sflags.check;
	/* The filters array must have LZMA_FILTERS_MAX + 1 elements (five);
	 * a smaller array makes lzma_block_header_decode fail with
	 * LZMA_PROG_ERROR. Mark every slot unused (LZMA_VLI_UNKNOWN). */
	lzma_filter filters[LZMA_FILTERS_MAX + 1];
	for(size_t i = 0; i <= LZMA_FILTERS_MAX; i++) {
		filters[i].id = LZMA_VLI_UNKNOWN;
		filters[i].options = NULL;
	}
	block.filters = filters;

	if(lzma_block_header_decode(&block, NULL, buf + off) != LZMA_OK) {
		return 0;
	}

	/* uncompressed_size is LZMA_VLI_UNKNOWN (UINT64_MAX) when the
	 * compressor did not store it. */
	uint64_t u = block.uncompressed_size;
	if(u == LZMA_VLI_UNKNOWN) return 0;
	return u;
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
