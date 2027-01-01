// SPDX-License-Identifier: GPL-3.0-or-later
// IR host sync mode end to end: a raw primary plays the PDA on a fake wire,
// Pollen runs IrLAP, IrLMP, IrCOMM and dialup with a sync claim, the irda
// task's glue moves bytes through the two rings and an event list as
// hostlink.c does, and an irh_session talks to the host. Routing by first
// bytes, the order of the first DATA, credit both ways, LINK_UP and
// LINK_DOWN, LINE, release mid-link, and the sync fixtures replayed.
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "check.h"
#include "irlap.h"
#include "irlmp.h"
#include "ias.h"
#include "dialup.h"
#include "irhost.h"
#include "bytering.h"

#define NPKT 16
#define MAX_PDUS 512
#define COOKED 0x03
#define PDA    0x12
#define SEC 1000000ull
// Smaller than the firmware's, so filling it takes fewer PDUs.
#define UP_SIZE 8192
#define UP_FULL 4096
#define NEV 32

typedef struct packet {
    bool used;
    int to;
    uint32_t at;
    size_t n;
    uint8_t b[SIR_ENCODED_MAX(2 + IRLAP_MAX_DATA, 160)];
} packet;

typedef struct node {
    int id;
    irlap l;
    irlmp m;
    uint32_t baud;
    bool link_up;
    int pdus;
    size_t pdu_len[MAX_PDUS];
    uint8_t pdu[MAX_PDUS][128];
} node;

static struct {
    uint32_t t;
    node n[2];
    packet q[NPKT];
    uint32_t wire_free;
    bool cut;              // the wire drops everything
    ias_server ias;
    dialup d;
    irlap_device seen;     // the last device that discovered Pollen
    // The irda task's side of hostlink.
    bytering up, down;
    uint32_t down_skip;    // as hostlink.c: a new sync claim's start in down
    uint8_t up_buf[UP_SIZE], down_buf[IRH_SYNC_WINDOW];
    irh_sync_event ev[NEV];
    int ev_head, ev_tail;
    bool line_due;
    uint8_t line;
    uint32_t line_rate;
    int starts, stops, last_stop, kind;
    uint32_t up_lost;
    bool lap_drop;          // dialup_set_sync closed a connection
    // Dial-up stand-ins.
    int ppp_starts;
    // The host.
    irh_owner owner;
    irh_session s;
    uint8_t buf[IRH_MAX_PAYLOAD], out[IRH_HDR + IRH_MAX_PAYLOAD];
    uint8_t h[65536];
    size_t hn;
    // The PDA's view.
    int seen_pdus;
    uint8_t text[16384];
    size_t text_len;
    int dce_count;
    uint8_t dce;
    uint32_t rate_got;
    int disc_got;
} w;

static node *P = &w.n[0];
static node *S = &w.n[1];

// --- Wire ---

static void w_send(void *u, const uint8_t *b, size_t n)
{
    node *e = u;
    if (w.cut) {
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
            p->n = n;
            memcpy(p->b, b, n);
            return;
        }
    }
    CHECK(!"packet queue full");
}

static uint32_t w_now(void *u) { (void)u; return w.t; }
static void w_baud(void *u, uint32_t b) { ((node *)u)->baud = b; }

static void w_discovery(void *u, const irlap_device *dev)
{
    if (u == S) {
        w.seen = *dev;
    }
}

static void w_conn_conf(void *u, uint32_t peer, uint32_t baud)
{
    (void)peer; (void)baud;
    node *e = u;
    e->link_up = true;
    if (e == S) {
        irlmp_link_up(&e->m);
    }
}

static void w_data(void *u, const uint8_t *d, size_t n)
{
    node *e = u;
    if (e == S) {
        irlmp_lap_data(&e->m, d, n);
        return;
    }
    if (e->pdus < MAX_PDUS) {
        size_t k = n < sizeof(e->pdu[0]) ? n : sizeof(e->pdu[0]);
        memcpy(e->pdu[e->pdus], d, k);
        e->pdu_len[e->pdus++] = k;
    }
}

static void w_disc(void *u, irlap_reason r)
{
    node *e = u;
    e->link_up = false;
    if (e == S) {
        // As main.c's on_disconnect.
        dialup_lap_down(&w.d, r == IRLAP_REASON_REMOTE);
        irlmp_link_down(&e->m);
    }
}

static const irlap_ops ops = {
    .send = w_send, .now_ms = w_now, .set_baud = w_baud, .discovery_indication = w_discovery,
    .connect_confirm = w_conn_conf, .data_indication = w_data, .disconnect_indication = w_disc,
};

// --- The irda task's glue, as main.c and hostlink.c ---

static void post(irh_sync_event *e)
{
    e->pos = w.up.head;
    CHECK(w.ev_tail - w.ev_head < NEV);
    w.ev[w.ev_tail++ % NEV] = *e;
}

static uint32_t d_now(void *u) { (void)u; return w.t; }
static void d_ppp_start(void *u) { (void)u; w.ppp_starts++; }
static void d_ppp_rx(void *u, const uint8_t *d, size_t n) { (void)u; (void)d; (void)n; }

static void d_sync_start(void *u, dialup_sync kind)
{
    (void)u;
    w.starts++;
    w.kind = kind;
    irh_sync_event e = {.type = IRH_EV_LINK_UP,
                        .code = kind == DIALUP_SYNC_PALM ? IRH_KIND_PALM : IRH_KIND_CE,
                        .addr = S->l.peer};
    if (w.seen.addr == S->l.peer) {
        e.hint_len = w.seen.hint_len;
        memcpy(e.hints, w.seen.hints, w.seen.hint_len);
        snprintf(e.name, sizeof(e.name), "%s", w.seen.nickname);
    }
    post(&e);
}

