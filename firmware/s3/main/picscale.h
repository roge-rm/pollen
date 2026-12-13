// SPDX-License-Identifier: GPL-3.0-or-later
// Picture sizes and a box filter that shrinks a picture a row at a time,
// for the web proxy's pictures. Pure C, host tested.
#ifndef PICSCALE_H
#define PICSCALE_H

#include <stdbool.h>
#include <stdint.h>

#define PIC_OUT_MAX 320     // widest picture sent to the PDA
#define PIC_SRC_MAX 4096    // widest or tallest picture taken

// The size a w x h picture goes out at for a picture width of max: never
// wider than max and never bigger than it was, height in proportion and
// at least 1. False if w or h is 0.
bool pic_fit(int w, int h, int max, int *ow, int *oh);

// Takes source rows of 24-bit RGB from the top down and gives each output
// row once it's complete. Every source pixel counts in proportion to how
// much of each output pixel it covers.
typedef void (*ps_row_fn)(void *user, int y, const uint8_t *rgb);

typedef struct {
    int sw, sh, dw, dh;
    int sy;                 // next source row
    int dy;                 // output row being filled
    ps_row_fn out;
    void *user;
    uint32_t hsum[PIC_OUT_MAX * 3];     // scratch for across()
    uint16_t hrow[PIC_OUT_MAX * 3];     // a source row shrunk across, x16
    uint32_t acc[PIC_OUT_MAX * 3];      // weighted sum of hrows for row dy
    uint8_t row[PIC_OUT_MAX * 3];
} pscale;

// False if the sizes don't make sense (dw over PIC_OUT_MAX, or growing).
bool pscale_init(pscale *s, int sw, int sh, int dw, int dh, ps_row_fn out, void *user);
// sw pixels of RGB. Rows past sh are ignored.
void pscale_row(pscale *s, const uint8_t *rgb);

#endif
