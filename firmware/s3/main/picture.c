// SPDX-License-Identifier: GPL-3.0-or-later
// See picture.h. Every decoder gives rows from the top down to the
// scaler, whose rows are dithered and written to the GIF as they come.
// Interlaced PNGs and GIFs come out of order, so those are kept whole
// first (PIC_FULL_MAX at most).
#include "picture.h"
#include <stdlib.h>
#include <string.h>
#include "gifdec.h"
#include "gifenc.h"
#include "picdither.h"
#include "picscale.h"
#include "pngle.h"
#include "tjpgd.h"

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#define BIG_ALLOC(n) heap_caps_malloc((n), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define BIG_REALLOC(p, n) heap_caps_realloc((p), (n), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#else
#define BIG_ALLOC(n) malloc(n)
#define BIG_REALLOC(p, n) realloc((p), (n))
#endif

#define IN_SIZE 4096
#define PIC_FULL_MAX (2 * 1024 * 1024)  // an interlaced picture kept whole
#define GIF_MAX (2 * 1024 * 1024)       // the GIF made
#define JD_POOL 3100                    // TJpgDec's work area, as esp_jpeg gives it

const uint8_t pic_blank_gif[] = {
    'G', 'I', 'F', '8', '9', 'a', 1, 0, 1, 0, 0x80, 0, 0, 0, 0, 0, 0xff, 0xff, 0xff,
    0x21, 0xf9, 4, 1, 0, 0, 0, 0, 0x2c, 0, 0, 0, 0, 1, 0, 1, 0, 0, 2, 2, 0x44, 1, 0, ';',
};
const size_t pic_blank_gif_len = sizeof(pic_blank_gif);

typedef struct {
    // Source.
    pic_read_fn read;
    void *user;
    uint8_t in[IN_SIZE];
    size_t pos, len;
    size_t total;
    bool eof, too_big, read_err;
    // Output.
    pic_out *out;
    size_t cap;
    bool nomem;
    pd_palette pal;
    int width;
    pscale sc;
    pdither dt;
    genc ge;
    uint8_t idx[PIC_OUT_MAX];
    bool started;
    // Source rows.
    int sw, sh;
    uint8_t *row;           // one source row of RGB
    uint8_t *full;          // an interlaced picture, RGB (PNG) or indices (GIF)
    int next_y;
    // Decoders.
    uint8_t lut[256 * 3];   // GIF palette with the transparent colour white
    gdec gd;
    JDEC jd;
    uint8_t pool[JD_POOL];
    uint8_t *band;          // JPEG rows of one MCU
} pctx;

// --- Source ---

// Refills in from the start; false at the end or on an error.
static bool fill(pctx *c)
{
    if (c->eof || c->too_big || c->read_err) {
        return false;
    }
    if (c->pos < c->len) {
        memmove(c->in, c->in + c->pos, c->len - c->pos);
    }
    c->len -= c->pos;
    c->pos = 0;
    while (c->len < IN_SIZE) {
        int n = c->read(c->user, c->in + c->len, IN_SIZE - c->len);
        if (n < 0) {
            c->read_err = true;
            break;
        }
        if (n == 0) {
            c->eof = true;
            break;
        }
        c->total += (size_t)n;
        c->len += (size_t)n;
        if (c->total > PIC_BYTES_MAX) {
            c->too_big = true;
            break;
        }
        // Enough for the decoders to get on with.
        if (c->len >= 64) {
            break;
        }
    }
    return c->len > 0;
}

// Up to n bytes into buf, or skipped if buf is NULL.
static size_t src_read(pctx *c, uint8_t *buf, size_t n)
{
    size_t done = 0;
    while (done < n) {
        if (c->pos == c->len && !fill(c)) {
            break;
        }
        size_t k = c->len - c->pos;
        if (k > n - done) {
            k = n - done;
        }
        if (buf) {
            memcpy(buf + done, c->in + c->pos, k);
        }
        c->pos += k;
        done += k;
    }
    return done;
}

// --- Output ---

static void gif_out(void *user, const uint8_t *data, size_t n)
{
    pctx *c = user;
    pic_out *o = c->out;
    if (c->nomem) {
        return;
    }
    if (o->len + n > c->cap) {
        size_t cap = c->cap ? c->cap * 2 : 16384;
        while (cap < o->len + n) {
            cap *= 2;
        }
        uint8_t *p = cap <= GIF_MAX ? BIG_REALLOC(o->gif, cap) : NULL;
        if (!p) {
            c->nomem = true;
            return;
        }
        o->gif = p;
        c->cap = cap;
    }
    memcpy(o->gif + o->len, data, n);
    o->len += n;
}

