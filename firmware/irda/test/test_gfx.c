// SPDX-License-Identifier: GPL-3.0-or-later
// gfx.c: pixels and clipping at the edges, lines and boxes, bitmaps, text
// width and drawing.
#include <string.h>
#include "check.h"
#include "gfx.h"
#include "gfx_icons.h"

static int count_lit(void)
{
    int n = 0;
    for (int y = 0; y < GFX_H; y++) {
        for (int x = 0; x < GFX_W; x++) {
            n += gfx_get(x, y);
        }
    }
    return n;
}

static void test_pixels(void)
{
    gfx_unclip();
    gfx_clear();
    gfx_pixel(0, 0, GFX_ON);
    gfx_pixel(127, 63, GFX_ON);
    CHECK_EQ(gfx_fb[0], 0x01);
    CHECK_EQ(gfx_fb[7 * 128 + 127], 0x80);
    CHECK(gfx_get(0, 0) && gfx_get(127, 63));
    // Off the screen: nothing drawn, nothing read, no memory touched.
    gfx_pixel(-1, 0, GFX_ON);
    gfx_pixel(128, 5, GFX_ON);
    gfx_pixel(5, 64, GFX_ON);
    gfx_pixel(5, -1, GFX_ON);
    CHECK_EQ(count_lit(), 2);
    CHECK(!gfx_get(-1, 0) && !gfx_get(128, 0) && !gfx_get(0, 64));
    gfx_pixel(0, 0, GFX_XOR);
    CHECK(!gfx_get(0, 0));
    gfx_pixel(127, 63, GFX_OFF);
    CHECK_EQ(count_lit(), 0);
}

static void test_shapes(void)
{
    gfx_clear();
    gfx_hline(-10, 3, 20, GFX_ON);          // cut at the left edge
    CHECK_EQ(count_lit(), 10);
    CHECK(gfx_get(0, 3) && gfx_get(9, 3) && !gfx_get(10, 3));
    gfx_clear();
    gfx_vline(127, 60, 10, GFX_ON);         // cut at the bottom
    CHECK_EQ(count_lit(), 4);
    gfx_clear();
    gfx_rect(0, 0, 10, 5, GFX_ON);
    CHECK_EQ(count_lit(), 2 * 10 + 2 * 3);
    CHECK(!gfx_get(1, 1));
    gfx_clear();
    gfx_fill(120, 60, 20, 20, GFX_ON);      // cut at both edges
    CHECK_EQ(count_lit(), 8 * 4);
    gfx_invert(0, 0, GFX_W, GFX_H);
    CHECK_EQ(count_lit(), GFX_W * GFX_H - 32);
    gfx_clear();
    gfx_line(0, 0, 7, 7, GFX_ON);
    CHECK_EQ(count_lit(), 8);
    CHECK(gfx_get(3, 3) && gfx_get(7, 7));
    gfx_clear();
    gfx_line(10, 2, 0, 5, GFX_ON);          // backwards, shallow
    CHECK_EQ(count_lit(), 11);
    CHECK(gfx_get(10, 2) && gfx_get(0, 5));
    // Rounded: the corners are cut, the sides are whole.
    gfx_clear();
    gfx_round_fill(0, 0, 20, 10, 3, GFX_ON);
    CHECK(!gfx_get(0, 0) && !gfx_get(19, 9) && gfx_get(10, 5) && gfx_get(0, 5));
    gfx_clear();
    gfx_round_rect(0, 0, 20, 10, 3, GFX_ON);
    CHECK(!gfx_get(0, 0) && gfx_get(0, 5) && gfx_get(19, 5) && gfx_get(10, 0) &&
          gfx_get(10, 9) && !gfx_get(10, 5));
    // A radius too big for the box is cut to fit.
    gfx_clear();
    gfx_round_fill(0, 0, 4, 4, 10, GFX_ON);
    CHECK(gfx_get(1, 1) && gfx_get(2, 2));
}

static void test_clip(void)
{
    gfx_clear();
    gfx_clip(10, 10, 5, 5);
    gfx_fill(0, 0, GFX_W, GFX_H, GFX_ON);
    CHECK_EQ(count_lit(), 25);
    CHECK(gfx_get(10, 10) && gfx_get(14, 14) && !gfx_get(15, 14) && !gfx_get(9, 10));
    gfx_text(0, 10, &gfx_font_small, "MMMMMMMMMM", GFX_OFF);
    CHECK_EQ(count_lit() < 25, 1);
    // A clip past the screen stays on the screen.
    gfx_clear();
    gfx_clip(120, 60, 50, 50);
    gfx_fill(0, 0, 200, 200, GFX_ON);
    CHECK_EQ(count_lit(), 8 * 4);
    gfx_unclip();
    gfx_fill(0, 0, 1, 1, GFX_ON);
    CHECK(gfx_get(0, 0));
}

