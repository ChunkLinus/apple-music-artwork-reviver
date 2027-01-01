#ifndef AM_DB_H
#define AM_DB_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Confirmed from AMPLibraryAgent.exe ArtworkCacheStatus enum table: */
#define AM_STATUS_CACHED       1
#define AM_STATUS_IN_PROGRESS  2
#define AM_STATUS_MISSING      3
#define AM_STATUS_GROOMABLE    4
#define AM_STATUS_ERROR        5

/* Known location_type values in artwork_source: */
#define AM_LOC_DIRECT_URL      2
#define AM_LOC_CLOUD_TOKEN     4

#define AM_BACKUP_PREFIX       ".bak-"

typedef struct AmLocCount {
    int location_type;
    int64_t count;
} AmLocCount;

typedef struct AmLibraryStats {
    char db_path[1024];
    int64_t cached_total;
    int64_t cached_referenced;
    int64_t cached_orphaned;
    int64_t ref_in_progress;
    int64_t ref_missing;
    int64_t ref_groomable;
    int64_t ref_error;
    int64_t orphan_in_progress;
    int64_t orphan_error;
    int64_t total_track_mappings;
    int64_t affected_tracks_error;
    AmLocCount error_by_loc[8];
    size_t error_by_loc_count;
    uint64_t disk_file_count;
    uint64_t disk_size_bytes;
    char integrity_check[128];
} AmLibraryStats;

typedef struct AmRepairResult {
    char backup_path[1024];
    int reset_error_count;
    int cleaned_orphan_count;
    int cleaned_source_count;
    char integrity_check[128];
    int64_t pending_download_count;
} AmRepairResult;

typedef struct AmBackupEntry {
    char path[1024];
    uint64_t size_bytes;
    int64_t mtime;
} AmBackupEntry;

typedef struct AmBackupList {
    AmBackupEntry *items;
    size_t count;
} AmBackupList;

typedef struct AmPendingArtwork {
    char artwork_id[128];
    int size_kind;
    int location_type;
    char location[1024];
    char resolved_url[1280];
    int can_direct_fetch;
} AmPendingArtwork;

typedef struct AmFetchedUpdate {
    char artwork_id[128];
    int size_kind;
    char extension[16];
    char image_hash[65];
    int width;
    int height;
} AmFetchedUpdate;

/* Read-only helper returning location_type human label. */
const char *am_location_type_name(int location_type, char *buf, size_t buf_len);

/* Return 1 if artwork_id contains only safe filename characters ([A-Za-z0-9_-]). */
int am_is_safe_artwork_id(const char *artwork_id);

/* Build a direct HTTPS download URL from an artwork_source row.
 * Expands {w}, {h}, {f} placeholders for DirectURL (type=2) and maps valid
 * mzstatic relative paths for CloudToken (type=4). Returns 1 if direct-fetchable. */
int am_build_artwork_download_url(
    int location_type,
    const char *location,
    char *out_url,
    size_t out_len
);

/* List all referenced cache_items with status IN (2, 5) joined with artwork_source.
 * Caller frees *out_items with free(). */
int am_db_list_pending_artwork(
    const char *db_path,
    int timeout_ms,
    AmPendingArtwork **out_items,
    size_t *out_count,
    char *errbuf,
    size_t errbuf_len
);

/* Apply a batch of directly fetched artwork metadata updates to cache_items (status=1).
 * Leaves artwork_source untouched. Returns 0 on success, -1 error, -2 schema mismatch. */
int am_db_apply_fetched_batch(
    const char *db_path,
    const AmFetchedUpdate *updates,
    size_t count,
    int timeout_ms,
    int *out_updated,
    char *errbuf,
    size_t errbuf_len
);

/* Run read-only PRAGMA integrity_check on artwork.sqlite. */
int am_db_check_integrity(
    const char *db_path,
    int timeout_ms,
    char *out_check,
    size_t out_len,
    char *errbuf,
    size_t errbuf_len
);

/* Load all item_id values from item_to_artwork sorted ascending for binary search.
 * Caller frees *out_ids with free(). */
int am_db_load_mapped_item_ids(
    const char *db_path,
    int timeout_ms,
    int64_t **out_ids,
    size_t *out_count,
    char *errbuf,
    size_t errbuf_len
);

/* Query library statistics strictly read-only (?mode=ro).
 * Returns 0 on success, -1 on general error, -2 on schema mismatch. */
int am_db_query_stats(
    const char *db_path,
    int check_integrity,
    int timeout_ms,
    AmLibraryStats *out,
    char *errbuf,
    size_t errbuf_len
);

/* Sample up to max_urls direct HTTP(S) artwork URLs (prioritizing status=5).
 * Caller frees each string and the array via am_db_free_url_list. */
int am_db_sample_direct_urls(
    const char *db_path,
    size_t max_urls,
    char ***out_urls,
    size_t *out_count,
    char *errbuf,
    size_t errbuf_len
);
void am_db_free_url_list(char **urls, size_t count);

/* List existing backups sorted newest-first. */
int am_db_list_backups(const char *db_path, AmBackupList *out, char *errbuf, size_t errbuf_len);
void am_db_free_backup_list(AmBackupList *list);

/* Create timestamped backup (+ -wal/-shm sidecars) and rotate keeping latest `keep` copies. */
int am_db_backup(
    const char *db_path,
    int keep,
    char *out_backup_path,
    size_t out_len,
    char *errbuf,
    size_t errbuf_len
);

/* Restore backup_path over db_path (with optional safety backup first) and verify integrity. */
int am_db_restore(
    const char *db_path,
    const char *backup_path,
    int safety_backup,
    char *out_safety_path,
    size_t out_safety_len,
    char *errbuf,
    size_t errbuf_len
);

/* Perform non-destructive surgical repair in a single BEGIN IMMEDIATE transaction.
 * Returns 0 on success, -1 on general error, -2 on schema mismatch. */
int am_db_repair(
    const char *db_path,
    int clean_orphans,
    int keep_backups,
    int create_backup,
    int timeout_ms,
    AmRepairResult *out,
    char *errbuf,
    size_t errbuf_len
);

#ifdef __cplusplus
}
#endif

#endif /* AM_DB_H */
