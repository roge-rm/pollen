// SPDX-License-Identifier: GPL-3.0-or-later
// The IR host protocol. See irhost.h and docs/ir-host.md.
#include "irhost.h"
#include <string.h>

static const uint8_t hello_hdr[IRH_HDR] = {IRH_MAGIC, IRH_HELLO, 2, 0};

// --- Who owns the IR ---

uint8_t irh_owner_claim(irh_owner *o, uint8_t who, uint8_t mode, bool force, bool pollen_busy,
                        const char **why)
{
    if (o->holder != IRH_HOLDER_NONE && o->holder != who) {
        *why = "another host has the IR";
        return o->holder;
    }
    if (pollen_busy) {
        *why = "Pollen has a link or call up";
        return IRH_HOLDER_POLLEN;
    }
    if (mode == IRH_MODE_RAW && !force) {
        *why = "Pollen is listening, claim with force";
        return IRH_HOLDER_POLLEN;
    }
    o->holder = who;
    o->mode = mode;
    o->force = force;
    o->gen++;
    *why = "";
    return IRH_HOLDER_NONE;
}

bool irh_owner_release(irh_owner *o, uint8_t who)
{
    if (o->holder != who || who == IRH_HOLDER_NONE) {
        return false;
    }
    o->holder = IRH_HOLDER_NONE;
    o->mode = IRH_MODE_NONE;
    o->force = false;
    return true;
}

// --- Builders ---

static uint8_t *put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    return p + 2;
}

static uint8_t *put32(uint8_t *p, uint32_t v)
{
    p = put16(p, (uint16_t)v);
    return put16(p, (uint16_t)(v >> 16));
}

static uint8_t *put64(uint8_t *p, uint64_t v)
{
    p = put32(p, (uint32_t)v);
    return put32(p, (uint32_t)(v >> 32));
}

// Text as a u8 length and the bytes, cut at IRH_MAX_TEXT.
static uint8_t *put_text(uint8_t *p, const char *t)
{
    size_t n = t ? strlen(t) : 0;
    if (n > IRH_MAX_TEXT) {
        n = IRH_MAX_TEXT;
    }
    *p++ = (uint8_t)n;
    if (n) {
        memcpy(p, t, n);
    }
    return p + n;
}

static size_t text_size(const char *t)
{
    size_t n = t ? strlen(t) : 0;
    return 1 + (n > IRH_MAX_TEXT ? IRH_MAX_TEXT : n);
}

// Starts a message of payload len in out; NULL if it doesn't fit.
static uint8_t *start(uint8_t *out, size_t cap, uint8_t type, size_t len)
{
    if (len > IRH_MAX_PAYLOAD || cap < IRH_HDR + len) {
        return NULL;
    }
    out[0] = IRH_MAGIC;
    out[1] = type;
    put16(out + 2, (uint16_t)len);
    return out + IRH_HDR;
}

size_t irh_build(uint8_t *out, size_t cap, uint8_t type, const uint8_t *payload, size_t len)
{
    uint8_t *p = start(out, cap, type, len);
    if (!p) {
        return 0;
    }
    if (len) {
        memcpy(p, payload, len);
    }
    return IRH_HDR + len;
}

size_t irh_build_hello(uint8_t *out, size_t cap, uint16_t version)
{
    uint8_t *p = start(out, cap, IRH_HELLO, 2);
    if (!p) {
        return 0;
    }
    put16(p, version);
    return IRH_HDR + 2;
}

size_t irh_build_caps(uint8_t *out, size_t cap, const irh_caps *c)
{
    size_t len = 2 + 1 + 2 + 2 + 1 + text_size(c->firmware);
    uint8_t *p = start(out, cap, IRH_CAPS, len);
    if (!p) {
        return 0;
    }
    p = put16(p, IRH_VERSION);
    *p++ = c->bauds;
    p = put16(p, c->tx_queue);
    p = put16(p, c->echo_guard_us);
    *p++ = c->modes;
    put_text(p, c->firmware);
    return IRH_HDR + len;
}

size_t irh_build_claim(uint8_t *out, size_t cap, uint8_t mode, uint8_t flags)
{
    uint8_t pl[2] = {mode, flags};
    return irh_build(out, cap, IRH_CLAIM, pl, 2);
}

