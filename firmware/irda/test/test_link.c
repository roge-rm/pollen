// SPDX-License-Identifier: GPL-3.0-or-later
// A primary and a secondary wired back to back through a fake wire and clock:
// discovery, connect with speed negotiation, data both ways, lost frames,
// disconnects, link loss, refusal, media busy, a lost UA, busy and reset.
#include <stdbool.h>
#include <string.h>
#include "check.h"
#include "irlap.h"

#define NPKT 16
#define PF_BIT 0x10

typedef struct packet {
    bool used;
    int to;
    uint32_t at;     // arrival time, end of the last byte
    uint32_t baud;
    size_t n;
    uint8_t b[SIR_ENCODED_MAX(2 + IRLAP_MAX_DATA, 160)];
} packet;

typedef struct end {
    irlap l;
    int id;
    uint32_t baud;
    uint8_t rx[32768];
    size_t rx_len;
    int rx_msgs;
    int connects;
    uint32_t conn_baud;
    int discs;
    irlap_reason reason;
    irlap_device devs[IRLAP_MAX_DEVICES];
    int ndevs;
    int confirms;
    bool media_busy;
    int found;
    irlap_device found_dev;
    bool refuse;
    int i_frames;    // I frames this end put on the wire
    int resets;
} end;

typedef struct world {
    uint32_t t;
    end e[2];
    packet q[NPKT];
    uint32_t wire_free;
    bool drop_next_i[2];
    bool drop_next_ua[2];
    int sends[2];
    uint8_t last_ctl[2];
    int dropped;
    bool cut;
    int mismatched;
} world;

static world w;

static uint8_t frame_control(const uint8_t *b, size_t n)
{
    sir_decoder d;
    sir_decoder_init(&d);
    for (size_t i = 0; i < n; i++) {
        if (sir_decode_byte(&d, b[i])) {
            return d.buf[1];
        }
    }
    return 0xff;
}

static void w_send(void *u, const uint8_t *b, size_t n)
{
    end *e = u;
    uint8_t c = frame_control(b, n);
    bool is_i = (c & 1) == 0;
    if (is_i) {
        e->i_frames++;
    }
    w.sends[e->id]++;
    w.last_ctl[e->id] = c;
    if (w.cut) {
        return;
    }
    if ((c & ~PF_BIT) == 0x63 && w.drop_next_ua[e->id]) {
        w.drop_next_ua[e->id] = false;
        w.dropped++;
        return;
    }
    if (is_i && w.drop_next_i[e->id]) {
        w.drop_next_i[e->id] = false;
        w.dropped++;
        return;
    }
    uint32_t start = w.wire_free > w.t ? w.wire_free : w.t;
    uint32_t at = start + (uint32_t)((n * 10000 + e->baud - 1) / e->baud);
    w.wire_free = at;
    for (int i = 0; i < NPKT; i++) {
        if (!w.q[i].used) {
            packet *p = &w.q[i];
            p->used = true;
            p->to = 1 - e->id;
            p->at = at;
            p->baud = e->baud;
            p->n = n;
            memcpy(p->b, b, n);
            return;
        }
    }
    CHECK(!"packet queue full");
}

static uint32_t w_now(void *u) { (void)u; return w.t; }
static void w_baud(void *u, uint32_t b) { ((end *)u)->baud = b; }

static void w_disc_ind(void *u, const irlap_device *d)
{
    end *e = u;
    e->found++;
    e->found_dev = *d;
}

static void w_disc_conf(void *u, const irlap_device *d, int n, bool busy)
{
    end *e = u;
    e->confirms++;
    e->media_busy = busy;
    e->ndevs = n;
    if (n > 0) {
        memcpy(e->devs, d, sizeof(*d) * (size_t)n);
    }
}

static bool w_conn_ind(void *u, uint32_t peer)
{
    (void)peer;
    return !((end *)u)->refuse;
}

static void w_conn_conf(void *u, uint32_t peer, uint32_t baud)
{
    (void)peer;
    end *e = u;
    e->connects++;
    e->conn_baud = baud;
}

static void w_data(void *u, const uint8_t *d, size_t n)
{
    end *e = u;
    if (e->rx_len + n <= sizeof(e->rx)) {
        memcpy(e->rx + e->rx_len, d, n);
        e->rx_len += n;
    }
    e->rx_msgs++;
}

