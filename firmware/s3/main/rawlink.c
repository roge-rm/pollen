// SPDX-License-Identifier: GPL-3.0-or-later
// Raw mode of the IR host link. See rawlink.h and docs/ir-host.md.
#include "rawlink.h"
#include <string.h>
#include "irhost.h"

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++) {
        p[i] = (uint8_t)(v >> (8 * i));
    }
}

bool raw_baud_ok(uint32_t baud)
{
    return baud == 9600 || baud == 19200 || baud == 38400 || baud == 57600 || baud == 115200;
}

uint32_t raw_byte_us(uint32_t baud)
{
    return baud ? 10000000u / baud : 0;
}

// One bit time, rounded up, as ir_set_baud waits for the MCP2122.
static uint32_t bit_us(uint32_t baud)
{
    return 1000000u / baud + 1;
}

// --- Queue ---

void rawq_init(raw_queue *q, uint8_t *buf, uint32_t size, uint32_t limit)
{
    bytering_init(&q->ring, buf, size);
    q->in = q->out = 0;
    q->limit = limit;
}

// Header then payload. The consumer waits until the whole entry is there.
static bool put_entry(raw_queue *q, uint8_t kind, const uint8_t *p, size_t len, uint64_t now,
                      size_t keep)
{
    if (bytering_room(&q->ring) < RAWQ_HDR + len + keep) {
        return false;
    }
    uint8_t h[RAWQ_HDR] = {kind, (uint8_t)len, (uint8_t)(len >> 8)};
    for (int i = 0; i < 8; i++) {
        h[3 + i] = (uint8_t)(now >> (8 * i));
    }
    bytering_put(&q->ring, h, RAWQ_HDR);
    if (len) {
        bytering_put(&q->ring, p, len);
    }
    return true;
}

int rawq_put_tx(raw_queue *q, const uint8_t *p, size_t len, uint64_t now_us)
{
    uint32_t n = (uint32_t)(len - 9);
    uint32_t held = q->in - __atomic_load_n(&q->out, __ATOMIC_ACQUIRE);
    if (held + n <= q->limit && put_entry(q, RAWQ_TX, p, len, now_us, RAW_RESERVE)) {
        __atomic_store_n(&q->in, q->in + n, __ATOMIC_RELEASE);
        return RAWQ_QUEUED;
    }
    // seq and flags, for the irda task to end the burst in order.
    uint8_t f[5];
    memcpy(f, p, 4);
    f[4] = p[8];
    return put_entry(q, RAWQ_FULL, f, sizeof(f), now_us, 0) ? RAWQ_REFUSED : RAWQ_NO_ROOM;
}

bool rawq_put_set_rx(raw_queue *q, uint32_t baud, uint64_t now_us)
{
    uint8_t b[4];
    put32(b, baud);
    return put_entry(q, RAWQ_SET_RX, b, 4, now_us, 0);
}

bool rawq_put_start(raw_queue *q, uint16_t gen, uint64_t now_us)
{
    uint8_t b[2] = {(uint8_t)gen, (uint8_t)(gen >> 8)};
    return put_entry(q, RAWQ_START, b, 2, now_us, 0);
}

// Consumer: n bytes from off past the read position, across the wrap.
static void ring_copy(const bytering *r, uint32_t off, uint8_t *out, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        out[i] = r->buf[(r->tail + off + i) & (r->size - 1)];
    }
}

typedef struct {
    uint8_t kind;
    uint16_t len;
    uint64_t at;
} entry_hdr;

// Consumer: the next whole entry's header, false if none is there yet.
static bool next_entry(raw_queue *q, entry_hdr *e)
{
    size_t used = bytering_used(&q->ring);
    if (used < RAWQ_HDR) {
        return false;
    }
    uint8_t h[RAWQ_HDR];
    ring_copy(&q->ring, 0, h, RAWQ_HDR);
    e->kind = h[0];
    e->len = (uint16_t)(h[1] | h[2] << 8);
    e->at = 0;
    for (int i = 7; i >= 0; i--) {
        e->at = e->at << 8 | h[3 + i];
    }
    return used >= (size_t)RAWQ_HDR + e->len;
}

