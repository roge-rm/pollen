// SPDX-License-Identifier: GPL-3.0-or-later
// IrLMP, IAS and Tiny TP over a real IrLAP link on a fake wire. First a raw
// primary sends a Palm T|X's own PDUs (its IrLMP connect 80 01 01 00 to
// LSAP 0, IAS queries, Tiny TP) to Pollen's stack and checks the bytes that
// come back. Then our own primary looks up OBEX by IAS and opens Tiny TP,
// and puts a file to Pollen's OBEX server.
#include <stdbool.h>
#include <string.h>
#include "check.h"
#include "irlap.h"
#include "irlmp.h"
#include "ias.h"
#include "tinytp.h"
#include "obex.h"

#define NPKT 16
#define MAX_PDUS 64

typedef struct packet {
    bool used;
    int to;
    uint32_t at;
    size_t n;
    uint8_t b[SIR_ENCODED_MAX(2 + IRLAP_MAX_DATA, 160)];
} packet;

// What a Tiny TP user saw.
typedef struct ttp_log {
    int connects, confirms, discs;
    uint8_t reason;
    uint8_t conn_data[64];
    size_t conn_len;
    int sdus;
    size_t sdu_len[MAX_PDUS];
    uint8_t rx[16384];
    size_t rx_len;
    bool refuse;
} ttp_log;

typedef struct node {
    int id;
    irlap l;
    irlmp m;
    bool raw;            // irlap data is kept as PDUs, not given to irlmp
    uint32_t baud;
    bool link_up;
    int pdus;
    size_t pdu_len[MAX_PDUS];
    uint8_t pdu[MAX_PDUS][256];
    ias_server ias;
    ias_client client;
    tinytp obex, ircomm;
    ttp_log obex_log, ircomm_log;
    int ias_done;
    uint8_t ias_result;
    uint32_t ias_value;
} node;

static struct {
    uint32_t t;
    node n[2];
    packet q[NPKT];
    uint32_t wire_free;
} w;

static node *P = &w.n[0];
static node *S = &w.n[1];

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

static void w_conn_conf(void *u, uint32_t peer, uint32_t baud)
{
    (void)peer; (void)baud;
    node *e = u;
    e->link_up = true;
    irlmp_link_up(&e->m);
}

static void w_data(void *u, const uint8_t *d, size_t n)
{
    node *e = u;
    if (!e->raw) {
        irlmp_lap_data(&e->m, d, n);
        return;
    }
    if (e->pdus < MAX_PDUS) {
        size_t k = n < sizeof(e->pdu[0]) ? n : sizeof(e->pdu[0]);
        memcpy(e->pdu[e->pdus], d, k);
        e->pdu_len[e->pdus++] = n;
    }
}

static void w_disc(void *u, irlap_reason r)
{
    (void)r;
    node *e = u;
    e->link_up = false;
    irlmp_link_down(&e->m);
}

static void w_reset(void *u)
{
    node *e = u;
    irlmp_link_down(&e->m);
    irlmp_link_up(&e->m);
}

static const irlap_ops ops = {
    .send = w_send, .now_ms = w_now, .set_baud = w_baud,
    .connect_confirm = w_conn_conf, .data_indication = w_data, .disconnect_indication = w_disc,
    .reset_indication = w_reset,
};

// --- Tiny TP users that log ---

static bool t_connect(void *u, const uint8_t *d, size_t n, uint8_t *reply, size_t *reply_len)
{
    ttp_log *g = u;
    g->connects++;
    g->conn_len = n < sizeof(g->conn_data) ? n : sizeof(g->conn_data);
    memcpy(g->conn_data, d, g->conn_len);
    if (g->refuse) {
        return false;
    }
    reply[0] = 0xab;
    *reply_len = 1;
    return true;
}

static void t_confirm(void *u, const uint8_t *d, size_t n)
{
    ttp_log *g = u;
    g->confirms++;
    g->conn_len = n < sizeof(g->conn_data) ? n : sizeof(g->conn_data);
    memcpy(g->conn_data, d, g->conn_len);
}

static void t_data(void *u, const uint8_t *d, size_t n)
{
    ttp_log *g = u;
    if (g->sdus < MAX_PDUS) {
        g->sdu_len[g->sdus] = n;
    }
    g->sdus++;
    if (g->rx_len + n <= sizeof(g->rx)) {
        memcpy(g->rx + g->rx_len, d, n);
        g->rx_len += n;
    }
}

static void t_disc(void *u, uint8_t reason)
{
    ttp_log *g = u;
    g->discs++;
    g->reason = reason;
}

static const tinytp_ops ttp_ops = {
    .connect_indication = t_connect, .connect_confirm = t_confirm,
    .data_indication = t_data, .disconnect_indication = t_disc,
};

static void ias_done(void *u, uint8_t result, uint32_t value)
{
    node *e = u;
    e->ias_done++;
    e->ias_result = result;
    e->ias_value = value;
}

// --- World ---

static void add_pollen_services(node *e)
{
    CHECK(ias_server_init(&e->ias, &e->m));
    CHECK(ias_add_string(&e->ias, "Device", "DeviceName", "Pollen"));
    const uint8_t lmp_support[3] = {0x01, 0x00, 0x00};
    CHECK(ias_add_octets(&e->ias, "Device", "IrLMPSupport", lmp_support, 3));
    CHECK(ias_add_integer(&e->ias, "OBEX", "IrDA:TinyTP:LsapSel", 0x02));
    CHECK(ias_add_integer(&e->ias, "IrDA:IrCOMM", "IrDA:TinyTP:LsapSel", 0x03));
    CHECK(tinytp_init(&e->obex, &e->m, 0x02, &ttp_ops, &e->obex_log));
    CHECK(tinytp_init(&e->ircomm, &e->m, 0x03, &ttp_ops, &e->ircomm_log));
}

