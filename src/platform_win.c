#define WIN32_LEAN_AND_MEAN
#include "platform_win.h"

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

wchar_t *am_utf8_to_wide(const char *utf8) {
    if (!utf8) {
        return NULL;
    }
    int needed = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    if (needed <= 0) {
        return NULL;
    }
    wchar_t *wide = (wchar_t *)malloc((size_t)needed * sizeof(wchar_t));
    if (!wide) {
        return NULL;
    }
    if (MultiByteToWideChar(CP_UTF8, 0, utf8, -1, wide, needed) <= 0) {
        free(wide);
        return NULL;
    }
    return wide;
}

char *am_wide_to_utf8(const wchar_t *wide) {
    if (!wide) {
        return NULL;
    }
    int needed = WideCharToMultiByte(CP_UTF8, 0, wide, -1, NULL, 0, NULL, NULL);
    if (needed <= 0) {
        return NULL;
    }
    char *utf8 = (char *)malloc((size_t)needed);
    if (!utf8) {
        return NULL;
    }
    if (WideCharToMultiByte(CP_UTF8, 0, wide, -1, utf8, needed, NULL, NULL) <= 0) {
        free(utf8);
        return NULL;
    }
    return utf8;
}

static char *dup_str(const char *s) {
    if (!s) {
        return NULL;
    }
    size_t len = strlen(s);
    char *out = (char *)malloc(len + 1);
    if (!out) {
        return NULL;
    }
    memcpy(out, s, len + 1);
    return out;
}

int am_str_contains_ci(const char *haystack, const char *needle) {
    if (!haystack || !needle) {
        return 0;
    }
    size_t nlen = strlen(needle);
    if (nlen == 0) {
        return 1;
    }
    for (const char *p = haystack; *p != '\0'; p++) {
        size_t i = 0;
        while (i < nlen && p[i] != '\0' &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == nlen) {
            return 1;
        }
    }
    return 0;
}

static int wcs_contains_ci(const wchar_t *haystack, const wchar_t *needle) {
    if (!haystack || !needle) {
        return 0;
    }
    size_t nlen = wcslen(needle);
    if (nlen == 0) {
        return 1;
    }
    for (const wchar_t *p = haystack; *p != L'\0'; p++) {
        size_t i = 0;
        while (i < nlen && p[i] != L'\0' &&
               towlower((wint_t)p[i]) == towlower((wint_t)needle[i])) {
            i++;
        }
        if (i == nlen) {
            return 1;
        }
    }
    return 0;
}

static int build_system32_exe(const wchar_t *rel_path, wchar_t *out, size_t out_cch) {
    if (!rel_path || !out || out_cch == 0) {
        return -1;
    }
    wchar_t sys_dir[MAX_PATH];
    UINT n = GetSystemDirectoryW(sys_dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        return -1;
    }
    int written = swprintf(out, out_cch, L"%ls\\%ls", sys_dir, rel_path);
    if (written < 0 || (size_t)written >= out_cch) {
        return -1;
    }
    return 0;
}

char *am_find_default_db_path(void) {
    /* FOLDERID_Music {4BD8D571-6D19-48D3-BE97-422220080E43} */
    static const GUID kFolderIdMusic = {
        0x4BD8D571UL, 0x6D19, 0x48D3,
        { 0xBE, 0x97, 0x42, 0x22, 0x20, 0x08, 0x0E, 0x43 }
    };
    const wchar_t *music_suffix = L"\\Apple Music\\Apple Music Library.musiclibrary\\artwork.sqlite";

    PWSTR known_music = NULL;
    if (SUCCEEDED(SHGetKnownFolderPath(&kFolderIdMusic, 0, NULL, &known_music)) && known_music) {
        size_t base_len = wcslen(known_music);
        while (base_len > 0 && (known_music[base_len - 1] == L'\\' || known_music[base_len - 1] == L'/')) {
            base_len--;
        }
        size_t suf_len = wcslen(music_suffix);
        wchar_t *full = (wchar_t *)malloc((base_len + suf_len + 1) * sizeof(wchar_t));
        if (full) {
            memcpy(full, known_music, base_len * sizeof(wchar_t));
            memcpy(full + base_len, music_suffix, (suf_len + 1) * sizeof(wchar_t));
            char *utf8 = am_wide_to_utf8(full);
            free(full);
            CoTaskMemFree(known_music);
            if (utf8) {
                return utf8;
            }
        } else {
            CoTaskMemFree(known_music);
        }
    }

    wchar_t profile[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"USERPROFILE", profile, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        return NULL;
    }
    const wchar_t *fallback_suffix = L"\\Music\\Apple Music\\Apple Music Library.musiclibrary\\artwork.sqlite";
    size_t total = wcslen(profile) + wcslen(fallback_suffix) + 1;
    wchar_t *full = (wchar_t *)malloc(total * sizeof(wchar_t));
    if (!full) {
        return NULL;
    }
    wcscpy(full, profile);
    wcscat(full, fallback_suffix);
    char *utf8 = am_wide_to_utf8(full);
    free(full);
    return utf8;
}

