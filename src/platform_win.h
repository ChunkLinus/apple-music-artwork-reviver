#ifndef AM_PLATFORM_WIN_H
#define AM_PLATFORM_WIN_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AM_VERSION              "2.0.0-c"
#define AM_VERSION_W            L"2.0.0-c"
#define AM_DEFAULT_PACKAGE_NAME "AppleInc.AppleMusicWin"
#define AM_DEFAULT_AUMID        "AppleInc.AppleMusicWin_nzyj5cx40ttqa!App"

/* UTF-8 <-> UTF-16 helpers (caller frees returned buffer with free()). */
wchar_t *am_utf8_to_wide(const char *utf8);
char *am_wide_to_utf8(const wchar_t *wide);

/* Locate default Apple Music artwork.sqlite path (UTF-8, caller frees). */
char *am_find_default_db_path(void);

/* Derive artwork/ folder path adjacent to artwork.sqlite (UTF-8, caller frees). */
char *am_derive_artwork_dir(const char *db_path_utf8);

/* Return 1 if file exists and is not a directory, 0 otherwise. */
int am_file_exists(const char *path_utf8);

/* Return file size in bytes and Unix mtime (0 on failure). */
int am_file_stat(const char *path_utf8, uint64_t *out_size, int64_t *out_mtime);

/* Copy file faithfully (preserves overwrite). Returns 0 on success. */
int am_copy_file(const char *src_utf8, const char *dst_utf8);

/* Delete a file if it exists. Returns 0 on success or missing file. */
int am_delete_file_if_exists(const char *path_utf8);

/* Scan artwork/ directory for regular file count and total byte size. */
int am_scan_dir_stats(const char *dir_utf8, uint64_t *out_count, uint64_t *out_bytes);

/* Format local timestamp as YYYYMMDD-HHMMSS-mmm. */
void am_format_timestamp(char *buf, size_t buf_len);

/* Return 1 if s is a valid UWP PackageFamilyName starting with expected_prefix. */
int am_is_valid_package_family_name(const char *s, const char *expected_prefix);

/* Dynamically resolve Apple Music PackageFamilyName!App AUMID (caller frees). */
char *am_resolve_app_aumid(void);

/* Gracefully close AppleMusic.exe windows to let WAL flush, then force residual processes. */
void am_stop_apple_music(unsigned int grace_ms, unsigned int force_ms);

/* Launch Apple Music via shell:AppsFolder\<aumid>. Returns 0 on success. */
int am_launch_apple_music(const char *aumid_or_null);

/* Read-only check via CheckNetIsolation LoopbackExempt -s.
 * Sets *out_state to: 1=exempt, 0=not exempt, -1=unknown/error. */
void am_check_uwp_loopback(const char *pkg_prefix, int *out_state, char *detail, size_t detail_len);

/* Portable case-insensitive substring check. */
int am_str_contains_ci(const char *haystack, const char *needle);

/* Sleep for milliseconds. */
void am_sleep_ms(unsigned int ms);

/* Convert a Windows file path (UTF-8) to a percent-encoded file:/// URI (caller frees). */
char *am_path_to_file_uri(const char *path_utf8, int readonly);

#ifdef __cplusplus
}
#endif

#endif /* AM_PLATFORM_WIN_H */
