// SPDX-License-Identifier: GPL-3.0-or-later
// See saver.h. Positions are 16.16 fixed point pixels and speeds pixels a
// second, so a frame's step is v * ms / 1000. Steps are cut to at most
// STEP_MS so a late frame doesn't throw a grain across the screen.
#include "saver.h"
#include <stdio.h>
#include <string.h>
#include "gfx.h"
#include "gfx_icons.h"

#define FIX 65536
#define STEP_MS 50
#define W GFX_W
#define H GFX_H

#define HF (&gfx_font_head)
#define DF (&gfx_font_digits)
#define SF (&gfx_font_small)

// Pollen: a grain falls at FALL_PX_S, sits LANDED_MS, and one starts every
// LAND_MS to LAND_MS + LAND_VAR_MS. The clock shows for CLOCK_SHOW_MS every
// CLOCK_GAP_MS to CLOCK_GAP_MS + CLOCK_VAR_MS.
#define FALL_PX_S 6
#define LANDED_MS 4000
#define LAND_MS 20000
#define LAND_VAR_MS 20000
#define CLOCK_SHOW_MS 4000
#define CLOCK_GAP_MS 12000
#define CLOCK_VAR_MS 8000
// The breeze swings between about -1.25 and 2.75 pixels a second.
#define BREEZE_MS 47000

enum { DRIFT, FALL, LANDED };

// The event icons' row, widest case, for bouncing it on Pollen.
#define EV_W 34
#define EV_H 8

// Waves: the group of icon, clock and event icons, and the rings.
#define GROUP_W 34
#define GROUP_H 29
#define GROUP_SPEED (FIX / 2)        // half a pixel a second
#define RING_MS 1600
#define RING_PX_S 12
#define RING_START 6
#define RING_MAX 80

static const int16_t quarter[65] = {
    0, 6, 13, 19, 25, 31, 38, 44, 50, 56, 62, 68, 74, 80, 86, 92, 98, 104, 109, 115, 121, 126,
    132, 137, 142, 147, 152, 157, 162, 167, 172, 177, 181, 185, 190, 194, 198, 202, 206, 209, 213,
    216, 220, 223, 226, 229, 231, 234, 237, 239, 241, 243, 245, 247, 248, 250, 251, 252, 253, 254,
    255, 255, 256, 256, 256,
};

// Sine of a 16-bit phase (65536 a turn), -256 to 256.
static int isin(uint32_t phase)
{
    unsigned i = (phase >> 8) & 255;
    unsigned q = i >> 6, k = i & 63;
    switch (q) {
    case 0: return quarter[k];
    case 1: return quarter[64 - k];
    case 2: return -quarter[k];
    default: return -quarter[64 - k];
    }
}

static uint32_t next(saver *s)
{
    uint32_t x = s->rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    s->rng = x;
    return x;
}

// 0 to n - 1.
static int32_t rnd(saver *s, int32_t n)
{
    return n > 0 ? (int32_t)((next(s) >> 8) % (uint32_t)n) : 0;
}

static int32_t move(int32_t v, uint32_t ms)
{
    return (int32_t)((int64_t)v * ms / 1000);
}

static int clock_w(const gfx_font *f)
{
    return gfx_text_width(f, "00:00");
}

const char *saver_style_name(uint8_t style)
{
    static const char *n[SAVER_STYLES] = {"Off", "Pollen", "Clock", "Waves"};
    return n[style < SAVER_STYLES ? style : SAVER_DEFAULT];
}

uint8_t saver_style_next(uint8_t style)
{
    return style < SAVER_STYLES ? (uint8_t)((style + 1) % SAVER_STYLES) : SAVER_DEFAULT;
}

// --- Pollen ---

static void new_dot(saver *s, saver_dot *d, int32_t y)
{
    d->x = rnd(s, W) * FIX;
    d->y = y;
    d->rise = 2 * FIX + rnd(s, 3 * FIX);
    d->drift = 180 + rnd(s, 150);
    d->phase = (uint16_t)rnd(s, 65536);
    d->spin = (uint16_t)(65536 / (3 + rnd(s, 5)));
    d->amp = (uint8_t)rnd(s, 3);
    d->big = rnd(s, 4) == 0;
    d->mode = DRIFT;
}

static int dot_size(const saver_dot *d)
{
    return d->big ? 2 : 1;
}

// The breeze at time t, 16.16 pixels a second.
static int32_t breeze(uint32_t t)
{
    uint32_t phase = (uint32_t)((uint64_t)t * 65536 / BREEZE_MS);
    return FIX * 3 / 4 + isin(phase) * (2 * FIX / 256);
}