char *am_derive_artwork_dir(const char *db_path_utf8) {
    if (!db_path_utf8) {
        return NULL;
    }
    const char *slash1 = strrchr(db_path_utf8, '\\');
    const char *slash2 = strrchr(db_path_utf8, '/');
    const char *sep = slash1 > slash2 ? slash1 : slash2;
    if (!sep) {
        return dup_str("artwork");
    }
    size_t dir_len = (size_t)(sep - db_path_utf8);
    const char *leaf = "\\artwork";
    char *out = (char *)malloc(dir_len + strlen(leaf) + 1);
    if (!out) {
        return NULL;
    }
    memcpy(out, db_path_utf8, dir_len);
    strcpy(out + dir_len, leaf);
    return out;
}

int am_file_exists(const char *path_utf8) {
    wchar_t *wpath = am_utf8_to_wide(path_utf8);
    if (!wpath) {
        return 0;
    }
    DWORD attrs = GetFileAttributesW(wpath);
    free(wpath);
    return (attrs != INVALID_FILE_ATTRIBUTES) && ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0);
}

int am_file_stat(const char *path_utf8, uint64_t *out_size, int64_t *out_mtime) {
    wchar_t *wpath = am_utf8_to_wide(path_utf8);
    if (!wpath) {
        return -1;
    }
    WIN32_FILE_ATTRIBUTE_DATA data;
    BOOL ok = GetFileAttributesExW(wpath, GetFileExInfoStandard, &data);
    free(wpath);
    if (!ok) {
        return -1;
    }
    if (out_size) {
        ULARGE_INTEGER sz;
        sz.LowPart = data.nFileSizeLow;
        sz.HighPart = data.nFileSizeHigh;
        *out_size = sz.QuadPart;
    }
    if (out_mtime) {
        ULARGE_INTEGER ft;
        ft.LowPart = data.ftLastWriteTime.dwLowDateTime;
        ft.HighPart = data.ftLastWriteTime.dwHighDateTime;
        /* Convert Windows FILETIME (100ns since 1601-01-01) to Unix epoch seconds. */
        const uint64_t epoch_diff = 116444736000000000ULL;
        *out_mtime = (ft.QuadPart >= epoch_diff) ? (int64_t)((ft.QuadPart - epoch_diff) / 10000000ULL) : 0;
    }
    return 0;
}

int am_copy_file(const char *src_utf8, const char *dst_utf8) {
    wchar_t *wsrc = am_utf8_to_wide(src_utf8);
    wchar_t *wdst = am_utf8_to_wide(dst_utf8);
    if (!wsrc || !wdst) {
        free(wsrc);
        free(wdst);
        return -1;
    }
    BOOL ok = CopyFileW(wsrc, wdst, FALSE);
    free(wsrc);
    free(wdst);
    return ok ? 0 : -1;
}

int am_delete_file_if_exists(const char *path_utf8) {
    wchar_t *wpath = am_utf8_to_wide(path_utf8);
    if (!wpath) {
        return -1;
    }
    DWORD attrs = GetFileAttributesW(wpath);
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        free(wpath);
        return 0;
    }
    BOOL ok = DeleteFileW(wpath);
    free(wpath);
    return ok ? 0 : -1;
}

