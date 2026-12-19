// SPDX-License-Identifier: GPL-3.0-or-later
// gzip bodies (RFC 1952) inflated as they come in, with miniz's tinfl:
// the header with its optional parts (extra field, name, comment, header
// CRC), the deflate data, then the CRC-32 and length checked. Fed in
// pieces of any size. Pure C, host tested.
#ifndef GUNZIP_H
#define GUNZIP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "miniz.h"

typedef void (*gz_out_fn)(void *user, const uint8_t *data, size_t n);

// About 44 KB with tinfl's state and its 32 KB dictionary: give it a home
// in PSRAM on the device.
typedef struct {
    tinfl_decompressor inf;
    uint8_t dict[TINFL_LZ_DICT_SIZE];
    size_t dict_ofs;
    gz_out_fn out;
    void *user;
    uint8_t state;
    uint8_t flags;
    uint8_t part[10];           // the fixed header, header CRC or trailer so far
    size_t pn;
    uint32_t skip;              // extra field bytes left
    uint32_t hcrc;              // CRC-32 of the header so far
    uint32_t crc, size;         // of the inflated bytes
    uint64_t in;                // compressed bytes taken
    const char *error;          // why it stopped, or NULL
} gz;

void gz_init(gz *z, gz_out_fn out, void *user);
// Takes n bytes of the gzip stream and calls out with what they inflate
// to. False once the stream is bad (error says why); bytes after its end
// are ignored.
bool gz_feed(gz *z, const uint8_t *data, size_t n);
// The whole stream came and its CRC-32 and length matched.
bool gz_done(const gz *z);

#endif
