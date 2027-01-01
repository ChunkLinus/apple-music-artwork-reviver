#define WIN32_LEAN_AND_MEAN
#include "db.h"
#include "diagnostics.h"
#include "fetcher.h"
#include "inflate.h"
#include "musicdb.h"
#include "platform_win.h"
#include "sqlite_shim.h"

#include <windows.h>
#include <bcrypt.h>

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

static void test_url_builder_and_safety(void) {
    char url[1280];
    ASSERT_TRUE(am_build_artwork_download_url(
        AM_LOC_DIRECT_URL,
        "https://is1-ssl.mzstatic.com/image/thumb/Music1/v4/a/cover.jpg/1200x1200bb.jpg",
        url, sizeof(url)) == 1, "direct normal URL");
    ASSERT_TRUE(strcmp(url, "https://is1-ssl.mzstatic.com/image/thumb/Music1/v4/a/cover.jpg/1200x1200bb.jpg") == 0,
                "direct normal URL verbatim");

    ASSERT_TRUE(am_build_artwork_download_url(
        AM_LOC_DIRECT_URL,
        "https://is1-ssl.mzstatic.com/image/thumb/Music211/v4/b/cover.jpg/{w}x{h}ac.{f}",
        url, sizeof(url)) == 1, "direct template URL");
    ASSERT_TRUE(strcmp(url, "https://is1-ssl.mzstatic.com/image/thumb/Music211/v4/b/cover.jpg/600x600ac.jpg") == 0,
                "template expansion mismatch");

    ASSERT_TRUE(am_build_artwork_download_url(
        AM_LOC_CLOUD_TOKEN,
        "Music126/v4/8c/f0/74/8cf074d9-7183-73c8-0663-0edcbf960c67/cover.jpg",
        url, sizeof(url)) == 1, "cloud token v4");
    ASSERT_TRUE(strcmp(url, "https://is1-ssl.mzstatic.com/image/thumb/Music126/v4/8c/f0/74/8cf074d9-7183-73c8-0663-0edcbf960c67/cover.jpg/1200x1200bb.jpg") == 0,
                "cloud token v4 url mismatch");

    ASSERT_TRUE(am_build_artwork_download_url(AM_LOC_CLOUD_TOKEN, "Features/07/83/d4/dj.hhzvepsc.jpg", url, sizeof(url)) == 1,
                "legacy Features token");
    ASSERT_TRUE(am_build_artwork_download_url(AM_LOC_CLOUD_TOKEN, "Music/y2005/m01/d20/h14/s05.bkornbke.jpg", url, sizeof(url)) == 1,
                "legacy Music/y2005 token");

    /* Non-CDN tokens must be rejected cleanly. */
    ASSERT_TRUE(am_build_artwork_download_url(
        AM_LOC_CLOUD_TOKEN,
        "da5b8832dca2b803179260076d639889c16fcbb590b8a2fa772473a3f4b585d7",
        url, sizeof(url)) == 0, "64-hex upload hash must be rejected");
    ASSERT_TRUE(am_build_artwork_download_url(AM_LOC_CLOUD_TOKEN, "rt.1952427845", url, sizeof(url)) == 0,
                "rt.* token must be rejected");
    ASSERT_TRUE(am_build_artwork_download_url(AM_LOC_CLOUD_TOKEN, "Music126/../secret.jpg", url, sizeof(url)) == 0,
                "path traversal must be rejected");
    ASSERT_TRUE(am_build_artwork_download_url(AM_LOC_CLOUD_TOKEN, "https://evil/a.jpg", url, sizeof(url)) == 0,
                "full URL in CloudToken must be rejected");

    ASSERT_TRUE(am_is_safe_artwork_id("2B36BB07-2599-418A-A719-5DB8CEDCCCFA") == 1, "UUID must be safe");
    ASSERT_TRUE(am_is_safe_artwork_id("../escape") == 0, "traversal ID must be rejected");
    ASSERT_TRUE(am_is_safe_artwork_id("") == 0, "empty ID must be rejected");
}

