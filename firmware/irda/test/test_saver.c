// SPDX-License-Identifier: GPL-3.0-or-later
// The screensaver (firmware/s3/main/saver.c): the same seed gives the same
// frames, everything stays on screen, and no pixel stays lit for long.
#include <string.h>
#include "check.h"
#include "gfx.h"
#include "saver.h"

#define FRAME 60

static struct tm clock_set(void)
{
    struct tm t;
    memset(&t, 0, sizeof(t));
    t.tm_year = 2026 - 1900;
    t.tm_mon = 11;
    t.tm_mday = 10;
    t.tm_hour = 21;
    t.tm_min = 4;
    return t;
}

static int lit_count(void)
{
    int n = 0;
    for (int i = 0; i < GFX_W * GFX_H / 8; i++) {
        n += __builtin_popcount(gfx_fb[i]);
    }
    return n;
}

static void same_seed(uint8_t style)
{
    static saver a, b;
    static uint8_t fa[GFX_W * GFX_H / 8];
    struct tm now = clock_set();
    saver_init(&a, style, 1234);
    saver_init(&b, style, 1234);
    bool all_same = true;
    for (int i = 0; i < 500; i++) {
        saver_step(&a, FRAME + i % 7);
        saver_step(&b, FRAME + i % 7);
        saver_draw(&a, &now, SAVER_EV_UNREAD);
        memcpy(fa, gfx_fb, sizeof(fa));
        saver_draw(&b, &now, SAVER_EV_UNREAD);
        all_same &= memcmp(fa, gfx_fb, sizeof(fa)) == 0;
    }
    CHECK(all_same);
    CHECK(memcmp(&a, &b, sizeof(a)) == 0);
    // Another seed, other frames.
    saver_init(&b, style, 99);
    saver_step(&b, 30000);
    saver_init(&a, style, 1234);
    saver_step(&a, 30000);
    saver_draw(&a, &now, 0);
    memcpy(fa, gfx_fb, sizeof(fa));
    saver_draw(&b, &now, 0);
    CHECK(memcmp(fa, gfx_fb, sizeof(fa)) != 0);
}

// Runs style for ms with events, checking the longest any pixel stays lit
// and that the frame is never empty. Returns the saver for more checks.
static void run(saver *s, uint8_t style, uint32_t seed, uint32_t ms, unsigned events,
                const struct tm *now, uint32_t *longest)
{
    static uint32_t on_since[GFX_W * GFX_H];
    memset(on_since, 0, sizeof(on_since));
    saver_init(s, style, seed);
    *longest = 0;
    bool never_empty = true;
    for (uint32_t t = FRAME; t <= ms; t += FRAME) {
        saver_step(s, FRAME);
        saver_draw(s, now, events);
        never_empty &= lit_count() > 0;
        for (int y = 0; y < GFX_H; y++) {
            for (int x = 0; x < GFX_W; x++) {
                uint32_t *o = &on_since[y * GFX_W + x];
                if (gfx_get(x, y)) {
                    if (!*o) {
                        *o = t;
                    } else if (t - *o > *longest) {
                        *longest = t - *o;
                    }
                } else {
                    *o = 0;
                }
            }
        }
    }
    CHECK(never_empty);
}

static void pollen(void)
{
    static saver s;
    struct tm now = clock_set();
    saver_init(&s, SAVER_POLLEN, 7);
    bool in_bounds = true;
    int clocks = 0;
    bool was_shown = false;
    uint32_t landed_seen = 0;
    bool landed_at_bottom = true;
    for (uint32_t t = 0; t < 600000; t += FRAME) {
        saver_step(&s, FRAME);
        for (int i = 0; i < SAVER_DOTS; i++) {
            const saver_dot *d = &s.dot[i];
            int x = d->x >> 16, y = d->y >> 16;
            in_bounds &= x >= 0 && x < GFX_W && y >= -3 && y <= GFX_H + 1;
            if (d->mode == 2) {
                landed_at_bottom &= y == GFX_H - (d->big ? 2 : 1);
            }
        }
        bool shown = (int32_t)(s.t - s.clock_until) < 0;
        if (shown && !was_shown) {
            clocks++;
            in_bounds &= s.clock_x >= 0 && s.clock_y >= 0 &&
                         s.clock_x + gfx_text_width(&gfx_font_head, "00:00") <= GFX_W &&
                         s.clock_y + gfx_font_head.height <= GFX_H;
        }
        was_shown = shown;
        if (s.landings != landed_seen) {
            landed_seen = s.landings;
        }
    }
    CHECK(in_bounds);
    CHECK(landed_at_bottom);
    // About every 16 to 24 s over 10 minutes, and a landing every 20 to 40.
    CHECK(clocks >= 22 && clocks <= 40);
    CHECK(s.landings >= 12 && s.landings <= 31);

    // Dots show, the clock only while it's up and only when it's set.
    saver_init(&s, SAVER_POLLEN, 7);
    saver_draw(&s, &now, 0);
    int dots = lit_count();
    CHECK(dots >= SAVER_DOTS / 2 && dots <= SAVER_DOTS * 4);
    while ((int32_t)(s.t - s.clock_until) >= 0) {
        saver_step(&s, FRAME);
    }
    saver_step(&s, FRAME);
    saver_draw(&s, &now, 0);
    CHECK(lit_count() > dots + 20);
    struct tm unset;
    memset(&unset, 0, sizeof(unset));
    unset.tm_year = 70;
    saver_draw(&s, &unset, 0);
    CHECK(lit_count() <= SAVER_DOTS * 4);
    // An event icon adds pixels.
    int before = lit_count();
    saver_draw(&s, &unset, SAVER_EV_CALL);
    CHECK(lit_count() > before);

    uint32_t longest;
    run(&s, SAVER_POLLEN, 3, 300000, SAVER_EV_UNREAD, &now, &longest);
    CHECK(longest < 60000);
}