static void setup(bool raw_primary, uint16_t data_size)
{
    memset(&w, 0, sizeof(w));
    w.t = 100;
    irlap_config pc = {
        .addr = 0xa1a2a3a4, .hints = {0x82, 0x20}, .hint_len = 2, .nickname = "TX",
        .baud_mask = IRLAP_BAUD_SIR_ALL, .min_turn_us = 1000, .idle_poll_ms = 10,
        .data_size = data_size,
    };
    irlap_config sc = {
        .addr = 0xb1b2b3b4, .hints = {0x84, 0x24}, .hint_len = 2, .nickname = "Pollen",
        .baud_mask = IRLAP_BAUD_SIR_ALL, .min_turn_us = 500, .data_size = data_size,
    };
    for (int i = 0; i < 2; i++) {
        w.n[i].id = i;
        irlmp_init(&w.n[i].m, &w.n[i].l);
    }
    P->raw = raw_primary;
    irlap_init(&P->l, &pc, &ops, P);
    irlap_init(&S->l, &sc, &ops, S);
    add_pollen_services(S);
}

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
        for (int i = 0; i < 2; i++) {
            irlap_poll(&w.n[i].l);
            irlmp_poll(&w.n[i].m);
        }
    }
}

#define RUN_UNTIL(cond, ms) do { \
    uint32_t start_ = w.t; \
    while (!(cond) && w.t - start_ < (ms)) run(1); \
} while (0)

static void connect_link(void)
{
    irlap_discovery_request(&P->l);
    RUN_UNTIL(P->l.ndevs > 0 && P->l.state == IRLAP_NDM, 3000);
    CHECK_EQ(P->l.ndevs, 1);
    CHECK(irlap_connect_request(&P->l, 0xb1b2b3b4));
    RUN_UNTIL(P->link_up && S->link_up, 2000);
    CHECK(P->link_up);
    CHECK(S->link_up);
    run(50);
}

// Sends one PDU from the raw primary and waits for the next one back.
static const uint8_t *exchange(const uint8_t *pdu, size_t n, size_t *got)
{
    int before = P->pdus;
    CHECK(irlap_data_request(&P->l, pdu, n));
    RUN_UNTIL(P->pdus > before, 1000);
    CHECK_EQ(P->pdus, before + 1);
    *got = P->pdu_len[before];
    return P->pdu[before];
}

#define EXPECT(got_ptr, got_len, ...) do { \
    static const uint8_t want_[] = {__VA_ARGS__}; \
    CHECK_EQ((got_len), sizeof(want_)); \
    CHECK((got_len) == sizeof(want_) && memcmp((got_ptr), want_, sizeof(want_)) == 0); \
} while (0)

// IAS GetValueByClass from the peer's LSAP 1 to LSAP 0.
static size_t ias_request(uint8_t *out, const char *cls, const char *attr)
{
    size_t cl = strlen(cls), al = strlen(attr);
    out[0] = 0x00;
    out[1] = 0x01;
    out[2] = 0x84;
    out[3] = (uint8_t)cl;
    memcpy(out + 4, cls, cl);
    out[4 + cl] = (uint8_t)al;
    memcpy(out + 5 + cl, attr, al);
    return 5 + cl + al;
}

// --- Tests ---

