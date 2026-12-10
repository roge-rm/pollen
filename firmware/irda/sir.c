// SPDX-License-Identifier: GPL-3.0-or-later
// IrDA SIR framing, written from the IrPHY and IrLAP specs.
#include "sir.h"

enum { ST_HUNT, ST_DATA, ST_ESC };

uint16_t sir_fcs_update(uint16_t fcs, const uint8_t *p, size_t n)
{
    while (n--) {
        fcs ^= *p++;
        for (int i = 0; i < 8; i++) {
            fcs = (fcs & 1) ? (uint16_t)((fcs >> 1) ^ 0x8408) : (uint16_t)(fcs >> 1);
        }
    }
    return fcs;
}

uint16_t sir_fcs(const uint8_t *p, size_t n)
{
    return sir_fcs_update(SIR_FCS_INIT, p, n);
}

static size_t put_stuffed(uint8_t *out, size_t pos, uint8_t b)
{
    if (b == SIR_BOF || b == SIR_EOF || b == SIR_CE) {
        out[pos++] = SIR_CE;
        out[pos++] = b ^ SIR_ESC_XOR;
    } else {
        out[pos++] = b;
    }
    return pos;
}

size_t sir_encode(uint8_t *out, size_t cap, unsigned xbofs,
                  const uint8_t *hdr, size_t hlen,
                  const uint8_t *data, size_t dlen)
{
    if (!data) {
        dlen = 0;
    }
    if (cap < SIR_ENCODED_MAX(hlen + dlen, xbofs)) {
        return 0;
    }
    size_t pos = 0;
    for (unsigned i = 0; i < xbofs; i++) {
        out[pos++] = SIR_XBOF;
    }
    out[pos++] = SIR_BOF;
    uint16_t fcs = sir_fcs_update(SIR_FCS_INIT, hdr, hlen);
    fcs = sir_fcs_update(fcs, data, dlen);
    fcs = (uint16_t)~fcs;
    for (size_t i = 0; i < hlen; i++) {
        pos = put_stuffed(out, pos, hdr[i]);
    }
    for (size_t i = 0; i < dlen; i++) {
        pos = put_stuffed(out, pos, data[i]);
    }
    pos = put_stuffed(out, pos, (uint8_t)(fcs & 0xff));
    pos = put_stuffed(out, pos, (uint8_t)(fcs >> 8));
    out[pos++] = SIR_EOF;
    return pos;
}

void sir_decoder_init(sir_decoder *d)
{
    d->len = 0;
    d->state = ST_HUNT;
    d->good = d->bad_fcs = d->overrun = d->aborted = 0;
}

int sir_decoder_busy(const sir_decoder *d)
{
    return d->state != ST_HUNT;
}

size_t sir_decode_byte(sir_decoder *d, uint8_t b)
{
    if (b == SIR_BOF) {
        // Repeated BOFs are allowed; a BOF inside a frame cuts it short.
        if (d->state != ST_HUNT && d->len > 0) {
            d->aborted++;
        }
        d->state = ST_DATA;
        d->len = 0;
        return 0;
    }
    if (d->state == ST_HUNT) {
        return 0;
    }
    if (b == SIR_EOF) {
        int was_esc = d->state == ST_ESC;
        d->state = ST_HUNT;
        if (was_esc) {
            d->aborted++;
            return 0;
        }
        if (d->len < 4 || sir_fcs(d->buf, d->len) != SIR_FCS_GOOD) {
            d->bad_fcs++;
            return 0;
        }
        d->good++;
        return d->len - 2;
    }
    if (b == SIR_CE) {
        d->state = ST_ESC;
        return 0;
    }
    if (d->state == ST_ESC) {
        b ^= SIR_ESC_XOR;
        d->state = ST_DATA;
    }
    if (d->len >= sizeof(d->buf)) {
        d->overrun++;
        d->state = ST_HUNT;
        d->len = 0;
        return 0;
    }
    d->buf[d->len++] = b;
    return 0;
}