static void w_reset(void *u)
{
    ((end *)u)->resets++;
}

static void w_disconnect(void *u, irlap_reason r)
{
    end *e = u;
    e->discs++;
    e->reason = r;
}

static const irlap_ops ops = {
    .send = w_send, .now_ms = w_now, .set_baud = w_baud,
    .discovery_indication = w_disc_ind, .discovery_confirm = w_disc_conf,
    .connect_indication = w_conn_ind, .connect_confirm = w_conn_conf,
    .data_indication = w_data, .disconnect_indication = w_disconnect,
    .reset_indication = w_reset,
};

static void setup_idle(uint8_t s_baud_mask, uint8_t s_disconnect_s, uint16_t p_idle_poll_ms)
{
    memset(&w, 0, sizeof(w));
    w.t = 100;
    for (int i = 0; i < 2; i++) {
        w.e[i].id = i;
    }
    irlap_config p = {
        .addr = 0xa1a2a3a4, .hints = {0x84}, .hint_len = 1, .nickname = "Primary",
        .baud_mask = IRLAP_BAUD_SIR_ALL, .min_turn_us = 1000, .idle_poll_ms = p_idle_poll_ms,
    };
    irlap_config s = {
        .addr = 0xb1b2b3b4, .hints = {0x84, 0x24}, .hint_len = 2, .nickname = "Pollen",
        .baud_mask = s_baud_mask, .min_turn_us = 500, .disconnect_s = s_disconnect_s,
    };
    irlap_init(&w.e[0].l, &p, &ops, &w.e[0]);
    irlap_init(&w.e[1].l, &s, &ops, &w.e[1]);
}

static void setup(uint8_t s_baud_mask, uint8_t s_disconnect_s)
{
    setup_idle(s_baud_mask, s_disconnect_s, 10);
}

static void run(uint32_t ms)
{
    for (uint32_t k = 0; k < ms; k++) {
        w.t++;
        for (int i = 0; i < NPKT; i++) {
            packet *p = &w.q[i];
            if (p->used && (int32_t)(w.t - p->at) >= 0) {
                p->used = false;
                if (p->baud != w.e[p->to].baud) {
                    w.mismatched++;
                    continue;
                }
                irlap_rx(&w.e[p->to].l, p->b, p->n);
            }
        }
        irlap_poll(&w.e[0].l);
        irlap_poll(&w.e[1].l);
    }
}

// Runs until cond holds or ms run out. Returns the time it took.
#define RUN_UNTIL(cond, ms) ({ \
    uint32_t start_ = w.t; \
    while (!(cond) && w.t - start_ < (ms)) run(1); \
    w.t - start_; })

static end *P = &w.e[0];
static end *S = &w.e[1];

static void discover_and_connect(uint32_t want_baud)
{
    irlap_discovery_request(&P->l);
    RUN_UNTIL(P->confirms > 0, 3000);
    CHECK_EQ(P->confirms, 1);
    CHECK(!P->media_busy);
    CHECK_EQ(P->ndevs, 1);
    CHECK_EQ(P->devs[0].addr, 0xb1b2b3b4);
    CHECK(strcmp(P->devs[0].nickname, "Pollen") == 0);
    CHECK_EQ(P->devs[0].hint_len, 2);
    CHECK_EQ(P->devs[0].hints[1], 0x24);
    run(50);
    CHECK_EQ(S->found, 1);
    CHECK(strcmp(S->found_dev.nickname, "Primary") == 0);
    CHECK_EQ(S->found_dev.addr, 0xa1a2a3a4);

    CHECK(irlap_connect_request(&P->l, P->devs[0].addr));
    RUN_UNTIL(P->connects && S->connects, 2000);
    CHECK_EQ(P->connects, 1);
    CHECK_EQ(S->connects, 1);
    CHECK_EQ(P->conn_baud, want_baud);
    CHECK_EQ(S->conn_baud, want_baud);
    CHECK_EQ(P->baud, want_baud);
    CHECK_EQ(S->baud, want_baud);
    CHECK(irlap_connected(&P->l));
    CHECK(irlap_connected(&S->l));
    run(100);
    CHECK_EQ(w.mismatched, 0);
}

static void fill(uint8_t *b, size_t n, uint8_t seed)
{
    for (size_t i = 0; i < n; i++) {
        b[i] = (uint8_t)(seed + i * 7);   // covers C0, C1 and 7D
    }
}

