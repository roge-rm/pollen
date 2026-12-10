// SPDX-License-Identifier: GPL-3.0-or-later
// IrOBEX 1.2 server side, written from the spec. See obex.h.
#include "obex.h"
#include <string.h>

#define OBEX_VERSION 0x10   // 1.0, as IrOBEX 1.2 says to send
#define DEFAULT_MAX 255     // the peer's max packet before Connect

// --- Headers ---

bool obex_next_header(const uint8_t *p, size_t n, size_t *pos, obex_header *h, bool *bad)
{
    *bad = false;
    size_t i = *pos;
    if (i >= n) {
        return false;
    }
    memset(h, 0, sizeof(*h));
    h->hi = p[i];
    switch (h->hi >> 6) {
    case 0:
    case 1: {
        if (i + 3 > n) {
            break;
        }
        size_t len = (size_t)p[i + 1] << 8 | p[i + 2];
        if (len < 3 || i + len > n) {
            break;
        }
        h->val = p + i + 3;
        h->val_len = len - 3;
        *pos = i + len;
        return true;
    }
    case 2:
        if (i + 2 > n) {
            break;
        }
        h->num = p[i + 1];
        *pos = i + 2;
        return true;
    default:
        if (i + 5 > n) {
            break;
        }
        h->num = (uint32_t)p[i + 1] << 24 | (uint32_t)p[i + 2] << 16
                 | (uint32_t)p[i + 3] << 8 | p[i + 4];
        *pos = i + 5;
        return true;
    }
    *bad = true;
    return false;
}

// True if all of p[from..n) parses as headers.
static bool headers_ok(const uint8_t *p, size_t n, size_t from)
{
    size_t pos = from;
    obex_header h;
    bool bad = false;
    while (obex_next_header(p, n, &pos, &h, &bad)) {
    }
    return !bad;
}

size_t obex_utf16be_to_utf8(const uint8_t *in, size_t n, char *out, size_t outsz)
{
    size_t o = 0;
    if (!outsz) {
        return 0;
    }
    for (size_t i = 0; i + 1 < n; i += 2) {
        uint32_t c = (uint32_t)in[i] << 8 | in[i + 1];
        if (c == 0) {
            break;
        }
        if (c >= 0xd800 && c <= 0xdbff) {
            uint32_t lo = i + 3 < n ? ((uint32_t)in[i + 2] << 8 | in[i + 3]) : 0;
            if (lo >= 0xdc00 && lo <= 0xdfff) {
                c = 0x10000 + ((c - 0xd800) << 10) + (lo - 0xdc00);
                i += 2;
            } else {
                c = 0xfffd;
            }
        } else if (c >= 0xdc00 && c <= 0xdfff) {
            c = 0xfffd;
        }
        uint8_t b[4];
        size_t k;
        if (c < 0x80) {
            b[0] = (uint8_t)c;
            k = 1;
        } else if (c < 0x800) {
            b[0] = (uint8_t)(0xc0 | c >> 6);
            b[1] = (uint8_t)(0x80 | (c & 0x3f));
            k = 2;
        } else if (c < 0x10000) {
            b[0] = (uint8_t)(0xe0 | c >> 12);
            b[1] = (uint8_t)(0x80 | (c >> 6 & 0x3f));
            b[2] = (uint8_t)(0x80 | (c & 0x3f));
            k = 3;
        } else {
            b[0] = (uint8_t)(0xf0 | c >> 18);
            b[1] = (uint8_t)(0x80 | (c >> 12 & 0x3f));
            b[2] = (uint8_t)(0x80 | (c >> 6 & 0x3f));
            b[3] = (uint8_t)(0x80 | (c & 0x3f));
            k = 4;
        }
        if (o + k + 1 > outsz) {
            break;
        }
        memcpy(out + o, b, k);
        o += k;
    }
    out[o] = 0;
    return o;
}

// --- Packets out ---

// Sends what's held, oldest first.
static void flush_out(obex *o)
{
    if (o->out_len && o->ops->send(o->user, o->out, o->out_len)) {
        o->out_len = 0;
    }
}

// Sends a reply, or holds it for obex_resume if the transport has no room.
static void send_packet(obex *o, const uint8_t *p, size_t n)
{
    flush_out(o);
    if (!o->out_len && o->ops->send(o->user, p, n)) {
        return;
    }
    if (o->out_len + n <= sizeof(o->out)) {
        memcpy(o->out + o->out_len, p, n);
        o->out_len += n;
    }
}

static void reply(obex *o, uint8_t code)
{
    const uint8_t p[3] = {code, 0x00, 0x03};
    send_packet(o, p, sizeof(p));
}

// A response code from the platform, made a final one.
static uint8_t as_code(int r)
{
    return r >= 0x10 && r <= 0xff ? (uint8_t)(r | OBEX_FINAL) : OBEX_RSP_INTERNAL_ERROR;
}

// --- Put ---

