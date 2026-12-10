// SPDX-License-Identifier: GPL-3.0-or-later
// IrDA SIR framing: XBOFs, BOF, byte stuffing, FCS and EOF, as sent to and
// received from an MCP2122 style UART encoder.
#ifndef SIR_H
#define SIR_H

#include <stddef.h>
#include <stdint.h>

#define SIR_XBOF 0xff
#define SIR_BOF  0xc0
#define SIR_EOF  0xc1
#define SIR_CE   0x7d   // control escape, next byte is xor 0x20
#define SIR_ESC_XOR 0x20

// FCS residue a good frame leaves when its own FCS is run through the CRC.
#define SIR_FCS_INIT 0xffff
#define SIR_FCS_GOOD 0xf0b8

// Largest frame the decoder keeps (address, control, information and FCS).
#ifndef SIR_MAX_FRAME
#define SIR_MAX_FRAME (2 + 2048 + 2)
#endif

// CRC-16-CCITT, reflected (0x8408). Pass SIR_FCS_INIT to start.
uint16_t sir_fcs_update(uint16_t fcs, const uint8_t *p, size_t n);
uint16_t sir_fcs(const uint8_t *p, size_t n);

// Worst case encoded size for a frame of n bytes (before FCS) and xbofs XBOFs.
#define SIR_ENCODED_MAX(n, xbofs) ((xbofs) + 1 + 2 * ((n) + 2) + 1)

// Encodes hdr then data (data may be NULL) as one SIR frame with xbofs
// leading XBOFs and a complemented little-endian FCS. Returns the encoded
// length, or 0 if out is too small.
size_t sir_encode(uint8_t *out, size_t cap, unsigned xbofs,
                  const uint8_t *hdr, size_t hlen,
                  const uint8_t *data, size_t dlen);

typedef struct sir_decoder {
    uint8_t buf[SIR_MAX_FRAME];
    size_t len;
    uint8_t state;      // hunt, in frame or after an escape
    uint32_t good;      // frames with a good FCS
    uint32_t bad_fcs;   // frames with a bad FCS or too short
    uint32_t overrun;   // frames longer than buf
    uint32_t aborted;   // CE then EOF, or a frame cut by a new BOF
} sir_decoder;

void sir_decoder_init(sir_decoder *d);

// Takes one received byte. Returns the frame length without FCS when a good
// frame has just ended (the frame is in d->buf), otherwise 0.
size_t sir_decode_byte(sir_decoder *d, uint8_t b);

// True while the decoder is between a BOF and an EOF.
int sir_decoder_busy(const sir_decoder *d);

#endif
