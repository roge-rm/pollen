// SPDX-License-Identifier: GPL-3.0-or-later
// See picscale.h. Positions are in units where a source pixel is dw (or
// dh) wide and an output pixel sw (or sh), so every overlap is a whole
// number and the weights for one output pixel add up to sw (or sh).
#include "picscale.h"
#include <string.h>

bool pic_fit(int w, int h, int max, int *ow, int *oh)
{
    if (w <= 0 || h <= 0 || max <= 0) {
        return false;
    }
    int dw = w < max ? w : max;
    long long dh = ((long long)h * dw + w / 2) / w;
    *ow = dw;
    *oh = dh < 1 ? 1 : (int)dh;
    return true;
}

bool pscale_init(pscale *s, int sw, int sh, int dw, int dh, ps_row_fn out, void *user)
{
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0 || dw > PIC_OUT_MAX || dw > sw || dh > sh || sw > PIC_SRC_MAX ||
        sh > PIC_SRC_MAX) {
        return false;
    }
    memset(s, 0, sizeof(*s));
    s->sw = sw;
    s->sh = sh;
    s->dw = dw;
    s->dh = dh;
    s->out = out;
    s->user = user;
    return true;
}

// One source row shrunk across into hrow, 16 times its value.
static void across(pscale *s, const uint8_t *rgb)
{
    uint32_t *sum = s->hsum;
    memset(sum, 0, (size_t)s->dw * 3 * sizeof(sum[0]));
    uint32_t pos = 0;
    int j = 0;
    uint32_t jend = (uint32_t)s->sw;
    for (int x = 0; x < s->sw; x++, rgb += 3) {
        uint32_t end = pos + (uint32_t)s->dw;
        while (pos < end) {
            uint32_t take = (end < jend ? end : jend) - pos;
            uint32_t *d = sum + j * 3;
            d[0] += take * rgb[0];
            d[1] += take * rgb[1];
            d[2] += take * rgb[2];
            pos += take;
            if (pos == jend) {
                j++;
                jend += (uint32_t)s->sw;
            }
        }
    }
    uint32_t half = (uint32_t)s->sw / 2;
    for (int i = 0; i < s->dw * 3; i++) {
        s->hrow[i] = (uint16_t)((sum[i] * 16 + half) / (uint32_t)s->sw);
    }
}

void pscale_row(pscale *s, const uint8_t *rgb)
{
    if (s->sy >= s->sh || s->dy >= s->dh) {
        return;
    }
    across(s, rgb);
    uint32_t pos = (uint32_t)s->sy * (uint32_t)s->dh;
    uint32_t end = pos + (uint32_t)s->dh;
    s->sy++;
    while (pos < end && s->dy < s->dh) {
        uint32_t iend = (uint32_t)(s->dy + 1) * (uint32_t)s->sh;
        uint32_t take = (end < iend ? end : iend) - pos;
        for (int i = 0; i < s->dw * 3; i++) {
            s->acc[i] += take * s->hrow[i];
        }
        pos += take;
        if (pos == iend) {
            uint32_t div = (uint32_t)s->sh * 16;
            for (int i = 0; i < s->dw * 3; i++) {
                s->row[i] = (uint8_t)((s->acc[i] + div / 2) / div);
            }
            memset(s->acc, 0, sizeof(s->acc));
            s->out(s->user, s->dy, s->row);
            s->dy++;
        }
    }
}