static void test_crypto_and_image_parsers(void) {
    char hex[65];
    ASSERT_TRUE(am_sha256_hex_upper((const uint8_t *)"", 0, hex) == 0, "sha256 empty");
    ASSERT_TRUE(strcmp(hex, "E3B0C44298FC1C149AFBF4C8996FB92427AE41E4649B934CA495991B7852B855") == 0, "sha256 empty digest");

    ASSERT_TRUE(am_sha256_hex_upper((const uint8_t *)"abc", 3, hex) == 0, "sha256 abc");
    ASSERT_TRUE(strcmp(hex, "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD") == 0, "sha256 abc digest");

    /* NIST FIPS-197 Appendix B AES-128-ECB test vector. */
    static const uint8_t kKey[16] = {
        0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
        0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f
    };
    static const uint8_t kCipher[16] = {
        0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30,
        0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4, 0xc5, 0x5a
    };
    static const uint8_t kExpectPlain[16] = {
        0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
        0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff
    };
    uint8_t plain[16];
    ASSERT_TRUE(am_aes128_ecb_decrypt(kKey, kCipher, plain, 16) == 0, "aes128 decrypt");
    ASSERT_TRUE(memcmp(plain, kExpectPlain, 16) == 0, "aes128 NIST vector mismatch");
    ASSERT_TRUE(am_aes128_ecb_decrypt(kKey, kCipher, plain, 15) != 0, "non-multiple of 16 must fail");

    /* Minimal synthetic JPEG with SOF0 (1200x900). */
    static const uint8_t kJpeg[] = {
        0xFF, 0xD8,
        0xFF, 0xE0, 0x00, 0x04, 0x00, 0x00,
        0xFF, 0xC0, 0x00, 0x0B, 0x08,
        0x03, 0x84, /* height = 900 */
        0x04, 0xB0, /* width  = 1200 */
        0x01, 0x01, 0x11, 0x00,
        0xFF, 0xD9
    };
    char ext[16];
    int w = 0, h = 0;
    ASSERT_TRUE(am_parse_image_info(kJpeg, sizeof(kJpeg), ext, sizeof(ext), &w, &h) == 1, "parse JPEG");
    ASSERT_TRUE(strcmp(ext, "jpeg") == 0 && w == 1200 && h == 900, "JPEG info mismatch");

    /* Minimal synthetic PNG header + IHDR (600x400). */
    static const uint8_t kPng[] = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
        0x00, 0x00, 0x00, 0x0D, 'I', 'H', 'D', 'R',
        0x00, 0x00, 0x02, 0x58, /* width  = 600 */
        0x00, 0x00, 0x01, 0x90  /* height = 400 */
    };
    ASSERT_TRUE(am_parse_image_info(kPng, sizeof(kPng), ext, sizeof(ext), &w, &h) == 1, "parse PNG");
    ASSERT_TRUE(strcmp(ext, "png") == 0 && w == 600 && h == 400, "PNG info mismatch");

    const char *html = "<html><body>404 Not Found</body></html>";
    ASSERT_TRUE(am_parse_image_info((const uint8_t *)html, strlen(html), ext, sizeof(ext), &w, &h) == 0,
                "HTML must be rejected");
}