static void test_bitmap(void)
{
    // 10x3: bytes per row are 2, bit 7 on the left.
    static const uint8_t bits[] = {
        0x80, 0x40,     // x 0 and x 9
        0xFF, 0xC0,     // all ten
        0x00, 0x00,
    };
    gfx_clear();
    gfx_bitmap(0, 0, 10, 3, bits, GFX_ON, false);
    CHECK_EQ(count_lit(), 12);
    CHECK(gfx_get(0, 0) && gfx_get(9, 0) && !gfx_get(1, 0) && gfx_get(5, 1) && !gfx_get(10, 1));
    // Opaque in OFF over a lit area: lit bits go dark, the rest lit.
    gfx_fill(0, 0, 10, 3, GFX_ON);
    gfx_bitmap(0, 0, 10, 3, bits, GFX_OFF, true);
    CHECK(!gfx_get(0, 0) && gfx_get(1, 0) && !gfx_get(4, 1) && gfx_get(4, 2));
    CHECK_EQ(count_lit(), 30 - 12);
    // Transparent leaves the 0 bits alone.
    gfx_clear();
    gfx_fill(0, 2, 10, 1, GFX_ON);
    gfx_bitmap(0, 0, 10, 3, bits, GFX_ON, false);
    CHECK_EQ(count_lit(), 22);
    // XOR toggles, and cut at the right edge.
    gfx_clear();
    gfx_bitmap(122, 0, 10, 3, bits, GFX_XOR, true);
    CHECK_EQ(count_lit(), 1 + 6);
    gfx_bitmap(122, 0, 10, 3, bits, GFX_XOR, false);
    CHECK_EQ(count_lit(), 0);
    // Icons are the size the header says.
    CHECK_EQ(icon_wifi[4]->w, 8);
    CHECK_EQ(icon_wifi[4]->h, 8);
    CHECK_EQ(icon_ir_wave[2]->w, 12);
    CHECK_EQ(icon_up.w, 5);
    gfx_clear();
    gfx_draw_icon(0, 0, &icon_check, GFX_ON);
    CHECK(count_lit() > 5);
}

static void test_text(void)
{
    const gfx_font *s = &gfx_font_small;
    CHECK_EQ(gfx_text_width(s, ""), 0);
    CHECK_EQ(gfx_text_width(s, "A"), 5);
    CHECK_EQ(gfx_text_width(s, "Hello"), 5 * 6 - 1);
    CHECK_EQ(gfx_char_width(s, '\x01'), 5);      // shown as '?'
    CHECK_EQ(gfx_text_fit(s, "Hello world", 30), 5);
    CHECK_EQ(gfx_text_fit(s, "Hello", 29), 5);
    CHECK_EQ(gfx_text_fit(s, "Hello", 28), 4);

    // Small font text matches the 6x8 cell layout display.c had.
    gfx_clear();
    int x = gfx_text(6, 8, s, "A", GFX_ON);
    CHECK_EQ(x, 12);
    static const uint8_t a[5] = { 0x7E, 0x11, 0x11, 0x11, 0x7E };
    CHECK(memcmp(&gfx_fb[128 + 6], a, 5) == 0);
    CHECK_EQ(gfx_fb[128 + 11], 0);

    // Inverted text: dark glyph on a lit bar.
    gfx_clear();
    gfx_fill(0, 0, 30, 8, GFX_ON);
    gfx_text(0, 0, s, "A", GFX_OFF);
    CHECK_EQ(gfx_fb[0], (uint8_t)~0x7E);
    CHECK_EQ(gfx_fb[5], 0xFF);

    // Text cut at the right edge and with a negative x.
    gfx_clear();
    gfx_text(125, 0, s, "M", GFX_ON);
    CHECK(gfx_get(125, 1) && gfx_get(127, 3));
    gfx_clear();
    gfx_text(-3, 0, s, "M", GFX_ON);
    CHECK(gfx_get(0, 3) || gfx_get(1, 3));
    CHECK(!gfx_get(5, 3));

    // Heading font: proportional, i narrower than W.
    const gfx_font *h = &gfx_font_head;
    CHECK(gfx_char_width(h, 'i') < gfx_char_width(h, 'W'));
    CHECK(h->height >= 11 && h->height <= 16);
    CHECK_EQ(gfx_text_width(h, "ii"), 2 * gfx_char_width(h, 'i') + h->spacing);
    gfx_clear();
    gfx_text_right(GFX_W, 0, h, "Wi", GFX_ON);
    bool right_edge = false;
    for (int y = 0; y < h->height; y++) {
        right_edge = right_edge || gfx_get(127, y);
    }
    CHECK(right_edge);

    // Centred in a box: even space either side, or from the box's left
    // when it's wider.
    CHECK_EQ(gfx_text_centre_in(10, 0, 31, s, "AB", GFX_ON), 10 + (31 - 11) / 2);
    CHECK_EQ(gfx_text_centre_in(10, 0, 5, s, "AB", GFX_ON), 10);
    CHECK_EQ(gfx_text_centre_in(0, 0, 40, &gfx_font_digits, "12", GFX_ON), 8);
    gfx_clear();

    // Digits: fixed 12, no '?' so letters are blanks.
    const gfx_font *d = &gfx_font_digits;
    CHECK_EQ(gfx_text_width(d, "12:34"), 60);
    CHECK_EQ(gfx_char_width(d, 'A'), 12);
    gfx_clear();
    gfx_text(0, 0, d, "A", GFX_ON);
    CHECK_EQ(count_lit(), 0);
    gfx_text(0, 0, d, "8", GFX_ON);
    CHECK(count_lit() > 30);
    gfx_clear();
}

void test_gfx(void)
{
    test_pixels();
    test_shapes();
    test_clip();
    test_bitmap();
    test_text();
}