static void scaled_row(void *user, int y, const uint8_t *rgb)
{
    (void)y;
    pctx *c = user;
    pd_row(&c->dt, rgb, c->idx);
    ge_pixels(&c->ge, c->idx, (size_t)c->sc.dw);
}

// Sets up the scaler and GIF for a source of sw x sh rows, which may be
// the picture already shrunk by 1/2^shift.
static pic_result start(pctx *c, int w, int h, int shift)
{
    c->out->src_w = w;
    c->out->src_h = h;
    if (w > PIC_SRC_MAX || h > PIC_SRC_MAX) {
        return PIC_TOO_BIG;
    }
    int dw, dh;
    if (!pic_fit(w, h, c->width, &dw, &dh)) {
        return PIC_BAD;
    }
    c->sw = w >> shift;
    c->sh = h >> shift;
    if (dw > c->sw) {
        dw = c->sw;
    }
    if (dh > c->sh) {
        dh = c->sh;
    }
    if (!pscale_init(&c->sc, c->sw, c->sh, dw, dh, scaled_row, c)) {
        return PIC_BAD;
    }
    pd_init(&c->dt, c->pal, dw);
    uint8_t rgb[256 * 3];
    int n = pd_colours(c->pal, rgb);
    ge_begin(&c->ge, dw, dh, rgb, n, gif_out, c);
    c->out->w = dw;
    c->out->h = dh;
    c->row = BIG_ALLOC((size_t)c->sw * 3);
    if (!c->row) {
        return PIC_NOMEM;
    }
    c->started = true;
    return PIC_OK;
}

// Finishes the GIF: rows the source never gave come out white.
static pic_result finish(pctx *c)
{
    if (c->sc.sy < c->sh) {
        memset(c->row, 255, (size_t)c->sw * 3);
        while (c->sc.sy < c->sh) {
            pscale_row(&c->sc, c->row);
        }
    }
    ge_end(&c->ge);
    return c->nomem ? PIC_NOMEM : PIC_OK;
}

// --- JPEG ---

static size_t jpeg_in(JDEC *jd, uint8_t *buf, size_t n)
{
    return src_read(jd->device, buf, n);
}

static int jpeg_out(JDEC *jd, void *bitmap, JRECT *r)
{
    pctx *c = jd->device;
    if (c->nomem) {
        return 0;
    }
    int rw = r->right - r->left + 1;
    const uint8_t *s = bitmap;
    for (int y = r->top; y <= r->bottom; y++) {
        memcpy(c->band + ((size_t)(y - r->top) * (size_t)c->sw + r->left) * 3, s, (size_t)rw * 3);
        s += rw * 3;
    }
    if (r->right + 1 >= c->sw) {
        for (int y = r->top; y <= r->bottom && y < c->sh; y++) {
            pscale_row(&c->sc, c->band + (size_t)(y - r->top) * (size_t)c->sw * 3);
        }
    }
    return 1;
}

static pic_result jpeg(pctx *c)
{
    JRESULT jr = jd_prepare(&c->jd, jpeg_in, c->pool, sizeof(c->pool), c);
    if (jr != JDR_OK) {
        return c->too_big ? PIC_TOO_BIG : jr == JDR_FMT3 || jr == JDR_FMT2 ? PIC_UNSUPPORTED : PIC_BAD;
    }
    int w = c->jd.width, h = c->jd.height;
    // The most shrinking that still leaves the picture width.
    int want = w < c->width ? w : c->width, shift = 3;
    while (shift && ((w >> shift) < want || (h >> shift) < 1)) {
        shift--;
    }
    pic_result r = start(c, w, h, shift);
    if (r != PIC_OK) {
        return r;
    }
    int band_rows = (c->jd.msy * 8) >> shift;
    c->band = BIG_ALLOC((size_t)(band_rows ? band_rows : 1) * (size_t)c->sw * 3);
    if (!c->band) {
        return PIC_NOMEM;
    }
    jr = jd_decomp(&c->jd, jpeg_out, (uint8_t)shift);
    if (c->too_big) {
        return PIC_TOO_BIG;
    }
    if (jr != JDR_OK && c->sc.sy == 0) {
        return c->nomem ? PIC_NOMEM : PIC_BAD;
    }
    // A picture cut off part way still shows what came.
    return finish(c);
}