size_t irh_build_claimed(uint8_t *out, size_t cap, uint8_t mode, uint32_t data_window)
{
    uint8_t *p = start(out, cap, IRH_CLAIMED, 5);
    if (!p) {
        return 0;
    }
    *p++ = mode;
    put32(p, data_window);
    return IRH_HDR + 5;
}

size_t irh_build_refused(uint8_t *out, size_t cap, uint8_t mode, uint8_t holder, const char *reason)
{
    size_t len = 2 + text_size(reason);
    uint8_t *p = start(out, cap, IRH_REFUSED, len);
    if (!p) {
        return 0;
    }
    *p++ = mode;
    *p++ = holder;
    put_text(p, reason);
    return IRH_HDR + len;
}

size_t irh_build_released(uint8_t *out, size_t cap, uint8_t reason)
{
    return irh_build(out, cap, IRH_RELEASED, &reason, 1);
}

size_t irh_build_ping(uint8_t *out, size_t cap, uint32_t cookie)
{
    uint8_t pl[4];
    put32(pl, cookie);
    return irh_build(out, cap, IRH_PING, pl, 4);
}

size_t irh_build_pong(uint8_t *out, size_t cap, uint32_t cookie, uint64_t time_us)
{
    uint8_t *p = start(out, cap, IRH_PONG, 12);
    if (!p) {
        return 0;
    }
    p = put32(p, cookie);
    put64(p, time_us);
    return IRH_HDR + 12;
}

size_t irh_build_err(uint8_t *out, size_t cap, uint8_t code, uint8_t about, const char *text)
{
    size_t len = 2 + text_size(text);
    uint8_t *p = start(out, cap, IRH_ERR, len);
    if (!p) {
        return 0;
    }
    *p++ = code;
    *p++ = about;
    put_text(p, text);
    return IRH_HDR + len;
}

size_t irh_build_tx(uint8_t *out, size_t cap, uint32_t seq, uint32_t baud, uint8_t flags,
                    const uint8_t *bytes, size_t n)
{
    uint8_t *p = start(out, cap, IRH_TX, 9 + n);
    if (!p) {
        return 0;
    }
    p = put32(p, seq);
    p = put32(p, baud);
    *p++ = flags;
    if (n) {
        memcpy(p, bytes, n);
    }
    return IRH_HDR + 9 + n;
}

size_t irh_build_tx_done(uint8_t *out, size_t cap, uint32_t seq, uint64_t time_us, uint8_t status)
{
    uint8_t *p = start(out, cap, IRH_TX_DONE, 13);
    if (!p) {
        return 0;
    }
    p = put32(p, seq);
    p = put64(p, time_us);
    *p = status;
    return IRH_HDR + 13;
}

size_t irh_build_set_rx(uint8_t *out, size_t cap, uint32_t baud)
{
    uint8_t pl[4];
    put32(pl, baud);
    return irh_build(out, cap, IRH_SET_RX, pl, 4);
}

size_t irh_build_rx_set(uint8_t *out, size_t cap, uint32_t baud, uint64_t time_us)
{
    uint8_t *p = start(out, cap, IRH_RX_SET, 12);
    if (!p) {
        return 0;
    }
    p = put32(p, baud);
    put64(p, time_us);
    return IRH_HDR + 12;
}

size_t irh_build_rx(uint8_t *out, size_t cap, uint32_t baud, uint8_t flags, uint64_t start_us,
                    uint64_t end_us, uint8_t errors, const uint8_t *bytes, size_t n)
{
    uint8_t *p = start(out, cap, IRH_RX, 22 + n);
    if (!p) {
        return 0;
    }
    p = put32(p, baud);
    *p++ = flags;
    p = put64(p, start_us);
    p = put64(p, end_us);
    *p++ = errors;
    if (n) {
        memcpy(p, bytes, n);
    }
    return IRH_HDR + 22 + n;
}

// --- Session ---

const char *irh_mode_name(uint8_t mode)
{
    switch (mode) {
    case IRH_MODE_RAW: return "raw";
    case IRH_MODE_PALM: return "Palm sync";
    case IRH_MODE_CE: return "CE sync";
    default: return "none";
    }
}

// Control replies are small: header, a few fields and a text.
#define REPLY_MAX (IRH_HDR + 16 + 1 + IRH_MAX_TEXT)