static void test_zlib_inflater(void) {
    static const uint8_t kZlibStored[] = {
        0x78, 0x01, 0x01, 0x11, 0x00, 0xee, 0xff,
        0x68, 0x65, 0x6c, 0x6c, 0x6f, 0x20, 0x73, 0x74,
        0x6f, 0x72, 0x65, 0x64, 0x20, 0x7a, 0x6c, 0x69,
        0x62, 0x3b, 0xb3, 0x06, 0x97
    };
    static const uint8_t kZlibFixed[] = {
        0x78, 0x01, 0xcb, 0x48, 0xcd, 0xc9, 0xc9, 0x57,
        0x40, 0x26, 0xd3, 0x32, 0x2b, 0x52, 0x53, 0x14,
        0x32, 0x4a, 0xd3, 0xd2, 0x72, 0x13, 0xf3, 0x14,
        0x01, 0xc5, 0xf2, 0x0b, 0xd3
    };
    static const uint8_t kZlibDyn[] = {
        0x78, 0xda, 0xed, 0x8f, 0xc9, 0x4e, 0x04, 0x31, 0x0c, 0x44, 0x7f, 0xc5, 0x23, 0xe0, 0xc4, 0x80,
        0xd8, 0x97, 0x03, 0x12, 0xfb, 0xda, 0xec, 0x0c, 0xab, 0x10, 0xf2, 0x24, 0xa6, 0x31, 0xc4, 0x49,
        0x77, 0xc7, 0x19, 0x06, 0x10, 0xff, 0x4e, 0x86, 0xfe, 0x0b, 0xc4, 0xcd, 0x96, 0xab, 0x5e, 0xb9,
        0x8a, 0xd0, 0x90, 0x00, 0x57, 0x31, 0x09, 0xd8, 0xe0, 0x42, 0x03, 0x91, 0x15, 0x50, 0x48, 0xbb,
        0x60, 0x82, 0x8f, 0x64, 0x94, 0x34, 0x35, 0x80, 0x96, 0x2b, 0x8e, 0x86, 0x7d, 0x09, 0xe4, 0x38,
        0x1f, 0x23, 0xd9, 0x6c, 0x00, 0xe2, 0x14, 0x25, 0x58, 0x50, 0x92, 0x2a, 0x9b, 0xd9, 0x1b, 0xb6,
        0x6c, 0x93, 0x57, 0x48, 0x0a, 0x0e, 0xfb, 0x19, 0x0f, 0xa4, 0x2d, 0x9a, 0x40, 0xb0, 0xf4, 0x08,
        0xe8, 0xb8, 0x4e, 0x38, 0x0d, 0x3d, 0x05, 0xf2, 0x2c, 0x99, 0x0d, 0xc2, 0xa3, 0x61, 0x90, 0x57,
        0x94, 0x2e, 0xd4, 0x89, 0x23, 0xf8, 0x10, 0xb5, 0x49, 0x16, 0x68, 0x48, 0x8d, 0x61, 0x45, 0xe5,
        0xe0, 0x21, 0x39, 0x87, 0x62, 0x42, 0x4b, 0x1e, 0x89, 0x38, 0xf2, 0x28, 0xe9, 0x17, 0xc9, 0x55,
        0x16, 0x03, 0x61, 0x7e, 0x5c, 0xf2, 0x4f, 0xa1, 0x2d, 0x90, 0xa3, 0xb4, 0x03, 0xc5, 0x7f, 0xcf,
        0x3f, 0xd5, 0x73, 0x66, 0x76, 0x6e, 0x7e, 0x61, 0x71, 0x69, 0x79, 0x65, 0x15, 0xfb, 0xc6, 0xd2,
        0x73, 0xf9, 0xc2, 0xaf, 0x6f, 0x4e, 0x7c, 0xa8, 0xea, 0x26, 0x6a, 0x1a, 0xbc, 0x0f, 0x3f, 0x3e,
        0x37, 0x36, 0xb7, 0xb6, 0x77, 0x76, 0xf7, 0xf6, 0x0f, 0x0e, 0x8f, 0x8a, 0xe3, 0x93, 0xd3, 0xb3,
        0xf3, 0x8b, 0xcb, 0xab, 0xde, 0xf5, 0xcd, 0xed, 0xdd, 0xfd, 0xd3, 0xe4, 0xd4, 0xda, 0xc3, 0xe3,
        0xd7, 0x77, 0x67, 0x7d, 0x6c, 0x7c, 0xe2, 0x07, 0xaf, 0x82, 0x19, 0x42
    };

    uint8_t *out = NULL;
    size_t out_len = 0;
    char err[256] = {0};

    ASSERT_TRUE(am_zlib_decompress(kZlibStored, sizeof(kZlibStored), &out, &out_len, 1024, err, sizeof(err)) == 0, err);
    ASSERT_EQ_I64(out_len, 17, "stored len");
    ASSERT_TRUE(memcmp(out, "hello stored zlib", 17) == 0, "stored payload");
    free(out);

    ASSERT_TRUE(am_zlib_decompress(kZlibFixed, sizeof(kZlibFixed), &out, &out_len, 1024, err, sizeof(err)) == 0, err);
    ASSERT_EQ_I64(out_len, 32, "fixed len");
    ASSERT_TRUE(memcmp(out, "hello hello hello fixed huffman!", 32) == 0, "fixed payload");
    free(out);

    ASSERT_TRUE(am_zlib_decompress(kZlibDyn, sizeof(kZlibDyn), &out, &out_len, 4096, err, sizeof(err)) == 0, err);
    ASSERT_EQ_I64(out_len, 771, "dynamic len");
    ASSERT_TRUE(memcmp(out, "Lorem ipsum dolor sit amet, cons", 32) == 0, "dynamic head");
    free(out);

    /* Corrupted Adler-32 trailer must fail cleanly. */
    uint8_t bad[sizeof(kZlibStored)];
    memcpy(bad, kZlibStored, sizeof(bad));
    bad[sizeof(bad) - 1] ^= 0xFF;
    ASSERT_TRUE(am_zlib_decompress(bad, sizeof(bad), &out, &out_len, 1024, err, sizeof(err)) != 0,
                "corrupted adler32 must fail");
}

