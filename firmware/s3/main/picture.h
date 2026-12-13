// SPDX-License-Identifier: GPL-3.0-or-later
// The web proxy's pictures: reads a JPEG, PNG or GIF as it comes and
// turns it into a small dithered GIF for the PDA. JPEGs go through
// esp_jpeg's TJpgDec, shrunk by 1/2, 1/4 or 1/8 while decoding; PNGs
// through pngle; GIFs through gifdec.h, first frame only. Then picscale.h
// shrinks it to the picture width, picdither.h dithers it and gifenc.h
// writes it. Transparent parts come out white.
//
// Builds on the device and the PC (preview/proxy.c). On the device the
// big buffers go in PSRAM; one conversion needs up to about 2.5 MB of it
// for an interlaced picture, a few hundred KB otherwise.
#ifndef PICTURE_H
#define PICTURE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PIC_BYTES_MAX (4 * 1024 * 1024)     // biggest source file taken

typedef enum {
    PIC_GREY,               // 16 greys
    PIC_COLOUR,             // the 216 web colours
} pic_colours;

typedef enum {
    PIC_OK,
    PIC_UNKNOWN,            // not a JPEG, PNG or GIF (WebP, SVG, ...)
    PIC_TOO_BIG,            // over PIC_BYTES_MAX, or over 4096 px a side
    PIC_UNSUPPORTED,        // a kind it can't decode, such as a progressive JPEG
    PIC_BAD,                // broken
    PIC_NOMEM,
    PIC_READ,               // the source couldn't be read to the end
} pic_result;

// Source bytes: >0 read, 0 at the end, <0 for an error.
typedef int (*pic_read_fn)(void *user, uint8_t *buf, size_t n);

typedef struct {
    pic_colours colours;
    int width;              // 160 or 320; smaller pictures keep their size
} pic_options;

typedef struct {
    uint8_t *gif;           // free with pic_free
    size_t len;
    int w, h;               // of the GIF
    int src_w, src_h;       // of the source, 0 if not known
    const char *kind;       // "JPEG", "PNG", "GIF" or "?"
} pic_out;

pic_result pic_convert(pic_read_fn read, void *user, const pic_options *opt, pic_out *out);
void pic_free(pic_out *out);
const char *pic_result_text(pic_result r);

// A 1 x 1 transparent GIF: what the PDA gets for a picture that can't be
// shown, which a browser shows as nothing.
extern const uint8_t pic_blank_gif[];
extern const size_t pic_blank_gif_len;

#endif
