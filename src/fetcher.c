#define WIN32_LEAN_AND_MEAN
#include "fetcher.h"
#include "platform_win.h"

#include <windows.h>
#include <winhttp.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
#define WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY 4
#endif

#ifndef WINHTTP_OPTION_MAX_CONNS_PER_SERVER
#define WINHTTP_OPTION_MAX_CONNS_PER_SERVER 103
#endif

#define AM_MAX_IMAGE_BYTES (25U * 1024U * 1024U)
#define AM_COMMIT_BATCH_SZ 50

static uint16_t read_u16_be(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t read_u32_be(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |
           (uint32_t)p[3];
}

int am_parse_image_info(
    const uint8_t *data,
    size_t len,
    char *out_ext,
    size_t ext_len,
    int *out_width,
    int *out_height
) {
    if (!data || len < 8 || !out_ext || ext_len < 5 || !out_width || !out_height) {
        return 0;
    }
    *out_width = 0;
    *out_height = 0;
    out_ext[0] = '\0';

    /* PNG signature + IHDR chunk. */
    static const uint8_t kPngSig[8] = { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A };
    if (len >= 24 && memcmp(data, kPngSig, 8) == 0) {
        if (memcmp(data + 12, "IHDR", 4) == 0) {
            uint32_t w = read_u32_be(data + 16);
            uint32_t h = read_u32_be(data + 20);
            if (w > 0 && h > 0 && w <= 32768U && h <= 32768U) {
                snprintf(out_ext, ext_len, "png");
                *out_width = (int)w;
                *out_height = (int)h;
                return 1;
            }
        }
        return 0;
    }

    /* JPEG SOI + SOF marker scan. */
    if (data[0] == 0xFF && data[1] == 0xD8) {
        size_t pos = 2;
        while (pos < len) {
            if (data[pos] != 0xFF) {
                return 0;
            }
            while (pos < len && data[pos] == 0xFF) {
                pos++;
            }
            if (pos >= len) {
                return 0;
            }
            uint8_t marker = data[pos++];
            if (marker == 0xD9 || marker == 0xDA) {
                return 0; /* EOI or SOS before SOF */
            }
            if (marker == 0x00 || marker == 0x01 || (marker >= 0xD0 && marker <= 0xD8)) {
                continue;
            }
            if (len - pos < 2) {
                return 0;
            }
            uint16_t seg_len = read_u16_be(data + pos);
            if (seg_len < 2 || len - pos < (size_t)seg_len) {
                return 0;
            }
            int is_sof =
                (marker >= 0xC0 && marker <= 0xC3) ||
                (marker >= 0xC5 && marker <= 0xC7) ||
                (marker >= 0xC9 && marker <= 0xCB) ||
                (marker >= 0xCD && marker <= 0xCF);
            if (is_sof) {
                if (seg_len < 7) {
                    return 0;
                }
                uint16_t h = read_u16_be(data + pos + 3);
                uint16_t w = read_u16_be(data + pos + 5);
                if (w > 0 && h > 0) {
                    snprintf(out_ext, ext_len, "jpeg");
                    *out_width = (int)w;
                    *out_height = (int)h;
                    return 1;
                }
                return 0;
            }
            pos += (size_t)seg_len;
        }
    }

    return 0;
}

void *am_http_session_create(int max_conns_per_server, uint32_t timeout_ms) {
    const wchar_t *ua = L"AppleMusicArtworkReviver/" AM_VERSION_W;
    HINTERNET hSession = WinHttpOpen(
        ua,
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0
    );
    if (!hSession) {
        hSession = WinHttpOpen(
            ua,
            WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
            WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS,
            0
        );
    }
    if (!hSession) {
        return NULL;
    }

    int t = (timeout_ms > 0) ? (int)timeout_ms : 15000;
    int resolve_ms = (t < 8000) ? t : 8000;
    int connect_ms = (t < 10000) ? t : 10000;
    WinHttpSetTimeouts(hSession, resolve_ms, connect_ms, connect_ms, t);

    if (max_conns_per_server > 0) {
        DWORD conns = (DWORD)max_conns_per_server;
        WinHttpSetOption(
            hSession,
            WINHTTP_OPTION_MAX_CONNS_PER_SERVER,
            &conns,
            (DWORD)sizeof(conns)
        );
    }
    return (void *)hSession;
}

void am_http_session_close(void *session) {
    if (session) {
        WinHttpCloseHandle((HINTERNET)session);
    }
}

int am_http_get_url(
    void *shared_session,
    const char *url,
    uint8_t **out_data,
    size_t *out_len,
    int *out_http_status,
    size_t max_bytes,
    char *errbuf,
    size_t errbuf_len
) {
    if (out_data) *out_data = NULL;
    if (out_len) *out_len = 0;
    if (out_http_status) *out_http_status = 0;
    if (errbuf && errbuf_len > 0) errbuf[0] = '\0';

    if (!url || !out_data || !out_len) {
        if (errbuf && errbuf_len > 0) snprintf(errbuf, errbuf_len, "Invalid HTTP GET arguments.");
        return -1;
    }

    wchar_t *wurl = am_utf8_to_wide(url);
    if (!wurl) {
        if (errbuf && errbuf_len > 0) snprintf(errbuf, errbuf_len, "URL conversion failed.");
        return -1;
    }

    wchar_t host[256] = {0};
    wchar_t path[2048] = {0};
    URL_COMPONENTS comps;
    memset(&comps, 0, sizeof(comps));
    comps.dwStructSize = sizeof(comps);
    comps.lpszHostName = host;
    comps.dwHostNameLength = (DWORD)(sizeof(host) / sizeof(host[0]));
    comps.lpszUrlPath = path;
    comps.dwUrlPathLength = (DWORD)(sizeof(path) / sizeof(path[0]));

    /* Note: include query string in lpszUrlPath when lpszExtraInfo is NULL. */
    if (!WinHttpCrackUrl(wurl, 0, 0, &comps) ||
        (comps.nScheme != INTERNET_SCHEME_HTTP && comps.nScheme != INTERNET_SCHEME_HTTPS)) {
        free(wurl);
        if (errbuf && errbuf_len > 0) snprintf(errbuf, errbuf_len, "Invalid HTTP(S) URL format.");
        return -1;
    }
    free(wurl);

    HINTERNET hSession = (HINTERNET)shared_session;
    int own_session = 0;
    if (!hSession) {
        hSession = (HINTERNET)am_http_session_create(4, 15000);
        if (!hSession) {
            if (errbuf && errbuf_len > 0) {
                snprintf(errbuf, errbuf_len, "WinHttpOpen failed (%lu)", (unsigned long)GetLastError());
            }
            return -1;
        }
        own_session = 1;
    }

    HINTERNET hConnect = WinHttpConnect(hSession, host, comps.nPort, 0);
    if (!hConnect) {
        if (errbuf && errbuf_len > 0) {
            snprintf(errbuf, errbuf_len, "WinHttpConnect failed (%lu)", (unsigned long)GetLastError());
        }
        if (own_session) am_http_session_close(hSession);
        return -1;
    }

    DWORD req_flags = (comps.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hReq = WinHttpOpenRequest(
        hConnect,
        L"GET",
        path[0] ? path : L"/",
        NULL,
        WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        req_flags
    );
    if (!hReq) {
        if (errbuf && errbuf_len > 0) {
            snprintf(errbuf, errbuf_len, "WinHttpOpenRequest failed (%lu)", (unsigned long)GetLastError());
        }
        WinHttpCloseHandle(hConnect);
        if (own_session) am_http_session_close(hSession);
        return -1;
    }

    int rc = -1;
    uint8_t *buf = NULL;
    size_t used = 0;
    size_t cap = 0;

    if (!WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(hReq, NULL)) {
        if (errbuf && errbuf_len > 0) {
            snprintf(errbuf, errbuf_len, "HTTP request failed (%lu)", (unsigned long)GetLastError());
        }
        goto cleanup;
    }

    DWORD status = 0;
    DWORD status_sz = (DWORD)sizeof(status);
    if (!WinHttpQueryHeaders(
            hReq,
            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX,
            &status,
            &status_sz,
            WINHTTP_NO_HEADER_INDEX
        )) {
        if (errbuf && errbuf_len > 0) {
            snprintf(errbuf, errbuf_len, "WinHttpQueryHeaders failed (%lu)", (unsigned long)GetLastError());
        }
        goto cleanup;
    }
    if (out_http_status) {
        *out_http_status = (int)status;
    }

    if (status < 200 || status >= 300) {
        if (errbuf && errbuf_len > 0) {
            snprintf(errbuf, errbuf_len, "HTTP %lu", (unsigned long)status);
        }
        rc = 0;
        goto cleanup;
    }

    cap = 16384;
    buf = (uint8_t *)malloc(cap);
    if (!buf) {
        if (errbuf && errbuf_len > 0) snprintf(errbuf, errbuf_len, "Out of memory.");
        goto cleanup;
    }

    for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hReq, &avail)) {
            if (errbuf && errbuf_len > 0) {
                snprintf(errbuf, errbuf_len, "WinHttpQueryDataAvailable failed (%lu)", (unsigned long)GetLastError());
            }
            goto cleanup;
        }
        if (avail == 0) {
            break;
        }
        if (max_bytes > 0 && ((size_t)avail > max_bytes || used > max_bytes - (size_t)avail)) {
            if (errbuf && errbuf_len > 0) {
                snprintf(errbuf, errbuf_len, "Response exceeded size limit.");
            }
            goto cleanup;
        }
        if (used + (size_t)avail > cap) {
            size_t new_cap = cap;
            while (new_cap < used + (size_t)avail) {
                if (new_cap > max_bytes && max_bytes > 0) {
                    new_cap = max_bytes;
                    break;
                }
                new_cap = (new_cap < (1U << 20)) ? (new_cap * 2) : (new_cap + (1U << 20));
            }
            if (new_cap < used + (size_t)avail) {
                new_cap = used + (size_t)avail;
            }
            uint8_t *tmp = (uint8_t *)realloc(buf, new_cap);
            if (!tmp) {
                if (errbuf && errbuf_len > 0) snprintf(errbuf, errbuf_len, "Out of memory.");
                goto cleanup;
            }
            buf = tmp;
            cap = new_cap;
        }
        DWORD read_now = 0;
        if (!WinHttpReadData(hReq, buf + used, avail, &read_now)) {
            if (errbuf && errbuf_len > 0) {
                snprintf(errbuf, errbuf_len, "WinHttpReadData failed (%lu)", (unsigned long)GetLastError());
            }
            goto cleanup;
        }
        if (read_now == 0) {
            break;
        }
        used += (size_t)read_now;
    }

    *out_data = buf;
    *out_len = used;
    buf = NULL;
    rc = 0;

