#include "inflate.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* RFC 1950 / RFC 1951 bounds-checked pure C11 inflater (puff-style canonical Huffman). */

#define MAXBITS 15
#define MAXLCODES 286
#define MAXDCODES 30
#define MAXCODES (MAXLCODES + MAXDCODES)
#define FIXLCODES 288

typedef struct InflateState {
    const uint8_t *in;
    size_t in_len;
    size_t in_pos;

    uint32_t bitbuf;
    int bitcnt;

    uint8_t *out;
    size_t out_len;
    size_t out_cap;
    size_t max_out;
} InflateState;

typedef struct HuffTable {
    int16_t count[MAXBITS + 1];
    int16_t symbol[MAXLCODES];
} HuffTable;

static int set_err(char *errbuf, size_t errbuf_len, const char *msg) {
    if (errbuf && errbuf_len > 0) {
        snprintf(errbuf, errbuf_len, "%s", msg);
    }
    return -1;
}

static int out_reserve(InflateState *s, size_t need) {
    if (need > s->max_out || s->out_len > s->max_out - need) {
        return -1;
    }
    size_t target = s->out_len + need;
    if (target <= s->out_cap) {
        return 0;
    }
    size_t new_cap = (s->out_cap == 0) ? 65536 : s->out_cap;
    while (new_cap < target) {
        if (new_cap >= s->max_out / 2) {
            new_cap = s->max_out;
            break;
        }
        new_cap *= 2;
    }
    if (new_cap < target) {
        return -1;
    }
    uint8_t *next = (uint8_t *)realloc(s->out, new_cap);
    if (!next) {
        return -1;
    }
    s->out = next;
    s->out_cap = new_cap;
    return 0;
}

static int bits(InflateState *s, int need, uint32_t *out_val) {
    uint32_t val = s->bitbuf;
    while (s->bitcnt < need) {
        if (s->in_pos >= s->in_len) {
            return -1;
        }
        val |= ((uint32_t)s->in[s->in_pos++]) << s->bitcnt;
        s->bitcnt += 8;
    }
    s->bitbuf = (need == 32) ? 0U : (val >> need);
    s->bitcnt -= need;
    *out_val = (need == 32) ? val : (val & ((1U << need) - 1U));
    return 0;
}

static int construct_huff(HuffTable *h, const int16_t *length, int n) {
    int left = 1;
    for (int len = 0; len <= MAXBITS; len++) {
        h->count[len] = 0;
    }
    for (int sym = 0; sym < n; sym++) {
        if (length[sym] < 0 || length[sym] > MAXBITS) {
            return -1;
        }
        h->count[length[sym]]++;
    }
    if (h->count[0] == n) {
        return 0; /* Complete zero-code table (allowed for unused distance table). */
    }
    for (int len = 1; len <= MAXBITS; len++) {
        left <<= 1;
        left -= h->count[len];
        if (left < 0) {
            return -1; /* Over-subscribed. */
        }
    }

    int16_t offs[MAXBITS + 1];
    offs[1] = 0;
    for (int len = 1; len < MAXBITS; len++) {
        offs[len + 1] = (int16_t)(offs[len] + h->count[len]);
    }
    for (int sym = 0; sym < n; sym++) {
        if (length[sym] != 0) {
            h->symbol[offs[length[sym]]++] = (int16_t)sym;
        }
    }
    return left; /* 0 = complete, >0 = incomplete. */
}

static int decode_sym(InflateState *s, const HuffTable *h, int *out_sym) {
    int code = 0;
    int first = 0;
    int index = 0;
    uint32_t bitbuf = s->bitbuf;
    int left = s->bitcnt;
    int len = 1;
    int next_count = h->count[1];

    for (;;) {
        while (left-- > 0) {
            code |= (int)(bitbuf & 1U);
            bitbuf >>= 1;
            int count = next_count;
            if (code - count < first) {
                s->bitbuf = bitbuf;
                s->bitcnt = left;
                *out_sym = h->symbol[index + (code - first)];
                return 0;
            }
            index += count;
            first += count;
            first <<= 1;
            code <<= 1;
            len++;
            if (len > MAXBITS) {
                return -1;
            }
            next_count = h->count[len];
        }
        if (s->in_pos >= s->in_len) {
            return -1;
        }
        bitbuf = (uint32_t)s->in[s->in_pos++];
        left = 8;
        /* Consume bits from newly loaded byte. */
        while (left > 0) {
            left--;
            code |= (int)(bitbuf & 1U);
            bitbuf >>= 1;
            int count = next_count;
            if (code - count < first) {
                s->bitbuf = bitbuf;
                s->bitcnt = left;
                *out_sym = h->symbol[index + (code - first)];
                return 0;
            }
            index += count;
            first += count;
            first <<= 1;
            code <<= 1;
            len++;
            if (len > MAXBITS) {
                return -1;
            }
            next_count = h->count[len];
        }
    }
}

