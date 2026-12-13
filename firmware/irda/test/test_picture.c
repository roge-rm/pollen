// SPDX-License-Identifier: GPL-3.0-or-later
// The web proxy's picture parts: sizes, the scaler, dithering, and the GIF
// encoder checked by decoding its GIFs back with gifdec.
#include <stdlib.h>
#include <string.h>
#include "check.h"
#include "gifdec.h"
#include "gifenc.h"
#include "picdither.h"
#include "picscale.h"

// --- Sizes ---

static void test_fit(void)
{
    int w, h;
    CHECK(pic_fit(640, 480, 160, &w, &h));
    CHECK_EQ(w, 160);
    CHECK_EQ(h, 120);
    CHECK(pic_fit(100, 50, 160, &w, &h));
    CHECK_EQ(w, 100);
    CHECK_EQ(h, 50);
    CHECK(pic_fit(4000, 3, 320, &w, &h));
    CHECK_EQ(w, 320);
    CHECK_EQ(h, 1);
    CHECK(pic_fit(300, 4096, 160, &w, &h));
    CHECK_EQ(w, 160);
    CHECK_EQ(h, 2185);
    CHECK(pic_fit(321, 241, 320, &w, &h));
    CHECK_EQ(h, 240);
    CHECK(!pic_fit(0, 10, 160, &w, &h));
    CHECK(!pic_fit(10, 0, 160, &w, &h));
}

// --- Scaler ---

typedef struct {
    int rows, last_y, w;
    uint8_t px[64][16 * 3];
} rows_got;

static void got_row(void *user, int y, const uint8_t *rgb)
{
    rows_got *g = user;
    CHECK_EQ(y, g->last_y + 1);
    g->last_y = y;
    if (y < 64) {
        memcpy(g->px[y], rgb, (size_t)g->w * 3);
    }
    g->rows++;
}

static pscale sc;

static void scale(int sw, int sh, int dw, int dh, const uint8_t *src, rows_got *g)
{
    memset(g, 0, sizeof(*g));
    g->last_y = -1;
    g->w = dw;
    CHECK(pscale_init(&sc, sw, sh, dw, dh, got_row, g));
    for (int y = 0; y < sh + 2; y++) {
        pscale_row(&sc, src + (size_t)(y < sh ? y : 0) * (size_t)sw * 3);
    }
    CHECK_EQ(g->rows, dh);
}

static void test_scale(void)
{
    static rows_got g;
    static uint8_t src[64 * 64 * 3];
    // A flat colour stays the same at any size.
    for (int i = 0; i < 64 * 64; i++) {
        src[i * 3] = 200;
        src[i * 3 + 1] = 100;
        src[i * 3 + 2] = 7;
    }
    scale(64, 64, 13, 11, src, &g);
    int same = 1;
    for (int y = 0; y < 11; y++) {
        for (int x = 0; x < 13; x++) {
            same &= g.px[y][x * 3] == 200 && g.px[y][x * 3 + 1] == 100 && g.px[y][x * 3 + 2] == 7;
        }
    }
    CHECK(same);
    // Halving averages pairs; 3 to 2 weighs the middle pixel half each way.
    uint8_t row4[12] = {0, 0, 0, 100, 100, 100, 10, 20, 30, 30, 40, 50};
    scale(4, 1, 2, 1, row4, &g);
    CHECK_EQ(g.px[0][0], 50);
    CHECK_EQ(g.px[0][3], 20);
    CHECK_EQ(g.px[0][5], 40);
    uint8_t row3[9] = {0, 0, 0, 90, 90, 90, 180, 180, 180};
    scale(3, 1, 2, 1, row3, &g);
    CHECK_EQ(g.px[0][0], 30);
    CHECK_EQ(g.px[0][3], 150);
    // Down the picture the same way.
    uint8_t col3[9] = {0, 0, 0, 90, 90, 90, 180, 180, 180};
    scale(1, 3, 1, 2, col3, &g);
    CHECK_EQ(g.px[0][0], 30);
    CHECK_EQ(g.px[1][0], 150);
    // The same size passes through.
    scale(4, 1, 4, 1, row4, &g);
    CHECK(!memcmp(g.px[0], row4, 12));
    // Growing or too wide is refused.
    CHECK(!pscale_init(&sc, 10, 10, 20, 10, got_row, &g));
    CHECK(!pscale_init(&sc, 1000, 10, PIC_OUT_MAX + 1, 5, got_row, &g));
    CHECK(!pscale_init(&sc, PIC_SRC_MAX + 1, 10, 100, 5, got_row, &g));
}

