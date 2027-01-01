#define WIN32_LEAN_AND_MEAN
#include "diagnostics.h"
#include "platform_win.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
#define WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY 4
#endif

int am_is_fake_ip_address(const char *ip_str) {
    if (!ip_str || ip_str[0] == '\0') {
        return 0;
    }
    struct in_addr addr;
    if (inet_pton(AF_INET, ip_str, &addr) != 1) {
        return 0;
    }
    uint32_t host_ip = ntohl(addr.s_addr);
    /* RFC 2544 benchmarking block used by Clash/Mihomo Fake-IP: 198.18.0.0/15. */
    return (host_ip & 0xFFFE0000U) == 0xC6120000U;
}

static void check_single_dns(const char *domain, AmDnsResult *out) {
    memset(out, 0, sizeof(*out));
    snprintf(out->domain, sizeof(out->domain), "%s", domain);

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_family = AF_UNSPEC;

    struct addrinfo *res = NULL;
    int rc = getaddrinfo(domain, "443", &hints, &res);
    if (rc != 0 || !res) {
        snprintf(out->error, sizeof(out->error), "DNS lookup failed (code %d)", rc);
        return;
    }

    for (struct addrinfo *p = res; p != NULL && out->addr_count < AM_MAX_DNS_ADDRS; p = p->ai_next) {
        char buf[64] = {0};
        if (p->ai_family == AF_INET) {
            struct sockaddr_in *sin = (struct sockaddr_in *)p->ai_addr;
            if (!inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf))) continue;
        } else if (p->ai_family == AF_INET6) {
            struct sockaddr_in6 *sin6 = (struct sockaddr_in6 *)p->ai_addr;
            if (!inet_ntop(AF_INET6, &sin6->sin6_addr, buf, sizeof(buf))) continue;
        } else {
            continue;
        }

        /* Deduplicate. */
        int dup = 0;
        for (size_t i = 0; i < out->addr_count; i++) {
            if (strcmp(out->addresses[i], buf) == 0) {
                dup = 1;
                break;
            }
        }
        if (dup) continue;

        snprintf(out->addresses[out->addr_count], sizeof(out->addresses[out->addr_count]), "%s", buf);
        out->addr_count++;
        if (am_is_fake_ip_address(buf)) {
            out->is_fake_ip = 1;
        }
    }

    freeaddrinfo(res);
}

static void check_dns_all(AmDiagReport *report) {
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        return;
    }
    const char *domains[3] = {
        "is1-ssl.mzstatic.com",
        "itunes.apple.com",
        "librarydaap.itunes.apple.com"
    };
    report->dns_count = 3;
    for (size_t i = 0; i < 3; i++) {
        check_single_dns(domains[i], &report->dns_checks[i]);
    }
    WSACleanup();
}

static HINTERNET open_winhttp_session(DWORD *out_err) {
    const wchar_t *ua = L"AppleMusicArtworkReviver/" AM_VERSION_W;
    /* Respect Windows 10/11 System Proxy & PAC (Clash Verge System Proxy mode). */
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
        if (out_err) *out_err = GetLastError();
        return NULL;
    }
    WinHttpSetTimeouts(hSession, 5000, 5000, 5000, 5000);
    return hSession;
}