static int inflate_stored(InflateState *s, char *errbuf, size_t errbuf_len) {
    s->bitbuf = 0;
    s->bitcnt = 0;
    if (s->in_len - s->in_pos < 4) {
        return set_err(errbuf, errbuf_len, "Truncated stored deflate block header.");
    }
    uint32_t len = (uint32_t)s->in[s->in_pos] | ((uint32_t)s->in[s->in_pos + 1] << 8);
    uint32_t nlen = (uint32_t)s->in[s->in_pos + 2] | ((uint32_t)s->in[s->in_pos + 3] << 8);
    s->in_pos += 4;
    if ((len & 0xFFFFU) != ((~nlen) & 0xFFFFU)) {
        return set_err(errbuf, errbuf_len, "Invalid stored deflate block length complement.");
    }
    if (s->in_len - s->in_pos < len) {
        return set_err(errbuf, errbuf_len, "Truncated stored deflate block payload.");
    }
    if (out_reserve(s, (size_t)len) != 0) {
        return set_err(errbuf, errbuf_len, "Decompressed size exceeds limit or out of memory.");
    }
    if (len > 0) {
        memcpy(s->out + s->out_len, s->in + s->in_pos, (size_t)len);
        s->in_pos += (size_t)len;
        s->out_len += (size_t)len;
    }
    return 0;
}

