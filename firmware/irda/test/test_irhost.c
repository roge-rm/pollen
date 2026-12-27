// SPDX-License-Identifier: GPL-3.0-or-later
// The IR host protocol (irhost.c): parser, session, ownership, and the
// exchanges in fixtures/irhost replayed byte for byte.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "check.h"
#include "irhost.h"

#define SEC 1000000ull

typedef struct {
    uint8_t out[8192];
    size_t n;
    bool busy;
} host;

static void h_write(void *ctx, const uint8_t *data, size_t n)
{
    host *h = ctx;
    if (h->n + n <= sizeof(h->out)) {
        memcpy(h->out + h->n, data, n);
    }
    h->n += n;
}

static bool h_busy(void *ctx)
{
    return ((host *)ctx)->busy;
}

static const irh_caps caps = {IRH_BAUDS_SIR, RAW_TX_QUEUE, RAW_ECHO_GUARD_US, IRH_MODES_RAW | IRH_MODES_SYNC, "fa94d38"};
static uint8_t buf[IRH_MAX_PAYLOAD];
static uint8_t buf2[IRH_MAX_PAYLOAD];
static uint8_t out[IRH_HDR + IRH_MAX_PAYLOAD];

// Sync mode with nowhere for DATA to go: test_sync.c covers it.
static void s_data(void *ctx, const uint8_t *d, size_t n) { (void)ctx; (void)d; (void)n; }
static size_t s_room(void *ctx) { (void)ctx; return IRH_SYNC_WINDOW; }
static void s_line(void *ctx, uint8_t lines, uint32_t rate) { (void)ctx; (void)lines; (void)rate; }

static void setup(irh_session *s, irh_owner *o, host *h, uint8_t who, uint8_t *b)
{
    memset(h, 0, sizeof(*h));
    irh_io io = {h_write, h_busy, h};
    irh_session_init(s, who, o, &caps, &io, b);
    irh_sync_io sio = {s_data, s_room, s_line, NULL, NULL};
    irh_session_sync(s, &sio, out);
    irh_open(s, 0);
}

static void feed(irh_session *s, const uint8_t *d, size_t n, uint64_t t)
{
    irh_feed(s, d, n, t);
}

#define FEED(s, t, ...) do { \
    static const uint8_t d_[] = {__VA_ARGS__}; \
    feed(s, d_, sizeof(d_), t); \
} while (0)

// The output starts with type and (if not 0) the first payload byte.
static bool out_is(host *h, size_t at, uint8_t type, int b0)
{
    return h->n >= at + 4 && h->out[at] == IRH_MAGIC && h->out[at + 1] == type &&
           (b0 < 0 || h->out[at + 4] == b0);
}

static void hello(irh_session *s, host *h)
{
    FEED(s, 0, 0xB7, 0x01, 0x02, 0x00, 0x01, 0x00);
    CHECK(out_is(h, 0, IRH_CAPS, 1));
    h->n = 0;
}