static void clock_bounce(void)
{
    static saver s;
    struct tm now = clock_set();
    saver_init(&s, SAVER_CLOCK, 42);
    bool in_bounds = true, moves = true;
    int lx = -1, ly = -1;
    uint32_t still = 0, longest_still = 0;
    bool left = false, right = false, top = false, bottom = false;
    for (uint32_t t = 0; t < 1800000; t += FRAME) {
        saver_step(&s, FRAME);
        int x, y, w, h;
        saver_box(&s, &x, &y, &w, &h);
        in_bounds &= x >= 0 && y >= 0 && x + w <= GFX_W && y + h + 10 <= GFX_H;
        left |= x == 0;
        right |= x + w >= GFX_W - 1;
        top |= y == 0;
        bottom |= y + h + 10 >= GFX_H - 1;
        if (x == lx && y == ly) {
            still += FRAME;
            if (still > longest_still) longest_still = still;
        } else {
            still = 0;
        }
        lx = x;
        ly = y;
    }
    moves = longest_still < 1000;
    CHECK(in_bounds);
    CHECK(moves);
    CHECK(left && right && top && bottom);

    // --:-- with no clock, and the digits drawn.
    struct tm unset;
    memset(&unset, 0, sizeof(unset));
    saver_draw(&s, &unset, 0);
    int dashes = lit_count();
    saver_draw(&s, &now, 0);
    CHECK(dashes > 0 && lit_count() > dashes);

    uint32_t longest;
    run(&s, SAVER_CLOCK, 5, 300000, SAVER_EV_BEAM | SAVER_EV_UNREAD, &now, &longest);
    CHECK(longest < 60000);
}

static void waves(void)
{
    static saver s;
    struct tm now = clock_set();
    saver_init(&s, SAVER_WAVES, 11);
    bool in_bounds = true;
    int x0, y0, w, h;
    saver_box(&s, &x0, &y0, &w, &h);
    int minx = x0, maxx = x0, miny = y0, maxy = y0;
    bool moves_each_minute = true;
    int mx = x0, my = y0;
    for (uint32_t t = FRAME; t <= 1800000; t += FRAME) {
        saver_step(&s, FRAME);
        int x, y;
        saver_box(&s, &x, &y, &w, &h);
        in_bounds &= x >= 0 && y >= 0 && x + w <= GFX_W && y + h <= GFX_H;
        minx = x < minx ? x : minx;
        maxx = x > maxx ? x : maxx;
        miny = y < miny ? y : miny;
        maxy = y > maxy ? y : maxy;
        if (t % 60000 < FRAME) {
            int d = (x - mx) * (x - mx) + (y - my) * (y - my);
            moves_each_minute &= d >= 4;
            mx = x;
            my = y;
        }
    }
    CHECK(in_bounds);
    CHECK(moves_each_minute);
    // Wanders over most of the screen in half an hour.
    CHECK(maxx - minx >= 40 && maxy - miny >= 15);

    // Rings, the icon and the clock; no clock when it isn't set.
    saver_draw(&s, &now, 0);
    int with = lit_count();
    struct tm unset;
    memset(&unset, 0, sizeof(unset));
    saver_draw(&s, &unset, 0);
    CHECK(with > lit_count() && lit_count() > 20);

    uint32_t longest;
    run(&s, SAVER_WAVES, 8, 300000, SAVER_EV_CALL, &now, &longest);
    CHECK(longest < 60000);
}

void test_saver(void)
{
    same_seed(SAVER_POLLEN);
    same_seed(SAVER_CLOCK);
    same_seed(SAVER_WAVES);
    pollen();
    clock_bounce();
    waves();

    CHECK_EQ(saver_style_next(SAVER_OFF), SAVER_POLLEN);
    CHECK_EQ(saver_style_next(SAVER_WAVES), SAVER_OFF);
    CHECK_EQ(saver_style_next(77), SAVER_DEFAULT);
    CHECK(strcmp(saver_style_name(SAVER_CLOCK), "Clock") == 0);
    CHECK(strcmp(saver_style_name(SAVER_OFF), "Off") == 0);
    // An unknown style starts as the default.
    static saver s;
    saver_init(&s, 9, 1);
    CHECK_EQ(s.style, SAVER_DEFAULT);
}