static void test_data_and_retransmit(void)
{
    setup(IRLAP_BAUD_9600 | IRLAP_BAUD_19200 | IRLAP_BAUD_38400 | IRLAP_BAUD_57600, 8);
    discover_and_connect(57600);

    // Negotiated sizes: 500 ms at 57600 holds 2880 bytes, and 1024 is the
    // most that fits with every byte escaped.
    CHECK_EQ(irlap_max_data(&P->l), 1024);
    CHECK_EQ(irlap_max_data(&S->l), 1024);
    CHECK_EQ(P->l.qos.disconnect_ms, 8000);
    CHECK_EQ(S->l.qos.disconnect_ms, 8000);
    CHECK_EQ(P->l.qos.peer_min_turn_us, 500);
    CHECK_EQ(S->l.qos.peer_min_turn_us, 1000);

    // Primary to secondary, then the other way, both queue slots used.
    static uint8_t a[2048], b[2048];
    fill(a, 300, 1);
    fill(b, 200, 50);
    CHECK(irlap_data_request(&P->l, a, 100));
    CHECK(irlap_data_request(&P->l, a + 100, 200));
    CHECK(!irlap_data_request(&P->l, a, 10));   // queue full
    CHECK(irlap_data_request(&S->l, b, 150));
    CHECK(irlap_data_request(&S->l, b + 150, 50));
    RUN_UNTIL(S->rx_len == 300 && P->rx_len == 200, 2000);
    CHECK_EQ(S->rx_len, 300);
    CHECK(memcmp(S->rx, a, 300) == 0);
    CHECK_EQ(P->rx_len, 200);
    CHECK(memcmp(P->rx, b, 200) == 0);
    CHECK_EQ(P->i_frames, 2);
    CHECK_EQ(S->i_frames, 2);

    // Lost I frame from the primary: F-timer, RR poll, then a resend.
    S->rx_len = 0;
    S->rx_msgs = 0;
    w.drop_next_i[0] = true;
    CHECK(irlap_data_request(&P->l, a, 64));
    RUN_UNTIL(S->rx_len == 64, 3000);
    CHECK_EQ(w.dropped, 1);
    CHECK_EQ(S->rx_msgs, 1);
    CHECK(memcmp(S->rx, a, 64) == 0);
    CHECK_EQ(P->i_frames, 4);

    // Lost I frame from the secondary: the primary's next poll carries the
    // old Nr and the secondary sends it again.
    P->rx_len = 0;
    P->rx_msgs = 0;
    w.drop_next_i[1] = true;
    CHECK(irlap_data_request(&S->l, b, 77));
    RUN_UNTIL(P->rx_len == 77, 3000);
    CHECK_EQ(w.dropped, 2);
    CHECK_EQ(P->rx_msgs, 1);
    CHECK(memcmp(P->rx, b, 77) == 0);
    CHECK_EQ(S->i_frames, 4);

    // Full size frames both ways, all escapes, and one too big.
    S->rx_len = P->rx_len = 0;
    fill(a, 2048, 3);
    memset(b, 0x7d, 1024);
    CHECK(!irlap_data_request(&P->l, a, 1025));
    CHECK(irlap_data_request(&P->l, a, 1024));
    CHECK(irlap_data_request(&S->l, b, 1024));
    RUN_UNTIL(S->rx_len == 1024 && P->rx_len == 1024, 3000);
    CHECK(S->rx_len == 1024 && memcmp(S->rx, a, 1024) == 0);
    CHECK(P->rx_len == 1024 && memcmp(P->rx, b, 1024) == 0);
    // An all escaped full frame fits in the peer's 500 ms turnaround.
    static uint8_t enc[SIR_ENCODED_MAX(2 + 1024, 160)];
    const uint8_t hdr[2] = {0x7d, 0x7d};
    size_t en = sir_encode(enc, sizeof(enc), P->l.qos.tx_xbofs + 1u, hdr, 2, b, 1024);
    CHECK(en * 10000 / 57600 <= 500);

    // Secondary busy: data waits until it clears.
    S->rx_len = 0;
    irlap_set_local_busy(&S->l, true);
    CHECK(irlap_data_request(&P->l, a, 10));
    run(500);
    CHECK_EQ(S->rx_len, 0);
    CHECK(P->l.remote_busy);
    irlap_set_local_busy(&S->l, false);
    RUN_UNTIL(S->rx_len == 10, 1000);
    CHECK_EQ(S->rx_len, 10);

    // Primary disconnects.
    irlap_disconnect_request(&P->l);
    RUN_UNTIL(P->discs && S->discs, 2000);
    CHECK_EQ(P->discs, 1);
    CHECK_EQ(S->discs, 1);
    CHECK_EQ(P->reason, IRLAP_REASON_USER);
    CHECK_EQ(S->reason, IRLAP_REASON_REMOTE);
    CHECK_EQ(P->baud, 9600);
    CHECK_EQ(S->baud, 9600);
    CHECK(!irlap_connected(&P->l));
    CHECK(!irlap_connected(&S->l));
    CHECK(!irlap_data_request(&P->l, a, 10));
    CHECK_EQ(w.mismatched, 0);
}

