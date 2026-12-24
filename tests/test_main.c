#define WIN32_LEAN_AND_MEAN
#include "db.h"
#include "diagnostics.h"
#include "platform_win.h"
#include "sqlite_shim.h"

#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static int g_passed = 0;
static int g_failed = 0;

#define ASSERT_TRUE(cond, msg)                                                 \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "  FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
            g_failed++;                                                        \
            return;                                                            \
        }                                                                      \
    } while (0)

#define ASSERT_EQ_I64(actual, expected, msg)                                   \
    do {                                                                       \
        long long _a = (long long)(actual);                                    \
        long long _e = (long long)(expected);                                  \
        if (_a != _e) {                                                        \
            fprintf(stderr, "  FAIL [%s:%d]: %s (got %lld, expected %lld)\n",  \
                    __FILE__, __LINE__, (msg), _a, _e);                        \
            g_failed++;                                                        \
            return;                                                            \
        }                                                                      \
    } while (0)

static void run_test(const char *name, void (*fn)(void)) {
    int before_fail = g_failed;
    printf("RUN  %s ... ", name);
    fflush(stdout);
    fn();
    if (g_failed == before_fail) {
        g_passed++;
        puts("ok");
    }
}

static int make_temp_dir(char *out_utf8, size_t out_len, const char *tag) {
    wchar_t base[MAX_PATH];
    DWORD n = GetTempPathW(MAX_PATH, base);
    if (n == 0 || n >= MAX_PATH) return -1;

    char stamp[64];
    am_format_timestamp(stamp, sizeof(stamp));
    wchar_t *wstamp = am_utf8_to_wide(stamp);
    wchar_t *wtag = am_utf8_to_wide(tag);
    if (!wstamp || !wtag) {
        free(wstamp);
        free(wtag);
        return -1;
    }
    wchar_t full[MAX_PATH];
    swprintf(full, MAX_PATH, L"%sam_reviver_%ls_%ls_%lu", base, wtag, wstamp, (unsigned long)GetCurrentProcessId());
    free(wstamp);
    free(wtag);

    if (!CreateDirectoryW(full, NULL)) return -1;
    char *utf8 = am_wide_to_utf8(full);
    if (!utf8) return -1;
    snprintf(out_utf8, out_len, "%s", utf8);
    free(utf8);
    return 0;
}

static void rm_tree(const char *dir_utf8) {
    wchar_t *wdir = am_utf8_to_wide(dir_utf8);
    if (!wdir) return;
    wchar_t pat[MAX_PATH];
    swprintf(pat, MAX_PATH, L"%ls\\*", wdir);
    WIN32_FIND_DATAW ffd;
    HANDLE h = FindFirstFileW(pat, &ffd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(ffd.cFileName, L".") == 0 || wcscmp(ffd.cFileName, L"..") == 0) continue;
            wchar_t child[MAX_PATH];
            swprintf(child, MAX_PATH, L"%ls\\%ls", wdir, ffd.cFileName);
            if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                char *cu8 = am_wide_to_utf8(child);
                if (cu8) {
                    rm_tree(cu8);
                    free(cu8);
                }
            } else {
                DeleteFileW(child);
            }
        } while (FindNextFileW(h, &ffd));
        FindClose(h);
    }
    RemoveDirectoryW(wdir);
    free(wdir);
}

