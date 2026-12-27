// SPDX-License-Identifier: GPL-3.0-or-later
// Raw mode (rawlink.c and the raw parts of irhost.c): the queue, TX pieces,
// speeds, TX_DONE statuses and times, SET_RX order, RX pieces, errors and
// the echo window, on a simulated UART and clock, and the raw fixtures
// replayed byte for byte.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "check.h"
#include "irhost.h"
#include "rawlink.h"

// --- A simulated UART: bytes leave back to back at the baud, from when
// they're written or when the one before has left. ---

typedef struct {
    uint64_t now;
    uint32_t baud;
    uint64_t tx_end;            // when the last byte written leaves
    uint64_t lag;               // the UART goes idle this much after tx_end
    bool gap;                   // a write found the UART idle after bytes had gone
    uint8_t wire[8192];
    size_t wn;
    uint64_t first_write;
    int writes;
    int baud_sets;
    uint32_t set_to;
    uint64_t set_at;
    bool set_busy;              // set_baud came with TX not idle
    size_t rx_held;             // bytes the receiver holds
    int flushes;
    uint64_t flush_at;
    uint8_t h[65536];           // to the host
    size_t hn;
} sim;

static sim u;

static void s_write(void *ctx, const uint8_t *d, size_t n)
{
    (void)ctx;
    if (u.wn && u.now > u.tx_end) {
        u.gap = true;
    }
    if (!u.writes++) {
        u.first_write = u.now;
    }
    if (u.tx_end < u.now) {
        u.tx_end = u.now;
    }
    u.tx_end += (uint64_t)n * 10000000u / u.baud;
    if (u.wn + n <= sizeof(u.wire)) {
        memcpy(u.wire + u.wn, d, n);
    }
    u.wn += n;
}

static bool s_idle(void *ctx)
{
    (void)ctx;
    return u.now >= u.tx_end + u.lag;
}

static void s_baud(void *ctx, uint32_t baud)
{
    (void)ctx;
    if (u.now < u.tx_end + u.lag) {
        u.set_busy = true;
    }
    u.baud = baud;
    u.baud_sets++;
    u.set_to = baud;
    u.set_at = u.now;
}

static size_t s_flush(void *ctx)
{
    (void)ctx;
    size_t n = u.rx_held;
    u.rx_held = 0;
    u.flushes++;
    u.flush_at = u.now;
    return n;
}

static void s_send(void *ctx, const uint8_t *m, size_t n)
{
    (void)ctx;
    if (u.hn + n <= sizeof(u.h)) {
        memcpy(u.h + u.hn, m, n);
    }
    u.hn += n;
}

static const raw_io sio = {s_write, s_idle, s_baud, s_flush, s_send, NULL};

static uint8_t qbuf[RAW_RING_SIZE];
static raw_queue q;
static raw_link r;

static void setup(uint32_t limit)
{
    memset(&u, 0, sizeof(u));
    u.baud = 9600;
    rawq_init(&q, qbuf, RAW_RING_SIZE, limit);
    rawq_put_start(&q, 1, 0);
    raw_start(&r, &sio, &q, 1, 9600);
}

// Steps the raw link at each time it asks for, up to t.
static void run_to(uint64_t t)
{
    for (int i = 0; i < 100000; i++) {
        raw_wait w = raw_step(&r, u.now);
        if (w.at > t) {
            break;
        }
        u.now = w.at > u.now ? w.at : u.now + 1;
    }
    if (u.now < t) {
        u.now = t;
    }
    raw_step(&r, u.now);
}

static uint64_t get64(const uint8_t *p)
{
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) {
        v = v << 8 | p[i];
    }
    return v;
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

// The k-th message of type in what went to the host, or NULL.
static const uint8_t *msg(uint8_t type, int k)
{
    size_t at = 0;
    while (at + 4 <= u.hn) {
        uint16_t len = (uint16_t)(u.h[at + 2] | u.h[at + 3] << 8);
        if (u.h[at + 1] == type && k-- == 0) {
            return u.h + at;
        }
        at += 4 + len;
    }
    return NULL;
}

static int count(uint8_t type)
{
    int n = 0;
    while (msg(type, n)) {
        n++;
    }
    return n;
}

static void tx(uint32_t seq, uint32_t baud, uint8_t flags, const uint8_t *d, size_t n)
{
    uint8_t m[IRH_HDR + IRH_MAX_PAYLOAD];
    size_t k = irh_build_tx(m, sizeof(m), seq, baud, flags, d, n);
    CHECK(k > 0);
    rawq_put_tx(&q, m + IRH_HDR, k - IRH_HDR, u.now);
}

static void tx_n(uint32_t seq, uint32_t baud, uint8_t flags, size_t n, uint8_t fill)
{
    static uint8_t d[IRH_MAX_PAYLOAD];
    memset(d, fill, n);
    tx(seq, baud, flags, d, n);
}

// A message that isn't there reads as all 0xEE, so its checks fail.
static const uint8_t *msg_or(uint8_t type, int k)
{
    static uint8_t none[IRH_HDR + 100];
    const uint8_t *m = msg(type, k);
    if (!m) {
        memset(none, 0xEE, sizeof(none));
        none[2] = 22;
        none[3] = 0;
        return none;
    }
    return m;
}