static void send(irh_session *s, const uint8_t *msg, size_t n)
{
    if (n && s->io.write) {
        s->io.write(s->io.ctx, msg, n);
        s->n.msgs_out++;
    }
}

static void send_err(irh_session *s, uint8_t code, uint8_t about, const char *text)
{
    uint8_t m[REPLY_MAX];
    send(s, m, irh_build_err(m, sizeof(m), code, about, text));
    s->n.errs++;
}

static void send_released(irh_session *s, uint8_t reason)
{
    uint8_t m[REPLY_MAX];
    send(s, m, irh_build_released(m, sizeof(m), reason));
}

static void parser_reset(irh_session *s)
{
    s->hunting = false;
    s->hn = 0;
    s->len = s->got = 0;
}

uint8_t irh_line_from_pda(bool dtr, bool rts)
{
    return (uint8_t)((dtr ? IRH_LINE_DSR | IRH_LINE_CD : 0) | (rts ? IRH_LINE_CTS : 0));
}

void irh_session_sync(irh_session *s, const irh_sync_io *io, uint8_t *out)
{
    s->sync_on = true;
    s->sync = *io;
    s->out = out;
}

void irh_session_raw(irh_session *s, const irh_raw_io *io)
{
    s->raw_on = true;
    s->raw = *io;
}

bool irh_raw_claimed(const irh_session *s)
{
    return s->raw_on && irh_claimed(s) && s->owner->mode == IRH_MODE_RAW;
}

static void raw_wake(irh_session *s)
{
    if (s->raw.wake) {
        s->raw.wake(s->raw.ctx);
    }
}

// The session holds a sync claim.
static bool sync_claimed(const irh_session *s)
{
    return s->sync_on && irh_claimed(s)
           && (s->owner->mode == IRH_MODE_PALM || s->owner->mode == IRH_MODE_CE);
}

// The claim is going: a link up ends for the host, with LINK_DOWN 2 unless
// the port has closed. Its bytes still in the up ring are dropped as they
// are read.
static void sync_drop(irh_session *s, bool tell)
{
    if (!s->link_up) {
        return;
    }
    s->link_up = false;
    if (tell) {
        uint8_t m[IRH_HDR + 1];
        uint8_t reason = IRH_DOWN_RELEASED;
        send(s, m, irh_build(m, sizeof(m), IRH_LINK_DOWN, &reason, 1));
    }
}

void irh_session_init(irh_session *s, uint8_t who, irh_owner *owner, const irh_caps *caps,
                      const irh_io *io, uint8_t *buf)
{
    memset(s, 0, sizeof(*s));
    s->who = who;
    s->owner = owner;
    s->caps = *caps;
    s->io = *io;
    s->buf = buf;
}

bool irh_claimed(const irh_session *s)
{
    return s->owner->holder == s->who;
}

void irh_open(irh_session *s, uint64_t now_us)
{
    if (s->open) {
        irh_close(s);
    }
    s->open = true;
    s->hello = false;
    s->last_us = now_us;
    parser_reset(s);
}

void irh_close(irh_session *s)
{
    sync_drop(s, false);
    irh_owner_release(s->owner, s->who);
    s->open = false;
    s->hello = false;
    parser_reset(s);
}

void irh_tick(irh_session *s, uint64_t now_us)
{
    if (s->open && irh_claimed(s) && now_us - s->last_us >= IRH_CLAIM_TIMEOUT_US) {
        sync_drop(s, true);
        irh_owner_release(s->owner, s->who);
        s->n.timeouts++;
        send_released(s, IRH_REL_TIMEOUT);
    }
}

void irh_take_back(irh_session *s)
{
    if (irh_claimed(s)) {
        sync_drop(s, true);
    }
    if (irh_owner_release(s->owner, s->who)) {
        send_released(s, IRH_REL_TAKEN);
    }
}

static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}

static uint32_t get32(const uint8_t *p)
{
    return get16(p) | (uint32_t)get16(p + 2) << 16;
}