static void d_sync_rx(void *u, const uint8_t *d, size_t n)
{
    (void)u;
    if (!bytering_put(&w.up, d, n)) {
        w.up_lost += (uint32_t)n;
    }
}

static void d_sync_stop(void *u, int reason)
{
    (void)u;
    w.stops++;
    w.last_stop = reason;
    irh_sync_event e = {.type = IRH_EV_LINK_DOWN, .code = (uint8_t)reason};
    post(&e);
}

static bool d_sync_full(void *u)
{
    (void)u;
    return bytering_room(&w.up) < UP_FULL;
}

static void d_sync_lines(void *u, bool dtr, bool rts, uint32_t rate)
{
    (void)u;
    irh_sync_event e = {.type = IRH_EV_LINE, .code = irh_line_from_pda(dtr, rts), .rate = rate};
    post(&e);
}

static const dialup_ops d_ops = {
    .now_ms = d_now, .ppp_start = d_ppp_start, .ppp_rx = d_ppp_rx,
    .sync_start = d_sync_start, .sync_rx = d_sync_rx, .sync_stop = d_sync_stop,
    .sync_full = d_sync_full, .sync_lines = d_sync_lines,
};

// One turn of the irda task's sync work.
static void irda_turn(void)
{
    dialup_sync claim = DIALUP_SYNC_NONE;
    if (w.owner.holder && w.owner.mode == IRH_MODE_PALM) {
        claim = DIALUP_SYNC_PALM;
    } else if (w.owner.holder && w.owner.mode == IRH_MODE_CE) {
        claim = DIALUP_SYNC_CE;
    }
    if (dialup_set_sync(&w.d, claim, w.owner.gen)) {
        w.lap_drop = true;
    }
    if (w.line_due) {
        w.line_due = false;
        dialup_sync_lines(&w.d, w.line & IRH_LINE_DTR, w.line & IRH_LINE_RTS, w.line_rate);
    }
    const uint8_t *p;
    size_t k;
    bytering_skip_to(&w.down, w.down_skip);
    while ((k = bytering_peek(&w.down, &p)) != 0) {
        if (dialup_syncing(&w.d)) {
            k = dialup_send(&w.d, p, k);
            if (!k) {
                break;
            }
        }
        bytering_consume(&w.down, k);
    }
}

// --- The host side: the session's sync io and the irhost task's turn ---

static void h_write(void *ctx, const uint8_t *d, size_t n)
{
    (void)ctx;
    if (w.hn + n <= sizeof(w.h)) {
        memcpy(w.h + w.hn, d, n);
    }
    w.hn += n;
}

static bool h_busy(void *ctx)
{
    (void)ctx;
    return false;
}

static void s_data(void *ctx, const uint8_t *d, size_t n)
{
    (void)ctx;
    CHECK(bytering_put(&w.down, d, n));
}

static size_t s_room(void *ctx)
{
    (void)ctx;
    return bytering_room(&w.down);
}

static void s_new_claim(void *ctx)
{
    (void)ctx;
    w.down_skip = w.down.head;
}

static void s_line(void *ctx, uint8_t lines, uint32_t rate)
{
    (void)ctx;
    w.line_due = true;
    w.line = lines;
    w.line_rate = rate;
}

static void host_turn(void)
{
    uint32_t limit = w.up.head;
    while (w.ev_head != w.ev_tail) {
        if (!irh_sync_deliver(&w.s, &w.up, &w.ev[w.ev_head % NEV])) {
            break;
        }
        w.ev_head++;
    }
    if (w.ev_head == w.ev_tail) {
        irh_sync_flush(&w.s, &w.up, limit);
    }
    irh_sync_tick(&w.s);
}

// --- World ---

static void collect(void);

static void run(uint32_t ms)
{
    for (uint32_t k = 0; k < ms; k++) {
        w.t++;
        for (int i = 0; i < NPKT; i++) {
            packet *p = &w.q[i];
            if (p->used && (int32_t)(w.t - p->at) >= 0) {
                p->used = false;
                irlap_rx(&w.n[p->to].l, p->b, p->n);
            }
        }
        irlap_poll(&P->l);
        irlap_poll(&S->l);
        irda_turn();
        irlmp_poll(&S->m);
        dialup_poll(&w.d);
        host_turn();
        irh_tick(&w.s, (uint64_t)w.t * 1000);
    }
    collect();
}

static void setup(void)
{
    memset(&w, 0, sizeof(w));
    w.t = 100;
    irlap_config pc = {
        .addr = 0xa1a2a3a4, .hints = {0x82, 0x20}, .hint_len = 2, .nickname = "TX",
        .baud_mask = IRLAP_BAUD_SIR_ALL, .min_turn_us = 1000, .idle_poll_ms = 10,
        .data_size = 64,
    };
    irlap_config sc = {
        .addr = 0xb1b2b3b4, .hints = {0x84, 0x24}, .hint_len = 2, .nickname = "Pollen",
        .baud_mask = IRLAP_BAUD_SIR_ALL, .min_turn_us = 500, .data_size = 64,
    };
    for (int i = 0; i < 2; i++) {
        w.n[i].id = i;
        irlmp_init(&w.n[i].m, &w.n[i].l);
    }
    irlap_init(&P->l, &pc, &ops, P);
    irlap_init(&S->l, &sc, &ops, S);
    CHECK(ias_server_init(&w.ias, &S->m));
    CHECK(dialup_init(&w.d, &S->m, &w.ias, COOKED, 0x04, &d_ops, NULL));
    bytering_init(&w.up, w.up_buf, sizeof(w.up_buf));
    bytering_init(&w.down, w.down_buf, sizeof(w.down_buf));
    static const irh_caps caps = {IRH_BAUDS_SIR, RAW_TX_QUEUE, RAW_ECHO_GUARD_US, IRH_MODES_RAW | IRH_MODES_SYNC, "fa94d38"};
    irh_io io = {h_write, h_busy, NULL};
    irh_session_init(&w.s, IRH_HOLDER_USB, &w.owner, &caps, &io, w.buf);
    irh_sync_io sio = {s_data, s_room, s_line, NULL, s_new_claim};
    irh_session_sync(&w.s, &sio, w.out);
    irh_open(&w.s, (uint64_t)w.t * 1000);
}

