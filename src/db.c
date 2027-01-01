#define WIN32_LEAN_AND_MEAN
#include "db.h"
#include "platform_win.h"
#include "sqlite_shim.h"

#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *am_location_type_name(int location_type, char *buf, size_t buf_len) {
    if (location_type == AM_LOC_DIRECT_URL) {
        return "DirectURL";
    }
    if (location_type == AM_LOC_CLOUD_TOKEN) {
        return "CloudToken";
    }
    snprintf(buf, buf_len, "Type%d", location_type);
    return buf;
}

int am_is_safe_artwork_id(const char *artwork_id) {
    if (!artwork_id || artwork_id[0] == '\0') {
        return 0;
    }
    size_t len = strlen(artwork_id);
    if (len >= 120) {
        return 0;
    }
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)artwork_id[i];
        int ok = (c >= 'A' && c <= 'Z') ||
                 (c >= 'a' && c <= 'z') ||
                 (c >= '0' && c <= '9') ||
                 c == '-' || c == '_';
        if (!ok) {
            return 0;
        }
    }
    return 1;
}

int am_build_artwork_download_url(
    int location_type,
    const char *location,
    char *out_url,
    size_t out_len
) {
    if (!out_url || out_len == 0) {
        return 0;
    }
    out_url[0] = '\0';
    if (!location || location[0] == '\0') {
        return 0;
    }

    if (location_type == AM_LOC_DIRECT_URL) {
        if (strncmp(location, "https://", 8) != 0 && strncmp(location, "http://", 7) != 0) {
            return 0;
        }
        size_t out_pos = 0;
        const char *p = location;
        while (*p != '\0') {
            const char *rep = NULL;
            size_t consume = 1;
            if (strncmp(p, "{w}", 3) == 0) {
                rep = "600";
                consume = 3;
            } else if (strncmp(p, "{h}", 3) == 0) {
                rep = "600";
                consume = 3;
            } else if (strncmp(p, "{f}", 3) == 0) {
                rep = "jpg";
                consume = 3;
            }
            if (rep) {
                size_t rlen = strlen(rep);
                if (out_pos + rlen >= out_len) {
                    out_url[0] = '\0';
                    return 0;
                }
                memcpy(out_url + out_pos, rep, rlen);
                out_pos += rlen;
                p += consume;
            } else {
                if (out_pos + 1 >= out_len) {
                    out_url[0] = '\0';
                    return 0;
                }
                out_url[out_pos++] = *p++;
            }
        }
        out_url[out_pos] = '\0';
        return 1;
    }

    if (location_type == AM_LOC_CLOUD_TOKEN) {
        unsigned char first = (unsigned char)location[0];
        if (!((first >= 'A' && first <= 'Z') || (first >= 'a' && first <= 'z'))) {
            return 0;
        }
        size_t len = strlen(location);
        if (len == 0 || location[len - 1] == '/') {
            return 0;
        }
        if (!strchr(location, '/')) {
            return 0;
        }
        if (strstr(location, "://") != NULL || strstr(location, "..") != NULL) {
            return 0;
        }
        for (size_t i = 0; i < len; i++) {
            unsigned char c = (unsigned char)location[i];
            if (c <= 0x20 || c >= 0x7F || c == '?' || c == '#' || c == '\\') {
                return 0;
            }
        }
        int n = snprintf(
            out_url,
            out_len,
            "https://is1-ssl.mzstatic.com/image/thumb/%s/1200x1200bb.jpg",
            location
        );
        if (n < 0 || (size_t)n >= out_len) {
            out_url[0] = '\0';
            return 0;
        }
        return 1;
    }

    return 0;
}

static int table_has_columns(
    const AmSqliteApi *sq,
    sqlite3 *db,
    const char *table_name,
    const char **required_cols,
    size_t req_count,
    char *errbuf,
    size_t errbuf_len
) {
    char pragma_sql[128];
    snprintf(pragma_sql, sizeof(pragma_sql), "PRAGMA table_info(%s)", table_name);

    sqlite3_stmt *stmt = NULL;
    if (sq->prepare_v2(db, pragma_sql, -1, &stmt, NULL) != AM_SQLITE_OK) {
        snprintf(errbuf, errbuf_len, "Schema query failed on '%s': %s", table_name, sq->errmsg(db));
        return -1;
    }

    int found_any = 0;
    unsigned int found_mask = 0;
    int step_rc = AM_SQLITE_DONE;
    for (;;) {
        step_rc = sq->step(stmt);
        if (step_rc != AM_SQLITE_ROW) {
            break;
        }
        found_any = 1;
        const unsigned char *col = sq->column_text(stmt, 1);
        if (!col) continue;
        for (size_t i = 0; i < req_count; i++) {
            if (strcmp((const char *)col, required_cols[i]) == 0) {
                found_mask |= (1U << i);
            }
        }
    }
    sq->finalize(stmt);

    if (step_rc != AM_SQLITE_DONE) {
        snprintf(errbuf, errbuf_len, "Schema query failed on '%s': %s", table_name, sq->errmsg(db));
        return -1;
    }

    if (!found_any) {
        snprintf(
            errbuf,
            errbuf_len,
            "Expected table '%s' not found in artwork.sqlite. "
            "Apple Music may have updated its schema; aborted safely.",
            table_name
        );
        return -2;
    }

    for (size_t i = 0; i < req_count; i++) {
        if ((found_mask & (1U << i)) == 0) {
            snprintf(
                errbuf,
                errbuf_len,
                "Table '%s' is missing required column '%s'. "
                "Apple Music may have updated its schema; aborted safely.",
                table_name,
                required_cols[i]
            );
            return -2;
        }
    }
    return 0;
}

static int verify_schema(const AmSqliteApi *sq, sqlite3 *db, char *errbuf, size_t errbuf_len) {
    const char *cache_cols[] = { "artwork_id", "status" };
    const char *map_cols[] = { "item_id", "artwork_id" };
    const char *src_cols[] = { "artwork_id", "location_type", "location" };

    int rc = table_has_columns(sq, db, "cache_items", cache_cols, 2, errbuf, errbuf_len);
    if (rc != 0) return rc;
    rc = table_has_columns(sq, db, "item_to_artwork", map_cols, 2, errbuf, errbuf_len);
    if (rc != 0) return rc;
    rc = table_has_columns(sq, db, "artwork_source", src_cols, 3, errbuf, errbuf_len);
    return rc;
}

