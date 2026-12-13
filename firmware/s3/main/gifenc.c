// SPDX-License-Identifier: GPL-3.0-or-later
// See gifenc.h. Codes go out least significant bit first in data
// sub-blocks of up to 255 bytes. The code size grows one code later than
// the table, since a decoder adds each entry one code behind us.
#include "gifenc.h"
#include <string.h>

static void put(genc *g, const uint8_t *data, size_t n)
{
    g->out(g->user, data, n);
}

static void put16(uint8_t *p, int v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void flush_block(genc *g)
{
    if (g->blk[0]) {
        put(g, g->blk, (size_t)g->blk[0] + 1);
        g->blk[0] = 0;
    }
}

static void put_byte(genc *g, uint8_t b)
{
    g->blk[++g->blk[0]] = b;
    if (g->blk[0] == 255) {
        flush_block(g);
    }
}

static void put_code(genc *g, int code)
{
    g->acc |= (uint32_t)code << g->nacc;
    g->nacc += g->bits;
    while (g->nacc >= 8) {
        put_byte(g, (uint8_t)g->acc);
        g->acc >>= 8;
        g->nacc -= 8;
    }
}

static void reset_table(genc *g)
{
    memset(g->keys, 0, sizeof(g->keys));
    g->bits = g->min_bits + 1;
    g->next = (1 << g->min_bits) + 2;
}

static unsigned slot(uint32_t key)
{
    return (key * 2654435761u) >> (32 - 13);
}

bool ge_begin(genc *g, int w, int h, const uint8_t *rgb, int ncolours, ge_out_fn out, void *user)
{
    if (w < 1 || h < 1 || w > 65535 || h > 65535 || ncolours < 1 || ncolours > 256) {
        return false;
    }
    g->out = out;
    g->user = user;
    int cbits = 1;
    while ((1 << cbits) < ncolours) {
        cbits++;
    }
    uint8_t hd[13] = {'G', 'I', 'F', '8', '9', 'a'};
    put16(hd + 6, w);
    put16(hd + 8, h);
    hd[10] = (uint8_t)(0x80 | ((cbits - 1) << 4) | (cbits - 1));
    put(g, hd, sizeof(hd));
    put(g, rgb, (size_t)ncolours * 3);
    static const uint8_t zero[3];
    for (int i = ncolours; i < (1 << cbits); i++) {
        put(g, zero, 3);
    }
    uint8_t id[11] = {0x2c};
    put16(id + 5, w);
    put16(id + 7, h);
    g->min_bits = cbits < 2 ? 2 : cbits;
    id[10] = (uint8_t)g->min_bits;
    put(g, id, sizeof(id));
    g->acc = 0;
    g->nacc = 0;
    g->blk[0] = 0;
    g->prefix = -1;
    reset_table(g);
    put_code(g, 1 << g->min_bits);
    return true;
}

void ge_pixels(genc *g, const uint8_t *idx, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        int k = idx[i];
        if (g->prefix < 0) {
            g->prefix = k;
            continue;
        }
        uint32_t key = ((uint32_t)g->prefix << 8 | (uint32_t)k) + 1;
        unsigned s = slot(key);
        while (g->keys[s] && g->keys[s] != key) {
            s = (s + 1) & (GE_HASH - 1);
        }
        if (g->keys[s]) {
            g->prefix = g->codes[s];
            continue;
        }
        put_code(g, g->prefix);
        if (g->next < 4096) {
            g->keys[s] = key;
            g->codes[s] = (uint16_t)g->next++;
            if (g->next > (1 << g->bits) && g->bits < 12) {
                g->bits++;
            }
        } else {
            // Table full: start over.
            put_code(g, 1 << g->min_bits);
            reset_table(g);
        }
        g->prefix = k;
    }
}

void ge_end(genc *g)
{
    if (g->prefix >= 0) {
        put_code(g, g->prefix);
        // The decoder adds an entry for this code before it reads the end.
        if (g->next < 4096 && ++g->next > (1 << g->bits) && g->bits < 12) {
            g->bits++;
        }
    }
    put_code(g, (1 << g->min_bits) + 1);
    if (g->nacc) {
        put_byte(g, (uint8_t)g->acc);
        g->acc = 0;
        g->nacc = 0;
    }
    flush_block(g);
    static const uint8_t tail[2] = {0, ';'};
    put(g, tail, 2);
}
