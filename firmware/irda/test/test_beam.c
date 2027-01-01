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

    // A lossy peer: long frames from P lost, every other one above 57600
    // and at 57600 or below as loss_slow says (LOSS_ALL: the peer is gone
    // after the first).
    bool lossy;
    int loss_slow;           // LOSS_NONE, LOSS_HALF or LOSS_ALL
    int long_frames, lost;
    bool new_addr;           // S takes a new address after each link
    int name_matches;        // P's lossy list matched by nickname and hints
    int restarts;
    uint32_t restart_baud, restart_resent, restart_sent;
    uint32_t bauds[4];       // P's connections' speeds
    int nbauds;
    uint32_t s_delay;        // S starts each frame this much later, without
                             // holding the wire meanwhile
    // After a restart S hears P's first frame, then nothing goes either way
    // until back_ms after it (0: never), as a CLIE TG50 did.
    bool silence;
    uint32_t back_ms, silent_at;
    int p_after;             // P's frames since the restart
    // When things happened around the restart.
    uint32_t restart_t, p_down_t, rediscover_t;
    uint32_t i_at_restart, i_at_down;   // P's I frames sent by then
    // S is busy for P's 5th, 9th, 13th and 17th I frames (or the first after
    // each with nothing of its own queued): it drops them and answers RNR.
    bool busy_peer;
    int p_i, rnrs;
} w;

enum { LOSS_NONE, LOSS_HALF, LOSS_ALL };

static node *P = &w.n[0];
static node *S = &w.n[1];

// --- Wire ---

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
    node *e = u;
    if (e == S && S->l.local_busy && (frame_control(b, n) & 0x0f) == 0x05) {
        irlap_set_local_busy(&S->l, false);   // ready again once it has said RNR
        w.rnrs++;
    }
    if (w.silence && w.restarts) {
        if (w.silent_at && w.back_ms && w.t - w.silent_at >= w.back_ms) {
            w.silence = false;
        } else if (w.p_after > 0) {
            return;
        } else if (e == P) {
            w.p_after++;
            w.silent_at = w.t;
        }
    }
    uint32_t start = w.wire_free > w.t ? w.wire_free : w.t;
    uint32_t at = start + (uint32_t)((n * 10000 + e->baud - 1) / e->baud);
    if (e == S && w.s_delay) {
        start += w.s_delay;
        at += w.s_delay;
    } else {
        w.wire_free = at;
    }
    if (w.lossy && e == P && n > 100) {
        bool fast = e->baud > 57600;
        w.long_frames++;
        if ((fast || w.loss_slow == LOSS_HALF) ? (w.long_frames & 1)
            : w.loss_slow == LOSS_ALL) {
            w.lost++;
            if (!fast) {
                w.cut = w.loss_slow == LOSS_ALL;   // and then nothing at all
            }
            return;   // garbled on the air
        }
    }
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
    if (e == P && w.nbauds < 4) {
        w.bauds[w.nbauds++] = baud;
    }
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
    if (e == S && w.new_addr) {
        S->l.addr += 0x01010101;
    }
    if (e == P && w.restarts && !w.p_down_t) {
        w.p_down_t = w.t;
        w.i_at_down = P->l.i_sent;
    }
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

static void w_name_match(void *u, uint32_t peer, const irlap_device *dev)
{
    (void)u; (void)peer; (void)dev;
    w.name_matches++;
}