static int run_integrity_check(
    const AmSqliteApi *sq,
    sqlite3 *db,
    char *out_buf,
    size_t out_len,
    char *errbuf,
    size_t errbuf_len
) {
    sqlite3_stmt *stmt = NULL;
    if (sq->prepare_v2(db, "PRAGMA integrity_check", -1, &stmt, NULL) != AM_SQLITE_OK) {
        snprintf(errbuf, errbuf_len, "integrity_check failed: %s", sq->errmsg(db));
        return -1;
    }
    int rc = sq->step(stmt);
    if (rc == AM_SQLITE_ROW) {
        const unsigned char *txt = sq->column_text(stmt, 0);
        snprintf(out_buf, out_len, "%s", txt ? (const char *)txt : "unknown");
        sq->finalize(stmt);
        return 0;
    }
    snprintf(errbuf, errbuf_len, "integrity_check step failed: %s", sq->errmsg(db));
    sq->finalize(stmt);
    return -1;
}

static int query_scalar_i64(
    const AmSqliteApi *sq,
    sqlite3 *db,
    const char *sql,
    int bind1,
    int has_bind,
    int64_t *out_val,
    char *errbuf,
    size_t errbuf_len
) {
    sqlite3_stmt *stmt = NULL;
    if (sq->prepare_v2(db, sql, -1, &stmt, NULL) != AM_SQLITE_OK) {
        snprintf(errbuf, errbuf_len, "SQLite prepare failed: %s", sq->errmsg(db));
        return -1;
    }
    if (has_bind && sq->bind_int(stmt, 1, bind1) != AM_SQLITE_OK) {
        snprintf(errbuf, errbuf_len, "SQLite bind failed: %s", sq->errmsg(db));
        sq->finalize(stmt);
        return -1;
    }
    int rc = sq->step(stmt);
    if (rc == AM_SQLITE_ROW) {
        *out_val = (int64_t)sq->column_int64(stmt, 0);
        sq->finalize(stmt);
        return 0;
    }
    if (rc == AM_SQLITE_DONE) {
        *out_val = 0;
        sq->finalize(stmt);
        return 0;
    }
    snprintf(errbuf, errbuf_len, "SQLite query failed: %s", sq->errmsg(db));
    sq->finalize(stmt);
    return -1;
}

int am_db_query_stats(
    const char *db_path,
    int check_integrity,
    int timeout_ms,
    AmLibraryStats *out,
    char *errbuf,
    size_t errbuf_len
) {
    if (!db_path || !out) {
        snprintf(errbuf, errbuf_len, "Invalid arguments.");
        return -1;
    }
    memset(out, 0, sizeof(*out));
    snprintf(out->db_path, sizeof(out->db_path), "%s", db_path);
    snprintf(out->integrity_check, sizeof(out->integrity_check), "skipped");

    if (!am_file_exists(db_path)) {
        snprintf(errbuf, errbuf_len, "Artwork database not found: %s", db_path);
        return -1;
    }

    const AmSqliteApi *sq = am_sqlite_get(errbuf, errbuf_len);
    if (!sq) {
        return -1;
    }

    char *art_dir = am_derive_artwork_dir(db_path);
    if (art_dir) {
        am_scan_dir_stats(art_dir, &out->disk_file_count, &out->disk_size_bytes);
        free(art_dir);
    }

    char *uri = am_path_to_file_uri(db_path, 1);
    if (!uri) {
        snprintf(errbuf, errbuf_len, "Failed to build file URI for database path.");
        return -1;
    }

    sqlite3 *db = NULL;
    int rc = sq->open_v2(uri, &db, AM_SQLITE_OPEN_READONLY | AM_SQLITE_OPEN_URI, NULL);
    free(uri);
    if (rc != AM_SQLITE_OK) {
        snprintf(errbuf, errbuf_len, "Cannot open artwork.sqlite read-only: %s", db ? sq->errmsg(db) : "out of memory");
        if (db) sq->close(db);
        return -1;
    }
    sq->busy_timeout(db, timeout_ms > 0 ? timeout_ms : 5000);

    int schema_rc = verify_schema(sq, db, errbuf, errbuf_len);
    if (schema_rc != 0) {
        sq->close(db);
        return schema_rc;
    }

    /* Referenced counts grouped by status. */
    sqlite3_stmt *stmt = NULL;
    const char *sql_ref =
        "SELECT c.status, COUNT(*) FROM cache_items c "
        "WHERE EXISTS (SELECT 1 FROM item_to_artwork m WHERE m.artwork_id = c.artwork_id) "
        "GROUP BY c.status";
    if (sq->prepare_v2(db, sql_ref, -1, &stmt, NULL) != AM_SQLITE_OK) {
        snprintf(errbuf, errbuf_len, "Failed to query referenced artwork counts: %s", sq->errmsg(db));
        sq->close(db);
        return -1;
    }
    int step_rc = AM_SQLITE_DONE;
    for (;;) {
        step_rc = sq->step(stmt);
        if (step_rc != AM_SQLITE_ROW) break;
        int st = sq->column_int(stmt, 0);
        int64_t cnt = (int64_t)sq->column_int64(stmt, 1);
        switch (st) {
            case AM_STATUS_CACHED:      out->cached_referenced = cnt; break;
            case AM_STATUS_IN_PROGRESS: out->ref_in_progress = cnt; break;
            case AM_STATUS_MISSING:     out->ref_missing = cnt; break;
            case AM_STATUS_GROOMABLE:   out->ref_groomable = cnt; break;
            case AM_STATUS_ERROR:       out->ref_error = cnt; break;
            default: break;
        }
    }
    sq->finalize(stmt);
    if (step_rc != AM_SQLITE_DONE) {
        snprintf(errbuf, errbuf_len, "Error reading referenced artwork counts: %s", sq->errmsg(db));
        sq->close(db);
        return -1;
    }

    /* Orphan counts grouped by status. */
    const char *sql_orphan =
        "SELECT c.status, COUNT(*) FROM cache_items c "
        "WHERE NOT EXISTS (SELECT 1 FROM item_to_artwork m WHERE m.artwork_id = c.artwork_id) "
        "GROUP BY c.status";
    if (sq->prepare_v2(db, sql_orphan, -1, &stmt, NULL) != AM_SQLITE_OK) {
        snprintf(errbuf, errbuf_len, "Failed to query orphan artwork counts: %s", sq->errmsg(db));
        sq->close(db);
        return -1;
    }
    for (;;) {
        step_rc = sq->step(stmt);
        if (step_rc != AM_SQLITE_ROW) break;
        int st = sq->column_int(stmt, 0);
        int64_t cnt = (int64_t)sq->column_int64(stmt, 1);
        switch (st) {
            case AM_STATUS_CACHED:      out->cached_orphaned = cnt; break;
            case AM_STATUS_IN_PROGRESS: out->orphan_in_progress = cnt; break;
            case AM_STATUS_ERROR:       out->orphan_error = cnt; break;
            default: break;
        }
    }
    sq->finalize(stmt);
    if (step_rc != AM_SQLITE_DONE) {
        snprintf(errbuf, errbuf_len, "Error reading orphan artwork counts: %s", sq->errmsg(db));
        sq->close(db);
        return -1;
    }

    out->cached_total = out->cached_referenced + out->cached_orphaned;
    if (query_scalar_i64(
            sq, db, "SELECT COUNT(*) FROM item_to_artwork", 0, 0,
            &out->total_track_mappings, errbuf, errbuf_len
        ) != 0) {
        sq->close(db);
        return -1;
    }
    if (query_scalar_i64(
            sq,
            db,
            "SELECT COUNT(DISTINCT m.item_id) FROM item_to_artwork m "
            "INNER JOIN cache_items c ON c.artwork_id = m.artwork_id "
            "WHERE c.status = ?",
            AM_STATUS_ERROR,
            1,
            &out->affected_tracks_error,
            errbuf,
            errbuf_len
        ) != 0) {
        sq->close(db);
        return -1;
    }

    const char *sql_loc =
        "SELECT s.location_type, COUNT(DISTINCT c.artwork_id) "
        "FROM cache_items c "
        "INNER JOIN artwork_source s ON s.artwork_id = c.artwork_id "
        "WHERE c.status = ? "
        "  AND EXISTS (SELECT 1 FROM item_to_artwork m WHERE m.artwork_id = c.artwork_id) "
        "GROUP BY s.location_type "
        "ORDER BY s.location_type";
    if (sq->prepare_v2(db, sql_loc, -1, &stmt, NULL) != AM_SQLITE_OK) {
        snprintf(errbuf, errbuf_len, "Failed to query error source breakdown: %s", sq->errmsg(db));
        sq->close(db);
        return -1;
    }
    if (sq->bind_int(stmt, 1, AM_STATUS_ERROR) != AM_SQLITE_OK) {
        snprintf(errbuf, errbuf_len, "Failed to bind error status: %s", sq->errmsg(db));
        sq->finalize(stmt);
        sq->close(db);
        return -1;
    }
    for (;;) {
        step_rc = sq->step(stmt);
        if (step_rc != AM_SQLITE_ROW) break;
        if (out->error_by_loc_count < 8) {
            out->error_by_loc[out->error_by_loc_count].location_type = sq->column_int(stmt, 0);
            out->error_by_loc[out->error_by_loc_count].count = (int64_t)sq->column_int64(stmt, 1);
            out->error_by_loc_count++;
        }
    }
    sq->finalize(stmt);
    if (step_rc != AM_SQLITE_DONE) {
        snprintf(errbuf, errbuf_len, "Error reading error source breakdown: %s", sq->errmsg(db));
        sq->close(db);
        return -1;
    }

    if (check_integrity) {
        if (run_integrity_check(sq, db, out->integrity_check, sizeof(out->integrity_check), errbuf, errbuf_len) != 0) {
            sq->close(db);
            return -1;
        }
    }

    sq->close(db);
    return 0;
}

