// SPDX-License-Identifier: GPL-3.0-or-later
// The screensaver: pure animation state stepped by milliseconds and drawn
// into gfx_fb, so the preview and the host tests run it as the device does.
// Every style keeps its pixels moving against OLED burn-in; nothing stays
// put for more than a few seconds.
//
// Owned by one task (the UI task on the device).
#ifndef SAVER_H
#define SAVER_H

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

// Styles, as saved in NVS `saver`.
enum {
    SAVER_OFF,
    SAVER_POLLEN,       // drifting grains, a clock now and then
    SAVER_CLOCK,        // the big clock bouncing off the edges
    SAVER_WAVES,        // rings from the IR icon, the clock under it
    SAVER_STYLES,
};
#define SAVER_DEFAULT SAVER_POLLEN

// About 16 frames a second.
#define SAVER_FRAME_MS 60

#define SAVER_DOTS 32

// Event icons shown moving with the saver.
#define SAVER_EV_BEAM   1       // a beam in or out
#define SAVER_EV_CALL   2       // a dial-up call to the internet
#define SAVER_EV_BBS    4       // ...to a BBS
#define SAVER_EV_UNREAD 8       // a received file not looked at yet

typedef struct {
    int32_t x, y;               // 16.16 pixels, top left
    int32_t rise;               // 16.16 pixels a second upward
    int32_t drift;              // share of the breeze, 256 is all of it
    uint16_t phase;             // wobble, a full turn is 65536
    uint16_t spin;              // ...turned a second
    uint8_t amp;                // wobble in pixels
    uint8_t big;                // 2x2 grain, else one pixel
    uint8_t mode;               // drifting, falling or landed
    uint32_t until;             // landed until this time
} saver_dot;

typedef struct saver {
    uint8_t style;
    uint32_t rng;               // xorshift32 state
    uint32_t t;                 // ms since the saver started
    uint32_t landings;          // counts grains landing, for the LED

    // Pollen.
    saver_dot dot[SAVER_DOTS];
    uint32_t land_at;           // when the next grain starts to fall
    uint32_t clock_at, clock_until;
    int16_t clock_x, clock_y;

    // Clock, and the event icons on Pollen: bouncing, 16.16.
    int32_t bx, by, bvx, bvy;

    // Waves: the icon and clock group's centre and where it's heading.
    int32_t gx, gy, tx, ty;
} saver;

// Starts style (SAVER_POLLEN to SAVER_WAVES) from seed; the same seed and
// steps give the same frames.
void saver_init(saver *s, uint8_t style, uint32_t seed);
// Moves on by ms.
void saver_step(saver *s, uint32_t ms);
// Clears gfx_fb and draws a frame. now is local time; a year before 2020
// is a clock not set: Pollen and Waves leave it out, Clock shows --:--.
// events is SAVER_EV_* bits.
void saver_draw(const saver *s, const struct tm *now, unsigned events);

const char *saver_style_name(uint8_t style);
// Off, Pollen, Clock, Waves, Off...
uint8_t saver_style_next(uint8_t style);

// Bounds, for the tests: the clock's box on Clock, the group's on Waves.
void saver_box(const saver *s, int *x, int *y, int *w, int *h);

#endif