static int inflate_codes(
    InflateState *s,
    const HuffTable *lencode,
    const HuffTable *distcode,
    char *errbuf,
    size_t errbuf_len
) {
    static const uint16_t kLens[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static const uint8_t kLext[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static const uint16_t kDists[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
        8193, 12289, 16385, 24577
    };
    static const uint8_t kDext[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };

    for (;;) {
        int sym = 0;
        if (decode_sym(s, lencode, &sym) != 0) {
            return set_err(errbuf, errbuf_len, "Invalid literal/length Huffman symbol.");
        }
        if (sym < 256) {
            if (out_reserve(s, 1) != 0) {
                return set_err(errbuf, errbuf_len, "Decompressed size exceeds limit or out of memory.");
            }
            s->out[s->out_len++] = (uint8_t)sym;
        } else if (sym == 256) {
            return 0;
        } else {
            sym -= 257;
            if (sym < 0 || sym >= 29) {
                return set_err(errbuf, errbuf_len, "Invalid deflate length code.");
            }
            uint32_t extra = 0;
            if (kLext[sym] > 0 && bits(s, kLext[sym], &extra) != 0) {
                return set_err(errbuf, errbuf_len, "Truncated deflate length extra bits.");
            }
            size_t copy_len = (size_t)kLens[sym] + (size_t)extra;

            int dsym = 0;
            if (decode_sym(s, distcode, &dsym) != 0 || dsym < 0 || dsym >= 30) {
                return set_err(errbuf, errbuf_len, "Invalid deflate distance code.");
            }
            uint32_t dextra = 0;
            if (kDext[dsym] > 0 && bits(s, kDext[dsym], &dextra) != 0) {
                return set_err(errbuf, errbuf_len, "Truncated deflate distance extra bits.");
            }
            size_t dist = (size_t)kDists[dsym] + (size_t)dextra;
            if (dist == 0 || dist > s->out_len) {
                return set_err(errbuf, errbuf_len, "Deflate back-reference exceeds output start.");
            }
            if (out_reserve(s, copy_len) != 0) {
                return set_err(errbuf, errbuf_len, "Decompressed size exceeds limit or out of memory.");
            }
            for (size_t i = 0; i < copy_len; i++) {
                s->out[s->out_len] = s->out[s->out_len - dist];
                s->out_len++;
            }
        }
    }
}

static int inflate_fixed(InflateState *s, char *errbuf, size_t errbuf_len) {
    static int g_init = 0;
    static HuffTable g_lencode;
    static HuffTable g_distcode;
    if (!g_init) {
        int16_t lengths[FIXLCODES];
        int sym = 0;
        for (; sym < 144; sym++) lengths[sym] = 8;
        for (; sym < 256; sym++) lengths[sym] = 9;
        for (; sym < 280; sym++) lengths[sym] = 7;
        for (; sym < FIXLCODES; sym++) lengths[sym] = 8;
        if (construct_huff(&g_lencode, lengths, FIXLCODES) < 0) {
            return set_err(errbuf, errbuf_len, "Internal fixed literal Huffman table error.");
        }
        for (sym = 0; sym < MAXDCODES; sym++) lengths[sym] = 5;
        if (construct_huff(&g_distcode, lengths, MAXDCODES) < 0) {
            return set_err(errbuf, errbuf_len, "Internal fixed distance Huffman table error.");
        }
        g_init = 1;
    }
    return inflate_codes(s, &g_lencode, &g_distcode, errbuf, errbuf_len);
}

static int inflate_dynamic(InflateState *s, char *errbuf, size_t errbuf_len) {
    static const uint8_t kOrder[19] = {
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
    };
    uint32_t v_nlen = 0, v_ndist = 0, v_ncode = 0;
    if (bits(s, 5, &v_nlen) != 0 || bits(s, 5, &v_ndist) != 0 || bits(s, 4, &v_ncode) != 0) {
        return set_err(errbuf, errbuf_len, "Truncated dynamic Huffman header.");
    }
    int nlen = (int)v_nlen + 257;
    int ndist = (int)v_ndist + 1;
    int ncode = (int)v_ncode + 4;
    if (nlen > MAXLCODES || ndist > MAXDCODES) {
        return set_err(errbuf, errbuf_len, "Dynamic Huffman code counts out of range.");
    }

    int16_t lengths[MAXCODES];
    memset(lengths, 0, sizeof(lengths));
    for (int i = 0; i < ncode; i++) {
        uint32_t cl = 0;
        if (bits(s, 3, &cl) != 0) {
            return set_err(errbuf, errbuf_len, "Truncated code-length alphabet.");
        }
        lengths[kOrder[i]] = (int16_t)cl;
    }

    HuffTable lencode;
    if (construct_huff(&lencode, lengths, 19) != 0) {
        return set_err(errbuf, errbuf_len, "Invalid code-length Huffman table.");
    }

    int idx = 0;
    int total = nlen + ndist;
    while (idx < total) {
        int sym = 0;
        if (decode_sym(s, &lencode, &sym) != 0) {
            return set_err(errbuf, errbuf_len, "Failed decoding dynamic code lengths.");
        }
        if (sym < 16) {
            lengths[idx++] = (int16_t)sym;
        } else {
            int16_t val = 0;
            int rep = 0;
            uint32_t extra = 0;
            if (sym == 16) {
                if (idx == 0 || bits(s, 2, &extra) != 0) {
                    return set_err(errbuf, errbuf_len, "Invalid repeat-previous length code.");
                }
                val = lengths[idx - 1];
                rep = 3 + (int)extra;
            } else if (sym == 17) {
                if (bits(s, 3, &extra) != 0) {
                    return set_err(errbuf, errbuf_len, "Invalid repeat-zero (17) length code.");
                }
                rep = 3 + (int)extra;
            } else if (sym == 18) {
                if (bits(s, 7, &extra) != 0) {
                    return set_err(errbuf, errbuf_len, "Invalid repeat-zero (18) length code.");
                }
                rep = 11 + (int)extra;
            } else {
                return set_err(errbuf, errbuf_len, "Unexpected code-length symbol.");
            }
            if (idx + rep > total) {
                return set_err(errbuf, errbuf_len, "Dynamic code lengths overflow table.");
            }
            while (rep-- > 0) {
                lengths[idx++] = val;
            }
        }
    }

    if (lengths[256] == 0) {
        return set_err(errbuf, errbuf_len, "Missing end-of-block symbol in dynamic Huffman table.");
    }

    HuffTable litlen_tab;
    int err = construct_huff(&litlen_tab, lengths, nlen);
    if (err < 0 || (err > 0 && nlen - litlen_tab.count[0] != 1)) {
        return set_err(errbuf, errbuf_len, "Invalid literal/length Huffman table.");
    }
    HuffTable dist_tab;
    err = construct_huff(&dist_tab, lengths + nlen, ndist);
    if (err < 0 || (err > 0 && ndist - dist_tab.count[0] != 1)) {
        return set_err(errbuf, errbuf_len, "Invalid distance Huffman table.");
    }

    return inflate_codes(s, &litlen_tab, &dist_tab, errbuf, errbuf_len);
}

static uint32_t compute_adler32(const uint8_t *data, size_t len) {
    uint32_t s1 = 1;
    uint32_t s2 = 0;
    const uint32_t mod = 65521U;
    size_t i = 0;
    while (i < len) {
        size_t chunk = (len - i > 5552) ? 5552 : (len - i);
        for (size_t j = 0; j < chunk; j++) {
            s1 += data[i + j];
            s2 += s1;
        }
        s1 %= mod;
        s2 %= mod;
        i += chunk;
    }
    return (s2 << 16) | s1;
}

int am_zlib_decompress(
    const uint8_t *src,
    size_t src_len,
    uint8_t **out_buf,
    size_t *out_len,
    size_t max_out_len,
    char *errbuf,
    size_t errbuf_len
) {
    if (!src || !out_buf || !out_len || max_out_len == 0) {
        return set_err(errbuf, errbuf_len, "Invalid arguments to zlib decompressor.");
    }
    *out_buf = NULL;
    *out_len = 0;

    if (src_len < 6) {
        return set_err(errbuf, errbuf_len, "Zlib stream too short.");
    }
    uint8_t cmf = src[0];
    uint8_t flg = src[1];
    if ((cmf & 0x0FU) != 8U || (cmf >> 4) > 7U) {
        return set_err(errbuf, errbuf_len, "Unsupported zlib compression method/window.");
    }
    if ((((uint32_t)cmf << 8) | (uint32_t)flg) % 31U != 0U) {
        return set_err(errbuf, errbuf_len, "Invalid zlib header checksum.");
    }
    if ((flg & 0x20U) != 0U) {
        return set_err(errbuf, errbuf_len, "Preset zlib dictionaries are unsupported.");
    }

    size_t init_cap = src_len * 4;
    if (init_cap < 65536) init_cap = 65536;
    if (init_cap > max_out_len) init_cap = max_out_len;

    InflateState st;
    memset(&st, 0, sizeof(st));
    st.in = src + 2;
    st.in_len = src_len - 2;
    st.max_out = max_out_len;
    st.out = (uint8_t *)malloc(init_cap);
    if (!st.out) {
        return set_err(errbuf, errbuf_len, "Out of memory allocating inflate buffer.");
    }
    st.out_cap = init_cap;

    int rc = 0;
    uint32_t last = 0;
    do {
        uint32_t btype = 0;
        if (bits(&st, 1, &last) != 0 || bits(&st, 2, &btype) != 0) {
            rc = set_err(errbuf, errbuf_len, "Truncated deflate block header.");
            break;
        }
        if (btype == 0U) {
            rc = inflate_stored(&st, errbuf, errbuf_len);
        } else if (btype == 1U) {
            rc = inflate_fixed(&st, errbuf, errbuf_len);
        } else if (btype == 2U) {
            rc = inflate_dynamic(&st, errbuf, errbuf_len);
        } else {
            rc = set_err(errbuf, errbuf_len, "Invalid deflate block type (3).");
        }
    } while (rc == 0 && !last);

    if (rc != 0) {
        free(st.out);
        return -1;
    }

    /* Rewind any full unread bytes sitting inside bitbuf before checking Adler-32. */
    size_t unread_bytes = (size_t)(st.bitcnt / 8);
    if (unread_bytes > st.in_pos) {
        free(st.out);
        return set_err(errbuf, errbuf_len, "Internal bit buffer alignment error.");
    }
    size_t trailer_pos = st.in_pos - unread_bytes;
    if (st.in_len - trailer_pos < 4) {
        free(st.out);
        return set_err(errbuf, errbuf_len, "Missing trailing Adler-32 checksum in zlib stream.");
    }

    uint32_t expected_adler =
        ((uint32_t)st.in[trailer_pos] << 24) |
        ((uint32_t)st.in[trailer_pos + 1] << 16) |
        ((uint32_t)st.in[trailer_pos + 2] << 8) |
        ((uint32_t)st.in[trailer_pos + 3]);
    uint32_t actual_adler = compute_adler32(st.out, st.out_len);
    if (actual_adler != expected_adler) {
        free(st.out);
        return set_err(errbuf, errbuf_len, "Zlib Adler-32 checksum mismatch.");
    }

    *out_buf = st.out;
    *out_len = st.out_len;
    return 0;
}