static void test_fetched_batch_backfill(void) {
    char dir[MAX_PATH];
    ASSERT_TRUE(make_temp_dir(dir, sizeof(dir), "bf") == 0, "make_temp_dir failed");
    char db[512];
    snprintf(db, sizeof(db), "%s\\artwork.sqlite", dir);
    ASSERT_TRUE(create_synthetic_db(db) == 0, "create_synthetic_db failed");

    char err[256] = {0};
    AmPendingArtwork *items = NULL;
    size_t count = 0;
    ASSERT_TRUE(am_db_list_pending_artwork(db, 5000, &items, &count, err, sizeof(err)) == 0, err);
    ASSERT_EQ_I64(count, 3, "expected 3 referenced pending items (2 error + 1 in_progress)");
    int saw_non_cdn = 0;
    for (size_t i = 0; i < count; i++) {
        if (strcmp(items[i].artwork_id, "err-cloud") == 0) {
            ASSERT_TRUE(items[i].can_direct_fetch == 0, "synthetic non-slash token must not be direct-fetchable");
            saw_non_cdn = 1;
        }
    }
    ASSERT_TRUE(saw_non_cdn == 1, "must include err-cloud");
    free(items);

    AmFetchedUpdate upd;
    memset(&upd, 0, sizeof(upd));
    strcpy(upd.artwork_id, "err-direct");
    upd.size_kind = 1;
    strcpy(upd.extension, "jpeg");
    strcpy(upd.image_hash, "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
    upd.width = 1200;
    upd.height = 1200;

    int updated = 0;
    ASSERT_TRUE(am_db_apply_fetched_batch(db, &upd, 1, 5000, &updated, err, sizeof(err)) == 0, err);
    ASSERT_EQ_I64(updated, 1, "expected 1 updated row");

    AmLibraryStats st;
    ASSERT_TRUE(am_db_query_stats(db, 1, 5000, &st, err, sizeof(err)) == 0, err);
    ASSERT_TRUE(strcmp(st.integrity_check, "ok") == 0, "integrity ok after backfill");
    ASSERT_EQ_I64(st.cached_total, 3, "cached_total increased to 3");
    ASSERT_EQ_I64(st.ref_error, 1, "ref_error decreased to 1");

    /* Confirm artwork_source was NOT modified. */
    const AmSqliteApi *sq = am_sqlite_get(err, sizeof(err));
    sqlite3 *conn = NULL;
    ASSERT_TRUE(sq && sq->open_v2(db, &conn, AM_SQLITE_OPEN_READONLY, NULL) == AM_SQLITE_OK, "open ro");
    sqlite3_stmt *stmt = NULL;
    ASSERT_TRUE(sq->prepare_v2(conn, "SELECT location FROM artwork_source WHERE artwork_id='err-direct'", -1, &stmt, NULL) == AM_SQLITE_OK, "prep");
    ASSERT_TRUE(sq->step(stmt) == AM_SQLITE_ROW, "row");
    const unsigned char *loc = sq->column_text(stmt, 0);
    ASSERT_TRUE(loc && strcmp((const char *)loc, "https://is1-ssl.mzstatic.com/e1.jpg") == 0, "artwork_source unchanged");
    sq->finalize(stmt);
    sq->close(conn);

    rm_tree(dir);
}

static void put_u32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static void put_u64_le(uint8_t *p, uint64_t v) {
    put_u32_le(p, (uint32_t)(v & 0xFFFFFFFFULL));
    put_u32_le(p + 4, (uint32_t)(v >> 32));
}

static size_t append_buf(uint8_t *dst, size_t pos, const void *src, size_t n) {
    memcpy(dst + pos, src, n);
    return pos + n;
}

static size_t build_text_boma(uint8_t *dst, size_t pos, uint32_t subtype, const wchar_t *ws) {
    uint32_t wlen = (uint32_t)wcslen(ws);
    uint32_t byte_len = wlen * 2U;
    uint32_t bhl = 20U;
    uint32_t bsl = bhl + 16U + byte_len;
    memcpy(dst + pos, "boma", 4);
    put_u32_le(dst + pos + 4, bhl);
    put_u32_le(dst + pos + 8, bsl);
    put_u32_le(dst + pos + 12, subtype);
    put_u32_le(dst + pos + 16, 0);
    memset(dst + pos + bhl, 0, 16);
    put_u32_le(dst + pos + bhl + 4, byte_len);
    for (uint32_t i = 0; i < wlen; i++) {
        dst[pos + bhl + 16 + i * 2] = (uint8_t)(ws[i] & 0xFFU);
        dst[pos + bhl + 16 + i * 2 + 1] = (uint8_t)((ws[i] >> 8) & 0xFFU);
    }
    return pos + bsl;
}

static size_t build_boma_raw(uint8_t *dst, size_t pos, uint32_t subtype, const uint8_t *raw, uint32_t rlen) {
    uint32_t bhl = 20U;
    uint32_t bsl = bhl + rlen;
    memcpy(dst + pos, "boma", 4);
    put_u32_le(dst + pos + 4, bhl);
    put_u32_le(dst + pos + 8, bsl);
    put_u32_le(dst + pos + 12, subtype);
    put_u32_le(dst + pos + 16, 0);
    if (rlen > 0) memcpy(dst + pos + bhl, raw, rlen);
    return pos + bsl;
}

static size_t build_iama(uint8_t *dst, size_t pos, int64_t apid, const wchar_t *album, const wchar_t *artist) {
    uint32_t hl = 0x20U;
    size_t start = pos;
    memset(dst + pos, 0, hl);
    memcpy(dst + pos, "iama", 4);
    put_u32_le(dst + pos + 4, hl);
    put_u32_le(dst + pos + 12, 2U);
    put_u64_le(dst + pos + 0x10, (uint64_t)apid);
    pos += hl;
    pos = build_text_boma(dst, pos, 300, album);
    pos = build_text_boma(dst, pos, 301, artist);
    put_u32_le(dst + start + 8, (uint32_t)(pos - start));
    return pos;
}

static size_t build_itma(
    uint8_t *dst,
    size_t pos,
    int64_t tid,
    int64_t apid,
    uint32_t orig_aid,
    uint64_t catalog_tid,
    const char *redownload_or_null
) {
    uint32_t hl = 0xC0U;
    uint32_t bcnt = redownload_or_null ? 2U : 1U;
    size_t start = pos;
    memset(dst + pos, 0, hl);
    memcpy(dst + pos, "itma", 4);
    put_u32_le(dst + pos + 4, hl);
    put_u32_le(dst + pos + 12, bcnt);
    put_u64_le(dst + pos + 0x10, (uint64_t)tid);
    put_u64_le(dst + pos + 0xac, (uint64_t)apid);
    pos += hl;
    uint8_t b1[0x138];
    memset(b1, 0, sizeof(b1));
    put_u32_le(b1 + 0xa0, orig_aid);
    put_u64_le(b1 + 0x130, catalog_tid);
    pos = build_boma_raw(dst, pos, 1, b1, (uint32_t)sizeof(b1));
    if (redownload_or_null) {
        pos = build_boma_raw(dst, pos, 56, (const uint8_t *)redownload_or_null, (uint32_t)strlen(redownload_or_null));
    }
    put_u32_le(dst + start + 8, (uint32_t)(pos - start));
    return pos;
}

static int test_aes_encrypt_ecb(const uint8_t key[16], uint8_t *buf, size_t len) {
    BCRYPT_ALG_HANDLE hAlg = NULL;
    BCRYPT_KEY_HANDLE hKey = NULL;
    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_AES_ALGORITHM, NULL, 0) < 0) return -1;
    if (BCryptSetProperty(hAlg, BCRYPT_CHAINING_MODE, (PUCHAR)(uintptr_t)BCRYPT_CHAIN_MODE_ECB,
                          (ULONG)sizeof(BCRYPT_CHAIN_MODE_ECB), 0) < 0) {
        BCryptCloseAlgorithmProvider(hAlg, 0);
        return -1;
    }
    if (BCryptGenerateSymmetricKey(hAlg, &hKey, NULL, 0, (PUCHAR)(uintptr_t)key, 16, 0) < 0) {
        BCryptCloseAlgorithmProvider(hAlg, 0);
        return -1;
    }
    ULONG out_bytes = 0;
    NTSTATUS st = BCryptEncrypt(hKey, buf, (ULONG)len, NULL, NULL, 0, buf, (ULONG)len, &out_bytes, 0);
    BCryptDestroyKey(hKey);
    BCryptCloseAlgorithmProvider(hAlg, 0);
    return (st >= 0 && out_bytes == (ULONG)len) ? 0 : -1;
}