static void on_claim(irh_session *s, const uint8_t *p, uint64_t now_us)
{
    uint8_t mode = p[0];
    if (mode < IRH_MODE_RAW || mode > IRH_MODE_CE) {
        send_err(s, IRH_ERR_BAD, IRH_CLAIM, "no such mode");
        return;
    }
    bool busy = s->io.pollen_busy && s->io.pollen_busy(s->io.ctx);
    const char *why;
    uint8_t holder = irh_owner_claim(s->owner, s->who, mode, p[1] & IRH_CLAIM_FORCE, busy, &why);
    uint8_t m[REPLY_MAX];
    if (holder == IRH_HOLDER_NONE) {
        // A claim over this session's own: its link up ends with LINK_DOWN 2.
        sync_drop(s, true);
    }
    if (holder == IRH_HOLDER_NONE && irh_raw_claimed(s)) {
        // The irda task drops what an older claim left in the queue, up to here.
        if (!rawq_put_start(s->raw.q, s->owner->gen, now_us)) {
            irh_owner_release(s->owner, s->who);
            holder = IRH_HOLDER_POLLEN;
            why = "Pollen is busy, try again";
        } else {
            raw_wake(s);
        }
    }
    if (holder == IRH_HOLDER_NONE) {
        s->n.claims++;
        // Sync modes start with a full window both ways; raw has no DATA.
        uint32_t window = 0;
        if (sync_claimed(s)) {
            window = IRH_SYNC_WINDOW;
            s->window = s->host_credit = IRH_SYNC_WINDOW;
            s->link_up = false;
            if (s->sync.new_claim) {
                s->sync.new_claim(s->sync.ctx);
            }
        }
        send(s, m, irh_build_claimed(m, sizeof(m), mode, window));
    } else {
        s->n.refused++;
        uint8_t held = holder == IRH_HOLDER_POLLEN ? IRH_MODE_NONE : s->owner->mode;
        send(s, m, irh_build_refused(m, sizeof(m), held, holder, why));
    }
}

// DATA from the host: only with a link up and within the window.
static void on_data(irh_session *s, const uint8_t *p, uint16_t len)
{
    if (!s->link_up) {
        send_err(s, IRH_ERR_NOT_CLAIMED, IRH_DATA_H, "no link up");
        return;
    }
    if (len > s->window || len > s->sync.room(s->sync.ctx)) {
        send_err(s, IRH_ERR_BUSY, IRH_DATA_H, "past the window");
        return;
    }
    if (len) {
        s->sync.data(s->sync.ctx, p, len);
        s->window -= len;
        s->n.data_in += len;
    }
}

// TX in a raw claim: into the queue, or TX_DONE 3 if it's full. The irda
// task sends that one in order when the queue still has room to say so.
static void on_tx(irh_session *s, const uint8_t *p, uint16_t len, uint64_t now_us)
{
    int r = rawq_put_tx(s->raw.q, p, len, now_us);
    if (r != RAWQ_QUEUED) {
        s->n.raw_full++;
    }
    if (r == RAWQ_NO_ROOM) {
        uint8_t m[REPLY_MAX];
        send_err(s, IRH_ERR_BUSY, IRH_TX, "TX queue full");
        send(s, m, irh_build_tx_done(m, sizeof(m), get32(p), now_us, RAW_FULL));
    }
    raw_wake(s);
}

