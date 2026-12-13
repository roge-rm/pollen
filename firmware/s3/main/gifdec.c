// SPDX-License-Identifier: GPL-3.0-or-later
// See gifdec.h. A byte-at-a-time parser: fixed-size parts are gathered in
// hold, palettes go straight into the palette, and image data is fed to
// the LZW decoder as it comes. Other extensions are skipped, except a
// graphic control block's transparent colour.
#include "gifdec.h"
#include <string.h>

enum {
    S_HDR,          // "GIF87a" or "GIF89a" and the screen descriptor
    S_GCT,
    S_BLOCK,        // what comes next: extension, picture or end
    S_LABEL,
    S_SUBLEN,       // an extension's sub-block length
    S_SUBDATA,
    S_DESC,         // picture descriptor
    S_LCT,
    S_MIN,          // LZW minimum code size
    S_DATALEN,
    S_DATA,
    S_DONE,
    S_ERROR,
};

void gd_init(gdec *d, gd_start_fn start, gd_row_fn row, void *user)
{
    memset(d, 0, sizeof(*d));
    d->start = start;
    d->row = row;
    d->user = user;
    d->transparent = -1;
    d->state = S_HDR;
    d->need = 13;
}

static void gather(gdec *d, int state, int need)
{
    d->state = (uint8_t)state;
    d->need = need;
    d->got = 0;
}

static void pixel(gdec *d, uint8_t k)
{
    if (d->rows >= d->h) {
        return;
    }
    d->line[d->x++] = k;
    if (d->x < d->w) {
        return;
    }
    d->x = 0;
    d->row(d->user, d->y, d->line, d->w);
    d->rows++;
    if (!d->interlaced) {
        d->y++;
        return;
    }
    // Interlaced: every 8th row from 0, every 8th from 4, every 4th from
    // 2, then every 2nd from 1.
    static const uint8_t from[4] = {0, 4, 2, 1}, step[4] = {8, 8, 4, 2};
    d->y += step[d->pass];
    while (d->y >= d->h && d->pass < 3) {
        d->pass++;
        d->y = from[d->pass];
    }
}

// One LZW code; false on a bad code or at the end.
static bool code(gdec *d, int c)
{
    int clear = 1 << d->min_bits;
    if (c == clear) {
        d->bits = d->min_bits + 1;
        d->next = clear + 2;
        d->prev = -1;
        return true;
    }
    if (c == clear + 1) {
        return false;
    }
    if (d->prev < 0) {
        if (c >= clear) {
            return false;
        }
        d->prev = d->first = c;
        pixel(d, (uint8_t)c);
        return true;
    }
    int in = c, sp = 0;
    if (c > d->next || (c == d->next && d->next >= 4096)) {
        return false;
    }
    if (c == d->next) {
        d->stack[sp++] = (uint8_t)d->first;
        c = d->prev;
    }
    while (c >= clear) {
        if (sp >= 4096) {
            return false;
        }
        d->stack[sp++] = d->suffix[c];
        c = d->prefix[c];
    }
    d->first = c;
    d->stack[sp++] = (uint8_t)c;
    if (d->next < 4096) {
        d->prefix[d->next] = (uint16_t)d->prev;
        d->suffix[d->next] = (uint8_t)c;
        d->next++;
        if (d->next == (1 << d->bits) && d->bits < 12) {
            d->bits++;
        }
    }
    d->prev = in;
    while (sp) {
        pixel(d, d->stack[--sp]);
    }
    return true;
}

static void data_byte(gdec *d, uint8_t b)
{
    d->acc |= (uint32_t)b << d->nacc;
    d->nacc += 8;
    while (d->nacc >= d->bits && d->state == S_DATA) {
        int c = (int)(d->acc & ((1u << d->bits) - 1));
        d->acc >>= d->bits;
        d->nacc -= d->bits;
        if (!code(d, c)) {
            // The end code, or a bad one: whatever rows came are kept.
            d->state = d->rows ? S_DONE : S_ERROR;
        } else if (d->rows >= d->h) {
            d->state = S_DONE;
        }
    }
}

