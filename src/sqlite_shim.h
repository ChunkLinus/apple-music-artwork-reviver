#ifndef AM_SQLITE_SHIM_H
#define AM_SQLITE_SHIM_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct sqlite3 sqlite3;
typedef struct sqlite3_stmt sqlite3_stmt;

#define AM_SQLITE_OK        0
#define AM_SQLITE_ROW       100
#define AM_SQLITE_DONE      101

#define AM_SQLITE_OPEN_READONLY   0x00000001
#define AM_SQLITE_OPEN_READWRITE  0x00000002
#define AM_SQLITE_OPEN_CREATE     0x00000004
#define AM_SQLITE_OPEN_URI        0x00000040

#define AM_SQLITE_STATIC          ((void (*)(void *))0)

#if defined(_WIN32) && !defined(_WIN64)
#define AM_SQLITE_CALL __stdcall
#else
#define AM_SQLITE_CALL
#endif

typedef struct AmSqliteApi {
    const char *(AM_SQLITE_CALL *libversion)(void);
    int (AM_SQLITE_CALL *open_v2)(const char *filename, sqlite3 **ppDb, int flags, const char *zVfs);
    int (AM_SQLITE_CALL *close)(sqlite3 *db);
    int (AM_SQLITE_CALL *busy_timeout)(sqlite3 *db, int ms);
    int (AM_SQLITE_CALL *exec)(
        sqlite3 *db,
        const char *sql,
        int (*callback)(void *, int, char **, char **),
        void *arg,
        char **errmsg
    );
    int (AM_SQLITE_CALL *prepare_v2)(
        sqlite3 *db,
        const char *zSql,
        int nByte,
        sqlite3_stmt **ppStmt,
        const char **pzTail
    );
    int (AM_SQLITE_CALL *bind_int)(sqlite3_stmt *stmt, int idx, int val);
    int (AM_SQLITE_CALL *bind_text)(
        sqlite3_stmt *stmt,
        int idx,
        const char *val,
        int nBytes,
        void (*destructor)(void *)
    );
    int (AM_SQLITE_CALL *reset)(sqlite3_stmt *stmt);
    int (AM_SQLITE_CALL *step)(sqlite3_stmt *stmt);
    int (AM_SQLITE_CALL *column_int)(sqlite3_stmt *stmt, int iCol);
    long long (AM_SQLITE_CALL *column_int64)(sqlite3_stmt *stmt, int iCol);
    const unsigned char *(AM_SQLITE_CALL *column_text)(sqlite3_stmt *stmt, int iCol);
    int (AM_SQLITE_CALL *finalize)(sqlite3_stmt *stmt);
    int (AM_SQLITE_CALL *changes)(sqlite3 *db);
    const char *(AM_SQLITE_CALL *errmsg)(sqlite3 *db);
    void (AM_SQLITE_CALL *free_mem)(void *ptr);
} AmSqliteApi;

/* Load Windows built-in winsqlite3.dll (or system libsqlite3 if enabled).
 * Returns 0 on success, -1 on failure (with message written to errbuf). */
int am_sqlite_load(AmSqliteApi *api, char *errbuf, size_t errbuf_len);

/* Return the loaded SQLite API singleton, loading it if needed.
 * Returns NULL if unavailable. */
const AmSqliteApi *am_sqlite_get(char *errbuf, size_t errbuf_len);

#ifdef __cplusplus
}
#endif

#endif /* AM_SQLITE_SHIM_H */