static uint32_t done_seq(int k) { return get32(msg_or(IRH_TX_DONE, k) + 4); }
static uint64_t done_time(int k) { return get64(msg_or(IRH_TX_DONE, k) + 8); }
static uint8_t done_status(int k) { return msg_or(IRH_TX_DONE, k)[16]; }

// RX fields: baud, flags, start, end, errors, bytes.
static uint8_t rx_flags(int k) { return msg_or(IRH_RX, k)[8]; }
static uint64_t rx_start(int k) { return get64(msg_or(IRH_RX, k) + 9); }
static uint64_t rx_end(int k) { return get64(msg_or(IRH_RX, k) + 17); }
static uint8_t rx_errs(int k) { return msg_or(IRH_RX, k)[25]; }
static int rx_len(int k) { const uint8_t *m = msg_or(IRH_RX, k); return (m[2] | m[3] << 8) - 22; }

// --- Queue ---

static void test_queue(void)
{
    setup(100);
    uint8_t p[9 + 60] = {0, 0, 0, 0, 0x80, 0x25, 0, 0, 0};
    // Fits under the limit, then the next one doesn't: a FULL entry instead.
    CHECK_EQ(rawq_put_tx(&q, p, sizeof(p), 0), RAWQ_QUEUED);
    CHECK_EQ(q.in, 60);
    CHECK_EQ(rawq_put_tx(&q, p, sizeof(p), 0), RAWQ_REFUSED);
    CHECK_EQ(q.in, 60);
    CHECK(rawq_put_set_rx(&q, 9600, 0));
    // A ring with no room left at all: not even the FULL entry.
    static uint8_t small[64];
    raw_queue t;
    rawq_init(&t, small, sizeof(small), 1000);
    uint8_t p2[9 + 20] = {0};
    CHECK_EQ(rawq_put_tx(&t, p2, sizeof(p2), 0), RAWQ_REFUSED);   // reserve kept
    while (rawq_put_set_rx(&t, 9600, 0)) {
    }
    CHECK_EQ(rawq_put_tx(&t, p2, sizeof(p2), 0), RAWQ_NO_ROOM);

    // Seeking drops what's before this claim's START; drain stops at one.
    rawq_init(&q, qbuf, RAW_RING_SIZE, 1000);
    rawq_put_tx(&q, p, sizeof(p), 0);
    rawq_put_start(&q, 7, 0);
    rawq_put_tx(&q, p, sizeof(p), 0);
    rawq_drain(&q);
    CHECK_EQ(q.out, 60);
    CHECK_EQ(bytering_used(&q.ring), RAWQ_HDR + 2 + RAWQ_HDR + sizeof(p));
    memset(&u, 0, sizeof(u));
    u.baud = 9600;
    raw_start(&r, &sio, &q, 7, 9600);
    raw_step(&r, 0);
    CHECK(!r.seeking);
    CHECK_EQ(u.wn, 60);
    // Until its START comes, nothing is taken.
    rawq_init(&q, qbuf, RAW_RING_SIZE, 1000);
    rawq_put_tx(&q, p, sizeof(p), 0);
    raw_start(&r, &sio, &q, 9, 9600);
    u.wn = 0;
    raw_step(&r, 0);
    CHECK(r.seeking);
    CHECK_EQ(u.wn, 0);
    rawq_put_start(&q, 9, 0);
    rawq_put_tx(&q, p, sizeof(p), 0);
    raw_step(&r, 10);
    CHECK_EQ(u.wn, 60);
}

// --- TX ---

static void test_tx_pieces(void)
{
    setup(RAW_TX_QUEUE);
    u.now = 1000;
    static const uint8_t a[] = {0xC0, 0xFF, 0x3F}, b[] = {0x01, 0x02, 0xC1};
    tx(5, 9600, RAW_MORE, a, sizeof(a));
    run_to(1000);
    // The first piece goes at once, muted from the start.
    CHECK_EQ(u.wn, 3);
    CHECK_EQ(u.first_write, 1000);
    CHECK(r.muted);
    CHECK_EQ(count(IRH_TX_DONE), 0);
    // The second follows before the first has left: no gap.
    run_to(2000);
    tx(5, 9600, 0, b, sizeof(b));
    run_to(2000);
    CHECK_EQ(u.wn, 6);
    CHECK(!u.gap);
    CHECK(memcmp(u.wire, "\xC0\xFF\x3F\x01\x02\xC1", 6) == 0);
    CHECK_EQ(count(IRH_TX_DONE), 0);
    // TX_DONE when the last byte has left plus one bit time.
    uint64_t end = 1000 + 3 * 10000000ull / 9600 + 3 * 10000000ull / 9600;
    run_to(end - 1);
    CHECK_EQ(count(IRH_TX_DONE), 0);
    run_to(end + 1000);
    CHECK_EQ(count(IRH_TX_DONE), 1);
    CHECK_EQ(done_seq(0), 5);
    CHECK_EQ(done_status(0), RAW_SENT);
    CHECK_EQ(done_time(0), end + 105);
    // Unmuted echo_guard_us after that, flushing the receiver then.
    CHECK(!r.muted);
    CHECK_EQ(u.flushes, 1);
    CHECK_EQ(u.flush_at, end + 105 + RAW_ECHO_GUARD_US);
    CHECK_EQ(r.n.tx_bursts, 1);
    CHECK_EQ(r.n.tx_bytes, 6);
    // A UART that finishes later than the byte count: the time it went idle.
    setup(RAW_TX_QUEUE);
    u.lag = 300;
    tx(6, 9600, 0, a, sizeof(a));
    run_to(100000);
    end = 3 * 10000000ull / 9600;
    CHECK_EQ(count(IRH_TX_DONE), 1);
    CHECK(done_time(0) >= end + 280 + 105 && done_time(0) <= end + 300 + 105);
}