static void test_builders(void)
{
    uint8_t m[300];
    static const uint8_t hello_b[] = {0xB7, 0x01, 0x02, 0x00, 0x01, 0x00};
    CHECK_EQ(irh_build_hello(m, sizeof(m), 1), 6);
    CHECK(memcmp(m, hello_b, 6) == 0);
    // The doc's TX example.
    static const uint8_t tx_b[] = {0xB7, 0x10, 0x0D, 0x00, 0x01, 0x00, 0x00, 0x00, 0x80, 0x25,
                                   0x00, 0x00, 0x00, 0xC0, 0xFF, 0x3F, 0xC1};
    static const uint8_t tx_pl[] = {0x01, 0x00, 0x00, 0x00, 0x80, 0x25, 0x00, 0x00, 0x00, 0xC0,
                                    0xFF, 0x3F, 0xC1};
    CHECK_EQ(irh_build(m, sizeof(m), IRH_TX, tx_pl, sizeof(tx_pl)), sizeof(tx_b));
    CHECK(memcmp(m, tx_b, sizeof(tx_b)) == 0);
    static const uint8_t claim_b[] = {0xB7, 0x02, 0x02, 0x00, 0x03, 0x01};
    CHECK_EQ(irh_build_claim(m, sizeof(m), 3, 1), 6);
    CHECK(memcmp(m, claim_b, 6) == 0);
    static const uint8_t claimed_b[] = {0xB7, 0x82, 0x05, 0x00, 0x02, 0x00, 0x10, 0x00, 0x00};
    CHECK_EQ(irh_build_claimed(m, sizeof(m), 2, 4096), 9);
    CHECK(memcmp(m, claimed_b, 9) == 0);
    static const uint8_t refused_b[] = {0xB7, 0x83, 0x05, 0x00, 0x01, 0x02, 0x02, 'h', 'i'};
    CHECK_EQ(irh_build_refused(m, sizeof(m), 1, 2, "hi"), 9);
    CHECK(memcmp(m, refused_b, 9) == 0);
    static const uint8_t released_b[] = {0xB7, 0x84, 0x01, 0x00, 0x02};
    CHECK_EQ(irh_build_released(m, sizeof(m), 2), 5);
    CHECK(memcmp(m, released_b, 5) == 0);
    static const uint8_t ping_b[] = {0xB7, 0x04, 0x04, 0x00, 0x04, 0x03, 0x02, 0x01};
    CHECK_EQ(irh_build_ping(m, sizeof(m), 0x01020304), 8);
    CHECK(memcmp(m, ping_b, 8) == 0);
    static const uint8_t pong_b[] = {0xB7, 0x85, 0x0C, 0x00, 0x04, 0x03, 0x02, 0x01,
                                     0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01};
    CHECK_EQ(irh_build_pong(m, sizeof(m), 0x01020304, 0x0102030405060708ull), 16);
    CHECK(memcmp(m, pong_b, 16) == 0);
    static const uint8_t err_b[] = {0xB7, 0xFE, 0x03, 0x00, 0x05, 0x10, 0x00};
    CHECK_EQ(irh_build_err(m, sizeof(m), 5, 0x10, NULL), 7);
    CHECK(memcmp(m, err_b, 7) == 0);
    // Doesn't fit.
    CHECK_EQ(irh_build_hello(m, 5, 1), 0);
    CHECK_EQ(irh_build(m, sizeof(m), IRH_TX, NULL, IRH_MAX_PAYLOAD + 1), 0);
    // Text is cut at 255 bytes.
    char longt[300];
    memset(longt, 'x', sizeof(longt) - 1);
    longt[sizeof(longt) - 1] = 0;
    CHECK_EQ(irh_build_err(m, sizeof(m), 1, 0, longt), 4 + 2 + 1 + 255);
    CHECK_EQ(m[6], 255);
    CHECK_EQ(irh_build_err(m, 100, 1, 0, longt), 0);
}

