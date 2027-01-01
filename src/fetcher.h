#ifndef AM_FETCHER_H
#define AM_FETCHER_H

#include "db.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct AmFetchStats {
    size_t total_pending;
    size_t direct_candidates;
    size_t skipped_non_cdn;
    size_t succeeded;
    size_t failed;
    int committed_rows;
    char integrity_check[128];
} AmFetchStats;

/* Create/destroy a shared WinHTTP session respecting Windows System Proxy/PAC. */
void *am_http_session_create(int max_conns_per_server, uint32_t timeout_ms);
void am_http_session_close(void *session);

/* Perform HTTP(S) GET into memory (caller frees *out_data).
 * Returns 0 if HTTP request completed (check *out_http_status), -1 on transport/limit error. */
int am_http_get_url(
    void *shared_session,
    const char *url,
    uint8_t **out_data,
    size_t *out_len,
    int *out_http_status,
    size_t max_bytes,
    char *errbuf,
    size_t errbuf_len
);

/* Validate JPEG/PNG bytes and extract Apple Music extension ("jpeg" or "png") and dimensions.
 * Returns 1 if valid image, 0 otherwise. */
int am_parse_image_info(
    const uint8_t *data,
    size_t len,
    char *out_ext,
    size_t ext_len,
    int *out_width,
    int *out_height
);

/* Directly download direct-fetchable pending artwork with controlled concurrency,
 * write atomically to artwork/, and checkpoint-commit cache_items status=1.
 * Caller must stop Apple Music and back up artwork.sqlite before calling. */
int am_fetch_and_backfill_artwork(
    const char *db_path,
    const AmPendingArtwork *items,
    size_t item_count,
    int concurrency,
    int timeout_ms,
    AmFetchStats *out_stats,
    char *errbuf,
    size_t errbuf_len
);

#ifdef __cplusplus
}
#endif

#endif /* AM_FETCHER_H */