static void test_back_to_back(void)
{
    setup(RAW_TX_QUEUE);
    // Three bursts at 115200 queued together go out with no gap, in order.
    tx_n(1, 115200, 0, 100, 0x11);
    tx_n(2, 115200, 0, 200, 0x22);
    tx_n(3, 115200, 0, 50, 0x33);
    raw_step(&r, 0);
    CHECK_EQ(u.set_to, 115200);
    CHECK(!u.set_busy);
    run_to(1000000);
    CHECK_EQ(u.wn, 350);
    CHECK(!u.gap);
    CHECK(u.wire[0] == 0x11 && u.wire[100] == 0x22 && u.wire[300] == 0x33);
    CHECK_EQ(count(IRH_TX_DONE), 3);
    CHECK(done_seq(0) == 1 && done_seq(1) == 2 && done_seq(2) == 3);
    // The earlier ones by the byte count, the last when the UART went idle.
    uint64_t t1 = 100ull * 10000000 / 115200;
    CHECK(done_time(0) >= t1 && done_time(0) <= t1 + 100);
    CHECK(done_time(1) > done_time(0) && done_time(2) > done_time(1));
    CHECK_EQ(done_time(2), u.tx_end + 9);
    // Muted all along, so the receiver hears nothing of it.
    raw_rx(&r, (const uint8_t *)"x", 1, 0, 0);
    CHECK_EQ(r.n.echo, 0);
    // Only about RAW_AHEAD_US of bytes go to the UART ahead of the wire.
    setup(RAW_TX_QUEUE);
    tx_n(1, 9600, 0, 500, 0x55);
    raw_step(&r, 0);
    CHECK_EQ(u.wn, RAW_AHEAD_MIN);
    run_to(30000);
    CHECK(u.wn > RAW_AHEAD_MIN && u.wn < 120);
    run_to(2000000);
    CHECK_EQ(u.wn, 500);
    CHECK(!u.gap);
    CHECK_EQ(q.out, 500);
}

static void test_speed(void)
{
    setup(RAW_TX_QUEUE);
    tx_n(1, 9600, 0, 10, 0xAA);
    tx_n(2, 57600, 0, 10, 0xBB);
    raw_step(&r, 0);
    // The second waits for the first to leave, then the speed changes.
    CHECK_EQ(u.wn, 10);
    CHECK_EQ(u.baud_sets, 0);
    run_to(100000);
    CHECK_EQ(u.wn, 20);
    CHECK_EQ(u.baud_sets, 1);
    CHECK_EQ(u.set_to, 57600);
    CHECK(!u.set_busy);
    CHECK(u.set_at >= 10 * 10000000ull / 9600);
    CHECK_EQ(count(IRH_TX_DONE), 2);
    // The same speed again changes nothing; pieces after the first keep it.
    tx_n(3, 57600, RAW_MORE, 4, 1);
    tx_n(3, 9600, 0, 4, 2);
    run_to(200000);
    CHECK_EQ(u.baud_sets, 1);
    CHECK_EQ(count(IRH_TX_DONE), 3);
    CHECK_EQ(done_status(2), RAW_SENT);
}

static void test_bad_baud(void)
{
    setup(RAW_TX_QUEUE);
    u.now = 500;
    tx_n(4, 115201, RAW_MORE, 8, 0);
    tx_n(4, 115201, RAW_MORE, 8, 0);
    tx_n(4, 115201, 0, 8, 0);
    run_to(500);
    // ERR 2 about TX, then TX_DONE 1 for the burst; nothing sent or rounded.
    CHECK_EQ(u.wn, 0);
    CHECK_EQ(u.baud_sets, 0);
    const uint8_t *e = msg(IRH_ERR, 0);
    CHECK(e && e[4] == IRH_ERR_BAUD && e[5] == IRH_TX);
    CHECK(e < msg(IRH_TX_DONE, 0));
    CHECK_EQ(count(IRH_TX_DONE), 1);
    CHECK_EQ(done_seq(0), 4);
    CHECK_EQ(done_status(0), RAW_BAD_BAUD);
    CHECK_EQ(done_time(0), 500);
    CHECK_EQ(r.n.dropped, 24);
    CHECK(!r.muted);
    // The same seq after the burst's end is a new burst.
    tx_n(4, 9600, 0, 2, 0);
    run_to(100000);
    CHECK_EQ(u.wn, 2);
    CHECK_EQ(count(IRH_TX_DONE), 2);
    CHECK_EQ(done_status(1), RAW_SENT);
    // SET_RX with a bad baud: ERR 2 about SET_RX and no speed change.
    rawq_put_set_rx(&q, 12345, u.now);
    run_to(u.now + 10);
    e = msg(IRH_ERR, 1);
    CHECK(e && e[4] == IRH_ERR_BAUD && e[5] == IRH_SET_RX);
    CHECK_EQ(count(IRH_RX_SET), 0);
}