static void test_hello(void)
{
    irh_owner o = {0};
    host h;
    irh_session s;
    setup(&s, &o, &h, IRH_HOLDER_USB, buf);
    // One byte at a time.
    static const uint8_t hb[] = {0xB7, 0x01, 0x02, 0x00, 0x01, 0x00};
    for (size_t i = 0; i < sizeof(hb); i++) {
        CHECK_EQ(h.n, 0);
        feed(&s, hb + i, 1, 0);
    }
    CHECK(s.hello);
    CHECK(out_is(&h, 0, IRH_CAPS, 1));
    CHECK_EQ(h.n, 4 + 16);
    CHECK_EQ(h.out[6], IRH_BAUDS_SIR);
    CHECK_EQ(h.out[7] | h.out[8] << 8, RAW_TX_QUEUE);
    CHECK_EQ(h.out[9] | h.out[10] << 8, 100);
    CHECK_EQ(h.out[11], 0x07);
    CHECK_EQ(h.out[12], 7);
    CHECK(memcmp(h.out + 13, "fa94d38", 7) == 0);
    // Bad HELLO length: ERR 1, framing kept.
    h.n = 0;
    FEED(&s, 0, 0xB7, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00);
    CHECK(out_is(&h, 0, IRH_ERR, IRH_ERR_BAD));
    CHECK_EQ(h.out[5], IRH_HELLO);
    h.n = 0;
    FEED(&s, 0, 0xB7, 0x04, 0x04, 0x00, 1, 2, 3, 4);
    CHECK(out_is(&h, 0, IRH_PONG, 1));
    // Unsupported version in a new session.
    irh_open(&s, 0);
    h.n = 0;
    FEED(&s, 0, 0xB7, 0x01, 0x02, 0x00, 0x02, 0x00);
    CHECK(out_is(&h, 0, IRH_ERR, IRH_ERR_VERSION));
    CHECK(!s.hello);
    // Nothing is read with the port closed.
    irh_close(&s);
    h.n = 0;
    FEED(&s, 0, 0xB7, 0x01, 0x02, 0x00, 0x01, 0x00);
    CHECK_EQ(h.n, 0);
}

static void test_resync(void)
{
    irh_owner o = {0};
    host h;
    irh_session s;
    setup(&s, &o, &h, IRH_HOLDER_USB, buf);
    hello(&s, &h);
    // Garbage with B7s that don't start a HELLO, and a header B7 B7 01 02 00
    // that overlaps one. A single ERR, then CAPS.
    FEED(&s, 0, 0x00, 0xB7, 0x04, 0x04, 0x00, 0xB7, 0x01, 0x03, 0xB7, 0xB7, 0x01, 0x02, 0x00,
         0x01, 0x00);
    CHECK(out_is(&h, 0, IRH_ERR, IRH_ERR_BAD));
    CHECK_EQ(h.out[5], 0);
    size_t e = 4 + h.out[2];
    CHECK(out_is(&h, e, IRH_CAPS, 1));
    CHECK_EQ(h.n, e + 20);
    CHECK_EQ(s.n.errs, 1);
    CHECK_EQ(s.n.skipped, 9);
    // A message right after the HELLO is read normally.
    h.n = 0;
    FEED(&s, 0, 0xB7, 0x04, 0x04, 0x00, 1, 2, 3, 4);
    CHECK(out_is(&h, 0, IRH_PONG, 1));

    // Too long: ERR 5 about its type, then hunting. A valid PING after it
    // is skipped too; only a HELLO ends the hunt.
    h.n = 0;
    FEED(&s, 0, 0xB7, 0x10, 0x01, 0x10);
    CHECK(out_is(&h, 0, IRH_ERR, IRH_ERR_TOO_LONG));
    CHECK_EQ(h.out[5], IRH_TX);
    CHECK(s.hunting);
    h.n = 0;
    FEED(&s, 0, 0xB7, 0x04, 0x04, 0x00, 1, 2, 3, 4);
    CHECK_EQ(h.n, 0);
    FEED(&s, 0, 0xB7, 0x01, 0x02, 0x00, 0x01, 0x00);
    CHECK(out_is(&h, 0, IRH_CAPS, 1));
    // 4096 is fine: framing kept, the TX gets ERR 3 as raw isn't there yet.
    h.n = 0;
    static uint8_t big[4 + IRH_MAX_PAYLOAD];
    memset(big, 0xC0, sizeof(big));
    big[0] = 0xB7;
    big[1] = IRH_TX;
    big[2] = 0x00;
    big[3] = 0x10;
    feed(&s, big, sizeof(big), 0);
    CHECK(out_is(&h, 0, IRH_ERR, IRH_ERR_NOT_CLAIMED));
    CHECK(!s.hunting);
    // Too long right after the magic: the bytes B7 81 after it can't start a HELLO.
    h.n = 0;
    FEED(&s, 0, 0xB7, 0x20, 0xB7, 0x81);
    CHECK(out_is(&h, 0, IRH_ERR, IRH_ERR_TOO_LONG));
    CHECK(s.hunting);
    // A HELLO whose magic was in the bad header: B7 FF FF B7 then 01 02 00 01 00.
    h.n = 0;
    irh_open(&s, 0);
    hello(&s, &h);
    FEED(&s, 0, 0xB7, 0xFF, 0xFF, 0xB7, 0x01, 0x02, 0x00, 0x01, 0x00);
    CHECK(out_is(&h, 0, IRH_ERR, IRH_ERR_TOO_LONG));
    CHECK(out_is(&h, 4 + h.out[2], IRH_CAPS, 1));
}

