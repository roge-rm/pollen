// SPDX-License-Identifier: GPL-3.0-or-later
// See charset.h.
#include "charset.h"
#include <ctype.h>
#include <string.h>

cs_kind cs_from_name(const char *name, size_t len)
{
    char n[24];
    size_t k = 0;
    for (size_t i = 0; i < len && k < sizeof(n) - 1; i++) {
        char c = name[i];
        if (c == ' ' || c == '\t' || c == '"' || c == '\'') {
            continue;
        }
        n[k++] = (char)tolower((unsigned char)c);
    }
    n[k] = 0;
    if (!strcmp(n, "utf-8") || !strcmp(n, "utf8")) {
        return CS_UTF8;
    }
    static const char *const w1252[] = {
        "windows-1252", "cp1252", "x-cp1252", "iso-8859-1", "iso8859-1", "latin1", "latin-1", "l1",
        "iso_8859-1", "us-ascii", "ascii", "iso-8859-15", "latin-9", "iso_8859-15",
    };
    for (size_t i = 0; i < sizeof(w1252) / sizeof(w1252[0]); i++) {
        if (!strcmp(n, w1252[i])) {
            return CS_1252;
        }
    }
    return CS_AUTO;
}

// 0x80 to 0x9f in Windows-1252; 0 where it has nothing (then the C1 code).
static const uint16_t w1252_hi[32] = {
    0x20ac, 0, 0x201a, 0x0192, 0x201e, 0x2026, 0x2020, 0x2021,
    0x02c6, 0x2030, 0x0160, 0x2039, 0x0152, 0, 0x017d, 0,
    0, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
    0x02dc, 0x2122, 0x0161, 0x203a, 0x0153, 0, 0x017e, 0x0178,
};

uint32_t cs_1252_to_cp(uint8_t b)
{
    if (b >= 0x80 && b < 0xa0 && w1252_hi[b - 0x80]) {
        return w1252_hi[b - 0x80];
    }
    return b;
}

void cs_dec_init(cs_dec *d, cs_kind kind)
{
    memset(d, 0, sizeof(*d));
    d->kind = kind;
}

int cs_dec_flush(cs_dec *d, uint32_t out[4])
{
    int n = 0;
    for (int i = 0; i < d->have; i++) {
        out[n++] = cs_1252_to_cp(d->buf[i]);
    }
    d->have = d->need = 0;
    return n;
}

// Second bytes allowed after a lead, so overlong forms and surrogates fail.
static int second_ok(uint8_t lead, uint8_t b)
{
    switch (lead) {
    case 0xe0:
        return b >= 0xa0 && b <= 0xbf;
    case 0xed:
        return b >= 0x80 && b <= 0x9f;
    case 0xf0:
        return b >= 0x90 && b <= 0xbf;
    case 0xf4:
        return b >= 0x80 && b <= 0x8f;
    default:
        return b >= 0x80 && b <= 0xbf;
    }
}

int cs_dec_byte(cs_dec *d, uint8_t b, uint32_t out[4])
{
    if (d->kind == CS_1252) {
        out[0] = cs_1252_to_cp(b);
        return 1;
    }
    int n = 0;
    if (d->have) {
        int ok = d->have == 1 ? second_ok(d->buf[0], b) : (b >= 0x80 && b <= 0xbf);
        if (ok) {
            d->buf[d->have++] = b;
            if (d->have < d->need + 1) {
                return 0;
            }
            uint32_t cp;
            if (d->need == 1) {
                cp = ((uint32_t)(d->buf[0] & 0x1f) << 6) | (d->buf[1] & 0x3f);
            } else if (d->need == 2) {
                cp = ((uint32_t)(d->buf[0] & 0x0f) << 12) | ((uint32_t)(d->buf[1] & 0x3f) << 6) | (d->buf[2] & 0x3f);
            } else {
                cp = ((uint32_t)(d->buf[0] & 0x07) << 18) | ((uint32_t)(d->buf[1] & 0x3f) << 12) |
                     ((uint32_t)(d->buf[2] & 0x3f) << 6) | (d->buf[3] & 0x3f);
            }
            d->have = d->need = 0;
            out[0] = cp;
            return 1;
        }
        // Not UTF-8 after all: the bytes so far are Windows-1252, and b
        // starts afresh.
        n = cs_dec_flush(d, out);
    }
    if (b < 0x80) {
        out[n++] = b;
    } else if (b >= 0xc2 && b <= 0xdf) {
        d->buf[0] = b;
        d->have = 1;
        d->need = 1;
    } else if (b >= 0xe0 && b <= 0xef) {
        d->buf[0] = b;
        d->have = 1;
        d->need = 2;
    } else if (b >= 0xf0 && b <= 0xf4) {
        d->buf[0] = b;
        d->have = 1;
        d->need = 3;
    } else {
        out[n++] = cs_1252_to_cp(b);
    }
    return n;
}

size_t cs_utf8(uint32_t cp, char out[4])
{
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xc0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3f));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xe0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
        out[2] = (char)(0x80 | (cp & 0x3f));
        return 3;
    }
    if (cp > 0x10ffff) {
        out[0] = '?';
        return 1;
    }
    out[0] = (char)(0xf0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3f));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3f));
    out[3] = (char)(0x80 | (cp & 0x3f));
    return 4;
}

