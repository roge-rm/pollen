// SPDX-License-Identifier: GPL-3.0-or-later
// qr.c against known values (Reed-Solomon bytes for the "HELLO WORLD" 1-M
// example in Thonky's QR tutorial, format strings from the spec's table),
// then a small reader written apart from the encoder that reads every code
// back: format bits, unmasking, zigzag, blocks, Reed-Solomon syndromes and
// the byte segment.
#include <string.h>
#include "check.h"
#include "qr.h"

// --- A reader, kept apart from qr.c ---

// The data codewords of the last code read, before the segment is decoded.
static uint8_t last_data[100];

static unsigned bits_at(const uint8_t *d, int *pos, int n)
{
    unsigned v = 0;
    for (int i = 0; i < n; i++, (*pos)++) {
        v = v << 1 | ((d[*pos >> 3] >> (7 - (*pos & 7))) & 1);
    }
    return v;
}

static uint8_t gexp[512], glog[256];

static void gf_init(void)
{
    unsigned x = 1;
    for (int i = 0; i < 255; i++) {
        gexp[i] = (uint8_t)x;
        glog[x] = (uint8_t)i;
        x <<= 1;
        if (x & 0x100) {
            x ^= 0x11D;
        }
    }
    for (int i = 255; i < 512; i++) {
        gexp[i] = gexp[i - 255];
    }
}

static uint8_t gmul(uint8_t a, uint8_t b)
{
    return a && b ? gexp[glog[a] + glog[b]] : 0;
}

// True if the block's polynomial is zero at 2^0 .. 2^(ne-1).
static bool syndromes_zero(const uint8_t *cw, int n, int ne)
{
    for (int i = 0; i < ne; i++) {
        uint8_t s = 0;
        for (int k = 0; k < n; k++) {
            s = gmul(s, gexp[i]) ^ cw[k];
        }
        if (s) {
            return false;
        }
    }
    return true;
}

static bool reserved(int size, int x, int y)
{
    if ((x <= 8 && y <= 8) || (x >= size - 8 && y <= 8) || (x <= 8 && y >= size - 8)) {
        return true;                        // finders, separators, format
    }
    if (x == 6 || y == 6) {
        return true;                        // timing
    }
    int a = size - 7;
    if (size > 21 && x >= a - 2 && x <= a + 2 && y >= a - 2 && y <= a + 2) {
        return true;                        // alignment
    }
    return false;
}

static bool masked(int m, int r, int c)
{
    // The spec's i (row) and j (column) form.
    int i = r, j = c;
    switch (m) {
    case 0: return (i + j) % 2 == 0;
    case 1: return i % 2 == 0;
    case 2: return j % 3 == 0;
    case 3: return (i + j) % 3 == 0;
    case 4: return ((i / 2) + (j / 3)) % 2 == 0;
    case 5: return (i * j) % 2 + (i * j) % 3 == 0;
    case 6: return ((i * j) % 2 + (i * j) % 3) % 2 == 0;
    default: return ((i * j) % 3 + (i + j) % 2) % 2 == 0;
    }
}