static void test_secondary_disconnect(void)
{
    setup(IRLAP_BAUD_SIR_ALL, 0);
    discover_and_connect(115200);
    // 500 ms at 115200 holds 5760 bytes, so full 2048 byte frames.
    CHECK_EQ(irlap_max_data(&P->l), 2048);
    CHECK_EQ(P->l.qos.disconnect_ms, 40000);
    irlap_disconnect_request(&S->l);
    RUN_UNTIL(P->discs && S->discs, 2000);
    CHECK_EQ(P->reason, IRLAP_REASON_REMOTE);
    CHECK_EQ(S->reason, IRLAP_REASON_USER);
    CHECK_EQ(P->baud, 9600);
    CHECK_EQ(S->baud, 9600);
}

static void test_link_lost(void)
{
    setup(IRLAP_BAUD_9600 | IRLAP_BAUD_19200, 3);
    discover_and_connect(19200);
    // 500 ms at 19200 holds 960 bytes, so 256 escaped is the most we send.
    CHECK_EQ(irlap_max_data(&P->l), 256);
    CHECK_EQ(P->l.qos.disconnect_ms, 3000);
    w.cut = true;
    uint32_t took = RUN_UNTIL(P->discs && S->discs, 10000);
    CHECK(took >= 3000 && took <= 3700);
    CHECK_EQ(P->reason, IRLAP_REASON_TIMEOUT);
    CHECK_EQ(S->reason, IRLAP_REASON_TIMEOUT);
    CHECK_EQ(P->baud, 9600);
    CHECK_EQ(S->baud, 9600);
}

static void test_refused(void)
{
    setup(0, 0);   // secondary at 9600 only
    S->refuse = true;
    irlap_discovery_request(&P->l);
    RUN_UNTIL(P->confirms > 0, 3000);
    CHECK_EQ(P->ndevs, 1);
    CHECK(irlap_connect_request(&P->l, 0xb1b2b3b4));
    RUN_UNTIL(P->discs, 2000);
    CHECK_EQ(P->discs, 1);
    CHECK_EQ(P->reason, IRLAP_REASON_FAILED);
    CHECK_EQ(S->connects, 0);
    // Nobody answers a connect to an unknown address.
    CHECK(irlap_connect_request(&P->l, 0x12345678));
    uint32_t took = RUN_UNTIL(P->discs == 2, 5000);
    CHECK_EQ(P->discs, 2);
    CHECK(took >= 3000);
    CHECK_EQ(P->reason, IRLAP_REASON_FAILED);
}

static void test_media_busy(void)
{
    setup(0, 0);
    const uint8_t noise[] = {0x55, 0xaa};
    // Quiet air: discovery starts once 500 ms have gone by since start.
    irlap_discovery_request(&P->l);
    CHECK_EQ(P->l.state, IRLAP_MEDIA_SENSE);
    // Noise every 100 ms keeps it from starting, and it gives up after 3 s.
    for (int i = 0; i < 40 && !P->confirms; i++) {
        irlap_rx(&P->l, noise, sizeof(noise));
        run(100);
    }
    CHECK_EQ(P->confirms, 1);
    CHECK(P->media_busy);
    CHECK_EQ(P->ndevs, 0);
    CHECK_EQ(S->found, 0);

    // After the noise stops it waits 500 ms, then runs.
    irlap_rx(&P->l, noise, sizeof(noise));
    irlap_discovery_request(&P->l);
    uint32_t start = w.t;
    RUN_UNTIL(P->l.state == IRLAP_QUERY, 1000);
    CHECK(w.t - start >= 499);
    RUN_UNTIL(P->confirms == 2, 3000);
    CHECK(!P->media_busy);
    CHECK_EQ(P->ndevs, 1);
}

