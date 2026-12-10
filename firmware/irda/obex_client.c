// SPDX-License-Identifier: GPL-3.0-or-later
// IrOBEX 1.2 client, written from the spec. See obex_client.h.
#include "obex_client.h"
#include <string.h>

#define OBEX_VERSION 0x10   // 1.0, as IrOBEX 1.2 says to send
#define MIN_PACKET 255      // the smallest max packet OBEX allows

// --- Names ---

// Next code point from UTF-8 at *p, moving *p on. Bad bytes give U+FFFD.
static uint32_t next_utf8(const unsigned char **p)
{
    const unsigned char *s = *p;
    uint32_t c = *s++;
    int more = 0;
    uint32_t min = 0;
    if (c >= 0xf0 && c <= 0xf4) {
        c &= 0x07;
        more = 3;
        min = 0x10000;
    } else if (c >= 0xe0 && c <= 0xef) {
        c &= 0x0f;
        more = 2;
        min = 0x800;
    } else if (c >= 0xc2 && c <= 0xdf) {
        c &= 0x1f;
        more = 1;
        min = 0x80;
    } else if (c >= 0x80) {
        *p = s;
        return 0xfffd;
    }
    for (int i = 0; i < more; i++) {
        if ((*s & 0xc0) != 0x80) {
            *p = s;
            return 0xfffd;
        }
        c = c << 6 | (*s++ & 0x3f);
    }
    *p = s;
    if (c < min || c > 0x10ffff || (c >= 0xd800 && c <= 0xdfff)) {
        return 0xfffd;
    }
    return c;
}

size_t obex_utf8_to_utf16be(const char *in, uint8_t *out, size_t outsz)
{
    size_t o = 0;
    if (outsz < 2) {
        return 0;
    }
    const unsigned char *p = (const unsigned char *)in;
    while (*p) {
        uint32_t c = next_utf8(&p);
        size_t k = c >= 0x10000 ? 4 : 2;
        if (o + k + 2 > outsz) {
            break;
        }
        if (k == 4) {
            uint32_t v = c - 0x10000;
            uint32_t hi = 0xd800 + (v >> 10), lo = 0xdc00 + (v & 0x3ff);
            out[o++] = (uint8_t)(hi >> 8);
            out[o++] = (uint8_t)hi;
            out[o++] = (uint8_t)(lo >> 8);
            out[o++] = (uint8_t)lo;
        } else {
            out[o++] = (uint8_t)(c >> 8);
            out[o++] = (uint8_t)c;
        }
    }
    out[o++] = 0;
    out[o++] = 0;
    return o;
}

size_t obex_utf16_units(const char *in)
{
    size_t n = 0;
    const unsigned char *p = (const unsigned char *)in;
    while (*p) {
        n += next_utf8(&p) >= 0x10000 ? 2 : 1;
    }
    return n;
}

// --- Packets out ---

static void send_pkt(obex_client *c)
{
    c->pkt_waiting = !c->ops->send(c->user, c->pkt, c->pkt_len);
}

static void set_len(obex_client *c, size_t n)
{
    c->pkt_len = n;
    c->pkt[1] = (uint8_t)(n >> 8);
    c->pkt[2] = (uint8_t)n;
}

static void send_simple(obex_client *c, uint8_t op)
{
    c->pkt[0] = op;
    set_len(c, 3);
    send_pkt(c);
}

static size_t put_bytes(uint8_t *p, uint8_t hi, const void *v, size_t n)
{
    p[0] = hi;
    p[1] = (uint8_t)((n + 3) >> 8);
    p[2] = (uint8_t)(n + 3);
    memcpy(p + 3, v, n);
    return n + 3;
}

static void finish(obex_client *c, obex_client_result r, uint8_t code)
{
    c->state = OBEX_CLIENT_IDLE;
    c->pkt_waiting = false;
    c->abort_wanted = false;
    if (c->ops->done) {
        c->ops->done(c->user, r, code);
    }
}

static void disconnect(obex_client *c)
{
    c->state = OBEX_CLIENT_DISCONNECTING;
    send_simple(c, OBEX_OP_DISCONNECT);
}