static void test_tx_ias(void)
{
    setup(true, 0);
    connect_link();
    size_t n;
    const uint8_t *r;

    // The T|X's IrLMP connect to IAS, as captured: confirm with no user data.
    static const uint8_t tx_connect[] = {0x80, 0x01, 0x01, 0x00};
    r = exchange(tx_connect, sizeof(tx_connect), &n);
    EXPECT(r, n, 0x81, 0x00, 0x81, 0x00);
    CHECK(irlmp_connected(&S->m, 0x00));
    CHECK_EQ(S->m.connects, 1);

    uint8_t q[160];
    r = exchange(q, ias_request(q, "Device", "DeviceName"), &n);
    EXPECT(r, n, 0x01, 0x00, 0x84, 0x00, 0x00, 0x01, 0x00, 0x00,
           0x03, 0x00, 0x06, 'P', 'o', 'l', 'l', 'e', 'n');

    r = exchange(q, ias_request(q, "OBEX", "IrDA:TinyTP:LsapSel"), &n);
    EXPECT(r, n, 0x01, 0x00, 0x84, 0x00, 0x00, 0x01, 0x00, 0x01, 0x01, 0x00, 0x00, 0x00, 0x02);

    r = exchange(q, ias_request(q, "IrDA:IrCOMM", "IrDA:TinyTP:LsapSel"), &n);
    EXPECT(r, n, 0x01, 0x00, 0x84, 0x00, 0x00, 0x01, 0x00, 0x02, 0x01, 0x00, 0x00, 0x00, 0x03);

    r = exchange(q, ias_request(q, "Device", "IrLMPSupport"), &n);
    EXPECT(r, n, 0x01, 0x00, 0x84, 0x00, 0x00, 0x01, 0x00, 0x00, 0x02, 0x00, 0x03, 0x01, 0x00, 0x00);

    r = exchange(q, ias_request(q, "IrLPT", "IrDA:IrLMP:LsapSel"), &n);
    EXPECT(r, n, 0x01, 0x00, 0x84, 0x01);
    r = exchange(q, ias_request(q, "OBEX", "IrDA:IrLMP:LsapSel"), &n);
    EXPECT(r, n, 0x01, 0x00, 0x84, 0x02);

    // A request split over two frames, the first not marked last.
    static const uint8_t part1[] = {0x00, 0x01, 0x04, 0x04, 'O', 'B'};
    static const uint8_t part2[] = {0x00, 0x01, 0x84, 'E', 'X', 0x13,
        'I', 'r', 'D', 'A', ':', 'T', 'i', 'n', 'y', 'T', 'P', ':', 'L', 's', 'a', 'p', 'S', 'e', 'l'};
    r = exchange(part1, sizeof(part1), &n);
    EXPECT(r, n, 0x01, 0x00, 0x44);   // ack, send the rest
    r = exchange(part2, sizeof(part2), &n);
    EXPECT(r, n, 0x01, 0x00, 0x84, 0x00, 0x00, 0x01, 0x00, 0x01, 0x01, 0x00, 0x00, 0x00, 0x02);

    // An operation we don't have: GetInfoBaseDetails.
    static const uint8_t other[] = {0x00, 0x01, 0x81};
    r = exchange(other, sizeof(other), &n);
    EXPECT(r, n, 0x01, 0x00, 0x81, 0xff);

    // Requests too short to read get 0xff too.
    static const uint8_t empty[] = {0x00, 0x01, 0x84};
    r = exchange(empty, sizeof(empty), &n);
    EXPECT(r, n, 0x01, 0x00, 0x84, 0xff);
    static const uint8_t cut[] = {0x00, 0x01, 0x84, 0x05, 'O'};
    r = exchange(cut, sizeof(cut), &n);
    EXPECT(r, n, 0x01, 0x00, 0x84, 0xff);

    CHECK_EQ(S->ias.nqueries, 7);
    const ias_query *k = ias_server_query(&S->ias, 0);
    CHECK(k && strcmp(k->cls, "Device") == 0 && strcmp(k->name, "DeviceName") == 0);
    k = ias_server_query(&S->ias, 4);
    CHECK(k && strcmp(k->cls, "IrLPT") == 0 && k->result == IAS_NO_SUCH_CLASS);
    k = ias_server_query(&S->ias, 5);
    CHECK(k && k->result == IAS_NO_SUCH_ATTRIBUTE);

    // The T|X disconnects IAS; data after that is refused with reason 6.
    static const uint8_t disc[] = {0x80, 0x01, 0x02, 0x01};
    CHECK(irlap_data_request(&P->l, disc, sizeof(disc)));
    run(100);
    CHECK(!irlmp_connected(&S->m, 0x00));
    r = exchange(q, ias_request(q, "Device", "DeviceName"), &n);
    EXPECT(r, n, 0x81, 0x00, 0x02, 0x06);

    // Connects to an LSAP nobody has, and access mode.
    static const uint8_t nobody[] = {0x85, 0x11, 0x01, 0x00};
    r = exchange(nobody, sizeof(nobody), &n);
    EXPECT(r, n, 0x91, 0x05, 0x02, 0x08);
    static const uint8_t access[] = {0x80, 0x01, 0x03, 0x01};
    r = exchange(access, sizeof(access), &n);
    EXPECT(r, n, 0x81, 0x00, 0x83, 0x01, 0x00);
}