static const irlap_ops ops = {
    .send = w_send, .now_ms = w_now, .set_baud = w_baud, .discovery_confirm = w_disc_conf,
    .connect_confirm = w_conn_conf, .data_indication = w_data, .disconnect_indication = w_disc,
    .reset_indication = w_reset, .lossy_name_match = w_name_match,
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
    if (s == BEAM_DISCOVERING && w.restarts && !w.rediscover_t) {
        w.rediscover_t = w.t;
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

static void p_restart(void *u, uint32_t baud, uint32_t resent, uint32_t sent)
{
    (void)u;
    w.restarts++;
    w.restart_baud = baud;
    w.restart_resent = resent;
    w.restart_sent = sent;
    w.restart_t = w.t;
    w.i_at_restart = P->l.i_sent;
}

static const beam_ops p_ops = {
    .read = p_read, .stage = p_stage, .progress = p_progress, .done = p_done,
    .restart = p_restart,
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
                if (w.busy_peer && p->to == 1 && !(frame_control(p->b, p->n) & 1)) {
                    w.p_i++;
                    if (w.rnrs < 4 && w.p_i >= 5 + 4 * w.rnrs && !S->l.txq_count) {
                        irlap_set_local_busy(&S->l, true);
                    }
                }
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

// A peer that loses frames at 115200 but not at 57600, such as a CLIE TG50.
static void test_fallback(void)
{
    // Clean at 115200: checked once, no fallback.
    setup(0, OBEX_CLASS, 30000);
    CHECK(beam_start(&P->b, 0, "Big.prc", NULL, 30000));
    RUN_UNTIL(w.done, 60000);
    CHECK_EQ(w.result, BEAM_OK);
    CHECK(P->b.checked);
    CHECK_EQ(w.restarts, 0);
    CHECK_EQ(w.nbauds, 1);
    CHECK_EQ(w.bauds[0], 115200);
    CHECK_EQ(S->begins, 1);
    CHECK(got_file());

    // Half the long frames lost at 115200, none at 57600, and the peer
    // takes a new address: the send starts over at 57600 and the file
    // arrives once, whole.
    setup(0, OBEX_CLASS, 30000);
    w.lossy = true;
    w.new_addr = true;
    CHECK(beam_start(&P->b, 0xa1a2a3a4, "Big.prc", NULL, 30000));
    RUN_UNTIL(w.done, 120000);
    CHECK_EQ(w.done, 1);
    CHECK_EQ(w.result, BEAM_OK);
    CHECK_EQ(w.restarts, 1);
    CHECK_EQ(w.restart_baud, 115200);
    CHECK(w.restart_sent >= BEAM_CHECK_FRAMES && w.restart_sent < BEAM_CHECK_FRAMES + 3);
    CHECK(w.restart_resent * 4 > w.restart_sent);
    CHECK_EQ(w.nbauds, 2);
    CHECK_EQ(w.bauds[0], 115200);
    CHECK_EQ(w.bauds[1], 57600);
    CHECK_EQ(S->begins, 2);
    CHECK_EQ(S->oks, 1);
    CHECK(got_file());
    CHECK_EQ(w.progress, 30000);
    // The peer answers the DISC: no I frames after the restart, the link is
    // down well within a second, and discovery starts 2 s later.
    CHECK_EQ(w.i_at_down, w.i_at_restart);
    CHECK(w.p_down_t - w.restart_t <= 700);
    CHECK(w.rediscover_t - w.p_down_t >= BEAM_RESTART_WAIT_MS);
    CHECK(w.rediscover_t - w.p_down_t <= BEAM_RESTART_WAIT_MS + 5);
    // Closing, then found again and connected.
    static const beam_stage want[] = {BEAM_DISCOVERING, BEAM_CONNECTING, BEAM_QUERYING,
                                      BEAM_OPENING, BEAM_SENDING, BEAM_CLOSING,
                                      BEAM_DISCOVERING, BEAM_CONNECTING, BEAM_QUERYING,
                                      BEAM_OPENING, BEAM_SENDING, BEAM_CLOSING};
    CHECK_EQ(w.nstages, 12);
    CHECK(memcmp(w.stages, want, sizeof(want)) == 0);
    CHECK_EQ(P->l.state, IRLAP_NDM);
    CHECK(!beam_busy(&P->b));

    // The next send finds it at another new address: matched on the lossy
    // list by nickname and hints, so it starts at 57600 with no restart.
    CHECK_EQ(w.name_matches, 1);   // the restart's own connection
    uint32_t old_addr = S->l.addr;
    w.done = 0;
    S->got_len = 0;
    CHECK(beam_start(&P->b, 0, "Big.prc", NULL, 30000));
    RUN_UNTIL(w.done, 120000);
    CHECK_EQ(w.result, BEAM_OK);
    CHECK(S->l.addr != old_addr);
    CHECK_EQ(w.restarts, 1);
    CHECK_EQ(w.nbauds, 3);
    CHECK_EQ(w.bauds[2], 57600);
    CHECK_EQ(w.name_matches, 2);
    CHECK_EQ(S->oks, 2);
    CHECK(got_file());

    // Lossy at 57600 too: one restart only, then it goes on slowly.
    setup(0, OBEX_CLASS, 30000);
    w.lossy = true;
    w.loss_slow = LOSS_HALF;
    CHECK(beam_start(&P->b, 0, "Big.prc", NULL, 30000));
    RUN_UNTIL(w.done, 300000);
    CHECK_EQ(w.result, BEAM_OK);
    CHECK_EQ(w.restarts, 1);
    CHECK_EQ(w.nbauds, 2);
    CHECK_EQ(S->oks, 1);
    CHECK(got_file());

    // Nothing gets through at 57600: the retry fails as a send does.
    setup(0, OBEX_CLASS, 30000);
    w.lossy = true;
    w.loss_slow = LOSS_ALL;
    CHECK(beam_start(&P->b, 0, "Big.prc", NULL, 30000));
    RUN_UNTIL(w.done, 120000);
    CHECK_EQ(w.done, 1);
    CHECK_EQ(w.result, BEAM_LINK_LOST);
    CHECK_EQ(w.restarts, 1);
    CHECK_EQ(w.nbauds, 2);
    CHECK_EQ(w.bauds[1], 57600);
    CHECK_EQ(S->oks, 0);
    CHECK_EQ(P->l.state, IRLAP_NDM);
    CHECK(!beam_busy(&P->b));

    // irlap's own cap below 57600 still applies to the retry.
    setup(0, OBEX_CLASS, 30000);
    w.lossy = true;
    CHECK(beam_start(&P->b, 0, "Big.prc", NULL, 30000));
    RUN_UNTIL(w.restarts, 60000);
    P->l.cfg.baud_mask = IRLAP_BAUD_9600 | IRLAP_BAUD_19200 | IRLAP_BAUD_38400;
    RUN_UNTIL(w.done, 300000);
    CHECK_EQ(w.result, BEAM_OK);
    CHECK_EQ(w.nbauds, 2);
    CHECK_EQ(w.bauds[1], 38400);
    CHECK(got_file());

    // Cancelled while closing for the restart.
    setup(0, OBEX_CLASS, 30000);
    w.lossy = true;
    CHECK(beam_start(&P->b, 0, "Big.prc", NULL, 30000));
    RUN_UNTIL(w.restarts, 60000);
    CHECK_EQ(P->b.stage, BEAM_CLOSING);
    beam_cancel(&P->b);
    RUN_UNTIL(w.done, 10000);
    CHECK_EQ(w.done, 1);
    CHECK_EQ(w.result, BEAM_CANCELLED);
    CHECK_EQ(w.nbauds, 1);
    CHECK_EQ(P->l.state, IRLAP_NDM);
}

// The 20th I frame comes once the final Put is built, queued or sent: no
// restart then, as the peer could get the object twice. Earlier, the send
// starts over and Tiny TP data not yet sent is dropped. Either way the peer
// gets the object once.
static void test_fallback_final_put(void)
{
    int late = 0, early = 0;
    for (uint32_t len = 12000; len <= 17500; len += 500) {
        setup(0, OBEX_CLASS, len);
        w.lossy = true;
        w.new_addr = true;
        CHECK(beam_start(&P->b, 0, "Big.prc", NULL, len));
        RUN_UNTIL(w.done, 200000);
        CHECK_EQ(w.done, 1);
        CHECK_EQ(w.result, BEAM_OK);
        CHECK_EQ(S->oks, 1);
        CHECK(got_file());
        CHECK(P->b.checked || w.restarts == 1);
        late += w.restarts == 0;
        early += w.restarts == 1;
    }
    CHECK(late > 0);
    CHECK(early > 0);
}

// After a restart only the same device is taken: the same address, or the
// same nickname and hints. Anything else, even alone, fails the send.
static void test_fallback_other_device(void)
{
    // A different nickname answers: link lost after the discovery tries.
    setup(0, OBEX_CLASS, 30000);
    w.lossy = true;
    w.new_addr = true;
    CHECK(beam_start(&P->b, 0, "Big.prc", NULL, 30000));
    RUN_UNTIL(w.restarts, 60000);
    strcpy(S->l.nickname, "Other");
    RUN_UNTIL(w.done, 60000);
    CHECK_EQ(w.done, 1);
    CHECK_EQ(w.result, BEAM_LINK_LOST);
    CHECK_EQ(w.nbauds, 1);
    CHECK_EQ(S->oks, 0);
    CHECK_EQ(P->l.state, IRLAP_NDM);
    CHECK(!beam_busy(&P->b));

    // The same nickname with other hints, picked by address at first.
    setup(0, OBEX_CLASS, 30000);
    w.lossy = true;
    w.new_addr = true;
    CHECK(beam_start(&P->b, 0xa1a2a3a4, "Big.prc", NULL, 30000));
    RUN_UNTIL(w.restarts, 60000);
    S->l.cfg.hints[1] = 0x04;
    RUN_UNTIL(w.done, 60000);
    CHECK_EQ(w.done, 1);
    CHECK_EQ(w.result, BEAM_LINK_LOST);
    CHECK_EQ(w.nbauds, 1);
    CHECK_EQ(S->oks, 0);

    // The same address with a new nickname is still the same device.
    setup(0, OBEX_CLASS, 30000);
    w.lossy = true;
    CHECK(beam_start(&P->b, 0xa1a2a3a4, "Big.prc", NULL, 30000));
    RUN_UNTIL(w.restarts, 60000);
    strcpy(S->l.nickname, "Renamed");
    RUN_UNTIL(w.done, 120000);
    CHECK_EQ(w.result, BEAM_OK);
    CHECK_EQ(w.nbauds, 2);
    CHECK_EQ(S->oks, 1);
}

// A peer that turns slow (80 ms to answer) and hears both our poll and the
// early re-poll answers twice. Its second answer begins while our next frame
// is still on the air, so it's dropped as stale: no frame is sent again
// for it, no restart, and the send takes about as long as with a peer slow
// from the start, which never gets an early re-poll.
static void test_fallback_slow_peer(void)
{
    setup(0, OBEX_CLASS, 30000);
    w.s_delay = 80;
    CHECK(beam_start(&P->b, 0, "Big.prc", NULL, 30000));
    uint32_t t0 = w.t;
    RUN_UNTIL(w.done, 120000);
    uint32_t slow_time = w.t - t0, slow_frames = P->l.i_sent;
    CHECK_EQ(w.result, BEAM_OK);
    CHECK_EQ(P->l.early_repolls, 0);
    CHECK_EQ(S->oks, 1);

    setup(0, OBEX_CLASS, 30000);
    CHECK(beam_start(&P->b, 0, "Big.prc", NULL, 30000));
    t0 = w.t;
    RUN_UNTIL(P->b.stage == BEAM_SENDING && P->l.lat_n >= 6, 10000);
    CHECK(irlap_early_wait(&P->l) > 0 && irlap_early_wait(&P->l) < 80);
    w.s_delay = 80;
    RUN_UNTIL(w.done, 120000);
    uint32_t turned_time = w.t - t0;
    CHECK_EQ(w.result, BEAM_OK);
    CHECK_EQ(w.restarts, 0);
    CHECK(P->b.checked);
    CHECK(P->l.early_repolls >= 1);
    CHECK(P->l.stale_replies >= 1);
    CHECK_EQ(P->l.i_resent_dup, 0);
    CHECK_EQ(P->l.i_resent, 0);
    CHECK(P->l.i_sent <= slow_frames);
    CHECK(turned_time <= slow_time + slow_time / 20);
    CHECK_EQ(S->oks, 1);
    CHECK(got_file());
}

// After the restart's first frame the peer says nothing more and hears
// nothing, as a CLIE TG50 did. The link is dropped within about a second of
// the DISC going out, with no wait for the 40 s disconnect time.
static void test_fallback_silent_peer(void)
{
    // It never comes back: the rediscovery tries run out.
    setup(0, OBEX_CLASS, 30000);
    P->l.cfg.disconnect_s = S->l.cfg.disconnect_s = 40;
    w.lossy = true;
    w.new_addr = true;
    w.silence = true;
    CHECK(beam_start(&P->b, 0xa1a2a3a4, "Big.prc", NULL, 30000));
    RUN_UNTIL(w.done, 120000);
    CHECK_EQ(w.done, 1);
    CHECK_EQ(w.result, BEAM_LINK_LOST);
    CHECK_EQ(w.restarts, 1);
    CHECK_EQ(P->l.qos.disconnect_ms, 40000);
    CHECK_EQ(w.i_at_down, w.i_at_restart);
    CHECK(w.p_down_t - w.restart_t <= 1700);
    CHECK(w.rediscover_t - w.p_down_t >= BEAM_RESTART_WAIT_MS);
    CHECK(w.rediscover_t - w.p_down_t <= BEAM_RESTART_WAIT_MS + 5);
    CHECK_EQ(P->b.tries, BEAM_RESTART_TRIES);
    CHECK(w.t - w.rediscover_t >= 4000 && w.t - w.rediscover_t <= 7000);
    CHECK_EQ(w.nbauds, 1);
    CHECK_EQ(S->oks, 0);
    CHECK_EQ(P->l.state, IRLAP_NDM);
    CHECK(!beam_busy(&P->b));

    // It's back 1.5 s later: found again, and the file arrives once at 57600.
    setup(0, OBEX_CLASS, 30000);
    P->l.cfg.disconnect_s = S->l.cfg.disconnect_s = 40;
    w.lossy = true;
    w.new_addr = true;
    w.silence = true;
    w.back_ms = 1500;
    CHECK(beam_start(&P->b, 0xa1a2a3a4, "Big.prc", NULL, 30000));
    RUN_UNTIL(w.done, 120000);
    CHECK_EQ(w.done, 1);
    CHECK_EQ(w.result, BEAM_OK);
    CHECK_EQ(w.restarts, 1);
    CHECK_EQ(w.i_at_down, w.i_at_restart);
    CHECK(w.p_down_t - w.restart_t <= 1700);
    CHECK(w.rediscover_t - w.p_down_t <= BEAM_RESTART_WAIT_MS + 5);
    CHECK_EQ(w.nbauds, 2);
    CHECK_EQ(w.bauds[1], 57600);
    CHECK_EQ(S->begins, 2);
    CHECK_EQ(S->oks, 1);
    CHECK(got_file());
    CHECK_EQ(P->l.state, IRLAP_NDM);
}

// A restart puts the device on irlap's lossy list, so the next beam to it
// connects at 57600 straight away, with no restart.
static void test_fallback_listed(void)
{
    setup(0, OBEX_CLASS, 30000);
    w.lossy = true;
    CHECK(!irlap_lossy_has(&P->l, 0xa1a2a3a4));
    CHECK(beam_start(&P->b, 0, "Big.prc", NULL, 30000));
    RUN_UNTIL(w.done, 120000);
    CHECK_EQ(w.result, BEAM_OK);
    CHECK_EQ(w.restarts, 1);
    CHECK(irlap_lossy_has(&P->l, 0xa1a2a3a4));

    w.done = 0;
    w.restarts = 0;
    w.nbauds = 0;
    S->oks = S->begins = 0;
    CHECK(beam_start(&P->b, 0, "Big.prc", NULL, 30000));
    RUN_UNTIL(w.done, 120000);
    CHECK_EQ(w.done, 1);
    CHECK_EQ(w.result, BEAM_OK);
    CHECK_EQ(w.restarts, 0);
    CHECK_EQ(w.nbauds, 1);
    CHECK_EQ(w.bauds[0], 57600);
    CHECK_EQ(S->begins, 1);
    CHECK_EQ(S->oks, 1);
    CHECK(got_file());

    // Put there by hand, as after a lossy dial-up: the same.
    setup(0, OBEX_CLASS, 30000);
    w.lossy = true;
    irlap_lossy_add(&P->l, 0xa1a2a3a4);
    CHECK(beam_start(&P->b, 0, "Big.prc", NULL, 30000));
    RUN_UNTIL(w.done, 120000);
    CHECK_EQ(w.result, BEAM_OK);
    CHECK_EQ(w.restarts, 0);
    CHECK_EQ(w.nbauds, 1);
    CHECK_EQ(w.bauds[0], 57600);
    CHECK(got_file());
}

// A peer that's busy for 4 of the first 20 I frames, dropping each and
// answering RNR: flow control, so it isn't lossy and the beam carries on.
static void test_busy_peer(void)
{
    setup(0, OBEX_CLASS, 30000);
    w.busy_peer = true;
    CHECK(beam_start(&P->b, 0, "Big.prc", NULL, 30000));
    RUN_UNTIL(w.done, 60000);
    CHECK_EQ(w.result, BEAM_OK);
    CHECK_EQ(w.rnrs, 4);
    CHECK(w.p_i >= BEAM_CHECK_FRAMES);
    CHECK(P->b.checked);
    CHECK_EQ(P->l.i_resent, 0);
    CHECK_EQ(P->l.i_resent_dup, 4);
    CHECK_EQ(w.restarts, 0);
    CHECK_EQ(w.nbauds, 1);
    CHECK(!irlap_lossy_has(&P->l, 0xa1a2a3a4));
    CHECK(got_file());
}

void test_beam(void)
{
    test_send();
    test_no_device();
    test_no_obex();
    test_refused();
    test_lost_and_cancel();
    test_fallback();
    test_fallback_final_put();
    test_fallback_other_device();
    test_fallback_slow_peer();
    test_fallback_silent_peer();
    test_fallback_listed();
    test_busy_peer();
}