// U+0100 to U+017F without their accents; '?' for the ligatures, and the
// ones Windows-1252 has are caught before this.
static const char latin_ext_a[] =
    "AaAaAaCcCcCcCcDd" "DdEeEeEeEeEeGgGg" "GgGgHhHhIiIiIiIi" "Ii??JjKkkLlLlLlL"
    "lLlNnNnNnnNnOoOo" "OoOoRrRrRrSsSsSs" "SsTtTtTtUuUuUuUu" "UuUuWwYyYZzZzZzs";

// Characters outside Latin-1 that have a near match.
static const struct {
    uint16_t cp;
    char s[4];
} near[] = {
    {0x2010, "-"}, {0x2011, "-"}, {0x2012, "\x96"}, {0x2013, "\x96"}, {0x2014, "\x97"}, {0x2015, "\x97"},
    {0x2018, "\x91"}, {0x2019, "\x92"}, {0x201a, "\x82"}, {0x201b, "\x91"}, {0x201c, "\x93"},
    {0x201d, "\x94"}, {0x201e, "\x84"}, {0x201f, "\x93"}, {0x2020, "\x86"}, {0x2021, "\x87"},
    {0x2022, "\x95"}, {0x2024, "."}, {0x2026, "\x85"}, {0x2027, "\xb7"}, {0x2030, "\x89"},
    {0x2032, "'"}, {0x2033, "\""}, {0x2039, "\x8b"}, {0x203a, "\x9b"}, {0x2043, "-"}, {0x2044, "/"},
    {0x20ac, "\x80"}, {0x2122, "\x99"}, {0x2116, "No"}, {0x0192, "\x83"}, {0x02c6, "\x88"},
    {0x02dc, "\x98"}, {0x02bc, "'"}, {0x02c7, "^"}, {0x02d8, "^"}, {0x02d9, "'"}, {0x02da, "\xb0"},
    {0x02db, ","}, {0x02dd, "\""}, {0x0152, "\x8c"}, {0x0153, "\x9c"}, {0x0160, "\x8a"},
    {0x0161, "\x9a"}, {0x0178, "\x9f"}, {0x017d, "\x8e"}, {0x017e, "\x9e"}, {0x0132, "IJ"},
    {0x0133, "ij"}, {0x2190, "<-"}, {0x2192, "->"}, {0x2194, "<->"}, {0x21d0, "<="}, {0x21d2, "=>"},
    {0x2212, "-"}, {0x2215, "/"}, {0x2217, "*"}, {0x2219, "\xb7"}, {0x221e, "oo"}, {0x2248, "~"},
    {0x2260, "!="}, {0x2264, "<="}, {0x2265, ">="}, {0x22c5, "\xb7"}, {0x2500, "-"}, {0x2502, "|"},
    {0x25aa, "\x95"}, {0x25cf, "\x95"}, {0x25e6, "o"}, {0x2605, "*"}, {0x2606, "*"}, {0x2713, "v"},
    {0x2714, "v"}, {0x2715, "x"}, {0x2716, "x"}, {0x2717, "x"}, {0x2718, "x"},
    {0x00ad, ""}, {0xfeff, ""}, {0x200b, ""}, {0x200c, ""}, {0x200d, ""}, {0x200e, ""}, {0x200f, ""},
    {0x2060, ""}, {0x2061, ""}, {0x2062, ""}, {0x2063, ""}, {0x2028, " "}, {0x2029, " "},
    {0x202f, " "}, {0x205f, " "}, {0x3000, " "}, {0x2045, "["}, {0x2046, "]"}, {0x2e3a, "\x97"},
};

size_t cs_to_1252(uint32_t cp, char out[3])
{
    if (cp < 0x80 || (cp >= 0xa0 && cp <= 0xff && cp != 0xad)) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0xa0) {
        // C1 controls: a page that meant Windows-1252 but said Latin-1.
        uint32_t w = cs_1252_to_cp((uint8_t)cp);
        if (w != cp) {
            out[0] = (char)cp;
            return 1;
        }
        return 0;
    }
    for (size_t i = 0; i < sizeof(near) / sizeof(near[0]); i++) {
        if (near[i].cp == cp) {
            size_t n = strlen(near[i].s);
            memcpy(out, near[i].s, n);
            return n;
        }
    }
    if (cp >= 0x100 && cp <= 0x17f) {
        out[0] = latin_ext_a[cp - 0x100];
        return 1;
    }
    // Combining accents, variation selectors and emoji modifiers show
    // nothing on their own.
    if ((cp >= 0x300 && cp <= 0x36f) || (cp >= 0xfe00 && cp <= 0xfe0f) || (cp >= 0x1f3fb && cp <= 0x1f3ff) ||
        (cp >= 0xe0000 && cp <= 0xe007f)) {
        return 0;
    }
    if (cp >= 0x2000 && cp <= 0x200a) {
        out[0] = ' ';
        return 1;
    }
    // Full-width ASCII.
    if (cp >= 0xff01 && cp <= 0xff5e) {
        out[0] = (char)(cp - 0xfee0);
        return 1;
    }
    out[0] = '?';
    return 1;
}
