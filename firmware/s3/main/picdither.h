// SPDX-License-Identifier: GPL-3.0-or-later
// Palettes for the web proxy's pictures, 16 greys or the 216 web colours,
// and Floyd-Steinberg dithering into them a row at a time. Pure C, host
// tested.
#ifndef PICDITHER_H
#define PICDITHER_H

#include <stdbool.h>
#include <stdint.h>
#include "picscale.h"

typedef enum {
    PD_GREY,                // 16 greys, 0 to 255 in steps of 17
    PD_COLOUR,              // the web colours: 6 levels of each, 0 to 255 in steps of 51
} pd_palette;

// The palette as RGB triples; returns how many colours (16 or 216).
int pd_colours(pd_palette p, uint8_t rgb[256 * 3]);

typedef struct {
    pd_palette pal;
    int w;
    // Error carried to this row and the next, x16, with a pixel spare at
    // each end.
    int16_t err[2][(PIC_OUT_MAX + 2) * 3];
    int cur;
} pdither;

void pd_init(pdither *d, pd_palette pal, int w);
// One row of w RGB pixels into w palette indices.
void pd_row(pdither *d, const uint8_t *rgb, uint8_t *idx);

#endif