static void wrap_x(int32_t *x)
{
    while (*x < 0) {
        *x += W * FIX;
    }
    while (*x >= W * FIX) {
        *x -= W * FIX;
    }
}

// Picks a drifting grain in the upper part to fall.
static void start_landing(saver *s)
{
    int start = rnd(s, SAVER_DOTS);
    for (int i = 0; i < SAVER_DOTS; i++) {
        saver_dot *d = &s->dot[(start + i) % SAVER_DOTS];
        int y = d->y / FIX;
        if (d->mode == DRIFT && y >= 8 && y <= 40) {
            d->mode = FALL;
            return;
        }
    }
}

static void step_pollen(saver *s, uint32_t ms)
{
    int32_t wind = breeze(s->t);
    for (int i = 0; i < SAVER_DOTS; i++) {
        saver_dot *d = &s->dot[i];
        int32_t push = (int32_t)((int64_t)wind * d->drift / 256);
        if (d->mode == LANDED) {
            if ((int32_t)(s->t - d->until) >= 0) {
                d->mode = DRIFT;
            }
            continue;
        }
        d->phase = (uint16_t)(d->phase + d->spin * ms / 1000);
        if (d->mode == FALL) {
            d->x += move(push / 2, ms);
            d->y += move(FALL_PX_S * FIX, ms);
            int32_t bottom = (H - dot_size(d)) * FIX;
            if (d->y >= bottom) {
                d->y = bottom;
                d->mode = LANDED;
                d->until = s->t + LANDED_MS;
                s->landings++;
            }
        } else {
            d->x += move(push, ms);
            d->y -= move(d->rise, ms);
            if (d->y < -2 * FIX) {
                new_dot(s, d, (H + 1) * FIX);
            }
        }
        wrap_x(&d->x);
    }
    if ((int32_t)(s->t - s->land_at) >= 0) {
        start_landing(s);
        s->land_at = s->t + LAND_MS + (uint32_t)rnd(s, LAND_VAR_MS);
    }
    if ((int32_t)(s->t - s->clock_at) >= 0) {
        int cw = clock_w(HF);
        s->clock_x = (int16_t)(3 + rnd(s, W - cw - 6));
        s->clock_y = (int16_t)(3 + rnd(s, H - HF->height - 6));
        s->clock_until = s->t + CLOCK_SHOW_MS;
        s->clock_at = s->clock_until + CLOCK_GAP_MS + (uint32_t)rnd(s, CLOCK_VAR_MS);
    }
}

// --- Bouncing: the clock, and the icons on Pollen ---

static void bounce_axis(int32_t *p, int32_t *v, int32_t max, uint32_t ms)
{
    *p += move(*v, ms);
    if (*p < 0) {
        *p = -*p;
        *v = -*v;
    }
    if (*p > max) {
        *p = 2 * max - *p;
        *v = -*v;
    }
    if (*p < 0) {
        *p = 0;
    }
}

static void bounce_box(const saver *s, int *w, int *h)
{
    if (s->style == SAVER_CLOCK) {
        *w = clock_w(DF);
        *h = DF->height + 2 + EV_H;      // room for the icons under it
    } else {
        *w = EV_W;
        *h = EV_H;
    }
}

static void step_bounce(saver *s, uint32_t ms)
{
    int w, h;
    bounce_box(s, &w, &h);
    bounce_axis(&s->bx, &s->bvx, (W - w) * FIX, ms);
    bounce_axis(&s->by, &s->bvy, (H - h) * FIX, ms);
}

// --- Waves ---

static void wave_target(saver *s)
{
    s->tx = (GROUP_W / 2 + 2 + rnd(s, W - GROUP_W - 4)) * FIX;
    s->ty = (GROUP_H / 2 + 1 + rnd(s, H - GROUP_H - 2)) * FIX;
}