static uint32_t test_adler32(const uint8_t *data, size_t len) {
    uint32_t s1 = 1, s2 = 0;
    for (size_t i = 0; i < len; i++) {
        s1 = (s1 + data[i]) % 65521U;
        s2 = (s2 + s1) % 65521U;
    }
    return (s2 << 16) | s1;
}

static void test_musicdb_audit_and_json_parser(void) {
    char dir[MAX_PATH];
    ASSERT_TRUE(make_temp_dir(dir, sizeof(dir), "mdb") == 0, "make_temp_dir failed");
    char db[512];
    snprintf(db, sizeof(db), "%s\\artwork.sqlite", dir);
    ASSERT_TRUE(create_synthetic_db(db) == 0, "create_synthetic_db failed");

    /* Build synthetic decompressed Library.musicdb with lama (4 albums) + ltma (5 tracks).
     * Mapped item_ids in synthetic artwork.sqlite are 1..6.
     * Album 100: mapped (track 1)
     * Album 200: mixed  (track 2 mapped, track 20 unmapped)
     * Album 300: catalog_replaced (track 30 unmapped, sagaId=123, catalog_tid=6802548931)
     * Album 400: delisted (track 40 unmapped, no redownload params) */
    uint8_t *raw = (uint8_t *)calloc(1, 32768);
    ASSERT_TRUE(raw != NULL, "alloc raw");
    size_t pos = 0;

    /* hsma + lama */
    size_t h1 = pos;
    memset(raw + pos, 0, 56);
    memcpy(raw + pos, "hsma", 4);
    put_u32_le(raw + pos + 4, 56);
    pos += 56;
    size_t lama_pos = pos;
    memset(raw + pos, 0, 48);
    memcpy(raw + pos, "lama", 4);
    put_u32_le(raw + pos + 4, 48);
    put_u32_le(raw + pos + 8, 4);
    pos += 48;
    pos = build_iama(raw, pos, 100, L"Mapped Album", L"Artist A");
    pos = build_iama(raw, pos, 200, L"Mixed Album", L"Artist B");
    pos = build_iama(raw, pos, 300, L"\x90ca\x6e38", L"\x86d9\x6c60");
    pos = build_iama(raw, pos, 400, L"Gone Album", L"Artist D");
    (void)lama_pos;
    put_u32_le(raw + h1 + 16, (uint32_t)(pos - h1));

    /* hsma + ltma */
    size_t h2 = pos;
    memset(raw + pos, 0, 56);
    memcpy(raw + pos, "hsma", 4);
    put_u32_le(raw + pos + 4, 56);
    pos += 56;
    memset(raw + pos, 0, 92);
    memcpy(raw + pos, "ltma", 4);
    put_u32_le(raw + pos + 4, 92);
    put_u32_le(raw + pos + 8, 5);
    pos += 92;
    pos = build_itma(raw, pos, 1, 100, 111, 222, "adamId=222");
    pos = build_itma(raw, pos, 2, 200, 333, 444, "sagaId=99");
    pos = build_itma(raw, pos, 20, 200, 333, 445, "sagaId=100");
    pos = build_itma(raw, pos, 30, 300, 1709242981U, 6802548931ULL, "sagaId=182900758");
    pos = build_itma(raw, pos, 40, 400, 555, 666, NULL);
    put_u32_le(raw + h2 + 16, (uint32_t)(pos - h2));

    /* Wrap in stored zlib stream (single uncompressed block, len <= 65535). */
    uint8_t *zbuf = (uint8_t *)malloc(pos + 16);
    ASSERT_TRUE(zbuf != NULL, "alloc zbuf");
    size_t zp = 0;
    zbuf[zp++] = 0x78; zbuf[zp++] = 0x01;
    zbuf[zp++] = 0x01; /* BFINAL=1, BTYPE=0 */
    put_u32_le(zbuf + zp, (uint32_t)((pos & 0xFFFFU) | (((~pos) & 0xFFFFU) << 16)));
    zp += 4;
    zp = append_buf(zbuf, zp, raw, pos);
    uint32_t adl = test_adler32(raw, pos);
    zbuf[zp++] = (uint8_t)((adl >> 24) & 0xFFU);
    zbuf[zp++] = (uint8_t)((adl >> 16) & 0xFFU);
    zbuf[zp++] = (uint8_t)((adl >> 8) & 0xFFU);
    zbuf[zp++] = (uint8_t)(adl & 0xFFU);
    free(raw);

    size_t crypt_len = zp & ~(size_t)15;
    static const uint8_t kKey[16] = {
        'B', 'H', 'U', 'I', 'L', 'u', 'i', 'l', 'f', 'g', 'h', 'u', 'i', 'l', 'a', '3'
    };
    ASSERT_TRUE(test_aes_encrypt_ecb(kKey, zbuf, crypt_len) == 0, "encrypt synthetic musicdb");

    uint8_t hdr[160];
    memset(hdr, 0, sizeof(hdr));
    memcpy(hdr, "hfma", 4);
    put_u32_le(hdr + 4, 160);
    put_u32_le(hdr + 8, (uint32_t)(160 + zp));
    put_u32_le(hdr + 84, (uint32_t)crypt_len);

    uint8_t *full = (uint8_t *)malloc(160 + zp);
    ASSERT_TRUE(full != NULL, "alloc full");
    memcpy(full, hdr, 160);
    memcpy(full + 160, zbuf, zp);
    free(zbuf);

    char mdb_path[512];
    snprintf(mdb_path, sizeof(mdb_path), "%s\\Library.musicdb", dir);
    ASSERT_TRUE(am_write_file_atomic(mdb_path, full, 160 + zp) == 0, "write synthetic Library.musicdb");
    free(full);

    AmMissingReport mr;
    am_musicdb_scan_missing(db, 5000, &mr);
    ASSERT_TRUE(mr.available == 1, mr.skip_reason);
    ASSERT_EQ_I64(mr.total_tracks, 5, "total_tracks");
    ASSERT_EQ_I64(mr.mapped_tracks, 2, "mapped_tracks");
    ASSERT_EQ_I64(mr.unmapped_tracks, 3, "unmapped_tracks");
    ASSERT_EQ_I64(mr.mixed_album_count, 1, "mixed_album_count");
    ASSERT_EQ_I64(mr.album_count, 2, "missing album_count");
    ASSERT_EQ_I64(mr.catalog_replaced_count, 1, "catalog_replaced_count");
    ASSERT_EQ_I64(mr.delisted_count, 1, "delisted_count");
    ASSERT_TRUE(mr.albums[0].reason == AM_MISSING_CATALOG_REPLACED, "catalog_replaced sorted first");
    ASSERT_EQ_I64(mr.albums[0].catalog_track_id, 6802548931LL, "catalog_track_id");
    ASSERT_TRUE(strcmp(mr.albums[0].album, "\xe9\x83\x8a\xe6\xb8\xb8") == 0, "UTF-8 Chinese album name");
    ASSERT_TRUE(mr.albums[1].reason == AM_MISSING_DELISTED, "delisted second");
    am_missing_report_free(&mr);

    /* Test iTunes Lookup JSON parser. */
    const char *sample_json =
        "{\"resultCount\":2,\"results\":["
        "{\"wrapperType\":\"track\",\"trackId\":6802548931,\"meta\":{\"nested\":[1,2]},"
        "\"artworkUrl100\":\"https:\\/\\/is1-ssl.mzstatic.com\\/image\\/thumb\\/Music221\\/cover.jpg\\/100x100bb.jpg\"},"
        "{\"wrapperType\":\"collection\",\"collectionId\":999,\"artworkUrl100\":\"https://example.com/skip.jpg\"}"
        "]}";
    AmLookupEntry *entries = NULL;
    size_t ecount = 0;
    ASSERT_TRUE(am_parse_itunes_lookup_json(sample_json, strlen(sample_json), &entries, &ecount) == 0, "parse json");
    ASSERT_EQ_I64(ecount, 1, "only trackId entry kept");
    ASSERT_EQ_I64(entries[0].track_id, 6802548931LL, "parsed trackId");
    ASSERT_TRUE(strcmp(entries[0].artwork_url, "https://is1-ssl.mzstatic.com/image/thumb/Music221/cover.jpg/1200x1200bb.jpg") == 0,
                "upgraded to 1200x1200bb.jpg");
    free(entries);

    /* Test filename sanitization (illegal chars, reserved DOS names, UTF-8 boundary truncation). */
    char san[128];
    am_sanitize_filename(" A/B:C*D?\"<E>|F.  ", san, sizeof(san));
    ASSERT_TRUE(strcmp(san, "A_B_C_D___E__F") == 0, "illegal chars and trim");
    am_sanitize_filename("CON", san, sizeof(san));
    ASSERT_TRUE(strcmp(san, "_CON") == 0, "reserved DOS name prefixed");
    am_sanitize_filename("com1.txt", san, sizeof(san));
    ASSERT_TRUE(strcmp(san, "_com1.txt") == 0, "reserved DOS stem prefixed");
    char small[6]; /* fits at most 5 bytes -> 1 Chinese char (3 bytes), must NOT split 2nd char! */
    am_sanitize_filename("\xe4\xb8\xad\xe6\x96\x87", small, sizeof(small));
    ASSERT_TRUE(strcmp(small, "\xe4\xb8\xad") == 0, "UTF-8 boundary preserved");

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

static int is_valid_utf8_bytes(const char *s, size_t len) {
    size_t i = 0;
    while (i < len) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x80) {
            i++;
        } else if ((c & 0xE0U) == 0xC0U) {
            if (i + 1 >= len || c < 0xC2) return 0;
            if (((unsigned char)s[i + 1] & 0xC0U) != 0x80U) return 0;
            i += 2;
        } else if ((c & 0xF0U) == 0xE0U) {
            if (i + 2 >= len) return 0;
            unsigned char c1 = (unsigned char)s[i + 1];
            unsigned char c2 = (unsigned char)s[i + 2];
            if ((c1 & 0xC0U) != 0x80U || (c2 & 0xC0U) != 0x80U) return 0;
            if (c == 0xE0 && c1 < 0xA0) return 0;
            if (c == 0xED && c1 >= 0xA0) return 0; /* surrogates */
            i += 3;
        } else if ((c & 0xF8U) == 0xF0U) {
            if (i + 3 >= len || c > 0xF4) return 0;
            unsigned char c1 = (unsigned char)s[i + 1];
            unsigned char c2 = (unsigned char)s[i + 2];
            unsigned char c3 = (unsigned char)s[i + 3];
            if ((c1 & 0xC0U) != 0x80U || (c2 & 0xC0U) != 0x80U || (c3 & 0xC0U) != 0x80U) return 0;
            if (c == 0xF0 && c1 < 0x90) return 0;
            if (c == 0xF4 && c1 >= 0x90) return 0;
            i += 4;
        } else {
            return 0;
        }
    }
    return 1;
}