static void test_tx_tinytp(void)
{
    setup(true, 64);
    connect_link();
    CHECK_EQ(irlmp_max_data(&S->m), 62);
    size_t n;
    const uint8_t *r;

    // Tiny TP connect to OBEX from LSAP 0x11 with 1 credit, MaxSduSize 1024
    // and one byte of user data.
    static const uint8_t conn[] = {0x82, 0x11, 0x01, 0x00, 0x81, 0x04, 0x01, 0x02, 0x04, 0x00, 0x5a};
    r = exchange(conn, sizeof(conn), &n);
    EXPECT(r, n, 0x91, 0x02, 0x81, 0x00, 0x07, 0xab);
    CHECK_EQ(S->obex_log.connects, 1);
    CHECK_EQ(S->obex_log.conn_len, 1);
    CHECK_EQ(S->obex_log.conn_data[0], 0x5a);
    CHECK_EQ(S->obex.send_credit, 1);
    CHECK_EQ(S->obex.peer_max_sdu, 1024);
    CHECK_EQ(tinytp_max_sdu(&S->obex), 1024);

    // One SDU in one PDU, no credit back yet (7 given, 6 left).
    static const uint8_t d1[] = {0x02, 0x11, 0x00, 0x80, 0x00, 0x07};
    CHECK(irlap_data_request(&P->l, d1, sizeof(d1)));
    RUN_UNTIL(S->obex_log.sdus == 1, 500);
    CHECK_EQ(S->obex_log.sdu_len[0], 3);
    CHECK(memcmp(S->obex_log.rx, d1 + 3, 3) == 0);
    CHECK_EQ(S->obex.remote_credit, 6);
    CHECK_EQ(S->obex.free_credit, 1);

    // A segmented SDU: two with the M bit, then the last.
    int before = P->pdus;
    uint8_t seg[64];
    for (int i = 0; i < 3; i++) {
        seg[0] = 0x02;
        seg[1] = 0x11;
        seg[2] = i < 2 ? 0x80 : 0x00;
        memset(seg + 3, 'a' + i, 50);
        CHECK(irlap_data_request(&P->l, seg, 53));
        RUN_UNTIL(irlap_tx_room(&P->l) == IRLAP_TXQ_DEPTH, 500);
    }
    RUN_UNTIL(S->obex_log.sdus == 2, 500);
    CHECK_EQ(S->obex_log.sdus, 2);
    CHECK_EQ(S->obex_log.sdu_len[1], 150);
    CHECK(S->obex_log.rx[3] == 'a' && S->obex_log.rx[53] == 'b' && S->obex_log.rx[152] == 'c');

    // 4 PDUs used of 7: at 3 or fewer left, Pollen sends a dataless credit
    // PDU giving back all 4.
    run(200);
    CHECK_EQ(P->pdus, before + 1);
    EXPECT(P->pdu[before], P->pdu_len[before], 0x11, 0x02, 0x04);
    CHECK_EQ(S->obex.remote_credit, 7);
    CHECK_EQ(S->obex.free_credit, 0);

    // Pollen has 1 credit: of two SDUs only the first goes, segmented to the
    // 61 bytes a PDU holds. Its first segment uses the one credit.
    uint8_t big[100];
    for (int i = 0; i < 100; i++) {
        big[i] = (uint8_t)i;
    }
    CHECK(tinytp_send(&S->obex, big, 100));
    CHECK(tinytp_send(&S->obex, big, 10));
    before = P->pdus;
    run(200);
    CHECK_EQ(P->pdus, before + 1);
    CHECK_EQ(P->pdu_len[before], 2 + 1 + 61);
    CHECK_EQ(P->pdu[before][2], 0x80);   // more to come, no credit given
    CHECK(memcmp(P->pdu[before] + 3, big, 61) == 0);
    CHECK_EQ(S->obex.send_credit, 0);

    // Two credits: the rest of the first SDU, then the second.
    static const uint8_t credit2[] = {0x02, 0x11, 0x02};
    CHECK(irlap_data_request(&P->l, credit2, sizeof(credit2)));
    RUN_UNTIL(P->pdus == before + 3, 500);
    CHECK_EQ(P->pdus, before + 3);
    CHECK_EQ(P->pdu_len[before + 1], 2 + 1 + 39);
    CHECK_EQ(P->pdu[before + 1][2], 0x00);
    CHECK(memcmp(P->pdu[before + 1] + 3, big + 61, 39) == 0);
    CHECK_EQ(P->pdu_len[before + 2], 2 + 1 + 10);
    CHECK_EQ(S->obex.tx_len, 0);
    CHECK_EQ(S->obex.send_credit, 0);
    // Nothing past the peer's MaxSduSize.
    static uint8_t huge[1025];
    CHECK(!tinytp_send(&S->obex, huge, 1025));
    CHECK(tinytp_send(&S->obex, huge, 1024));
    run(500);

    // The T|X goes; the user hears it once.
    static const uint8_t disc[] = {0x82, 0x11, 0x02, 0x01};
    CHECK(irlap_data_request(&P->l, disc, sizeof(disc)));
    RUN_UNTIL(S->obex_log.discs == 1, 500);
    CHECK_EQ(S->obex_log.discs, 1);
    CHECK_EQ(S->obex_log.reason, 0x01);
    CHECK(!tinytp_connected(&S->obex));

    // A connect with no parameters: SDUs can't be segmented to it.
    static const uint8_t conn2[] = {0x82, 0x12, 0x01, 0x00, 0x03};
    r = exchange(conn2, sizeof(conn2), &n);
    EXPECT(r, n, 0x92, 0x02, 0x81, 0x00, 0x07, 0xab);
    CHECK_EQ(tinytp_max_sdu(&S->obex), 61);
    CHECK(!tinytp_send(&S->obex, big, 62));
    before = P->pdus;
    CHECK(tinytp_send(&S->obex, big, 61));
    run(200);
    CHECK_EQ(P->pdus, before + 1);
    CHECK_EQ(P->pdu_len[before], 64);

    // Refused by the user: disconnect with "no client".
    S->ircomm_log.refuse = true;
    static const uint8_t conn3[] = {0x83, 0x13, 0x01, 0x00, 0x01};
    r = exchange(conn3, sizeof(conn3), &n);
    EXPECT(r, n, 0x93, 0x03, 0x02, 0x08);
    CHECK(!tinytp_connected(&S->ircomm));

    // The link goes: the OBEX user hears it.
    irlap_disconnect_request(&P->l);
    RUN_UNTIL(!S->link_up, 2000);
    CHECK_EQ(S->obex_log.discs, 2);
    CHECK_EQ(S->obex_log.reason, IRLMP_LAP_DISCONNECT);
}