static void test_late(void)
{
    setup(RAW_TX_QUEUE);
    u.now = 1000;
    tx_n(7, 9600, RAW_MORE, 2, 0xC0);
    run_to(1000);
    CHECK_EQ(u.wn, 2);
    // No next piece within 100 ms: TX_DONE 2 then.
    run_to(1000 + RAW_LATE_US - 1);
    CHECK_EQ(count(IRH_TX_DONE), 0);
    CHECK(r.muted);
    run_to(1000 + RAW_LATE_US + 10);
    CHECK_EQ(count(IRH_TX_DONE), 1);
    CHECK_EQ(done_seq(0), 7);
    CHECK_EQ(done_status(0), RAW_CUT);
    CHECK_EQ(done_time(0), 1000 + RAW_LATE_US + 105);
    CHECK_EQ(r.n.cut, 1);
    // The rest of that burst is thrown away, up to its last piece.
    tx_n(7, 9600, RAW_MORE, 3, 1);
    tx_n(7, 9600, 0, 3, 2);
    run_to(u.now + 1000);
    CHECK_EQ(u.wn, 2);
    CHECK_EQ(r.n.dropped, 6);
    CHECK_EQ(count(IRH_TX_DONE), 1);
    // A late piece whose bytes still go out: TX_DONE 2 once they've left.
    setup(RAW_TX_QUEUE);
    tx_n(8, 9600, RAW_MORE, 200, 0x10);
    run_to(RAW_LATE_US + 10);
    CHECK_EQ(count(IRH_TX_DONE), 0);
    run_to(500000);
    CHECK_EQ(count(IRH_TX_DONE), 1);
    CHECK_EQ(done_status(0), RAW_CUT);
    CHECK_EQ(done_time(0), u.tx_end + 105);
    // A new seq while one waits for pieces ends that one (status 2) first.
    setup(RAW_TX_QUEUE);
    tx_n(1, 9600, RAW_MORE, 2, 0);
    tx_n(2, 9600, 0, 2, 0);
    run_to(100000);
    CHECK_EQ(count(IRH_TX_DONE), 2);
    CHECK(done_seq(0) == 1 && done_status(0) == RAW_CUT);
    CHECK(done_seq(1) == 2 && done_status(1) == RAW_SENT);
    CHECK(!u.gap);
    // A SET_RX queued behind a burst that waits for pieces: the burst still
    // ends 100 ms after its last piece, then the SET_RX goes.
    setup(RAW_TX_QUEUE);
    u.now = 1000;
    tx_n(9, 9600, RAW_MORE, 2, 0xC0);
    rawq_put_set_rx(&q, 115200, u.now + 10);
    run_to(1000 + RAW_LATE_US - 1);
    CHECK_EQ(count(IRH_TX_DONE), 0);
    CHECK_EQ(count(IRH_RX_SET), 0);
    run_to(1000 + RAW_LATE_US + 1000);
    CHECK_EQ(count(IRH_TX_DONE), 1);
    CHECK(done_seq(0) == 9 && done_status(0) == RAW_CUT);
    CHECK_EQ(done_time(0), 1000 + RAW_LATE_US + 105);
    CHECK_EQ(count(IRH_RX_SET), 1);
    CHECK(msg(IRH_TX_DONE, 0) < msg(IRH_RX_SET, 0));
    CHECK_EQ(u.baud, 115200);
    // A piece that came in time but waits behind nothing still continues it.
    setup(RAW_TX_QUEUE);
    u.now = 1000;
    tx_n(10, 9600, RAW_MORE, 2, 1);
    run_to(1000);
    u.now = 1000 + RAW_LATE_US - 5;
    tx_n(10, 9600, 0, 2, 2);
    run_to(1000 + RAW_LATE_US + 50000);
    CHECK_EQ(count(IRH_TX_DONE), 1);
    CHECK(done_seq(0) == 10 && done_status(0) == RAW_SENT);
    CHECK_EQ(u.wn, 4);
}

