// SPDX-License-Identifier: GPL-3.0-or-later
// The whole send over a fake wire: Pollen (node P) discovers, connects as
// IrLAP primary, looks up OBEX, opens Tiny TP and puts a file to a peer
// (node S) running our own IAS and OBEX server, then closes and is back to
// answering as a secondary.
#include <stdbool.h>
#include <string.h>
#include "check.h"
#include "irlap.h"
#include "irlmp.h"
#include "ias.h"
#include "tinytp.h"
#include "obex.h"
#include "beam.h"

#define NPKT 16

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
    int link_ups;
    ias_server ias;
    // P only.
    beam b;
    // S only: the OBEX server and what it got.
    tinytp tp;
    obex o;
    int begins, ends, oks, refuse;
    char name[OBEX_MAX_NAME];
    char type[OBEX_MAX_TYPE];
    uint8_t got[40000];
    size_t got_len;
    int found;               // devices from its own discovery
    // Whether its IAS LSAP was connected when Tiny TP connected and when
    // the Put began: a Palm drops the link if no LSAP is connected.
    int ias_at_ttp, ias_at_put;
    uint32_t found_addr;
} node;

static struct {
    uint32_t t;
    node n[2];
    packet q[NPKT];
    uint32_t wire_free;
    bool cut;                // nothing reaches S

    // P's beam.
    uint8_t file[40000];
    uint32_t file_len;
    int done;
    beam_result result;
    uint8_t code;
    beam_stage stages[32];
    int nstages;
    uint32_t progress;
    char dev_nick[IRLAP_MAX_NICKNAME + 1];
    bool cancel_at_progress;
    bool cut_at_progress;
} w;

static node *P = &w.n[0];
static node *S = &w.n[1];

// --- Wire ---