static uint64_t isqrt(uint64_t v)
{
    uint64_t r = 0, bit = (uint64_t)1 << 62;
    while (bit > v) {
        bit >>= 2;
    }
    while (bit) {
        if (v >= r + bit) {
            v -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return r;
}

// Heads for the target at GROUP_SPEED, then picks another, so the group
// never rests.
static void step_waves(saver *s, uint32_t ms)
{
    int64_t dx = s->tx - s->gx, dy = s->ty - s->gy;
    int64_t len = (int64_t)isqrt((uint64_t)(dx * dx + dy * dy));
    int64_t step = move(GROUP_SPEED, ms);
    if (len <= step) {
        s->gx = s->tx;
        s->gy = s->ty;
        wave_target(s);
        return;
    }
    s->gx += (int32_t)(dx * step / len);
    s->gy += (int32_t)(dy * step / len);
}

// --- Setup and steps ---

void saver_init(saver *s, uint8_t style, uint32_t seed)
{
    memset(s, 0, sizeof(*s));
    s->style = style > SAVER_OFF && style < SAVER_STYLES ? style : SAVER_DEFAULT;
    s->rng = seed ? seed : 0x9E3779B9u;
    for (int i = 0; i < 8; i++) {
        next(s);
    }
    for (int i = 0; i < SAVER_DOTS; i++) {
        new_dot(s, &s->dot[i], rnd(s, H) * FIX);
    }
    s->land_at = 8000 + (uint32_t)rnd(s, 10000);
    s->clock_at = 3000 + (uint32_t)rnd(s, 4000);
    int w, h;
    bounce_box(s, &w, &h);
    s->bx = rnd(s, W - w) * FIX;
    s->by = rnd(s, H - h) * FIX;
    int32_t sx = s->style == SAVER_CLOCK ? 5 * FIX + rnd(s, 2 * FIX) : 3 * FIX;
    int32_t sy = s->style == SAVER_CLOCK ? 3 * FIX + rnd(s, FIX) : 2 * FIX;
    s->bvx = rnd(s, 2) ? sx : -sx;
    s->bvy = rnd(s, 2) ? sy : -sy;
    wave_target(s);
    s->gx = s->tx;
    s->gy = s->ty;
    wave_target(s);
}

void saver_step(saver *s, uint32_t ms)
{
    if (ms > 1000) {
        ms = 1000;
    }
    while (ms) {
        uint32_t d = ms > STEP_MS ? STEP_MS : ms;
        ms -= d;
        s->t += d;
        switch (s->style) {
        case SAVER_POLLEN:
            step_pollen(s, d);
            step_bounce(s, d);
            break;
        case SAVER_CLOCK:
            step_bounce(s, d);
            break;
        default:
            step_waves(s, d);
            break;
        }
    }
}

void saver_box(const saver *s, int *x, int *y, int *w, int *h)
{
    if (s->style == SAVER_WAVES) {
        *w = GROUP_W;
        *h = GROUP_H;
        *x = s->gx / FIX - GROUP_W / 2;
        *y = s->gy / FIX - GROUP_H / 2;
    } else {
        *w = clock_w(DF);
        *h = DF->height;
        *x = s->bx / FIX;
        *y = s->by / FIX;
    }
}

// --- Drawing ---

static bool clock_set(const struct tm *now)
{
    return now->tm_year >= 120;
}

static void fmt_clock(char *out, size_t size, const struct tm *now)
{
    if (clock_set(now)) {
        snprintf(out, size, "%02d:%02d", now->tm_hour % 24, now->tm_min % 60);
    } else {
        snprintf(out, size, "--:--");
    }
}

static int ev_icons(const saver *s, unsigned events, const gfx_icon **out)
{
    int n = 0;
    if (events & SAVER_EV_BEAM) {
        out[n++] = icon_ir_wave[s->t / 250 % 3];
    }
    if (events & SAVER_EV_BBS) {
        out[n++] = &icon_term;
    } else if (events & SAVER_EV_CALL) {
        out[n++] = &icon_globe;
    }
    if (events & SAVER_EV_UNREAD) {
        out[n++] = &icon_inbox;
    }
    return n;
}

// The event icons in a row centred on cx, top at y, held on screen, on a
// cleared box.
static void draw_events(const saver *s, int cx, int y, unsigned events)
{
    const gfx_icon *ic[3];
    int n = ev_icons(s, events, ic);
    if (!n) {
        return;
    }
    int w = -4;
    for (int i = 0; i < n; i++) {
        w += ic[i]->w + 4;
    }
    int x = cx - w / 2;
    x = x < 0 ? 0 : x > W - w ? W - w : x;
    y = y < 0 ? 0 : y > H - EV_H ? H - EV_H : y;
    gfx_fill(x - 1, y - 1, w + 2, EV_H + 2, GFX_OFF);
    for (int i = 0; i < n; i++) {
        gfx_draw_icon(x, y, ic[i], GFX_ON);
        x += ic[i]->w + 4;
    }
}

static void draw_pollen(const saver *s, const struct tm *now, unsigned events)
{
    for (int i = 0; i < SAVER_DOTS; i++) {
        const saver_dot *d = &s->dot[i];
        int x = d->x / FIX, y = d->y >> 16;
        if (d->mode != LANDED) {
            int sn = isin(d->phase);
            x += (d->amp * sn + (sn >= 0 ? 128 : -128)) / 256;
        }
        x = ((x % W) + W) % W;
        if (d->big) {
            gfx_fill(x, y, 2, 2, GFX_ON);
            if (x == W - 1) {
                gfx_fill(0, y, 1, 2, GFX_ON);
            }
        } else {
            gfx_pixel(x, y, GFX_ON);
        }
    }
    if ((int32_t)(s->t - s->clock_until) < 0 && clock_set(now)) {
        char c[8];
        fmt_clock(c, sizeof(c), now);
        int cw = gfx_text_width(HF, c);
        gfx_fill(s->clock_x - 2, s->clock_y - 2, cw + 4, HF->height + 3, GFX_OFF);
        gfx_text(s->clock_x, s->clock_y, HF, c, GFX_ON);
    }
    draw_events(s, s->bx / FIX + EV_W / 2, s->by / FIX, events);
}

static void draw_clock(const saver *s, const struct tm *now, unsigned events)
{
    char c[8];
    fmt_clock(c, sizeof(c), now);
    int x = s->bx / FIX, y = s->by / FIX;
    gfx_text(x, y, DF, c, GFX_ON);
    draw_events(s, x + clock_w(DF) / 2, y + DF->height + 2, events);
}

// A ring of radius r around cx, cy with every gap-th point lit, from the
// midpoint circle walk (the same spacing on each eighth).
static void ring(int cx, int cy, int r, int gap)
{
    int x = r, y = 0, err = 1 - r, i = 0;
    while (x >= y) {
        if (i % gap == 0) {
            gfx_pixel(cx + x, cy + y, GFX_ON);
            gfx_pixel(cx - x, cy + y, GFX_ON);
            gfx_pixel(cx + x, cy - y, GFX_ON);
            gfx_pixel(cx - x, cy - y, GFX_ON);
            gfx_pixel(cx + y, cy + x, GFX_ON);
            gfx_pixel(cx - y, cy + x, GFX_ON);
            gfx_pixel(cx + y, cy - x, GFX_ON);
            gfx_pixel(cx - y, cy - x, GFX_ON);
        }
        i++;
        y++;
        if (err < 0) {
            err += 2 * y + 1;
        } else {
            x--;
            err += 2 * (y - x) + 1;
        }
    }
}

static void draw_waves(const saver *s, const struct tm *now, unsigned events)
{
    int gx, gy, gw, gh;
    saver_box(s, &gx, &gy, &gw, &gh);
    int cx = gx + gw / 2, cy = gy + 4;
    // Rings thin out as they spread, so they fade on a 1-bit screen.
    uint32_t age = s->t % RING_MS;
    for (int k = 0; k < 8; k++, age += RING_MS) {
        int r = RING_START + (int)(age * RING_PX_S / 1000);
        if (r > RING_MAX) {
            break;
        }
        int gap = r < 14 ? 1 : r < 26 ? 2 : r < 40 ? 3 : r < 56 ? 4 : 6;
        ring(cx, cy, r, gap);
    }
    // The group on a cleared box over the rings.
    bool clk = clock_set(now);
    const gfx_icon *ic[3];
    bool evs = ev_icons(s, events, ic) > 0;
    int h = 8 + (clk ? 10 : 0) + (evs ? 11 : 0);
    gfx_fill(cx - 7, gy - 2, 14, 11, GFX_OFF);
    if (clk || evs) {
        gfx_fill(gx, gy + 9, gw, h - 8 + 1, GFX_OFF);
    }
    gfx_draw_icon(cx - 4, gy, &icon_ir, GFX_ON);
    int y = gy + 11;
    if (clk) {
        char c[8];
        fmt_clock(c, sizeof(c), now);
        gfx_text_centre(cx, y, SF, c, GFX_ON);
        y += 10;
    }
    draw_events(s, cx, y, events);
}

void saver_draw(const saver *s, const struct tm *now, unsigned events)
{
    gfx_unclip();
    gfx_clear();
    switch (s->style) {
    case SAVER_POLLEN: draw_pollen(s, now, events); break;
    case SAVER_CLOCK: draw_clock(s, now, events); break;
    default: draw_waves(s, now, events); break;
    }
}