int am_scan_dir_stats(const char *dir_utf8, uint64_t *out_count, uint64_t *out_bytes) {
    if (out_count) *out_count = 0;
    if (out_bytes) *out_bytes = 0;
    if (!dir_utf8) {
        return -1;
    }

    size_t len = strlen(dir_utf8);
    char *pattern = (char *)malloc(len + 4);
    if (!pattern) {
        return -1;
    }
    snprintf(pattern, len + 4, "%s\\*", dir_utf8);
    wchar_t *wpat = am_utf8_to_wide(pattern);
    free(pattern);
    if (!wpat) {
        return -1;
    }

    WIN32_FIND_DATAW ffd;
    HANDLE hFind = FindFirstFileW(wpat, &ffd);
    free(wpat);
    if (hFind == INVALID_HANDLE_VALUE) {
        return -1;
    }

    uint64_t count = 0;
    uint64_t bytes = 0;
    do {
        if ((ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 &&
            (ffd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0) {
            ULARGE_INTEGER sz;
            sz.LowPart = ffd.nFileSizeLow;
            sz.HighPart = ffd.nFileSizeHigh;
            count++;
            bytes += sz.QuadPart;
        }
    } while (FindNextFileW(hFind, &ffd));

    FindClose(hFind);
    if (out_count) *out_count = count;
    if (out_bytes) *out_bytes = bytes;
    return 0;
}

void am_format_timestamp(char *buf, size_t buf_len) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    snprintf(
        buf,
        buf_len,
        "%04u%02u%02u-%02u%02u%02u-%03u",
        (unsigned)st.wYear,
        (unsigned)st.wMonth,
        (unsigned)st.wDay,
        (unsigned)st.wHour,
        (unsigned)st.wMinute,
        (unsigned)st.wSecond,
        (unsigned)st.wMilliseconds
    );
}

static void drain_pipe_available(HANDLE read_pipe, char *out_buf, size_t out_len, size_t *used) {
    for (;;) {
        DWORD avail = 0;
        if (!PeekNamedPipe(read_pipe, NULL, 0, NULL, &avail, NULL) || avail == 0) {
            break;
        }
        if (*used + 1 < out_len) {
            DWORD chunk = (DWORD)(out_len - *used - 1);
            if (avail < chunk) chunk = avail;
            DWORD got = 0;
            if (!ReadFile(read_pipe, out_buf + *used, chunk, &got, NULL) || got == 0) {
                break;
            }
            *used += got;
        } else {
            char discard[1024];
            DWORD chunk = (avail < (DWORD)sizeof(discard)) ? avail : (DWORD)sizeof(discard);
            DWORD got = 0;
            if (!ReadFile(read_pipe, discard, chunk, &got, NULL) || got == 0) {
                break;
            }
        }
    }
}

static int run_capture_stdout(
    const wchar_t *app_path,
    const wchar_t *cmdline_ro,
    DWORD timeout_ms,
    int merge_stderr,
    char *out_buf,
    size_t out_len,
    DWORD *out_exit
) {
    if (!out_buf || out_len == 0 || !cmdline_ro) {
        return -1;
    }
    out_buf[0] = '\0';

    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    sa.lpSecurityDescriptor = NULL;

    HANDLE read_pipe = NULL;
    HANDLE write_pipe = NULL;
    if (!CreatePipe(&read_pipe, &write_pipe, &sa, 0)) {
        return -1;
    }
    SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

    HANDLE nul_in = CreateFileW(
        L"NUL",
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        &sa,
        OPEN_EXISTING,
        0,
        NULL
    );
    HANDLE nul_err = INVALID_HANDLE_VALUE;
    if (!merge_stderr) {
        nul_err = CreateFileW(
            L"NUL",
            GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            &sa,
            OPEN_EXISTING,
            0,
            NULL
        );
    }

    size_t clen = wcslen(cmdline_ro) + 1;
    wchar_t *cmdline = (wchar_t *)malloc(clen * sizeof(wchar_t));
    if (!cmdline) {
        if (nul_in != INVALID_HANDLE_VALUE) CloseHandle(nul_in);
        if (nul_err != INVALID_HANDLE_VALUE) CloseHandle(nul_err);
        CloseHandle(read_pipe);
        CloseHandle(write_pipe);
        return -1;
    }
    memcpy(cmdline, cmdline_ro, clen * sizeof(wchar_t));

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = write_pipe;
    si.hStdError = merge_stderr ? write_pipe : nul_err;
    si.hStdInput = nul_in;

    BOOL ok = CreateProcessW(
        app_path,
        cmdline,
        NULL,
        NULL,
        TRUE,
        CREATE_NO_WINDOW,
        NULL,
        NULL,
        &si,
        &pi
    );
    free(cmdline);
    CloseHandle(write_pipe);
    if (nul_in != INVALID_HANDLE_VALUE) CloseHandle(nul_in);
    if (nul_err != INVALID_HANDLE_VALUE) CloseHandle(nul_err);

    if (!ok) {
        CloseHandle(read_pipe);
        return -1;
    }

    ULONGLONG deadline = GetTickCount64() + (ULONGLONG)timeout_ms;
    size_t used = 0;
    int timed_out = 0;

    for (;;) {
        DWORD avail = 0;
        if (!PeekNamedPipe(read_pipe, NULL, 0, NULL, &avail, NULL)) {
            break;
        }
        if (avail > 0) {
            if (used + 1 < out_len) {
                DWORD chunk = (DWORD)(out_len - used - 1);
                if (avail < chunk) chunk = avail;
                DWORD got = 0;
                if (!ReadFile(read_pipe, out_buf + used, chunk, &got, NULL) || got == 0) {
                    break;
                }
                used += got;
            } else {
                char discard[1024];
                DWORD chunk = (avail < (DWORD)sizeof(discard)) ? avail : (DWORD)sizeof(discard);
                DWORD got = 0;
                if (!ReadFile(read_pipe, discard, chunk, &got, NULL) || got == 0) {
                    break;
                }
            }
            if (GetTickCount64() >= deadline) {
                timed_out = 1;
                break;
            }
            continue;
        }

        DWORD wait_rc = WaitForSingleObject(pi.hProcess, 25);
        if (wait_rc == WAIT_OBJECT_0) {
            drain_pipe_available(read_pipe, out_buf, out_len, &used);
            break;
        }
        if (GetTickCount64() >= deadline) {
            timed_out = 1;
            break;
        }
    }
    out_buf[used] = '\0';

    if (timed_out) {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 1000);
        CloseHandle(read_pipe);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return -1;
    }

    WaitForSingleObject(pi.hProcess, 1000);
    DWORD exit_code = 0;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    if (out_exit) {
        *out_exit = exit_code;
    }

    CloseHandle(read_pipe);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 0;
}