// A whole message with its payload in s->buf. False if it wasn't valid (an
// ERR 1, 5 or 6 went back), so it doesn't keep a claim.
static bool dispatch(irh_session *s, uint8_t type, const uint8_t *p, uint16_t len, uint64_t now_us)
{
    uint8_t m[REPLY_MAX];
    if (type == IRH_HELLO) {
        if (len != 2) {
            send_err(s, IRH_ERR_BAD, type, "bad length");
            return false;
        }
        if (get16(p) != IRH_VERSION) {
            send_err(s, IRH_ERR_VERSION, type, "version 1 only");
            return false;
        }
        // A HELLO in a session (after resync) keeps any claim.
        s->hello = true;
        send(s, m, irh_build_caps(m, sizeof(m), &s->caps));
        return true;
    }
    if (!s->hello) {
        send_err(s, IRH_ERR_BAD, type, "HELLO first");
        return false;
    }
    switch (type) {
    case IRH_CLAIM:
        if (len != 2) {
            break;
        }
        on_claim(s, p, now_us);
        return true;
    case IRH_RELEASE:
        if (len != 0) {
            break;
        }
        if (irh_claimed(s)) {
            sync_drop(s, true);
        }
        if (irh_owner_release(s->owner, s->who)) {
            send_released(s, IRH_REL_ASKED);
        } else {
            send_err(s, IRH_ERR_NOT_CLAIMED, type, "not claimed");
        }
        return true;
    case IRH_PING:
        if (len != 4) {
            break;
        }
        send(s, m, irh_build_pong(m, sizeof(m), get32(p), now_us));
        return true;
    case IRH_DATA_H:
    case IRH_CREDIT_H:
    case IRH_LINE_H:
        if (!sync_claimed(s)) {
            send_err(s, IRH_ERR_NOT_CLAIMED, type, s->sync_on ? "no sync claim" : "mode not available");
            return true;
        }
        if (type == IRH_DATA_H) {
            on_data(s, p, len);
            return true;
        }
        if (type == IRH_CREDIT_H && len == 4) {
            uint32_t add = get32(p);
            s->host_credit = add > UINT32_MAX - s->host_credit ? UINT32_MAX : s->host_credit + add;
            return true;
        }
        if (type == IRH_LINE_H && len == 5) {
            s->sync.line(s->sync.ctx, p[0] & (IRH_LINE_DTR | IRH_LINE_RTS), get32(p + 1));
            return true;
        }
        break;
    case IRH_TX:
    case IRH_SET_RX:
        if (!irh_raw_claimed(s)) {
            send_err(s, IRH_ERR_NOT_CLAIMED, type, s->raw_on ? "no raw claim" : "mode not available");
            return true;
        }
        if (type == IRH_TX && len >= 9) {
            on_tx(s, p, len, now_us);
            return true;
        }
        if (type == IRH_SET_RX && len == 4) {
            if (!rawq_put_set_rx(s->raw.q, get32(p), now_us)) {
                send_err(s, IRH_ERR_BUSY, type, "TX queue full");
            }
            raw_wake(s);
            return true;
        }
        break;
    default:
        send_err(s, IRH_ERR_BAD, type, "unknown type");
        return false;
    }
    send_err(s, IRH_ERR_BAD, type, "bad length");
    return false;
}

// One byte while looking for a HELLO: keeps the longest run that could
// still start B7 01 02 00.
static void hunt_byte(irh_session *s, uint8_t b)
{
    s->hdr[s->hn++] = b;
    while (s->hn && memcmp(s->hdr, hello_hdr, s->hn) != 0) {
        memmove(s->hdr, s->hdr + 1, --s->hn);
        s->n.skipped++;
    }
    if (s->hn == IRH_HDR) {
        s->hunting = false;
        s->hn = IRH_HDR;
        s->len = 2;
        s->got = 0;
    }
}

// Starts looking for a HELLO, with the header bytes after the first.
static void start_hunt(irh_session *s, uint8_t code, uint8_t about, const char *text)
{
    send_err(s, code, about, text);
    uint8_t rest[IRH_HDR];
    uint8_t n = s->hn > 0 ? s->hn - 1 : 0;
    memcpy(rest, s->hdr + 1, n);
    s->n.skipped++;
    s->hunting = true;
    s->hn = 0;
    s->len = s->got = 0;
    for (uint8_t i = 0; i < n && s->hunting; i++) {
        hunt_byte(s, rest[i]);
    }
}

void irh_feed(irh_session *s, const uint8_t *data, size_t n, uint64_t now_us)
{
    if (!s->open) {
        return;
    }
    for (size_t i = 0; i < n; i++) {
        uint8_t b = data[i];
        if (s->hunting) {
            hunt_byte(s, b);
            continue;
        }
        if (s->hn < IRH_HDR) {
            s->hdr[s->hn++] = b;
            if (s->hn == 1 && b != IRH_MAGIC) {
                start_hunt(s, IRH_ERR_BAD, 0, "bad start byte");
                continue;
            }
            if (s->hn < IRH_HDR) {
                continue;
            }
            s->len = get16(s->hdr + 2);
            s->got = 0;
            if (s->len > IRH_MAX_PAYLOAD) {
                start_hunt(s, IRH_ERR_TOO_LONG, s->hdr[1], "too long");
                continue;
            }
        } else {
            s->buf[s->got++] = b;
        }
        if (s->got == s->len) {
            uint8_t type = s->hdr[1];
            uint16_t len = s->len;
            s->hn = 0;
            s->len = s->got = 0;
            s->n.msgs_in++;
            if (dispatch(s, type, s->buf, len, now_us)) {
                s->last_us = now_us;
            }
        }
    }
}

