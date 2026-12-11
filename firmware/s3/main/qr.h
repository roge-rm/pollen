// SPDX-License-Identifier: GPL-3.0-or-later
// QR code encoder: byte or alphanumeric mode, versions 1 to 4 (21 to 33
// modules), error correction L or M. Enough for a short URL or Wi-Fi details. Pure C with
// no allocation; gfx_qr draws one.
#ifndef QR_H
#define QR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define QR_VERSION_MAX 4
#define QR_SIZE_MAX (17 + 4 * QR_VERSION_MAX)
#define QR_ROW_BYTES ((QR_SIZE_MAX + 7) / 8)

typedef enum {
    QR_ECC_L,       // about 7% can be lost
    QR_ECC_M,       // about 15%
} qr_ecc;

typedef struct qr_code {
    uint8_t version;
    uint8_t size;               // modules a side, 17 + 4 * version
    uint8_t mask;
    qr_ecc ecc;
    uint8_t dark[QR_SIZE_MAX][QR_ROW_BYTES];   // bit 7 of byte 0 is x 0
} qr_code;

// Encodes len bytes in the smallest version that holds them, with the mask
// that scores best (or mask 0 to 7 if mask isn't -1). Text of only 0-9, A-Z,
// space and $%*+-./: goes in alphanumeric mode, which holds more: an upper
// case URL like HTTP://192.168.100.200/ fits version 1. False if it doesn't
// fit version 4: 78 bytes with L, 62 with M (114 and 90 alphanumeric).
bool qr_encode(qr_code *q, const uint8_t *data, size_t len, qr_ecc ecc, int mask);
// A module, x across and y down; false outside the code.
bool qr_dark(const qr_code *q, int x, int y);

// For the tests: the 15 format bits for an ECC level and mask, and the
// Reed-Solomon check bytes (n of them, up to 30) for a block.
uint16_t qr_format_bits(qr_ecc ecc, int mask);
void qr_rs(const uint8_t *data, int len, int n, uint8_t *out);

#endif
