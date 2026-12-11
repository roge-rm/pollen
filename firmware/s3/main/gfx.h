// SPDX-License-Identifier: GPL-3.0-or-later
// The 128x64 1-bit framebuffer and drawing on it: lines, boxes, bitmaps,
// text and QR codes. Pure C with no hardware, so the preview and the host
// tests use it too. display.c sends gfx_fb to the panel.
//
// One framebuffer, for one task only (the UI task on the device).
// Everything is clipped to the screen and to the rect set with gfx_clip.
#ifndef GFX_H_INCLUDED
#define GFX_H_INCLUDED

#include <stdbool.h>
#include <stdint.h>

#define GFX_W 128
#define GFX_H 64

// SSD1306 page order: 8 pages of 128 columns, bit 0 at the top of each.
extern uint8_t gfx_fb[GFX_W * GFX_H / 8];

typedef enum {
    GFX_OFF,
    GFX_ON,
    GFX_XOR,
} gfx_colour;

// A bitmap font. Glyphs are column-major, (height + 7) / 8 bytes a column,
// bit 0 at the top. A fixed font has width set and no widths or offsets.
typedef struct {
    uint8_t first;              // first character
    uint8_t count;
    uint8_t height;             // pixel rows
    uint8_t width;              // fixed fonts; 0 if widths is used
    uint8_t spacing;            // blank columns after each glyph
    const uint8_t *widths;      // proportional fonts, per glyph
    const uint16_t *offsets;    // ...and each glyph's start in bits
    const uint8_t *bits;
} gfx_font;

// 5x7 in a 6x8 cell, ASCII 32 to 126: 21 columns by 8 rows.
extern const gfx_font gfx_font_small;
// Proportional bold, about 8 wide and 12 high, ASCII 32 to 126.
extern const gfx_font gfx_font_head;
// 12 wide and about 20 high, space to ':' only (digits and + - . / % :).
extern const gfx_font gfx_font_digits;

// A 1-bit image: rows top first, (w + 7) / 8 bytes a row, bit 7 on the left.
typedef struct {
    uint8_t w, h;
    const uint8_t *bits;
} gfx_icon;

void gfx_clear(void);
// Drawing only lands inside this rect (and the screen) until gfx_unclip.
void gfx_clip(int x, int y, int w, int h);
void gfx_unclip(void);

void gfx_pixel(int x, int y, gfx_colour c);
// Lit or not; false off the screen.
bool gfx_get(int x, int y);
void gfx_hline(int x, int y, int w, gfx_colour c);
void gfx_vline(int x, int y, int h, gfx_colour c);
void gfx_line(int x0, int y0, int x1, int y1, gfx_colour c);
void gfx_rect(int x, int y, int w, int h, gfx_colour c);
void gfx_fill(int x, int y, int w, int h, gfx_colour c);
// Corners of radius r (cut to fit).
void gfx_round_rect(int x, int y, int w, int h, int r, gfx_colour c);
void gfx_round_fill(int x, int y, int w, int h, int r, gfx_colour c);
// Swaps every pixel in the rect.
void gfx_invert(int x, int y, int w, int h);

// Lit bits drawn in c. With opaque the other bits are drawn too, in the
// opposite colour (with GFX_XOR they are left alone).
void gfx_bitmap(int x, int y, int w, int h, const uint8_t *bits, gfx_colour c, bool opaque);
void gfx_draw_icon(int x, int y, const gfx_icon *icon, gfx_colour c);

// Draws s with its top left at x, y; only the glyphs' lit pixels, in c.
// Characters the font lacks show as '?', or a blank if it has none.
// Returns the x after the last glyph and its spacing.
int gfx_text(int x, int y, const gfx_font *f, const char *s, gfx_colour c);
// The first n bytes of s.
int gfx_text_n(int x, int y, const gfx_font *f, const char *s, int n, gfx_colour c);
// Width in pixels, without the spacing after the last glyph.
int gfx_text_width(const gfx_font *f, const char *s);
int gfx_char_width(const gfx_font *f, char ch);
// Text ending at x (right aligned), or centred on x.
void gfx_text_right(int x, int y, const gfx_font *f, const char *s, gfx_colour c);
void gfx_text_centre(int x, int y, const gfx_font *f, const char *s, gfx_colour c);
// Text centred in the w pixels from x, or from x if it's wider (clip it
// with gfx_clip if it mustn't run on). Returns the x it starts at.
int gfx_text_centre_in(int x, int y, int w, const gfx_font *f, const char *s, gfx_colour c);
// How many bytes of s fit in w pixels.
int gfx_text_fit(const gfx_font *f, const char *s, int w);

struct qr_code;
// The code with scale pixels a module and border modules of quiet zone,
// dark modules off and light ones lit (paper colours, which most phones
// read best).
void gfx_qr(int x, int y, int scale, int border, const struct qr_code *q);
// Width and height gfx_qr draws.
int gfx_qr_size(const struct qr_code *q, int scale, int border);

#endif
