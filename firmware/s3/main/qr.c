// SPDX-License-Identifier: GPL-3.0-or-later
// See qr.h. Follows ISO/IEC 18004: byte mode segment, Reed-Solomon over
// GF(256) with polynomial 0x11D, function patterns, zigzag placement,
// the eight masks scored with the four penalty rules.
#include "qr.h"
#include <stdlib.h>
#include <string.h>

// Per version 1 to 4: total codewords, then check bytes per block and
// blocks for L and M.
static const uint8_t total_codewords[5] = { 0, 26, 44, 70, 100 };
static const uint8_t ecc_per_block[2][5] = {
    { 0, 7, 10, 15, 20 },       // L
    { 0, 10, 16, 26, 18 },      // M
};
static const uint8_t num_blocks[2][5] = {
    { 0, 1, 1, 1, 1 },
    { 0, 1, 1, 1, 2 },
};

static int data_codewords(int ver, qr_ecc ecc)
{
    return total_codewords[ver] - ecc_per_block[ecc][ver] * num_blocks[ecc][ver];
}

// --- Reed-Solomon ---

static uint8_t gf_mul(uint8_t a, uint8_t b)
{
    unsigned r = 0;
    for (int i = 7; i >= 0; i--) {
        r = (r << 1) ^ ((r >> 7) * 0x11D);
        r ^= ((b >> i) & 1) * a;
    }
    return (uint8_t)r;
}

void qr_rs(const uint8_t *data, int len, int n, uint8_t *out)
{
    // Generator with roots 2^0 .. 2^(n-1), highest term dropped.
    uint8_t gen[30];
    memset(gen, 0, sizeof(gen));
    gen[n - 1] = 1;
    uint8_t root = 1;
    for (int i = 0; i < n; i++) {
        for (int j = 0; j < n; j++) {
            gen[j] = gf_mul(gen[j], root);
            if (j + 1 < n) {
                gen[j] ^= gen[j + 1];
            }
        }
        root = gf_mul(root, 2);
    }
    memset(out, 0, (size_t)n);
    for (int i = 0; i < len; i++) {
        uint8_t f = data[i] ^ out[0];
        memmove(out, out + 1, (size_t)n - 1);
        out[n - 1] = 0;
        for (int j = 0; j < n; j++) {
            out[j] ^= gf_mul(gen[j], f);
        }
    }
}

// --- Modules ---

static void set_mod(qr_code *q, int x, int y, bool dark)
{
    uint8_t bit = (uint8_t)(0x80 >> (x & 7));
    if (dark) {
        q->dark[y][x >> 3] |= bit;
    } else {
        q->dark[y][x >> 3] &= (uint8_t)~bit;
    }
}

bool qr_dark(const qr_code *q, int x, int y)
{
    if (x < 0 || y < 0 || x >= q->size || y >= q->size) {
        return false;
    }
    return (q->dark[y][x >> 3] >> (7 - (x & 7))) & 1;
}

// Function modules (not data) are marked in fn, same layout as dark.
typedef uint8_t fn_map[QR_SIZE_MAX][QR_ROW_BYTES];

static void set_fn(qr_code *q, fn_map fn, int x, int y, bool dark)
{
    if (x < 0 || y < 0 || x >= q->size || y >= q->size) {
        return;
    }
    set_mod(q, x, y, dark);
    fn[y][x >> 3] |= (uint8_t)(0x80 >> (x & 7));
}

static bool is_fn(const fn_map fn, int x, int y)
{
    return (fn[y][x >> 3] >> (7 - (x & 7))) & 1;
}

static void finder(qr_code *q, fn_map fn, int cx, int cy)
{
    // 7x7 rings plus the light separator round them.
    for (int dy = -4; dy <= 4; dy++) {
        for (int dx = -4; dx <= 4; dx++) {
            int d = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
            set_fn(q, fn, cx + dx, cy + dy, d != 2 && d != 4);
        }
    }
}

static void alignment(qr_code *q, fn_map fn, int cx, int cy)
{
    for (int dy = -2; dy <= 2; dy++) {
        for (int dx = -2; dx <= 2; dx++) {
            int d = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
            set_fn(q, fn, cx + dx, cy + dy, d != 1);
        }
    }
}

uint16_t qr_format_bits(qr_ecc ecc, int mask)
{
    // Format's ECC bits: L 01, M 00.
    unsigned data = (unsigned)((ecc == QR_ECC_L ? 1 : 0) << 3 | mask);
    unsigned rem = data;
    for (int i = 0; i < 10; i++) {
        rem = (rem << 1) ^ ((rem >> 9) * 0x537);
    }
    return (uint16_t)(((data << 10) | (rem & 0x3FF)) ^ 0x5412);
}