static void w_send(void *u, const uint8_t *b, size_t n)
{
    node *e = u;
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

static void w_disc_conf(void *u, const irlap_device *d, int n, bool busy)
{
    node *e = u;
    if (e == P) {
        beam_discovery_confirm(&P->b, d, n, busy);
    } else {
        e->found = n;
        e->found_addr = n ? d[0].addr : 0;
    }
}

static void w_conn_conf(void *u, uint32_t peer, uint32_t baud)
{
    (void)peer; (void)baud;
    node *e = u;
    e->link_up = true;
    e->link_ups++;
    irlmp_link_up(&e->m);
    if (e == P) {
        beam_link_up(&P->b);
    }
}

static void w_data(void *u, const uint8_t *d, size_t n)
{
    irlmp_lap_data(&((node *)u)->m, d, n);
}

static void w_disc(void *u, irlap_reason r)
{
    node *e = u;
    e->link_up = false;
    irlmp_link_down(&e->m);
    if (e == P) {
        beam_link_down(&P->b, r);
    }
}

static void w_reset(void *u)
{
    node *e = u;
    irlmp_link_down(&e->m);
    irlmp_link_up(&e->m);
}

static const irlap_ops ops = {
    .send = w_send, .now_ms = w_now, .set_baud = w_baud, .discovery_confirm = w_disc_conf,
    .connect_confirm = w_conn_conf, .data_indication = w_data, .disconnect_indication = w_disc,
    .reset_indication = w_reset,
};

// --- S: OBEX server on Tiny TP LSAP 2 ---

static bool s_send(void *u, const uint8_t *d, size_t n)
{
    return tinytp_send_stream(&((node *)u)->tp, d, n);
}

static int s_begin(void *u, const char *name, const char *type, int64_t length)
{
    (void)length;
    node *e = u;
    e->begins++;
    e->ias_at_put = irlmp_connected(&e->m, 0x00);
    strcpy(e->name, name);
    strcpy(e->type, type);
    e->got_len = 0;
    return e->refuse;
}

static void s_data(void *u, const uint8_t *d, size_t n)
{
    node *e = u;
    if (e->got_len + n <= sizeof(e->got)) {
        memcpy(e->got + e->got_len, d, n);
        e->got_len += n;
    }
}

static void s_end(void *u, bool ok)
{
    node *e = u;
    e->ends++;
    e->oks += ok;
}

static const obex_ops s_obex_ops = {
    .send = s_send, .put_begin = s_begin, .put_data = s_data, .put_end = s_end,
};

static bool s_tp_connect(void *u, const uint8_t *d, size_t n, uint8_t *reply, size_t *reply_len)
{
    (void)d; (void)reply;
    node *e = u;
    e->ias_at_ttp = irlmp_connected(&e->m, 0x00);
    // Our connect is the credit byte only: no MaxSduSize, no user data.
    CHECK_EQ(e->tp.send_credit, TINYTP_INITIAL_CREDIT);
    CHECK_EQ(e->tp.peer_max_sdu, 0);
    CHECK_EQ(n, 0);
    obex_reset(&e->o);
    *reply_len = 0;
    return true;
}

static void s_tp_data(void *u, const uint8_t *d, size_t n) { obex_rx(&((node *)u)->o, d, n); }
static void s_tp_disc(void *u, uint8_t r) { (void)r; obex_reset(&((node *)u)->o); }
static void s_tp_pump(void *u) { obex_resume(&((node *)u)->o); }

static const tinytp_ops s_tp_ops = {
    .connect_indication = s_tp_connect, .data_indication = s_tp_data,
    .disconnect_indication = s_tp_disc, .pump = s_tp_pump,
};

// --- P: the beam's callbacks ---

static long p_read(void *u, uint32_t off, uint8_t *buf, size_t n)
{
    (void)u;
    if (off + n > w.file_len) {
        return OBEX_READ_ERROR;
    }
    memcpy(buf, w.file + off, n);
    return (long)n;
}

static void p_stage(void *u, beam_stage s, const irlap_device *dev)
{
    (void)u;
    if (w.nstages < 32) {
        w.stages[w.nstages++] = s;
    }
    if (s == BEAM_CONNECTING) {
        memcpy(w.dev_nick, dev->nickname, sizeof(w.dev_nick));
    }
}

static void p_progress(void *u, uint32_t done, uint32_t total)
{
    (void)u; (void)total;
    w.progress = done;
    if (w.cancel_at_progress) {
        w.cancel_at_progress = false;
        beam_cancel(&P->b);
    }
    if (w.cut_at_progress) {
        w.cut = true;
    }
}

static void p_done(void *u, beam_result r, uint8_t code)
{
    (void)u;
    w.done++;
    w.result = r;
    w.code = code;
}

static const beam_ops p_ops = {
    .read = p_read, .stage = p_stage, .progress = p_progress, .done = p_done,
};

// --- World ---

enum { OBEX_CLASS, IRXFER_CLASS, NO_CLASS };

static void setup(uint16_t data_size, int s_class, uint32_t file_len)
{
    memset(&w, 0, sizeof(w));
    w.t = 100;
    w.file_len = file_len;
    w.result = (beam_result)99;   // so a missing done shows
    for (uint32_t i = 0; i < file_len; i++) {
        w.file[i] = (uint8_t)(i * 29 + (i >> 9));
    }
    irlap_config pc = {
        .addr = 0xb1b2b3b4, .hints = {0x84, 0x24}, .hint_len = 2, .nickname = "Pollen",
        .baud_mask = IRLAP_BAUD_SIR_ALL, .min_turn_us = 1000, .idle_poll_ms = 10,
        .data_size = data_size, .disconnect_s = 3,
    };
    irlap_config sc = {
        .addr = 0xa1a2a3a4, .hints = {0x82, 0x20}, .hint_len = 2, .nickname = "TX",
        .baud_mask = IRLAP_BAUD_SIR_ALL, .min_turn_us = 500, .data_size = data_size,
        .disconnect_s = 3, .idle_poll_ms = 10,
    };
    for (int i = 0; i < 2; i++) {
        w.n[i].id = i;
        irlmp_init(&w.n[i].m, &w.n[i].l);
        CHECK(ias_server_init(&w.n[i].ias, &w.n[i].m));
    }
    irlap_init(&P->l, &pc, &ops, P);
    irlap_init(&S->l, &sc, &ops, S);

    // Pollen: its own IAS and server LSAPs as on the board, then the beam.
    CHECK(ias_add_integer(&P->ias, "OBEX", "IrDA:TinyTP:LsapSel", 0x02));
    CHECK(beam_init(&P->b, &P->l, &P->m, &p_ops, NULL));
    // Low LSAPs as a Palm picks them; 0x00 is IAS.
    CHECK_EQ(P->b.ias.lsap, 0x01);
    CHECK_EQ(P->b.tp.lsap, 0x02);

    if (s_class != NO_CLASS) {
        CHECK(ias_add_integer(&S->ias, s_class == OBEX_CLASS ? "OBEX" : "OBEX:IrXfer",
                              "IrDA:TinyTP:LsapSel", 0x02));
    }
    obex_init(&S->o, &s_obex_ops, S);
    CHECK(tinytp_init(&S->tp, &S->m, 0x02, &s_tp_ops, S));
}

static void run(uint32_t ms)
{
    for (uint32_t k = 0; k < ms; k++) {
        w.t++;
        for (int i = 0; i < NPKT; i++) {
            packet *p = &w.q[i];
            if (p->used && (int32_t)(w.t - p->at) >= 0) {
                p->used = false;
                if (!(w.cut && p->to == 1)) {
                    irlap_rx(&w.n[p->to].l, p->b, p->n);
                }
            }
        }
        for (int i = 0; i < 2; i++) {
            irlap_poll(&w.n[i].l);
            irlmp_poll(&w.n[i].m);
        }
        beam_poll(&P->b);
    }
}

#define RUN_UNTIL(cond, ms) do { \
    uint32_t start_ = w.t; \
    while (!(cond) && w.t - start_ < (ms)) run(1); \
} while (0)