static int create_synthetic_db_ex(const char *db_path, int wal_mode) {
    char err[256] = {0};
    const AmSqliteApi *sq = am_sqlite_get(err, sizeof(err));
    if (!sq) return -1;

    sqlite3 *db = NULL;
    if (sq->open_v2(db_path, &db, AM_SQLITE_OPEN_READWRITE | AM_SQLITE_OPEN_CREATE, NULL) != AM_SQLITE_OK) {
        if (db) sq->close(db);
        return -1;
    }

    char *sql_err = NULL;
    if (wal_mode) {
        if (sq->exec(db, "PRAGMA journal_mode=WAL;", NULL, NULL, &sql_err) != AM_SQLITE_OK) {
            if (sql_err) sq->free_mem(sql_err);
            sq->close(db);
            return -1;
        }
    }

    const char *ddl =
        "CREATE TABLE artwork_source ("
        "  artwork_id TEXT NOT NULL,"
        "  aspect INTEGER DEFAULT 0,"
        "  location_type INTEGER NOT NULL,"
        "  location TEXT NOT NULL,"
        "  PRIMARY KEY (artwork_id)"
        ");"
        "CREATE TABLE cache_items ("
        "  artwork_id TEXT NOT NULL,"
        "  size_kind INTEGER NOT NULL,"
        "  extension TEXT,"
        "  image_hash TEXT,"
        "  width INTEGER,"
        "  height INTEGER,"
        "  status INTEGER NOT NULL,"
        "  PRIMARY KEY (artwork_id, size_kind)"
        ");"
        "CREATE TABLE item_to_artwork ("
        "  item_id INTEGER NOT NULL,"
        "  source_kind INTEGER NOT NULL,"
        "  remote_id INTEGER DEFAULT 0,"
        "  artwork_id TEXT NOT NULL,"
        "  PRIMARY KEY (item_id)"
        ");"
        /* Referenced cached item (2 tracks) */
        "INSERT INTO artwork_source VALUES ('ok-1', 0, 2, 'https://is1-ssl.mzstatic.com/ok1.jpg');"
        "INSERT INTO cache_items VALUES ('ok-1', 1, 'jpg', 'h1', 600, 600, 1);"
        "INSERT INTO item_to_artwork VALUES (1, 1, 0, 'ok-1');"
        "INSERT INTO item_to_artwork VALUES (2, 1, 0, 'ok-1');"
        /* Referenced deadlocked error items (direct + cloud, 3 tracks) */
        "INSERT INTO artwork_source VALUES ('err-direct', 0, 2, 'https://is1-ssl.mzstatic.com/e1.jpg');"
        "INSERT INTO cache_items VALUES ('err-direct', 1, 'jpg', NULL, 0, 0, 5);"
        "INSERT INTO item_to_artwork VALUES (3, 1, 0, 'err-direct');"
        "INSERT INTO artwork_source VALUES ('err-cloud', 0, 4, 'cloud-token-xyz');"
        "INSERT INTO cache_items VALUES ('err-cloud', 1, 'jpg', NULL, 0, 0, 5);"
        "INSERT INTO item_to_artwork VALUES (4, 1, 0, 'err-cloud');"
        "INSERT INTO item_to_artwork VALUES (5, 1, 0, 'err-cloud');"
        /* Referenced in-progress item */
        "INSERT INTO artwork_source VALUES ('prog-1', 0, 2, 'https://is1-ssl.mzstatic.com/p1.jpg');"
        "INSERT INTO cache_items VALUES ('prog-1', 1, 'jpg', NULL, 0, 0, 2);"
        "INSERT INTO item_to_artwork VALUES (6, 1, 0, 'prog-1');"
        /* Unreferenced dead orphans (status:-50 loop) */
        "INSERT INTO artwork_source VALUES ('orphan-prog', 0, 4, 'orphan-token-1');"
        "INSERT INTO cache_items VALUES ('orphan-prog', 1, 'jpg', NULL, 0, 0, 2);"
        "INSERT INTO artwork_source VALUES ('orphan-err', 0, 2, 'https://is1-ssl.mzstatic.com/o2.jpg');"
        "INSERT INTO cache_items VALUES ('orphan-err', 1, 'jpg', NULL, 0, 0, 5);"
        /* Unreferenced cached item (must be preserved safely!) */
        "INSERT INTO artwork_source VALUES ('orphan-ok', 0, 2, 'https://is1-ssl.mzstatic.com/o3.jpg');"
        "INSERT INTO cache_items VALUES ('orphan-ok', 1, 'jpg', 'h2', 600, 600, 1);";

    int rc = sq->exec(db, ddl, NULL, NULL, &sql_err);
    if (sql_err) sq->free_mem(sql_err);
    sq->close(db);
    return (rc == AM_SQLITE_OK) ? 0 : -1;
}

static int create_synthetic_db(const char *db_path) {
    return create_synthetic_db_ex(db_path, 0);
}

static void write_bytes_file(const char *path, const char *data) {
    wchar_t *wp = am_utf8_to_wide(path);
    if (!wp) return;
    FILE *fp = _wfopen(wp, L"wb");
    free(wp);
    if (!fp) return;
    fwrite(data, 1, strlen(data), fp);
    fclose(fp);
}

static void test_fake_ip_boundaries(void) {
    ASSERT_TRUE(am_is_fake_ip_address("198.18.0.1") == 1, "198.18.0.1 must be Fake-IP");
    ASSERT_TRUE(am_is_fake_ip_address("198.19.255.254") == 1, "198.19.255.254 must be Fake-IP");
    ASSERT_TRUE(am_is_fake_ip_address("198.17.255.255") == 0, "198.17.255.255 must not be Fake-IP");
    ASSERT_TRUE(am_is_fake_ip_address("198.20.0.1") == 0, "198.20.0.1 must not be Fake-IP");
    ASSERT_TRUE(am_is_fake_ip_address("17.253.144.10") == 0, "Apple CDN IP must not be Fake-IP");
    ASSERT_TRUE(am_is_fake_ip_address("::1") == 0, "IPv6 must not be Fake-IP");
    ASSERT_TRUE(am_is_fake_ip_address("invalid") == 0, "Invalid string must not be Fake-IP");
}