// What Pollen sent the PDA on IrCOMM: serial bytes, DCE lines, data rate,
// and IrLMP disconnects.
static void collect(void)
{
    for (; w.seen_pdus < P->pdus; w.seen_pdus++) {
        const uint8_t *p = P->pdu[w.seen_pdus];
        size_t n = P->pdu_len[w.seen_pdus];
        if (n >= 3 && p[0] == (0x80 | PDA) && p[1] == COOKED && p[2] == 0x02) {
            w.disc_got++;
            continue;
        }
        if (n < 4 || p[0] != PDA || p[1] != COOKED) {
            continue;
        }
        size_t clen = p[3];
        for (size_t i = 4; i + 2 <= 4 + clen && i + 2 <= n; i += 2 + p[i + 1]) {
            if (p[i] == 0x21 && p[i + 1] == 1) {
                w.dce = p[i + 2];
                w.dce_count++;
            } else if (p[i] == 0x10 && p[i + 1] == 4) {
                w.rate_got = (uint32_t)p[i + 2] << 24 | (uint32_t)p[i + 3] << 16
                             | (uint32_t)p[i + 4] << 8 | p[i + 5];
            }
        }
        for (size_t i = 4 + clen; i < n && w.text_len < sizeof(w.text); i++) {
            w.text[w.text_len++] = p[i];
        }
    }
}

static void host(const uint8_t *d, size_t n)
{
    irh_feed(&w.s, d, n, (uint64_t)w.t * 1000);
    run(20);
}

#define HOST(...) do { \
    static const uint8_t d_[] = {__VA_ARGS__}; \
    host(d_, sizeof(d_)); \
} while (0)

static void hello_claim(uint8_t mode)
{
    HOST(0xB7, 0x01, 0x02, 0x00, 0x01, 0x00);
    uint8_t claim[6] = {0xB7, 0x02, 0x02, 0x00, mode, 0x00};
    host(claim, sizeof(claim));
    CHECK_EQ(w.owner.mode, mode);
    w.hn = 0;
}

static void connect_link(void)
{
    irlap_discovery_request(&P->l);
    for (int i = 0; i < 3000 && !(P->l.ndevs > 0 && P->l.state == IRLAP_NDM); i++) {
        run(1);
    }
    CHECK(irlap_connect_request(&P->l, 0xb1b2b3b4));
    for (int i = 0; i < 2000 && !(P->link_up && S->link_up); i++) {
        run(1);
    }
    CHECK(P->link_up && S->link_up);
    run(50);
}

static void pda_pdu(const uint8_t *pdu, size_t n)
{
    CHECK(irlap_data_request(&P->l, pdu, n));
    run(40);
}

static void pda_sdu(const uint8_t *params, size_t pn, const uint8_t *data, size_t dn)
{
    uint8_t pdu[64];
    pdu[0] = COOKED;
    pdu[1] = PDA;
    pdu[2] = 0x01;
    pdu[3] = (uint8_t)pn;
    memcpy(pdu + 4, params, pn);
    memcpy(pdu + 4 + pn, data, dn);
    pda_pdu(pdu, 4 + pn + dn);
}

static void pda_send(const void *data, size_t n)
{
    pda_sdu(NULL, 0, data, n);
}

static void pda_str(const char *s)
{
    pda_send(s, strlen(s));
}

static void open_ircomm(void)
{
    static const uint8_t conn[] = {0x80 | COOKED, PDA, 0x01, 0x00, 0x7f, 0x03, 0x00, 0x01, 0x04};
    int before = w.dce_count;
    CHECK(irlap_data_request(&P->l, conn, sizeof(conn)));
    for (int i = 0; i < 500 && w.dce_count == before; i++) {
        run(1);
    }
    CHECK_EQ(w.d.comm.mode, IRCOMM_COOKED);
    static const uint8_t dte[] = {0x20, 0x01, 0x0f};
    pda_sdu(dte, sizeof(dte), NULL, 0);
}

static void pda_close(void)
{
    static const uint8_t disc[] = {0x80 | COOKED, PDA, 0x02, 0x01};
    pda_pdu(disc, sizeof(disc));
}

static void start(uint8_t mode)
{
    setup();
    if (mode) {
        hello_claim(mode);
    }
    connect_link();
    open_ircomm();
    w.text_len = 0;
}

// The PDA's bytes since the last call, then forgets them.
static size_t pda_got(uint8_t *out, size_t cap)
{
    size_t n = w.text_len < cap ? w.text_len : cap;
    memcpy(out, w.text, n);
    w.text_len = 0;
    return n;
}

