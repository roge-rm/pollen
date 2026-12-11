// SPDX-License-Identifier: GPL-3.0-or-later
// See gfx.h.
#include "gfx.h"
#include <stdlib.h>
#include <string.h>
#include "qr.h"

uint8_t gfx_fb[GFX_W * GFX_H / 8];

// Clip rect, x0/y0 inclusive, x1/y1 exclusive.
static int cx0, cy0, cx1 = GFX_W, cy1 = GFX_H;

void gfx_clear(void)
{
    memset(gfx_fb, 0, sizeof(gfx_fb));
}

void gfx_clip(int x, int y, int w, int h)
{
    cx0 = x < 0 ? 0 : x;
    cy0 = y < 0 ? 0 : y;
    cx1 = x + w > GFX_W ? GFX_W : x + w;
    cy1 = y + h > GFX_H ? GFX_H : y + h;
}

void gfx_unclip(void)
{
    cx0 = cy0 = 0;
    cx1 = GFX_W;
    cy1 = GFX_H;
}

void gfx_pixel(int x, int y, gfx_colour c)
{
    if (x < cx0 || y < cy0 || x >= cx1 || y >= cy1) {
        return;
    }
    uint8_t *p = &gfx_fb[(y >> 3) * GFX_W + x];
    uint8_t bit = (uint8_t)(1 << (y & 7));
    if (c == GFX_ON) {
        *p |= bit;
    } else if (c == GFX_OFF) {
        *p &= (uint8_t)~bit;
    } else {
        *p ^= bit;
    }
}

bool gfx_get(int x, int y)
{
    if (x < 0 || y < 0 || x >= GFX_W || y >= GFX_H) {
        return false;
    }
    return (gfx_fb[(y >> 3) * GFX_W + x] >> (y & 7)) & 1;
}

void gfx_hline(int x, int y, int w, gfx_colour c)
{
    for (int i = 0; i < w; i++) {
        gfx_pixel(x + i, y, c);
    }
}

void gfx_vline(int x, int y, int h, gfx_colour c)
{
    for (int i = 0; i < h; i++) {
        gfx_pixel(x, y + i, c);
    }
}

void gfx_line(int x0, int y0, int x1, int y1, gfx_colour c)
{
    // Bresenham; each pixel once, so XOR lines don't leave gaps.
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        gfx_pixel(x0, y0, c);
        if (x0 == x1 && y0 == y1) {
            break;
        }
        int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
}

void gfx_rect(int x, int y, int w, int h, gfx_colour c)
{
    if (w <= 0 || h <= 0) {
        return;
    }
    gfx_hline(x, y, w, c);
    if (h > 1) {
        gfx_hline(x, y + h - 1, w, c);
    }
    if (h > 2) {
        gfx_vline(x, y + 1, h - 2, c);
        if (w > 1) {
            gfx_vline(x + w - 1, y + 1, h - 2, c);
        }
    }
}

void gfx_fill(int x, int y, int w, int h, gfx_colour c)
{
    for (int j = 0; j < h; j++) {
        gfx_hline(x, y + j, w, c);
    }
}

void gfx_invert(int x, int y, int w, int h)
{
    gfx_fill(x, y, w, h, GFX_XOR);
}

static int fit_radius(int w, int h, int r)
{
    if (r > w / 2) {
        r = w / 2;
    }
    if (r > h / 2) {
        r = h / 2;
    }
    return r < 0 ? 0 : r;
}

// How far in from the side row i (0 at the corner's edge) of a corner of
// radius r starts.
static int corner_inset(int r, int i)
{
    // Midpoint of the quarter circle centred r-0.5 in from each side.
    int dy = r - i;
    int inset = 0;
    while (inset < r) {
        int dx = r - inset;
        if ((2 * dx - 1) * (2 * dx - 1) + (2 * dy - 1) * (2 * dy - 1) <= 4 * r * r) {
            break;
        }
        inset++;
    }
    return inset;
}

void gfx_round_fill(int x, int y, int w, int h, int r, gfx_colour c)
{
    if (w <= 0 || h <= 0) {
        return;
    }
    r = fit_radius(w, h, r);
    for (int j = 0; j < h; j++) {
        int in = 0;
        if (j < r) {
            in = corner_inset(r, j);
        } else if (j >= h - r) {
            in = corner_inset(r, h - 1 - j);
        }
        gfx_hline(x + in, y + j, w - 2 * in, c);
    }
}

void gfx_round_rect(int x, int y, int w, int h, int r, gfx_colour c)
{
    if (w <= 0 || h <= 0) {
        return;
    }
    r = fit_radius(w, h, r);
    if (r == 0) {
        gfx_rect(x, y, w, h, c);
        return;
    }
    // Each row's outline runs from its inset to the next row's inset
    // nearer the straight side, so steep parts of the curve join up.
    for (int j = 0; j < h; j++) {
        int corner = j < r ? j : j >= h - r ? h - 1 - j : -1;
        if (corner < 0) {
            gfx_pixel(x, y + j, c);
            gfx_pixel(x + w - 1, y + j, c);
            continue;
        }
        int in = corner_inset(r, corner);
        if (corner == 0) {
            gfx_hline(x + in, y + j, w - 2 * in, c);
            continue;
        }
        int prev = corner_inset(r, corner - 1);
        int len = prev - in;
        if (len < 1) {
            len = 1;
        }
        if (2 * len > w - 2 * in) {
            gfx_hline(x + in, y + j, w - 2 * in, c);
            continue;
        }
        gfx_hline(x + in, y + j, len, c);
        gfx_hline(x + w - in - len, y + j, len, c);
    }
}