// Stops the Put with result r: Abort if the peer has part of it, else
// straight to Disconnect.
static void stop_put(obex_client *c, obex_client_result r)
{
    c->result = r;
    c->code = 0;
    if (c->sent || c->state == OBEX_CLIENT_PUTTING) {
        c->state = OBEX_CLIENT_ABORTING;
        send_simple(c, OBEX_OP_ABORT);
    } else {
        disconnect(c);
    }
}

static size_t packet_max(const obex_client *c)
{
    size_t m = c->peer_max < c->tx_limit ? c->peer_max : c->tx_limit;
    return m < OBEX_MAX_PACKET ? m : OBEX_MAX_PACKET;
}

// Builds and sends the next Put packet: the headers in the first, then as
// much body as fits, End-of-Body and the final bit on the last.
static void next_put(obex_client *c)
{
    bool first = c->state != OBEX_CLIENT_PUTTING;
    size_t pos = 3;
    if (first) {
        pos += put_bytes(c->pkt + pos, OBEX_HI_NAME, c->name, c->name_len);
        c->pkt[pos] = OBEX_HI_LENGTH;
        c->pkt[pos + 1] = (uint8_t)(c->length >> 24);
        c->pkt[pos + 2] = (uint8_t)(c->length >> 16);
        c->pkt[pos + 3] = (uint8_t)(c->length >> 8);
        c->pkt[pos + 4] = (uint8_t)c->length;
        pos += 5;
        if (c->type[0]) {
            pos += put_bytes(c->pkt + pos, OBEX_HI_TYPE, c->type, strlen(c->type) + 1);
        }
    }
    size_t max = packet_max(c);
    size_t room = max > pos + 3 ? max - pos - 3 : 0;
    uint32_t left = c->length - c->sent;
    size_t want = left < room ? left : room;
    if (want) {
        long r = c->ops->read(c->user, c->sent, c->pkt + pos + 3, want);
        if (r < 0 || (size_t)r != want) {
            stop_put(c, OBEX_CLIENT_READ_ERROR);
            return;
        }
    }
    bool final = want == left;
    c->pkt[0] = final ? (OBEX_OP_PUT | OBEX_FINAL) : OBEX_OP_PUT;
    c->pkt[pos] = final ? OBEX_HI_END_OF_BODY : OBEX_HI_BODY;
    c->pkt[pos + 1] = (uint8_t)((want + 3) >> 8);
    c->pkt[pos + 2] = (uint8_t)(want + 3);
    set_len(c, pos + 3 + want);
    c->sent += (uint32_t)want;
    c->final_sent = final;
    c->state = OBEX_CLIENT_PUTTING;
    send_pkt(c);
}

// --- Replies ---

static bool is_success(uint8_t code)
{
    return (code & 0xf0) == 0xa0;
}

static void handle_reply(obex_client *c, const uint8_t *p, size_t kept, size_t len)
{
    uint8_t code = p[0];
    switch (c->state) {
    case OBEX_CLIENT_CONNECTING:
        if (!is_success(code)) {
            finish(c, OBEX_CLIENT_REFUSED, code);
            return;
        }
        if (len < 7 || kept < 7) {
            finish(c, OBEX_CLIENT_BAD_REPLY, code);
            return;
        }
        c->peer_max = (uint16_t)(p[5] << 8 | p[6]);
        if (c->peer_max < MIN_PACKET) {
            c->peer_max = MIN_PACKET;
        }
        if (c->abort_wanted) {
            disconnect(c);
        } else {
            next_put(c);
        }
        break;
    case OBEX_CLIENT_PUTTING:
        if (c->final_sent ? !is_success(code) : !(code == OBEX_RSP_CONTINUE || is_success(code))) {
            c->result = OBEX_CLIENT_REFUSED;
            c->code = code;
            disconnect(c);
            return;
        }
        c->acked = c->sent;
        if (c->ops->progress) {
            c->ops->progress(c->user, c->acked, c->length);
        }
        if (c->final_sent) {
            c->result = OBEX_CLIENT_OK;
            disconnect(c);
        } else if (c->abort_wanted) {
            stop_put(c, OBEX_CLIENT_ABORTED);
        } else {
            next_put(c);
        }
        break;
    case OBEX_CLIENT_ABORTING:
        disconnect(c);
        break;
    case OBEX_CLIENT_DISCONNECTING:
        finish(c, c->result, c->result == OBEX_CLIENT_REFUSED ? c->code : 0);
        break;
    default:
        break;
    }
}