// --- Dithering ---

static pdither dt;

static void test_dither(void)
{
    uint8_t pal[256 * 3];
    CHECK_EQ(pd_colours(PD_GREY, pal), 16);
    CHECK_EQ(pal[15 * 3], 255);
    CHECK_EQ(pal[1 * 3 + 2], 17);
    CHECK_EQ(pd_colours(PD_COLOUR, pal), 216);
    CHECK_EQ(pal[215 * 3 + 1], 255);
    CHECK_EQ(pal[(5 * 36) * 3], 255);
    CHECK_EQ(pal[(5 * 36) * 3 + 1], 0);

    static uint8_t rgb[100 * 3], idx[100];
    // A grey in the palette comes out as itself everywhere.
    memset(rgb, 136, sizeof(rgb));
    pd_init(&dt, PD_GREY, 100);
    int ok = 1;
    for (int y = 0; y < 10; y++) {
        pd_row(&dt, rgb, idx);
        for (int x = 0; x < 100; x++) {
            ok &= idx[x] == 8;
        }
    }
    CHECK(ok);
    // One between two greys mixes them to the right average.
    memset(rgb, 128, sizeof(rgb));
    pd_init(&dt, PD_GREY, 100);
    long sum = 0;
    ok = 1;
    for (int y = 0; y < 100; y++) {
        pd_row(&dt, rgb, idx);
        for (int x = 0; x < 100; x++) {
            ok &= idx[x] == 7 || idx[x] == 8;
            sum += idx[x] * 17;
        }
    }
    CHECK(ok);
    CHECK(labs(sum - 128L * 10000) < 10000);
    // Colours: pure red stays red, and a dark orange averages out right.
    for (int x = 0; x < 100; x++) {
        rgb[x * 3] = 255;
        rgb[x * 3 + 1] = 0;
        rgb[x * 3 + 2] = 0;
    }
    pd_init(&dt, PD_COLOUR, 100);
    pd_row(&dt, rgb, idx);
    CHECK_EQ(idx[0], 180);
    CHECK_EQ(idx[99], 180);
    for (int x = 0; x < 100; x++) {
        rgb[x * 3] = 180;
        rgb[x * 3 + 1] = 90;
        rgb[x * 3 + 2] = 0;
    }
    pd_init(&dt, PD_COLOUR, 100);
    long r = 0, gr = 0, b = 0;
    for (int y = 0; y < 100; y++) {
        pd_row(&dt, rgb, idx);
        for (int x = 0; x < 100; x++) {
            r += idx[x] / 36 * 51;
            gr += idx[x] / 6 % 6 * 51;
            b += idx[x] % 6 * 51;
        }
    }
    CHECK(labs(r - 180L * 10000) < 10000);
    CHECK(labs(gr - 90L * 10000) < 10000);
    CHECK_EQ(b, 0);
}

// --- GIF out and back ---

typedef struct {
    uint8_t *buf;
    size_t len, cap;
} bytes;

static void put(void *user, const uint8_t *data, size_t n)
{
    bytes *b = user;
    if (b->len + n > b->cap) {
        b->cap = (b->len + n) * 2;
        b->buf = realloc(b->buf, b->cap);
    }
    memcpy(b->buf + b->len, data, n);
    b->len += n;
}

typedef struct {
    int w, h, rows;
    bool interlaced;
    uint8_t *px;
    int bad_y;
} decoded;

static bool dec_start(void *user, const gdec *d, int w, int h, bool interlaced)
{
    (void)d;
    decoded *o = user;
    o->w = w;
    o->h = h;
    o->interlaced = interlaced;
    o->px = calloc((size_t)w * (size_t)h, 1);
    return true;
}