static void probe_single_url(HINTERNET shared_session, const char *url, AmUrlProbe *out) {
    memset(out, 0, sizeof(*out));
    wchar_t *wurl = am_utf8_to_wide(url);
    if (!wurl) {
        snprintf(out->error, sizeof(out->error), "URL conversion failed");
        return;
    }

    wchar_t host[256] = {0};
    wchar_t path[1024] = {0};
    URL_COMPONENTS comps;
    memset(&comps, 0, sizeof(comps));
    comps.dwStructSize = sizeof(comps);
    comps.lpszHostName = host;
    comps.dwHostNameLength = 256;
    comps.lpszUrlPath = path;
    comps.dwUrlPathLength = 1024;

    if (!WinHttpCrackUrl(wurl, 0, 0, &comps) ||
        (comps.nScheme != INTERNET_SCHEME_HTTP && comps.nScheme != INTERNET_SCHEME_HTTPS)) {
        free(wurl);
        snprintf(out->error, sizeof(out->error), "Invalid HTTP(S) URL format");
        return;
    }
    free(wurl);

    HINTERNET hSession = shared_session;
    int own_session = 0;
    if (!hSession) {
        DWORD open_err = 0;
        hSession = open_winhttp_session(&open_err);
        if (!hSession) {
            snprintf(out->error, sizeof(out->error), "WinHttpOpen failed (%lu)", (unsigned long)open_err);
            return;
        }
        own_session = 1;
    }

    HINTERNET hConnect = WinHttpConnect(hSession, host, comps.nPort, 0);
    if (!hConnect) {
        snprintf(out->error, sizeof(out->error), "WinHttpConnect failed (%lu)", (unsigned long)GetLastError());
        if (own_session) WinHttpCloseHandle(hSession);
        return;
    }

    DWORD req_flags = (comps.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    const wchar_t *methods[2] = { L"HEAD", L"GET" };
    for (int m = 0; m < 2; m++) {
        /* Reset per-attempt fields so a GET network failure never keeps stale HEAD status codes. */
        out->status_code = 0;
        out->content_type[0] = '\0';
        out->ok = 0;
        out->error[0] = '\0';

        HINTERNET hReq = WinHttpOpenRequest(
            hConnect,
            methods[m],
            path[0] ? path : L"/",
            NULL,
            WINHTTP_NO_REFERER,
            WINHTTP_DEFAULT_ACCEPT_TYPES,
            req_flags
        );
        if (!hReq) {
            snprintf(out->error, sizeof(out->error), "WinHttpOpenRequest failed (%lu)", (unsigned long)GetLastError());
            break;
        }
        BOOL sent = WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
        if (sent && WinHttpReceiveResponse(hReq, NULL)) {
            DWORD status = 0;
            DWORD sz = sizeof(status);
            if (WinHttpQueryHeaders(
                    hReq,
                    WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                    WINHTTP_HEADER_NAME_BY_INDEX,
                    &status,
                    &sz,
                    WINHTTP_NO_HEADER_INDEX
                )) {
                out->status_code = (int)status;
                wchar_t ctype_w[128] = {0};
                DWORD csz = sizeof(ctype_w);
                if (WinHttpQueryHeaders(
                        hReq,
                        WINHTTP_QUERY_CONTENT_TYPE,
                        WINHTTP_HEADER_NAME_BY_INDEX,
                        ctype_w,
                        &csz,
                        WINHTTP_NO_HEADER_INDEX
                    )) {
                    char *ctype_u8 = am_wide_to_utf8(ctype_w);
                    if (ctype_u8) {
                        snprintf(out->content_type, sizeof(out->content_type), "%s", ctype_u8);
                        free(ctype_u8);
                    }
                }
                if (m == 0 && (status == 403 || status == 405)) {
                    WinHttpCloseHandle(hReq);
                    continue;
                }
                out->ok = (status >= 200 && status < 300);
                out->error[0] = '\0';
            } else {
                snprintf(out->error, sizeof(out->error), "WinHttpQueryHeaders failed (%lu)", (unsigned long)GetLastError());
            }
        } else {
            snprintf(out->error, sizeof(out->error), "HTTP request failed (%lu)", (unsigned long)GetLastError());
        }
        WinHttpCloseHandle(hReq);
        break;
    }

    WinHttpCloseHandle(hConnect);
    if (own_session) {
        WinHttpCloseHandle(hSession);
    }
}

void am_build_recommendations(AmDiagReport *report) {
    report->rec_count = 0;

    if (report->stats.ref_error > 0 && report->rec_count < AM_MAX_RECS) {
        snprintf(
            report->recommendations[report->rec_count++],
            sizeof(report->recommendations[0]),
            "发现 %lld 条死锁封面 (status=5，影响 %lld 首曲目)，请运行 repair 直连恢复或解锁（不会清除已缓存封面）。 / Run repair to recover %lld deadlocked status=5 entries (%lld tracks).",
            (long long)report->stats.ref_error,
            (long long)report->stats.affected_tracks_error,
            (long long)report->stats.ref_error,
            (long long)report->stats.affected_tracks_error
        );
    }

    int64_t orphan_dead = report->stats.orphan_in_progress + report->stats.orphan_error;
    if (orphan_dead > 0 && report->rec_count < AM_MAX_RECS) {
        snprintf(
            report->recommendations[report->rec_count++],
            sizeof(report->recommendations[0]),
            "存在 %lld 条已删曲目遗留的孤儿失败记录，运行 repair 清理可避免后台死循环。 / Clean %lld orphaned dead records left by deleted tracks.",
            (long long)orphan_dead,
            (long long)orphan_dead
        );
    }

    int any_fake = 0;
    for (size_t i = 0; i < report->dns_count; i++) {
        if (report->dns_checks[i].is_fake_ip) {
            any_fake = 1;
            break;
        }
    }
    if (any_fake && report->rec_count < AM_MAX_RECS) {
        snprintf(
            report->recommendations[report->rec_count++],
            sizeof(report->recommendations[0]),
            "检测到 Apple 域名返回代理 Fake-IP (198.18.x.x)，请将 '+.mzstatic.com'、'+.itunes.apple.com'、'+.music.apple.com' 加入 fake-ip-filter。 / Fake-IP detected; add Apple domains to fake-ip-filter."
        );
    }

    if (report->musicdb_checked && report->missing.available && report->missing.album_count > 0 && report->rec_count < AM_MAX_RECS) {
        snprintf(
            report->recommendations[report->rec_count++],
            sizeof(report->recommendations[0]),
            "%zu 张专辑在 Library.musicdb 中缺少 cloud-artwork-token（版权替换 %d，已下架 %d），运行 'missing' 查看或 'missing --export' 导出封面。 / %zu album(s) lack token in Library.musicdb; run 'missing --export'.",
            report->missing.album_count,
            report->missing.catalog_replaced_count,
            report->missing.delisted_count,
            report->missing.album_count
        );
    }

    if (report->uwp_checked && report->uwp_exempt == 0 && report->rec_count < AM_MAX_RECS) {
        snprintf(
            report->recommendations[report->rec_count++],
            sizeof(report->recommendations[0]),
            "Apple Music UWP 回环豁免未开启。使用系统代理(127.0.0.1)时请开启回环豁免，或运行 'CheckNetIsolation LoopbackExempt -a -n=AppleInc.AppleMusicWin_nzyj5cx40ttqa'。 / UWP loopback exemption is off."
        );
    }

    if (strcmp(report->stats.integrity_check, "ok") != 0 &&
        strcmp(report->stats.integrity_check, "skipped") != 0 &&
        report->rec_count < AM_MAX_RECS) {
        snprintf(
            report->recommendations[report->rec_count++],
            sizeof(report->recommendations[0]),
            "SQLite 完整性检查返回 '%s'，修复前请先手动备份 artwork.sqlite。 / SQLite integrity check reported '%s'. Back up before repair.",
            report->stats.integrity_check,
            report->stats.integrity_check
        );
    }
}

int am_run_diagnostics(
    const char *db_path,
    int check_integrity,
    int check_network,
    size_t check_urls_limit,
    int check_musicdb,
    AmDiagReport *out,
    char *errbuf,
    size_t errbuf_len
) {
    memset(out, 0, sizeof(*out));
    out->uwp_exempt = -1;

    int rc = am_db_query_stats(db_path, check_integrity, 5000, &out->stats, errbuf, errbuf_len);
    if (rc != 0) {
        return rc;
    }

    if (check_network) {
        check_dns_all(out);
        out->uwp_checked = 1;
        am_check_uwp_loopback(AM_DEFAULT_PACKAGE_NAME, &out->uwp_exempt, out->uwp_detail, sizeof(out->uwp_detail));
    }

    if (check_urls_limit > 0) {
        char **urls = NULL;
        size_t ucount = 0;
        int sample_rc = am_db_sample_direct_urls(db_path, check_urls_limit, &urls, &ucount, errbuf, errbuf_len);
        if (sample_rc != 0) {
            return sample_rc;
        }
        if (ucount > 0) {
            out->url_probes = (AmUrlProbe *)calloc(ucount, sizeof(AmUrlProbe));
            if (!out->url_probes) {
                am_db_free_url_list(urls, ucount);
                snprintf(errbuf, errbuf_len, "Out of memory.");
                return -1;
            }
            out->url_probe_count = ucount;
            HINTERNET shared = open_winhttp_session(NULL);
            for (size_t i = 0; i < ucount; i++) {
                char expanded[1280];
                const char *target_url = urls[i];
                if (am_build_artwork_download_url(AM_LOC_DIRECT_URL, urls[i], expanded, sizeof(expanded))) {
                    target_url = expanded;
                }
                probe_single_url(shared, target_url, &out->url_probes[i]);
            }
            if (shared) {
                WinHttpCloseHandle(shared);
            }
            am_db_free_url_list(urls, ucount);
        }
    }

    if (check_musicdb) {
        out->musicdb_checked = 1;
        am_musicdb_scan_missing(db_path, 5000, &out->missing);
    }

    am_build_recommendations(out);
    return 0;
}

void am_diag_free(AmDiagReport *report) {
    if (!report) return;
    free(report->url_probes);
    report->url_probes = NULL;
    report->url_probe_count = 0;
    am_missing_report_free(&report->missing);
}