int am_is_valid_package_family_name(const char *s, const char *expected_prefix) {
    if (!s || !expected_prefix || expected_prefix[0] == '\0') {
        return 0;
    }
    size_t plen = strlen(expected_prefix);
    size_t slen = strlen(s);
    if (slen <= plen + 1 || slen > 128) {
        return 0;
    }
    for (size_t i = 0; i < plen; i++) {
        if (tolower((unsigned char)s[i]) != tolower((unsigned char)expected_prefix[i])) {
            return 0;
        }
    }
    if (s[plen] != '_') {
        return 0;
    }
    for (size_t i = 0; i < slen; i++) {
        unsigned char c = (unsigned char)s[i];
        int ok = (c >= 'A' && c <= 'Z') ||
                 (c >= 'a' && c <= 'z') ||
                 (c >= '0' && c <= '9') ||
                 c == '.' || c == '_' || c == '-';
        if (!ok) {
            return 0;
        }
    }
    return 1;
}

char *am_resolve_app_aumid(void) {
    wchar_t ps_path[MAX_PATH + 64];
    if (build_system32_exe(L"WindowsPowerShell\\v1.0\\powershell.exe", ps_path, sizeof(ps_path) / sizeof(ps_path[0])) == 0) {
        wchar_t cmd[768];
        int written = swprintf(
            cmd,
            sizeof(cmd) / sizeof(cmd[0]),
            L"\"%ls\" -NoProfile -NonInteractive -InputFormat None -Command "
            L"\"(Get-AppxPackage -Name AppleInc.AppleMusicWin | Select-Object -First 1).PackageFamilyName\"",
            ps_path
        );
        if (written > 0 && (size_t)written < sizeof(cmd) / sizeof(cmd[0])) {
            char raw[512];
            DWORD exit_code = 1;
            if (run_capture_stdout(ps_path, cmd, 6000, 0, raw, sizeof(raw), &exit_code) == 0 && exit_code == 0) {
                /* Trim whitespace / CR / LF. */
                size_t start = 0;
                while (raw[start] && isspace((unsigned char)raw[start])) start++;
                size_t end = strlen(raw);
                while (end > start && isspace((unsigned char)raw[end - 1])) end--;
                raw[end] = '\0';
                if (am_is_valid_package_family_name(raw + start, AM_DEFAULT_PACKAGE_NAME)) {
                    size_t len = strlen(raw + start) + 5;
                    char *aumid = (char *)malloc(len);
                    if (aumid) {
                        snprintf(aumid, len, "%s!App", raw + start);
                        return aumid;
                    }
                }
            }
        }
    }
    return dup_str(AM_DEFAULT_AUMID);
}