static void test_utf8_and_uri_encoding(void) {
    const char *sample = "C:\\Music\\Apple Music\\\xe4\xb8\xad\xe6\x96\x87\\artwork.sqlite";
    wchar_t *w = am_utf8_to_wide(sample);
    ASSERT_TRUE(w != NULL, "utf8_to_wide should succeed");
    char *back = am_wide_to_utf8(w);
    free(w);
    ASSERT_TRUE(back != NULL && strcmp(back, sample) == 0, "UTF-8 round-trip mismatch");
    free(back);

    char *uri = am_path_to_file_uri(sample, 1);
    ASSERT_TRUE(uri != NULL, "path_to_file_uri should succeed");
    ASSERT_TRUE(strstr(uri, "Apple%20Music") != NULL, "Spaces must be percent-encoded");
    ASSERT_TRUE(strstr(uri, "%E4%B8%AD%E6%96%87") != NULL, "UTF-8 bytes must be percent-encoded");
    ASSERT_TRUE(strstr(uri, "?mode=ro") != NULL, "Read-only query must be appended");
    free(uri);

    /* UNC path must encode as file://server/share/... (not file://///server/...). */
    char *unc_uri = am_path_to_file_uri("\\\\fileserver\\Music Share\\\xe4\xb8\xad\xe6\x96\x87\\artwork.sqlite", 1);
    ASSERT_TRUE(unc_uri != NULL, "UNC path_to_file_uri should succeed");
    ASSERT_TRUE(
        strcmp(unc_uri, "file://fileserver/Music%20Share/%E4%B8%AD%E6%96%87/artwork.sqlite?mode=ro") == 0,
        "UNC URI format mismatch"
    );
    free(unc_uri);

    /* Extended-length local path \\?\C:\... must strip \\?\ cleanly. */
    char *ext_uri = am_path_to_file_uri("\\\\?\\C:\\Music\\artwork.sqlite", 0);
    ASSERT_TRUE(ext_uri != NULL, "Extended path_to_file_uri should succeed");
    ASSERT_TRUE(strcmp(ext_uri, "file:///C:/Music/artwork.sqlite") == 0, "Extended path URI mismatch");
    free(ext_uri);

    /* PackageFamilyName validation for AUMID safety. */
    ASSERT_TRUE(am_is_valid_package_family_name("AppleInc.AppleMusicWin_nzyj5cx40ttqa", AM_DEFAULT_PACKAGE_NAME) == 1, "valid PFN");
    ASSERT_TRUE(am_is_valid_package_family_name("WARNING: noise\nAppleInc.AppleMusicWin_nzyj5cx40ttqa", AM_DEFAULT_PACKAGE_NAME) == 0, "multiline noise must be rejected");
    ASSERT_TRUE(am_is_valid_package_family_name("AppleInc.AppleMusicWin_bad space", AM_DEFAULT_PACKAGE_NAME) == 0, "whitespace must be rejected");
    ASSERT_TRUE(am_is_valid_package_family_name("OtherApp_12345", AM_DEFAULT_PACKAGE_NAME) == 0, "wrong prefix must be rejected");
    ASSERT_TRUE(am_is_valid_package_family_name("AppleInc.AppleMusicWin_", AM_DEFAULT_PACKAGE_NAME) == 0, "empty publisher suffix must be rejected");
}