static void test_loopback(void)
{
    setup(false, 64);
    CHECK(ias_client_init(&P->client, &P->m, irlmp_free_lsap(&P->m)));
    CHECK_EQ(P->client.lsap, 0x01);
    uint8_t obex_lsap = irlmp_free_lsap(&P->m);
    CHECK_EQ(obex_lsap, 0x02);
    CHECK(tinytp_init(&P->obex, &P->m, obex_lsap, &ttp_ops, &P->obex_log));
    CHECK(!ias_client_query(&P->client, "OBEX", "IrDA:TinyTP:LsapSel", ias_done, P));  // no link
    connect_link();

    CHECK(ias_client_query(&P->client, "OBEX", "IrDA:TinyTP:LsapSel", ias_done, P));
    CHECK(!ias_client_query(&P->client, "OBEX", "IrDA:TinyTP:LsapSel", ias_done, P));  // busy
    RUN_UNTIL(P->ias_done, 1000);
    CHECK_EQ(P->ias_done, 1);
    CHECK_EQ(P->ias_result, IAS_SUCCESS);
    CHECK_EQ(P->ias_value, 0x02);
    uint8_t found_lsap = (uint8_t)P->ias_value;
    run(100);
    CHECK(!irlmp_connected(&P->m, P->client.lsap));
    CHECK(!irlmp_connected(&S->m, 0x00));

    // Unknown class and attribute through the client; strings are skipped.
    CHECK(ias_client_query(&P->client, "Nothing", "IrDA:TinyTP:LsapSel", ias_done, P));
    RUN_UNTIL(P->ias_done == 2, 1000);
    CHECK_EQ(P->ias_result, IAS_NO_SUCH_CLASS);
    CHECK(ias_client_query(&P->client, "OBEX", "Nothing", ias_done, P));
    RUN_UNTIL(P->ias_done == 3, 1000);
    CHECK_EQ(P->ias_result, IAS_NO_SUCH_ATTRIBUTE);
    CHECK(ias_client_query(&P->client, "Device", "DeviceName", ias_done, P));
    RUN_UNTIL(P->ias_done == 4, 1000);
    CHECK_EQ(P->ias_result, IAS_FAILED);
    CHECK_EQ(S->ias.nqueries, 4);

    // Open Tiny TP to the LSAP IAS gave, with user data both ways.
    static const uint8_t hello[] = {0x01, 0x02, 0x03};
    P->obex.offer_max_sdu = true;   // so Pollen's SDUs below are segmented
    CHECK(tinytp_connect_request(&P->obex, found_lsap, hello, 3));
    RUN_UNTIL(P->obex_log.confirms, 1000);
    CHECK_EQ(P->obex_log.confirms, 1);
    CHECK_EQ(S->obex_log.connects, 1);
    CHECK_EQ(S->obex_log.conn_len, 3);
    CHECK(memcmp(S->obex_log.conn_data, hello, 3) == 0);
    CHECK_EQ(P->obex_log.conn_len, 1);
    CHECK_EQ(P->obex_log.conn_data[0], 0xab);
    CHECK_EQ(S->obex.peer_max_sdu, TINYTP_MAX_SDU);
    CHECK_EQ(S->obex.send_credit, TINYTP_INITIAL_CREDIT);
    CHECK_EQ(P->obex.send_credit, TINYTP_INITIAL_CREDIT);
    CHECK_EQ(P->obex.peer_max_sdu, 0);

    // Pollen to the primary: 20 SDUs, some segmented, more than the credit.
    static uint8_t a[8192];
    for (size_t i = 0; i < sizeof(a); i++) {
        a[i] = (uint8_t)(i * 7 + 3);
    }
    size_t sent = 0;
    for (int i = 0; i < 20; i++) {
        size_t len = (size_t)(10 + i * 9);
        CHECK(tinytp_send(&S->obex, a + sent, len));
        sent += len;
    }
    CHECK(S->obex.tx_len > 0);
    // The primary sends its own while that goes on, one PDU each.
    size_t back = 0;
    for (int i = 0; i < 12; i++) {
        size_t len = (size_t)(5 + i * 4);
        RUN_UNTIL(P->obex.tx_len == 0, 1000);
        CHECK(tinytp_send(&P->obex, a + 4000 + back, len));
        back += len;
    }
    RUN_UNTIL(P->obex_log.sdus == 20 && S->obex_log.sdus == 12, 10000);
    CHECK_EQ(P->obex_log.sdus, 20);
    CHECK_EQ(P->obex_log.rx_len, sent);
    CHECK(memcmp(P->obex_log.rx, a, sent) == 0);
    CHECK_EQ(P->obex_log.sdu_len[19], 10 + 19 * 9);
    CHECK_EQ(S->obex_log.sdus, 12);
    CHECK_EQ(S->obex_log.rx_len, back);
    CHECK(memcmp(S->obex_log.rx, a + 4000, back) == 0);
    run(500);
    CHECK_EQ(S->obex.tx_len, 0);
    CHECK_EQ(P->obex.tx_len, 0);

    // Our side closes: Pollen's user hears it, ours doesn't.
    tinytp_disconnect_request(&P->obex, IRLMP_USER_REQUEST);
    RUN_UNTIL(S->obex_log.discs, 1000);
    CHECK_EQ(S->obex_log.discs, 1);
    CHECK_EQ(S->obex_log.reason, IRLMP_USER_REQUEST);
    CHECK_EQ(P->obex_log.discs, 0);

    // A connect to a refused LSAP comes back as a disconnect.
    S->obex_log.refuse = true;
    CHECK(tinytp_connect_request(&P->obex, 0x02, NULL, 0));
    RUN_UNTIL(P->obex_log.discs, 1000);
    CHECK_EQ(P->obex_log.discs, 1);
    CHECK_EQ(P->obex_log.reason, IRLMP_NO_CLIENT);
    CHECK(!tinytp_connected(&P->obex));

    // An IAS query cut off by the link going ends as failed.
    CHECK(ias_client_query(&P->client, "OBEX", "IrDA:TinyTP:LsapSel", ias_done, P));
    irlap_disconnect_request(&P->l);
    RUN_UNTIL(P->ias_done == 5, 2000);
    CHECK_EQ(P->ias_done, 5);
    CHECK_EQ(P->ias_result, IAS_FAILED);
}

// Index of the first PDU the raw primary got from index from on that starts
// with prefix, or -1.
static int find_pdu(int from, const uint8_t *prefix, size_t n)
{
    for (int i = from; i < P->pdus; i++) {
        if (P->pdu_len[i] >= n && memcmp(P->pdu[i], prefix, n) == 0) {
            return i;
        }
    }
    return -1;
}

