#define WIN32_LEAN_AND_MEAN
#include "musicdb.h"
#include "db.h"
#include "fetcher.h"
#include "inflate.h"
#include "platform_win.h"

#include <windows.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AM_MUSICDB_MAX_FILE   (128U * 1024U * 1024U)
#define AM_MUSICDB_MAX_DECOMP (256U * 1024U * 1024U)
#define AM_JSON_MAX_BYTES     (8U * 1024U * 1024U)

static uint32_t read_u32_le(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t read_u64_le(const uint8_t *p) {
    return (uint64_t)read_u32_le(p) | ((uint64_t)read_u32_le(p + 4) << 32);
}

static int64_t read_i64_le(const uint8_t *p) {
    uint64_t u = read_u64_le(p);
    int64_t s = 0;
    memcpy(&s, &u, sizeof(s));
    return s;
}

static int mem_contains_ascii(const uint8_t *hay, size_t hay_len, const char *needle) {
    size_t nlen = strlen(needle);
    if (nlen == 0) return 1;
    if (nlen > hay_len) return 0;
    size_t limit = hay_len - nlen;
    for (size_t i = 0; i <= limit; i++) {
        if (hay[i] == (uint8_t)needle[0] && memcmp(hay + i, needle, nlen) == 0) {
            return 1;
        }
    }
    return 0;
}

static int decode_boma_utf16_to_utf8(const uint8_t *raw, size_t raw_len, char *out, size_t out_len) {
    if (!out || out_len == 0) return -1;
    out[0] = '\0';
    if (!raw || raw_len < 16) return -1;
    uint32_t byte_len = read_u32_le(raw + 4);
    if (byte_len == 0) return 0;
    if ((byte_len & 1U) != 0U || (size_t)byte_len > raw_len - 16) {
        return -1;
    }
    int wcount = (int)(byte_len / 2U);
    wchar_t *wbuf = (wchar_t *)malloc(((size_t)wcount + 1) * sizeof(wchar_t));
    if (!wbuf) return -1;
    for (int i = 0; i < wcount; i++) {
        uint16_t ch = (uint16_t)((uint16_t)raw[16 + i * 2] | ((uint16_t)raw[16 + i * 2 + 1] << 8));
        wbuf[i] = (wchar_t)ch;
    }
    wbuf[wcount] = L'\0';
    char *u8 = am_wide_to_utf8(wbuf);
    free(wbuf);
    if (!u8) return -1;
    snprintf(out, out_len, "%s", u8);
    free(u8);
    return 0;
}

static int read_entire_file(const char *path_utf8, uint8_t **out_buf, size_t *out_len, size_t max_bytes) {
    *out_buf = NULL;
    *out_len = 0;
    wchar_t *wp = am_utf8_to_wide(path_utf8);
    if (!wp) return -1;

    HANDLE hFile = CreateFileW(
        wp,
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        NULL
    );
    free(wp);
    if (hFile == INVALID_HANDLE_VALUE) {
        return -1;
    }

    LARGE_INTEGER sz;
    if (!GetFileSizeEx(hFile, &sz) || sz.QuadPart <= 0 || (uint64_t)sz.QuadPart > (uint64_t)max_bytes) {
        CloseHandle(hFile);
        return -1;
    }

    size_t total = (size_t)sz.QuadPart;
    uint8_t *buf = (uint8_t *)malloc(total);
    if (!buf) {
        CloseHandle(hFile);
        return -1;
    }

    size_t off = 0;
    int ok = 1;
    while (off < total) {
        size_t rem = total - off;
        DWORD chunk = (rem > (size_t)(16U * 1024U * 1024U)) ? (DWORD)(16U * 1024U * 1024U) : (DWORD)rem;
        DWORD got = 0;
        if (!ReadFile(hFile, buf + off, chunk, &got, NULL) || got == 0) {
            ok = 0;
            break;
        }
        off += (size_t)got;
    }
    CloseHandle(hFile);
    if (!ok) {
        free(buf);
        return -1;
    }
    *out_buf = buf;
    *out_len = total;
    return 0;
}

typedef struct LamaEntry {
    int64_t album_pid;
    char album[256];
    char artist[256];
} LamaEntry;

typedef struct TrackRec {
    int64_t album_pid;
    int in_art;
    int has_redownload;
    uint32_t orig_album_id;
    uint64_t catalog_track_id;
    char album[256];
    char artist[256];
} TrackRec;

static int cmp_lama_by_pid(const void *a, const void *b) {
    const LamaEntry *ea = (const LamaEntry *)a;
    const LamaEntry *eb = (const LamaEntry *)b;
    if (ea->album_pid < eb->album_pid) return -1;
    if (ea->album_pid > eb->album_pid) return 1;
    return 0;
}

static const LamaEntry *find_lama(const LamaEntry *arr, size_t n, int64_t pid) {
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (arr[mid].album_pid < pid) lo = mid + 1;
        else if (arr[mid].album_pid > pid) hi = mid;
        else return &arr[mid];
    }
    return NULL;
}

static int bsearch_i64(const int64_t *arr, size_t n, int64_t target) {
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (arr[mid] < target) lo = mid + 1;
        else if (arr[mid] > target) hi = mid;
        else return 1;
    }
    return 0;
}

static int cmp_track_by_album_pid(const void *a, const void *b) {
    const TrackRec *ta = (const TrackRec *)a;
    const TrackRec *tb = (const TrackRec *)b;
    if (ta->album_pid < tb->album_pid) return -1;
    if (ta->album_pid > tb->album_pid) return 1;
    return 0;
}

