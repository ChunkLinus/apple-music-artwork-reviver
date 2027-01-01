#define WIN32_LEAN_AND_MEAN
#include "sqlite_shim.h"

#include <stdio.h>
#include <string.h>
#include <wchar.h>

#ifdef _WIN32
#include <windows.h>

#ifndef LOAD_LIBRARY_SEARCH_SYSTEM32
#define LOAD_LIBRARY_SEARCH_SYSTEM32 0x00000800
#endif

static HMODULE g_sqlite_mod = NULL;
static AmSqliteApi g_api;
static int g_loaded = 0;

/* Cast GetProcAddress through a void* intermediate to satisfy -Wpedantic/-Wcast-function-type. */
static int load_sym(void **out, const char *name, char *errbuf, size_t errbuf_len) {
    FARPROC proc = GetProcAddress(g_sqlite_mod, name);
    if (!proc) {
        if (errbuf && errbuf_len > 0) {
            snprintf(errbuf, errbuf_len, "Missing symbol '%s' in winsqlite3.dll", name);
        }
        return -1;
    }
    memcpy(out, &proc, sizeof(proc));
    return 0;
}

int am_sqlite_load(AmSqliteApi *api, char *errbuf, size_t errbuf_len) {
    if (!api) {
        return -1;
    }
    if (g_loaded) {
        *api = g_api;
        return 0;
    }

    g_sqlite_mod = LoadLibraryExW(L"winsqlite3.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!g_sqlite_mod && GetLastError() == ERROR_INVALID_PARAMETER) {
        /* Fallback strictly to absolute System32 path; never search CWD/app directory. */
        wchar_t sys_dir[MAX_PATH];
        UINT n = GetSystemDirectoryW(sys_dir, MAX_PATH);
        if (n > 0 && n < MAX_PATH - 16) {
            wchar_t full_dll[MAX_PATH + 32];
            swprintf(full_dll, sizeof(full_dll) / sizeof(full_dll[0]), L"%ls\\winsqlite3.dll", sys_dir);
            g_sqlite_mod = LoadLibraryExW(full_dll, NULL, 0);
        }
    }
    if (!g_sqlite_mod) {
        if (errbuf && errbuf_len > 0) {
            DWORD code = GetLastError();
            snprintf(
                errbuf,
                errbuf_len,
                "Failed to load Windows built-in winsqlite3.dll (Win32 error %lu). "
                "Windows 10/11 is required.",
                (unsigned long)code
            );
        }
        return -1;
    }

    memset(&g_api, 0, sizeof(g_api));
    void *fn = NULL;

#define BIND(field, sym)                                    \
    do {                                                    \
        fn = NULL;                                          \
        if (load_sym(&fn, (sym), errbuf, errbuf_len) != 0) { \
            FreeLibrary(g_sqlite_mod);                      \
            g_sqlite_mod = NULL;                            \
            return -1;                                      \
        }                                                   \
        memcpy(&g_api.field, &fn, sizeof(fn));              \
    } while (0)

    BIND(libversion,   "sqlite3_libversion");
    BIND(open_v2,      "sqlite3_open_v2");
    BIND(close,        "sqlite3_close");
    BIND(busy_timeout, "sqlite3_busy_timeout");
    BIND(exec,         "sqlite3_exec");
    BIND(prepare_v2,   "sqlite3_prepare_v2");
    BIND(bind_int,     "sqlite3_bind_int");
    BIND(bind_text,    "sqlite3_bind_text");
    BIND(reset,        "sqlite3_reset");
    BIND(step,         "sqlite3_step");
    BIND(column_int,   "sqlite3_column_int");
    BIND(column_int64, "sqlite3_column_int64");
    BIND(column_text,  "sqlite3_column_text");
    BIND(finalize,     "sqlite3_finalize");
    BIND(changes,      "sqlite3_changes");
    BIND(errmsg,       "sqlite3_errmsg");
    BIND(free_mem,     "sqlite3_free");

#undef BIND

    g_loaded = 1;
    *api = g_api;
    return 0;
}

const AmSqliteApi *am_sqlite_get(char *errbuf, size_t errbuf_len) {
    if (g_loaded) {
        return &g_api;
    }
    AmSqliteApi tmp;
    if (am_sqlite_load(&tmp, errbuf, errbuf_len) != 0) {
        return NULL;
    }
    return &g_api;
}

#else
#error "This build expects Windows winsqlite3.dll."
#endif