static void test_control(void)
{
    irh_owner o = {0};
    host h;
    irh_session s;
    setup(&s, &o, &h, IRH_HOLDER_USB, buf);
    // Before HELLO everything else is ERR 1 about its type.
    FEED(&s, 0, 0xB7, 0x02, 0x02, 0x00, 0x02, 0x00);
    CHECK(out_is(&h, 0, IRH_ERR, IRH_ERR_BAD));
    CHECK_EQ(h.out[5], IRH_CLAIM);
    CHECK_EQ(o.holder, IRH_HOLDER_NONE);
    h.n = 0;
    hello(&s, &h);
    // KEY is Wi-Fi only; Pollen's types and unknown ones are bad messages.
    static const uint8_t bad[] = {IRH_KEY, IRH_CAPS, 0x7F, IRH_ERR};
    for (size_t i = 0; i < sizeof(bad); i++) {
        uint8_t m[8];
        size_t n = irh_build(m, sizeof(m), bad[i], (const uint8_t *)"a", 1);
        h.n = 0;
        feed(&s, m, n, 0);
        CHECK(out_is(&h, 0, IRH_ERR, IRH_ERR_BAD));
        CHECK_EQ(h.out[5], bad[i]);
    }
    // Raw and sync data messages with no claim: ERR 3.
    static const uint8_t data[] = {IRH_TX, IRH_SET_RX, IRH_DATA_H, IRH_CREDIT_H, IRH_LINE_H};
    for (size_t i = 0; i < sizeof(data); i++) {
        uint8_t m[8];
        size_t n = irh_build(m, sizeof(m), data[i], (const uint8_t *)"abcd", 4);
        h.n = 0;
        feed(&s, m, n, 0);
        CHECK(out_is(&h, 0, IRH_ERR, IRH_ERR_NOT_CLAIMED));
        CHECK_EQ(h.out[5], data[i]);
    }
    // The doc's TX example is read as one message.
    h.n = 0;
    FEED(&s, 0, 0xB7, 0x10, 0x0D, 0x00, 0x01, 0x00, 0x00, 0x00, 0x80, 0x25, 0x00, 0x00, 0x00,
         0xC0, 0xFF, 0x3F, 0xC1);
    CHECK(out_is(&h, 0, IRH_ERR, IRH_ERR_NOT_CLAIMED));
    CHECK_EQ(h.n, 4 + h.out[2]);
    // Wrong lengths.
    h.n = 0;
    FEED(&s, 0, 0xB7, 0x04, 0x03, 0x00, 1, 2, 3);
    CHECK(out_is(&h, 0, IRH_ERR, IRH_ERR_BAD));
    h.n = 0;
    FEED(&s, 0, 0xB7, 0x03, 0x01, 0x00, 0);
    CHECK(out_is(&h, 0, IRH_ERR, IRH_ERR_BAD));
    h.n = 0;
    FEED(&s, 0, 0xB7, 0x02, 0x01, 0x00, 2);
    CHECK(out_is(&h, 0, IRH_ERR, IRH_ERR_BAD));
    // No such mode.
    h.n = 0;
    FEED(&s, 0, 0xB7, 0x02, 0x02, 0x00, 0x04, 0x00);
    CHECK(out_is(&h, 0, IRH_ERR, IRH_ERR_BAD));
    CHECK_EQ(o.holder, IRH_HOLDER_NONE);
    h.n = 0;
    FEED(&s, 0, 0xB7, 0x02, 0x02, 0x00, 0x00, 0x00);
    CHECK(out_is(&h, 0, IRH_ERR, IRH_ERR_BAD));
    // RELEASE with nothing claimed.
    h.n = 0;
    FEED(&s, 0, 0xB7, 0x03, 0x00, 0x00);
    CHECK(out_is(&h, 0, IRH_ERR, IRH_ERR_NOT_CLAIMED));
    CHECK_EQ(h.out[5], IRH_RELEASE);
    // Raw with force, then CE sync over it from the same host.
    h.n = 0;
    FEED(&s, 0, 0xB7, 0x02, 0x02, 0x00, 0x01, 0x01);
    CHECK(out_is(&h, 0, IRH_CLAIMED, IRH_MODE_RAW));
    CHECK_EQ(o.holder, IRH_HOLDER_USB);
    CHECK_EQ(o.mode, IRH_MODE_RAW);
    CHECK(o.force);
    h.n = 0;
    FEED(&s, 0, 0xB7, 0x02, 0x02, 0x00, 0x03, 0x00);
    CHECK(out_is(&h, 0, IRH_CLAIMED, IRH_MODE_CE));
    CHECK_EQ(o.mode, IRH_MODE_CE);
    CHECK(!o.force);
    // A HELLO again keeps the claim.
    h.n = 0;
    hello(&s, &h);
    CHECK(irh_claimed(&s));
    FEED(&s, 0, 0xB7, 0x03, 0x00, 0x00);
    CHECK(out_is(&h, 0, IRH_RELEASED, IRH_REL_ASKED));
    CHECK_EQ(o.holder, IRH_HOLDER_NONE);
    CHECK_EQ(o.mode, IRH_MODE_NONE);
    CHECK_EQ(s.n.claims, 2);
}