static int cmp_missing_album(const void *a, const void *b) {
    const AmMissingAlbum *aa = (const AmMissingAlbum *)a;
    const AmMissingAlbum *ab = (const AmMissingAlbum *)b;
    if (aa->reason != ab->reason) {
        return (aa->reason < ab->reason) ? -1 : 1; /* CATALOG_REPLACED (1) first */
    }
    if (aa->track_count != ab->track_count) {
        return (ab->track_count < aa->track_count) ? -1 : 1; /* descending track count */
    }
    return strcmp(aa->album, ab->album);
}

static int find_hsma_section(
    const uint8_t *decomp,
    size_t decomp_len,
    const char inner_tag[4],
    const uint8_t **out_inner,
    size_t *out_inner_len
) {
    size_t pos = 0;
    while (pos + 20 <= decomp_len) {
        if (memcmp(decomp + pos, "hsma", 4) != 0) {
            break;
        }
        uint32_t hlen = read_u32_le(decomp + pos + 4);
        uint32_t slen = read_u32_le(decomp + pos + 8);
        uint32_t sec_len = read_u32_le(decomp + pos + 16);
        uint32_t step = (sec_len > 0) ? sec_len : slen;
        if (step < 20 || (size_t)step > decomp_len - pos || hlen > step) {
            return -1;
        }
        if (step - hlen >= 12 && memcmp(decomp + pos + hlen, inner_tag, 4) == 0) {
            *out_inner = decomp + pos + hlen;
            *out_inner_len = (size_t)(step - hlen);
            return 0;
        }
        pos += (size_t)step;
    }
    return -1;
}