static bool pda_got_is(const void *want, size_t n)
{
    uint8_t b[16384];
    size_t k = pda_got(b, sizeof(b));
    return k == n && memcmp(b, want, n) == 0;
}

// --- Reading the host's messages ---

typedef struct {
    uint8_t type;
    uint16_t len;
    const uint8_t *p;
} msg;

// The messages in w.h; returns how many, and fails on a broken stream.
static int messages(msg *m, int max)
{
    int k = 0;
    size_t i = 0;
    while (i + 4 <= w.hn && k < max) {
        CHECK_EQ(w.h[i], IRH_MAGIC);
        uint16_t len = (uint16_t)(w.h[i + 2] | w.h[i + 3] << 8);
        m[k].type = w.h[i + 1];
        m[k].len = len;
        m[k].p = w.h + i + 4;
        k++;
        i += 4 + len;
    }
    CHECK_EQ(i, w.hn);
    return k;
}

// The DATA bytes Pollen sent the host, in order, and the number of other
// messages of type t seen.
static size_t host_data(uint8_t *out, size_t cap)
{
    msg m[512];
    int k = messages(m, 512);
    size_t n = 0;
    for (int i = 0; i < k; i++) {
        if (m[i].type == IRH_DATA_P && n + m[i].len <= cap) {
            memcpy(out + n, m[i].p, m[i].len);
            n += m[i].len;
        }
    }
    return n;
}

static int count_type(uint8_t t)
{
    msg m[512];
    int k = messages(m, 512);
    int c = 0;
    for (int i = 0; i < k; i++) {
        c += m[i].type == t;
    }
    return c;
}

static uint32_t sum_credit(void)
{
    msg m[512];
    int k = messages(m, 512);
    uint32_t c = 0;
    for (int i = 0; i < k; i++) {
        if (m[i].type == IRH_CREDIT_P) {
            c += (uint32_t)(m[i].p[0] | m[i].p[1] << 8 | m[i].p[2] << 16 | (uint32_t)m[i].p[3] << 24);
        }
    }
    return c;
}

static void host_data_msg(const uint8_t *d, size_t n)
{
    static uint8_t m[IRH_HDR + IRH_MAX_PAYLOAD];
    host(m, irh_build(m, sizeof(m), IRH_DATA_H, d, n));
}

static void host_credit(uint32_t n)
{
    uint8_t m[8], pl[4] = {(uint8_t)n, (uint8_t)(n >> 8), (uint8_t)(n >> 16), (uint8_t)(n >> 24)};
    host(m, irh_build(m, sizeof(m), IRH_CREDIT_H, pl, 4));
}

// --- Tests ---

static const uint8_t slp_start[] = {0xBE, 0xEF, 0xED, 0x03, 0x03, 0x02, 0x00, 0x0E, 0xFF, 0xAF};

// Every row of the doc's table, with no claim and with each claim.
static void test_table(void)
{
    static const char *const starts[] = {"\xbe\xef\xed\x03", "CLIENT", "AT\r", "\x7e\xff\x03",
                                         "hello\r"};
    static const uint8_t modes[] = {0, IRH_MODE_PALM, IRH_MODE_CE};
    // What Pollen's modem says to each with no claim, to compare with.
    static uint8_t none[5][256];
    static size_t none_n[5];
    for (int m = 0; m < 3; m++) {
        for (int r = 0; r < 5; r++) {
            start(modes[m]);
            pda_str(starts[r]);
            run(400);
            uint8_t got[256];
            size_t n = pda_got(got, sizeof(got));
            bool host_has = (m == 1 && r == 0) || (m == 2 && r == 1);
            CHECK_EQ(w.starts, host_has ? 1 : 0);
            CHECK_EQ(dialup_syncing(&w.d), host_has);
            CHECK_EQ(count_type(IRH_LINK_UP), host_has ? 1 : 0);
            if (m == 0) {
                memcpy(none[r], got, n);
                none_n[r] = n;
            } else if (host_has) {
                // Nothing answered: CLIENTSERVER is the host's to send.
                CHECK_EQ(n, 0);
                uint8_t d[64];
                size_t dn = host_data(d, sizeof(d));
                CHECK_EQ(dn, strlen(starts[r]));
                CHECK(memcmp(d, starts[r], dn) == 0);
                CHECK_EQ(w.ppp_starts, 0);
            } else {
                // Exactly as with no claim.
                CHECK_EQ(n, none_n[r]);
                CHECK(n == none_n[r] && memcmp(got, none[r], n) == 0);
            }
            if (r == 1 && !host_has) {
                CHECK_EQ(w.ppp_starts, 1);
            }
            if (r == 3) {
                CHECK_EQ(w.ppp_starts, 1);
            }
        }
    }
    CHECK(none_n[1] == 12 && memcmp(none[1], "CLIENTSERVER", 12) == 0);
    CHECK(none_n[2] == 9 && memcmp(none[2], "AT\r\r\nOK\r\n", 9) == 0);
}