static void test_ownership(void)
{
    irh_owner o = {0};
    const char *why;
    // Pollen busy: nothing, not even force, takes it.
    CHECK_EQ(irh_owner_claim(&o, IRH_HOLDER_USB, IRH_MODE_RAW, true, true, &why), IRH_HOLDER_POLLEN);
    CHECK_EQ(irh_owner_claim(&o, IRH_HOLDER_USB, IRH_MODE_PALM, true, true, &why), IRH_HOLDER_POLLEN);
    CHECK_EQ(o.holder, IRH_HOLDER_NONE);
    // Idle: sync modes go without force, raw needs it.
    CHECK_EQ(irh_owner_claim(&o, IRH_HOLDER_USB, IRH_MODE_RAW, false, false, &why), IRH_HOLDER_POLLEN);
    CHECK_EQ(irh_owner_claim(&o, IRH_HOLDER_USB, IRH_MODE_PALM, false, false, &why), IRH_HOLDER_NONE);
    // A TCP session is refused with holder USB; USB releasing lets it in.
    CHECK_EQ(irh_owner_claim(&o, IRH_HOLDER_TCP, IRH_MODE_PALM, true, false, &why), IRH_HOLDER_USB);
    CHECK(!irh_owner_release(&o, IRH_HOLDER_TCP));
    CHECK(irh_owner_release(&o, IRH_HOLDER_USB));
    CHECK(!irh_owner_release(&o, IRH_HOLDER_USB));
    CHECK_EQ(irh_owner_claim(&o, IRH_HOLDER_TCP, IRH_MODE_CE, false, false, &why), IRH_HOLDER_NONE);
    CHECK_EQ(irh_owner_claim(&o, IRH_HOLDER_USB, IRH_MODE_CE, false, false, &why), IRH_HOLDER_TCP);
    // The holder's own re-claim is refused if Pollen got busy, and keeps the claim.
    CHECK_EQ(irh_owner_claim(&o, IRH_HOLDER_TCP, IRH_MODE_PALM, false, true, &why), IRH_HOLDER_POLLEN);
    CHECK_EQ(o.holder, IRH_HOLDER_TCP);
    CHECK_EQ(o.mode, IRH_MODE_CE);

    // Two sessions sharing an owner: REFUSED names the other and its mode.
    irh_owner shared = {0};
    host h1, h2;
    irh_session a, b;
    setup(&a, &shared, &h1, IRH_HOLDER_USB, buf);
    setup(&b, &shared, &h2, IRH_HOLDER_TCP, buf2);
    hello(&a, &h1);
    hello(&b, &h2);
    FEED(&b, 0, 0xB7, 0x02, 0x02, 0x00, 0x02, 0x00);
    CHECK(out_is(&h2, 0, IRH_CLAIMED, IRH_MODE_PALM));
    FEED(&a, 0, 0xB7, 0x02, 0x02, 0x00, 0x01, 0x01);
    CHECK(out_is(&h1, 0, IRH_REFUSED, IRH_MODE_PALM));
    CHECK_EQ(h1.out[5], IRH_HOLDER_TCP);
    CHECK_EQ(a.n.refused, 1);
    // A RELEASE from the one that doesn't hold it.
    h1.n = 0;
    FEED(&a, 0, 0xB7, 0x03, 0x00, 0x00);
    CHECK(out_is(&h1, 0, IRH_ERR, IRH_ERR_NOT_CLAIMED));
    CHECK_EQ(shared.holder, IRH_HOLDER_TCP);
    // Pollen takes it back.
    h2.n = 0;
    irh_take_back(&a);
    CHECK_EQ(h1.n, 4 + h1.out[2]);
    irh_take_back(&b);
    CHECK(out_is(&h2, 0, IRH_RELEASED, IRH_REL_TAKEN));
    CHECK_EQ(shared.holder, IRH_HOLDER_NONE);
}