cleanup:
    free(buf);
    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConnect);
    if (own_session) am_http_session_close(hSession);
    return rc;
}

static int is_retryable_status(int status) {
    return status == 429 || status == 500 || status == 502 || status == 503 || status == 504;
}

typedef struct FetchCtx {
    const AmPendingArtwork *items;
    const size_t *indices;
    size_t direct_count;
    char artwork_dir[1024];
    void *http_session;

    CRITICAL_SECTION lock;
    HANDLE progress_event;

    size_t next_idx;
    size_t completed_count;
    size_t succeeded_count;
    size_t failed_count;

    AmFetchedUpdate *queue;
    size_t queue_len;
    size_t queue_cap;

    volatile LONG active_workers;
    volatile LONG abort_flag;
} FetchCtx;

static void push_update(FetchCtx *ctx, const AmFetchedUpdate *upd) {
    EnterCriticalSection(&ctx->lock);
    if (ctx->queue_len == ctx->queue_cap) {
        size_t new_cap = (ctx->queue_cap == 0) ? 128 : (ctx->queue_cap * 2);
        AmFetchedUpdate *tmp = (AmFetchedUpdate *)realloc(ctx->queue, new_cap * sizeof(AmFetchedUpdate));
        if (tmp) {
            ctx->queue = tmp;
            ctx->queue_cap = new_cap;
        } else {
            ctx->failed_count++;
            ctx->completed_count++;
            LeaveCriticalSection(&ctx->lock);
            SetEvent(ctx->progress_event);
            return;
        }
    }
    ctx->queue[ctx->queue_len++] = *upd;
    ctx->succeeded_count++;
    ctx->completed_count++;
    LeaveCriticalSection(&ctx->lock);
    SetEvent(ctx->progress_event);
}