// The first bytes split over SDUs: held until they match, and the first
// DATA is all of them in order.
static void test_split(void)
{
    start(IRH_MODE_PALM);
    pda_send("\xbe", 1);
    CHECK_EQ(w.starts, 0);
    CHECK_EQ(w.hn, 0);
    pda_send("\xef", 1);
    pda_send("\xed\x01\x02", 3);
    pda_send("\x03", 1);
    run(50);
    CHECK_EQ(w.starts, 1);
    msg m[8];
    int k = messages(m, 8);
    CHECK(k >= 3);
    CHECK_EQ(m[0].type, IRH_LINK_UP);
    CHECK_EQ(m[1].type, IRH_LINE_P);
    CHECK_EQ(m[2].type, IRH_DATA_P);
    uint8_t d[16];
    CHECK_EQ(host_data(d, sizeof(d)), 6);
    CHECK(memcmp(d, "\xbe\xef\xed\x01\x02\x03", 6) == 0);
    CHECK_EQ(w.up_lost, 0);

    // CE: CLIENT in two SDUs.
    start(IRH_MODE_CE);
    pda_str("CLI");
    CHECK_EQ(w.starts, 0);
    pda_str("ENT~");
    CHECK_EQ(w.starts, 1);
    CHECK_EQ(w.kind, DIALUP_SYNC_CE);
    CHECK_EQ(host_data(d, sizeof(d)), 7);
    CHECK(memcmp(d, "CLIENT~", 7) == 0);
    CHECK(pda_got_is("", 0));
}

// A part match that stops matching, or goes quiet, is Pollen's with every
// byte replayed into the modem.
static void test_fall_back(void)
{
    static const uint8_t bad[] = {0xBE, 0xEF, 'A', 'T', '\r'};
    uint8_t want[256], got[256];
    start(0);
    pda_send(bad, sizeof(bad));
    run(100);
    size_t wn = pda_got(want, sizeof(want));
    CHECK(wn > 0);
    start(IRH_MODE_PALM);
    pda_send(bad, 2);
    pda_send(bad + 2, 3);
    run(100);
    CHECK_EQ(w.starts, 0);
    size_t gn = pda_got(got, sizeof(got));
    CHECK(gn == wn && memcmp(got, want, wn) == 0);
    CHECK_EQ(w.hn, 0);

    // Quiet after BE EF: given to the modem after DIALUP_ROUTE_MS, and the
    // ED that comes later is the modem's too.
    start(0);
    pda_send("\xbe\xef", 2);
    run(400);
    pda_str("\xed" "AT\r");
    run(100);
    wn = pda_got(want, sizeof(want));
    start(IRH_MODE_PALM);
    pda_send("\xbe\xef", 2);
    CHECK(w.d.fresh);
    run(DIALUP_ROUTE_MS);
    CHECK(!w.d.fresh);
    run(400 - DIALUP_ROUTE_MS);
    pda_str("\xed" "AT\r");
    run(100);
    CHECK_EQ(w.starts, 0);
    gn = pda_got(got, sizeof(got));
    CHECK(gn == wn && memcmp(got, want, wn) == 0);
    CHECK(gn >= 9 && memcmp(got + gn - 9, "AT\r\r\nOK\r\n", 9) == 0);

    // CE: CLI then quiet goes to Pollen, whose own CLIENT check finishes it
    // as direct mode.
    start(IRH_MODE_CE);
    pda_str("CLI");
    run(DIALUP_ROUTE_MS + 50);
    pda_str("ENT");
    run(50);
    CHECK_EQ(w.starts, 0);
    CHECK(w.d.direct);
    CHECK(pda_got_is("CLIENTSERVER", 12));

    // CLIAT: the modem gets all of it.
    start(IRH_MODE_CE);
    pda_str("CLIAT\r");
    CHECK_EQ(w.starts, 0);
    CHECK(pda_got_is("CLIAT\r\r\nOK\r\n", 12));

    // The claim goes while a part match is held: Pollen's at once.
    start(IRH_MODE_PALM);
    pda_send("\xbe", 1);
    HOST(0xB7, 0x03, 0x00, 0x00);
    CHECK(!w.d.fresh);
    pda_send("\xef\xed", 2);
    CHECK_EQ(w.starts, 0);

    // Only a new connection's first bytes count: after AT, an SLP start is
    // the modem's.
    start(IRH_MODE_PALM);
    pda_str("AT\r");
    pda_send(slp_start, sizeof(slp_start));
    CHECK_EQ(w.starts, 0);
}

// PDA to host: the host's credit, and holding the PDA when it has none.
static void test_credit_up(void)
{
    start(IRH_MODE_PALM);
    pda_send(slp_start, sizeof(slp_start));
    CHECK_EQ(w.starts, 1);
    // 4096 implied, less the first 10: send 6000 more in 60-byte SDUs.
    uint8_t chunk[60];
    uint32_t sent = sizeof(slp_start);
    static uint8_t all[16384];
    memcpy(all, slp_start, sizeof(slp_start));
    bool held = false;
    for (int i = 0; i < 100; i++) {
        for (int j = 0; j < 60; j++) {
            chunk[j] = (uint8_t)(sent + j);
        }
        memcpy(all + sent, chunk, 60);
        pda_send(chunk, 60);
        sent += 60;
        held = held || w.d.comm.held;
    }
    uint8_t d[16384];
    size_t dn = host_data(d, sizeof(d));
    CHECK_EQ(dn, 4096);
    CHECK(memcmp(d, all, 4096) == 0);
    CHECK_EQ(w.s.host_credit, 0);
    // 6010 - 4096 waiting, which is under UP_FULL, so not held yet.
    CHECK(!held);
    // More until the ring is past UP_FULL: held, and still nothing lost.
    for (int i = 0; i < 60; i++) {
        for (int j = 0; j < 60; j++) {
            chunk[j] = (uint8_t)(sent + j);
        }
        memcpy(all + sent, chunk, 60);
        pda_send(chunk, 60);
        sent += 60;
    }
    run(100);
    CHECK(w.d.comm.held);
    CHECK(w.d.comm.tp.hold);
    CHECK_EQ(w.up_lost, 0);
    // The host gives credit in two goes: all of it arrives, in order.
    host_credit(1000);
    dn = host_data(d, sizeof(d));
    CHECK_EQ(dn, 5096);
    host_credit(100000);
    run(200);
    dn = host_data(d, sizeof(d));
    CHECK_EQ(dn, sent);
    CHECK(dn == sent && memcmp(d, all, sent) == 0);
    CHECK(!w.d.comm.held);
    CHECK_EQ(w.up_lost, 0);
    CHECK_EQ(w.s.n.data_out, sent);
}