void obex_client_rx(obex_client *c, const uint8_t *data, size_t n)
{
    while (n && c->state != OBEX_CLIENT_IDLE) {
        if (c->have < 3) {
            c->rx[c->have++] = *data++;
            n--;
            if (c->have < 3) {
                continue;
            }
            c->need = (size_t)c->rx[1] << 8 | c->rx[2];
            if (c->need < 3) {
                // Not a packet; the stream is out of step.
                c->have = c->need = 0;
                finish(c, OBEX_CLIENT_BAD_REPLY, c->rx[0]);
                return;
            }
        } else {
            size_t k = c->need - c->have;
            if (k > n) {
                k = n;
            }
            size_t keep = c->have < sizeof(c->rx) ? sizeof(c->rx) - c->have : 0;
            memcpy(c->rx + c->have, data, k < keep ? k : keep);
            c->have += k;
            data += k;
            n -= k;
        }
        if (c->have == c->need) {
            size_t len = c->need;
            c->have = c->need = 0;
            if (c->pkt_waiting) {
                continue;   // a reply before our request went: not ours
            }
            handle_reply(c, c->rx, len < sizeof(c->rx) ? len : sizeof(c->rx), len);
        }
    }
}

// --- Setup and control ---

void obex_client_init(obex_client *c, const obex_client_ops *ops, void *user)
{
    memset(c, 0, sizeof(*c));
    c->ops = ops;
    c->user = user;
}

bool obex_client_put(obex_client *c, const char *name, const char *type, uint32_t length,
                     size_t tx_limit)
{
    if (c->state != OBEX_CLIENT_IDLE || tx_limit < MIN_PACKET) {
        return false;
    }
    c->name_len = obex_utf8_to_utf16be(name ? name : "", c->name, sizeof(c->name));
    size_t k = 0;
    if (type) {
        for (; type[k] && k + 1 < sizeof(c->type); k++) {
            c->type[k] = type[k];
        }
    }
    c->type[k] = 0;
    c->length = length;
    c->sent = c->acked = 0;
    c->final_sent = false;
    c->tx_limit = tx_limit > 0xffff ? 0xffff : (uint16_t)tx_limit;
    c->peer_max = MIN_PACKET;
    c->result = OBEX_CLIENT_OK;
    c->code = 0;
    c->abort_wanted = false;
    c->have = c->need = 0;
    c->state = OBEX_CLIENT_CONNECTING;
    const uint8_t conn[7] = {OBEX_OP_CONNECT, 0x00, 0x07, OBEX_VERSION, 0x00,
                             (uint8_t)(OBEX_MAX_PACKET >> 8), (uint8_t)OBEX_MAX_PACKET};
    memcpy(c->pkt, conn, sizeof(conn));
    c->pkt_len = sizeof(conn);
    send_pkt(c);
    return true;
}

void obex_client_pump(obex_client *c)
{
    if (c->pkt_waiting && c->state != OBEX_CLIENT_IDLE) {
        send_pkt(c);
    }
}

void obex_client_abort(obex_client *c)
{
    if (c->state == OBEX_CLIENT_CONNECTING || c->state == OBEX_CLIENT_PUTTING) {
        c->abort_wanted = true;
        c->result = OBEX_CLIENT_ABORTED;
        c->code = 0;
    }
}

void obex_client_reset(obex_client *c)
{
    c->have = c->need = 0;
    if (c->state == OBEX_CLIENT_IDLE) {
        return;
    }
    if (c->state == OBEX_CLIENT_DISCONNECTING) {
        finish(c, c->result, c->result == OBEX_CLIENT_REFUSED ? c->code : 0);
    } else {
        finish(c, OBEX_CLIENT_LINK_LOST, 0);
    }
}

bool obex_client_busy(const obex_client *c)
{
    return c->state != OBEX_CLIENT_IDLE;
}