// A graceful close sends what's queued first.
static void test_close_waits(void)
{
    setup(true, 64);
    connect_link();
    size_t n;
    const uint8_t *r;
    static const uint8_t conn[] = {0x82, 0x11, 0x01, 0x00, 0x01};
    r = exchange(conn, sizeof(conn), &n);
    EXPECT(r, n, 0x91, 0x02, 0x81, 0x00, 0x07, 0xab);

    const uint8_t sdu[10] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    for (int i = 0; i < 3; i++) {
        CHECK(tinytp_send(&S->obex, sdu, sizeof(sdu)));
    }
    int before = P->pdus;
    tinytp_disconnect_request(&S->obex, IRLMP_USER_REQUEST);
    CHECK(S->obex.closing);
    CHECK(!tinytp_connected(&S->obex));
    CHECK(!tinytp_send(&S->obex, sdu, sizeof(sdu)));
    run(200);
    CHECK_EQ(P->pdus, before + 1);   // one credit: one SDU, no disconnect yet
    CHECK(irlmp_connected(&S->m, 0x02));

    static const uint8_t credit[] = {0x02, 0x11, 0x05};
    CHECK(irlap_data_request(&P->l, credit, sizeof(credit)));
    RUN_UNTIL(P->pdus == before + 4, 1000);
    CHECK_EQ(P->pdus, before + 4);
    CHECK_EQ(P->pdu_len[before + 2], 2 + 1 + 10);
    EXPECT(P->pdu[before + 3], P->pdu_len[before + 3], 0x91, 0x02, 0x02, 0x01);
    CHECK(!irlmp_connected(&S->m, 0x02));
    CHECK(!S->obex.closing);
    CHECK_EQ(S->obex_log.discs, 0);
}

// An IAS query while Tiny TP streams still gets its answer.
static void test_ias_during_stream(void)
{
    setup(true, 64);
    connect_link();
    size_t n;
    const uint8_t *r;
    static const uint8_t conn[] = {0x82, 0x11, 0x01, 0x00, 0x64};
    r = exchange(conn, sizeof(conn), &n);
    EXPECT(r, n, 0x91, 0x02, 0x81, 0x00, 0x07, 0xab);

    uint8_t sdu[50];
    memset(sdu, 0x55, sizeof(sdu));
    for (int i = 0; i < 30; i++) {
        CHECK(tinytp_send(&S->obex, sdu, sizeof(sdu)));
    }
    CHECK(S->m.txq_count <= IRLMP_TXQ_DEPTH - 2);
    int before = P->pdus;
    static const uint8_t ias_conn[] = {0x80, 0x01, 0x01, 0x00};
    static const uint8_t confirm[] = {0x81, 0x00, 0x81, 0x00};
    CHECK(irlap_data_request(&P->l, ias_conn, sizeof(ias_conn)));
    RUN_UNTIL(find_pdu(before, confirm, 4) >= 0, 1000);
    CHECK(find_pdu(before, confirm, 4) >= 0);
    uint8_t q[64];
    CHECK(irlap_data_request(&P->l, q, ias_request(q, "OBEX", "IrDA:TinyTP:LsapSel")));
    static const uint8_t answer[] = {0x01, 0x00, 0x84, 0x00};
    RUN_UNTIL(find_pdu(before, answer, 4) >= 0, 1000);
    int at = find_pdu(before, answer, 4);
    CHECK(at >= 0);
    CHECK(S->obex.tx_len > 0);   // the stream was still going
    RUN_UNTIL(S->obex.tx_len == 0, 5000);
    run(500);
    static const uint8_t data_hdr[] = {0x11, 0x02};
    int sdus = 0;
    for (int i = find_pdu(before, data_hdr, 2); i >= 0; i = find_pdu(i + 1, data_hdr, 2)) {
        sdus += P->pdu_len[i] == 53;
    }
    CHECK_EQ(sdus, 30);
}

// Control PDUs held while the queue is full go out later, in order: our
// disconnects and the confirm to a connect.
static void test_control_held(void)
{
    setup(true, 64);
    connect_link();
    size_t n;
    const uint8_t *r;
    static const uint8_t c1[] = {0x82, 0x11, 0x01, 0x00, 0x07};
    static const uint8_t c2[] = {0x83, 0x12, 0x01, 0x00, 0x07};
    r = exchange(c1, sizeof(c1), &n);
    EXPECT(r, n, 0x91, 0x02, 0x81, 0x00, 0x07, 0xab);
    r = exchange(c2, sizeof(c2), &n);
    EXPECT(r, n, 0x92, 0x03, 0x81, 0x00, 0x07, 0xab);

    run(100);   // our confirm acked
    const uint8_t x[5] = {9, 9, 9, 9, 9};
    int filled = 0;
    while (irlmp_data_request(&S->m, 0x02, NULL, 0, x, sizeof(x))) {
        filled++;
    }
    CHECK_EQ(filled, IRLAP_TXQ_DEPTH + IRLMP_TXQ_DEPTH - 1);
    irlmp_disconnect_request(&S->m, 0x02, IRLMP_USER_REQUEST);   // the last slot
    irlmp_disconnect_request(&S->m, 0x03, IRLMP_USER_REQUEST);   // held
    CHECK_EQ(S->m.ctlq_count, 1);
    static const uint8_t c3[] = {0x82, 0x13, 0x01, 0x00, 0x07};
    irlmp_lap_data(&S->m, c3, sizeof(c3));
    CHECK_EQ(S->m.ctlq_count, 2);
    CHECK(irlmp_connected(&S->m, 0x02));
    CHECK_EQ(irlmp_tx_room(&S->m), 0);

    int before = P->pdus;
    RUN_UNTIL(P->pdus == before + filled + 3, 2000);
    CHECK_EQ(P->pdus, before + filled + 3);
    int last = before + filled;
    EXPECT(P->pdu[last], P->pdu_len[last], 0x91, 0x02, 0x02, 0x01);
    EXPECT(P->pdu[last + 1], P->pdu_len[last + 1], 0x92, 0x03, 0x02, 0x01);
    EXPECT(P->pdu[last + 2], P->pdu_len[last + 2], 0x93, 0x02, 0x81, 0x00, 0x07, 0xab);
    CHECK_EQ(S->m.ctlq_count, 0);
}