static void record_failure(FetchCtx *ctx) {
    EnterCriticalSection(&ctx->lock);
    ctx->failed_count++;
    ctx->completed_count++;
    LeaveCriticalSection(&ctx->lock);
    SetEvent(ctx->progress_event);
}

static DWORD WINAPI fetch_worker(LPVOID param) {
    FetchCtx *ctx = (FetchCtx *)param;
    static const unsigned int kBackoffMs[3] = { 0, 400, 1200 };

    for (;;) {
        if (InterlockedCompareExchange(&ctx->abort_flag, 0, 0) != 0) {
            break;
        }

        size_t pos = 0;
        EnterCriticalSection(&ctx->lock);
        if (ctx->next_idx < ctx->direct_count) {
            pos = ctx->next_idx++;
        } else {
            LeaveCriticalSection(&ctx->lock);
            break;
        }
        LeaveCriticalSection(&ctx->lock);

        const AmPendingArtwork *it = &ctx->items[ctx->indices[pos]];
        int ok = 0;
        uint8_t *img_bytes = NULL;
        size_t img_len = 0;

        for (int attempt = 0; attempt < 3; attempt++) {
            if (InterlockedCompareExchange(&ctx->abort_flag, 0, 0) != 0) {
                break;
            }
            if (kBackoffMs[attempt] > 0) {
                Sleep(kBackoffMs[attempt]);
            }
            int http_status = 0;
            char req_err[128] = {0};
            uint8_t *data = NULL;
            size_t len = 0;
            int rc = am_http_get_url(
                ctx->http_session,
                it->resolved_url,
                &data,
                &len,
                &http_status,
                AM_MAX_IMAGE_BYTES,
                req_err,
                sizeof(req_err)
            );
            if (rc == 0 && http_status >= 200 && http_status < 300 && data && len > 0) {
                img_bytes = data;
                img_len = len;
                ok = 1;
                break;
            }
            free(data);
            if (rc == 0 && http_status > 0 && !is_retryable_status(http_status)) {
                break; /* 400/403/404/410 etc.: do not retry */
            }
        }

        if (!ok) {
            record_failure(ctx);
            continue;
        }

        char ext[16] = {0};
        int w = 0, h = 0;
        if (!am_parse_image_info(img_bytes, img_len, ext, sizeof(ext), &w, &h)) {
            free(img_bytes);
            record_failure(ctx);
            continue;
        }

        char hash_hex[65] = {0};
        if (am_sha256_hex_upper(img_bytes, img_len, hash_hex) != 0) {
            free(img_bytes);
            record_failure(ctx);
            continue;
        }

        char out_path[1280];
        int pn = snprintf(
            out_path,
            sizeof(out_path),
            "%s\\%s_sk%d.%s",
            ctx->artwork_dir,
            it->artwork_id,
            it->size_kind,
            ext
        );
        if (pn < 0 || (size_t)pn >= sizeof(out_path) || am_write_file_atomic(out_path, img_bytes, img_len) != 0) {
            free(img_bytes);
            record_failure(ctx);
            continue;
        }
        free(img_bytes);

        AmFetchedUpdate upd;
        memset(&upd, 0, sizeof(upd));
        snprintf(upd.artwork_id, sizeof(upd.artwork_id), "%s", it->artwork_id);
        upd.size_kind = it->size_kind;
        snprintf(upd.extension, sizeof(upd.extension), "%s", ext);
        snprintf(upd.image_hash, sizeof(upd.image_hash), "%s", hash_hex);
        upd.width = w;
        upd.height = h;
        push_update(ctx, &upd);
    }

    InterlockedDecrement(&ctx->active_workers);
    SetEvent(ctx->progress_event);
    return 0;
}