void am_musicdb_scan_missing(
    const char *artwork_db_path,
    int timeout_ms,
    AmMissingReport *out
) {
    if (!out) return;
    memset(out, 0, sizeof(*out));

    if (!artwork_db_path || artwork_db_path[0] == '\0') {
        snprintf(out->skip_reason, sizeof(out->skip_reason), "artwork.sqlite path not provided.");
        return;
    }

    char *mdb_path = am_derive_musicdb_path(artwork_db_path);
    if (!mdb_path) {
        snprintf(out->skip_reason, sizeof(out->skip_reason), "Out of memory deriving Library.musicdb path.");
        return;
    }
    snprintf(out->musicdb_path, sizeof(out->musicdb_path), "%s", mdb_path);

    if (!am_file_exists(mdb_path)) {
        snprintf(out->skip_reason, sizeof(out->skip_reason), "Library.musicdb not found next to artwork.sqlite.");
        free(mdb_path);
        return;
    }

    int64_t *mapped_ids = NULL;
    size_t mapped_count = 0;
    char err[256] = {0};
    if (am_db_load_mapped_item_ids(artwork_db_path, timeout_ms, &mapped_ids, &mapped_count, err, sizeof(err)) != 0) {
        snprintf(out->skip_reason, sizeof(out->skip_reason), "Could not read item_to_artwork: %s", err);
        free(mdb_path);
        return;
    }

    uint8_t *file_buf = NULL;
    size_t file_len = 0;
    if (read_entire_file(mdb_path, &file_buf, &file_len, AM_MUSICDB_MAX_FILE) != 0) {
        snprintf(out->skip_reason, sizeof(out->skip_reason), "Could not read Library.musicdb (missing, locked, or too large).");
        free(mapped_ids);
        free(mdb_path);
        return;
    }
    free(mdb_path);

    if (file_len < 96 || memcmp(file_buf, "hfma", 4) != 0) {
        snprintf(out->skip_reason, sizeof(out->skip_reason), "Unrecognized Library.musicdb header format.");
        free(file_buf);
        free(mapped_ids);
        return;
    }

    uint32_t hdr_len = read_u32_le(file_buf + 4);
    uint32_t crypt_len = read_u32_le(file_buf + 84);
    if (hdr_len < 96 || (size_t)hdr_len >= file_len) {
        snprintf(out->skip_reason, sizeof(out->skip_reason), "Invalid Library.musicdb header length.");
        free(file_buf);
        free(mapped_ids);
        return;
    }

    size_t payload_len = file_len - (size_t)hdr_len;
    size_t dec_len = (size_t)crypt_len;
    if (dec_len > payload_len) dec_len = payload_len;
    dec_len &= ~(size_t)15;

    uint8_t *plain = (uint8_t *)malloc(payload_len);
    if (!plain) {
        snprintf(out->skip_reason, sizeof(out->skip_reason), "Out of memory decrypting Library.musicdb.");
        free(file_buf);
        free(mapped_ids);
        return;
    }
    memcpy(plain, file_buf + hdr_len, payload_len);
    free(file_buf);

    static const uint8_t kMusicDbKey[16] = {
        'B', 'H', 'U', 'I', 'L', 'u', 'i', 'l', 'f', 'g', 'h', 'u', 'i', 'l', 'a', '3'
    };
    if (dec_len > 0 && am_aes128_ecb_decrypt(kMusicDbKey, plain, plain, dec_len) != 0) {
        snprintf(out->skip_reason, sizeof(out->skip_reason), "AES-128-ECB decryption failed for Library.musicdb.");
        free(plain);
        free(mapped_ids);
        return;
    }

    uint8_t *decomp = NULL;
    size_t decomp_len = 0;
    if (am_zlib_decompress(plain, payload_len, &decomp, &decomp_len, AM_MUSICDB_MAX_DECOMP, err, sizeof(err)) != 0) {
        snprintf(out->skip_reason, sizeof(out->skip_reason), "Library.musicdb decompression failed: %s", err);
        free(plain);
        free(mapped_ids);
        return;
    }
    free(plain);

    /* Parse optional lama (albums) table for canonical album name/artist. */
    LamaEntry *lamas = NULL;
    size_t lama_count = 0;
    const uint8_t *lama_sec = NULL;
    size_t lama_len = 0;
    if (find_hsma_section(decomp, decomp_len, "lama", &lama_sec, &lama_len) == 0 && lama_len >= 12) {
        uint32_t lhl = read_u32_le(lama_sec + 4);
        uint32_t lcnt = read_u32_le(lama_sec + 8);
        if (lhl <= lama_len && lcnt > 0 && lcnt <= 200000U) {
            lamas = (LamaEntry *)calloc((size_t)lcnt, sizeof(LamaEntry));
            if (lamas) {
                size_t p = (size_t)lhl;
                for (uint32_t i = 0; i < lcnt; i++) {
                    if (p + 16 > lama_len || memcmp(lama_sec + p, "iama", 4) != 0) {
                        break;
                    }
                    uint32_t hl = read_u32_le(lama_sec + p + 4);
                    uint32_t sl = read_u32_le(lama_sec + p + 8);
                    uint32_t bc = read_u32_le(lama_sec + p + 12);
                    if (hl < 0x18 || hl > sl || (size_t)sl > lama_len - p) {
                        break;
                    }
                    LamaEntry *le = &lamas[lama_count];
                    le->album_pid = read_i64_le(lama_sec + p + 0x10);
                    size_t bp = p + (size_t)hl;
                    size_t end_p = p + (size_t)sl;
                    for (uint32_t j = 0; j < bc && bp + 16 <= end_p; j++) {
                        if (memcmp(lama_sec + bp, "boma", 4) != 0) break;
                        uint32_t bhl = read_u32_le(lama_sec + bp + 4);
                        uint32_t bsl = read_u32_le(lama_sec + bp + 8);
                        uint32_t st = read_u32_le(lama_sec + bp + 12);
                        if (bhl > bsl || (size_t)bsl > end_p - bp) break;
                        const uint8_t *raw = lama_sec + bp + bhl;
                        size_t rlen = (size_t)(bsl - bhl);
                        if (st == 300) {
                            decode_boma_utf16_to_utf8(raw, rlen, le->album, sizeof(le->album));
                        } else if (st == 301) {
                            decode_boma_utf16_to_utf8(raw, rlen, le->artist, sizeof(le->artist));
                        }
                        bp += (size_t)bsl;
                    }
                    lama_count++;
                    p = end_p;
                }
                if (lama_count > 1) {
                    qsort(lamas, lama_count, sizeof(LamaEntry), cmp_lama_by_pid);
                }
            }
        }
    }

    /* Parse ltma (tracks) section. */
    const uint8_t *ltma_sec = NULL;
    size_t ltma_len = 0;
    if (find_hsma_section(decomp, decomp_len, "ltma", &ltma_sec, &ltma_len) != 0 || ltma_len < 12) {
        snprintf(out->skip_reason, sizeof(out->skip_reason), "Could not locate track section (ltma) in Library.musicdb.");
        free(lamas);
        free(decomp);
        free(mapped_ids);
        return;
    }

    uint32_t thl = read_u32_le(ltma_sec + 4);
    uint32_t tcnt = read_u32_le(ltma_sec + 8);
    if (thl > ltma_len || tcnt > 500000U) {
        snprintf(out->skip_reason, sizeof(out->skip_reason), "Invalid track section header in Library.musicdb.");
        free(lamas);
        free(decomp);
        free(mapped_ids);
        return;
    }

    TrackRec *tracks = NULL;
    size_t track_count = 0;
    if (tcnt > 0) {
        tracks = (TrackRec *)calloc((size_t)tcnt, sizeof(TrackRec));
        if (!tracks) {
            snprintf(out->skip_reason, sizeof(out->skip_reason), "Out of memory parsing Library.musicdb tracks.");
            free(lamas);
            free(decomp);
            free(mapped_ids);
            return;
        }
    }

    size_t p = (size_t)thl;
    for (uint32_t i = 0; i < tcnt; i++) {
        if (p + 16 > ltma_len || memcmp(ltma_sec + p, "itma", 4) != 0) {
            break;
        }
        uint32_t hl = read_u32_le(ltma_sec + p + 4);
        uint32_t sl = read_u32_le(ltma_sec + p + 8);
        uint32_t bc = read_u32_le(ltma_sec + p + 12);
        if (hl < 0xB4 || hl > sl || (size_t)sl > ltma_len - p) {
            break;
        }

        TrackRec *tr = &tracks[track_count];
        int64_t tid = read_i64_le(ltma_sec + p + 0x10);
        tr->album_pid = read_i64_le(ltma_sec + p + 0xac);
        tr->in_art = bsearch_i64(mapped_ids, mapped_count, tid);

        size_t bp = p + (size_t)hl;
        size_t end_p = p + (size_t)sl;
        for (uint32_t j = 0; j < bc && bp + 16 <= end_p; j++) {
            if (memcmp(ltma_sec + bp, "boma", 4) != 0) break;
            uint32_t bhl = read_u32_le(ltma_sec + bp + 4);
            uint32_t bsl = read_u32_le(ltma_sec + bp + 8);
            uint32_t st = read_u32_le(ltma_sec + bp + 12);
            if (bhl > bsl || (size_t)bsl > end_p - bp) break;
            const uint8_t *raw = ltma_sec + bp + bhl;
            size_t rlen = (size_t)(bsl - bhl);
            if (st == 3) {
                decode_boma_utf16_to_utf8(raw, rlen, tr->album, sizeof(tr->album));
            } else if (st == 4) {
                decode_boma_utf16_to_utf8(raw, rlen, tr->artist, sizeof(tr->artist));
            } else if (st == 1 && rlen >= 0x138) {
                tr->orig_album_id = read_u32_le(raw + 0xa0);
                tr->catalog_track_id = read_u64_le(raw + 0x130);
            } else if (st == 56) {
                if (mem_contains_ascii(raw, rlen, "sagaId=") || mem_contains_ascii(raw, rlen, "adamId=")) {
                    tr->has_redownload = 1;
                }
            }
            bp += (size_t)bsl;
        }

        track_count++;
        p = end_p;
    }

    free(decomp);
    free(mapped_ids);

    out->available = 1;
    out->total_tracks = (int)track_count;

    if (track_count == 0) {
        free(tracks);
        free(lamas);
        return;
    }

    qsort(tracks, track_count, sizeof(TrackRec), cmp_track_by_album_pid);

    size_t cap = 32;
    AmMissingAlbum *missing = (AmMissingAlbum *)malloc(cap * sizeof(AmMissingAlbum));
    if (!missing) {
        free(tracks);
        free(lamas);
        out->available = 0;
        snprintf(out->skip_reason, sizeof(out->skip_reason), "Out of memory collecting missing albums.");
        return;
    }

    size_t idx = 0;
    while (idx < track_count) {
        int64_t apid = tracks[idx].album_pid;
        size_t end_idx = idx + 1;
        while (end_idx < track_count && tracks[end_idx].album_pid == apid) {
            end_idx++;
        }

        int mapped_in_alb = 0;
        int total_in_alb = (int)(end_idx - idx);
        int has_rd = 0;
        uint64_t best_tid = 0;
        uint32_t orig_aid = 0;
        const char *fb_album = "";
        const char *fb_artist = "";

        for (size_t k = idx; k < end_idx; k++) {
            if (tracks[k].in_art) {
                mapped_in_alb++;
                out->mapped_tracks++;
            } else {
                out->unmapped_tracks++;
            }
            if (tracks[k].has_redownload) has_rd = 1;
            if (best_tid == 0 && tracks[k].catalog_track_id > 0) {
                best_tid = tracks[k].catalog_track_id;
            }
            if (orig_aid == 0 && tracks[k].orig_album_id > 0) {
                orig_aid = tracks[k].orig_album_id;
            }
            if (fb_album[0] == '\0' && tracks[k].album[0] != '\0') fb_album = tracks[k].album;
            if (fb_artist[0] == '\0' && tracks[k].artist[0] != '\0') fb_artist = tracks[k].artist;
        }

        out->total_albums++;

        if (mapped_in_alb > 0 && mapped_in_alb < total_in_alb) {
            out->mixed_album_count++;
        } else if (mapped_in_alb == 0 && total_in_alb > 0) {
            const LamaEntry *le = (lama_count > 0) ? find_lama(lamas, lama_count, apid) : NULL;
            const char *alb_name = (le && le->album[0] != '\0') ? le->album : fb_album;
            const char *art_name = (le && le->artist[0] != '\0') ? le->artist : fb_artist;
            if (apid != 0 || alb_name[0] != '\0' || art_name[0] != '\0') {
                if (out->album_count == cap) {
                    size_t new_cap = cap * 2;
                    AmMissingAlbum *tmp = (AmMissingAlbum *)realloc(missing, new_cap * sizeof(AmMissingAlbum));
                    if (tmp) {
                        missing = tmp;
                        cap = new_cap;
                    }
                }
                if (out->album_count < cap) {
                    AmMissingAlbum *ma = &missing[out->album_count++];
                    memset(ma, 0, sizeof(*ma));
                    ma->album_pid = apid;
                    snprintf(ma->album, sizeof(ma->album), "%s", alb_name[0] ? alb_name : "(Unknown Album)");
                    snprintf(ma->artist, sizeof(ma->artist), "%s", art_name[0] ? art_name : "Unknown Artist");
                    ma->track_count = total_in_alb;
                    ma->orig_album_id = orig_aid;
                    ma->catalog_track_id = best_tid;
                    if (has_rd && best_tid > 0) {
                        ma->reason = AM_MISSING_CATALOG_REPLACED;
                        out->catalog_replaced_count++;
                    } else {
                        ma->reason = AM_MISSING_DELISTED;
                        out->delisted_count++;
                    }
                }
            }
        }

        idx = end_idx;
    }

    free(tracks);
    free(lamas);

    if (out->album_count > 1) {
        qsort(missing, out->album_count, sizeof(AmMissingAlbum), cmp_missing_album);
    } else if (out->album_count == 0) {
        free(missing);
        missing = NULL;
    }
    out->albums = missing;
}