static void test_full(void)
{
    // A new burst that doesn't fit: TX_DONE 3, in order with the rest, once
    // what was queued before it has gone to the UART.
    setup(100);
    tx_n(1, 9600, 0, 100, 1);    // 64 to the UART, 36 still queued
    raw_step(&r, 0);
    CHECK_EQ(q.in - q.out, 36);
    tx_n(2, 9600, 0, 80, 2);     // 36 + 80 > 100
    raw_step(&r, 1);
    CHECK_EQ(count(IRH_TX_DONE), 0);
    run_to(60000);
    CHECK_EQ(count(IRH_TX_DONE), 1);
    CHECK_EQ(done_seq(0), 2);
    CHECK_EQ(done_status(0), RAW_FULL);
    run_to(1000000);
    CHECK_EQ(u.wn, 100);
    CHECK_EQ(count(IRH_TX_DONE), 2);
    CHECK(done_seq(1) == 1 && done_status(1) == RAW_SENT);
    // A later piece of an open burst that doesn't fit: the burst ends with
    // status 3 once what it had queued has gone, and its rest is dropped.
    setup(100);
    tx_n(3, 9600, RAW_MORE, 90, 3);
    tx_n(3, 9600, RAW_MORE, 90, 4);
    tx_n(3, 9600, 0, 5, 5);
    run_to(2000000);
    CHECK_EQ(u.wn, 90);
    CHECK_EQ(count(IRH_TX_DONE), 1);
    CHECK_EQ(done_seq(0), 3);
    CHECK_EQ(done_status(0), RAW_FULL);
    CHECK_EQ(done_time(0), u.tx_end + 105);
    CHECK_EQ(r.n.dropped, 5);
    CHECK_EQ(q.in, q.out);
}

static void test_set_rx(void)
{
    setup(RAW_TX_QUEUE);
    // With nothing queued, at once.
    u.now = 50;
    rawq_put_set_rx(&q, 115200, u.now);
    run_to(50);
    CHECK_EQ(count(IRH_RX_SET), 1);
    CHECK_EQ(get32(msg(IRH_RX_SET, 0) + 4), 115200);
    CHECK_EQ(get64(msg(IRH_RX_SET, 0) + 8), 50);
    CHECK_EQ(u.baud, 115200);
    // After a TX queued before it, once that has left.
    tx_n(1, 115200, 0, 100, 9);
    rawq_put_set_rx(&q, 9600, u.now);
    tx_n(2, 9600, 0, 3, 8);
    raw_step(&r, u.now);
    CHECK_EQ(count(IRH_RX_SET), 1);
    run_to(100000);
    CHECK_EQ(count(IRH_RX_SET), 2);
    CHECK(!u.set_busy);
    uint64_t at = get64(msg(IRH_RX_SET, 1) + 8);
    CHECK(at >= done_time(0) - 9);
    CHECK(msg(IRH_TX_DONE, 0) < msg(IRH_RX_SET, 1));
    // The TX after it goes at the new speed, after RX_SET.
    CHECK_EQ(u.wn, 103);
    CHECK_EQ(count(IRH_TX_DONE), 2);
    CHECK(msg(IRH_RX_SET, 1) < msg(IRH_TX_DONE, 1));
}

// --- RX ---

static void test_rx(void)
{
    setup(RAW_TX_QUEUE);
    // 0xC1 ends a burst at once, with its end time; start is the first byte's.
    static const uint8_t f[] = {0xC0, 0xFF, 0x93, 0xC1};
    u.now = 10000;
    raw_rx(&r, f, sizeof(f), 10000, 0);
    CHECK_EQ(count(IRH_RX), 1);
    CHECK_EQ(rx_flags(0), 0);
    CHECK_EQ(rx_len(0), 4);
    CHECK_EQ(rx_end(0), 10000);
    CHECK_EQ(rx_start(0), 10000 - 4 * 1041);
    CHECK_EQ(get32(msg(IRH_RX, 0) + 4), 9600);
    CHECK(memcmp(msg(IRH_RX, 0) + 26, f, 4) == 0);
    // A piece goes 5 ms after its first byte even if the burst goes on. At
    // 9600 that comes before 4 byte times of quiet, so the last piece is
    // empty, with the end time.
    u.hn = 0;
    static uint8_t d[70];
    memset(d, 0x55, sizeof(d));
    u.now = 200000;
    raw_rx(&r, d, 3, 200000, 0);
    run_to(201000);
    raw_rx(&r, d, 2, 201000, 0);
    run_to(200000 - 3 * 1041 + RAW_PIECE_US - 10);
    CHECK_EQ(count(IRH_RX), 0);
    run_to(200000 - 3 * 1041 + RAW_PIECE_US + 10);
    CHECK_EQ(count(IRH_RX), 1);
    CHECK_EQ(rx_flags(0), RAW_MORE);
    CHECK_EQ(rx_len(0), 5);
    CHECK_EQ(rx_end(0), 0);
    CHECK_EQ(rx_start(0), 200000 - 3 * 1041);
    run_to(201000 + 4 * 1041 - 10);
    CHECK_EQ(count(IRH_RX), 1);
    run_to(201000 + 4 * 1041 + 10);
    CHECK_EQ(count(IRH_RX), 2);
    CHECK_EQ(rx_flags(1), 0);
    CHECK_EQ(rx_len(1), 0);
    CHECK_EQ(rx_end(1), 201000);
    // At 115200: 64 bytes make a piece with more and end time 0, and quiet
    // (at least 1 ms) ends the burst with what's left.
    rawq_put_set_rx(&q, 115200, u.now);
    run_to(u.now);
    CHECK_EQ(u.baud, 115200);
    u.hn = 0;
    uint64_t t = u.now + 10000;
    u.now = t;
    raw_rx(&r, d, 70, t, 0);
    CHECK_EQ(count(IRH_RX), 1);
    CHECK_EQ(rx_flags(0), RAW_MORE);
    CHECK_EQ(rx_len(0), 64);
    CHECK_EQ(rx_end(0), 0);
    CHECK_EQ(rx_start(0), t - 70 * 86);
    run_to(t + 999);
    CHECK_EQ(count(IRH_RX), 1);
    run_to(t + 1001);
    CHECK_EQ(count(IRH_RX), 2);
    CHECK_EQ(rx_flags(1), 0);
    CHECK_EQ(rx_len(1), 6);
    CHECK_EQ(rx_end(1), t);
    CHECK_EQ(rx_start(1), t - 6 * 86);
    CHECK_EQ(get32(msg(IRH_RX, 1) + 4), 115200);
}

