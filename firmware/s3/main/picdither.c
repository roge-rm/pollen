// SPDX-License-Identifier: GPL-3.0-or-later
// See picdither.h. Values and errors are kept 16 times over so the error
// spread to the neighbours doesn't round away.
#include "picdither.h"
#include <string.h>

int pd_colours(pd_palette p, uint8_t rgb[256 * 3])
{
    if (p == PD_GREY) {
        for (int i = 0; i < 16; i++) {
            rgb[i * 3] = rgb[i * 3 + 1] = rgb[i * 3 + 2] = (uint8_t)(i * 17);
        }
        return 16;
    }
    int n = 0;
    for (int r = 0; r < 6; r++) {
        for (int g = 0; g < 6; g++) {
            for (int b = 0; b < 6; b++, n++) {
                rgb[n * 3] = (uint8_t)(r * 51);
                rgb[n * 3 + 1] = (uint8_t)(g * 51);
                rgb[n * 3 + 2] = (uint8_t)(b * 51);
            }
        }
    }
    return n;
}

void pd_init(pdither *d, pd_palette pal, int w)
{
    memset(d, 0, sizeof(*d));
    d->pal = pal;
    d->w = w > PIC_OUT_MAX ? PIC_OUT_MAX : w;
}

// The nearest of the levels step apart (17 or 51), for a value x16; puts
// what's left over in *e.
static int level(int v, int step, int top, int *e)
{
    if (v < 0) {
        v = 0;
    } else if (v > 255 * 16) {
        v = 255 * 16;
    }
    int l = (v + step * 8) / (step * 16);
    if (l > top) {
        l = top;
    }
    *e = v - l * step * 16;
    return l;
}

// Spreads e from pixel x of channel c: 7/16 right, 3/16 down-left, 5/16
// down, 1/16 down-right.
static void spread(pdither *d, int x, int c, int e)
{
    int16_t *cur = d->err[d->cur], *next = d->err[d->cur ^ 1];
    int i = (x + 1) * 3 + c;
    cur[i + 3] = (int16_t)(cur[i + 3] + e * 7 / 16);
    next[i - 3] = (int16_t)(next[i - 3] + e * 3 / 16);
    next[i] = (int16_t)(next[i] + e * 5 / 16);
    next[i + 3] = (int16_t)(next[i + 3] + e / 16);
}

void pd_row(pdither *d, const uint8_t *rgb, uint8_t *idx)
{
    int16_t *cur = d->err[d->cur];
    memset(d->err[d->cur ^ 1], 0, sizeof(d->err[0]));
    for (int x = 0; x < d->w; x++, rgb += 3) {
        int i = (x + 1) * 3;
        int e;
        if (d->pal == PD_GREY) {
            int y = (77 * rgb[0] + 150 * rgb[1] + 29 * rgb[2] + 128) >> 8;
            idx[x] = (uint8_t)level(y * 16 + cur[i], 17, 15, &e);
            spread(d, x, 0, e);
        } else {
            int l[3];
            for (int c = 0; c < 3; c++) {
                l[c] = level(rgb[c] * 16 + cur[i + c], 51, 5, &e);
                spread(d, x, c, e);
            }
            idx[x] = (uint8_t)(l[0] * 36 + l[1] * 6 + l[2]);
        }
    }
    d->cur ^= 1;
}