// Host to PDA: Pollen's window of 4096, CREDIT as it drains, past the
// window an ERR 4.
static void test_credit_down(void)
{
    start(IRH_MODE_PALM);
    pda_send(slp_start, sizeof(slp_start));
    w.hn = 0;
    static uint8_t big[IRH_SYNC_WINDOW + 100];
    for (size_t i = 0; i < sizeof(big); i++) {
        big[i] = (uint8_t)(i * 7);
    }
    // The whole window at once, then 100 more straight after: refused.
    static uint8_t m[IRH_HDR + IRH_MAX_PAYLOAD + 200];
    size_t n1 = irh_build(m, sizeof(m), IRH_DATA_H, big, IRH_SYNC_WINDOW);
    size_t n2 = irh_build(m + n1, sizeof(m) - n1, IRH_DATA_H, big, 100);
    irh_feed(&w.s, m, n1 + n2, (uint64_t)w.t * 1000);
    msg ms[8];
    int k = messages(ms, 8);
    CHECK_EQ(k, 1);
    CHECK_EQ(ms[0].type, IRH_ERR);
    CHECK_EQ(ms[0].p[0], IRH_ERR_BUSY);
    CHECK_EQ(ms[0].p[1], IRH_DATA_H);
    w.hn = 0;
    run(3000);
    // All 4096 reached the PDA in order, and CREDIT gave the window back.
    CHECK(pda_got_is(big, IRH_SYNC_WINDOW));
    CHECK_EQ(sum_credit(), IRH_SYNC_WINDOW);
    CHECK(count_type(IRH_CREDIT_P) <= IRH_SYNC_WINDOW / IRH_CREDIT_STEP);
    CHECK_EQ(w.s.window, IRH_SYNC_WINDOW);
    // A small one comes back whole once drained.
    w.hn = 0;
    host_data_msg(big, 10);
    run(200);
    CHECK(pda_got_is(big, 10));
    CHECK_EQ(sum_credit(), 10);
    // DATA with no link up: ERR 3, and the window is kept.
    pda_close();
    w.hn = 0;
    host_data_msg(big, 10);
    msg e[4];
    k = messages(e, 4);
    CHECK_EQ(k, 1);
    CHECK_EQ(e[0].type, IRH_ERR);
    CHECK_EQ(e[0].p[0], IRH_ERR_NOT_CLAIMED);
    CHECK_EQ(w.s.window, IRH_SYNC_WINDOW);
}

// LINK_UP's fields, LINK_DOWN's reasons, and the claim staying.
static void test_links(void)
{
    start(IRH_MODE_PALM);
    pda_send(slp_start, sizeof(slp_start));
    msg m[8];
    int k = messages(m, 8);
    CHECK(k >= 1);
    static const uint8_t up[] = {0x01, 0xA4, 0xA3, 0xA2, 0xA1, 0x02, 0x82, 0x20, 0x02, 'T', 'X'};
    CHECK_EQ(m[0].type, IRH_LINK_UP);
    CHECK(m[0].len == sizeof(up) && memcmp(m[0].p, up, sizeof(up)) == 0);
    // The PDA closes IrCOMM: reason 0.
    w.hn = 0;
    pda_close();
    k = messages(m, 8);
    CHECK_EQ(k, 1);
    CHECK_EQ(m[0].type, IRH_LINK_DOWN);
    CHECK_EQ(m[0].p[0], IRH_DOWN_CLOSED);
    CHECK(irh_claimed(&w.s));
    // The next connection goes to the host again.
    w.hn = 0;
    open_ircomm();
    pda_send(slp_start, sizeof(slp_start));
    CHECK_EQ(w.starts, 2);
    CHECK_EQ(count_type(IRH_LINK_UP), 1);
    CHECK_EQ(w.s.n.links, 2);
    // The PDA ends the link itself: closed, reason 0.
    w.hn = 0;
    irlap_disconnect_request(&P->l);
    run(500);
    CHECK(!S->link_up);
    k = messages(m, 8);
    CHECK_EQ(k, 1);
    CHECK_EQ(m[0].type, IRH_LINK_DOWN);
    CHECK_EQ(m[0].p[0], IRH_DOWN_CLOSED);

    // The link lost (40 s of nothing here): reason 1.
    start(IRH_MODE_CE);
    pda_str("CLIENT");
    w.hn = 0;
    w.cut = true;
    for (int i = 0; i < 45000 && S->link_up; i += 100) {
        if (i % 10000 == 0) {
            HOST(0xB7, 0x04, 0x04, 0x00, 1, 0, 0, 0);
        }
        run(100);
    }
    CHECK(!S->link_up);
    CHECK(irh_claimed(&w.s));
    CHECK_EQ(count_type(IRH_LINK_DOWN), 1);
    k = messages(m, 8);
    CHECK(k >= 1);
    CHECK_EQ(m[k - 1].type, IRH_LINK_DOWN);
    CHECK_EQ(m[k - 1].p[0], IRH_DOWN_LOST);
    CHECK_EQ(w.last_stop, DIALUP_SYNC_LOST);
}