void am_missing_report_free(AmMissingReport *report) {
    if (!report) return;
    free(report->albums);
    report->albums = NULL;
    report->album_count = 0;
}

/* ---- Minimal bounds-checked JSON parser for iTunes Lookup API ---- */

static void json_skip_ws(const char *s, size_t len, size_t *pos) {
    while (*pos < len && (s[*pos] == ' ' || s[*pos] == '\t' || s[*pos] == '\r' || s[*pos] == '\n')) {
        (*pos)++;
    }
}

static int json_read_string(const char *s, size_t len, size_t *pos, char *out, size_t out_len) {
    if (*pos >= len || s[*pos] != '"') return -1;
    (*pos)++;
    size_t op = 0;
    while (*pos < len) {
        char c = s[(*pos)++];
        if (c == '"') {
            if (out && out_len > 0) out[op] = '\0';
            return 0;
        }
        if (c == '\\') {
            if (*pos >= len) return -1;
            char esc = s[(*pos)++];
            char decoded = esc;
            switch (esc) {
                case '"':  decoded = '"'; break;
                case '\\': decoded = '\\'; break;
                case '/':  decoded = '/'; break;
                case 'b':  decoded = '\b'; break;
                case 'f':  decoded = '\f'; break;
                case 'n':  decoded = '\n'; break;
                case 'r':  decoded = '\r'; break;
                case 't':  decoded = '\t'; break;
                case 'u':
                    if (len - *pos < 4) return -1;
                    *pos += 4;
                    decoded = '?';
                    break;
                default: decoded = esc; break;
            }
            if (out && out_len > 0 && op + 1 < out_len) out[op++] = decoded;
        } else {
            if (out && out_len > 0 && op + 1 < out_len) out[op++] = c;
        }
    }
    return -1;
}