static int stdout_is_console(void) {
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    if (hOut == INVALID_HANDLE_VALUE || !hOut) {
        return 0;
    }
    DWORD mode = 0;
    return GetConsoleMode(hOut, &mode) ? 1 : 0;
}

int am_fetch_and_backfill_artwork(
    const char *db_path,
    const AmPendingArtwork *items,
    size_t item_count,
    int concurrency,
    int timeout_ms,
    AmFetchStats *out_stats,
    char *errbuf,
    size_t errbuf_len
) {
    if (!db_path || (item_count > 0 && !items) || !out_stats) {
        snprintf(errbuf, errbuf_len, "Invalid arguments.");
        return -1;
    }
    memset(out_stats, 0, sizeof(*out_stats));
    snprintf(out_stats->integrity_check, sizeof(out_stats->integrity_check), "skipped");
    out_stats->total_pending = item_count;

    if (item_count == 0) {
        return 0;
    }

    if (concurrency < 1) concurrency = 1;
    if (concurrency > 32) concurrency = 32;

    size_t *indices = (size_t *)malloc(item_count * sizeof(size_t));
    if (!indices) {
        snprintf(errbuf, errbuf_len, "Out of memory.");
        return -1;
    }
    size_t direct_count = 0;
    for (size_t i = 0; i < item_count; i++) {
        if (items[i].can_direct_fetch && am_is_safe_artwork_id(items[i].artwork_id)) {
            indices[direct_count++] = i;
        } else {
            out_stats->skipped_non_cdn++;
        }
    }
    out_stats->direct_candidates = direct_count;
    if (direct_count == 0) {
        free(indices);
        return 0;
    }

    char *art_dir = am_derive_artwork_dir(db_path);
    if (!art_dir) {
        free(indices);
        snprintf(errbuf, errbuf_len, "Failed to derive artwork cache directory.");
        return -1;
    }
    if (am_ensure_dir(art_dir) != 0) {
        snprintf(errbuf, errbuf_len, "Failed to create artwork cache directory: %s", art_dir);
        free(art_dir);
        free(indices);
        return -1;
    }

    FetchCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.items = items;
    ctx.indices = indices;
    ctx.direct_count = direct_count;
    snprintf(ctx.artwork_dir, sizeof(ctx.artwork_dir), "%s", art_dir);
    free(art_dir);

    ctx.http_session = am_http_session_create(concurrency, 15000);
    if (!ctx.http_session) {
        free(indices);
        snprintf(errbuf, errbuf_len, "Failed to initialize WinHTTP session.");
        return -1;
    }

    InitializeCriticalSection(&ctx.lock);
    ctx.progress_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!ctx.progress_event) {
        DeleteCriticalSection(&ctx.lock);
        am_http_session_close(ctx.http_session);
        free(indices);
        snprintf(errbuf, errbuf_len, "Failed to create progress event.");
        return -1;
    }

    int thread_count = (int)((direct_count < (size_t)concurrency) ? direct_count : (size_t)concurrency);
    HANDLE threads[32];
    int spawned = 0;
    ctx.active_workers = (LONG)thread_count;
    for (int i = 0; i < thread_count; i++) {
        HANDLE th = CreateThread(NULL, 0, fetch_worker, &ctx, 0, NULL);
        if (!th) {
            InterlockedDecrement(&ctx.active_workers);
            continue;
        }
        threads[spawned++] = th;
    }

    if (spawned == 0) {
        CloseHandle(ctx.progress_event);
        DeleteCriticalSection(&ctx.lock);
        am_http_session_close(ctx.http_session);
        free(indices);
        snprintf(errbuf, errbuf_len, "Failed to start direct-fetch worker threads.");
        return -1;
    }

    int is_tty = stdout_is_console();
    size_t last_printed = 0;
    int db_failed = 0;
    int committed_total = 0;

    am_printf("      并发拉取 / Direct-fetching %zu 张封面 (%d 线程，瞬时错误自动重试 / threads, auto-retry)...\n",
              direct_count, spawned);
    fflush(stdout);

    for (;;) {
        WaitForSingleObject(ctx.progress_event, 500);

        AmFetchedUpdate *batch = NULL;
        size_t batch_len = 0;
        size_t done_now = 0, ok_now = 0, fail_now = 0;
        LONG alive = InterlockedCompareExchange(&ctx.active_workers, 0, 0);

        EnterCriticalSection(&ctx.lock);
        done_now = ctx.completed_count;
        ok_now = ctx.succeeded_count;
        fail_now = ctx.failed_count;
        if (ctx.queue_len >= AM_COMMIT_BATCH_SZ || (alive == 0 && ctx.queue_len > 0)) {
            batch = ctx.queue;
            batch_len = ctx.queue_len;
            ctx.queue = NULL;
            ctx.queue_len = 0;
            ctx.queue_cap = 0;
        }
        LeaveCriticalSection(&ctx.lock);

        if (batch && batch_len > 0 && !db_failed) {
            int upd_rows = 0;
            if (am_db_apply_fetched_batch(db_path, batch, batch_len, timeout_ms, &upd_rows, errbuf, errbuf_len) != 0) {
                db_failed = 1;
                InterlockedExchange(&ctx.abort_flag, 1);
            } else {
                committed_total += upd_rows;
            }
        }
        free(batch);

        if (done_now != last_printed) {
            if (is_tty) {
                am_printf("\r      进度/Progress: %zu/%zu (OK/成功:%zu | 失败:%zu | 入库:%d)   ",
                          done_now, direct_count, ok_now, fail_now, committed_total);
                fflush(stdout);
                last_printed = done_now;
            } else if (done_now == direct_count || done_now - last_printed >= AM_COMMIT_BATCH_SZ) {
                am_printf("      进度/Progress: %zu/%zu (OK/成功:%zu | 失败:%zu | 入库:%d)\n",
                          done_now, direct_count, ok_now, fail_now, committed_total);
                fflush(stdout);
                last_printed = done_now;
            }
        }

        if (alive == 0) {
            /* Ensure any items enqueued right before last worker exited are flushed. */
            EnterCriticalSection(&ctx.lock);
            int remaining = (ctx.queue_len > 0);
            LeaveCriticalSection(&ctx.lock);
            if (!remaining || db_failed) {
                break;
            }
        }
    }

    if (is_tty && last_printed > 0) {
        am_write_utf8(stdout, "\n", 1);
        fflush(stdout);
    }

    WaitForMultipleObjects((DWORD)spawned, threads, TRUE, INFINITE);
    for (int i = 0; i < spawned; i++) {
        CloseHandle(threads[i]);
    }

    /* Final drain safety check. */
    if (!db_failed && ctx.queue_len > 0) {
        int upd_rows = 0;
        if (am_db_apply_fetched_batch(db_path, ctx.queue, ctx.queue_len, timeout_ms, &upd_rows, errbuf, errbuf_len) != 0) {
            db_failed = 1;
        } else {
            committed_total += upd_rows;
        }
    }

    out_stats->succeeded = ctx.succeeded_count;
    out_stats->failed = ctx.failed_count;
    out_stats->committed_rows = committed_total;

    free(ctx.queue);
    CloseHandle(ctx.progress_event);
    DeleteCriticalSection(&ctx.lock);
    am_http_session_close(ctx.http_session);
    free(indices);

    if (db_failed) {
        return -1;
    }

    if (am_db_check_integrity(db_path, timeout_ms, out_stats->integrity_check, sizeof(out_stats->integrity_check), errbuf, errbuf_len) != 0) {
        return -1;
    }
    if (strcmp(out_stats->integrity_check, "ok") != 0) {
        snprintf(errbuf, errbuf_len, "SQLite integrity check failed after backfill: %s", out_stats->integrity_check);
        return -1;
    }
    return 0;
}