// Ends the Put under way as failed and drops a held reply. A Put already
// ended ok keeps its file; only its reply is lost.
static void drop_put(obex *o)
{
    if (o->put == OBEX_PUT_BODY) {
        o->puts_failed++;
        if (o->ops->put_end) {
            o->ops->put_end(o->user, false);
        }
    }
    if (o->put == OBEX_PUT_HEADERS && o->ops->put_abandon) {
        o->ops->put_abandon(o->user);
    }
    o->put = OBEX_PUT_IDLE;
    o->waiting = false;
    o->held_len = 0;
}

static void do_put(obex *o, const uint8_t *p, size_t n, bool final);

// Sends code once put_ready says so.
static void reply_when_ready(obex *o, uint8_t code)
{
    o->waiting = true;
    o->wait_code = code;
    obex_resume(o);
}

void obex_resume(obex *o)
{
    flush_out(o);
    if (o->held_len) {
        size_t n = o->held_len;
        o->held_len = 0;
        do_put(o, o->pkt, n, o->held_final);
        return;
    }
    if (!o->waiting) {
        return;
    }
    int r = o->ops->put_ready ? o->ops->put_ready(o->user) : 0;
    if (r == OBEX_WAIT) {
        return;
    }
    o->waiting = false;
    if (r == 0) {
        if (o->put == OBEX_PUT_ENDED) {
            o->put = OBEX_PUT_IDLE;
            o->puts_ok++;
        }
        reply(o, o->wait_code);
        return;
    }
    if (o->put == OBEX_PUT_ENDED) {
        o->puts_failed++;
        o->put = OBEX_PUT_IDLE;
    } else {
        drop_put(o);
    }
    reply(o, as_code(r));
}

static void take_type(obex *o, const uint8_t *v, size_t n)
{
    size_t k = 0;
    for (size_t i = 0; i < n && v[i] && k + 1 < sizeof(o->type); i++) {
        o->type[k++] = v[i] >= 0x20 && v[i] < 0x7f ? (char)v[i] : '?';
    }
    o->type[k] = 0;
}

static void do_put(obex *o, const uint8_t *p, size_t n, bool final)
{
    if (!headers_ok(p, n, 3)) {
        drop_put(o);
        reply(o, OBEX_RSP_BAD_REQUEST);
        return;
    }
    if (o->put == OBEX_PUT_IDLE) {
        o->put = OBEX_PUT_HEADERS;
        o->name[0] = 0;
        o->type[0] = 0;
        o->length = -1;
    }
    size_t pos = 3;
    obex_header h;
    bool bad;
    while (obex_next_header(p, n, &pos, &h, &bad)) {
        switch (h.hi) {
        case OBEX_HI_NAME:
            // Headers after the body has started are too late to use.
            if (o->put == OBEX_PUT_HEADERS) {
                obex_utf16be_to_utf8(h.val, h.val_len, o->name, sizeof(o->name));
            }
            break;
        case OBEX_HI_TYPE:
            if (o->put == OBEX_PUT_HEADERS) {
                take_type(o, h.val, h.val_len);
            }
            break;
        case OBEX_HI_LENGTH:
            if (o->put == OBEX_PUT_HEADERS) {
                o->length = h.num;
            }
            break;
        case OBEX_HI_BODY:
        case OBEX_HI_END_OF_BODY:
            if (o->put == OBEX_PUT_HEADERS) {
                int r = o->ops->put_begin
                        ? o->ops->put_begin(o->user, o->name, o->type, o->length)
                        : OBEX_RSP_FORBIDDEN;
                if (r == OBEX_WAIT) {
                    // Keep the packet in pkt and run it again from obex_resume.
                    o->held_len = n;
                    o->held_final = final;
                    return;
                }
                if (r) {
                    o->put = OBEX_PUT_IDLE;
                    o->puts_failed++;
                    reply(o, as_code(r));
                    return;
                }
                o->put = OBEX_PUT_BODY;
            }
            if (h.val_len && o->ops->put_data) {
                o->ops->put_data(o->user, h.val, h.val_len);
            }
            break;
        default:
            break;   // Count, Time, Description, Connection Id and the rest
        }
    }
    if (!final) {
        if (o->put == OBEX_PUT_HEADERS) {
            reply(o, OBEX_RSP_CONTINUE);   // nothing taken yet, nothing to wait for
        } else {
            reply_when_ready(o, OBEX_RSP_CONTINUE);
        }
        return;
    }
    if (o->put == OBEX_PUT_HEADERS) {
        // A Put with no body is a delete.
        o->put = OBEX_PUT_IDLE;
        o->puts_failed++;
        reply(o, OBEX_RSP_FORBIDDEN);
        return;
    }
    o->put = OBEX_PUT_ENDED;
    if (o->ops->put_end) {
        o->ops->put_end(o->user, true);
    }
    reply_when_ready(o, OBEX_RSP_SUCCESS);
}

// --- Other requests ---