// Reads q back into out; returns the length or -1.
static int read_back(const qr_code *q, uint8_t *out, int *ecc_out, int *mask_out)
{
    int n = q->size, ver = (n - 17) / 4;
    // Format copy 1: (8,0..5), (8,7), (8,8), (7,8), (5..0,8); bit 0 first.
    unsigned f1 = 0, f2 = 0;
    for (int i = 0; i <= 5; i++) {
        f1 |= (unsigned)qr_dark(q, 8, i) << i;
    }
    f1 |= (unsigned)qr_dark(q, 8, 7) << 6;
    f1 |= (unsigned)qr_dark(q, 8, 8) << 7;
    f1 |= (unsigned)qr_dark(q, 7, 8) << 8;
    for (int i = 9; i < 15; i++) {
        f1 |= (unsigned)qr_dark(q, 14 - i, 8) << i;
    }
    for (int i = 0; i < 8; i++) {
        f2 |= (unsigned)qr_dark(q, n - 1 - i, 8) << i;
    }
    for (int i = 8; i < 15; i++) {
        f2 |= (unsigned)qr_dark(q, 8, n - 15 + i) << i;
    }
    if (f1 != f2 || !qr_dark(q, 8, n - 8)) {
        return -1;
    }
    unsigned fmt = f1 ^ 0x5412;
    // BCH(15,5): the whole word divides by the generator.
    unsigned rem = fmt;
    for (int i = 14; i >= 10; i--) {
        if (rem & (1u << i)) {
            rem ^= 0x537u << (i - 10);
        }
    }
    if (rem) {
        return -1;
    }
    int level = (int)(fmt >> 13);           // 01 L, 00 M
    int m = (int)(fmt >> 10) & 7;
    if (level > 1) {
        return -1;
    }
    *ecc_out = level == 1 ? QR_ECC_L : QR_ECC_M;
    *mask_out = m;

    // Zigzag, two columns at a time from the right, column 6 skipped.
    uint8_t cw[100];
    memset(cw, 0, sizeof(cw));
    int bit = 0;
    for (int c = n - 1; c > 0; c -= 2) {
        if (c == 6) {
            c--;
        }
        bool up = ((n - 1 - c) / 2) % 2 == 0;
        if (c < 6) {
            up = ((n - 2 - c) / 2) % 2 == 0;
        }
        for (int k = 0; k < n; k++) {
            int r = up ? n - 1 - k : k;
            for (int d = 0; d < 2; d++) {
                int x = c - d;
                if (reserved(n, x, r) || bit >= 800) {
                    continue;
                }
                bool dark = qr_dark(q, x, r) ^ masked(m, r, x);
                if (dark) {
                    cw[bit >> 3] |= (uint8_t)(0x80 >> (bit & 7));
                }
                bit++;
            }
        }
    }
    static const int total[5] = { 0, 26, 44, 70, 100 };
    static const int ne_tab[2][5] = { { 0, 10, 16, 26, 18 }, { 0, 7, 10, 15, 20 } };
    static const int nb_tab[2][5] = { { 0, 1, 1, 1, 2 }, { 0, 1, 1, 1, 1 } };
    int ne = ne_tab[level][ver], nb = nb_tab[level][ver];
    int nd = total[ver] - ne * nb, bl = nd / nb;
    if (bit / 8 < total[ver]) {
        return -1;
    }
    // De-interleave and check each block.
    uint8_t blocks[2][100], data[100];
    for (int i = 0; i < nd; i++) {
        blocks[i % nb][i / nb] = cw[i];
    }
    for (int i = 0; i < ne * nb; i++) {
        blocks[i % nb][bl + i / nb] = cw[nd + i];
    }
    for (int b = 0; b < nb; b++) {
        if (!syndromes_zero(blocks[b], bl + ne, ne)) {
            return -1;
        }
        memcpy(data + b * bl, blocks[b], (size_t)bl);
    }
    memcpy(last_data, data, (size_t)nd);
    // One segment, byte or alphanumeric.
    int pos = 0;
    int mode = (int)bits_at(data, &pos, 4);
    if (mode == 4) {
        int len = (int)bits_at(data, &pos, 8);
        for (int i = 0; i < len; i++) {
            out[i] = (uint8_t)bits_at(data, &pos, 8);
        }
        return len;
    }
    if (mode == 2) {
        static const char set[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ $%*+-./:";
        int len = (int)bits_at(data, &pos, 9);
        for (int i = 0; i + 1 < len; i += 2) {
            unsigned v = bits_at(data, &pos, 11);
            if (v >= 45 * 45) {
                return -1;
            }
            out[i] = (uint8_t)set[v / 45];
            out[i + 1] = (uint8_t)set[v % 45];
        }
        if (len & 1) {
            unsigned v = bits_at(data, &pos, 6);
            if (v >= 45) {
                return -1;
            }
            out[len - 1] = (uint8_t)set[v];
        }
        return len;
    }
    return -1;
}

// --- Tests ---

static void check_round_trip(const char *s, qr_ecc ecc, int mask, int want_version)
{
    qr_code q;
    size_t len = strlen(s);
    CHECK(qr_encode(&q, (const uint8_t *)s, len, ecc, mask));
    CHECK_EQ(q.version, want_version);
    CHECK_EQ(q.size, 17 + 4 * want_version);
    uint8_t out[100];
    int e = -1, m = -1;
    int n = read_back(&q, out, &e, &m);
    CHECK_EQ(n, (int)len);
    CHECK(n == (int)len && memcmp(out, s, len) == 0);
    CHECK_EQ(e, ecc);
    CHECK_EQ(m, q.mask);
    if (mask >= 0) {
        CHECK_EQ(q.mask, mask);
    }
}

static void check_finder(const qr_code *q, int x0, int y0)
{
    for (int y = 0; y < 7; y++) {
        for (int x = 0; x < 7; x++) {
            bool ring = x == 0 || y == 0 || x == 6 || y == 6;
            bool core = x >= 2 && x <= 4 && y >= 2 && y <= 4;
            CHECK_EQ(qr_dark(q, x0 + x, y0 + y), ring || core);
        }
    }
}

void test_qr(void)
{
    gf_init();

    // Thonky's 1-M "HELLO WORLD" data codewords and their 10 check bytes.
    static const uint8_t hello[16] = { 32, 91, 11, 120, 209, 114, 220, 77, 67, 64, 236, 17,
                                       236, 17, 236, 17 };
    static const uint8_t hello_ecc[10] = { 196, 35, 39, 119, 235, 215, 231, 226, 93, 23 };
    uint8_t ecc[30];
    qr_rs(hello, 16, 10, ecc);
    CHECK(memcmp(ecc, hello_ecc, 10) == 0);

    // Format strings from the spec's table.
    CHECK_EQ(qr_format_bits(QR_ECC_M, 0), 0x5412);   // 101010000010010
    CHECK_EQ(qr_format_bits(QR_ECC_L, 0), 0x77C4);   // 111011111000100
    CHECK_EQ(qr_format_bits(QR_ECC_L, 4), 0x662F);   // 110011000101111
    CHECK_EQ(qr_format_bits(QR_ECC_M, 5), 0x40CE);   // 100000011001110

    // Capacity: version 4 holds 78 bytes at L and 62 at M.
    uint8_t big[80];
    memset(big, 'x', sizeof(big));
    qr_code q;
    CHECK(qr_encode(&q, big, 78, QR_ECC_L, -1));
    CHECK(!qr_encode(&q, big, 79, QR_ECC_L, -1));
    CHECK(qr_encode(&q, big, 62, QR_ECC_M, -1));
    CHECK(!qr_encode(&q, big, 63, QR_ECC_M, -1));
    CHECK(!qr_encode(&q, big, 1, QR_ECC_M, 8));

    // Alphanumeric mode: Thonky's "HELLO WORLD" at 1-M gives exactly its
    // data codewords.
    check_round_trip("HELLO WORLD", QR_ECC_M, -1, 1);
    CHECK(memcmp(last_data, hello, 16) == 0);
    // The home screen's URL fits version 1 at L, up to 25 characters.
    check_round_trip("HTTP://192.168.100.200/", QR_ECC_L, -1, 1);
    check_round_trip("HTTP://192.168.1.5/", QR_ECC_L, 3, 1);
    check_round_trip("ABCDEFGHIJKLMNOPQRSTUVWXY", QR_ECC_L, -1, 1);
    check_round_trip("ABCDEFGHIJKLMNOPQRSTUVWXYZ", QR_ECC_L, -1, 2);
    // Capacity alphanumeric: 114 at 4-L, 90 at 4-M; odd lengths end in 6 bits.
    char al[116];
    memset(al, 'Z', sizeof(al));
    CHECK(qr_encode(&q, (const uint8_t *)al, 114, QR_ECC_L, -1));
    CHECK(!qr_encode(&q, (const uint8_t *)al, 115, QR_ECC_L, -1));
    CHECK(qr_encode(&q, (const uint8_t *)al, 90, QR_ECC_M, -1));
    CHECK(!qr_encode(&q, (const uint8_t *)al, 91, QR_ECC_M, -1));
    al[89] = 0;
    check_round_trip(al, QR_ECC_M, -1, 4);
    // Lower case or a NUL keeps byte mode.
    check_round_trip("HTTP://pollen.local/", QR_ECC_L, -1, 2);

    // The URL the preview shows: 17 bytes is all version 1 holds at L.
    check_round_trip("http://10.0.0.156", QR_ECC_L, -1, 1);
    check_round_trip("http://10.0.0.156", QR_ECC_M, -1, 2);
    check_round_trip("", QR_ECC_M, -1, 1);
    for (int m = 0; m < 8; m++) {
        check_round_trip("WIFI:S:Cedar Lane;T:WPA;P:hunter22;;", QR_ECC_M, m, 3);
        check_round_trip("http://pollen.local/files", QR_ECC_L, m, 2);
    }
    // Version 4 at M has two blocks.
    char s62[63];
    for (int i = 0; i < 62; i++) {
        s62[i] = (char)('a' + i % 26);
    }
    s62[62] = 0;
    check_round_trip(s62, QR_ECC_M, -1, 4);
    check_round_trip(s62, QR_ECC_L, -1, 4);

    // Fixed patterns: finders, timing, alignment, dark module.
    qr_encode(&q, (const uint8_t *)"http://10.0.0.156", 17, QR_ECC_M, -1);
    check_finder(&q, 0, 0);
    check_finder(&q, q.size - 7, 0);
    check_finder(&q, 0, q.size - 7);
    for (int i = 8; i < q.size - 8; i++) {
        CHECK_EQ(qr_dark(&q, i, 6), i % 2 == 0);
        CHECK_EQ(qr_dark(&q, 6, i), i % 2 == 0);
    }
    int a = q.size - 7;
    CHECK(qr_dark(&q, a, a) && !qr_dark(&q, a + 1, a) && qr_dark(&q, a + 2, a + 2));
    CHECK(qr_dark(&q, 8, q.size - 8));
    // Separators are light.
    for (int i = 0; i < 8; i++) {
        CHECK(!qr_dark(&q, 7, i) && !qr_dark(&q, i, 7));
    }
}