// RELEASE, a timeout and the port closing mid-link: the link ends cleanly
// on both sides, LINK_DOWN 2 once.
static void test_release(void)
{
    start(IRH_MODE_PALM);
    pda_send(slp_start, sizeof(slp_start));
    w.hn = 0;
    HOST(0xB7, 0x03, 0x00, 0x00);
    static const uint8_t want[] = {0xB7, 0xA3, 0x01, 0x00, 0x02, 0xB7, 0x84, 0x01, 0x00, 0x00};
    CHECK(w.hn == sizeof(want) && memcmp(w.h, want, sizeof(want)) == 0);
    CHECK(!dialup_syncing(&w.d));
    CHECK_EQ(w.last_stop, DIALUP_SYNC_RELEASED);
    CHECK_EQ(w.disc_got, 1);
    CHECK(w.lap_drop);
    CHECK_EQ(w.d.comm.mode, IRCOMM_CLOSED);
    // Bytes still coming from the PDA aren't the host's.
    pda_send(slp_start, sizeof(slp_start));
    CHECK_EQ(w.hn, sizeof(want));
    CHECK_EQ(w.up.head, w.up.tail);

    // The port closes: nothing is sent, the link ends.
    start(IRH_MODE_CE);
    pda_str("CLIENT");
    w.hn = 0;
    irh_close(&w.s);
    run(20);
    CHECK_EQ(w.hn, 0);
    CHECK(!dialup_syncing(&w.d));
    CHECK_EQ(w.last_stop, DIALUP_SYNC_RELEASED);

    // Silence for 30 s: LINK_DOWN 2 then RELEASED 2. The PDA's bytes keep
    // nothing alive.
    start(IRH_MODE_PALM);
    pda_send(slp_start, sizeof(slp_start));
    w.hn = 0;
    for (int i = 0; i < 31; i++) {
        pda_send("x", 1);
        run(960);
    }
    msg m[64];
    int k = messages(m, 64);
    CHECK(k >= 2);
    CHECK_EQ(m[k - 2].type, IRH_LINK_DOWN);
    CHECK_EQ(m[k - 2].p[0], IRH_DOWN_RELEASED);
    CHECK_EQ(m[k - 1].type, IRH_RELEASED);
    CHECK_EQ(m[k - 1].p[0], IRH_REL_TIMEOUT);
    CHECK(!dialup_syncing(&w.d));
}

// RELEASE and CLAIM of the same mode before the irda task looks, and a new
// session claiming as the old one's port closes: the old link ends
// (LINK_DOWN 2 to the old claim, IrCOMM closed) and the new claim starts
// clean. A new IrCOMM, even at the modem's AT stage, keeps the link in use.
static void test_reclaim(void)
{
    start(IRH_MODE_PALM);
    pda_send(slp_start, sizeof(slp_start));
    CHECK(dialup_syncing(&w.d));
    w.hn = 0;
    uint16_t gen = w.owner.gen;
    static const uint8_t rc[] = {0xB7, 0x03, 0x00, 0x00, 0xB7, 0x02, 0x02, 0x00, IRH_MODE_PALM, 0x00};
    host(rc, sizeof(rc));
    CHECK_EQ(w.owner.gen, gen + 1);
    msg m[16];
    int k = messages(m, 16);
    CHECK_EQ(k, 3);
    CHECK(m[0].type == IRH_LINK_DOWN && m[0].p[0] == IRH_DOWN_RELEASED);
    CHECK(m[1].type == IRH_RELEASED && m[1].p[0] == IRH_REL_ASKED);
    CHECK_EQ(m[2].type, IRH_CLAIMED);
    CHECK(!dialup_syncing(&w.d));
    CHECK_EQ(w.last_stop, DIALUP_SYNC_RELEASED);
    CHECK_EQ(w.disc_got, 1);
    CHECK_EQ(w.d.comm.mode, IRCOMM_CLOSED);
    CHECK(w.lap_drop);
    CHECK(S->link_up);
    CHECK(!irlmp_in_use(&S->m));
    // The PDA opens IrCOMM again: in use before it sends a byte.
    open_ircomm();
    CHECK(irlmp_in_use(&S->m));
    w.hn = 0;
    pda_send(slp_start, sizeof(slp_start));
    CHECK_EQ(count_type(IRH_LINK_UP), 1);
    CHECK(w.s.link_up);
    uint8_t b[64];
    CHECK(host_data(b, sizeof(b)) == sizeof(slp_start) && memcmp(b, slp_start, sizeof(slp_start)) == 0);
    w.hn = 0;
    static const uint8_t ack[] = {1, 2, 3, 4};
    host_data_msg(ack, sizeof(ack));
    CHECK_EQ(count_type(IRH_ERR), 0);
    CHECK(pda_got_is(ack, sizeof(ack)));

    // The port closes and a new session claims at once: the same.
    start(IRH_MODE_CE);
    pda_str("CLIENT");
    CHECK(dialup_syncing(&w.d));
    irh_close(&w.s);
    irh_open(&w.s, (uint64_t)w.t * 1000);
    w.hn = 0;
    static const uint8_t hc[] = {0xB7, 0x01, 0x02, 0x00, 0x01, 0x00, 0xB7, 0x02, 0x02, 0x00, IRH_MODE_CE, 0x00};
    host(hc, sizeof(hc));
    CHECK_EQ(count_type(IRH_CLAIMED), 1);
    CHECK_EQ(count_type(IRH_LINK_DOWN), 0);
    CHECK(!dialup_syncing(&w.d));
    CHECK_EQ(w.last_stop, DIALUP_SYNC_RELEASED);
    CHECK_EQ(w.d.comm.mode, IRCOMM_CLOSED);
    open_ircomm();
    w.hn = 0;
    pda_str("CLIENT");
    CHECK_EQ(count_type(IRH_LINK_UP), 1);
    CHECK(w.s.link_up);
}