void gfx_bitmap(int x, int y, int w, int h, const uint8_t *bits, gfx_colour c, bool opaque)
{
    int stride = (w + 7) / 8;
    gfx_colour other = c == GFX_ON ? GFX_OFF : GFX_ON;
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            bool lit = (bits[j * stride + (i >> 3)] >> (7 - (i & 7))) & 1;
            if (lit) {
                gfx_pixel(x + i, y + j, c);
            } else if (opaque && c != GFX_XOR) {
                gfx_pixel(x + i, y + j, other);
            }
        }
    }
}

void gfx_draw_icon(int x, int y, const gfx_icon *icon, gfx_colour c)
{
    gfx_bitmap(x, y, icon->w, icon->h, icon->bits, c, false);
}

// --- Text ---

static int glyph_index(const gfx_font *f, char ch)
{
    unsigned u = (unsigned char)ch;
    if (u >= f->first && u < (unsigned)f->first + f->count) {
        return (int)(u - f->first);
    }
    if ('?' >= f->first && '?' < f->first + f->count) {
        return '?' - f->first;
    }
    return -1;
}

static int glyph_width(const gfx_font *f, int g)
{
    if (g < 0) {
        return f->width ? f->width : f->height / 3;
    }
    return f->widths ? f->widths[g] : f->width;
}

int gfx_char_width(const gfx_font *f, char ch)
{
    return glyph_width(f, glyph_index(f, ch));
}

static int draw_glyph(int x, int y, const gfx_font *f, int g, gfx_colour c)
{
    int w = glyph_width(f, g);
    if (g < 0) {
        return w;
    }
    // Skip glyphs wholly outside the clip.
    if (x >= cx1 || x + w <= cx0 || y >= cy1 || y + f->height <= cy0) {
        return w;
    }
    int bpc = (f->height + 7) / 8;
    const uint8_t *p = f->bits + (f->offsets ? f->offsets[g] : (size_t)g * w * bpc);
    for (int i = 0; i < w; i++, p += bpc) {
        for (int j = 0; j < f->height; j++) {
            if ((p[j >> 3] >> (j & 7)) & 1) {
                gfx_pixel(x + i, y + j, c);
            }
        }
    }
    return w;
}

int gfx_text_n(int x, int y, const gfx_font *f, const char *s, int n, gfx_colour c)
{
    for (int i = 0; i < n && s[i]; i++) {
        x += draw_glyph(x, y, f, glyph_index(f, s[i]), c) + f->spacing;
    }
    return x;
}

int gfx_text(int x, int y, const gfx_font *f, const char *s, gfx_colour c)
{
    return gfx_text_n(x, y, f, s, (int)strlen(s), c);
}

int gfx_text_width(const gfx_font *f, const char *s)
{
    int w = 0;
    for (; *s; s++) {
        w += gfx_char_width(f, *s) + f->spacing;
    }
    return w ? w - f->spacing : 0;
}

void gfx_text_right(int x, int y, const gfx_font *f, const char *s, gfx_colour c)
{
    gfx_text(x - gfx_text_width(f, s), y, f, s, c);
}

void gfx_text_centre(int x, int y, const gfx_font *f, const char *s, gfx_colour c)
{
    gfx_text(x - gfx_text_width(f, s) / 2, y, f, s, c);
}

int gfx_text_centre_in(int x, int y, int w, const gfx_font *f, const char *s, gfx_colour c)
{
    int tw = gfx_text_width(f, s);
    if (tw < w) {
        x += (w - tw) / 2;
    }
    gfx_text(x, y, f, s, c);
    return x;
}

int gfx_text_fit(const gfx_font *f, const char *s, int w)
{
    int n = 0, x = 0;
    for (; s[n]; n++) {
        int cw = gfx_char_width(f, s[n]);
        if (x + cw > w) {
            break;
        }
        x += cw + f->spacing;
    }
    return n;
}

// --- QR ---

int gfx_qr_size(const struct qr_code *q, int scale, int border)
{
    return (q->size + 2 * border) * scale;
}

void gfx_qr(int x, int y, int scale, int border, const struct qr_code *q)
{
    int side = gfx_qr_size(q, scale, border);
    gfx_fill(x, y, side, side, GFX_ON);
    for (int my = 0; my < q->size; my++) {
        for (int mx = 0; mx < q->size; mx++) {
            if (qr_dark(q, mx, my)) {
                gfx_fill(x + (border + mx) * scale, y + (border + my) * scale, scale, scale,
                         GFX_OFF);
            }
        }
    }
}