// The secondary's UA is lost: the primary asks again at 9600 and the
// secondary, hearing nothing at the new speed, goes back to listen for it.
static void test_lost_ua(void)
{
    setup(IRLAP_BAUD_SIR_ALL, 0);
    irlap_discovery_request(&P->l);
    RUN_UNTIL(P->confirms > 0, 3000);
    CHECK_EQ(P->ndevs, 1);
    run(50);
    w.drop_next_ua[1] = true;
    CHECK(irlap_connect_request(&P->l, 0xb1b2b3b4));
    RUN_UNTIL(S->discs > 0, 2000);
    CHECK_EQ(w.dropped, 1);
    CHECK_EQ(S->connects, 1);
    CHECK_EQ(S->discs, 1);
    CHECK_EQ(S->reason, IRLAP_REASON_FAILED);
    CHECK_EQ(S->baud, 9600);
    CHECK_EQ(P->connects, 0);
    uint32_t took = RUN_UNTIL(P->connects && S->connects == 2, 3000);
    CHECK(took < 3000);
    CHECK_EQ(P->connects, 1);
    CHECK_EQ(P->baud, 115200);
    CHECK_EQ(S->baud, 115200);
    CHECK(irlap_connected(&P->l));
    CHECK(irlap_connected(&S->l));
    // The link carries data after that.
    const uint8_t d[] = {1, 2, 3};
    CHECK(irlap_data_request(&P->l, d, 3));
    RUN_UNTIL(S->rx_len == 3, 1000);
    CHECK_EQ(S->rx_len, 3);
    CHECK_EQ(P->discs, 0);
}

// A UA handed over in 16 byte chunks at 9600, about 17 ms apart, with the
// F-timer running out between two chunks: the primary waits for the frame
// and doesn't send SNRM over it.
static void test_timer_waits_for_frame(void)
{
    setup(0, 0);
    CHECK(irlap_connect_request(&P->l, 0xb1b2b3b4));
    CHECK_EQ(w.sends[0], 1);
    uint32_t deadline = P->l.deadline;

    uint8_t ua[64];
    ua[0] = (uint8_t)(P->l.caddr << 1);
    ua[1] = 0x63 | PF_BIT;
    const uint8_t src[4] = {0xb4, 0xb3, 0xb2, 0xb1}, dst[4] = {0xa4, 0xa3, 0xa2, 0xa1};
    memcpy(ua + 2, src, 4);
    memcpy(ua + 6, dst, 4);
    const uint8_t prm[] = {0x01, 1, 0x02, 0x82, 1, 0x01, 0x83, 1, 0x01, 0x84, 1, 0x01,
                           0x85, 1, 0x80, 0x86, 1, 0x01, 0x08, 1, 0x01};
    memcpy(ua + 10, prm, sizeof(prm));
    static uint8_t enc[SIR_ENCODED_MAX(64, 10)];
    size_t n = sir_encode(enc, sizeof(enc), 10, ua, 10 + sizeof(prm), NULL, 0);
    CHECK(n > 32 && n <= 64);

    // The first chunk lands 4 ms before the deadline, so the next one is
    // 13 ms past it.
    w.t = deadline - 4 - 17;
    size_t pos = 0;
    uint32_t next = deadline - 4;
    while (pos < n || P->l.state == IRLAP_SETUP) {
        w.t++;
        if (pos < n && w.t == next) {
            size_t k = n - pos < 16 ? n - pos : 16;
            irlap_rx(&P->l, enc + pos, k);
            pos += k;
            next += 17;
        }
        irlap_poll(&P->l);
        if ((int32_t)(w.t - deadline) > 200) {
            break;
        }
    }
    CHECK_EQ(w.sends[0], 1);   // no second SNRM
    CHECK_EQ(P->connects, 1);
    CHECK_EQ(P->l.state, IRLAP_NRM_P);
}