static int json_skip_value(const char *s, size_t len, size_t *pos) {
    json_skip_ws(s, len, pos);
    if (*pos >= len) return -1;
    char c = s[*pos];
    if (c == '"') {
        return json_read_string(s, len, pos, NULL, 0);
    }
    if (c == '{' || c == '[') {
        char close_ch = (c == '{') ? '}' : ']';
        (*pos)++;
        for (;;) {
            json_skip_ws(s, len, pos);
            if (*pos >= len) return -1;
            if (s[*pos] == close_ch) {
                (*pos)++;
                return 0;
            }
            if (c == '{') {
                if (json_read_string(s, len, pos, NULL, 0) != 0) return -1;
                json_skip_ws(s, len, pos);
                if (*pos >= len || s[*pos] != ':') return -1;
                (*pos)++;
            }
            if (json_skip_value(s, len, pos) != 0) return -1;
            json_skip_ws(s, len, pos);
            if (*pos < len && s[*pos] == ',') {
                (*pos)++;
                continue;
            }
            if (*pos < len && s[*pos] == close_ch) {
                (*pos)++;
                return 0;
            }
            return -1;
        }
    }
    while (*pos < len && s[*pos] != ',' && s[*pos] != '}' && s[*pos] != ']' &&
           s[*pos] != ' ' && s[*pos] != '\t' && s[*pos] != '\r' && s[*pos] != '\n') {
        (*pos)++;
    }
    return 0;
}

static int json_read_u64(const char *s, size_t len, size_t *pos, uint64_t *out_val) {
    json_skip_ws(s, len, pos);
    if (*pos >= len || !isdigit((unsigned char)s[*pos])) {
        return json_skip_value(s, len, pos);
    }
    uint64_t val = 0;
    while (*pos < len && isdigit((unsigned char)s[*pos])) {
        uint64_t digit = (uint64_t)(s[*pos] - '0');
        if (val > (UINT64_MAX - digit) / 10ULL) {
            return -1;
        }
        val = val * 10ULL + digit;
        (*pos)++;
    }
    *out_val = val;
    return 0;
}

static void upgrade_artwork_url_1200(const char *in_url, char *out_url, size_t out_len) {
    const char *suffixes[] = { "/100x100bb.jpg", "/100x100bb.png", "/100x100bb" };
    size_t ulen = strlen(in_url);
    for (size_t i = 0; i < sizeof(suffixes) / sizeof(suffixes[0]); i++) {
        size_t slen = strlen(suffixes[i]);
        if (ulen >= slen && strcmp(in_url + ulen - slen, suffixes[i]) == 0) {
            size_t base_len = ulen - slen;
            if (base_len + sizeof("/1200x1200bb.jpg") <= out_len) {
                memcpy(out_url, in_url, base_len);
                strcpy(out_url + base_len, "/1200x1200bb.jpg");
                return;
            }
        }
    }
    snprintf(out_url, out_len, "%s", in_url);
}

int am_parse_itunes_lookup_json(
    const char *json,
    size_t json_len,
    AmLookupEntry **out_entries,
    size_t *out_count
) {
    if (!json || !out_entries || !out_count) return -1;

    size_t pos = 0;
    json_skip_ws(json, json_len, &pos);
    if (pos >= json_len || json[pos] != '{') return -1;
    pos++;

    while (pos < json_len) {
        json_skip_ws(json, json_len, &pos);
        if (pos >= json_len) return -1;
        if (json[pos] == '}') {
            pos++;
            break;
        }
        char key[64];
        if (json_read_string(json, json_len, &pos, key, sizeof(key)) != 0) return -1;
        json_skip_ws(json, json_len, &pos);
        if (pos >= json_len || json[pos] != ':') return -1;
        pos++;
        json_skip_ws(json, json_len, &pos);

        if (strcmp(key, "results") == 0 && pos < json_len && json[pos] == '[') {
            pos++;
            for (;;) {
                json_skip_ws(json, json_len, &pos);
                if (pos >= json_len) return -1;
                if (json[pos] == ']') {
                    pos++;
                    break;
                }
                if (json[pos] != '{') {
                    if (json_skip_value(json, json_len, &pos) != 0) return -1;
                } else {
                    pos++;
                    uint64_t tid = 0;
                    char art_raw[1024] = {0};
                    for (;;) {
                        json_skip_ws(json, json_len, &pos);
                        if (pos >= json_len) return -1;
                        if (json[pos] == '}') {
                            pos++;
                            break;
                        }
                        char fkey[64];
                        if (json_read_string(json, json_len, &pos, fkey, sizeof(fkey)) != 0) return -1;
                        json_skip_ws(json, json_len, &pos);
                        if (pos >= json_len || json[pos] != ':') return -1;
                        pos++;
                        json_skip_ws(json, json_len, &pos);

                        if (strcmp(fkey, "trackId") == 0) {
                            if (json_read_u64(json, json_len, &pos, &tid) != 0) return -1;
                        } else if (strcmp(fkey, "artworkUrl100") == 0 && pos < json_len && json[pos] == '"') {
                            if (json_read_string(json, json_len, &pos, art_raw, sizeof(art_raw)) != 0) return -1;
                        } else {
                            if (json_skip_value(json, json_len, &pos) != 0) return -1;
                        }
                        json_skip_ws(json, json_len, &pos);
                        if (pos < json_len && json[pos] == ',') {
                            pos++;
                            continue;
                        }
                        if (pos < json_len && json[pos] == '}') {
                            pos++;
                            break;
                        }
                        return -1;
                    }

                    if (tid > 0 && (strncmp(art_raw, "https://", 8) == 0 || strncmp(art_raw, "http://", 7) == 0)) {
                        int exists = 0;
                        for (size_t e = 0; e < *out_count; e++) {
                            if ((*out_entries)[e].track_id == tid) {
                                exists = 1;
                                break;
                            }
                        }
                        if (!exists) {
                            AmLookupEntry *tmp = (AmLookupEntry *)realloc(
                                *out_entries,
                                (*out_count + 1) * sizeof(AmLookupEntry)
                            );
                            if (!tmp) return -1;
                            *out_entries = tmp;
                            AmLookupEntry *dst = &tmp[*out_count];
                            dst->track_id = tid;
                            upgrade_artwork_url_1200(art_raw, dst->artwork_url, sizeof(dst->artwork_url));
                            (*out_count)++;
                        }
                    }
                }
                json_skip_ws(json, json_len, &pos);
                if (pos < json_len && json[pos] == ',') {
                    pos++;
                    continue;
                }
                if (pos < json_len && json[pos] == ']') {
                    pos++;
                    break;
                }
                return -1;
            }
        } else {
            if (json_skip_value(json, json_len, &pos) != 0) return -1;
        }

        json_skip_ws(json, json_len, &pos);
        if (pos < json_len && json[pos] == ',') {
            pos++;
            continue;
        }
        if (pos < json_len && json[pos] == '}') {
            pos++;
            break;
        }
        return -1;
    }
    return 0;
}