static void format(qr_code *q, fn_map fn)
{
    unsigned bits = qr_format_bits(q->ecc, q->mask);
    int n = q->size;
    for (int i = 0; i <= 5; i++) {
        set_fn(q, fn, 8, i, (bits >> i) & 1);
    }
    set_fn(q, fn, 8, 7, (bits >> 6) & 1);
    set_fn(q, fn, 8, 8, (bits >> 7) & 1);
    set_fn(q, fn, 7, 8, (bits >> 8) & 1);
    for (int i = 9; i < 15; i++) {
        set_fn(q, fn, 14 - i, 8, (bits >> i) & 1);
    }
    for (int i = 0; i < 8; i++) {
        set_fn(q, fn, n - 1 - i, 8, (bits >> i) & 1);
    }
    for (int i = 8; i < 15; i++) {
        set_fn(q, fn, 8, n - 15 + i, (bits >> i) & 1);
    }
    set_fn(q, fn, 8, n - 8, true);      // the dark module
}

static void function_patterns(qr_code *q, fn_map fn)
{
    int n = q->size;
    for (int i = 0; i < n; i++) {
        set_fn(q, fn, 6, i, i % 2 == 0);
        set_fn(q, fn, i, 6, i % 2 == 0);
    }
    finder(q, fn, 3, 3);
    finder(q, fn, n - 4, 3);
    finder(q, fn, 3, n - 4);
    if (q->version >= 2) {
        alignment(q, fn, n - 7, n - 7);   // the only one up to version 6
    }
    format(q, fn);                        // reserves the format areas
}

static bool mask_bit(int mask, int x, int y)
{
    switch (mask) {
    case 0: return (x + y) % 2 == 0;
    case 1: return y % 2 == 0;
    case 2: return x % 3 == 0;
    case 3: return (x + y) % 3 == 0;
    case 4: return (x / 3 + y / 2) % 2 == 0;
    case 5: return x * y % 2 + x * y % 3 == 0;
    case 6: return (x * y % 2 + x * y % 3) % 2 == 0;
    default: return ((x + y) % 2 + x * y % 3) % 2 == 0;
    }
}

static void apply_mask(qr_code *q, const fn_map fn, int mask)
{
    for (int y = 0; y < q->size; y++) {
        for (int x = 0; x < q->size; x++) {
            if (!is_fn(fn, x, y) && mask_bit(mask, x, y)) {
                set_mod(q, x, y, !qr_dark(q, x, y));
            }
        }
    }
}

// The four penalty rules: runs of five or more, 2x2 blocks, finder-like
// 1:1:3:1:1 runs with four light modules on a side, and dark balance.
static long penalty(const qr_code *q)
{
    int n = q->size;
    long score = 0;
    for (int pass = 0; pass < 2; pass++) {
        for (int a = 0; a < n; a++) {
            int run = 0;
            bool prev = false;
            for (int b = 0; b < n; b++) {
                bool d = pass ? qr_dark(q, a, b) : qr_dark(q, b, a);
                if (b > 0 && d == prev) {
                    run++;
                } else {
                    if (run >= 5) {
                        score += 3 + run - 5;
                    }
                    run = 1;
                    prev = d;
                }
            }
            if (run >= 5) {
                score += 3 + run - 5;
            }
            // 1011101 with 0000 before or after; outside the code is light.
            for (int b = -4; b < n; b++) {
                static const bool core[7] = { 1, 0, 1, 1, 1, 0, 1 };
                bool match = true;
                for (int k = 0; k < 7 && match; k++) {
                    int p = b + k;
                    bool d = pass ? qr_dark(q, a, p) : qr_dark(q, p, a);
                    match = d == core[k];
                }
                if (!match) {
                    continue;
                }
                bool before = true, after = true;
                for (int k = 1; k <= 4; k++) {
                    int p = b - k, r = b + 6 + k;
                    before = before && !(pass ? qr_dark(q, a, p) : qr_dark(q, p, a));
                    after = after && !(pass ? qr_dark(q, a, r) : qr_dark(q, r, a));
                }
                score += (before ? 40 : 0) + (after ? 40 : 0);
            }
        }
    }
    int dark = 0;
    for (int y = 0; y < n; y++) {
        for (int x = 0; x < n; x++) {
            bool d = qr_dark(q, x, y);
            dark += d;
            if (x + 1 < n && y + 1 < n && d == qr_dark(q, x + 1, y) &&
                d == qr_dark(q, x, y + 1) && d == qr_dark(q, x + 1, y + 1)) {
                score += 3;
            }
        }
    }
    int total = n * n;
    int k = (abs(dark * 20 - total * 10) + total - 1) / total - 1;
    score += k * 10;
    return score;
}

