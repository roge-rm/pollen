// SPDX-License-Identifier: GPL-3.0-or-later
// The web proxy's charset decoding and Windows-1252 mapping.
#include <string.h>
#include "check.h"
#include "charset.h"

// Decodes s with kind; code points into out, returns how many.
static int decode(cs_kind kind, const char *s, uint32_t *out)
{
    cs_dec d;
    cs_dec_init(&d, kind);
    int n = 0;
    for (; *s; s++) {
        n += cs_dec_byte(&d, (uint8_t)*s, out + n);
    }
    n += cs_dec_flush(&d, out + n);
    return n;
}

static void test_names(void)
{
    CHECK_EQ(cs_from_name("UTF-8", 5), CS_UTF8);
    CHECK_EQ(cs_from_name(" utf8 ", 6), CS_UTF8);
    CHECK_EQ(cs_from_name("\"iso-8859-1\"", 12), CS_1252);
    CHECK_EQ(cs_from_name("Windows-1252", 12), CS_1252);
    CHECK_EQ(cs_from_name("us-ascii", 8), CS_1252);
    CHECK_EQ(cs_from_name("shift_jis", 9), CS_AUTO);
    CHECK_EQ(cs_from_name("", 0), CS_AUTO);
}

static void test_decode(void)
{
    uint32_t cp[32];
    // e acute, euro, an emoji.
    int n = decode(CS_UTF8, "a\xc3\xa9\xe2\x82\xac\xf0\x9f\x98\x80", cp);
    CHECK_EQ(n, 4);
    CHECK_EQ(cp[0], 'a');
    CHECK_EQ(cp[1], 0xe9);
    CHECK_EQ(cp[2], 0x20ac);
    CHECK_EQ(cp[3], 0x1f600);
    // Not UTF-8: Latin-1 e acute then a quote from Windows-1252.
    n = decode(CS_AUTO, "caf\xe9 \x93x\x94", cp);
    CHECK_EQ(n, 8);
    CHECK_EQ(cp[3], 0xe9);
    CHECK_EQ(cp[4], ' ');
    CHECK_EQ(cp[5], 0x201c);
    CHECK_EQ(cp[7], 0x201d);
    // A lead byte then ASCII: the lead is Windows-1252 and the ASCII stays.
    n = decode(CS_AUTO, "\xc3" "A", cp);
    CHECK_EQ(n, 2);
    CHECK_EQ(cp[0], 0xc3);
    CHECK_EQ(cp[1], 'A');
    // Overlong and surrogate forms aren't UTF-8.
    n = decode(CS_UTF8, "\xe0\x80\xaf", cp);
    CHECK_EQ(n, 3);
    CHECK_EQ(cp[0], 0xe0);
    n = decode(CS_UTF8, "\xed\xa0\x80", cp);
    CHECK_EQ(n, 3);
    // Cut at the end.
    n = decode(CS_UTF8, "x\xe2\x82", cp);
    CHECK_EQ(n, 3);
    CHECK_EQ(cp[1], 0xe2);
    CHECK_EQ(cp[2], cs_1252_to_cp(0x82));
    // Windows-1252 as declared: bytes as they are, 0x80-0x9f mapped.
    n = decode(CS_1252, "\xc3\xa9\x80", cp);
    CHECK_EQ(n, 3);
    CHECK_EQ(cp[0], 0xc3);
    CHECK_EQ(cp[2], 0x20ac);
    // Split across calls.
    cs_dec d;
    cs_dec_init(&d, CS_UTF8);
    CHECK_EQ(cs_dec_byte(&d, 0xe2, cp), 0);
    CHECK_EQ(cs_dec_byte(&d, 0x80, cp), 0);
    CHECK_EQ(cs_dec_byte(&d, 0x94, cp), 1);
    CHECK_EQ(cp[0], 0x2014);
}

static void test_to1252(void)
{
    char b[3];
    CHECK_EQ(cs_to_1252('A', b), 1);
    CHECK_EQ(b[0], 'A');
    CHECK_EQ(cs_to_1252(0xe9, b), 1);
    CHECK_EQ((uint8_t)b[0], 0xe9);
    CHECK_EQ(cs_to_1252(0x2019, b), 1);
    CHECK_EQ((uint8_t)b[0], 0x92);
    CHECK_EQ(cs_to_1252(0x2014, b), 1);
    CHECK_EQ((uint8_t)b[0], 0x97);
    CHECK_EQ(cs_to_1252(0x2026, b), 1);
    CHECK_EQ((uint8_t)b[0], 0x85);
    CHECK_EQ(cs_to_1252(0x20ac, b), 1);
    CHECK_EQ((uint8_t)b[0], 0x80);
    CHECK_EQ(cs_to_1252(0x2011, b), 1);
    CHECK_EQ(b[0], '-');
    CHECK_EQ(cs_to_1252(0x0142, b), 1);     // l with stroke
    CHECK_EQ(b[0], 'l');
    CHECK_EQ(cs_to_1252(0x0151, b), 1);     // o with double acute
    CHECK_EQ(b[0], 'o');
    CHECK_EQ(cs_to_1252(0x0153, b), 1);     // oe, in Windows-1252
    CHECK_EQ((uint8_t)b[0], 0x9c);
    CHECK_EQ(cs_to_1252(0x2192, b), 2);
    CHECK(!memcmp(b, "->", 2));
    CHECK_EQ(cs_to_1252(0x200b, b), 0);
    CHECK_EQ(cs_to_1252(0xad, b), 0);
    CHECK_EQ(cs_to_1252(0x301, b), 0);
    CHECK_EQ(cs_to_1252(0x3b1, b), 1);      // alpha
    CHECK_EQ(b[0], '?');
    CHECK_EQ(cs_to_1252(0x1f600, b), 1);
    CHECK_EQ(b[0], '?');
    CHECK_EQ(cs_to_1252(0xff21, b), 1);     // full-width A
    CHECK_EQ(b[0], 'A');
    CHECK_EQ(cs_to_1252(0x2009, b), 1);
    CHECK_EQ(b[0], ' ');

    char u[4];
    CHECK_EQ(cs_utf8(0xe9, u), 2);
    CHECK(!memcmp(u, "\xc3\xa9", 2));
    CHECK_EQ(cs_utf8(0x20ac, u), 3);
    CHECK(!memcmp(u, "\xe2\x82\xac", 3));
    CHECK_EQ(cs_utf8(0x1f600, u), 4);
    CHECK_EQ(cs_1252_to_cp(0x81), 0x81);
    CHECK_EQ(cs_1252_to_cp(0x9f), 0x178);
}

void test_charset(void)
{
    test_names();
    test_decode();
    test_to1252();
}