// Consumer: drops an entry, and its TX bytes from the count.
static void drop_entry(raw_queue *q, const entry_hdr *e)
{
    if (e->kind == RAWQ_TX && e->len >= 9) {
        __atomic_store_n(&q->out, q->out + (e->len - 9u), __ATOMIC_RELEASE);
    }
    bytering_consume(&q->ring, RAWQ_HDR + e->len);
}

void rawq_drain(raw_queue *q)
{
    entry_hdr e;
    while (next_entry(q, &e) && e.kind != RAWQ_START) {
        drop_entry(q, &e);
    }
}

// --- Messages to the host ---

static void send(raw_link *r, const uint8_t *m, size_t n)
{
    if (n && r->io.send) {
        r->io.send(r->io.ctx, m, n);
    }
}

static void send_tx_done(raw_link *r, uint32_t seq, uint64_t t, uint8_t status)
{
    uint8_t m[IRH_HDR + 13];
    send(r, m, irh_build_tx_done(m, sizeof(m), seq, t, status));
}

static void send_err_baud(raw_link *r, uint8_t about)
{
    uint8_t m[IRH_HDR + 32];
    send(r, m, irh_build_err(m, sizeof(m), IRH_ERR_BAUD, about, "unsupported baud"));
}

// --- RX ---

static uint32_t quiet_us(uint32_t baud)
{
    uint32_t q = 4 * raw_byte_us(baud);
    return q < RAW_QUIET_MIN_US ? RAW_QUIET_MIN_US : q;
}

// Sends the piece; last ends the burst with its end time.
static void emit(raw_link *r, bool last)
{
    uint8_t m[IRH_HDR + 22 + RAW_PIECE_MAX];
    uint8_t errs = r->rx_err | (r->echo_flag ? RAW_RX_ECHO : 0);
    uint64_t start = r->plen ? r->piece_start : r->last_end;
    size_t n = irh_build_rx(m, sizeof(m), r->baud, last ? 0 : RAW_MORE, start,
                            last ? r->last_end : 0, errs, r->piece, r->plen);
    send(r, m, n);
    r->n.rx_pieces++;
    r->plen = 0;
    r->rx_err = 0;
    r->echo_flag = false;
    if (last) {
        r->rx_burst = false;
        r->n.rx_bursts++;
    }
}

// A burst being heard ends now: before a speed change or our own TX.
static void end_rx(raw_link *r)
{
    if (r->rx_burst) {
        emit(r, true);
    }
}

void raw_rx(raw_link *r, const uint8_t *d, size_t n, uint64_t last_end_us, uint8_t errs)
{
    if (!r->on) {
        return;
    }
    if (r->muted) {
        if (n) {
            r->n.echo += (uint32_t)n;
            r->echo_flag = true;
        }
        return;
    }
    if (errs & RAW_RX_FRAMING) {
        r->n.framing++;
    }
    if (errs & RAW_RX_OVERFLOW) {
        r->n.overflow++;
    }
    r->rx_err |= errs;
    uint32_t bt = raw_byte_us(r->baud);
    for (size_t i = 0; i < n; i++) {
        uint64_t back = (uint64_t)(n - 1 - i) * bt;
        uint64_t end = last_end_us > back ? last_end_us - back : 0;
        if (r->plen == 0) {
            r->piece_start = end > bt ? end - bt : 0;
        }
        r->piece[r->plen++] = d[i];
        r->rx_burst = true;
        r->last_end = end;
        r->n.rx_bytes++;
        if (d[i] == 0xC1) {
            emit(r, true);
        } else if (r->plen == RAW_PIECE_MAX) {
            emit(r, false);
        }
    }
}

// --- TX ---

void raw_start(raw_link *r, const raw_io *io, raw_queue *q, uint16_t gen, uint32_t baud)
{
    memset(r, 0, sizeof(*r));
    r->io = *io;
    r->q = q;
    r->gen = gen;
    r->baud = baud;
    r->on = true;
    r->seeking = true;
}

void raw_stop(raw_link *r)
{
    r->on = false;
}