int am_db_sample_direct_urls(
    const char *db_path,
    size_t max_urls,
    char ***out_urls,
    size_t *out_count,
    char *errbuf,
    size_t errbuf_len
) {
    *out_urls = NULL;
    *out_count = 0;
    if (max_urls == 0) {
        return 0;
    }

    const AmSqliteApi *sq = am_sqlite_get(errbuf, errbuf_len);
    if (!sq) return -1;

    char *uri = am_path_to_file_uri(db_path, 1);
    if (!uri) {
        snprintf(errbuf, errbuf_len, "Failed to build file URI.");
        return -1;
    }

    sqlite3 *db = NULL;
    int rc = sq->open_v2(uri, &db, AM_SQLITE_OPEN_READONLY | AM_SQLITE_OPEN_URI, NULL);
    free(uri);
    if (rc != AM_SQLITE_OK) {
        snprintf(errbuf, errbuf_len, "Cannot open DB read-only: %s", db ? sq->errmsg(db) : "error");
        if (db) sq->close(db);
        return -1;
    }
    sq->busy_timeout(db, 5000);

    int schema_rc = verify_schema(sq, db, errbuf, errbuf_len);
    if (schema_rc != 0) {
        sq->close(db);
        return schema_rc;
    }

    const char *sql =
        "SELECT s.location FROM artwork_source s "
        "LEFT JOIN cache_items c ON c.artwork_id = s.artwork_id "
        "WHERE s.location_type = ? "
        "  AND (s.location LIKE 'https://%' OR s.location LIKE 'http://%') "
        "ORDER BY CASE WHEN c.status = ? THEN 0 ELSE 1 END "
        "LIMIT ?";
    sqlite3_stmt *stmt = NULL;
    if (sq->prepare_v2(db, sql, -1, &stmt, NULL) != AM_SQLITE_OK) {
        snprintf(errbuf, errbuf_len, "URL sample query failed: %s", sq->errmsg(db));
        sq->close(db);
        return -1;
    }
    if (sq->bind_int(stmt, 1, AM_LOC_DIRECT_URL) != AM_SQLITE_OK ||
        sq->bind_int(stmt, 2, AM_STATUS_ERROR) != AM_SQLITE_OK ||
        sq->bind_int(stmt, 3, (int)max_urls) != AM_SQLITE_OK) {
        snprintf(errbuf, errbuf_len, "URL sample bind failed: %s", sq->errmsg(db));
        sq->finalize(stmt);
        sq->close(db);
        return -1;
    }

    char **arr = (char **)calloc(max_urls, sizeof(char *));
    if (!arr) {
        sq->finalize(stmt);
        sq->close(db);
        snprintf(errbuf, errbuf_len, "Out of memory.");
        return -1;
    }

    size_t count = 0;
    int step_rc = AM_SQLITE_DONE;
    int oom = 0;
    for (;;) {
        step_rc = sq->step(stmt);
        if (step_rc != AM_SQLITE_ROW) break;
        if (count >= max_urls) continue;
        const unsigned char *txt = sq->column_text(stmt, 0);
        if (!txt) continue;
        size_t len = strlen((const char *)txt);
        arr[count] = (char *)malloc(len + 1);
        if (!arr[count]) {
            oom = 1;
            break;
        }
        memcpy(arr[count], txt, len + 1);
        count++;
    }

    sq->finalize(stmt);
    if (oom || step_rc != AM_SQLITE_DONE) {
        am_db_free_url_list(arr, count);
        if (oom) {
            snprintf(errbuf, errbuf_len, "Out of memory while sampling artwork URLs.");
        } else {
            snprintf(errbuf, errbuf_len, "URL sample query failed: %s", sq->errmsg(db));
        }
        sq->close(db);
        return -1;
    }

    sq->close(db);
    *out_urls = arr;
    *out_count = count;
    return 0;
}