static bool got_file(void)
{
    return S->got_len == w.file_len && memcmp(S->got, w.file, w.file_len) == 0;
}

// --- Tests ---

static void send_ok(uint16_t data_size, uint32_t len)
{
    setup(data_size, OBEX_CLASS, len);
    CHECK(!beam_busy(&P->b));
    CHECK(beam_start(&P->b, 0, "Technical-Support.vcf", "text/x-vCard", len));
    CHECK(beam_busy(&P->b));
    CHECK(!beam_start(&P->b, 0, "x", NULL, 1));   // busy
    RUN_UNTIL(w.done, 60000);
    CHECK_EQ(w.done, 1);
    CHECK_EQ(w.result, BEAM_OK);
    CHECK_EQ(w.code, 0);
    CHECK(strcmp(w.dev_nick, "TX") == 0);
    // IAS query, Tiny TP connect and confirm, then the IAS disconnect.
    CHECK_EQ(S->ias_at_ttp, 1);
    CHECK_EQ(S->ias_at_put, 0);
    CHECK(!irlmp_connected(&S->m, 0x00));
    CHECK_EQ(S->begins, 1);
    CHECK_EQ(S->oks, 1);
    CHECK(strcmp(S->name, "Technical-Support.vcf") == 0);
    CHECK(strcmp(S->type, "text/x-vCard") == 0);
    CHECK(got_file());
    CHECK_EQ(w.progress, len);
    static const beam_stage want[] = {BEAM_DISCOVERING, BEAM_CONNECTING, BEAM_QUERYING,
                                      BEAM_OPENING, BEAM_SENDING, BEAM_CLOSING};
    CHECK_EQ(w.nstages, 6);
    CHECK(memcmp(w.stages, want, sizeof(want)) == 0);
    CHECK(!beam_busy(&P->b));
    CHECK_EQ(P->l.state, IRLAP_NDM);
    CHECK(!P->link_up);
    // The peer saw a clean close at each level.
    CHECK(!S->o.connected);
    CHECK(!irlmp_connected(&S->m, 0x02));
    run(100);
    CHECK_EQ(S->l.state, IRLAP_NDM);

    // Pollen answers as a secondary again: S finds it and connects.
    irlap_discovery_request(&S->l);
    RUN_UNTIL(S->found, 3000);
    CHECK_EQ(S->found, 1);
    CHECK_EQ(S->found_addr, 0xb1b2b3b4);
    CHECK(irlap_connect_request(&S->l, 0xb1b2b3b4));
    RUN_UNTIL(P->link_up && S->link_up, 2000);
    CHECK_EQ(P->l.state, IRLAP_NRM_S);
    CHECK(S->link_up);
    // Busy as a secondary: no send.
    CHECK(!beam_start(&P->b, 0, "x", NULL, 1));
    CHECK_EQ(w.done, 1);
}

static void test_send(void)
{
    send_ok(0, 100);
    send_ok(0, 20000);       // several OBEX packets at the full frame size
    send_ok(64, 9000);       // small frames: a packet is many Tiny TP SDUs
    send_ok(256, 0);         // an empty file

    // The peer's OBEX is under its IrXfer name.
    setup(0, IRXFER_CLASS, 3000);
    CHECK(beam_start(&P->b, 0xa1a2a3a4, "Memo.txt", "text/plain", 3000));
    RUN_UNTIL(w.done, 20000);
    CHECK_EQ(w.result, BEAM_OK);
    CHECK(got_file());
}