// A burst's TX_DONE: its last bit leaves the LED one bit time after the UART.
static void finish(raw_link *r, uint64_t t)
{
    raw_done d = r->done[0];
    memmove(r->done, r->done + 1, (size_t)(r->ndone - 1) * sizeof(raw_done));
    r->ndone--;
    uint64_t end = t + bit_us(r->baud);
    send_tx_done(r, d.seq, end, d.status);
    if (end + RAW_ECHO_GUARD_US > r->mute_until) {
        r->mute_until = end + RAW_ECHO_GUARD_US;
    }
}

// The open burst ends: TX_DONE once its bytes have left.
static void end_burst(raw_link *r, uint8_t status, uint64_t now)
{
    raw_done *d = &r->done[r->ndone++];
    d->seq = r->seq;
    d->status = status;
    d->pos = r->written;
    d->pred = r->busy_until > now ? r->busy_until : now;
    r->open = false;
    r->n.tx_bursts++;
    if (status == RAW_CUT) {
        r->n.cut++;
    } else if (status == RAW_FULL) {
        r->n.full++;
    }
}

// The rest of burst seq is thrown away: it has had its TX_DONE.
static void drop_rest(raw_link *r, uint32_t seq, bool more)
{
    r->dropping = more;
    r->drop_seq = seq;
}

// Ends the bursts whose bytes have left. The UART only says when all of
// them have, so earlier ones go by the byte count.
static void tx_check(raw_link *r, uint64_t now)
{
    if (!r->tx_active) {
        while (r->ndone) {
            finish(r, r->done[0].pred < now ? r->done[0].pred : now);
        }
        return;
    }
    uint32_t bt = raw_byte_us(r->baud);
    // Idle well before the byte count says is the UART not started yet.
    if (now + bt >= r->busy_until && r->io.tx_idle(r->io.ctx)) {
        uint64_t end = r->busy_until;
        if (end < r->seen_busy) {
            end = r->seen_busy;
        }
        if (end > now) {
            end = now;
        }
        r->tx_active = false;
        r->busy_until = end;
        // The last bytes written left at end; earlier bursts by the count.
        while (r->ndone) {
            bool last = r->done[0].pos == r->written;
            finish(r, !last && r->done[0].pred < end ? r->done[0].pred : end);
        }
        return;
    }
    r->seen_busy = now;
    while (r->ndone && r->done[0].pos < r->written && r->done[0].pred <= now) {
        finish(r, r->done[0].pred);
    }
}

static uint32_t ahead_bytes(uint32_t baud)
{
    uint32_t n = RAW_AHEAD_US / raw_byte_us(baud);
    return n < RAW_AHEAD_MIN ? RAW_AHEAD_MIN : n;
}

// Bytes the UART may take now: those ahead of the wire stay under the limit.
static uint32_t uart_room(const raw_link *r, uint64_t now)
{
    uint32_t bt = raw_byte_us(r->baud);
    uint32_t pending = r->busy_until > now ? (uint32_t)((r->busy_until - now) / bt) + 1 : 0;
    uint32_t ahead = ahead_bytes(r->baud);
    return pending < ahead ? ahead - pending : 0;
}

static void write_bytes(raw_link *r, uint64_t now, uint32_t room)
{
    while (r->entry_left && room) {
        const uint8_t *p;
        size_t k = bytering_peek(&r->q->ring, &p);
        if (k > r->entry_left) {
            k = r->entry_left;
        }
        if (k > room) {
            k = room;
        }
        r->io.write(r->io.ctx, p, k);
        bytering_consume(&r->q->ring, k);
        __atomic_store_n(&r->q->out, r->q->out + (uint32_t)k, __ATOMIC_RELEASE);
        if (r->busy_until < now) {
            r->busy_until = now;
        }
        r->busy_until += (uint64_t)k * 10000000u / r->baud;
        r->seen_busy = now;
        r->tx_active = true;
        r->written += (uint32_t)k;
        r->entry_left -= (uint32_t)k;
        r->n.tx_bytes += (uint32_t)k;
        room -= (uint32_t)k;
    }
}

static void set_baud(raw_link *r, uint32_t baud)
{
    if (baud != r->baud) {
        end_rx(r);
        r->io.set_baud(r->io.ctx, baud);
        r->baud = baud;
    }
}

