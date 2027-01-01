#ifndef AM_MUSICDB_H
#define AM_MUSICDB_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AM_MISSING_CATALOG_REPLACED 1
#define AM_MISSING_DELISTED         2

typedef struct AmMissingAlbum {
    int64_t album_pid;
    char album[256];
    char artist[256];
    int track_count;
    uint32_t orig_album_id;
    uint64_t catalog_track_id;
    int reason; /* AM_MISSING_CATALOG_REPLACED or AM_MISSING_DELISTED */
} AmMissingAlbum;

typedef struct AmMissingReport {
    int available; /* 1 if Library.musicdb was read and parsed cleanly, 0 otherwise */
    char musicdb_path[1024];
    char skip_reason[256];
    int total_tracks;
    int mapped_tracks;
    int unmapped_tracks;
    int total_albums;
    int mixed_album_count;
    int catalog_replaced_count;
    int delisted_count;
    AmMissingAlbum *albums;
    size_t album_count;
} AmMissingReport;

typedef struct AmLookupEntry {
    uint64_t track_id;
    char artwork_url[1024];
} AmLookupEntry;

typedef struct AmExportItemResult {
    char album[256];
    char artist[256];
    uint64_t catalog_track_id;
    int ok;
    char file_path[1024];
    int width;
    int height;
    char detail[256];
} AmExportItemResult;

typedef struct AmExportReport {
    char out_dir[1024];
    char readme_path[1024];
    int total_attempted;
    int exported_ok;
    int failed_count;
    int delisted_skipped;
    AmExportItemResult *items;
    size_t item_count;
} AmExportReport;

/* Strictly read-only scan of Library.musicdb cross-checked against artwork.sqlite.
 * Never returns a fatal error to callers; on missing/unsupported format, sets available=0
 * and populates skip_reason. Caller frees report via am_missing_report_free(). */
void am_musicdb_scan_missing(
    const char *artwork_db_path,
    int timeout_ms,
    AmMissingReport *out
);
void am_missing_report_free(AmMissingReport *report);

/* Parse iTunes Lookup API JSON response, extracting trackId -> 1200x1200bb.jpg URLs.
 * Appends unique entries to *out_entries (caller frees). Returns 0 on success. */
int am_parse_itunes_lookup_json(
    const char *json,
    size_t json_len,
    AmLookupEntry **out_entries,
    size_t *out_count
);

/* Download high-res covers for recoverable (catalog-replaced) missing albums into out_dir,
 * plus a UTF-8 BOM README_MISSING_COVERS.txt. Caller frees via am_export_report_free(). */
int am_export_missing_covers(
    const AmMissingReport *report,
    const char *out_dir,
    const char *country_or_null,
    AmExportReport *out_export,
    char *errbuf,
    size_t errbuf_len
);
void am_export_report_free(AmExportReport *report);

#ifdef __cplusplus
}
#endif

#endif /* AM_MUSICDB_H */