static void test_utf8_console_writer(void) {
    char dir[MAX_PATH];
    ASSERT_TRUE(make_temp_dir(dir, sizeof(dir), "u8out") == 0, "make_temp_dir failed");
    char fpath[512];
    snprintf(fpath, sizeof(fpath), "%s\\out.txt", dir);
    wchar_t *wf = am_utf8_to_wide(fpath);
    ASSERT_TRUE(wf != NULL, "wide path");
    FILE *fp = _wfopen(wf, L"wb");
    ASSERT_TRUE(fp != NULL, "open temp output file");

    /* Write > 5000 bytes of 3-byte Chinese UTF-8 across the 4096-byte chunk boundary. */
    const char *unit = "\xe4\xb8\xad\xe6\x96\x87\xe6\xb5\x8b\xe8\xaf\x95"; /* 中文测试 (12 bytes) */
    size_t reps = 450;
    size_t total_len = reps * 12;
    char *big = (char *)malloc(total_len + 1);
    ASSERT_TRUE(big != NULL, "alloc big utf8");
    for (size_t i = 0; i < reps; i++) {
        memcpy(big + i * 12, unit, 12);
    }
    big[total_len] = '\0';
    am_write_utf8(fp, big, total_len);
    fclose(fp);

    FILE *rfp = _wfopen(wf, L"rb");
    ASSERT_TRUE(rfp != NULL, "reopen temp output file");
    char *readback = (char *)malloc(total_len + 1);
    ASSERT_TRUE(readback != NULL, "alloc readback");
    size_t got = fread(readback, 1, total_len, rfp);
    fclose(rfp);
    free(wf);
    ASSERT_EQ_I64((int64_t)got, (int64_t)total_len, "utf8 write byte count");
    ASSERT_TRUE(memcmp(readback, big, total_len) == 0, "utf8 write roundtrip exact match");
    ASSERT_TRUE(is_valid_utf8_bytes(readback, got), "utf8 write valid bytes");

    free(readback);
    free(big);
    rm_tree(dir);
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

    /* Verify bilingual help and text diagnose outputs are valid UTF-8 with both Chinese & English. */
    ASSERT_EQ_I64(run_exe_capture("--help", out, sizeof(out)), 0, "cli --help");
    ASSERT_TRUE(is_valid_utf8_bytes(out, strlen(out)), "--help must be valid UTF-8");
    ASSERT_TRUE(strstr(out, "\xe7\x94\xa8\xe6\xb3\x95 / Usage:") != NULL, "--help bilingual usage");

    snprintf(args, sizeof(args), "diagnose --db \"%s\" --no-network", db);
    ASSERT_EQ_I64(run_exe_capture(args, out, sizeof(out)), 0, "cli diagnose text");
    ASSERT_TRUE(is_valid_utf8_bytes(out, strlen(out)), "diagnose text must be valid UTF-8");
    ASSERT_TRUE(strstr(out, "\xe6\x95\xb0\xe6\x8d\xae\xe5\xba\x93 / Database") != NULL, "diagnose text bilingual database label");
    ASSERT_TRUE(strstr(out, "[\xe8\xaf\x8a\xe6\x96\xad\xe6\x80\xbb\xe7\xbb\x93 / Summary]") != NULL, "diagnose text bilingual summary");

    snprintf(args, sizeof(args), "diagnose --db \"%s\" --no-network --json", db);
    ASSERT_EQ_I64(run_exe_capture(args, out, sizeof(out)), 0, "cli diagnose");
    ASSERT_TRUE(strstr(out, "\"ref_error\": 2") != NULL, "diagnose JSON ref_error");
    ASSERT_TRUE(strstr(out, "\"orphan_dead\": 2") != NULL, "diagnose JSON orphan_dead");
    ASSERT_TRUE(strstr(out, "\"needs_repair\": true") != NULL, "diagnose JSON needs_repair");
    ASSERT_TRUE(strstr(out, "\"integrity_check\": \"ok\"") != NULL, "diagnose JSON integrity");
    ASSERT_TRUE(strstr(out, "\"missing_cloud_artwork\"") != NULL, "diagnose JSON missing_cloud_artwork");

    snprintf(args, sizeof(args), "missing --db \"%s\" --json", db);
    ASSERT_EQ_I64(run_exe_capture(args, out, sizeof(out)), 0, "cli missing --json");
    ASSERT_TRUE(strstr(out, "\"available\": false") != NULL, "missing JSON reports unavailable when no Library.musicdb");

    snprintf(args, sizeof(args), "--db \"%s\" --dry-run --no-musicdb", db);
    ASSERT_EQ_I64(run_exe_capture(args, out, sizeof(out)), 0, "cli dry-run");

    AmLibraryStats st;
    char err[256] = {0};
    ASSERT_TRUE(am_db_query_stats(db, 0, 5000, &st, err, sizeof(err)) == 0, err);
    ASSERT_EQ_I64(st.ref_error, 2, "dry-run must not mutate DB");

    /* --unlock-only --no-clean-orphans unlocks status=5 while keeping dead orphans intact. */
    snprintf(args, sizeof(args), "repair --db \"%s\" --unlock-only --no-stop --no-launch --no-clean-orphans --no-musicdb", db);
    ASSERT_EQ_I64(run_exe_capture(args, out, sizeof(out)), 0, "cli repair --unlock-only --no-clean-orphans");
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
    run_test("url_builder_and_safety", test_url_builder_and_safety);
    run_test("crypto_and_image_parsers", test_crypto_and_image_parsers);
    run_test("zlib_inflater", test_zlib_inflater);
    run_test("fetched_batch_backfill", test_fetched_batch_backfill);
    run_test("musicdb_audit_and_json_parser", test_musicdb_audit_and_json_parser);
    run_test("utf8_console_writer", test_utf8_console_writer);
    if (g_exe_path) {
        run_test("cli_smoke", test_cli_smoke);
    }

    free(exe_owned);
    printf("------------------------------------------------\n");
    printf("Passed: %d | Failed: %d\n", g_passed, g_failed);
    return (g_failed == 0) ? 0 : 1;
}