static void test_no_device(void)
{
    // Nobody hears us: three discoveries, then no device.
    setup(0, OBEX_CLASS, 100);
    w.cut = true;
    CHECK(beam_start(&P->b, 0, "Memo.txt", NULL, 100));
    RUN_UNTIL(w.done, 20000);
    CHECK_EQ(w.done, 1);
    CHECK_EQ(w.result, BEAM_NO_DEVICE);
    CHECK_EQ(P->b.tries, BEAM_DISCOVERY_TRIES);
    CHECK_EQ(w.nstages, BEAM_DISCOVERY_TRIES);
    CHECK_EQ(P->l.state, IRLAP_NDM);

    // A device answers but not the one asked for.
    setup(0, OBEX_CLASS, 100);
    CHECK(beam_start(&P->b, 0x12345678, "Memo.txt", NULL, 100));
    RUN_UNTIL(w.done, 20000);
    CHECK_EQ(w.result, BEAM_NO_DEVICE);
    CHECK_EQ(S->link_ups, 0);
}

static void test_no_obex(void)
{
    setup(0, NO_CLASS, 100);
    CHECK(beam_start(&P->b, 0, "Memo.txt", NULL, 100));
    RUN_UNTIL(w.done, 20000);
    CHECK_EQ(w.done, 1);
    CHECK_EQ(w.result, BEAM_NO_OBEX);
    CHECK_EQ(P->l.state, IRLAP_NDM);
    CHECK_EQ(S->ias.nqueries, 2);   // OBEX, then OBEX:IrXfer
    run(100);
    CHECK(!S->link_up);
}

static void test_refused(void)
{
    setup(0, OBEX_CLASS, 5000);
    S->refuse = OBEX_RSP_FORBIDDEN;
    CHECK(beam_start(&P->b, 0, "Memo.txt", NULL, 5000));
    RUN_UNTIL(w.done, 20000);
    CHECK_EQ(w.done, 1);
    CHECK_EQ(w.result, BEAM_REFUSED);
    CHECK_EQ(w.code, OBEX_RSP_FORBIDDEN);
    CHECK_EQ(P->l.state, IRLAP_NDM);
    CHECK(!S->o.connected);   // the Disconnect still went
}

static void test_lost_and_cancel(void)
{
    // The peer goes away mid-Put: the link times out.
    setup(0, OBEX_CLASS, 20000);
    w.cut_at_progress = true;
    CHECK(beam_start(&P->b, 0, "Big.prc", NULL, 20000));
    RUN_UNTIL(w.done, 20000);
    CHECK_EQ(w.done, 1);
    CHECK_EQ(w.result, BEAM_LINK_LOST);
    CHECK(w.progress > 0 && w.progress < 20000);
    CHECK_EQ(P->l.state, IRLAP_NDM);
    CHECK(!beam_busy(&P->b));

    // Cancelled mid-Put: OBEX Abort, then a clean close.
    setup(0, OBEX_CLASS, 20000);
    w.cancel_at_progress = true;
    CHECK(beam_start(&P->b, 0, "Big.prc", NULL, 20000));
    RUN_UNTIL(w.done, 20000);
    CHECK_EQ(w.done, 1);
    CHECK_EQ(w.result, BEAM_CANCELLED);
    CHECK_EQ(S->ends, 1);
    CHECK_EQ(S->oks, 0);
    CHECK(!S->o.connected);
    CHECK_EQ(P->l.state, IRLAP_NDM);

    // Cancelled while discovering.
    setup(0, OBEX_CLASS, 100);
    CHECK(beam_start(&P->b, 0, "Memo.txt", NULL, 100));
    run(5);
    beam_cancel(&P->b);
    RUN_UNTIL(w.done, 2000);
    CHECK_EQ(w.done, 1);
    CHECK_EQ(w.result, BEAM_CANCELLED);
    CHECK_EQ(P->l.state, IRLAP_NDM);

    // Cancelled once the link is up.
    setup(0, OBEX_CLASS, 100);
    CHECK(beam_start(&P->b, 0, "Memo.txt", NULL, 100));
    RUN_UNTIL(P->b.stage == BEAM_QUERYING, 5000);
    beam_cancel(&P->b);
    uint32_t t0 = w.t;
    RUN_UNTIL(w.done, 5000);
    CHECK_EQ(w.result, BEAM_CANCELLED);
    // IAS closes with the query, so the link doesn't wait out BEAM_CLOSE_MS.
    CHECK(w.t - t0 < BEAM_CLOSE_MS / 2);
    CHECK_EQ(P->b.ias.state, IAS_CLIENT_IDLE);
    CHECK_EQ(P->l.state, IRLAP_NDM);
    CHECK_EQ(S->begins, 0);
}

void test_beam(void)
{
    test_send();
    test_no_device();
    test_no_obex();
    test_refused();
    test_lost_and_cancel();
}