// Seeking: drops entries up to this claim's START. Else drops nothing.
static bool seek(raw_link *r)
{
    entry_hdr e;
    while (r->seeking && next_entry(r->q, &e)) {
        bool mine = false;
        if (e.kind == RAWQ_START && e.len == 2) {
            uint8_t g[2];
            ring_copy(&r->q->ring, RAWQ_HDR, g, 2);
            mine = (uint16_t)(g[0] | g[1] << 8) == r->gen;
        }
        drop_entry(r->q, &e);
        if (mine) {
            r->seeking = false;
        }
    }
    return !r->seeking;
}

// One queue entry. False to stop for now: it waits for the UART or a slot.
static bool take_entry(raw_link *r, uint64_t now, bool *blocked)
{
    entry_hdr e;
    if (!next_entry(r->q, &e)) {
        return false;
    }
    // Room for the open burst's end and the next one's.
    if (r->ndone > RAW_INFLIGHT - 2) {
        return false;
    }
    uint8_t h[9];
    bool tx_busy = r->open || r->tx_active || r->ndone;
    switch (e.kind) {
    case RAWQ_TX: {
        if (e.len < 9) {
            drop_entry(r->q, &e);
            return true;
        }
        ring_copy(&r->q->ring, RAWQ_HDR, h, 9);
        uint32_t seq = get32(h), baud = get32(h + 4);
        bool more = h[8] & RAW_MORE;
        uint32_t len = e.len - 9u;
        if (r->dropping && seq == r->drop_seq) {
            r->n.dropped += len;
            drop_entry(r->q, &e);
            r->dropping = more;
            return true;
        }
        r->dropping = false;
        if (r->open && seq != r->seq) {
            // A new seq ends the one still waiting for pieces.
            end_burst(r, RAW_CUT, now);
        }
        if (!r->open) {
            if (!raw_baud_ok(baud)) {
                send_err_baud(r, IRH_TX);
                send_tx_done(r, seq, now, RAW_BAD_BAUD);
                r->n.bad_baud++;
                r->n.dropped += len;
                drop_entry(r->q, &e);
                drop_rest(r, seq, more);
                return true;
            }
            if (baud != r->baud) {
                if (r->tx_active || r->ndone) {
                    *blocked = true;
                    return false;
                }
                set_baud(r, baud);
            }
            if (!r->muted) {
                end_rx(r);
                r->muted = true;
            }
            r->open = true;
            r->seq = seq;
        }
        r->last_arrival = e.at;
        bytering_consume(&r->q->ring, RAWQ_HDR + 9);
        r->entry = true;
        r->entry_left = len;
        r->entry_more = more;
        return true;
    }
    case RAWQ_SET_RX: {
        if (tx_busy) {
            *blocked = true;
            return false;
        }
        uint8_t b[4];
        ring_copy(&r->q->ring, RAWQ_HDR, b, 4);
        uint32_t baud = get32(b);
        drop_entry(r->q, &e);
        if (!raw_baud_ok(baud)) {
            send_err_baud(r, IRH_SET_RX);
            return true;
        }
        set_baud(r, baud);
        uint8_t m[IRH_HDR + 12];
        send(r, m, irh_build_rx_set(m, sizeof(m), baud, now));
        return true;
    }
    case RAWQ_FULL: {
        ring_copy(&r->q->ring, RAWQ_HDR, h, 5);
        uint32_t seq = get32(h);
        bool more = h[4] & RAW_MORE;
        drop_entry(r->q, &e);
        if (r->dropping && seq == r->drop_seq) {
            r->dropping = more;
            return true;
        }
        if (r->open && seq == r->seq) {
            end_burst(r, RAW_FULL, now);
        } else {
            if (r->open) {
                end_burst(r, RAW_CUT, now);
            }
            send_tx_done(r, seq, now, RAW_FULL);
            r->n.full++;
        }
        drop_rest(r, seq, more);
        return true;
    }
    default:
        // An older claim's START, or nothing we know.
        drop_entry(r->q, &e);
        return true;
    }
}

