// SPDX-License-Identifier: GPL-3.0-or-later
// See palmdoc.h. Compressed records hold, byte by byte:
//   0x00, 0x09-0x7f  that byte
//   0x01-0x08        that many bytes as they are follow
//   0x80-0xbf        with the next byte, a copy: 11 bits of distance back
//                    (1 to 2047) and 3 bits of length less 3 (3 to 10)
//   0xc0-0xff        a space, then the byte with its top bit flipped
// Each record is compressed alone, so copies stay inside it.
#include "palmdoc.h"
#include <stdbool.h>
#include <string.h>

#define DIST_MAX 2047
#define LEN_MAX 10
#define CHAIN_MAX 64            // positions tried for each match

static unsigned hash3(const uint8_t *p)
{
    return (((unsigned)p[0] << 6) ^ ((unsigned)p[1] << 3) ^ p[2]) & 1023u;
}

// Bytes a decoder would take as a code, so they go in a counted run.
static int needs_run(uint8_t c)
{
    return (c >= 1 && c <= 8) || c >= 0x80;
}

// The longest earlier match for in + i (3 or more bytes to count), and
// its distance back.
static size_t find(const uint8_t *in, size_t n, size_t i, const pd_work *w, size_t *dist)
{
    size_t best = 0;
    if (i + 3 > n) {
        return 0;
    }
    size_t max = n - i < LEN_MAX ? n - i : LEN_MAX;
    int j = w->head[hash3(in + i)];
    for (int tries = 0; j >= 0 && i - (size_t)j <= DIST_MAX && tries < CHAIN_MAX; tries++) {
        size_t l = 0;
        // A copy may run into the bytes it makes: decoders copy a byte at a time.
        while (l < max && in[(size_t)j + l] == in[i + l]) {
            l++;
        }
        if (l > best) {
            best = l;
            *dist = i - (size_t)j;
            if (l == max) {
                break;
            }
        }
        j = w->prev[j];
    }
    return best;
}

static void insert(const uint8_t *in, size_t n, size_t i, pd_work *w)
{
    if (i + 3 <= n) {
        unsigned h = hash3(in + i);
        w->prev[i] = w->head[h];
        w->head[h] = (int16_t)i;
    }
}

static bool space_pair(const uint8_t *in, size_t n, size_t i)
{
    return in[i] == ' ' && i + 1 < n && in[i + 1] >= 0x40 && in[i + 1] <= 0x7f;
}

size_t pd_compress(const uint8_t *in, size_t n, uint8_t *out, pd_work *w)
{
    if (n > PD_RECORD) {
        n = PD_RECORD;
    }
    memset(w->head, 0xff, sizeof(w->head));
    size_t o = 0, i = 0;
    while (i < n) {
        size_t dist = 0, best = find(in, n, i, w, &dist), step;
        if (best >= 3) {
            unsigned x = 0x8000u | ((unsigned)dist << 3) | (unsigned)(best - 3);
            out[o++] = (uint8_t)(x >> 8);
            out[o++] = (uint8_t)x;
            step = best;
        } else if (space_pair(in, n, i)) {
            out[o++] = in[i + 1] ^ 0x80;
            step = 2;
        } else if (needs_run(in[i])) {
            // A run takes the bytes after it too, up to 8, unless a copy or
            // a space pair starts there: at most one byte in 8 more.
            insert(in, n, i, w);
            size_t k = 1;
            while (k < 8 && i + k < n) {
                size_t p = i + k, d;
                if (!needs_run(in[p]) && (space_pair(in, n, p) || find(in, n, p, w, &d) >= 3)) {
                    break;
                }
                insert(in, n, p, w);
                k++;
            }
            out[o++] = (uint8_t)k;
            memcpy(out + o, in + i, k);
            o += k;
            i += k;
            continue;
        } else {
            out[o++] = in[i];
            step = 1;
        }
        for (size_t s = 0; s < step; s++) {
            insert(in, n, i + s, w);
        }
        i += step;
    }
    return o;
}

static void be16(uint8_t *p, unsigned v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

uint32_t pd_time(int year, int month, int day, int hour, int min, int sec)
{
    static const int before[12] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    if (year < 1904 || month < 1 || month > 12) {
        return 0;
    }
    uint32_t days = 0;
    for (int y = 1904; y < year; y++) {
        days += (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0)) ? 366 : 365;
    }
    bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    days += (uint32_t)(before[month - 1] + (month > 2 && leap) + day - 1);
    return days * 86400u + (uint32_t)(hour * 3600 + min * 60 + sec);
}

#define HEAD 78
#define ENTRY 8
#define REC0 16
#define MARK_REC 20
#define WORST (PD_RECORD + PD_RECORD / 8 + 8)     // see pd_compress

size_t pd_max_size(size_t len, int nmarks)
{
    size_t nt = (len + PD_RECORD - 1) / PD_RECORD;
    size_t nrec = 1 + nt + (size_t)nmarks;
    return HEAD + nrec * ENTRY + 2 + REC0 + nt * WORST + (size_t)nmarks * MARK_REC;
}

size_t pd_build(const char *name, const uint8_t *text, size_t len, const pd_mark *marks, int nmarks,
                uint32_t palm_time, pd_work *w, uint8_t *out, size_t size)
{
    size_t nt = (len + PD_RECORD - 1) / PD_RECORD;
    size_t nrec = 1 + nt + (size_t)nmarks;
    if (nrec > 0xffff || nt > 0xffff || size < HEAD + nrec * ENTRY + 2 + REC0) {
        return 0;
    }
    memset(out, 0, HEAD + nrec * ENTRY + 2);
    size_t nl = strlen(name);
    memcpy(out, name, nl > PD_NAME_MAX ? PD_NAME_MAX : nl);
    be16(out + 32, 0x0008);         // backup bit
    be16(out + 34, 0);              // version
    be32(out + 36, palm_time);      // created
    be32(out + 40, palm_time);      // modified
    memcpy(out + 60, "TEXtREAd", 8);
    be16(out + 76, (unsigned)nrec);
    size_t o = HEAD + nrec * ENTRY + 2;
    uint8_t *list = out + HEAD;
    for (size_t r = 0; r < nrec; r++) {
        if (r == 0) {
            if (o + REC0 > size) {
                return 0;
            }
            uint8_t *h = out + o;
            be16(h, 2);             // compressed
            be16(h + 2, 0);
            be32(h + 4, (uint32_t)len);
            be16(h + 8, (unsigned)nt);
            be16(h + 10, PD_RECORD);
            be32(h + 12, 0);        // where the reader starts
            be32(list, (uint32_t)o);
            o += REC0;
        } else if (r <= nt) {
            if (o + WORST > size) {
                return 0;
            }
            size_t at = (r - 1) * PD_RECORD, n = len - at < PD_RECORD ? len - at : PD_RECORD;
            be32(list, (uint32_t)o);
            o += pd_compress(text + at, n, out + o, w);
        } else {
            if (o + MARK_REC > size) {
                return 0;
            }
            const pd_mark *m = &marks[r - 1 - nt];
            memset(out + o, 0, MARK_REC);
            size_t ml = strnlen(m->name, PD_MARK_NAME - 1);
            memcpy(out + o, m->name, ml);
            be32(out + o + PD_MARK_NAME, m->off);
            be32(list, (uint32_t)o);
            o += MARK_REC;
        }
        // Attributes 0, unique ID from 1.
        be32(list + 4, (uint32_t)(r + 1) & 0xffffffu);
        list += ENTRY;
    }
    return o;
}