typedef struct CloseCtx {
    DWORD pid;
} CloseCtx;

static BOOL CALLBACK enum_close_cb(HWND hwnd, LPARAM lparam) {
    CloseCtx *ctx = (CloseCtx *)lparam;
    DWORD win_pid = 0;
    GetWindowThreadProcessId(hwnd, &win_pid);
    if (win_pid == ctx->pid) {
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
    }
    return TRUE;
}

static int is_apple_restart_agent(DWORD pid) {
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) {
        return 0;
    }
    wchar_t img[1024];
    DWORD len = (DWORD)(sizeof(img) / sizeof(img[0]));
    int matched = 0;
    if (QueryFullProcessImageNameW(hProc, 0, img, &len)) {
        if (wcs_contains_ci(img, L"AppleInc.AppleMusicWin") || wcs_contains_ci(img, L"\\Apple")) {
            matched = 1;
        }
    }
    CloseHandle(hProc);
    return matched;
}

static int classify_target_process(const PROCESSENTRY32W *pe) {
    /* Return: 2 = AppleMusic UI, 1 = Apple background agent, 0 = unrelated */
    if (_wcsicmp(pe->szExeFile, L"AppleMusic.exe") == 0) {
        return 2;
    }
    if (_wcsicmp(pe->szExeFile, L"AMPLibraryAgent.exe") == 0) {
        return 1;
    }
    if (_wcsicmp(pe->szExeFile, L"RestartAgent.exe") == 0) {
        return is_apple_restart_agent(pe->th32ProcessID) ? 1 : 0;
    }
    return 0;
}

static int count_running_apple_processes(int *out_ui_count) {
    if (out_ui_count) *out_ui_count = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return 0;
    }
    PROCESSENTRY32W pe;
    memset(&pe, 0, sizeof(pe));
    pe.dwSize = sizeof(pe);
    int total = 0;
    int ui = 0;
    if (Process32FirstW(snap, &pe)) {
        do {
            int kind = classify_target_process(&pe);
            if (kind > 0) {
                total++;
                if (kind == 2) ui++;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    if (out_ui_count) *out_ui_count = ui;
    return total;
}

static void request_close_apple_music_ui(void) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return;
    }
    PROCESSENTRY32W pe;
    memset(&pe, 0, sizeof(pe));
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"AppleMusic.exe") == 0) {
                CloseCtx ctx;
                ctx.pid = pe.th32ProcessID;
                EnumWindows(enum_close_cb, (LPARAM)&ctx);
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
}

static void force_kill_apple_processes(unsigned int wait_ms) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return;
    }
    HANDLE procs[64];
    DWORD proc_count = 0;

    PROCESSENTRY32W pe;
    memset(&pe, 0, sizeof(pe));
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (classify_target_process(&pe) > 0) {
                HANDLE hProc = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pe.th32ProcessID);
                if (hProc) {
                    TerminateProcess(hProc, 0);
                    if (proc_count < 64) {
                        procs[proc_count++] = hProc;
                    } else {
                        CloseHandle(hProc);
                    }
                }
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);

    if (proc_count > 0) {
        WaitForMultipleObjects(proc_count, procs, TRUE, wait_ms);
        for (DWORD i = 0; i < proc_count; i++) {
            CloseHandle(procs[i]);
        }
        /* Brief settle time for OS file handles/WAL locks to clear. */
        Sleep(150);
    }
}

