// SPDX-License-Identifier: GPL-3.0-or-later
// Text for the web proxy: decoding a page's bytes (UTF-8, Latin-1 or
// Windows-1252) to Unicode code points, and code points to Windows-1252,
// the character set Palm browsers show. Pure C, host tested.
#ifndef CHARSET_H
#define CHARSET_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
    CS_AUTO,    // not declared: UTF-8, with bytes that aren't UTF-8 taken as Windows-1252
    CS_UTF8,    // the same decoding as AUTO
    CS_1252,    // Windows-1252, also used for Latin-1 and ASCII as browsers do
} cs_kind;

// A charset name from a header or meta tag (case and spaces ignored).
// Names it doesn't know give CS_AUTO.
cs_kind cs_from_name(const char *name, size_t len);

// Streaming decoder: a UTF-8 sequence may be split across calls.
typedef struct {
    cs_kind kind;
    uint8_t buf[4];
    uint8_t have, need;
} cs_dec;

void cs_dec_init(cs_dec *d, cs_kind kind);
// Feeds one byte; writes 0 to 4 code points to out and returns how many.
int cs_dec_byte(cs_dec *d, uint8_t b, uint32_t out[4]);
// Bytes left from a cut sequence, as Windows-1252.
int cs_dec_flush(cs_dec *d, uint32_t out[4]);

// What a Windows-1252 byte stands for.
uint32_t cs_1252_to_cp(uint8_t b);

// A code point as Windows-1252: the same character, or the nearest one
// (dashes, quotes, accented letters without their accent), or '?'. Writes
// 0 to 3 bytes (0 for characters that show nothing, like zero-width
// spaces) and returns how many.
size_t cs_to_1252(uint32_t cp, char out[3]);

// A code point as UTF-8, 1 to 4 bytes.
size_t cs_utf8(uint32_t cp, char out[4]);

#endif