// LINE: the host's lines and rate to the PDA, the PDA's to the host.
static void test_line(void)
{
    start(IRH_MODE_PALM);
    pda_send(slp_start, sizeof(slp_start));
    // With no LINE yet the host's lines read as on.
    CHECK_EQ(w.dce & 0xf0, 0xb0);
    msg m[8];
    int k = messages(m, 8);
    CHECK(k >= 2);
    static const uint8_t line0[] = {0x07, 0, 0, 0, 0};
    CHECK_EQ(m[1].type, IRH_LINE_P);
    CHECK(m[1].len == 5 && memcmp(m[1].p, line0, 5) == 0);
    // Host: DTR off, RTS on, 57600.
    HOST(0xB7, 0x22, 0x05, 0x00, 0x02, 0x00, 0xE1, 0x00, 0x00);
    run(100);
    CHECK_EQ(w.dce & 0xf0, IRCOMM_CTS);
    CHECK_EQ(w.rate_got, 57600);
    // PDA: DTR off (with its delta) and 115200.
    w.hn = 0;
    static const uint8_t params[] = {0x20, 0x01, 0x09, 0x10, 0x04, 0x00, 0x01, 0xC2, 0x00};
    pda_sdu(params, sizeof(params), NULL, 0);
    k = messages(m, 8);
    CHECK(k >= 1);
    CHECK_EQ(m[k - 1].type, IRH_LINE_P);
    static const uint8_t line1[] = {IRH_LINE_CTS, 0x00, 0xC2, 0x01, 0x00};
    CHECK(m[k - 1].len == 5 && memcmp(m[k - 1].p, line1, 5) == 0);
    // LINE without a sync claim: ERR 3.
    HOST(0xB7, 0x03, 0x00, 0x00);
    w.hn = 0;
    HOST(0xB7, 0x22, 0x05, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00);
    k = messages(m, 8);
    CHECK_EQ(k, 1);
    CHECK_EQ(m[0].type, IRH_ERR);
    CHECK_EQ(m[0].p[0], IRH_ERR_NOT_CLAIMED);
    CHECK_EQ(m[0].p[1], IRH_LINE_H);
}

// --- Fixtures: > host, < Pollen, and = lines for the PDA's side ---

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
    setup();
    static uint8_t want[8192];
    size_t wn = 0;
    int steps = 0;
    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        uint8_t b[512];
        if (line[0] == '<') {
            size_t n = hex_line(line + 1, b, sizeof(b));
            memcpy(want + wn, b, n);
            wn += n;
            continue;
        }
        if (line[0] != '>' && line[0] != '=') {
            continue;
        }
        // Everything Pollen was to send so far has gone, and nothing else.
        CHECK(w.hn == wn && memcmp(w.h, want, wn) == 0);
        if (w.hn != wn || memcmp(w.h, want, wn) != 0) {
            fprintf(stderr, "%s, before \"%.40s\": got", name, line);
            for (size_t i = 0; i < w.hn; i++) {
                fprintf(stderr, " %02X", w.h[i]);
            }
            fprintf(stderr, "\n");
            break;
        }
        steps++;
        if (line[0] == '>') {
            size_t n = hex_line(line + 1, b, sizeof(b));
            host(b, n);
            run(200);
        } else if (strncmp(line, "= connect", 9) == 0) {
            connect_link();
            open_ircomm();
            w.text_len = 0;
        } else if (strncmp(line, "= pda ", 6) == 0) {
            size_t n = hex_line(line + 6, b, sizeof(b));
            pda_send(b, n);
            run(200);
        } else if (strncmp(line, "= pda_got", 9) == 0) {
            size_t n = hex_line(line + 9, b, sizeof(b));
            CHECK(pda_got_is(b, n));
        } else if (strncmp(line, "= pda_close", 11) == 0) {
            pda_close();
            run(200);
        }
    }
    fclose(f);
    CHECK(steps > 0);
    CHECK(w.hn == wn && memcmp(w.h, want, wn) == 0);
}

// A sync connection, or one a claim may still take, isn't hung up when
// its link goes lossy early.
static void test_lossy_kept(void)
{
    start(IRH_MODE_PALM);
    CHECK(!dialup_link_lossy(&w.d, 30));   // fresh, the claim may take it
    pda_send(slp_start, sizeof(slp_start));
    CHECK(dialup_syncing(&w.d));
    CHECK(!dialup_link_lossy(&w.d, 30));
    run(500);
    CHECK(S->link_up);
    CHECK(dialup_syncing(&w.d));

    // Asked for before the sync took the link: checked again at the hang-up.
    w.d.lossy_drop = true;
    run(500);
    CHECK(S->link_up);
    CHECK(dialup_syncing(&w.d));

    start(IRH_MODE_PALM);
    w.d.lossy_drop = true;   // fresh, with the claim held
    run(300);
    CHECK(S->link_up);
}

void test_sync(void)
{
    test_lossy_kept();
    test_table();
    test_split();
    test_fall_back();
    test_credit_up();
    test_credit_down();
    test_links();
    test_release();
    test_reclaim();
    test_line();
    replay("palm-sync.hex");
    replay("ce-sync.hex");
}