// --- PNG ---

typedef struct {
    pctx *c;
    pic_result r;
    bool interlaced;
} png_job;

static void png_draw(pngle_t *p, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint8_t rgba[4])
{
    (void)w;
    (void)h;
    png_job *j = pngle_get_user_data(p);
    pctx *c = j->c;
    if (!c->started || x >= (uint32_t)c->sw || y >= (uint32_t)c->sh) {
        return;
    }
    uint8_t *d;
    if (j->interlaced) {
        d = c->full + ((size_t)y * (size_t)c->sw + x) * 3;
    } else {
        // Rows before this one are done.
        while (c->next_y < (int)y) {
            pscale_row(&c->sc, c->row);
            memset(c->row, 255, (size_t)c->sw * 3);
            c->next_y++;
        }
        d = c->row + x * 3;
    }
    // Over white.
    unsigned a = rgba[3];
    for (int i = 0; i < 3; i++) {
        d[i] = (uint8_t)((rgba[i] * a + 255 * (255 - a) + 127) / 255);
    }
}

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static pic_result png(pctx *c)
{
    // The size comes from IHDR, which must be first, before pngle sizes
    // its buffers from it.
    if (c->len < 29 || memcmp(c->in + 12, "IHDR", 4)) {
        return PIC_BAD;
    }
    uint32_t w = be32(c->in + 16), h = be32(c->in + 20);
    png_job j = {.c = c, .interlaced = c->in[28] != 0};
    if (w > PIC_SRC_MAX || h > PIC_SRC_MAX) {
        c->out->src_w = (int)w;
        c->out->src_h = (int)h;
        return PIC_TOO_BIG;
    }
    pic_result r = start(c, (int)w, (int)h, 0);
    if (r != PIC_OK) {
        return r;
    }
    memset(c->row, 255, (size_t)c->sw * 3);
    if (j.interlaced) {
        size_t n = (size_t)w * h * 3;
        c->full = n <= PIC_FULL_MAX ? BIG_ALLOC(n) : NULL;
        if (!c->full) {
            return n <= PIC_FULL_MAX ? PIC_NOMEM : PIC_TOO_BIG;
        }
        memset(c->full, 255, n);
    }
    pngle_t *p = pngle_new();
    if (!p) {
        return PIC_NOMEM;
    }
    pngle_set_user_data(p, &j);
    pngle_set_draw_callback(p, png_draw);
    bool bad = false;
    while (!c->nomem) {
        if (c->pos < c->len) {
            int n = pngle_feed(p, c->in + c->pos, c->len - c->pos);
            if (n < 0) {
                bad = true;
                break;
            }
            c->pos += (size_t)n;
            if (n > 0) {
                continue;
            }
        }
        // pngle wants more than is here.
        size_t left = c->len - c->pos;
        if (!fill(c) || c->len - c->pos == left) {
            break;
        }
    }
    pngle_destroy(p);
    if (c->too_big) {
        return PIC_TOO_BIG;
    }
    if (j.interlaced) {
        for (int y = 0; y < c->sh; y++) {
            pscale_row(&c->sc, c->full + (size_t)y * (size_t)c->sw * 3);
        }
    } else if (c->next_y < c->sh) {
        pscale_row(&c->sc, c->row);
    }
    if (bad && c->sc.sy <= 1 && !j.interlaced) {
        return PIC_BAD;
    }
    return finish(c);
}

// --- GIF ---

static bool gif_start(void *user, const gdec *d, int w, int h, bool interlaced)
{
    pctx *c = user;
    for (int i = 0; i < 256; i++) {
        const uint8_t *s = d->palette + i * 3;
        uint8_t *t = c->lut + i * 3;
        if (i == d->transparent) {
            t[0] = t[1] = t[2] = 255;
        } else {
            memcpy(t, s, 3);
        }
    }
    pic_result r = start(c, w, h, 0);
    if (r == PIC_OK && interlaced) {
        size_t n = (size_t)w * (size_t)h;
        c->full = n <= PIC_FULL_MAX ? BIG_ALLOC(n) : NULL;
        if (!c->full) {
            r = n <= PIC_FULL_MAX ? PIC_NOMEM : PIC_TOO_BIG;
        } else {
            memset(c->full, d->transparent >= 0 ? d->transparent : 0, n);
        }
    }
    c->started = r == PIC_OK;
    c->too_big = r == PIC_TOO_BIG;
    c->nomem = r == PIC_NOMEM;
    return r == PIC_OK;
}