static void palette_size(gdec *d, uint8_t packed, int next_state)
{
    if (packed & 0x80) {
        d->ncolours = 2 << (packed & 7);
        d->pal_left = d->ncolours * 3;
        d->got = 0;
        d->state = (uint8_t)next_state;
    }
}

static void picture_start(gdec *d)
{
    if (d->w < 1 || d->h < 1 || d->w > GD_MAX) {
        d->state = S_ERROR;
        return;
    }
    if (d->start && !d->start(d->user, d, d->w, d->h, d->interlaced)) {
        d->state = S_ERROR;
        return;
    }
    gather(d, S_MIN, 1);
}

static void byte(gdec *d, uint8_t b)
{
    switch (d->state) {
    case S_HDR:
        d->hold[d->got++] = b;
        if (d->got < d->need) {
            return;
        }
        if (memcmp(d->hold, "GIF87a", 6) && memcmp(d->hold, "GIF89a", 6)) {
            d->state = S_ERROR;
            return;
        }
        d->state = S_BLOCK;
        palette_size(d, d->hold[10], S_GCT);
        return;
    case S_GCT:
    case S_LCT:
        d->palette[d->got++] = b;
        if (--d->pal_left) {
            return;
        }
        if (d->state == S_GCT) {
            d->state = S_BLOCK;
        } else {
            picture_start(d);
        }
        return;
    case S_BLOCK:
        if (b == 0x21) {
            d->state = S_LABEL;
        } else if (b == 0x2c) {
            gather(d, S_DESC, 9);
        } else {
            // The trailer, or junk, before any picture.
            d->state = S_ERROR;
        }
        return;
    case S_LABEL:
        d->label = b;
        d->sub = 0;
        d->state = S_SUBLEN;
        return;
    case S_SUBLEN:
        if (!b) {
            d->state = S_BLOCK;
            return;
        }
        gather(d, S_SUBDATA, b);
        return;
    case S_SUBDATA:
        if (d->got < (int)sizeof(d->hold)) {
            d->hold[d->got] = b;
        }
        if (++d->got < d->need) {
            return;
        }
        // Graphic control: packed byte, delay, transparent index.
        if (d->label == 0xf9 && d->sub == 0 && d->need >= 4) {
            d->transparent = (d->hold[0] & 1) ? d->hold[3] : -1;
        }
        d->sub++;
        d->state = S_SUBLEN;
        return;
    case S_DESC:
        d->hold[d->got++] = b;
        if (d->got < d->need) {
            return;
        }
        d->w = d->hold[4] | d->hold[5] << 8;
        d->h = d->hold[6] | d->hold[7] << 8;
        d->interlaced = d->hold[8] & 0x40;
        if (d->hold[8] & 0x80) {
            palette_size(d, d->hold[8], S_LCT);
            memset(d->palette, 0, sizeof(d->palette));
            return;
        }
        picture_start(d);
        return;
    case S_MIN:
        if (b < 2 || b > 8) {
            d->state = S_ERROR;
            return;
        }
        d->min_bits = b;
        d->bits = b + 1;
        d->next = (1 << b) + 2;
        d->prev = -1;
        d->state = S_DATALEN;
        return;
    case S_DATALEN:
        if (!b) {
            // Data ended before the last row.
            d->state = d->rows ? S_DONE : S_ERROR;
            return;
        }
        gather(d, S_DATA, b);
        return;
    case S_DATA:
        data_byte(d, b);
        if (d->state == S_DATA && ++d->got == d->need) {
            d->state = S_DATALEN;
        }
        return;
    }
}

gd_status gd_feed(gdec *d, const uint8_t *data, size_t n)
{
    for (size_t i = 0; i < n && d->state < S_DONE; i++) {
        byte(d, data[i]);
    }
    if (d->state == S_DONE) {
        return GD_DONE;
    }
    return d->state == S_ERROR ? GD_ERROR : GD_MORE;
}