void am_stop_apple_music(unsigned int grace_ms, unsigned int force_ms) {
    int ui_count = 0;
    if (count_running_apple_processes(&ui_count) == 0) {
        return;
    }

    /* 1. Ask AppleMusic.exe nicely so AMPLibraryAgent flushes SQLite WAL cleanly. */
    if (ui_count > 0) {
        request_close_apple_music_ui();
        ULONGLONG deadline = GetTickCount64() + (ULONGLONG)grace_ms;
        while (GetTickCount64() < deadline) {
            Sleep(100);
            if (count_running_apple_processes(NULL) == 0) {
                return;
            }
        }
    }

    /* 2. Force-terminate any residual processes holding artwork.sqlite locks and wait for exit. */
    if (count_running_apple_processes(NULL) > 0) {
        force_kill_apple_processes(force_ms);
    }
}

int am_launch_apple_music(const char *aumid_or_null) {
    char *owned = NULL;
    const char *aumid = aumid_or_null;
    if (!aumid || aumid[0] == '\0') {
        owned = am_resolve_app_aumid();
        aumid = owned ? owned : AM_DEFAULT_AUMID;
    }

    size_t len = strlen("shell:AppsFolder\\") + strlen(aumid) + 1;
    char *target = (char *)malloc(len);
    if (!target) {
        free(owned);
        return -1;
    }
    snprintf(target, len, "shell:AppsFolder\\%s", aumid);
    wchar_t *wtarget = am_utf8_to_wide(target);
    free(target);
    free(owned);
    if (!wtarget) {
        return -1;
    }

    HINSTANCE res = ShellExecuteW(NULL, L"open", wtarget, NULL, NULL, SW_SHOWNORMAL);
    free(wtarget);
    return ((INT_PTR)res > 32) ? 0 : -1;
}

void am_check_uwp_loopback(const char *pkg_prefix, int *out_state, char *detail, size_t detail_len) {
    if (out_state) *out_state = -1;
    if (detail && detail_len > 0) detail[0] = '\0';

    wchar_t cni_path[MAX_PATH + 32];
    if (build_system32_exe(L"CheckNetIsolation.exe", cni_path, sizeof(cni_path) / sizeof(cni_path[0])) != 0) {
        if (detail && detail_len > 0) snprintf(detail, detail_len, "Cannot locate System32 CheckNetIsolation.exe.");
        return;
    }
    wchar_t cmd[MAX_PATH + 96];
    int written = swprintf(cmd, sizeof(cmd) / sizeof(cmd[0]), L"\"%ls\" LoopbackExempt -s", cni_path);
    if (written <= 0 || (size_t)written >= sizeof(cmd) / sizeof(cmd[0])) {
        if (detail && detail_len > 0) snprintf(detail, detail_len, "Command line too long.");
        return;
    }

    /* CheckNetIsolation output can be large when many UWP apps are exempt. */
    size_t buf_cap = 256 * 1024;
    char *buf = (char *)malloc(buf_cap);
    if (!buf) {
        if (detail && detail_len > 0) snprintf(detail, detail_len, "Out of memory.");
        return;
    }

    DWORD exit_code = 1;
    if (run_capture_stdout(cni_path, cmd, 8000, 1, buf, buf_cap, &exit_code) != 0) {
        free(buf);
        if (detail && detail_len > 0) snprintf(detail, detail_len, "CheckNetIsolation unavailable or timed out.");
        return;
    }
    if (exit_code != 0) {
        free(buf);
        if (detail && detail_len > 0) {
            snprintf(detail, detail_len, "CheckNetIsolation exited with code %lu.", (unsigned long)exit_code);
        }
        return;
    }

    /* Console tools write in OEM code page; try CP_OEMCP first, then CP_ACP, if not valid UTF-8. */
    char *utf8_buf = NULL;
    const char *scan = buf;
    int valid_utf8 = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, buf, -1, NULL, 0);
    if (valid_utf8 <= 0) {
        UINT codepages[2] = { CP_OEMCP, CP_ACP };
        for (int cp_i = 0; cp_i < 2 && !utf8_buf; cp_i++) {
            int wlen = MultiByteToWideChar(codepages[cp_i], 0, buf, -1, NULL, 0);
            if (wlen > 0) {
                wchar_t *wtmp = (wchar_t *)malloc((size_t)wlen * sizeof(wchar_t));
                if (wtmp) {
                    if (MultiByteToWideChar(codepages[cp_i], 0, buf, -1, wtmp, wlen) > 0) {
                        utf8_buf = am_wide_to_utf8(wtmp);
                    }
                    free(wtmp);
                }
            }
        }
        if (utf8_buf) {
            scan = utf8_buf;
        } else {
            /* Guarantee valid UTF-8 for downstream JSON/console output. */
            for (char *p = buf; *p != '\0'; p++) {
                if ((unsigned char)*p >= 0x80) *p = '?';
            }
        }
    }

    const char *line = scan;
    while (*line) {
        const char *eol = strpbrk(line, "\r\n");
        size_t llen = eol ? (size_t)(eol - line) : strlen(line);
        if (llen > 0) {
            char tmp[512];
            size_t copy_len = llen < sizeof(tmp) - 1 ? llen : sizeof(tmp) - 1;
            memcpy(tmp, line, copy_len);
            tmp[copy_len] = '\0';
            if (am_str_contains_ci(tmp, pkg_prefix)) {
                /* Trim leading whitespace. */
                char *trim = tmp;
                while (*trim && isspace((unsigned char)*trim)) trim++;
                if (out_state) *out_state = 1;
                if (detail && detail_len > 0) snprintf(detail, detail_len, "%s", trim);
                free(utf8_buf);
                free(buf);
                return;
            }
        }
        if (!eol) break;
        line = eol;
        while (*line == '\r' || *line == '\n') line++;
    }

    free(utf8_buf);
    free(buf);
    if (out_state) *out_state = 0;
    if (detail && detail_len > 0) {
        snprintf(detail, detail_len, "%s is not listed in LoopbackExempt.", pkg_prefix);
    }
}