static void test_rx_errors(void)
{
    setup(RAW_TX_QUEUE);
    u.now = 1000;
    // A framing error goes on the piece with the bytes after it.
    raw_rx(&r, NULL, 0, 1000, RAW_RX_FRAMING);
    raw_rx(&r, (const uint8_t *)"\x12\xC1", 2, 1000, 0);
    CHECK_EQ(count(IRH_RX), 1);
    CHECK_EQ(rx_errs(0), RAW_RX_FRAMING);
    // Overflow: bit 1, on the next piece only.
    raw_rx(&r, (const uint8_t *)"\x34", 1, 2000, RAW_RX_OVERFLOW);
    raw_rx(&r, (const uint8_t *)"\xC1", 1, 3000, 0);
    CHECK_EQ(rx_errs(1), RAW_RX_OVERFLOW);
    raw_rx(&r, (const uint8_t *)"\xC1", 1, 4000, 0);
    CHECK_EQ(rx_errs(2), 0);
    CHECK_EQ(r.n.framing, 1);
    CHECK_EQ(r.n.overflow, 1);
}

static void test_echo(void)
{
    setup(RAW_TX_QUEUE);
    u.now = 1000;
    // A burst being heard ends when a TX starts.
    raw_rx(&r, (const uint8_t *)"\x01\x02", 2, 1000, 0);
    tx_n(1, 9600, 0, 4, 0xC0);
    run_to(1000);
    CHECK_EQ(count(IRH_RX), 1);
    CHECK_EQ(rx_flags(0), 0);
    // Heard while muted: dropped and counted.
    raw_rx(&r, (const uint8_t *)"\xC0\xC0", 2, 2000, 0);
    CHECK_EQ(count(IRH_RX), 1);
    CHECK_EQ(r.n.echo, 2);
    // The receiver still holds a byte when the window ends: flushed then.
    uint64_t end = 1000 + 4 * 10000000ull / 9600 + 105;
    run_to(end + RAW_ECHO_GUARD_US - 1);
    CHECK(r.muted);
    CHECK_EQ(u.flushes, 0);
    u.rx_held = 1;
    run_to(end + RAW_ECHO_GUARD_US);
    CHECK(!r.muted);
    CHECK_EQ(u.flushes, 1);
    CHECK_EQ(r.n.echo, 3);
    // The next RX piece has bit 2, once.
    raw_rx(&r, (const uint8_t *)"\xC1", 1, u.now + 3000, 0);
    CHECK_EQ(rx_errs(1), RAW_RX_ECHO);
    raw_rx(&r, (const uint8_t *)"\xC1", 1, u.now + 4000, 0);
    CHECK_EQ(rx_errs(2), 0);
    // The guard is what CAPS says, and at most 100 us.
    CHECK(RAW_ECHO_GUARD_US <= 100);
    // A burst cut short keeps the mute until its bytes have left.
    setup(RAW_TX_QUEUE);
    tx_n(2, 9600, RAW_MORE, 200, 0);
    run_to(RAW_LATE_US + 100);
    CHECK(r.muted);
    uint64_t gone = 200ull * 10000000 / 9600;
    run_to(gone);
    CHECK(r.muted);
    run_to(gone + 105 + RAW_ECHO_GUARD_US + 30);
    CHECK_EQ(count(IRH_TX_DONE), 1);
    CHECK(!r.muted);
    CHECK_EQ(u.flush_at, done_time(0) + RAW_ECHO_GUARD_US);
}

static void test_stop(void)
{
    setup(RAW_TX_QUEUE);
    tx_n(1, 9600, RAW_MORE, 10, 0);
    raw_step(&r, 0);
    raw_stop(&r);
    raw_rx(&r, (const uint8_t *)"\x01", 1, 10, 0);
    raw_wait w = raw_step(&r, 1000000);
    CHECK_EQ(w.at, UINT64_MAX);
    CHECK_EQ(count(IRH_TX_DONE), 0);
    CHECK_EQ(count(IRH_RX), 0);
}

// --- The session's side ---

typedef struct {
    uint8_t out[65536];
    size_t n;
    bool busy;
    int wakes;
} host;

static host hs;

static void h_write(void *ctx, const uint8_t *d, size_t n)
{
    (void)ctx;
    if (hs.n + n <= sizeof(hs.out)) {
        memcpy(hs.out + hs.n, d, n);
    }
    hs.n += n;
}

static bool h_busy(void *ctx)
{
    (void)ctx;
    return hs.busy;
}