static void test_stats_repair_and_idempotency(void) {
    char dir[MAX_PATH];
    ASSERT_TRUE(make_temp_dir(dir, sizeof(dir), "rep") == 0, "make_temp_dir failed");

    char art_dir[512];
    snprintf(art_dir, sizeof(art_dir), "%s\\artwork", dir);
    wchar_t *wart = am_utf8_to_wide(art_dir);
    CreateDirectoryW(wart, NULL);
    free(wart);
    char img_path[640];
    snprintf(img_path, sizeof(img_path), "%s\\ok1.jpg", art_dir);
    write_bytes_file(img_path, "fakejpeg");

    char db[512];
    snprintf(db, sizeof(db), "%s\\artwork.sqlite", dir);
    ASSERT_TRUE(create_synthetic_db(db) == 0, "create_synthetic_db failed");

    char err[256] = {0};
    AmLibraryStats st;
    ASSERT_TRUE(am_db_query_stats(db, 1, 5000, &st, err, sizeof(err)) == 0, err);
    ASSERT_TRUE(strcmp(st.integrity_check, "ok") == 0, "integrity should be ok");
    ASSERT_EQ_I64(st.cached_total, 2, "cached_total");
    ASSERT_EQ_I64(st.cached_referenced, 1, "cached_referenced");
    ASSERT_EQ_I64(st.cached_orphaned, 1, "cached_orphaned");
    ASSERT_EQ_I64(st.ref_in_progress, 1, "ref_in_progress");
    ASSERT_EQ_I64(st.ref_error, 2, "ref_error");
    ASSERT_EQ_I64(st.orphan_in_progress, 1, "orphan_in_progress");
    ASSERT_EQ_I64(st.orphan_error, 1, "orphan_error");
    ASSERT_EQ_I64(st.total_track_mappings, 6, "total_track_mappings");
    ASSERT_EQ_I64(st.affected_tracks_error, 3, "affected_tracks_error");
    ASSERT_EQ_I64(st.error_by_loc_count, 2, "error_by_loc_count");
    ASSERT_EQ_I64(st.disk_file_count, 1, "disk_file_count");
    ASSERT_EQ_I64(st.disk_size_bytes, 8, "disk_size_bytes");

    AmRepairResult res;
    ASSERT_TRUE(am_db_repair(db, 1, 3, 1, 5000, &res, err, sizeof(err)) == 0, err);
    ASSERT_TRUE(res.backup_path[0] != '\0', "backup_path should be populated");
    ASSERT_EQ_I64(res.reset_error_count, 2, "reset_error_count");
    ASSERT_EQ_I64(res.cleaned_orphan_count, 2, "cleaned_orphan_count");
    ASSERT_EQ_I64(res.cleaned_source_count, 2, "cleaned_source_count");
    ASSERT_TRUE(strcmp(res.integrity_check, "ok") == 0, "post-repair integrity");
    ASSERT_EQ_I64(res.pending_download_count, 3, "pending_download_count");

    /* Verify post-repair state preserves cached_orphaned=1. */
    AmLibraryStats after;
    ASSERT_TRUE(am_db_query_stats(db, 1, 5000, &after, err, sizeof(err)) == 0, err);
    ASSERT_EQ_I64(after.cached_total, 2, "cached_total preserved");
    ASSERT_EQ_I64(after.cached_orphaned, 1, "cached_orphaned preserved");
    ASSERT_EQ_I64(after.ref_error, 0, "ref_error cleared");
    ASSERT_EQ_I64(after.orphan_in_progress + after.orphan_error, 0, "orphans cleaned");

    /* Second repair must be idempotent and skip creating a new backup. */
    AmRepairResult second;
    ASSERT_TRUE(am_db_repair(db, 1, 3, 1, 5000, &second, err, sizeof(err)) == 0, err);
    ASSERT_TRUE(second.backup_path[0] == '\0', "idempotent run must not create backup");
    ASSERT_EQ_I64(second.reset_error_count, 0, "second reset_error_count");
    ASSERT_EQ_I64(second.cleaned_orphan_count, 0, "second cleaned_orphan_count");

    rm_tree(dir);
}

static void test_schema_guard(void) {
    char dir[MAX_PATH];
    ASSERT_TRUE(make_temp_dir(dir, sizeof(dir), "schema") == 0, "make_temp_dir failed");
    char db[512];
    snprintf(db, sizeof(db), "%s\\artwork.sqlite", dir);

    char err[256] = {0};
    const AmSqliteApi *sq = am_sqlite_get(err, sizeof(err));
    ASSERT_TRUE(sq != NULL, "sqlite load");
    sqlite3 *conn = NULL;
    ASSERT_TRUE(sq->open_v2(db, &conn, AM_SQLITE_OPEN_READWRITE | AM_SQLITE_OPEN_CREATE, NULL) == AM_SQLITE_OK, "open");
    sq->exec(conn, "CREATE TABLE cache_items (artwork_id TEXT PRIMARY KEY);", NULL, NULL, NULL);
    sq->close(conn);

    AmLibraryStats st;
    ASSERT_TRUE(am_db_query_stats(db, 0, 5000, &st, err, sizeof(err)) == -2, "expected schema error -2");

    AmRepairResult res;
    ASSERT_TRUE(am_db_repair(db, 1, 3, 1, 5000, &res, err, sizeof(err)) == -2, "expected repair schema error -2");

    rm_tree(dir);
}