static void gif_rgb(pctx *c, const uint8_t *idx)
{
    for (int x = 0; x < c->sw; x++) {
        memcpy(c->row + x * 3, c->lut + idx[x] * 3, 3);
    }
    pscale_row(&c->sc, c->row);
}

static void gif_row(void *user, int y, const uint8_t *idx, int w)
{
    pctx *c = user;
    if (c->full) {
        memcpy(c->full + (size_t)y * (size_t)w, idx, (size_t)w);
    } else {
        gif_rgb(c, idx);
    }
}

static pic_result gif(pctx *c)
{
    gd_init(&c->gd, gif_start, gif_row, c);
    gd_status st = GD_MORE;
    while (st == GD_MORE && (c->pos < c->len || fill(c))) {
        st = gd_feed(&c->gd, c->in + c->pos, c->len - c->pos);
        c->pos = c->len;
    }
    if (c->gd.w > PIC_SRC_MAX || c->gd.h > PIC_SRC_MAX) {
        c->out->src_w = c->gd.w;
        c->out->src_h = c->gd.h;
        c->too_big = true;
    }
    if (c->too_big) {
        return PIC_TOO_BIG;
    }
    if (c->nomem) {
        return PIC_NOMEM;
    }
    if (!c->started || (st == GD_ERROR && !c->gd.rows)) {
        return PIC_BAD;
    }
    if (c->full) {
        for (int y = 0; y < c->sh; y++) {
            gif_rgb(c, c->full + (size_t)y * (size_t)c->sw);
        }
    }
    return finish(c);
}

// --- All of it ---

pic_result pic_convert(pic_read_fn read, void *user, const pic_options *opt, pic_out *out)
{
    memset(out, 0, sizeof(*out));
    out->kind = "?";
    pctx *c = BIG_ALLOC(sizeof(pctx));
    if (!c) {
        return PIC_NOMEM;
    }
    memset(c, 0, sizeof(*c));
    c->read = read;
    c->user = user;
    c->out = out;
    c->pal = opt->colours == PIC_COLOUR ? PD_COLOUR : PD_GREY;
    c->width = opt->width > PIC_OUT_MAX ? PIC_OUT_MAX : opt->width < 16 ? 16 : opt->width;
    // Enough of the start to tell what it is.
    while (c->len < 32 && fill(c)) {
    }
    pic_result r;
    if (c->len >= 3 && c->in[0] == 0xff && c->in[1] == 0xd8 && c->in[2] == 0xff) {
        out->kind = "JPEG";
        r = jpeg(c);
    } else if (c->len >= 8 && !memcmp(c->in, "\x89PNG\r\n\x1a\n", 8)) {
        out->kind = "PNG";
        r = png(c);
    } else if (c->len >= 6 && (!memcmp(c->in, "GIF87a", 6) || !memcmp(c->in, "GIF89a", 6))) {
        out->kind = "GIF";
        r = gif(c);
    } else {
        r = c->read_err ? PIC_READ : PIC_UNKNOWN;
    }
    if (r == PIC_OK && c->read_err && !c->sc.sy) {
        r = PIC_READ;
    }
    free(c->row);
    free(c->full);
    free(c->band);
    free(c);
    if (r != PIC_OK) {
        free(out->gif);
        out->gif = NULL;
        out->len = 0;
    }
    return r;
}

void pic_free(pic_out *out)
{
    free(out->gif);
    out->gif = NULL;
    out->len = 0;
}

const char *pic_result_text(pic_result r)
{
    switch (r) {
    case PIC_OK:
        return "ok";
    case PIC_UNKNOWN:
        return "not a JPEG, PNG or GIF";
    case PIC_TOO_BIG:
        return "too big";
    case PIC_UNSUPPORTED:
        return "a kind it can't decode";
    case PIC_BAD:
        return "broken";
    case PIC_NOMEM:
        return "out of memory";
    case PIC_READ:
        return "couldn't read it";
    }
    return "?";
}
