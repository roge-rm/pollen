// SPDX-License-Identifier: GPL-3.0-or-later
// A streaming GIF decoder for the first picture in a file: bytes go in as
// they come and rows of palette indices come out. Interlaced pictures
// give their rows in the file's order, each with its own y. Pure C, host
// tested.
#ifndef GIFDEC_H
#define GIFDEC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define GD_MAX 4096         // widest row taken

typedef enum { GD_MORE, GD_DONE, GD_ERROR } gd_status;

typedef struct gdec gdec;
// The first picture's size, once its palette is known. Return false to
// stop there (gd_feed then gives GD_ERROR).
typedef bool (*gd_start_fn)(void *user, const gdec *d, int w, int h, bool interlaced);
typedef void (*gd_row_fn)(void *user, int y, const uint8_t *idx, int w);

// About 18 KB: give it a home in PSRAM on the device.
struct gdec {
    gd_start_fn start;
    gd_row_fn row;
    void *user;
    // Of the first picture; colours past ncolours are black.
    uint8_t palette[256 * 3];
    int ncolours;
    int transparent;        // palette index, -1 if none
    int w, h;
    bool interlaced;
    // Parser.
    uint8_t state;
    uint8_t hold[16];
    int need, got;
    int pal_left;
    uint8_t label;          // extension being skipped
    int sub;                // sub-blocks seen in this extension
    bool lct;
    // LZW.
    int min_bits, bits, next, prev, first;
    uint32_t acc;
    int nacc;
    uint16_t prefix[4096];
    uint8_t suffix[4096];
    uint8_t stack[4097];
    // Rows.
    uint8_t line[GD_MAX];
    int x, rows, pass, y;
};

void gd_init(gdec *d, gd_start_fn start, gd_row_fn row, void *user);
gd_status gd_feed(gdec *d, const uint8_t *data, size_t n);

#endif