static void test_backup_sidecars_rotation_restore(void) {
    char dir[MAX_PATH];
    ASSERT_TRUE(make_temp_dir(dir, sizeof(dir), "bak") == 0, "make_temp_dir failed");
    char db[512];
    snprintf(db, sizeof(db), "%s\\artwork.sqlite", dir);
    ASSERT_TRUE(create_synthetic_db(db) == 0, "create_synthetic_db failed");

    char wal[640], shm[640];
    snprintf(wal, sizeof(wal), "%s-wal", db);
    snprintf(shm, sizeof(shm), "%s-shm", db);
    write_bytes_file(wal, "wal-bytes");
    write_bytes_file(shm, "shm-bytes");

    char b1[1024], b2[1024], b3[1024], err[256] = {0};
    ASSERT_TRUE(am_db_backup(db, 2, b1, sizeof(b1), err, sizeof(err)) == 0, err);
    char b1_wal[1040];
    snprintf(b1_wal, sizeof(b1_wal), "%s-wal", b1);
    ASSERT_TRUE(am_file_exists(b1_wal), "WAL sidecar should be backed up");

    Sleep(15);
    ASSERT_TRUE(am_db_backup(db, 2, b2, sizeof(b2), err, sizeof(err)) == 0, err);
    Sleep(15);
    ASSERT_TRUE(am_db_backup(db, 2, b3, sizeof(b3), err, sizeof(err)) == 0, err);

    AmBackupList list;
    ASSERT_TRUE(am_db_list_backups(db, &list, err, sizeof(err)) == 0, err);
    ASSERT_EQ_I64(list.count, 2, "rotation should keep latest 2");
    ASSERT_TRUE(!am_file_exists(b1), "oldest backup should be pruned");
    am_db_free_backup_list(&list);

    am_delete_file_if_exists(wal);
    am_delete_file_if_exists(shm);
    AmRepairResult res;
    ASSERT_TRUE(am_db_repair(db, 1, 2, 0, 5000, &res, err, sizeof(err)) == 0, err);

    char safety[1024] = {0};
    ASSERT_TRUE(am_db_restore(db, b3, 1, safety, sizeof(safety), err, sizeof(err)) == 0, err);
    ASSERT_TRUE(safety[0] != '\0' && am_file_exists(safety), "safety backup must exist");

    AmLibraryStats restored;
    ASSERT_TRUE(am_db_query_stats(db, 1, 5000, &restored, err, sizeof(err)) == 0, err);
    ASSERT_EQ_I64(restored.ref_error, 2, "restored ref_error");
    ASSERT_EQ_I64(restored.orphan_error + restored.orphan_in_progress, 2, "restored orphans");

    rm_tree(dir);
}

static void test_wal_mode_backup_repair_restore(void) {
    char dir[MAX_PATH];
    ASSERT_TRUE(make_temp_dir(dir, sizeof(dir), "wal") == 0, "make_temp_dir failed");
    char db[512];
    snprintf(db, sizeof(db), "%s\\artwork.sqlite", dir);
    ASSERT_TRUE(create_synthetic_db_ex(db, 1) == 0, "create_synthetic_db_ex WAL failed");

    char err[256] = {0};
    const AmSqliteApi *sq = am_sqlite_get(err, sizeof(err));
    ASSERT_TRUE(sq != NULL, "sqlite load");

    /* Hold an active WAL connection so a real committed frame stays in -wal (uncheckpointed). */
    sqlite3 *conn = NULL;
    ASSERT_TRUE(sq->open_v2(db, &conn, AM_SQLITE_OPEN_READWRITE, NULL) == AM_SQLITE_OK, "open WAL conn");
    char *sql_err = NULL;
    const char *wal_insert =
        "INSERT INTO artwork_source VALUES ('err-wal', 0, 2, 'https://is1-ssl.mzstatic.com/wal.jpg');"
        "INSERT INTO cache_items VALUES ('err-wal', 1, 'jpg', NULL, 0, 0, 5);"
        "INSERT INTO item_to_artwork VALUES (7, 1, 0, 'err-wal');";
    ASSERT_TRUE(sq->exec(conn, wal_insert, NULL, NULL, &sql_err) == AM_SQLITE_OK, "insert into WAL");
    if (sql_err) sq->free_mem(sql_err);

    char wal_path[640];
    snprintf(wal_path, sizeof(wal_path), "%s-wal", db);
    uint64_t wal_sz = 0;
    ASSERT_TRUE(am_file_exists(wal_path) && am_file_stat(wal_path, &wal_sz, NULL) == 0 && wal_sz > 0, "real -wal must exist and be non-empty");

    char bak[1024] = {0};
    ASSERT_TRUE(am_db_backup(db, 3, bak, sizeof(bak), err, sizeof(err)) == 0, err);
    char bak_wal[1040];
    snprintf(bak_wal, sizeof(bak_wal), "%s-wal", bak);
    ASSERT_TRUE(am_file_exists(bak_wal), "backup must capture real -wal sidecar");

    sq->close(conn);

    /* Repair clears all 3 status=5 items (including err-wal). */
    AmRepairResult rep;
    ASSERT_TRUE(am_db_repair(db, 1, 3, 0, 5000, &rep, err, sizeof(err)) == 0, err);
    ASSERT_EQ_I64(rep.reset_error_count, 3, "WAL repair must reset all 3 errors");

    /* Restore from the WAL backup and confirm the uncheckpointed WAL row comes back cleanly. */
    char safety[1024] = {0};
    ASSERT_TRUE(am_db_restore(db, bak, 1, safety, sizeof(safety), err, sizeof(err)) == 0, err);
    AmLibraryStats restored;
    ASSERT_TRUE(am_db_query_stats(db, 1, 5000, &restored, err, sizeof(err)) == 0, err);
    ASSERT_TRUE(strcmp(restored.integrity_check, "ok") == 0, "restored WAL integrity must be ok");
    ASSERT_EQ_I64(restored.ref_error, 3, "restored WAL DB must include uncheckpointed WAL frame");

    rm_tree(dir);
}