// A character's value in alphanumeric mode, -1 if it has none.
static int alnum_value(uint8_t c)
{
    static const char set[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ $%*+-./:";
    if (c == 0) {
        return -1;
    }
    const char *p = strchr(set, c);
    return p ? (int)(p - set) : -1;
}

bool qr_encode(qr_code *q, const uint8_t *data, size_t len, qr_ecc ecc, int mask)
{
    // Alphanumeric mode when every byte is in its set: 11 bits a pair.
    bool alnum = true;
    for (size_t i = 0; i < len && alnum; i++) {
        alnum = alnum_value(data[i]) >= 0;
    }
    long bits = alnum ? 4 + 9 + 11 * (long)(len / 2) + 6 * (long)(len % 2) : 4 + 8 + 8 * (long)len;
    int ver = 0;
    for (int v = 1; v <= QR_VERSION_MAX; v++) {
        if (bits <= data_codewords(v, ecc) * 8) {
            ver = v;
            break;
        }
    }
    if (!ver || mask < -1 || mask > 7) {
        return false;
    }
    memset(q, 0, sizeof(*q));
    q->version = (uint8_t)ver;
    q->size = (uint8_t)(17 + 4 * ver);
    q->ecc = ecc;

    // Bit stream: mode 0100, an 8-bit count and the bytes (or mode 0010, a
    // 9-bit count and the pairs), a terminator of up to four zeros, then
    // 0xEC 0x11 padding.
    int ndata = data_codewords(ver, ecc);
    uint8_t cw[100];
    memset(cw, 0, sizeof(cw));
    int bit = 0;
#define PUT(v, nbits) do { \
        for (int i_ = (nbits) - 1; i_ >= 0; i_--, bit++) { \
            if (((v) >> i_) & 1) { cw[bit >> 3] |= (uint8_t)(0x80 >> (bit & 7)); } \
        } \
    } while (0)
    if (alnum) {
        PUT(2u, 4);
        PUT((unsigned)len, 9);
        size_t i = 0;
        for (; i + 1 < len; i += 2) {
            PUT((unsigned)(alnum_value(data[i]) * 45 + alnum_value(data[i + 1])), 11);
        }
        if (i < len) {
            PUT((unsigned)alnum_value(data[i]), 6);
        }
    } else {
        PUT(4u, 4);
        PUT((unsigned)len, 8);
        for (size_t i = 0; i < len; i++) {
            PUT((unsigned)data[i], 8);
        }
    }
#undef PUT
    bit += 4;                               // terminator (zeros), may be cut
    int used = (bit + 7) / 8;
    if (used > ndata) {
        used = ndata;
    }
    for (int i = used, p = 0; i < ndata; i++, p ^= 1) {
        cw[i] = p ? 0x11 : 0xEC;
    }

    // Blocks, then data and check bytes interleaved a byte from each block
    // in turn. Versions 1 to 4 at L and M have blocks of equal size.
    int nb = num_blocks[ecc][ver], ne = ecc_per_block[ecc][ver];
    int blen = ndata / nb;
    uint8_t ecc_bytes[2][30];
    for (int b = 0; b < nb; b++) {
        qr_rs(cw + b * blen, blen, ne, ecc_bytes[b]);
    }
    uint8_t all[100];
    int k = 0;
    for (int i = 0; i < blen; i++) {
        for (int b = 0; b < nb; b++) {
            all[k++] = cw[b * blen + i];
        }
    }
    for (int i = 0; i < ne; i++) {
        for (int b = 0; b < nb; b++) {
            all[k++] = ecc_bytes[b][i];
        }
    }

    fn_map fn;
    memset(fn, 0, sizeof(fn));
    function_patterns(q, fn);

    // Zigzag up and down column pairs from the right, skipping column 6.
    int n = q->size, i = 0, nbits = k * 8;
    for (int right = n - 1; right >= 1; right -= 2) {
        if (right == 6) {
            right = 5;
        }
        for (int vert = 0; vert < n; vert++) {
            for (int j = 0; j < 2; j++) {
                int x = right - j;
                bool up = ((right + 1) & 2) == 0;
                int y = up ? n - 1 - vert : vert;
                if (!is_fn(fn, x, y) && i < nbits) {
                    set_mod(q, x, y, (all[i >> 3] >> (7 - (i & 7))) & 1);
                    i++;
                }
            }
        }
    }

    if (mask < 0) {
        long best = -1;
        for (int m = 0; m < 8; m++) {
            q->mask = (uint8_t)m;
            apply_mask(q, fn, m);
            format(q, fn);
            long s = penalty(q);
            if (best < 0 || s < best) {
                best = s;
                mask = m;
            }
            apply_mask(q, fn, m);           // undo
        }
    }
    q->mask = (uint8_t)mask;
    apply_mask(q, fn, mask);
    format(q, fn);
    return true;
}