// --- Sync mode's data to the host ---

// Sends up's bytes before limit as DATA while the host has credit; with no
// link up they're dropped. True once all of them are gone.
static bool send_up(irh_session *s, bytering *up, uint32_t limit)
{
    for (;;) {
        uint32_t left = limit - up->tail;
        if (left == 0 || left > (uint32_t)bytering_used(up)) {
            return true;
        }
        const uint8_t *p;
        size_t k = bytering_peek(up, &p);
        if (k > left) {
            k = left;
        }
        if (!k) {
            return true;
        }
        if (s->link_up && s->open && s->hello) {
            if (!s->host_credit) {
                return false;
            }
            if (k > s->host_credit) {
                k = s->host_credit;
            }
            if (k > IRH_MAX_PAYLOAD) {
                k = IRH_MAX_PAYLOAD;
            }
            send(s, s->out, irh_build(s->out, IRH_HDR + IRH_MAX_PAYLOAD, IRH_DATA_P, p, k));
            s->host_credit -= (uint32_t)k;
            s->n.data_out += (uint32_t)k;
        }
        bytering_consume(up, k);
    }
}

static uint8_t *put_hints_name(uint8_t *p, const irh_sync_event *ev)
{
    uint8_t hl = ev->hint_len > IRH_HINTS_MAX ? IRH_HINTS_MAX : ev->hint_len;
    *p++ = hl;
    memcpy(p, ev->hints, hl);
    p += hl;
    char name[IRH_NAME_MAX + 1];
    memcpy(name, ev->name, IRH_NAME_MAX);
    name[IRH_NAME_MAX] = 0;
    return put_text(p, name);
}

bool irh_sync_deliver(irh_session *s, bytering *up, const irh_sync_event *ev)
{
    if (!send_up(s, up, ev->pos)) {
        return false;
    }
    uint8_t m[IRH_HDR + 16 + IRH_HINTS_MAX + IRH_NAME_MAX];
    uint8_t *p = m + IRH_HDR;
    uint8_t type = 0;
    switch (ev->type) {
    case IRH_EV_LINK_UP: {
        uint8_t want = ev->code == IRH_KIND_PALM ? IRH_MODE_PALM : IRH_MODE_CE;
        s->link_up = sync_claimed(s) && s->owner->mode == want && s->open && s->hello;
        if (!s->link_up) {
            return true;
        }
        s->link_kind = ev->code;
        s->n.links++;
        type = IRH_LINK_UP;
        *p++ = ev->code;
        p = put32(p, ev->addr);
        p = put_hints_name(p, ev);
        break;
    }
    case IRH_EV_LINK_DOWN:
        if (!s->link_up) {
            return true;
        }
        s->link_up = false;
        type = IRH_LINK_DOWN;
        *p++ = ev->code;
        break;
    case IRH_EV_LINE:
        if (!s->link_up) {
            return true;
        }
        type = IRH_LINE_P;
        *p++ = ev->code;
        p = put32(p, ev->rate);
        break;
    default:
        return true;
    }
    size_t len = (size_t)(p - m - IRH_HDR);
    m[0] = IRH_MAGIC;
    m[1] = type;
    put16(m + 2, (uint16_t)len);
    send(s, m, IRH_HDR + len);
    return true;
}

void irh_sync_flush(irh_session *s, bytering *up, uint32_t limit)
{
    send_up(s, up, limit);
}

void irh_sync_tick(irh_session *s)
{
    if (!sync_claimed(s) || !s->open || !s->hello) {
        return;
    }
    size_t room = s->sync.room(s->sync.ctx);
    if (room > IRH_SYNC_WINDOW) {
        room = IRH_SYNC_WINDOW;
    }
    if (room <= s->window) {
        return;
    }
    uint32_t gain = (uint32_t)room - s->window;
    if (gain < IRH_CREDIT_STEP && room < IRH_SYNC_WINDOW) {
        return;
    }
    uint8_t m[IRH_HDR + 4];
    uint8_t pl[4];
    put32(pl, gain);
    send(s, m, irh_build(m, sizeof(m), IRH_CREDIT_P, pl, 4));
    s->window = (uint32_t)room;
}