static void h_wake(void *ctx)
{
    (void)ctx;
    hs.wakes++;
}

static const irh_caps caps = {IRH_BAUDS_SIR, RAW_TX_QUEUE, RAW_ECHO_GUARD_US,
                              IRH_MODES_RAW | IRH_MODES_SYNC, "fa94d38"};
static uint8_t sbuf[IRH_MAX_PAYLOAD];
static irh_owner owner;
static irh_session s;

static void s_setup(uint32_t limit)
{
    memset(&hs, 0, sizeof(hs));
    memset(&owner, 0, sizeof(owner));
    setup(limit);
    rawq_init(&q, qbuf, RAW_RING_SIZE, limit);
    r.on = false;
    irh_io io = {h_write, h_busy, NULL};
    irh_session_init(&s, IRH_HOLDER_USB, &owner, &caps, &io, sbuf);
    irh_raw_io rio = {&q, h_wake, NULL};
    irh_session_raw(&s, &rio);
    irh_open(&s, 0);
}

// What the irda task does each turn: raw mode follows the claim.
static void irda_turn(void)
{
    bool want = owner.holder && owner.mode == IRH_MODE_RAW;
    if (r.on && (!want || owner.gen != r.gen)) {
        raw_stop(&r);
    }
    if (want && !r.on) {
        u.baud = 9600;
        raw_start(&r, &sio, &q, owner.gen, 9600);
    }
    if (!r.on) {
        rawq_drain(&q);
    }
}

static void s_feed(const uint8_t *d, size_t n)
{
    irh_feed(&s, d, n, u.now);
    irda_turn();
    run_to(u.now);
}

#define SFEED(...) do { \
    static const uint8_t d_[] = {__VA_ARGS__}; \
    s_feed(d_, sizeof(d_)); \
} while (0)

static void test_session(void)
{
    s_setup(RAW_TX_QUEUE);
    SFEED(0xB7, 0x01, 0x02, 0x00, 0x01, 0x00);
    CHECK(hs.out[1] == IRH_CAPS && hs.out[11] == 0x07);
    // TX and SET_RX with no raw claim: ERR 3.
    hs.n = 0;
    SFEED(0xB7, 0x11, 0x04, 0x00, 0x80, 0x25, 0x00, 0x00);
    CHECK(hs.out[1] == IRH_ERR && hs.out[4] == IRH_ERR_NOT_CLAIMED);
    // A Palm sync claim doesn't take TX either.
    SFEED(0xB7, 0x02, 0x02, 0x00, 0x02, 0x00);
    hs.n = 0;
    SFEED(0xB7, 0x10, 0x09, 0x00, 1, 0, 0, 0, 0x80, 0x25, 0, 0, 0);
    CHECK(hs.out[1] == IRH_ERR && hs.out[4] == IRH_ERR_NOT_CLAIMED);
    SFEED(0xB7, 0x03, 0x00, 0x00);
    CHECK_EQ(bytering_used(&q.ring), 0);
    // A raw claim with force queues START and wakes the irda task.
    hs.n = 0;
    hs.wakes = 0;
    SFEED(0xB7, 0x02, 0x02, 0x00, 0x01, 0x01);
    CHECK(hs.out[1] == IRH_CLAIMED && hs.out[4] == IRH_MODE_RAW);
    CHECK_EQ(get32(hs.out + 5), 0);
    CHECK_EQ(hs.wakes, 1);
    CHECK(r.on);
    CHECK(!r.seeking);
    // TX too short: ERR 1.
    hs.n = 0;
    SFEED(0xB7, 0x10, 0x08, 0x00, 1, 0, 0, 0, 0x80, 0x25, 0, 0);
    CHECK(hs.out[1] == IRH_ERR && hs.out[4] == IRH_ERR_BAD);
    // A TX goes out; its TX_DONE comes from the irda task.
    hs.n = 0;
    SFEED(0xB7, 0x10, 0x0B, 0x00, 9, 0, 0, 0, 0x80, 0x25, 0, 0, 0, 0xAB, 0xCD);
    CHECK_EQ(hs.n, 0);
    CHECK_EQ(u.wn, 2);
    CHECK_EQ(hs.wakes, 2);
    // The ring with no room even for a FULL entry: ERR 4 and TX_DONE 3 at once.
    uint8_t f[9] = {0};
    while (rawq_put_set_rx(&q, 9600, 0)) {
    }
    hs.n = 0;
    irh_feed(&s, (const uint8_t *)"\xB7\x10\x0A\x00\x0A\x00\x00\x00\x80\x25\x00\x00\x00\x01", 14, 77);
    (void)f;
    CHECK(hs.out[1] == IRH_ERR && hs.out[4] == IRH_ERR_BUSY);
    size_t at = 4 + hs.out[2];
    CHECK(hs.out[at + 1] == IRH_TX_DONE);
    CHECK_EQ(get32(hs.out + at + 4), 10);
    CHECK_EQ(get64(hs.out + at + 8), 77);
    CHECK_EQ(hs.out[at + 16], RAW_FULL);
    CHECK_EQ(s.n.raw_full, 1);
    // Release: raw mode stops and what's left in the queue is dropped.
    SFEED(0xB7, 0x03, 0x00, 0x00);
    CHECK(!r.on);
    CHECK_EQ(bytering_used(&q.ring), 0);
    // A claim refused while Pollen can't take a START: REFUSED, no claim.
    while (rawq_put_set_rx(&q, 9600, 0)) {
    }
    hs.n = 0;
    irh_feed(&s, (const uint8_t *)"\xB7\x02\x02\x00\x01\x01", 6, u.now);
    CHECK(hs.out[1] == IRH_REFUSED && hs.out[5] == IRH_HOLDER_POLLEN);
    CHECK_EQ(owner.holder, IRH_HOLDER_NONE);
}