// A reset SNRM drops the link's queue, so IrLMP and Tiny TP start over.
static void test_reset(void)
{
    setup(true, 64);
    connect_link();
    size_t n;
    const uint8_t *r;
    static const uint8_t conn[] = {0x82, 0x11, 0x01, 0x00, 0x00};
    r = exchange(conn, sizeof(conn), &n);
    EXPECT(r, n, 0x91, 0x02, 0x81, 0x00, 0x07, 0xab);
    const uint8_t sdu[4] = {1, 2, 3, 4};
    CHECK(tinytp_send(&S->obex, sdu, sizeof(sdu)));   // no credit, held

    uint8_t f[2] = {(uint8_t)(S->l.caddr << 1 | 1), 0x93};
    static uint8_t enc[SIR_ENCODED_MAX(2, 10)];
    size_t len = sir_encode(enc, sizeof(enc), 1, f, 2, NULL, 0);
    irlap_rx(&S->l, enc, len);
    CHECK(irlap_connected(&S->l));
    CHECK_EQ(S->obex_log.discs, 1);
    CHECK_EQ(S->obex_log.reason, IRLMP_LAP_DISCONNECT);
    CHECK(!tinytp_connected(&S->obex));
    CHECK_EQ(S->obex.tx_len, 0);
    CHECK_EQ(S->m.txq_count, 0);
}

// Our Tiny TP connect, and a confirm with no Tiny TP byte.
static void test_bad_confirm(void)
{
    setup(true, 64);
    connect_link();
    int before = P->pdus;
    CHECK(tinytp_connect_request(&S->ircomm, 0x05, NULL, 0));
    RUN_UNTIL(P->pdus > before, 1000);
    // Just the credit byte, as a Palm sends it.
    EXPECT(P->pdu[before], P->pdu_len[before], 0x85, 0x03, 0x01, 0x00, 0x07);
    static const uint8_t confirm[] = {0x83, 0x05, 0x81, 0x00};
    size_t n;
    const uint8_t *r = exchange(confirm, sizeof(confirm), &n);
    EXPECT(r, n, 0x85, 0x03, 0x02, 0xff);
    CHECK_EQ(S->ircomm_log.confirms, 0);
    CHECK_EQ(S->ircomm_log.discs, 1);
    CHECK_EQ(S->ircomm_log.reason, 0xff);
    CHECK(!irlmp_connected(&S->m, 0x03));

    // Asked for, MaxSduSize goes as a parameter.
    S->ircomm.offer_max_sdu = true;
    before = P->pdus;
    CHECK(tinytp_connect_request(&S->ircomm, 0x05, NULL, 0));
    RUN_UNTIL(P->pdus > before, 1000);
    EXPECT(P->pdu[before], P->pdu_len[before], 0x85, 0x03, 0x01, 0x00, 0x87, 0x04, 0x01, 0x02, 0x10, 0x00);
}

// --- OBEX over the loopback: Pollen's OBEX server on LSAP 2 ---

typedef struct obex_side {
    obex o;
    tinytp *tp;
    int begins, ends, oks, ready;
    char name[OBEX_MAX_NAME];
    int64_t length;
    uint8_t data[8192];
    size_t data_len;
} obex_side;

static obex_side os;

static bool os_send(void *u, const uint8_t *d, size_t n)
{
    obex_side *s = u;
    return tinytp_send_stream(s->tp, d, n);
}

static int os_begin(void *u, const char *name, const char *type, int64_t length)
{
    (void)type;
    obex_side *s = u;
    s->begins++;
    strcpy(s->name, name);
    s->length = length;
    s->data_len = 0;
    return 0;
}

static void os_data(void *u, const uint8_t *d, size_t n)
{
    obex_side *s = u;
    if (s->data_len + n <= sizeof(s->data)) {
        memcpy(s->data + s->data_len, d, n);
        s->data_len += n;
    }
}

static void os_end(void *u, bool ok)
{
    obex_side *s = u;
    s->ends++;
    s->oks += ok;
}

static int os_ready(void *u)
{
    return ((obex_side *)u)->ready;
}

static const obex_ops os_obex_ops = {
    .send = os_send, .put_begin = os_begin, .put_data = os_data, .put_end = os_end,
    .put_ready = os_ready,
};

static bool os_connect(void *u, const uint8_t *d, size_t n, uint8_t *reply, size_t *reply_len)
{
    (void)d; (void)n; (void)reply;
    obex_reset(&((obex_side *)u)->o);
    *reply_len = 0;
    return true;
}

static void os_rx(void *u, const uint8_t *d, size_t n)
{
    obex_rx(&((obex_side *)u)->o, d, n);
}

static void os_disc(void *u, uint8_t reason)
{
    (void)reason;
    obex_reset(&((obex_side *)u)->o);
}

// Runs after each PDU and each poll: a held reply goes once there's room.
static void os_pump(void *u)
{
    obex_resume(&((obex_side *)u)->o);
}

static const tinytp_ops os_tp_ops = {
    .connect_indication = os_connect, .data_indication = os_rx,
    .disconnect_indication = os_disc, .pump = os_pump,
};

// The primary sends one OBEX packet once its Tiny TP queue is empty.
static void client_send(const uint8_t *p, size_t n)
{
    RUN_UNTIL(tinytp_tx_free(&P->obex) == TINYTP_TX_BUF, 2000);
    CHECK(tinytp_send_stream(&P->obex, p, n));
}

static void put_packet(uint8_t *b, size_t *n, uint8_t op, uint8_t hi, const uint8_t *body, size_t len)
{
    size_t i = *n ? *n : 3;
    b[0] = op;
    b[i] = hi;
    b[i + 1] = (uint8_t)((len + 3) >> 8);
    b[i + 2] = (uint8_t)(len + 3);
    memcpy(b + i + 3, body, len);
    i += 3 + len;
    b[1] = (uint8_t)(i >> 8);
    b[2] = (uint8_t)i;
    *n = i;
}