// We may send while locally busy; the peer gets RNR when we have nothing.
static void test_local_busy_sends(void)
{
    setup(0, 0);
    discover_and_connect(9600);
    irlap_set_local_busy(&S->l, true);
    const uint8_t d[] = {9, 8, 7, 6};
    CHECK(irlap_data_request(&S->l, d, 4));
    RUN_UNTIL(P->rx_len == 4, 1000);
    CHECK_EQ(P->rx_len, 4);
    CHECK(memcmp(P->rx, d, 4) == 0);
    run(100);
    CHECK(P->l.remote_busy);
    irlap_set_local_busy(&S->l, false);
}

// A peer that stays busy while we want to resend is polled at the idle gap,
// and an idle_poll_ms of 0 means 100 ms.
static void test_busy_poll_gap(void)
{
    setup_idle(0, 0, 0);
    discover_and_connect(9600);
    CHECK_EQ(P->l.cfg.idle_poll_ms, 100);
    int before = w.sends[0];
    run(1000);
    CHECK(w.sends[0] - before <= 11);

    irlap_set_local_busy(&S->l, true);
    const uint8_t d[] = {1};
    CHECK(irlap_data_request(&P->l, d, 1));
    run(300);
    CHECK(P->l.remote_busy);
    CHECK(P->l.retransmit);
    before = w.sends[0];
    run(1000);
    CHECK(w.sends[0] - before <= 11);
    irlap_set_local_busy(&S->l, false);
    RUN_UNTIL(S->rx_len == 1, 1000);
    CHECK_EQ(S->rx_len, 1);
}


// Discovery stopped by an SNRM or by disconnect_request still confirms.
static void test_discovery_stopped(void)
{
    setup(0, 0);
    irlap_discovery_request(&P->l);
    CHECK_EQ(P->l.state, IRLAP_MEDIA_SENSE);
    irlap_disconnect_request(&P->l);
    CHECK_EQ(P->confirms, 1);
    CHECK_EQ(P->ndevs, 0);

    irlap_discovery_request(&P->l);
    RUN_UNTIL(P->l.state == IRLAP_QUERY, 1000);
    irlap_disconnect_request(&P->l);
    CHECK_EQ(P->confirms, 2);
    CHECK_EQ(P->l.state, IRLAP_NDM);

    // S connects to P while P waits for a quiet air.
    run(1000);
    const uint8_t noise[] = {0x55};
    irlap_rx(&P->l, noise, 1);
    irlap_discovery_request(&P->l);
    CHECK_EQ(P->l.state, IRLAP_MEDIA_SENSE);
    CHECK(irlap_connect_request(&S->l, 0xa1a2a3a4));
    RUN_UNTIL(P->connects && S->connects, 1000);
    CHECK_EQ(P->confirms, 3);
    CHECK(!P->media_busy);
    CHECK_EQ(P->l.state, IRLAP_NRM_S);
    CHECK_EQ(S->l.state, IRLAP_NRM_P);
}

// An SNRM on the connection address resets the link: UA, numbers back to 0.
static void test_reset_snrm(void)
{
    setup(0, 0);
    discover_and_connect(9600);
    const uint8_t d[] = {5, 5};
    CHECK(irlap_data_request(&P->l, d, 2));
    RUN_UNTIL(S->rx_len == 2, 1000);
    run(50);
    CHECK(S->l.vr != 0);
    w.cut = true;
    run(50);
    uint8_t f[2] = {(uint8_t)(S->l.caddr << 1 | 1), 0x83 | PF_BIT};
    static uint8_t enc[SIR_ENCODED_MAX(2, 10)];
    size_t n = sir_encode(enc, sizeof(enc), 1, f, 2, NULL, 0);
    irlap_rx(&S->l, enc, n);
    CHECK_EQ(w.last_ctl[1], 0x63 | PF_BIT);
    CHECK_EQ(S->l.vr, 0);
    CHECK_EQ(S->l.vs, 0);
    CHECK(irlap_connected(&S->l));
    CHECK_EQ(S->discs, 0);
    CHECK_EQ(S->resets, 1);
}

void test_link(void)
{
    test_data_and_retransmit();
    test_secondary_disconnect();
    test_link_lost();
    test_refused();
    test_media_busy();
    test_lost_ua();
    test_timer_waits_for_frame();
    test_local_busy_sends();
    test_busy_poll_gap();
    test_discovery_stopped();
    test_reset_snrm();
}
