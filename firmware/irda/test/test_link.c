// SPDX-License-Identifier: GPL-3.0-or-later
// A primary and a secondary wired back to back through a fake wire and clock:
// discovery, connect with speed negotiation, data both ways, lost frames,
// disconnects, link loss, refusal, media busy, a lost UA, busy, reset and the
// primary's early re-poll.
#include <stdbool.h>
#include <string.h>
#include "check.h"
#include "irlap.h"

#define NPKT 16
#define PF_BIT 0x10

typedef struct packet {
    bool used;
    int to;
    uint32_t start;  // first byte on the air
    uint32_t at;     // arrival time, end of the last byte
    uint32_t baud;
    size_t n;
    size_t done;     // bytes handed over so far
    bool echo;       // the sender hearing itself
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
    int lossy_n;     // lossy list additions reported
    uint32_t lossy_peer, lossy_baud, lossy_resent, lossy_sent;
    int name_matches;   // list entries matched by nickname and hints
    uint32_t name_peer;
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
    int drop_i_every[2];     // drop every Nth new I frame this end sends
    int i_seen[2];
    uint32_t delay[2];       // this end starts every reply this much later
    uint32_t late_once[2];   // the next send starts this much later, and the
                             // end hears nothing until then
    uint32_t start_at[2];    // the next send starts at this time, if set
    uint32_t deaf_until[2];
    bool collide;            // frames overlapping on the air are garbled
    bool meet_early;         // the secondary's next send starts just as the
                             // primary's early re-poll would
    int deaf_drops;
    int garbled;
    bool echo[2];            // this end hears its own frames as it sends them
    uint32_t echo_lag;       // ...this much later
    size_t echo_skip;        // ...missing their first bytes
    int echoes;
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
    for (int i = 0; w.echo[e->id] && n > w.echo_skip && i < NPKT; i++) {
        if (!w.q[i].used) {
            packet *p = &w.q[i];
            memset(p, 0, sizeof(*p));
            p->used = true;
            p->to = e->id;
            p->echo = true;
            p->start = w.t + w.echo_lag;
            p->n = n - w.echo_skip;
            p->at = p->start + (uint32_t)((p->n * 10000 + e->baud - 1) / e->baud);
            p->baud = e->baud;
            memcpy(p->b, b + w.echo_skip, p->n);
            w.echoes++;
            break;
        }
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
    if (is_i && w.drop_i_every[e->id] && ++w.i_seen[e->id] % w.drop_i_every[e->id] == 0) {
        w.dropped++;
        return;
    }
    // With collisions on, each frame goes out when sent; else the wire
    // takes one at a time.
    uint32_t start = w.collide || w.wire_free <= w.t ? w.t : w.wire_free;
    start += w.delay[e->id];
    if (w.late_once[e->id]) {
        start += w.late_once[e->id];
        w.deaf_until[e->id] = start;
        w.late_once[e->id] = 0;
    }
    if (w.meet_early && e->id == 1) {
        w.meet_early = false;
        w.start_at[1] = w.e[0].l.poll_end_ms + irlap_early_wait(&w.e[0].l);
    }
    if (w.start_at[e->id]) {
        start = w.start_at[e->id];
        w.start_at[e->id] = 0;
    }
    uint32_t at = start + (uint32_t)((n * 10000 + e->baud - 1) / e->baud);
    // A frame sent late doesn't hold the wire meanwhile, so the other end's
    // frames can meet it.
    if (start == (w.wire_free > w.t ? w.wire_free : w.t)) {
        w.wire_free = at;
    }
    bool hit = false;
    if (w.collide) {
        for (int i = 0; i < NPKT; i++) {
            packet *q = &w.q[i];
            if (q->used && !q->echo && q->to == e->id && q->start <= at && start <= q->at) {
                q->b[q->n - 2] ^= 0x21;
                hit = true;
                w.garbled++;
            }
        }
    }
    for (int i = 0; i < NPKT; i++) {
        if (!w.q[i].used) {
            packet *p = &w.q[i];
            p->used = true;
            p->to = 1 - e->id;
            p->start = start;
            p->at = at;
            p->baud = e->baud;
            p->n = n;
            p->done = 0;
            p->echo = false;
            memcpy(p->b, b, n);
            if (hit) {
                p->b[n - 2] ^= 0x21;
                w.garbled++;
            }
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

static void w_lossy(void *u, uint32_t peer, uint32_t baud, uint32_t resent, uint32_t sent)
{
    end *e = u;
    e->lossy_n++;
    e->lossy_peer = peer;
    e->lossy_baud = baud;
    e->lossy_resent = resent;
    e->lossy_sent = sent;
}

static void w_name_match(void *u, uint32_t peer, const irlap_device *dev)
{
    end *e = u;
    e->name_matches++;
    e->name_peer = peer;
    CHECK_EQ(dev->addr, peer);
}

static const irlap_ops ops = {
    .send = w_send, .now_ms = w_now, .set_baud = w_baud,
    .discovery_indication = w_disc_ind, .discovery_confirm = w_disc_conf,
    .connect_indication = w_conn_ind, .connect_confirm = w_conn_conf,
    .data_indication = w_data, .disconnect_indication = w_disconnect,
    .reset_indication = w_reset, .lossy = w_lossy, .lossy_name_match = w_name_match,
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
            // Bytes are handed over as they arrive, each millisecond.
            if (!p->used || (int32_t)(w.t - p->start) <= 0) {
                continue;
            }
            bool last = (int32_t)(w.t - p->at) >= 0;
            size_t due = p->n;
            if (!last) {
                due = (size_t)(w.t - p->start) * p->baud / 10000;
                if (due > p->n) {
                    due = p->n;
                }
            }
            if (p->baud != w.e[p->to].baud) {
                if (last) {
                    w.mismatched++;
                    p->used = false;
                }
                continue;
            }
            if ((int32_t)(w.t - w.deaf_until[p->to]) < 0) {
                if (last) {
                    w.deaf_drops++;
                    p->used = false;
                }
                p->done = due;
                continue;
            }
            // Freed first, as the receiver may send at once and take the slot.
            size_t from = p->done;
            p->done = due;
            if (last) {
                p->used = false;
            }
            if (due > from) {
                static uint8_t chunk[sizeof(p->b)];
                memcpy(chunk, p->b + from, due - from);
                irlap_rx(&w.e[p->to].l, chunk, due - from);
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

// Sends n frames of size bytes from the primary and checks they arrive.
// Returns the time it took.
static uint32_t transfer(int n, size_t size, uint32_t limit)
{
    static uint8_t a[1024];
    S->rx_len = 0;
    uint32_t start = w.t;
    int queued = 0;
    while ((queued < n || S->rx_len < (size_t)n * size) && w.t - start < limit && irlap_connected(&P->l)) {
        if (queued < n && irlap_tx_room(&P->l) > 0) {
            fill(a, size, (uint8_t)queued);
            CHECK(irlap_data_request(&P->l, a, size));
            queued++;
        }
        run(1);
    }
    CHECK_EQ(S->rx_len, (size_t)n * size);
    for (int k = 0; k < n && S->rx_len == (size_t)n * size; k++) {
        fill(a, size, (uint8_t)k);
        CHECK(memcmp(S->rx + (size_t)k * size, a, size) == 0);
    }
    return w.t - start;
}

// A peer that loses some of our I frames and says nothing: the primary
// polls again well before the F-timer.
static void test_early_repoll(void)
{
    setup(IRLAP_BAUD_SIR_ALL, 0);
    discover_and_connect(115200);
    uint32_t clean = transfer(40, 512, 20000);
    CHECK_EQ(P->l.early_repolls, 0);
    CHECK_EQ(P->l.f_expiries, 0);
    CHECK_EQ(irlap_early_wait(&P->l), 50);   // replies start in a few ms: the floor

    w.drop_i_every[0] = 5;
    uint32_t lossy = transfer(40, 512, 30000);
    int lost = w.dropped;
    CHECK(lost >= 8);
    CHECK_EQ(P->l.early_repolls, (uint32_t)lost);
    CHECK_EQ(P->l.f_expiries, 0);
    CHECK_EQ(P->l.early_backoffs, 0);
    uint32_t per = (lossy - clean) / (uint32_t)lost;
    // Each costs the early wait, the resend's own air time (about 47 ms for
    // 512 bytes at 115200) and a short RR exchange.
    CHECK(per >= 50 && per <= 110);
    CHECK(irlap_connected(&P->l) && irlap_connected(&S->l));

    // Before a few replies are measured the F-timer does it.
    setup(IRLAP_BAUD_SIR_ALL, 0);
    irlap_discovery_request(&P->l);
    RUN_UNTIL(P->confirms > 0, 3000);
    CHECK(irlap_connect_request(&P->l, 0xb1b2b3b4));
    w.drop_next_i[0] = true;
    RUN_UNTIL(P->connects && S->connects, 2000);
    CHECK_EQ(P->l.lat_n, 0);
    transfer(1, 100, 3000);
    CHECK_EQ(w.dropped, 1);
    CHECK_EQ(P->l.early_repolls, 0);
    CHECK_EQ(P->l.f_expiries, 1);
}

// A peer that always takes 200 ms to answer is never polled early, and a
// lost frame waits for the F-timer.
static void test_slow_peer(void)
{
    setup(IRLAP_BAUD_SIR_ALL, 0);
    irlap_discovery_request(&P->l);
    RUN_UNTIL(P->confirms > 0, 3000);
    w.delay[1] = 200;
    CHECK(irlap_connect_request(&P->l, 0xb1b2b3b4));
    RUN_UNTIL(P->connects && S->connects, 2000);
    CHECK(irlap_connected(&P->l));
    transfer(12, 512, 20000);
    CHECK_EQ(P->l.early_repolls, 0);
    CHECK_EQ(P->l.f_expiries, 0);
    CHECK(irlap_early_wait(&P->l) >= 600);
    w.drop_next_i[0] = true;
    transfer(2, 512, 5000);
    CHECK_EQ(w.dropped, 1);
    CHECK_EQ(P->l.early_repolls, 0);
    CHECK_EQ(P->l.f_expiries, 1);
    CHECK(irlap_connected(&P->l));
}

// A transceiver that hears its own frames: the echo isn't the peer starting
// its reply, so the early re-poll times and works as without it. Also with
// the echo late or missing its first bytes. A late echo still comes before
// the peer's reply, as the UART hands bytes over in order.
static void test_repoll_echo(void)
{
    static const struct { uint32_t lag; size_t skip; uint32_t peer; } cases[] = {
        {0, 0, 0}, {3, 0, 5}, {2, 5, 5},
    };
    for (size_t k = 0; k < sizeof(cases) / sizeof(cases[0]); k++) {
        setup(IRLAP_BAUD_SIR_ALL, 0);
        w.echo[0] = true;
        w.echo_lag = cases[k].lag;
        w.echo_skip = cases[k].skip;
        w.delay[1] = cases[k].peer;
        discover_and_connect(115200);
        transfer(10, 512, 20000);
        CHECK(w.echoes > 20);
        CHECK_EQ(irlap_early_wait(&P->l), 50);
        // Every reply started after our frame was off the air.
        for (int i = 0; i < P->l.lat_n; i++) {
            CHECK(P->l.lat[i] >= cases[k].peer && P->l.lat[i] < cases[k].peer + 10);
        }
        w.drop_i_every[0] = 5;
        transfer(40, 512, 30000);
        CHECK(w.dropped >= 8);
        CHECK_EQ(P->l.early_repolls, (uint32_t)w.dropped);
        CHECK_EQ(P->l.f_expiries, 0);
        CHECK_EQ(P->l.early_backoffs, 0);
        CHECK(irlap_connected(&P->l) && irlap_connected(&S->l));
    }

    // A reply heard while we send, not our echo, still counts as a
    // collision after an early re-poll.
    setup(IRLAP_BAUD_SIR_ALL, 0);
    w.collide = true;
    w.echo[0] = true;
    discover_and_connect(115200);
    transfer(10, 512, 20000);
    w.meet_early = true;
    transfer(10, 512, 20000);
    CHECK_EQ(P->l.early_repolls, 1);
    CHECK_EQ(P->l.early_backoffs, 1);
    CHECK(irlap_connected(&P->l) && irlap_connected(&S->l));
}

// A reply that starts after our early re-poll, from a peer that didn't hear
// the re-poll: taken as the reply, and the next early re-poll waits longer.
static void test_late_reply(void)
{
    setup(IRLAP_BAUD_SIR_ALL, 0);
    discover_and_connect(115200);
    transfer(10, 512, 20000);
    CHECK_EQ(P->l.early_mult, 3);
    w.late_once[1] = 120;
    transfer(10, 512, 20000);
    // Two early re-polls go unheard, 50 ms apart.
    CHECK_EQ(w.deaf_drops, 2);
    CHECK_EQ(P->l.early_repolls, 2);
    CHECK_EQ(P->l.early_backoffs, 1);
    CHECK_EQ(P->l.f_expiries, 0);
    CHECK_EQ(P->l.early_mult, 6);
    CHECK(irlap_early_wait(&P->l) >= 120 * 6);
    CHECK(irlap_connected(&P->l) && irlap_connected(&S->l));
    // The wait comes down again once the slow one has gone and enough
    // replies were clean.
    transfer(40, 512, 20000);
    CHECK_EQ(P->l.early_mult, 3);
    CHECK_EQ(irlap_early_wait(&P->l), 50);

    // A peer that turns slow and hears the re-poll answers twice; the link
    // carries on.
    w.delay[1] = 150;
    transfer(10, 512, 20000);
    // Each answer to a re-poll comes in the next round looking like a fast
    // reply, so a few more early re-polls happen; data still all arrives.
    CHECK(P->l.early_backoffs >= 2);
    CHECK(P->l.early_repolls <= 6);
    CHECK(irlap_connected(&P->l) && irlap_connected(&S->l));
}

// A reply that starts just as our early re-poll goes out: both are garbled,
// the F-timer polls again and the early wait doubles.
static void test_repoll_collision(void)
{
    setup(IRLAP_BAUD_SIR_ALL, 0);
    w.collide = true;
    discover_and_connect(115200);
    transfer(10, 512, 20000);
    CHECK_EQ(w.garbled, 0);
    w.meet_early = true;
    transfer(10, 512, 20000);
    CHECK_EQ(w.garbled, 2);
    CHECK_EQ(P->l.early_repolls, 1);
    CHECK_EQ(P->l.f_expiries, 1);
    CHECK_EQ(P->l.early_backoffs, 1);
    CHECK_EQ(P->l.early_mult, 6);
    CHECK(irlap_connected(&P->l) && irlap_connected(&S->l));
}

// Sends n frames of size bytes from the secondary and checks they arrive.
static void transfer_back(int n, size_t size, uint32_t limit)
{
    static uint8_t a[1024];
    P->rx_len = 0;
    uint32_t start = w.t;
    int queued = 0;
    while ((queued < n || P->rx_len < (size_t)n * size) && w.t - start < limit && irlap_connected(&S->l)) {
        if (queued < n && irlap_tx_room(&S->l) > 0) {
            fill(a, size, (uint8_t)queued);
            CHECK(irlap_data_request(&S->l, a, size));
            queued++;
        }
        run(1);
    }
    CHECK_EQ(P->rx_len, (size_t)n * size);
}

// Disconnects from the primary, then connects again to the secondary.
static void reconnect(uint32_t want_baud)
{
    irlap_disconnect_request(&P->l);
    RUN_UNTIL(P->discs && S->discs, 3000);
    CHECK(!irlap_connected(&P->l) && !irlap_connected(&S->l));
    P->connects = S->connects = 0;
    P->discs = S->discs = 0;
    CHECK(irlap_connect_request(&P->l, 0xb1b2b3b4));
    RUN_UNTIL(P->connects && S->connects, 2000);
    CHECK_EQ(P->conn_baud, want_baud);
    CHECK_EQ(S->conn_baud, want_baud);
}

// Pollen as secondary (S), losing a quarter of its I frames at 115200: the
// primary goes on its lossy list, and its next SNRM gets a UA offering
// 57600 at most. The link itself carries on. A clean link adds nothing.
static void test_lossy_secondary(void)
{
    setup(IRLAP_BAUD_SIR_ALL, 0);
    discover_and_connect(115200);
    transfer_back(40, 256, 30000);
    CHECK_EQ(S->lossy_n, 0);
    CHECK(!irlap_lossy_has(&S->l, 0xa1a2a3a4));
    reconnect(115200);

    setup(IRLAP_BAUD_SIR_ALL, 0);
    discover_and_connect(115200);
    w.drop_i_every[1] = 4;
    transfer_back(40, 256, 30000);
    CHECK_EQ(S->lossy_n, 1);
    CHECK_EQ(S->lossy_peer, 0xa1a2a3a4);
    CHECK_EQ(S->lossy_baud, 115200);
    CHECK(S->lossy_sent >= IRLAP_LOSSY_FRAMES);
    CHECK(irlap_lossy_share(S->lossy_resent, S->lossy_sent));
    CHECK(irlap_lossy_has(&S->l, 0xa1a2a3a4));
    CHECK_EQ(P->lossy_n, 0);
    CHECK(irlap_connected(&S->l));
    transfer_back(20, 256, 30000);
    CHECK_EQ(S->lossy_n, 1);   // once per link
    w.drop_i_every[1] = 0;
    reconnect(57600);
    // Lossy again at 57600: not counted.
    w.drop_i_every[1] = 4;
    transfer_back(40, 256, 30000);
    CHECK_EQ(S->lossy_n, 1);
    w.drop_i_every[1] = 0;
    // The irspeed cap still applies under it.
    S->l.cfg.baud_mask = IRLAP_BAUD_9600 | IRLAP_BAUD_19200 | IRLAP_BAUD_38400;
    reconnect(38400);
    CHECK_EQ(w.mismatched, 0);
}

// Clean to begin with, lossy later in the link: still caught.
static void test_lossy_later(void)
{
    setup(IRLAP_BAUD_SIR_ALL, 0);
    discover_and_connect(115200);
    transfer_back(30, 256, 30000);
    CHECK_EQ(S->lossy_n, 0);
    w.drop_i_every[1] = 2;
    transfer_back(30, 256, 30000);
    CHECK_EQ(S->lossy_n, 1);
    w.drop_i_every[1] = 0;
    reconnect(57600);
}

// Pollen as primary (P) losing frames: the secondary goes on P's list and
// P's next SNRM to it offers 57600 at most.
static void test_lossy_primary(void)
{
    setup(IRLAP_BAUD_SIR_ALL, 0);
    discover_and_connect(115200);
    w.drop_i_every[0] = 3;
    transfer(40, 256, 30000);
    CHECK_EQ(P->lossy_n, 1);
    CHECK_EQ(P->lossy_peer, 0xb1b2b3b4);
    CHECK_EQ(S->lossy_n, 0);
    w.drop_i_every[0] = 0;
    reconnect(57600);
    CHECK(irlap_lossy_has(&P->l, 0xb1b2b3b4));
}

// The speeds allowed change between the SNRM and the UA: both ends still
// take the speed that was offered.
static void test_speed_change_in_setup(void)
{
    setup(IRLAP_BAUD_SIR_ALL, 0);
    CHECK(irlap_connect_request(&P->l, 0xb1b2b3b4));
    P->l.cfg.baud_mask = IRLAP_BAUD_9600 | IRLAP_BAUD_19200;
    RUN_UNTIL(P->connects && S->connects, 2000);
    CHECK_EQ(P->conn_baud, 115200);
    CHECK_EQ(S->conn_baud, 115200);
}

// Eight addresses at most, the oldest replaced; one already there stays put.
static void test_lossy_list(void)
{
    setup(IRLAP_BAUD_SIR_ALL, 0);
    CHECK(!irlap_lossy_has(&S->l, 0));
    for (uint32_t a = 1; a <= IRLAP_LOSSY_N; a++) {
        irlap_lossy_add(&S->l, a);
    }
    irlap_lossy_add(&S->l, 3);
    CHECK_EQ(S->lossy_n, IRLAP_LOSSY_N);
    CHECK_EQ(S->lossy_baud, 0);
    irlap_lossy_add(&S->l, 100);
    CHECK_EQ(S->lossy_n, IRLAP_LOSSY_N + 1);
    CHECK(!irlap_lossy_has(&S->l, 1));
    for (uint32_t a = 2; a <= IRLAP_LOSSY_N; a++) {
        CHECK(irlap_lossy_has(&S->l, a));
    }
    CHECK(irlap_lossy_has(&S->l, 100));
    irlap_lossy_add(&S->l, 101);
    CHECK(!irlap_lossy_has(&S->l, 2));
    irlap_lossy_add(&S->l, 0);   // not an address
    CHECK_EQ(S->lossy_n, IRLAP_LOSSY_N + 2);
    // The threshold: over 15%.
    CHECK(!irlap_lossy_share(3, 20));
    CHECK(irlap_lossy_share(4, 20));
    CHECK(!irlap_lossy_share(0, 0));
}

// Disconnects, waits gap ms, gives the primary a new address and nickname,
// then it discovers and connects again, at want_baud.
static void redial(uint32_t gap, uint32_t addr, const char *nick, uint32_t want_baud)
{
    irlap_disconnect_request(&P->l);
    RUN_UNTIL(P->discs && S->discs, 3000);
    CHECK(!irlap_connected(&P->l) && !irlap_connected(&S->l));
    w.t += gap;
    P->connects = S->connects = P->discs = S->discs = 0;
    P->confirms = 0;
    P->l.addr = addr;
    strcpy(P->l.nickname, nick);
    irlap_discovery_request(&P->l);
    RUN_UNTIL(P->confirms > 0, 3000);
    run(50);
    CHECK(irlap_connect_request(&P->l, 0xb1b2b3b4));
    RUN_UNTIL(P->connects && S->connects, 2000);
    CHECK_EQ(P->conn_baud, want_baud);
    CHECK_EQ(S->conn_baud, want_baud);
}

// The same connection but the other end answers: the secondary gets a new
// address and nickname, and the primary discovers it before connecting.
static void redial_to(uint32_t addr, const char *nick, uint32_t want_baud)
{
    irlap_disconnect_request(&P->l);
    RUN_UNTIL(P->discs && S->discs, 3000);
    P->connects = S->connects = P->discs = S->discs = 0;
    P->confirms = 0;
    S->l.addr = addr;
    strcpy(S->l.nickname, nick);
    irlap_discovery_request(&P->l);
    RUN_UNTIL(P->confirms > 0, 3000);
    run(50);
    CHECK_EQ(P->ndevs, 1);
    CHECK(irlap_connect_request(&P->l, addr));
    RUN_UNTIL(P->connects && S->connects, 2000);
    CHECK_EQ(P->conn_baud, want_baud);
    CHECK_EQ(S->conn_baud, want_baud);
}

// A PDA that takes a new address between connections, as a CLIE TG50 does.
// Pollen as secondary matches it by the nickname and hints of its discovery.
// Entries last 30 minutes from being added or last matched.
static void test_lossy_by_name_secondary(void)
{
    setup(IRLAP_BAUD_SIR_ALL, 0);
    discover_and_connect(115200);
    w.drop_i_every[1] = 4;
    transfer_back(40, 256, 30000);
    CHECK_EQ(S->lossy_n, 1);
    w.drop_i_every[1] = 0;
    CHECK(strcmp(S->l.lossy[0].dev.nickname, "Primary") == 0);
    CHECK_EQ(S->l.lossy[0].dev.hint_len, 1);

    // A new address, the same nickname and hints: capped, and the new
    // address gets its own entry.
    redial(20u * 60 * 1000, 0x0a0b0c01, "Primary", 57600);
    CHECK_EQ(S->name_matches, 1);
    CHECK_EQ(S->name_peer, 0x0a0b0c01);
    CHECK(irlap_lossy_has(&S->l, 0x0a0b0c01));
    CHECK(irlap_lossy_has(&S->l, 0xa1a2a3a4));
    CHECK_EQ(S->l.lossy[1].dev.addr, 0x0a0b0c01);
    CHECK(strcmp(S->l.lossy[1].dev.nickname, "Primary") == 0);
    CHECK_EQ(S->lossy_n, 1);
    // The same address again: matched by address, no name match.
    redial(0, 0x0a0b0c01, "Primary", 57600);
    CHECK_EQ(S->name_matches, 1);

    // A match refreshes the time: 25 minutes on, still within 30 of it.
    redial(25u * 60 * 1000, 0x0a0b0c02, "Primary", 57600);
    CHECK_EQ(S->name_matches, 2);

    // Another nickname, or other hints: not matched.
    redial(0, 0x0a0b0c03, "Other", 115200);
    P->l.cfg.hints[0] = 0x82;
    redial(0, 0x0a0b0c04, "Primary", 115200);
    P->l.cfg.hints[0] = 0x84;
    CHECK_EQ(S->name_matches, 2);
    CHECK_EQ(S->lossy_n, 1);

    // 30 minutes with no match: every entry has expired, by name or address.
    redial(IRLAP_LOSSY_MS + 1, 0x0a0b0c05, "Primary", 115200);
    CHECK_EQ(S->name_matches, 2);
    CHECK(!irlap_lossy_has(&S->l, 0x0a0b0c02));
    redial(0, 0x0a0b0c02, "Primary", 115200);

    // An SNRM with no discovery before it: the address only.
    setup(IRLAP_BAUD_SIR_ALL, 0);
    discover_and_connect(115200);
    w.drop_i_every[1] = 4;
    transfer_back(40, 256, 30000);
    w.drop_i_every[1] = 0;
    irlap_disconnect_request(&P->l);
    RUN_UNTIL(P->discs && S->discs, 3000);
    P->connects = S->connects = 0;
    P->l.addr = 0x0a0b0c06;
    CHECK(irlap_connect_request(&P->l, 0xb1b2b3b4));
    RUN_UNTIL(P->connects && S->connects, 2000);
    CHECK_EQ(S->conn_baud, 115200);
    CHECK_EQ(S->name_matches, 0);
    CHECK_EQ(w.mismatched, 0);
}

// An address match expires 30 minutes after the last connection. A lossy
// link after that adds the entry again.
static void test_lossy_expiry(void)
{
    setup(IRLAP_BAUD_SIR_ALL, 0);
    discover_and_connect(115200);
    w.drop_i_every[1] = 4;
    transfer_back(40, 256, 30000);
    w.drop_i_every[1] = 0;
    redial(25u * 60 * 1000, 0xa1a2a3a4, "Primary", 57600);
    redial(25u * 60 * 1000, 0xa1a2a3a4, "Primary", 57600);
    redial(IRLAP_LOSSY_MS + 1, 0xa1a2a3a4, "Primary", 115200);
    CHECK(!irlap_lossy_has(&S->l, 0xa1a2a3a4));
    CHECK_EQ(S->name_matches, 0);
    w.drop_i_every[1] = 4;
    transfer_back(40, 256, 30000);
    w.drop_i_every[1] = 0;
    CHECK_EQ(S->lossy_n, 2);
    CHECK(irlap_lossy_has(&S->l, 0xa1a2a3a4));
    redial(0, 0xa1a2a3a4, "Primary", 57600);
}

// Another PDA of the same name and hints is capped too, but only for 30
// minutes from its own last connection, while the first stays listed.
static void test_lossy_second_device(void)
{
    setup(IRLAP_BAUD_SIR_ALL, 0);
    discover_and_connect(115200);
    w.drop_i_every[1] = 4;
    transfer_back(40, 256, 30000);
    w.drop_i_every[1] = 0;
    redial(60000, 0x0d000001, "Primary", 57600);     // the second
    redial(20u * 60 * 1000, 0xa1a2a3a4, "Primary", 57600);
    redial(20u * 60 * 1000, 0xa1a2a3a4, "Primary", 57600);
    CHECK(!irlap_lossy_has(&S->l, 0x0d000001));
    CHECK(irlap_lossy_has(&S->l, 0xa1a2a3a4));
    // With the first gone quiet too, nothing is left to match by name.
    redial(IRLAP_LOSSY_MS + 1, 0x0d000001, "Primary", 115200);
    CHECK_EQ(S->name_matches, 1);
}

// A lost UA: the SNRM sent again finds the entry the first one added.
static void test_lossy_name_once(void)
{
    setup(IRLAP_BAUD_SIR_ALL, 0);
    discover_and_connect(115200);
    w.drop_i_every[1] = 4;
    transfer_back(40, 256, 30000);
    w.drop_i_every[1] = 0;
    irlap_disconnect_request(&P->l);
    RUN_UNTIL(P->discs && S->discs, 3000);
    P->connects = S->connects = P->discs = S->discs = 0;
    P->confirms = 0;
    P->l.addr = 0x0a0b0c01;
    irlap_discovery_request(&P->l);
    RUN_UNTIL(P->confirms > 0, 3000);
    run(50);
    w.drop_next_ua[1] = true;
    CHECK(irlap_connect_request(&P->l, 0xb1b2b3b4));
    RUN_UNTIL(P->connects && S->connects == 2, 5000);
    CHECK_EQ(S->conn_baud, 57600);
    CHECK_EQ(S->name_matches, 1);
}

// Pollen as primary: a secondary with a new address and the same nickname
// and hints in our discovery is capped too.
static void test_lossy_by_name_primary(void)
{
    setup(IRLAP_BAUD_SIR_ALL, 0);
    discover_and_connect(115200);
    w.drop_i_every[0] = 3;
    transfer(40, 256, 30000);
    CHECK_EQ(P->lossy_n, 1);
    w.drop_i_every[0] = 0;
    redial_to(0xc1c2c3c4, "Pollen", 57600);
    CHECK_EQ(P->name_matches, 1);
    CHECK(irlap_lossy_has(&P->l, 0xc1c2c3c4));
    redial_to(0xc1c2c3c5, "Pollen2", 115200);
    CHECK_EQ(P->name_matches, 1);
}

// An SNRM reset while a secondary's quick close waits: it stays quick.
static void test_reset_in_quick_close(void)
{
    setup(0, 0);
    discover_and_connect(9600);
    run(50);
    w.cut = true;
    irlap_disconnect_now(&S->l);
    run(50);
    uint8_t f[2] = {(uint8_t)(S->l.caddr << 1 | 1), 0x83 | PF_BIT};
    static uint8_t enc[SIR_ENCODED_MAX(2, 10)];
    size_t n = sir_encode(enc, sizeof(enc), 1, f, 2, NULL, 0);
    irlap_rx(&S->l, enc, n);
    CHECK_EQ(S->resets, 1);
    RUN_UNTIL(S->discs, IRLAP_QUICK_DISC_TRIES * IRLAP_QUICK_DISC_MS + 5);
    CHECK_EQ(S->discs, 1);
    CHECK_EQ(S->reason, IRLAP_REASON_USER);
}

// irlap_disconnect_now as a secondary: RD at the next poll, then the
// primary's DISC. A primary that never answers is dropped after the quick
// DISC time.
static void test_secondary_disconnect_now(void)
{
    setup(IRLAP_BAUD_SIR_ALL, 0);
    discover_and_connect(115200);
    irlap_disconnect_now(&S->l);
    uint32_t took = RUN_UNTIL(P->discs && S->discs, 3000);
    CHECK_EQ(S->discs, 1);
    CHECK_EQ(S->reason, IRLAP_REASON_USER);
    CHECK_EQ(P->discs, 1);
    CHECK(took < 100);

    setup(IRLAP_BAUD_SIR_ALL, 0);
    discover_and_connect(115200);
    w.cut = true;
    irlap_disconnect_now(&S->l);
    took = RUN_UNTIL(S->discs, 5000);
    CHECK_EQ(S->discs, 1);
    CHECK_EQ(S->reason, IRLAP_REASON_USER);
    CHECK(took >= IRLAP_QUICK_DISC_TRIES * IRLAP_QUICK_DISC_MS - 1);
    CHECK(took <= IRLAP_QUICK_DISC_TRIES * IRLAP_QUICK_DISC_MS + 5);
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
    test_early_repoll();
    test_slow_peer();
    test_late_reply();
    test_repoll_collision();
    test_repoll_echo();
    test_lossy_secondary();
    test_lossy_later();
    test_lossy_primary();
    test_lossy_list();
    test_lossy_by_name_secondary();
    test_lossy_by_name_primary();
    test_lossy_expiry();
    test_lossy_second_device();
    test_lossy_name_once();
    test_secondary_disconnect_now();
    test_reset_in_quick_close();
    test_speed_change_in_setup();
}
