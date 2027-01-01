#ifndef AM_INFLATE_H
#define AM_INFLATE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Decompress an RFC 1950 (zlib) stream containing RFC 1951 (deflate) data.
 * Verifies header checksum and trailing Adler-32. Caller frees *out_buf.
 * Returns 0 on success, -1 on error (with message written to errbuf). */
int am_zlib_decompress(
    const uint8_t *src,
    size_t src_len,
    uint8_t **out_buf,
    size_t *out_len,
    size_t max_out_len,
    char *errbuf,
    size_t errbuf_len
);

#ifdef __cplusplus
}
#endif

#endif /* AM_INFLATE_H */
