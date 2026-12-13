// SPDX-License-Identifier: GPL-3.0-or-later
// A small GIF encoder: one picture, a global palette, LZW codes up to 12
// bits, no transparency. Pixels go in a row or a few at a time and the
// file comes out through a callback. Pure C, host tested.
#ifndef GIFENC_H
#define GIFENC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define GE_HASH 8192        // a power of two over 4096

typedef void (*ge_out_fn)(void *user, const uint8_t *data, size_t n);

// About 50 KB: give it a home in PSRAM on the device.
typedef struct {
    ge_out_fn out;
    void *user;
    int min_bits;           // LZW minimum code size
    int bits;               // current code size
    int next;               // next free code
    int prefix;             // code for the string so far, -1 at the start
    uint32_t acc;           // bits waiting to go out
    int nacc;
    uint8_t blk[256];       // data sub-block being filled, length first
    uint32_t keys[GE_HASH]; // (prefix << 8 | pixel) + 1, 0 if empty
    uint16_t codes[GE_HASH];
} genc;

// Writes the header, palette (ncolours RGB triples, padded to a power of
// two) and image descriptor. False if a size or ncolours doesn't fit.
bool ge_begin(genc *g, int w, int h, const uint8_t *rgb, int ncolours, ge_out_fn out, void *user);
// n palette indices, below ncolours.
void ge_pixels(genc *g, const uint8_t *idx, size_t n);
// After all w x h pixels: the last codes and the trailer.
void ge_end(genc *g);

#endif