// The open burst's next piece (or its TX_DONE 3) is at the head of the
// queue and came in time. Anything else there, such as a SET_RX, waits
// behind the burst, so it doesn't keep the burst open.
static bool next_piece_waiting(raw_link *r)
{
    entry_hdr e;
    if (!next_entry(r->q, &e) || (e.kind != RAWQ_TX && e.kind != RAWQ_FULL) || e.len < 4 ||
        e.at > r->last_arrival + RAW_LATE_US) {
        return false;
    }
    uint8_t h[4];
    ring_copy(&r->q->ring, RAWQ_HDR, h, 4);
    return get32(h) == r->seq;
}

raw_wait raw_step(raw_link *r, uint64_t now)
{
    raw_wait w = {UINT64_MAX, false};
    if (!r->on) {
        return w;
    }
    if (!seek(r)) {
        w.at = now + 1000;
        return w;
    }
    tx_check(r, now);

    // Writes and entries until the UART or the queue says wait.
    bool blocked = false;
    bool room_wait = false;
    for (;;) {
        if (r->entry) {
            uint32_t room = uart_room(r, now);
            write_bytes(r, now, room);
            if (r->entry_left) {
                room_wait = true;
                break;
            }
            r->entry = false;
            if (!r->entry_more) {
                end_burst(r, RAW_SENT, now);
            }
            continue;
        }
        if (!take_entry(r, now, &blocked)) {
            break;
        }
    }
    if (r->open && !r->entry && now >= r->last_arrival + RAW_LATE_US && !next_piece_waiting(r)) {
        uint32_t seq = r->seq;
        end_burst(r, RAW_CUT, now);
        drop_rest(r, seq, true);
    }
    // A burst with nothing written ends at once.
    if (!r->tx_active && r->ndone) {
        tx_check(r, now);
    }
    if (r->muted && !r->open && !r->entry && !r->tx_active && !r->ndone && now >= r->mute_until) {
        // The echo window is over: what the receiver still holds is ours.
        size_t k = r->io.rx_flush ? r->io.rx_flush(r->io.ctx) : 0;
        if (k) {
            r->n.echo += (uint32_t)k;
            r->echo_flag = true;
        }
        r->muted = false;
    }

    // RX pieces that are due.
    uint32_t quiet = quiet_us(r->baud);
    if (r->rx_burst && now >= r->last_end + quiet) {
        emit(r, true);
    } else if (r->plen && now >= r->piece_start + RAW_PIECE_US) {
        emit(r, false);
    }

#define WANT(t, p) do { \
        uint64_t t_ = (t); \
        if (t_ < w.at || (t_ == w.at && (p))) { w.at = t_; w.precise = (p); } \
    } while (0)
    uint32_t bt = raw_byte_us(r->baud);
    if (room_wait) {
        uint64_t half = (uint64_t)ahead_bytes(r->baud) * bt / 2;
        WANT(r->busy_until > half ? r->busy_until - half : now, false);
    }
    if (r->tx_active) {
        bool last_due = r->ndone && r->done[r->ndone - 1].pos == r->written;
        if (last_due || blocked) {
            if (now < r->busy_until) {
                WANT(r->busy_until, true);
            } else if (now < r->busy_until + 5000) {
                WANT(now + 20, true);
            } else {
                WANT(now + 1000, false);
            }
        } else if (r->ndone) {
            WANT(r->done[0].pred, false);
        } else {
            WANT(r->busy_until > now ? r->busy_until : now + 1000, false);
        }
    }
    if (blocked && !r->tx_active && !r->open) {
        // What it waited for has just ended.
        WANT(now, false);
    }
    if (r->muted && !r->open && !r->tx_active && !r->ndone) {
        WANT(r->mute_until, true);
    }
    if (r->open && !r->entry) {
        WANT(r->last_arrival + RAW_LATE_US, false);
    }
    if (r->rx_burst) {
        WANT(r->last_end + quiet, false);
    }
    if (r->plen) {
        WANT(r->piece_start + RAW_PIECE_US, false);
    }
#undef WANT
    if (w.at < now) {
        w.at = now;
    }
    return w;
}