static void test_timeout(void)
{
    irh_owner o = {0};
    host h;
    irh_session s;
    setup(&s, &o, &h, IRH_HOLDER_USB, buf);
    hello(&s, &h);
    FEED(&s, 1 * SEC, 0xB7, 0x02, 0x02, 0x00, 0x02, 0x00);
    CHECK(irh_claimed(&s));
    h.n = 0;
    // PINGs every 10 s keep it, and so do messages that get ERR 3.
    for (int i = 1; i <= 6; i++) {
        irh_tick(&s, (1 + 10 * i) * SEC - 1);
        FEED(&s, (1 + 10 * i) * SEC, 0xB7, 0x04, 0x04, 0x00, 1, 0, 0, 0);
    }
    FEED(&s, 81 * SEC, 0xB7, 0x20, 0x01, 0x00, 0x55);
    irh_tick(&s, 110 * SEC);
    CHECK(irh_claimed(&s));
    // A bad message doesn't.
    FEED(&s, 100 * SEC, 0xB7, 0x7F, 0x00, 0x00);
    h.n = 0;
    irh_tick(&s, 111 * SEC - 1);
    CHECK(irh_claimed(&s));
    CHECK_EQ(h.n, 0);
    irh_tick(&s, 111 * SEC);
    CHECK(!irh_claimed(&s));
    CHECK(out_is(&h, 0, IRH_RELEASED, IRH_REL_TIMEOUT));
    CHECK_EQ(s.n.timeouts, 1);
    // Once only, and the session stays.
    h.n = 0;
    irh_tick(&s, 200 * SEC);
    CHECK_EQ(h.n, 0);
    CHECK(s.hello && s.open);
    // No claim, no timeout.
    CHECK_EQ(o.holder, IRH_HOLDER_NONE);
}

