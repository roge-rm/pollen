// SPDX-License-Identifier: GPL-3.0-or-later
// See gunzip.h.
#include "gunzip.h"
#include <string.h>

enum { S_HEAD, S_XLEN, S_EXTRA, S_NAME, S_COMMENT, S_HCRC, S_DATA, S_TRAILER, S_DONE, S_BAD };

// Header flags.
#define F_HCRC 0x02
#define F_EXTRA 0x04
#define F_NAME 0x08
#define F_COMMENT 0x10

void gz_init(gz *z, gz_out_fn out, void *user)
{
    memset(z, 0, sizeof(*z));
    tinfl_init(&z->inf);
    z->out = out;
    z->user = user;
    z->state = S_HEAD;
}

static bool bad(gz *z, const char *why)
{
    z->state = S_BAD;
    z->error = why;
    return false;
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

// The header part that comes after the one just done.
static uint8_t after(const gz *z, uint8_t done)
{
    if (done < S_XLEN && (z->flags & F_EXTRA)) {
        return S_XLEN;
    }
    if (done < S_NAME && (z->flags & F_NAME)) {
        return S_NAME;
    }
    if (done < S_COMMENT && (z->flags & F_COMMENT)) {
        return S_COMMENT;
    }
    if (done < S_HCRC && (z->flags & F_HCRC)) {
        return S_HCRC;
    }
    return S_DATA;
}

// One header byte.
static bool head_byte(gz *z, uint8_t c)
{
    if (z->state != S_HCRC) {
        z->hcrc = (uint32_t)mz_crc32(z->hcrc, &c, 1);
    }
    switch (z->state) {
    case S_HEAD:
        z->part[z->pn++] = c;
        if (z->pn == 1 && c != 0x1f) {
            return bad(z, "not gzip");
        }
        if (z->pn == 2 && c != 0x8b) {
            return bad(z, "not gzip");
        }
        if (z->pn == 3 && c != 8) {
            return bad(z, "not deflate");
        }
        if (z->pn == 4 && (c & 0xe0)) {
            return bad(z, "unknown header flags");
        }
        if (z->pn == 10) {
            z->flags = z->part[3];
            z->pn = 0;
            z->state = after(z, S_HEAD);
        }
        break;
    case S_XLEN:
        z->part[z->pn++] = c;
        if (z->pn == 2) {
            z->skip = (uint32_t)z->part[0] | (uint32_t)z->part[1] << 8;
            z->pn = 0;
            z->state = z->skip ? S_EXTRA : after(z, S_EXTRA);
        }
        break;
    case S_EXTRA:
        if (!--z->skip) {
            z->state = after(z, S_EXTRA);
        }
        break;
    case S_NAME:
    case S_COMMENT:
        if (!c) {
            z->state = after(z, z->state);
        }
        break;
    case S_HCRC:
        z->part[z->pn++] = c;
        if (z->pn == 2) {
            uint16_t want = (uint16_t)(z->part[0] | z->part[1] << 8);
            if (want != (uint16_t)z->hcrc) {
                return bad(z, "header CRC doesn't match");
            }
            z->pn = 0;
            z->state = S_DATA;
        }
        break;
    }
    return true;
}

// One trailer byte: CRC-32, then the length, both little-endian.
static bool trailer_byte(gz *z, uint8_t c)
{
    z->part[z->pn++] = c;
    if (z->pn == 8) {
        if (le32(z->part) != z->crc) {
            return bad(z, "CRC doesn't match");
        }
        if (le32(z->part + 4) != z->size) {
            return bad(z, "length doesn't match");
        }
        z->state = S_DONE;
    }
    return true;
}

bool gz_feed(gz *z, const uint8_t *data, size_t n)
{
    z->in += n;
    while (n) {
        switch (z->state) {
        case S_BAD:
            return false;
        case S_DONE:
            return true;
        case S_DATA: {
            size_t in = n, out = sizeof(z->dict) - z->dict_ofs;
            tinfl_status st = tinfl_decompress(&z->inf, data, &in, z->dict, z->dict + z->dict_ofs, &out,
                                               TINFL_FLAG_HAS_MORE_INPUT);
            data += in;
            n -= in;
            if (out) {
                const uint8_t *o = z->dict + z->dict_ofs;
                z->crc = (uint32_t)mz_crc32(z->crc, o, out);
                z->size += (uint32_t)out;
                z->dict_ofs = (z->dict_ofs + out) & (sizeof(z->dict) - 1);
                if (z->out) {
                    z->out(z->user, o, out);
                }
            }
            if (st == TINFL_STATUS_DONE) {
                z->state = S_TRAILER;
                z->pn = 0;
                // tinfl reads up to 4 bytes ahead: whole bytes left in its
                // bit buffer are the trailer's.
                uint32_t nb = z->inf.m_num_bits;
                tinfl_bit_buf_t bb = z->inf.m_bit_buf >> (nb & 7);
                for (uint32_t k = 0; k < nb / 8 && z->state == S_TRAILER; k++) {
                    if (!trailer_byte(z, (uint8_t)bb)) {
                        return false;
                    }
                    bb >>= 8;
                }
            } else if (st < 0) {
                return bad(z, "bad deflate data");
            } else if (!in && !out && st != TINFL_STATUS_HAS_MORE_OUTPUT) {
                return true;
            }
            break;
        }
        case S_TRAILER:
            n--;
            if (!trailer_byte(z, *data++)) {
                return false;
            }
            break;
        default:
            if (!head_byte(z, *data++)) {
                return false;
            }
            n--;
            break;
        }
    }
    // A stream that ends just as its trailer does.
    return z->state != S_BAD;
}

bool gz_done(const gz *z)
{
    return z->state == S_DONE;
}