// --- Fixtures ---

static size_t hex_line(const char *p, uint8_t *out, size_t cap)
{
    size_t n = 0;
    while (*p) {
        char *end;
        unsigned long v = strtoul(p, &end, 16);
        if (end == p) {
            p++;
            continue;
        }
        if (n < cap) {
            out[n++] = (uint8_t)v;
        }
        p = end;
    }
    return n;
}

// Lines: > host to Pollen, < Pollen to host, and for the test:
//   = time US       runs Pollen until then
//   = rx US HEX     the IR port hears HEX, its last byte ending at US
//   = busy 0|1      Pollen has a link or call up
//   = queue N       tx_queue is N bytes (to keep the example short)
static void replay(const char *name)
{
    char path[128];
    snprintf(path, sizeof(path), "fixtures/irhost/%s", name);
    FILE *fp = fopen(path, "r");
    CHECK(fp != NULL);
    if (!fp) {
        return;
    }
    s_setup(RAW_TX_QUEUE);
    // RAW_DUMP=1 prints the exchange as it runs, for writing a fixture.
    bool dump = getenv("RAW_DUMP") != NULL;
    static uint8_t want[65536];
    size_t wn = 0;
    int steps = 0;
    static char line[16384];
    static uint8_t b[4200];
    while (fgets(line, sizeof(line), fp)) {
        if (line[0] == '<') {
            size_t n = hex_line(line + 1, b, sizeof(b));
            memcpy(want + wn, b, n);
            wn += n;
            continue;
        }
        if (line[0] != '>' && line[0] != '=') {
            continue;
        }
        // Everything Pollen was to send so far has gone, and nothing else;
        // the irda task's messages in the order the irhost task forwards them.
        memcpy(hs.out + hs.n, u.h, u.hn);
        hs.n += u.hn;
        u.hn = 0;
        if (dump) {
            for (size_t at = wn; at + 4 <= hs.n;) {
                size_t len = 4u + (hs.out[at + 2] | hs.out[at + 3] << 8);
                printf("<");
                for (size_t i = 0; i < len && at + i < hs.n; i++) {
                    printf(" %02X", hs.out[at + i]);
                }
                printf("\n");
                at += len;
            }
            printf("%s", line);
            memcpy(want, hs.out, hs.n);
            wn = hs.n;
        }
        CHECK(hs.n == wn && memcmp(hs.out, want, wn) == 0);
        if (hs.n != wn || memcmp(hs.out, want, wn) != 0) {
            fprintf(stderr, "%s, before \"%.40s\": got", name, line);
            for (size_t i = 0; i < hs.n; i++) {
                fprintf(stderr, " %02X", hs.out[i]);
            }
            fprintf(stderr, "\n");
            break;
        }
        steps++;
        if (line[0] == '>') {
            size_t n = hex_line(line + 1, b, sizeof(b));
            s_feed(b, n);
        } else if (strncmp(line, "= time ", 7) == 0) {
            run_to(strtoull(line + 7, NULL, 10));
        } else if (strncmp(line, "= rx ", 5) == 0) {
            char *end;
            uint64_t t = strtoull(line + 5, &end, 10);
            size_t n = hex_line(end, b, sizeof(b));
            raw_rx(&r, b, n, t, 0);
            run_to(u.now);
        } else if (strncmp(line, "= busy ", 7) == 0) {
            hs.busy = atoi(line + 7) != 0;
        } else if (strncmp(line, "= queue ", 8) == 0) {
            q.limit = (uint32_t)strtoul(line + 8, NULL, 10);
        }
    }
    fclose(fp);
    memcpy(hs.out + hs.n, u.h, u.hn);
    hs.n += u.hn;
    u.hn = 0;
    CHECK(steps > 0);
    CHECK(hs.n == wn && memcmp(hs.out, want, wn) == 0);
    if (hs.n != wn || memcmp(hs.out, want, wn) != 0) {
        fprintf(stderr, "%s, at the end: got", name);
        for (size_t i = 0; i < hs.n; i++) {
            fprintf(stderr, " %02X", hs.out[i]);
        }
        fprintf(stderr, "\n");
    }
}

void test_rawlink(void)
{
    test_queue();
    test_tx_pieces();
    test_back_to_back();
    test_speed();
    test_bad_baud();
    test_late();
    test_full();
    test_set_rx();
    test_rx();
    test_rx_errors();
    test_echo();
    test_stop();
    test_session();
    replay("raw-claim.hex");
    replay("raw-errors.hex");
}