static void test_restore_oldest_and_rollback_safety(void) {
    char dir[MAX_PATH];
    ASSERT_TRUE(make_temp_dir(dir, sizeof(dir), "rst") == 0, "make_temp_dir failed");
    char db[512];
    snprintf(db, sizeof(db), "%s\\artwork.sqlite", dir);
    ASSERT_TRUE(create_synthetic_db_ex(db, 1) == 0, "create_synthetic_db_ex failed");

    char err[256] = {0};
    /* Create 6 backups (keep=0 => keep all) so oldest is beyond any keep=5 cutoff. */
    char oldest[1024] = {0};
    for (int k = 0; k < 6; k++) {
        char bak[1024] = {0};
        ASSERT_TRUE(am_db_backup(db, 0, bak, sizeof(bak), err, sizeof(err)) == 0, err);
        if (k == 0) {
            snprintf(oldest, sizeof(oldest), "%s", bak);
        }
        Sleep(5);
    }

    /* Mutate live DB via repair (ref_error becomes 0). */
    AmRepairResult rep;
    ASSERT_TRUE(am_db_repair(db, 1, 0, 0, 5000, &rep, err, sizeof(err)) == 0, err);

    /* Restoring the 6th-oldest backup with safety_backup=1 must NOT prune `oldest`. */
    char safety[1024] = {0};
    ASSERT_TRUE(am_db_restore(db, oldest, 1, safety, sizeof(safety), err, sizeof(err)) == 0, err);
    ASSERT_TRUE(am_file_exists(oldest), "oldest backup must not be deleted during restore");
    ASSERT_TRUE(safety[0] != '\0' && am_file_exists(safety), "safety backup must exist");

    AmLibraryStats st;
    ASSERT_TRUE(am_db_query_stats(db, 1, 5000, &st, err, sizeof(err)) == 0, err);
    ASSERT_EQ_I64(st.ref_error, 2, "restored oldest backup ref_error");

    /* Guard against restoring DB onto itself. */
    ASSERT_TRUE(am_db_restore(db, db, 1, safety, sizeof(safety), err, sizeof(err)) != 0, "same-file restore must fail");

    /* Restoring a corrupt backup must fail AND automatically roll back live DB from safety snapshot. */
    char corrupt[640];
    snprintf(corrupt, sizeof(corrupt), "%s\\corrupt.bak", dir);
    write_bytes_file(corrupt, "definitely-not-a-valid-sqlite-database");
    ASSERT_TRUE(am_db_restore(db, corrupt, 1, safety, sizeof(safety), err, sizeof(err)) != 0, "corrupt restore must fail");
    ASSERT_TRUE(strstr(err, "rolled back") != NULL, "error should confirm automatic rollback");

    ASSERT_TRUE(am_db_query_stats(db, 1, 5000, &st, err, sizeof(err)) == 0, "live DB must survive corrupt restore");
    ASSERT_TRUE(strcmp(st.integrity_check, "ok") == 0, "rolled-back DB integrity must be ok");
    ASSERT_EQ_I64(st.ref_error, 2, "rolled-back DB must preserve prior ref_error");

    rm_tree(dir);
}