static void test_close(void)
{
    irh_owner o = {0};
    host h;
    irh_session s;
    setup(&s, &o, &h, IRH_HOLDER_USB, buf);
    hello(&s, &h);
    FEED(&s, 0, 0xB7, 0x02, 0x02, 0x00, 0x03, 0x00);
    CHECK_EQ(o.holder, IRH_HOLDER_USB);
    // Half a message, then the port closes: the claim goes and nothing is sent.
    FEED(&s, 0, 0xB7, 0x04, 0x04);
    h.n = 0;
    irh_close(&s);
    CHECK_EQ(o.holder, IRH_HOLDER_NONE);
    CHECK_EQ(h.n, 0);
    CHECK(!s.open && !s.hello);
    // A new session starts clean and needs HELLO.
    irh_open(&s, 5 * SEC);
    FEED(&s, 5 * SEC, 0xB7, 0x02, 0x02, 0x00, 0x03, 0x00);
    CHECK(out_is(&h, 0, IRH_ERR, IRH_ERR_BAD));
    h.n = 0;
    hello(&s, &h);
    FEED(&s, 5 * SEC, 0xB7, 0x02, 0x02, 0x00, 0x03, 0x00);
    CHECK(out_is(&h, 0, IRH_CLAIMED, IRH_MODE_CE));
    // Opening again over an open session drops its claim too.
    irh_open(&s, 6 * SEC);
    CHECK_EQ(o.holder, IRH_HOLDER_NONE);
}

// The buffer toward the PDA as a real ring that nobody drains, with the
// skip hostlink.c does for a new claim.
static bytering ring;
static uint8_t ring_buf[IRH_SYNC_WINDOW];
static uint32_t ring_skip;
static void r_data(void *ctx, const uint8_t *d, size_t n) { (void)ctx; CHECK(bytering_put(&ring, d, n)); }
static size_t r_room(void *ctx) { (void)ctx; return bytering_room(&ring); }
static void r_new_claim(void *ctx) { (void)ctx; ring_skip = bytering_head(&ring); }

static void link_up(irh_session *s, bytering *up)
{
    irh_sync_event ev = {.type = IRH_EV_LINK_UP, .code = IRH_KIND_PALM, .pos = bytering_head(up)};
    CHECK(irh_sync_deliver(s, up, &ev));
    CHECK(s->link_up);
}