static void dec_row(void *user, int y, const uint8_t *idx, int w)
{
    decoded *o = user;
    if (y < 0 || y >= o->h || w != o->w) {
        o->bad_y++;
        return;
    }
    memcpy(o->px + (size_t)y * (size_t)w, idx, (size_t)w);
    o->rows++;
}

static gdec gd;
static genc ge;

// Decodes buf whole, or step bytes at a time.
static gd_status decode(const uint8_t *buf, size_t len, size_t step, decoded *o)
{
    memset(o, 0, sizeof(*o));
    gd_init(&gd, dec_start, dec_row, o);
    gd_status st = GD_MORE;
    for (size_t i = 0; i < len && st == GD_MORE; i += step) {
        st = gd_feed(&gd, buf + i, len - i < step ? len - i : step);
    }
    return st;
}

// Encodes px, fed in pieces of feed pixels, decodes it back both ways and
// checks it's the same.
static size_t round_trip(int w, int h, const uint8_t *px, pd_palette p, size_t feed)
{
    uint8_t pal[256 * 3];
    int n = pd_colours(p, pal);
    bytes b = {0};
    CHECK(ge_begin(&ge, w, h, pal, n, put, &b));
    size_t total = (size_t)w * (size_t)h;
    for (size_t i = 0; i < total; i += feed) {
        ge_pixels(&ge, px + i, total - i < feed ? total - i : feed);
    }
    ge_end(&ge);
    CHECK(b.len > 13 && b.buf[b.len - 1] == ';');
    size_t steps[2] = {b.len, 1};
    for (int k = 0; k < 2; k++) {
        decoded o;
        CHECK_EQ(decode(b.buf, b.len, steps[k], &o), GD_DONE);
        CHECK_EQ(o.w, w);
        CHECK_EQ(o.h, h);
        CHECK_EQ(o.rows, h);
        CHECK_EQ(o.bad_y, 0);
        CHECK(!o.interlaced);
        CHECK(o.px && !memcmp(o.px, px, total));
        CHECK_EQ(gd.ncolours, n == 16 ? 16 : 256);
        CHECK(!memcmp(gd.palette, pal, (size_t)n * 3));
        CHECK_EQ(gd.transparent, -1);
        free(o.px);
    }
    size_t len = b.len;
    free(b.buf);
    return len;
}

static uint32_t rnd = 12345;

static int next_rand(void)
{
    rnd = rnd * 1103515245u + 12345u;
    return (int)(rnd >> 16);
}

static void test_gif(void)
{
    static uint8_t px[320 * 400];
    // One pixel, a flat picture and a few stripes.
    px[0] = 3;
    round_trip(1, 1, px, PD_GREY, 1);
    memset(px, 7, sizeof(px));
    size_t flat = round_trip(160, 120, px, PD_GREY, 160);
    CHECK(flat < 400);
    for (int i = 0; i < 160 * 120; i++) {
        px[i] = (uint8_t)(i / 37 % 16);
    }
    round_trip(160, 120, px, PD_GREY, 17);
    // Noise fills the code table many times over, in both palettes.
    for (int i = 0; i < 320 * 400; i++) {
        px[i] = (uint8_t)(next_rand() % 16);
    }
    round_trip(320, 400, px, PD_GREY, 320);
    for (int i = 0; i < 320 * 400; i++) {
        px[i] = (uint8_t)(next_rand() % 216);
    }
    size_t noisy = round_trip(320, 400, px, PD_COLOUR, 1000);
    CHECK(noisy > 320 * 400);
    // Mostly runs with some noise: long strings and resets together.
    for (int i = 0; i < 320 * 400; i++) {
        px[i] = (uint8_t)(next_rand() % 8 ? (i / 500) % 216 : next_rand() % 216);
    }
    round_trip(320, 400, px, PD_COLOUR, 320);
    for (int w = 1; w <= 9; w++) {
        for (int i = 0; i < w * 5; i++) {
            px[i] = (uint8_t)(next_rand() % 3);
        }
        round_trip(w, 5, px, PD_GREY, 3);
    }
    CHECK(!ge_begin(&ge, 0, 1, px, 16, put, NULL));
    CHECK(!ge_begin(&ge, 1, 1, px, 300, put, NULL));
}