static void test_recommendations_and_url_sample(void) {
    char dir[MAX_PATH];
    ASSERT_TRUE(make_temp_dir(dir, sizeof(dir), "diag") == 0, "make_temp_dir failed");
    char db[512];
    snprintf(db, sizeof(db), "%s\\artwork.sqlite", dir);
    ASSERT_TRUE(create_synthetic_db(db) == 0, "create_synthetic_db failed");

    char err[256] = {0};
    char **urls = NULL;
    size_t ucount = 0;
    ASSERT_TRUE(am_db_sample_direct_urls(db, 2, &urls, &ucount, err, sizeof(err)) == 0, err);
    ASSERT_EQ_I64(ucount, 2, "sample count");
    ASSERT_TRUE(strstr(urls[0], "e1.jpg") != NULL, "error URL must be prioritized");
    am_db_free_url_list(urls, ucount);

    AmDiagReport rep;
    memset(&rep, 0, sizeof(rep));
    ASSERT_TRUE(am_db_query_stats(db, 1, 5000, &rep.stats, err, sizeof(err)) == 0, err);
    rep.dns_count = 1;
    rep.dns_checks[0].is_fake_ip = 1;
    rep.uwp_checked = 1;
    rep.uwp_exempt = 0;
    am_build_recommendations(&rep);
    ASSERT_EQ_I64(rep.rec_count, 4, "expected 4 recommendations");

    rm_tree(dir);
}

static const char *g_exe_path = NULL;