static const char *lookup_find_url(const AmLookupEntry *entries, size_t count, uint64_t track_id) {
    for (size_t i = 0; i < count; i++) {
        if (entries[i].track_id == track_id) {
            return entries[i].artwork_url;
        }
    }
    return NULL;
}

static int validate_country_code(const char *s, char out[8]) {
    if (!s || s[0] == '\0') return 0;
    size_t len = strlen(s);
    if (len < 2 || len > 5) return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))) {
            return 0;
        }
        out[i] = (char)tolower(c);
    }
    out[len] = '\0';
    return 1;
}

static int query_lookup_batch(
    void *http_session,
    const uint64_t *ids,
    size_t id_count,
    const char *country,
    AmLookupEntry **out_entries,
    size_t *out_count,
    char *errbuf,
    size_t errbuf_len
) {
    size_t off = 0;
    while (off < id_count) {
        size_t batch = (id_count - off > 100) ? 100 : (id_count - off);
        char url[3200];
        int n = snprintf(url, sizeof(url), "https://itunes.apple.com/lookup?country=%s&id=", country);
        if (n < 0 || (size_t)n >= sizeof(url)) {
            snprintf(errbuf, errbuf_len, "Lookup URL buffer overflow.");
            return -1;
        }
        size_t pos = (size_t)n;
        for (size_t i = 0; i < batch; i++) {
            int w = snprintf(
                url + pos,
                sizeof(url) - pos,
                "%s%llu",
                (i > 0) ? "," : "",
                (unsigned long long)ids[off + i]
            );
            if (w < 0 || (size_t)w >= sizeof(url) - pos) {
                snprintf(errbuf, errbuf_len, "Lookup URL buffer overflow.");
                return -1;
            }
            pos += (size_t)w;
        }

        uint8_t *body = NULL;
        size_t body_len = 0;
        int http_status = 0;
        int rc = am_http_get_url(http_session, url, &body, &body_len, &http_status, AM_JSON_MAX_BYTES, errbuf, errbuf_len);
        if (rc != 0 || http_status < 200 || http_status >= 300 || !body) {
            free(body);
            if (errbuf && errbuf[0] == '\0') {
                snprintf(errbuf, errbuf_len, "iTunes Lookup API failed (HTTP %d).", http_status);
            }
            return -1;
        }

        char *json_z = (char *)malloc(body_len + 1);
        if (!json_z) {
            free(body);
            snprintf(errbuf, errbuf_len, "Out of memory parsing lookup response.");
            return -1;
        }
        memcpy(json_z, body, body_len);
        json_z[body_len] = '\0';
        free(body);

        int prc = am_parse_itunes_lookup_json(json_z, body_len, out_entries, out_count);
        free(json_z);
        if (prc != 0) {
            snprintf(errbuf, errbuf_len, "Failed to parse iTunes Lookup JSON response.");
            return -1;
        }

        off += batch;
    }
    return 0;
}