static void do_connect(obex *o, const uint8_t *p, size_t n)
{
    drop_put(o);
    if (n < 7 || !headers_ok(p, n, 7)) {
        reply(o, OBEX_RSP_BAD_REQUEST);
        return;
    }
    // A Target asks for a service other than the default inbox.
    size_t pos = 7;
    obex_header h;
    bool bad;
    while (obex_next_header(p, n, &pos, &h, &bad)) {
        if (h.hi == OBEX_HI_TARGET) {
            reply(o, OBEX_RSP_UNAVAILABLE);
            return;
        }
    }
    o->connected = true;
    o->peer_version = p[3];
    o->peer_max = (uint16_t)(p[5] << 8 | p[6]);
    const uint8_t r[7] = {OBEX_RSP_SUCCESS, 0x00, 0x07, OBEX_VERSION, 0x00,
                          (uint8_t)(OBEX_MAX_PACKET >> 8), (uint8_t)OBEX_MAX_PACKET};
    send_packet(o, r, sizeof(r));
    if (o->ops->connect) {
        o->ops->connect(o->user, o->peer_version, o->peer_max);
    }
}

static void handle_packet(obex *o, const uint8_t *p, size_t n)
{
    uint8_t op = p[0];
    o->packets++;
    if (o->waiting || o->out_of_turn) {
        o->out_of_turn = false;
        // Nothing should come before our reply but Abort, Disconnect or a new
        // Connect. Any of those cancels the held reply.
        bool put = (op & ~OBEX_FINAL) == OBEX_OP_PUT;
        drop_put(o);
        if (put) {
            reply(o, OBEX_RSP_BAD_REQUEST);
            return;
        }
    }
    switch (op) {
    case OBEX_OP_CONNECT:
        do_connect(o, p, n);
        break;
    case OBEX_OP_DISCONNECT: {
        drop_put(o);
        bool was = o->connected;
        o->connected = false;
        o->peer_max = DEFAULT_MAX;
        reply(o, OBEX_RSP_SUCCESS);
        if (was && o->ops->disconnect) {
            o->ops->disconnect(o->user);
        }
        break;
    }
    case OBEX_OP_PUT:
    case OBEX_OP_PUT | OBEX_FINAL:
        do_put(o, p, n, op & OBEX_FINAL);
        break;
    case OBEX_OP_ABORT:
        drop_put(o);
        reply(o, OBEX_RSP_SUCCESS);
        break;
    default:
        // Get, SetPath, Session and anything unknown.
        drop_put(o);
        reply(o, OBEX_RSP_NOT_IMPLEMENTED);
        break;
    }
}

// --- Stream in ---

void obex_rx(obex *o, const uint8_t *data, size_t n)
{
    if (o->held_len && n) {
        // The peer didn't wait for our reply; pkt is needed for what comes.
        drop_put(o);
        o->out_of_turn = true;
    }
    while (n) {
        if (o->skip) {
            size_t k = n < o->skip ? n : o->skip;
            o->skip -= k;
            data += k;
            n -= k;
            if (!o->skip) {
                o->packets++;
                o->out_of_turn = false;
                drop_put(o);
                // Abort can't be refused; anything else was too big for us.
                reply(o, o->skip_op == OBEX_OP_ABORT ? OBEX_RSP_SUCCESS : OBEX_RSP_TOO_LARGE);
            }
            continue;
        }
        if (o->have < 3) {
            o->pkt[o->have++] = *data++;
            n--;
            if (o->have < 3) {
                continue;
            }
            size_t len = (size_t)o->pkt[1] << 8 | o->pkt[2];
            if (len < 3) {
                // Not a packet; the stream is out of step.
                o->have = 0;
                reply(o, OBEX_RSP_BAD_REQUEST);
                continue;
            }
            if (len > OBEX_MAX_PACKET) {
                o->skip = len - 3;
                o->skip_op = o->pkt[0];
                o->have = 0;
                continue;
            }
            o->need = len;
        } else {
            size_t k = o->need - o->have;
            if (k > n) {
                k = n;
            }
            memcpy(o->pkt + o->have, data, k);
            o->have += k;
            data += k;
            n -= k;
        }
        if (o->have == o->need) {
            size_t len = o->need;
            o->have = o->need = 0;
            handle_packet(o, o->pkt, len);
        }
    }
}

// --- Setup ---

void obex_reset(obex *o)
{
    drop_put(o);
    o->connected = false;
    o->peer_version = 0;
    o->peer_max = DEFAULT_MAX;
    o->have = o->need = o->skip = 0;
    o->out_len = 0;
    o->out_of_turn = false;
}

void obex_init(obex *o, const obex_ops *ops, void *user)
{
    memset(o, 0, sizeof(*o));
    o->ops = ops;
    o->user = user;
    o->peer_max = DEFAULT_MAX;
}

bool obex_waiting(const obex *o)
{
    return o->waiting || o->held_len;
}