// --- GIFs from elsewhere ---

static void test_gif_decode(void)
{
    // The usual 1 x 1 transparent GIF.
    static const uint8_t blank[] = {
        'G', 'I', 'F', '8', '9', 'a', 1, 0, 1, 0, 0x80, 0, 0, 0, 0, 0, 0xff, 0xff, 0xff,
        0x21, 0xf9, 4, 1, 0, 0, 0, 0, 0x2c, 0, 0, 0, 0, 1, 0, 1, 0, 0, 2, 2, 0x44, 1, 0, ';',
    };
    decoded o;
    CHECK_EQ(decode(blank, sizeof(blank), 1, &o), GD_DONE);
    CHECK_EQ(o.w, 1);
    CHECK_EQ(o.rows, 1);
    CHECK_EQ(gd.transparent, 0);
    CHECK_EQ(o.px[0], 0);
    free(o.px);

    // 7 x 20, interlaced, from ImageMagick: a 256-colour palette with 4
    // used, pixel (x, y) = (x + 3y) % 4.
    static const uint8_t tail[] = {
        0x21, 0xf9, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x2c, 0x00, 0x00, 0x00, 0x00, 0x07, 0x00, 0x14, 0x00, 0x40,
        0x08, 0x33, 0x00, 0x01, 0x04, 0x10, 0x30, 0x40, 0xa0, 0x00, 0x83, 0x05, 0x07, 0x22, 0x34, 0xb8, 0x50, 0xe1,
        0xc0, 0x84, 0x02, 0x08, 0x2e, 0x94, 0xf8, 0x10, 0x00, 0x45, 0x89, 0x17, 0x0b, 0x66, 0x04, 0x00, 0x31, 0x61,
        0xc5, 0x87, 0x1d, 0x05, 0x7e, 0x24, 0x18, 0x32, 0xc0, 0xc8, 0x01, 0x25, 0x4f, 0xa6, 0xcc, 0x18, 0x10, 0x00,
        0x3b,
    };
    static uint8_t il[13 + 768 + sizeof(tail)];
    static const uint8_t head[25] = {'G', 'I', 'F', '8', '9', 'a', 7, 0, 20, 0, 0xf7, 0, 0,
                                     0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255};
    memcpy(il, head, sizeof(head));
    memcpy(il + 13 + 768, tail, sizeof(tail));
    for (size_t step = 1; step <= sizeof(il); step += sizeof(il) - 1) {
        CHECK_EQ(decode(il, sizeof(il), step, &o), GD_DONE);
        CHECK(o.interlaced);
        CHECK_EQ(o.w, 7);
        CHECK_EQ(o.h, 20);
        CHECK_EQ(o.rows, 20);
        CHECK_EQ(gd.ncolours, 256);
        CHECK_EQ(gd.palette[3], 255);
        CHECK_EQ(gd.transparent, -1);
        int ok = 1;
        for (int y = 0; y < 20; y++) {
            for (int x = 0; x < 7; x++) {
                ok &= o.px[y * 7 + x] == (x + 3 * y) % 4;
            }
        }
        CHECK(ok);
        free(o.px);
    }

    // Not a GIF, cut short, too wide.
    CHECK_EQ(decode((const uint8_t *)"GIF90a.......", 13, 13, &o), GD_ERROR);
    CHECK_EQ(decode(il, 400, 400, &o), GD_MORE);
    free(o.px);
    uint8_t wide[13 + 768 + sizeof(tail)];
    memcpy(wide, il, sizeof(wide));
    wide[13 + 768 + 8 + 6] = 0x20;  // picture width 8199
    CHECK_EQ(decode(wide, sizeof(wide), sizeof(wide), &o), GD_ERROR);
}

void test_picture(void)
{
    test_fit();
    test_scale();
    test_dither();
    test_gif();
    test_gif_decode();
}