static int run_exe_capture(const char *args_utf8, char *out_buf, size_t out_len) {
    if (out_buf && out_len > 0) out_buf[0] = '\0';
    char cmd[2048];
    snprintf(cmd, sizeof(cmd), "\"%s\" %s", g_exe_path, args_utf8);
    wchar_t *wcmd = am_utf8_to_wide(cmd);
    if (!wcmd) return -1;

    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    sa.lpSecurityDescriptor = NULL;

    HANDLE read_pipe = NULL;
    HANDLE write_pipe = NULL;
    if (!CreatePipe(&read_pipe, &write_pipe, &sa, 0)) {
        free(wcmd);
        return -1;
    }
    SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = write_pipe;
    si.hStdError = write_pipe;

    BOOL ok = CreateProcessW(NULL, wcmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    free(wcmd);
    CloseHandle(write_pipe);
    if (!ok) {
        CloseHandle(read_pipe);
        return -1;
    }

    size_t used = 0;
    for (;;) {
        char chunk[512];
        DWORD got = 0;
        if (!ReadFile(read_pipe, chunk, (DWORD)sizeof(chunk), &got, NULL) || got == 0) {
            break;
        }
        if (out_buf && used + 1 < out_len) {
            size_t avail = out_len - used - 1;
            size_t take = (got < avail) ? (size_t)got : avail;
            memcpy(out_buf + used, chunk, take);
            used += take;
        }
    }
    if (out_buf && out_len > 0) out_buf[used] = '\0';

    WaitForSingleObject(pi.hProcess, 15000);
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(read_pipe);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (int)exit_code;
}

static void test_cli_smoke(void) {
    if (!g_exe_path) return;
    char dir[MAX_PATH];
    ASSERT_TRUE(make_temp_dir(dir, sizeof(dir), "cli") == 0, "make_temp_dir failed");

    /* Use a Chinese subdirectory to verify UTF-8 CLI arguments end-to-end. */
    char sub[512];
    snprintf(sub, sizeof(sub), "%s\\\xe4\xb8\xad\xe6\x96\x87\xe8\xb5\x84\xe6\x96\x99\xe5\xba\x93", dir);
    wchar_t *wsub = am_utf8_to_wide(sub);
    ASSERT_TRUE(wsub != NULL && CreateDirectoryW(wsub, NULL), "create Chinese subdir");
    free(wsub);

    char db[640];
    snprintf(db, sizeof(db), "%s\\artwork.sqlite", sub);
    ASSERT_TRUE(create_synthetic_db_ex(db, 1) == 0, "create_synthetic_db_ex failed");

    char args[1024];
    char out[8192];

    snprintf(args, sizeof(args), "diagnose --db \"%s\" --no-network --json", db);
    ASSERT_EQ_I64(run_exe_capture(args, out, sizeof(out)), 0, "cli diagnose");
    ASSERT_TRUE(strstr(out, "\"ref_error\": 2") != NULL, "diagnose JSON ref_error");
    ASSERT_TRUE(strstr(out, "\"orphan_dead\": 2") != NULL, "diagnose JSON orphan_dead");
    ASSERT_TRUE(strstr(out, "\"needs_repair\": true") != NULL, "diagnose JSON needs_repair");
    ASSERT_TRUE(strstr(out, "\"integrity_check\": \"ok\"") != NULL, "diagnose JSON integrity");

    snprintf(args, sizeof(args), "--db \"%s\" --dry-run", db);
    ASSERT_EQ_I64(run_exe_capture(args, out, sizeof(out)), 0, "cli dry-run");

    AmLibraryStats st;
    char err[256] = {0};
    ASSERT_TRUE(am_db_query_stats(db, 0, 5000, &st, err, sizeof(err)) == 0, err);
    ASSERT_EQ_I64(st.ref_error, 2, "dry-run must not mutate DB");

    /* --no-clean-orphans unlocks status=5 while keeping dead orphans intact. */
    snprintf(args, sizeof(args), "repair --db \"%s\" --no-stop --no-launch --no-clean-orphans", db);
    ASSERT_EQ_I64(run_exe_capture(args, out, sizeof(out)), 0, "cli repair --no-clean-orphans");
    ASSERT_TRUE(am_db_query_stats(db, 0, 5000, &st, err, sizeof(err)) == 0, err);
    ASSERT_EQ_I64(st.ref_error, 0, "repair must clear ref_error");
    ASSERT_EQ_I64(st.orphan_in_progress + st.orphan_error, 2, "--no-clean-orphans must preserve orphans");

    snprintf(args, sizeof(args), "backups --db \"%s\" --json", db);
    ASSERT_EQ_I64(run_exe_capture(args, out, sizeof(out)), 0, "cli backups");
    ASSERT_TRUE(out[0] == '[' && strstr(out, "\"path\":") != NULL, "backups JSON format");

    snprintf(args, sizeof(args), "restore --db \"%s\" --no-stop", db);
    ASSERT_EQ_I64(run_exe_capture(args, out, sizeof(out)), 0, "cli restore");
    ASSERT_TRUE(am_db_query_stats(db, 0, 5000, &st, err, sizeof(err)) == 0, err);
    ASSERT_EQ_I64(st.ref_error, 2, "restore must bring back ref_error");

    /* Error path checks: bad command, invalid integer, unsupported --json, missing DB. */
    ASSERT_TRUE(run_exe_capture("diagnos", out, sizeof(out)) != 0, "unknown command must fail");
    ASSERT_TRUE(run_exe_capture("repair --keep-backups -1", out, sizeof(out)) != 0, "negative --keep-backups must fail");
    snprintf(args, sizeof(args), "repair --db \"%s\" --json", db);
    ASSERT_TRUE(run_exe_capture(args, out, sizeof(out)) != 0, "repair --json must be rejected");
    snprintf(args, sizeof(args), "diagnose --db \"%s\\missing.sqlite\" --no-network", sub);
    ASSERT_TRUE(run_exe_capture(args, out, sizeof(out)) != 0, "missing DB must fail");

    rm_tree(dir);
}

int wmain(int argc, wchar_t **wargv) {
    char *exe_owned = NULL;
    if (argc > 1) {
        exe_owned = am_wide_to_utf8(wargv[1]);
        g_exe_path = exe_owned;
    }

    puts("=== Apple Music Artwork Reviver C Test Suite ===");
    run_test("fake_ip_boundaries", test_fake_ip_boundaries);
    run_test("utf8_and_uri_encoding", test_utf8_and_uri_encoding);
    run_test("stats_repair_and_idempotency", test_stats_repair_and_idempotency);
    run_test("schema_guard", test_schema_guard);
    run_test("backup_sidecars_rotation_restore", test_backup_sidecars_rotation_restore);
    run_test("wal_mode_backup_repair_restore", test_wal_mode_backup_repair_restore);
    run_test("restore_oldest_and_rollback_safety", test_restore_oldest_and_rollback_safety);
    run_test("recommendations_and_url_sample", test_recommendations_and_url_sample);
    if (g_exe_path) {
        run_test("cli_smoke", test_cli_smoke);
    }

    free(exe_owned);
    printf("------------------------------------------------\n");
    printf("Passed: %d | Failed: %d\n", g_passed, g_failed);
    return (g_failed == 0) ? 0 : 1;
}