static void write_export_readme(const AmMissingReport *report, const AmExportReport *exp) {
    wchar_t *wp = am_utf8_to_wide(exp->readme_path);
    if (!wp) return;
    FILE *fp = _wfopen(wp, L"wb");
    free(wp);
    if (!fp) return;

    /* UTF-8 BOM so Windows Notepad renders Chinese cleanly. */
    static const uint8_t kBom[3] = { 0xEF, 0xBB, 0xBF };
    fwrite(kBom, 1, 3, fp);

    fprintf(
        fp,
        "Apple Music 缺失封面导出清单 / Missing Artwork Export\r\n"
        "======================================================\r\n"
        "导出目录 / Folder   : %s\r\n"
        "成功导出 / Exported : %d / %d\r\n"
        "导出失败 / Failed   : %d\r\n"
        "已下架跳过 / Delist : %d\r\n\r\n"
        "为什么本工具无法自动修复这些专辑 / Why artwork.sqlite cannot fix these:\r\n"
        "  [中文] 当版权方重新上架或替换专辑时，Apple 云端资料库会把歌曲重映射到新的目录 ID 以保持可播，\r\n"
        "         但经常丢弃 cloud-artwork-token，导致这些歌曲根本不会出现在 artwork.sqlite 中。\r\n"
        "         由于 Library.musicdb 是 Apple 的加密主资料库，本工具坚持严格只读，绝不修改它。\r\n"
        "  [EN]   When a label replaces/re-releases an album, Apple's Cloud Library remaps the track\r\n"
        "         to a new catalog ID so playback keeps working, but often drops 'cloud-artwork-token'.\r\n"
        "         To protect your encrypted Library.musicdb, this tool stays strictly read-only.\r\n\r\n",
        exp->out_dir,
        exp->exported_ok,
        exp->total_attempted,
        exp->failed_count,
        exp->delisted_skipped
    );

    fprintf(
        fp,
        "恢复封面的两种方式 / Two ways to restore these covers:\r\n"
        "  方案 A（保留播放次数与歌单顺序）/ Option A (Keep play counts & playlist order):\r\n"
        "    在 Apple Music 中右键专辑 -> 属性 -> 插图 -> 添加本目录中对应的 .jpg 文件。\r\n"
        "    Right-click album in Apple Music -> Properties -> Artwork -> Add matching .jpg.\r\n"
        "  方案 B（最快，但会重置该专辑播放次数）/ Option B (Fastest):\r\n"
        "    在资料库中删除该专辑后重新从 Apple Music 添加。\r\n"
        "    Delete the album from your library and re-add it from Apple Music.\r\n\r\n"
        "导出结果 / Exported covers:\r\n"
    );

    for (size_t i = 0; i < exp->item_count; i++) {
        const AmExportItemResult *it = &exp->items[i];
        if (it->ok) {
            const char *leaf = strrchr(it->file_path, '\\');
            leaf = leaf ? leaf + 1 : it->file_path;
            fprintf(fp, "  [OK]   %s - %s -> %s (%dx%d)\r\n", it->artist, it->album, leaf, it->width, it->height);
        } else {
            fprintf(fp, "  [FAIL] %s - %s (trackId=%llu): %s\r\n",
                    it->artist, it->album, (unsigned long long)it->catalog_track_id, it->detail);
        }
    }

    if (exp->delisted_skipped > 0) {
        fprintf(fp, "\r\n已下架或无目录ID专辑 / Delisted or unavailable albums (skipped):\r\n");
        for (size_t i = 0; i < report->album_count; i++) {
            const AmMissingAlbum *ma = &report->albums[i];
            if (ma->reason == AM_MISSING_DELISTED) {
                fprintf(fp, "  - %s - %s (%d 首/track(s))\r\n", ma->artist, ma->album, ma->track_count);
            }
        }
    }

    fclose(fp);
}