void am_db_free_url_list(char **urls, size_t count) {
    if (!urls) return;
    for (size_t i = 0; i < count; i++) {
        free(urls[i]);
    }
    free(urls);
}

static int ends_with(const char *s, const char *suffix) {
    size_t slen = strlen(s);
    size_t xlen = strlen(suffix);
    if (xlen > slen) return 0;
    return strcmp(s + slen - xlen, suffix) == 0;
}

static int cmp_backup_desc(const void *a, const void *b) {
    const AmBackupEntry *ea = (const AmBackupEntry *)a;
    const AmBackupEntry *eb = (const AmBackupEntry *)b;
    return strcmp(eb->path, ea->path);
}

int am_db_list_backups(const char *db_path, AmBackupList *out, char *errbuf, size_t errbuf_len) {
    if (!db_path || !out) {
        snprintf(errbuf, errbuf_len, "Invalid arguments.");
        return -1;
    }
    out->items = NULL;
    out->count = 0;

    /* Split db_path into dir + filename. */
    const char *s1 = strrchr(db_path, '\\');
    const char *s2 = strrchr(db_path, '/');
    const char *sep = s1 > s2 ? s1 : s2;
    char dir[1024];
    const char *base = db_path;
    if (sep) {
        size_t dlen = (size_t)(sep - db_path);
        if (dlen >= sizeof(dir)) dlen = sizeof(dir) - 1;
        memcpy(dir, db_path, dlen);
        dir[dlen] = '\0';
        base = sep + 1;
    } else {
        strcpy(dir, ".");
    }

    char pattern[1280];
    snprintf(pattern, sizeof(pattern), "%s\\%s%s*", dir, base, AM_BACKUP_PREFIX);
    wchar_t *wpat = am_utf8_to_wide(pattern);
    if (!wpat) {
        snprintf(errbuf, errbuf_len, "Out of memory.");
        return -1;
    }

    WIN32_FIND_DATAW ffd;
    HANDLE hFind = FindFirstFileW(wpat, &ffd);
    free(wpat);
    if (hFind == INVALID_HANDLE_VALUE) {
        return 0; /* Zero backups is valid. */
    }

    size_t cap = 8;
    AmBackupEntry *arr = (AmBackupEntry *)malloc(cap * sizeof(AmBackupEntry));
    if (!arr) {
        FindClose(hFind);
        snprintf(errbuf, errbuf_len, "Out of memory.");
        return -1;
    }

    size_t count = 0;
    do {
        if ((ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
        char *name = am_wide_to_utf8(ffd.cFileName);
        if (!name) continue;
        if (ends_with(name, "-wal") || ends_with(name, "-shm")) {
            free(name);
            continue;
        }
        if (count == cap) {
            cap *= 2;
            AmBackupEntry *tmp = (AmBackupEntry *)realloc(arr, cap * sizeof(AmBackupEntry));
            if (!tmp) {
                free(name);
                break;
            }
            arr = tmp;
        }
        snprintf(arr[count].path, sizeof(arr[count].path), "%s\\%s", dir, name);
        free(name);
        ULARGE_INTEGER sz;
        sz.LowPart = ffd.nFileSizeLow;
        sz.HighPart = ffd.nFileSizeHigh;
        arr[count].size_bytes = sz.QuadPart;
        ULARGE_INTEGER ft;
        ft.LowPart = ffd.ftLastWriteTime.dwLowDateTime;
        ft.HighPart = ffd.ftLastWriteTime.dwHighDateTime;
        const uint64_t epoch_diff = 116444736000000000ULL;
        arr[count].mtime = (ft.QuadPart >= epoch_diff) ? (int64_t)((ft.QuadPart - epoch_diff) / 10000000ULL) : 0;
        count++;
    } while (FindNextFileW(hFind, &ffd));

    FindClose(hFind);
    if (count > 1) {
        qsort(arr, count, sizeof(AmBackupEntry), cmp_backup_desc);
    }
    out->items = arr;
    out->count = count;
    return 0;
}

void am_db_free_backup_list(AmBackupList *list) {
    if (!list) return;
    free(list->items);
    list->items = NULL;
    list->count = 0;
}

static void remove_db_and_sidecars(const char *base_path) {
    const char *suffixes[] = { "", "-wal", "-shm" };
    for (size_t i = 0; i < 3; i++) {
        char target[1040];
        int n = snprintf(target, sizeof(target), "%s%s", base_path, suffixes[i]);
        if (n > 0 && (size_t)n < sizeof(target)) {
            am_delete_file_if_exists(target);
        }
    }
}

static int paths_refer_to_same_file(const char *path_a, const char *path_b) {
    wchar_t *wa = am_utf8_to_wide(path_a);
    wchar_t *wb = am_utf8_to_wide(path_b);
    if (!wa || !wb) {
        free(wa);
        free(wb);
        return 0;
    }
    wchar_t full_a[1024];
    wchar_t full_b[1024];
    DWORD la = GetFullPathNameW(wa, (DWORD)(sizeof(full_a) / sizeof(full_a[0])), full_a, NULL);
    DWORD lb = GetFullPathNameW(wb, (DWORD)(sizeof(full_b) / sizeof(full_b[0])), full_b, NULL);
    int same = 0;
    if (la > 0 && la < (DWORD)(sizeof(full_a) / sizeof(full_a[0])) &&
        lb > 0 && lb < (DWORD)(sizeof(full_b) / sizeof(full_b[0]))) {
        same = (_wcsicmp(full_a, full_b) == 0);
    } else {
        same = (_wcsicmp(wa, wb) == 0);
    }
    free(wa);
    free(wb);
    return same;
}

static int copy_db_and_sidecars(const char *src_base, const char *dst_base, char *errbuf, size_t errbuf_len) {
    const char *exts[] = { "-wal", "-shm" };

    /* Clear any existing destination WAL/SHM first so stale WAL frames can never mix with the restored DB. */
    for (size_t i = 0; i < 2; i++) {
        char dst_side[1040];
        int n = snprintf(dst_side, sizeof(dst_side), "%s%s", dst_base, exts[i]);
        if (n < 0 || (size_t)n >= sizeof(dst_side)) {
            snprintf(errbuf, errbuf_len, "Destination sidecar path too long.");
            return -1;
        }
        if (am_delete_file_if_exists(dst_side) != 0) {
            snprintf(errbuf, errbuf_len, "Failed to remove stale %s sidecar (is Apple Music still running?): %s", exts[i], dst_side);
            return -1;
        }
    }

    if (am_copy_file(src_base, dst_base) != 0) {
        snprintf(errbuf, errbuf_len, "Failed to copy database file from '%s' to '%s'.", src_base, dst_base);
        return -1;
    }

    for (size_t i = 0; i < 2; i++) {
        char src_side[1040];
        char dst_side[1040];
        int ns = snprintf(src_side, sizeof(src_side), "%s%s", src_base, exts[i]);
        int nd = snprintf(dst_side, sizeof(dst_side), "%s%s", dst_base, exts[i]);
        if (ns < 0 || (size_t)ns >= sizeof(src_side) || nd < 0 || (size_t)nd >= sizeof(dst_side)) {
            snprintf(errbuf, errbuf_len, "Sidecar path too long.");
            return -1;
        }
        if (am_file_exists(src_side)) {
            if (am_copy_file(src_side, dst_side) != 0) {
                snprintf(errbuf, errbuf_len, "Failed to copy %s sidecar file: %s", exts[i], src_side);
                return -1;
            }
        }
    }
    return 0;
}

int am_db_backup(
    const char *db_path,
    int keep,
    char *out_backup_path,
    size_t out_len,
    char *errbuf,
    size_t errbuf_len
) {
    char stamp[64];
    am_format_timestamp(stamp, sizeof(stamp));

    char bak[1024];
    int bn = snprintf(bak, sizeof(bak), "%s%s%s", db_path, AM_BACKUP_PREFIX, stamp);
    if (bn < 0 || (size_t)bn >= sizeof(bak)) {
        snprintf(errbuf, errbuf_len, "Backup path exceeds buffer limit.");
        return -1;
    }
    /* Avoid overwriting an existing backup created within the same millisecond. */
    if (am_file_exists(bak)) {
        int found_free = 0;
        for (int seq = 1; seq <= 99; seq++) {
            bn = snprintf(bak, sizeof(bak), "%s%s%s-%02d", db_path, AM_BACKUP_PREFIX, stamp, seq);
            if (bn < 0 || (size_t)bn >= sizeof(bak)) {
                snprintf(errbuf, errbuf_len, "Backup path exceeds buffer limit.");
                return -1;
            }
            if (!am_file_exists(bak)) {
                found_free = 1;
                break;
            }
        }
        if (!found_free) {
            snprintf(errbuf, errbuf_len, "Failed to generate unique backup path.");
            return -1;
        }
    }

    if (am_copy_file(db_path, bak) != 0) {
        snprintf(errbuf, errbuf_len, "Failed to back up database to: %s", bak);
        return -1;
    }

    const char *exts[] = { "-wal", "-shm" };
    for (size_t i = 0; i < 2; i++) {
        char src_side[1040];
        char dst_side[1040];
        int ns = snprintf(src_side, sizeof(src_side), "%s%s", db_path, exts[i]);
        int nd = snprintf(dst_side, sizeof(dst_side), "%s%s", bak, exts[i]);
        if (ns < 0 || (size_t)ns >= sizeof(src_side) || nd < 0 || (size_t)nd >= sizeof(dst_side)) {
            remove_db_and_sidecars(bak);
            snprintf(errbuf, errbuf_len, "Sidecar backup path exceeds buffer limit.");
            return -1;
        }
        if (am_file_exists(src_side)) {
            if (am_copy_file(src_side, dst_side) != 0) {
                remove_db_and_sidecars(bak);
                snprintf(errbuf, errbuf_len, "Failed to back up %s sidecar (is Apple Music still running?): %s", exts[i], src_side);
                return -1;
            }
        }
    }

    if (keep > 0) {
        AmBackupList list;
        char list_err[128] = {0};
        if (am_db_list_backups(db_path, &list, list_err, sizeof(list_err)) == 0) {
            for (size_t i = (size_t)keep; i < list.count; i++) {
                remove_db_and_sidecars(list.items[i].path);
            }
            am_db_free_backup_list(&list);
        }
    }

    if (out_backup_path && out_len > 0) {
        snprintf(out_backup_path, out_len, "%s", bak);
    }
    return 0;
}

int am_db_restore(
    const char *db_path,
    const char *backup_path,
    int safety_backup,
    char *out_safety_path,
    size_t out_safety_len,
    char *errbuf,
    size_t errbuf_len
) {
    if (out_safety_path && out_safety_len > 0) {
        out_safety_path[0] = '\0';
    }
    if (!db_path || !backup_path) {
        snprintf(errbuf, errbuf_len, "Invalid arguments.");
        return -1;
    }
    if (!am_file_exists(backup_path)) {
        snprintf(errbuf, errbuf_len, "Backup file not found: %s", backup_path);
        return -1;
    }
    if (paths_refer_to_same_file(db_path, backup_path)) {
        snprintf(errbuf, errbuf_len, "Backup path cannot be the same file as target database: %s", backup_path);
        return -1;
    }

    char local_safety[1024] = {0};
    if (safety_backup && am_file_exists(db_path)) {
        /* Pass keep=0 so taking a pre-restore safety snapshot NEVER prunes backup_path or older backups. */
        if (am_db_backup(db_path, 0, local_safety, sizeof(local_safety), errbuf, errbuf_len) != 0) {
            return -1;
        }
        if (out_safety_path && out_safety_len > 0) {
            snprintf(out_safety_path, out_safety_len, "%s", local_safety);
        }
    }

    int rc = copy_db_and_sidecars(backup_path, db_path, errbuf, errbuf_len);
    if (rc == 0) {
        AmLibraryStats check;
        rc = am_db_query_stats(db_path, 1, 5000, &check, errbuf, errbuf_len);
        if (rc == 0 && strcmp(check.integrity_check, "ok") != 0) {
            snprintf(errbuf, errbuf_len, "Restored database failed integrity check: %s", check.integrity_check);
            rc = -1;
        }
    }

    if (rc != 0 && local_safety[0] != '\0') {
        char rb_err[256] = {0};
        if (copy_db_and_sidecars(local_safety, db_path, rb_err, sizeof(rb_err)) == 0) {
            size_t len = strlen(errbuf);
            if (len + 48 < errbuf_len) {
                snprintf(errbuf + len, errbuf_len - len, " (automatically rolled back to pre-restore snapshot)");
            }
        } else {
            size_t len = strlen(errbuf);
            if (len + 64 < errbuf_len) {
                snprintf(errbuf + len, errbuf_len - len, " (rollback also failed: %s)", rb_err);
            }
        }
    }
    return rc;
}

int am_db_repair(
    const char *db_path,
    int clean_orphans,
    int keep_backups,
    int create_backup,
    int timeout_ms,
    AmRepairResult *out,
    char *errbuf,
    size_t errbuf_len
) {
    if (!db_path || !out) {
        snprintf(errbuf, errbuf_len, "Invalid arguments.");
        return -1;
    }
    memset(out, 0, sizeof(*out));
    snprintf(out->integrity_check, sizeof(out->integrity_check), "ok");

    AmLibraryStats before;
    int rc = am_db_query_stats(db_path, 0, timeout_ms, &before, errbuf, errbuf_len);
    if (rc != 0) {
        return rc;
    }

    int64_t orphan_dead = before.orphan_in_progress + before.orphan_error;
    int needs_write = (before.ref_error > 0) || (clean_orphans && orphan_dead > 0);
    if (!needs_write) {
        out->pending_download_count = before.ref_in_progress;
        return 0;
    }

    if (create_backup) {
        if (am_db_backup(db_path, keep_backups, out->backup_path, sizeof(out->backup_path), errbuf, errbuf_len) != 0) {
            return -1;
        }
    }

    const AmSqliteApi *sq = am_sqlite_get(errbuf, errbuf_len);
    if (!sq) return -1;

    sqlite3 *db = NULL;
    rc = sq->open_v2(db_path, &db, AM_SQLITE_OPEN_READWRITE, NULL);
    if (rc != AM_SQLITE_OK) {
        snprintf(errbuf, errbuf_len, "Cannot open artwork.sqlite for writing: %s", db ? sq->errmsg(db) : "error");
        if (db) sq->close(db);
        return -1;
    }
    sq->busy_timeout(db, timeout_ms > 0 ? timeout_ms : 10000);

    rc = verify_schema(sq, db, errbuf, errbuf_len);
    if (rc != 0) {
        sq->close(db);
        return rc;
    }

    char *sql_err = NULL;
    if (sq->exec(db, "BEGIN IMMEDIATE", NULL, NULL, &sql_err) != AM_SQLITE_OK) {
        snprintf(errbuf, errbuf_len, "Failed to begin transaction: %s", sql_err ? sql_err : sq->errmsg(db));
        if (sql_err) sq->free_mem(sql_err);
        sq->close(db);
        return -1;
    }

    int failed = 0;
    if (before.ref_error > 0) {
        const char *sql_reset =
            "UPDATE cache_items SET status = 2 "
            "WHERE status = 5 "
            "  AND EXISTS (SELECT 1 FROM item_to_artwork m WHERE m.artwork_id = cache_items.artwork_id)";
        if (sq->exec(db, sql_reset, NULL, NULL, &sql_err) != AM_SQLITE_OK) {
            snprintf(errbuf, errbuf_len, "Failed to reset deadlocked items: %s", sql_err ? sql_err : sq->errmsg(db));
            if (sql_err) sq->free_mem(sql_err);
            failed = 1;
        } else {
            out->reset_error_count = sq->changes(db);
        }
    }

    if (!failed && clean_orphans && orphan_dead > 0) {
        const char *sql_del_src =
            "DELETE FROM artwork_source "
            "WHERE artwork_id IN ("
            "    SELECT c.artwork_id FROM cache_items c "
            "    WHERE c.status IN (2, 5) "
            "      AND NOT EXISTS (SELECT 1 FROM item_to_artwork m WHERE m.artwork_id = c.artwork_id)"
            ") "
            "  AND NOT EXISTS ("
            "    SELECT 1 FROM cache_items c2 "
            "    WHERE c2.artwork_id = artwork_source.artwork_id "
            "      AND c2.status NOT IN (2, 5)"
            "  )";
        if (sq->exec(db, sql_del_src, NULL, NULL, &sql_err) != AM_SQLITE_OK) {
            snprintf(errbuf, errbuf_len, "Failed to clean orphan sources: %s", sql_err ? sql_err : sq->errmsg(db));
            if (sql_err) sq->free_mem(sql_err);
            failed = 1;
        } else {
            out->cleaned_source_count = sq->changes(db);
        }

        if (!failed) {
            const char *sql_del_cache =
                "DELETE FROM cache_items "
                "WHERE status IN (2, 5) "
                "  AND NOT EXISTS (SELECT 1 FROM item_to_artwork m WHERE m.artwork_id = cache_items.artwork_id)";
            if (sq->exec(db, sql_del_cache, NULL, NULL, &sql_err) != AM_SQLITE_OK) {
                snprintf(errbuf, errbuf_len, "Failed to clean orphan cache items: %s", sql_err ? sql_err : sq->errmsg(db));
                if (sql_err) sq->free_mem(sql_err);
                failed = 1;
            } else {
                out->cleaned_orphan_count = sq->changes(db);
            }
        }
    }

    if (failed) {
        sq->exec(db, "ROLLBACK", NULL, NULL, NULL);
        sq->close(db);
        return -1;
    }

    if (sq->exec(db, "COMMIT", NULL, NULL, &sql_err) != AM_SQLITE_OK) {
        snprintf(errbuf, errbuf_len, "Failed to commit repair transaction: %s", sql_err ? sql_err : sq->errmsg(db));
        if (sql_err) sq->free_mem(sql_err);
        sq->exec(db, "ROLLBACK", NULL, NULL, NULL);
        sq->close(db);
        return -1;
    }

    if (run_integrity_check(sq, db, out->integrity_check, sizeof(out->integrity_check), errbuf, errbuf_len) != 0) {
        sq->close(db);
        return -1;
    }

    if (strcmp(out->integrity_check, "ok") != 0) {
        sq->close(db);
        snprintf(errbuf, errbuf_len, "SQLite integrity check failed after repair: %s", out->integrity_check);
        return -1;
    }

    int pending_rc = query_scalar_i64(
        sq,
        db,
        "SELECT COUNT(*) FROM cache_items c "
        "WHERE c.status = ? "
        "  AND EXISTS (SELECT 1 FROM item_to_artwork m WHERE m.artwork_id = c.artwork_id)",
        AM_STATUS_IN_PROGRESS,
        1,
        &out->pending_download_count,
        errbuf,
        errbuf_len
    );
    sq->close(db);
    return pending_rc;
}

int am_db_list_pending_artwork(
    const char *db_path,
    int timeout_ms,
    AmPendingArtwork **out_items,
    size_t *out_count,
    char *errbuf,
    size_t errbuf_len
) {
    if (!db_path || !out_items || !out_count) {
        snprintf(errbuf, errbuf_len, "Invalid arguments.");
        return -1;
    }
    *out_items = NULL;
    *out_count = 0;

    const AmSqliteApi *sq = am_sqlite_get(errbuf, errbuf_len);
    if (!sq) return -1;

    char *uri = am_path_to_file_uri(db_path, 1);
    if (!uri) {
        snprintf(errbuf, errbuf_len, "Failed to build file URI for database path.");
        return -1;
    }

    sqlite3 *db = NULL;
    int rc = sq->open_v2(uri, &db, AM_SQLITE_OPEN_READONLY | AM_SQLITE_OPEN_URI, NULL);
    free(uri);
    if (rc != AM_SQLITE_OK) {
        snprintf(errbuf, errbuf_len, "Cannot open artwork.sqlite read-only: %s", db ? sq->errmsg(db) : "error");
        if (db) sq->close(db);
        return -1;
    }
    sq->busy_timeout(db, timeout_ms > 0 ? timeout_ms : 5000);

    int schema_rc = verify_schema(sq, db, errbuf, errbuf_len);
    if (schema_rc != 0) {
        sq->close(db);
        return schema_rc;
    }

    const char *sql =
        "SELECT c.artwork_id, c.size_kind, s.location_type, s.location "
        "FROM cache_items c "
        "INNER JOIN artwork_source s ON s.artwork_id = c.artwork_id "
        "WHERE c.status IN (2, 5) "
        "  AND EXISTS (SELECT 1 FROM item_to_artwork m WHERE m.artwork_id = c.artwork_id) "
        "ORDER BY s.location_type ASC, c.artwork_id ASC, c.size_kind ASC";

    sqlite3_stmt *stmt = NULL;
    if (sq->prepare_v2(db, sql, -1, &stmt, NULL) != AM_SQLITE_OK) {
        snprintf(errbuf, errbuf_len, "Failed to prepare pending artwork query: %s", sq->errmsg(db));
        sq->close(db);
        return -1;
    }

    size_t cap = 64;
    size_t count = 0;
    AmPendingArtwork *arr = (AmPendingArtwork *)malloc(cap * sizeof(AmPendingArtwork));
    if (!arr) {
        sq->finalize(stmt);
        sq->close(db);
        snprintf(errbuf, errbuf_len, "Out of memory.");
        return -1;
    }

    int step_rc = AM_SQLITE_DONE;
    int oom = 0;
    for (;;) {
        step_rc = sq->step(stmt);
        if (step_rc != AM_SQLITE_ROW) break;
        if (count == cap) {
            size_t new_cap = cap * 2;
            AmPendingArtwork *tmp = (AmPendingArtwork *)realloc(arr, new_cap * sizeof(AmPendingArtwork));
            if (!tmp) {
                oom = 1;
                break;
            }
            arr = tmp;
            cap = new_cap;
        }
        AmPendingArtwork *it = &arr[count];
        memset(it, 0, sizeof(*it));
        const unsigned char *aid = sq->column_text(stmt, 0);
        int sk = sq->column_int(stmt, 1);
        int lt = sq->column_int(stmt, 2);
        const unsigned char *loc = sq->column_text(stmt, 3);
        snprintf(it->artwork_id, sizeof(it->artwork_id), "%s", aid ? (const char *)aid : "");
        it->size_kind = sk;
        it->location_type = lt;
        snprintf(it->location, sizeof(it->location), "%s", loc ? (const char *)loc : "");
        it->can_direct_fetch = am_build_artwork_download_url(
            it->location_type,
            it->location,
            it->resolved_url,
            sizeof(it->resolved_url)
        );
        count++;
    }

    sq->finalize(stmt);
    if (oom || step_rc != AM_SQLITE_DONE) {
        free(arr);
        if (oom) {
            snprintf(errbuf, errbuf_len, "Out of memory listing pending artwork.");
        } else {
            snprintf(errbuf, errbuf_len, "Error reading pending artwork: %s", sq->errmsg(db));
        }
        sq->close(db);
        return -1;
    }

    sq->close(db);
    if (count == 0) {
        free(arr);
        arr = NULL;
    }
    *out_items = arr;
    *out_count = count;
    return 0;
}

int am_db_apply_fetched_batch(
    const char *db_path,
    const AmFetchedUpdate *updates,
    size_t count,
    int timeout_ms,
    int *out_updated,
    char *errbuf,
    size_t errbuf_len
) {
    if (out_updated) *out_updated = 0;
    if (!db_path || (count > 0 && !updates)) {
        snprintf(errbuf, errbuf_len, "Invalid arguments.");
        return -1;
    }
    if (count == 0) {
        return 0;
    }

    const AmSqliteApi *sq = am_sqlite_get(errbuf, errbuf_len);
    if (!sq) return -1;

    sqlite3 *db = NULL;
    int rc = sq->open_v2(db_path, &db, AM_SQLITE_OPEN_READWRITE, NULL);
    if (rc != AM_SQLITE_OK) {
        snprintf(errbuf, errbuf_len, "Cannot open artwork.sqlite for backfill commit: %s", db ? sq->errmsg(db) : "error");
        if (db) sq->close(db);
        return -1;
    }
    sq->busy_timeout(db, timeout_ms > 0 ? timeout_ms : 10000);

    rc = verify_schema(sq, db, errbuf, errbuf_len);
    if (rc != 0) {
        sq->close(db);
        return rc;
    }

    char *sql_err = NULL;
    if (sq->exec(db, "BEGIN IMMEDIATE", NULL, NULL, &sql_err) != AM_SQLITE_OK) {
        snprintf(errbuf, errbuf_len, "Failed to begin backfill transaction: %s", sql_err ? sql_err : sq->errmsg(db));
        if (sql_err) sq->free_mem(sql_err);
        sq->close(db);
        return -1;
    }

    const char *sql_upd =
        "UPDATE cache_items "
        "SET extension = ?, image_hash = ?, width = ?, height = ?, status = 1 "
        "WHERE artwork_id = ? AND size_kind = ?";
    sqlite3_stmt *stmt = NULL;
    if (sq->prepare_v2(db, sql_upd, -1, &stmt, NULL) != AM_SQLITE_OK) {
        snprintf(errbuf, errbuf_len, "Failed to prepare backfill UPDATE: %s", sq->errmsg(db));
        sq->exec(db, "ROLLBACK", NULL, NULL, NULL);
        sq->close(db);
        return -1;
    }

    int updated_total = 0;
    int failed = 0;
    for (size_t i = 0; i < count; i++) {
        const AmFetchedUpdate *u = &updates[i];
        sq->reset(stmt);
        if (sq->bind_text(stmt, 1, u->extension, -1, AM_SQLITE_STATIC) != AM_SQLITE_OK ||
            sq->bind_text(stmt, 2, u->image_hash, -1, AM_SQLITE_STATIC) != AM_SQLITE_OK ||
            sq->bind_int(stmt, 3, u->width) != AM_SQLITE_OK ||
            sq->bind_int(stmt, 4, u->height) != AM_SQLITE_OK ||
            sq->bind_text(stmt, 5, u->artwork_id, -1, AM_SQLITE_STATIC) != AM_SQLITE_OK ||
            sq->bind_int(stmt, 6, u->size_kind) != AM_SQLITE_OK) {
            snprintf(errbuf, errbuf_len, "Failed binding backfill UPDATE: %s", sq->errmsg(db));
            failed = 1;
            break;
        }
        if (sq->step(stmt) != AM_SQLITE_DONE) {
            snprintf(errbuf, errbuf_len, "Failed executing backfill UPDATE: %s", sq->errmsg(db));
            failed = 1;
            break;
        }
        updated_total += sq->changes(db);
    }

    sq->finalize(stmt);
    if (failed) {
        sq->exec(db, "ROLLBACK", NULL, NULL, NULL);
        sq->close(db);
        return -1;
    }

    if (sq->exec(db, "COMMIT", NULL, NULL, &sql_err) != AM_SQLITE_OK) {
        snprintf(errbuf, errbuf_len, "Failed to commit backfill transaction: %s", sql_err ? sql_err : sq->errmsg(db));
        if (sql_err) sq->free_mem(sql_err);
        sq->exec(db, "ROLLBACK", NULL, NULL, NULL);
        sq->close(db);
        return -1;
    }

    sq->close(db);
    if (out_updated) *out_updated = updated_total;
    return 0;
}

int am_db_check_integrity(
    const char *db_path,
    int timeout_ms,
    char *out_check,
    size_t out_len,
    char *errbuf,
    size_t errbuf_len
) {
    if (!db_path || !out_check || out_len == 0) {
        snprintf(errbuf, errbuf_len, "Invalid arguments.");
        return -1;
    }
    const AmSqliteApi *sq = am_sqlite_get(errbuf, errbuf_len);
    if (!sq) return -1;

    char *uri = am_path_to_file_uri(db_path, 1);
    if (!uri) {
        snprintf(errbuf, errbuf_len, "Failed to build file URI.");
        return -1;
    }

    sqlite3 *db = NULL;
    int rc = sq->open_v2(uri, &db, AM_SQLITE_OPEN_READONLY | AM_SQLITE_OPEN_URI, NULL);
    free(uri);
    if (rc != AM_SQLITE_OK) {
        snprintf(errbuf, errbuf_len, "Cannot open artwork.sqlite read-only: %s", db ? sq->errmsg(db) : "error");
        if (db) sq->close(db);
        return -1;
    }
    sq->busy_timeout(db, timeout_ms > 0 ? timeout_ms : 5000);
    int irc = run_integrity_check(sq, db, out_check, out_len, errbuf, errbuf_len);
    sq->close(db);
    return irc;
}

int am_db_load_mapped_item_ids(
    const char *db_path,
    int timeout_ms,
    int64_t **out_ids,
    size_t *out_count,
    char *errbuf,
    size_t errbuf_len
) {
    if (!db_path || !out_ids || !out_count) {
        snprintf(errbuf, errbuf_len, "Invalid arguments.");
        return -1;
    }
    *out_ids = NULL;
    *out_count = 0;

    const AmSqliteApi *sq = am_sqlite_get(errbuf, errbuf_len);
    if (!sq) return -1;

    char *uri = am_path_to_file_uri(db_path, 1);
    if (!uri) {
        snprintf(errbuf, errbuf_len, "Failed to build file URI.");
        return -1;
    }

    sqlite3 *db = NULL;
    int rc = sq->open_v2(uri, &db, AM_SQLITE_OPEN_READONLY | AM_SQLITE_OPEN_URI, NULL);
    free(uri);
    if (rc != AM_SQLITE_OK) {
        snprintf(errbuf, errbuf_len, "Cannot open artwork.sqlite read-only: %s", db ? sq->errmsg(db) : "error");
        if (db) sq->close(db);
        return -1;
    }
    sq->busy_timeout(db, timeout_ms > 0 ? timeout_ms : 5000);

    int schema_rc = verify_schema(sq, db, errbuf, errbuf_len);
    if (schema_rc != 0) {
        sq->close(db);
        return schema_rc;
    }

    sqlite3_stmt *stmt = NULL;
    const char *sql = "SELECT item_id FROM item_to_artwork ORDER BY item_id ASC";
    if (sq->prepare_v2(db, sql, -1, &stmt, NULL) != AM_SQLITE_OK) {
        snprintf(errbuf, errbuf_len, "Failed to query item_to_artwork IDs: %s", sq->errmsg(db));
        sq->close(db);
        return -1;
    }

    size_t cap = 1024;
    size_t count = 0;
    int64_t *arr = (int64_t *)malloc(cap * sizeof(int64_t));
    if (!arr) {
        sq->finalize(stmt);
        sq->close(db);
        snprintf(errbuf, errbuf_len, "Out of memory.");
        return -1;
    }

    int step_rc = AM_SQLITE_DONE;
    int oom = 0;
    for (;;) {
        step_rc = sq->step(stmt);
        if (step_rc != AM_SQLITE_ROW) break;
        if (count == cap) {
            size_t new_cap = cap * 2;
            int64_t *tmp = (int64_t *)realloc(arr, new_cap * sizeof(int64_t));
            if (!tmp) {
                oom = 1;
                break;
            }
            arr = tmp;
            cap = new_cap;
        }
        arr[count++] = (int64_t)sq->column_int64(stmt, 0);
    }

    sq->finalize(stmt);
    if (oom || step_rc != AM_SQLITE_DONE) {
        free(arr);
        if (oom) snprintf(errbuf, errbuf_len, "Out of memory loading mapped item IDs.");
        else snprintf(errbuf, errbuf_len, "Error reading mapped item IDs: %s", sq->errmsg(db));
        sq->close(db);
        return -1;
    }

    sq->close(db);
    if (count == 0) {
        free(arr);
        arr = NULL;
    }
    *out_ids = arr;
    *out_count = count;
    return 0;
}