static void test_obex_loopback(void)
{
    setup(false, 64);
    memset(&os, 0, sizeof(os));
    irlmp_unbind(&S->m, 0x02);
    os.tp = &S->obex;
    obex_init(&os.o, &os_obex_ops, &os);
    CHECK(tinytp_init(&S->obex, &S->m, 0x02, &os_tp_ops, &os));
    CHECK(tinytp_init(&P->obex, &P->m, 0x11, &ttp_ops, &P->obex_log));
    connect_link();
    CHECK(tinytp_connect_request(&P->obex, 0x02, NULL, 0));
    RUN_UNTIL(P->obex_log.confirms, 1000);
    CHECK_EQ(P->obex_log.confirms, 1);
    // Pollen gave no MaxSduSize, so packets go as 61-byte SDUs, no SAR.
    CHECK_EQ(tinytp_max_sdu(&P->obex), 61);

    static const uint8_t conn[] = {0x80, 0x00, 0x07, 0x10, 0x00, 0x0f, 0xfa};
    client_send(conn, sizeof(conn));
    RUN_UNTIL(P->obex_log.rx_len >= 7, 2000);
    static const uint8_t conn_reply[] = {0xa0, 0x00, 0x07, 0x10, 0x00, 0x10, 0x00};
    CHECK_EQ(P->obex_log.rx_len, 7);
    CHECK(memcmp(P->obex_log.rx, conn_reply, 7) == 0);
    CHECK(os.o.connected);

    static uint8_t file[5000];
    for (size_t i = 0; i < sizeof(file); i++) {
        file[i] = (uint8_t)(i * 31 + 7);
    }
    static uint8_t b[4096];
    // First packet: Name "Memo.txt", Length, then 1500 bytes of body.
    static const uint8_t name[] = {0x01, 0x00, 0x15, 0, 'M', 0, 'e', 0, 'm', 0, 'o', 0, '.',
                                   0, 't', 0, 'x', 0, 't', 0, 0};
    memcpy(b + 3, name, sizeof(name));
    size_t n = 3 + sizeof(name);
    b[n] = OBEX_HI_LENGTH;
    b[n + 1] = 0;
    b[n + 2] = 0;
    b[n + 3] = sizeof(file) >> 8;
    b[n + 4] = sizeof(file) & 0xff;
    n += 5;
    put_packet(b, &n, OBEX_OP_PUT, OBEX_HI_BODY, file, 1500);
    client_send(b, n);
    RUN_UNTIL(P->obex_log.rx_len >= 10, 3000);
    CHECK_EQ(P->obex_log.rx_len, 10);
    CHECK_EQ(P->obex_log.rx[7], OBEX_RSP_CONTINUE);
    CHECK_EQ(os.begins, 1);
    CHECK(strcmp(os.name, "Memo.txt") == 0);
    CHECK_EQ(os.length, 5000);

    // Second packet: storage is behind, so the Continue is held.
    os.ready = OBEX_WAIT;
    n = 0;
    put_packet(b, &n, OBEX_OP_PUT, OBEX_HI_BODY, file + 1500, 1500);
    client_send(b, n);
    run(2000);
    CHECK_EQ(os.data_len, 3000);
    CHECK_EQ(P->obex_log.rx_len, 10);
    CHECK(P->link_up);
    os.ready = 0;
    RUN_UNTIL(P->obex_log.rx_len >= 13, 1000);
    CHECK_EQ(P->obex_log.rx_len, 13);
    CHECK_EQ(P->obex_log.rx[10], OBEX_RSP_CONTINUE);

    // Last packet with End-of-Body.
    n = 0;
    put_packet(b, &n, OBEX_OP_PUT | OBEX_FINAL, OBEX_HI_END_OF_BODY, file + 3000, 2000);
    client_send(b, n);
    RUN_UNTIL(P->obex_log.rx_len >= 16, 3000);
    CHECK_EQ(P->obex_log.rx_len, 16);
    CHECK_EQ(P->obex_log.rx[13], OBEX_RSP_SUCCESS);
    CHECK_EQ(os.ends, 1);
    CHECK_EQ(os.oks, 1);
    CHECK_EQ(os.data_len, sizeof(file));
    CHECK(memcmp(os.data, file, sizeof(file)) == 0);

    static const uint8_t disc[] = {0x81, 0x00, 0x03};
    client_send(disc, sizeof(disc));
    RUN_UNTIL(P->obex_log.rx_len >= 19, 2000);
    CHECK_EQ(P->obex_log.rx[16], OBEX_RSP_SUCCESS);
    CHECK(!os.o.connected);

    // A Put cut off by the link going ends as failed.
    n = 0;
    put_packet(b, &n, OBEX_OP_PUT, OBEX_HI_BODY, file, 100);
    client_send(b, n);
    RUN_UNTIL(P->obex_log.rx_len >= 22, 2000);
    CHECK_EQ(os.begins, 2);
    irlap_disconnect_request(&P->l);
    RUN_UNTIL(!S->link_up, 2000);
    CHECK_EQ(os.ends, 2);
    CHECK_EQ(os.oks, 1);
    CHECK_EQ(os.o.put, OBEX_PUT_IDLE);
}

void test_lmp(void)
{
    test_close_waits();
    test_ias_during_stream();
    test_control_held();
    test_reset();
    test_bad_confirm();
    test_tx_ias();
    test_tx_tinytp();
    test_loopback();
    test_obex_loopback();
}