int am_export_missing_covers(
    const AmMissingReport *report,
    const char *out_dir,
    const char *country_or_null,
    AmExportReport *out_export,
    char *errbuf,
    size_t errbuf_len
) {
    if (!report || !out_dir || out_dir[0] == '\0' || !out_export) {
        snprintf(errbuf, errbuf_len, "Invalid export arguments.");
        return -1;
    }
    memset(out_export, 0, sizeof(*out_export));
    snprintf(out_export->out_dir, sizeof(out_export->out_dir), "%s", out_dir);
    snprintf(out_export->readme_path, sizeof(out_export->readme_path), "%s\\README_MISSING_COVERS.txt", out_dir);
    out_export->delisted_skipped = report->delisted_count;

    if (report->catalog_replaced_count == 0) {
        return 0;
    }

    char custom_cc[8] = {0};
    if (country_or_null && country_or_null[0] != '\0') {
        if (!validate_country_code(country_or_null, custom_cc)) {
            snprintf(errbuf, errbuf_len, "Invalid storefront country code: %s", country_or_null);
            return -1;
        }
    }

    if (am_ensure_dir(out_dir) != 0) {
        snprintf(errbuf, errbuf_len, "Failed to create export directory: %s", out_dir);
        return -1;
    }

    size_t rec_count = (size_t)report->catalog_replaced_count;
    out_export->items = (AmExportItemResult *)calloc(rec_count, sizeof(AmExportItemResult));
    uint64_t *ids = (uint64_t *)calloc(rec_count, sizeof(uint64_t));
    if (!out_export->items || !ids) {
        free(out_export->items);
        out_export->items = NULL;
        free(ids);
        snprintf(errbuf, errbuf_len, "Out of memory preparing export.");
        return -1;
    }

    size_t idx = 0;
    for (size_t i = 0; i < report->album_count && idx < rec_count; i++) {
        const AmMissingAlbum *ma = &report->albums[i];
        if (ma->reason != AM_MISSING_CATALOG_REPLACED) continue;
        AmExportItemResult *it = &out_export->items[idx];
        snprintf(it->album, sizeof(it->album), "%s", ma->album);
        snprintf(it->artist, sizeof(it->artist), "%s", ma->artist);
        it->catalog_track_id = ma->catalog_track_id;
        ids[idx] = ma->catalog_track_id;
        idx++;
    }
    out_export->item_count = idx;
    out_export->total_attempted = (int)idx;

    void *http = am_http_session_create(6, 15000);
    if (!http) {
        free(ids);
        snprintf(errbuf, errbuf_len, "Failed to initialize WinHTTP session.");
        return -1;
    }

    AmLookupEntry *entries = NULL;
    size_t entry_count = 0;
    char lookup_err[256] = {0};

    if (custom_cc[0] != '\0') {
        if (query_lookup_batch(http, ids, idx, custom_cc, &entries, &entry_count, lookup_err, sizeof(lookup_err)) != 0) {
            snprintf(errbuf, errbuf_len, "%s", lookup_err);
        }
    } else {
        /* Default storefront strategy: query cn first, retry unmatched IDs on us. */
        if (query_lookup_batch(http, ids, idx, "cn", &entries, &entry_count, lookup_err, sizeof(lookup_err)) != 0) {
            snprintf(errbuf, errbuf_len, "%s", lookup_err);
        }
        uint64_t *unmatched = (uint64_t *)malloc(idx * sizeof(uint64_t));
        if (unmatched) {
            size_t u_cnt = 0;
            for (size_t i = 0; i < idx; i++) {
                if (!lookup_find_url(entries, entry_count, ids[i])) {
                    unmatched[u_cnt++] = ids[i];
                }
            }
            if (u_cnt > 0) {
                char us_err[256] = {0};
                if (query_lookup_batch(http, unmatched, u_cnt, "us", &entries, &entry_count, us_err, sizeof(us_err)) != 0 &&
                    errbuf[0] == '\0') {
                    snprintf(errbuf, errbuf_len, "%s", us_err);
                }
            }
            free(unmatched);
        }
    }
    free(ids);

    /* Track filenames chosen during this run to handle duplicate Artist - Album names cleanly. */
    char **used_names = (char **)calloc(idx, sizeof(char *));
    size_t used_count = 0;

    for (size_t i = 0; i < idx; i++) {
        AmExportItemResult *it = &out_export->items[i];
        const char *url = lookup_find_url(entries, entry_count, it->catalog_track_id);
        if (!url) {
            snprintf(
                it->detail,
                sizeof(it->detail),
                "%s",
                lookup_err[0] ? lookup_err : "iTunes 商店未找到该曲目 / Not found on iTunes Storefront"
            );
            out_export->failed_count++;
            continue;
        }

        uint8_t *img = NULL;
        size_t img_len = 0;
        int http_status = 0;
        char dl_err[128] = {0};
        int got_ok = 0;
        for (int attempt = 0; attempt < 3; attempt++) {
            if (attempt > 0) Sleep((DWORD)(400 * attempt));
            int rc = am_http_get_url(http, url, &img, &img_len, &http_status, 25U * 1024U * 1024U, dl_err, sizeof(dl_err));
            if (rc == 0 && http_status >= 200 && http_status < 300 && img && img_len > 0) {
                got_ok = 1;
                break;
            }
            free(img);
            img = NULL;
            if (rc == 0 && http_status > 0 && http_status != 429 && http_status < 500) {
                break;
            }
        }
        if (!got_ok) {
            snprintf(it->detail, sizeof(it->detail), "%s", dl_err[0] ? dl_err : "下载失败 / Download failed");
            out_export->failed_count++;
            continue;
        }

        char img_ext[16] = {0};
        int w = 0, h = 0;
        if (!am_parse_image_info(img, img_len, img_ext, sizeof(img_ext), &w, &h)) {
            free(img);
            snprintf(it->detail, sizeof(it->detail), "图片数据无效 / Invalid image payload");
            out_export->failed_count++;
            continue;
        }

        const char *file_ext = (strcmp(img_ext, "png") == 0) ? "png" : "jpg";
        char safe_artist[120];
        char safe_album[120];
        am_sanitize_filename(it->artist, safe_artist, sizeof(safe_artist));
        am_sanitize_filename(it->album, safe_album, sizeof(safe_album));

        char stem[260];
        snprintf(stem, sizeof(stem), "%s - %s", safe_artist, safe_album);

        char leaf[300];
        int seq = 1;
        for (;;) {
            if (seq == 1) snprintf(leaf, sizeof(leaf), "%s.%s", stem, file_ext);
            else snprintf(leaf, sizeof(leaf), "%s (%d).%s", stem, seq, file_ext);
            int dup = 0;
            if (used_names) {
                for (size_t u = 0; u < used_count; u++) {
                    if (used_names[u] && _stricmp(used_names[u], leaf) == 0) {
                        dup = 1;
                        break;
                    }
                }
            }
            if (!dup) break;
            seq++;
        }

        if (used_names) {
            size_t llen = strlen(leaf);
            used_names[used_count] = (char *)malloc(llen + 1);
            if (used_names[used_count]) {
                memcpy(used_names[used_count], leaf, llen + 1);
                used_count++;
            }
        }

        int pn = snprintf(it->file_path, sizeof(it->file_path), "%s\\%s", out_dir, leaf);
        if (pn < 0 || (size_t)pn >= sizeof(it->file_path) || am_write_file_atomic(it->file_path, img, img_len) != 0) {
            free(img);
            it->file_path[0] = '\0';
            snprintf(it->detail, sizeof(it->detail), "写入磁盘失败 / Failed to write file");
            out_export->failed_count++;
            continue;
        }
        free(img);

        it->ok = 1;
        it->width = w;
        it->height = h;
        snprintf(it->detail, sizeof(it->detail), "Saved");
        out_export->exported_ok++;
    }

    if (used_names) {
        for (size_t u = 0; u < used_count; u++) free(used_names[u]);
        free(used_names);
    }
    free(entries);
    am_http_session_close(http);

    write_export_readme(report, out_export);
    return 0;
}

void am_export_report_free(AmExportReport *report) {
    if (!report) return;
    free(report->items);
    report->items = NULL;
    report->item_count = 0;
}