void am_sleep_ms(unsigned int ms) {
    Sleep(ms);
}

static int is_uri_safe(unsigned char c) {
    return (c >= 'A' && c <= 'Z') ||
           (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') ||
           c == '-' || c == '_' || c == '.' || c == '~' || c == '/' || c == ':';
}

char *am_path_to_file_uri(const char *path_utf8, int readonly) {
    if (!path_utf8) {
        return NULL;
    }
    wchar_t *wpath = am_utf8_to_wide(path_utf8);
    if (!wpath) {
        return NULL;
    }
    DWORD full_len = GetFullPathNameW(wpath, 0, NULL, NULL);
    wchar_t *wfull = NULL;
    const wchar_t *use_wide = wpath;
    if (full_len > 0) {
        wfull = (wchar_t *)malloc((size_t)(full_len + 1) * sizeof(wchar_t));
        if (wfull && GetFullPathNameW(wpath, full_len + 1, wfull, NULL) > 0) {
            use_wide = wfull;
        }
    }
    char *abs_utf8 = am_wide_to_utf8(use_wide);
    free(wfull);
    free(wpath);
    if (!abs_utf8) {
        return NULL;
    }

    const char *src = abs_utf8;
    int is_unc = 0;
    if (strncmp(src, "\\\\?\\UNC\\", 8) == 0 || strncmp(src, "//?/UNC/", 8) == 0) {
        src += 8;
        is_unc = 1;
    } else if (strncmp(src, "\\\\?\\", 4) == 0 || strncmp(src, "//?/", 4) == 0) {
        src += 4;
    } else if ((src[0] == '\\' && src[1] == '\\') || (src[0] == '/' && src[1] == '/')) {
        src += 2;
        is_unc = 1;
    }

    /* Worst-case expansion: 3 bytes per char + prefix + query. */
    size_t max_len = 16 + strlen(src) * 3 + 16;
    char *uri = (char *)malloc(max_len);
    if (!uri) {
        free(abs_utf8);
        return NULL;
    }

    char *out = uri;
    if (is_unc) {
        strcpy(out, "file://");
        out += 7;
    } else {
        strcpy(out, "file:///");
        out += 8;
    }

    static const char hex[] = "0123456789ABCDEF";
    for (const unsigned char *p = (const unsigned char *)src; *p != '\0'; p++) {
        unsigned char c = (*p == '\\') ? '/' : *p;
        if (is_uri_safe(c)) {
            *out++ = (char)c;
        } else {
            *out++ = '%';
            *out++ = hex[(c >> 4) & 0x0F];
            *out++ = hex[c & 0x0F];
        }
    }
    if (readonly) {
        strcpy(out, "?mode=ro");
    } else {
        *out = '\0';
    }

    free(abs_utf8);
    return uri;
}