// A new claim over bytes the last one left toward the PDA: its 4096-byte
// window all fits. Then Pollen takes the IR back: LINK_DOWN 2, RELEASED 3.
static void test_new_claim(void)
{
    static uint8_t up_buf[256], data[IRH_HDR + IRH_MAX_PAYLOAD];
    bytering up;
    bytering_init(&up, up_buf, sizeof(up_buf));
    bytering_init(&ring, ring_buf, sizeof(ring_buf));
    ring_skip = 0;
    irh_owner o = {0};
    host h;
    irh_session s;
    memset(&h, 0, sizeof(h));
    irh_io io = {h_write, h_busy, &h};
    irh_session_init(&s, IRH_HOLDER_USB, &o, &caps, &io, buf);
    irh_sync_io sio = {r_data, r_room, s_line, NULL, r_new_claim};
    irh_session_sync(&s, &sio, out);
    irh_open(&s, 0);
    hello(&s, &h);
    FEED(&s, 0, 0xB7, 0x02, 0x02, 0x00, IRH_MODE_PALM, 0x00);
    link_up(&s, &up);
    static uint8_t pl[IRH_MAX_PAYLOAD];
    memset(pl, 0x55, sizeof(pl));
    feed(&s, data, irh_build(data, sizeof(data), IRH_DATA_H, pl, 1000), 0);
    CHECK_EQ(bytering_used(&ring), 1000);
    h.n = 0;
    FEED(&s, 0, 0xB7, 0x03, 0x00, 0x00, 0xB7, 0x02, 0x02, 0x00, IRH_MODE_PALM, 0x00);
    CHECK(out_is(&h, 0, IRH_LINK_DOWN, IRH_DOWN_RELEASED));
    CHECK(out_is(&h, 5, IRH_RELEASED, IRH_REL_ASKED));
    static const uint8_t claimed[] = {0xB7, 0x82, 0x05, 0x00, IRH_MODE_PALM, 0x00, 0x10, 0x00, 0x00};
    CHECK(h.n == 10 + sizeof(claimed) && memcmp(h.out + 10, claimed, sizeof(claimed)) == 0);
    // The irda task skips before it posts the next LINK_UP.
    bytering_skip_to(&ring, ring_skip);
    link_up(&s, &up);
    h.n = 0;
    feed(&s, data, irh_build(data, sizeof(data), IRH_DATA_H, pl, IRH_SYNC_WINDOW), 0);
    CHECK_EQ(h.n, 0);
    CHECK_EQ(bytering_used(&ring), IRH_SYNC_WINDOW);
    // A claim over its own claim with a link up ends that link first.
    FEED(&s, 0, 0xB7, 0x02, 0x02, 0x00, IRH_MODE_CE, 0x00);
    CHECK(out_is(&h, 0, IRH_LINK_DOWN, IRH_DOWN_RELEASED));
    CHECK(out_is(&h, 5, IRH_CLAIMED, IRH_MODE_CE));
    CHECK(!s.link_up);
    // Taken back on the device.
    bytering_skip_to(&ring, ring_skip);
    irh_sync_event ce = {.type = IRH_EV_LINK_UP, .code = IRH_KIND_CE, .pos = bytering_head(&up)};
    CHECK(irh_sync_deliver(&s, &up, &ce));
    h.n = 0;
    irh_take_back(&s);
    CHECK(out_is(&h, 0, IRH_LINK_DOWN, IRH_DOWN_RELEASED));
    CHECK(out_is(&h, 5, IRH_RELEASED, IRH_REL_TAKEN));
    CHECK_EQ(h.n, 10);
    CHECK_EQ(o.holder, IRH_HOLDER_NONE);
    // Nothing more once it's gone.
    irh_take_back(&s);
    CHECK_EQ(h.n, 10);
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

static void replay(const char *name)
{
    char path[128];
    snprintf(path, sizeof(path), "fixtures/irhost/%s", name);
    FILE *f = fopen(path, "r");
    CHECK(f != NULL);
    if (!f) {
        return;
    }
    irh_owner o = {0};
    host h;
    irh_session s;
    setup(&s, &o, &h, IRH_HOLDER_USB, buf);
    static uint8_t want[8192];
    size_t wn = 0;
    uint64_t t = 0;
    int sent = 0;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        uint8_t b[256];
        if (line[0] == '>') {
            CHECK_EQ(h.n, wn);
            CHECK(h.n == wn && memcmp(h.out, want, wn) == 0);
            size_t n = hex_line(line + 1, b, sizeof(b));
            feed(&s, b, n, t);
            sent++;
        } else if (line[0] == '<') {
            size_t n = hex_line(line + 1, b, sizeof(b));
            memcpy(want + wn, b, n);
            wn += n;
        } else if (strncmp(line, "= time ", 7) == 0) {
            t = strtoull(line + 7, NULL, 10);
        } else if (strncmp(line, "= busy ", 7) == 0) {
            h.busy = atoi(line + 7) != 0;
        }
    }
    fclose(f);
    CHECK(sent > 0);
    CHECK_EQ(h.n, wn);
    CHECK(h.n == wn && memcmp(h.out, want, wn) == 0);
    if (h.n != wn || memcmp(h.out, want, wn) != 0) {
        fprintf(stderr, "%s: got", name);
        for (size_t i = 0; i < h.n; i++) {
            fprintf(stderr, " %02X", h.out[i]);
        }
        fprintf(stderr, "\n");
    }
}

void test_irhost(void)
{
    test_builders();
    test_hello();
    test_resync();
    test_control();
    test_ownership();
    test_timeout();
    test_close();
    test_new_claim();
    replay("hello-caps.hex");
    replay("claim.hex");
    replay("refused.hex");
    replay("ping.hex");
    replay("err.hex");
}
