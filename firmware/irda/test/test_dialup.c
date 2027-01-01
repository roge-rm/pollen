// SPDX-License-Identifier: GPL-3.0-or-later
// IrCOMM and dial-up over a real IrLAP link on a fake wire. A raw primary
// plays the PDA: it looks up IrCOMM in IAS, opens Tiny TP on LSAP 3 with
// IrCOMM control parameters, types AT commands, dials and sends PPP bytes,
// and the bytes Pollen sends back are checked. Also direct mode (0x7e and
// CLIENT) and 3-wire raw on LSAP 4.
#include <stdbool.h>
#include <string.h>
#include "check.h"
#include "irlap.h"
#include "irlmp.h"
#include "ias.h"
#include "dialup.h"

#define NPKT 16
#define MAX_PDUS 256
#define COOKED 0x03
#define RAW    0x04
#define PDA    0x12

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
    // Pollen's side.
    ias_server ias;
    dialup d;
    // What the PPP stand-in saw.
    int ppp_starts, ppp_stops;
    // The owner's dial hook: whether it holds, what it was given, and the
    // data call's bytes.
    bool hold;
    bool full;
    int dials;
    char dialled[64];
    int data_stops;
    uint8_t data_rx[256];
    size_t data_rx_len;
    uint8_t ppp_rx[512];
    size_t ppp_rx_len;
    // Events, and the last of each kind.
    int events[16];
    int last_code[16];
    char last_text[16][64];
    // The PDA's view: serial bytes and the last DCE line settings.
    int seen;          // PDUs from Pollen looked at
    char text[2048];
    size_t text_len;
    int dce_count;
    uint8_t dce;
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
    (void)r;
    node *e = u;
    e->link_up = false;
    if (e == S) {
        irlmp_link_down(&e->m);
    }
}

static const irlap_ops ops = {
    .send = w_send, .now_ms = w_now, .set_baud = w_baud,
    .connect_confirm = w_conn_conf, .data_indication = w_data, .disconnect_indication = w_disc,
};

// --- Pollen's dial-up owner ---

static uint32_t d_now(void *u) { (void)u; return w.t; }
static void d_start(void *u) { (void)u; w.ppp_starts++; }
static void d_stop(void *u) { (void)u; w.ppp_stops++; }

static void d_rx(void *u, const uint8_t *data, size_t n)
{
    (void)u;
    if (w.ppp_rx_len + n <= sizeof(w.ppp_rx)) {
        memcpy(w.ppp_rx + w.ppp_rx_len, data, n);
        w.ppp_rx_len += n;
    }
}

static void d_event(void *u, dialup_event ev, int code, const char *text)
{
    (void)u;
    w.events[ev]++;
    w.last_code[ev] = code;
    snprintf(w.last_text[ev], sizeof(w.last_text[ev]), "%s", text ? text : "");
}

static const dialup_ops d_ops = {
    .now_ms = d_now, .ppp_start = d_start, .ppp_rx = d_rx, .ppp_stop = d_stop, .event = d_event,
};

static bool d_dial(void *u, const char *number)
{
    (void)u;
    w.dials++;
    snprintf(w.dialled, sizeof(w.dialled), "%s", number);
    return w.hold;
}

static void d_data_rx(void *u, const uint8_t *data, size_t n)
{
    (void)u;
    if (w.data_rx_len + n <= sizeof(w.data_rx)) {
        memcpy(w.data_rx + w.data_rx_len, data, n);
        w.data_rx_len += n;
    }
}

static void d_data_stop(void *u) { (void)u; w.data_stops++; }
static bool d_data_full(void *u) { (void)u; return w.full; }

static const dialup_ops d_ops_held = {
    .now_ms = d_now, .ppp_start = d_start, .ppp_rx = d_rx, .ppp_stop = d_stop, .event = d_event,
    .dial = d_dial, .data_rx = d_data_rx, .data_stop = d_data_stop, .data_full = d_data_full,
};

// --- World ---

static void setup_with(const dialup_ops *dops);

static void setup(void)
{
    setup_with(&d_ops);
}

static void setup_with(const dialup_ops *dops)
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
    CHECK(ias_add_string(&w.ias, "Device", "DeviceName", "Pollen"));
    CHECK(dialup_init(&w.d, &S->m, &w.ias, COOKED, RAW, dops, NULL));
}

// Gathers what Pollen sent the PDA on IrCOMM: serial bytes into w.text and
// DCE line settings into w.dce.
static void collect(void)
{
    for (; w.seen < P->pdus; w.seen++) {
        const uint8_t *p = P->pdu[w.seen];
        size_t n = P->pdu_len[w.seen];
        if (n < 3 || p[0] != PDA) {
            continue;
        }
        const uint8_t *data;
        size_t len;
        if (p[1] == RAW) {
            data = p + 2;
            len = n - 2;
        } else if (p[1] == COOKED && n > 3) {
            // LSAPs, Tiny TP byte, then the control length and parameters.
            size_t clen = p[3];
            for (size_t i = 4; i + 2 < 4 + clen && i + 2 < n; i += 2 + p[i + 1]) {
                if (p[i] == 0x21 && p[i + 1] == 1) {
                    w.dce = p[i + 2];
                    w.dce_count++;
                }
            }
            data = p + 4 + clen;
            len = n > 4 + clen ? n - 4 - clen : 0;
        } else {
            continue;
        }
        for (size_t i = 0; i < len && w.text_len < sizeof(w.text) - 1; i++) {
            w.text[w.text_len++] = (char)data[i];
        }
    }
    w.text[w.text_len] = 0;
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
        irlap_poll(&P->l);
        irlap_poll(&S->l);
        irlmp_poll(&S->m);
        dialup_poll(&w.d);
    }
    collect();
}

// The serial text since the last call, then forgets it.
static const char *got(void)
{
    static char buf[2048];
    memcpy(buf, w.text, w.text_len + 1);
    w.text_len = 0;
    w.text[0] = 0;
    return buf;
}

#define TEXT(want) do { \
    const char *got_ = got(); \
    check_count++; \
    if (strcmp(got_, (want)) != 0) { \
        check_failures++; \
        fprintf(stderr, "%s:%d: PDA got \"%s\", want \"%s\"\n", __FILE__, __LINE__, got_, (want)); \
    } \
} while (0)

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

// The last PDU Pollen sent.
static void expect_last(const uint8_t *want, size_t n)
{
    CHECK(P->pdus > 0);
    if (P->pdus > 0) {
        CHECK_EQ(P->pdu_len[P->pdus - 1], n);
        CHECK(memcmp(P->pdu[P->pdus - 1], want, n) == 0);
    }
}

// An IrCOMM SDU from the PDA: control parameters, then serial data. Each
// PDU gives Pollen one more credit.
static void pda_sdu(const uint8_t *params, size_t pn, const char *data, size_t dn)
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

static void pda_type(const char *s)
{
    pda_sdu(NULL, 0, s, strlen(s));
}

// Tiny TP connect to IrCOMM with 9-wire cooked asked for, as Palm OS does.
static void open_ircomm(void)
{
    static const uint8_t conn[] = {0x80 | COOKED, PDA, 0x01, 0x00, 0x7f, 0x03, 0x00, 0x01, 0x04};
    CHECK(irlap_data_request(&P->l, conn, sizeof(conn)));
    for (int i = 0; i < 500 && w.dce_count == 0; i++) {
        run(1);
    }
    CHECK_EQ(w.d.comm.mode, IRCOMM_COOKED);
    CHECK_EQ(w.d.comm.service_type, IRCOMM_9WIRE);
    CHECK_EQ(w.events[DIALUP_EV_OPEN], 1);
    // DTR and RTS on, with their deltas.
    static const uint8_t dte[] = {0x20, 0x01, 0x0f};
    pda_sdu(dte, sizeof(dte), NULL, 0);
}

static void dial(void)
{
    pda_type("ATDT5551234\r");
    run(3800);
    CHECK_EQ(w.d.mdm.state, MODEM_ONLINE);
}

static uint32_t ias_int(const char *cls, const char *attr, uint8_t *type)
{
    uint8_t q[80];
    size_t cl = strlen(cls), al = strlen(attr);
    q[0] = 0x00;
    q[1] = 0x01;
    q[2] = 0x84;
    q[3] = (uint8_t)cl;
    memcpy(q + 4, cls, cl);
    q[4 + cl] = (uint8_t)al;
    memcpy(q + 5 + cl, attr, al);
    pda_pdu(q, 5 + cl + al);
    const uint8_t *r = P->pdu[P->pdus - 1];
    *type = r[8];
    return (uint32_t)r[9] << 24 | (uint32_t)r[10] << 16 | (uint32_t)r[11] << 8 | r[12];
}

// --- Tests ---

static void test_ias(void)
{
    setup();
    connect_link();
    static const uint8_t ias_connect[] = {0x80, 0x01, 0x01, 0x00};
    pda_pdu(ias_connect, sizeof(ias_connect));
    uint8_t type = 0;
    CHECK_EQ(ias_int("IrDA:IrCOMM", "IrDA:TinyTP:LsapSel", &type), COOKED);
    CHECK_EQ(type, 1);
    CHECK_EQ(ias_int("IrDA:IrCOMM", "IrDA:IrLMP:LsapSel", &type), RAW);
    CHECK_EQ(type, 1);
    // Parameters: octets, 9-wire, 3-wire and 3-wire raw, a serial port.
    uint8_t q[80];
    static const char cls[] = "IrDA:IrCOMM", attr[] = "Parameters";
    q[0] = 0x00; q[1] = 0x01; q[2] = 0x84; q[3] = sizeof(cls) - 1;
    memcpy(q + 4, cls, sizeof(cls) - 1);
    q[3 + sizeof(cls)] = sizeof(attr) - 1;
    memcpy(q + 4 + sizeof(cls), attr, sizeof(attr) - 1);
    pda_pdu(q, 3 + sizeof(cls) + sizeof(attr));
    static const uint8_t want[] = {0x01, 0x00, 0x84, 0x00, 0x00, 0x01, 0x00, 0x01,
                                   0x02, 0x00, 0x06, 0x00, 0x01, 0x07, 0x01, 0x01, 0x01};
    expect_last(want, sizeof(want));
}

static void test_cooked(void)
{
    setup();
    connect_link();
    static const uint8_t conn[] = {0x80 | COOKED, PDA, 0x01, 0x00, 0x7f, 0x03, 0x00, 0x01, 0x04};
    pda_pdu(conn, sizeof(conn));
    // Accepted with credit 7 and no parameters, then the DCE lines: CTS and
    // DSR on, no CD.
    static const uint8_t confirm[] = {0x80 | PDA, COOKED, 0x81, 0x00, 0x07};
    CHECK_EQ(P->pdu_len[0], sizeof(confirm));
    CHECK(memcmp(P->pdu[0], confirm, sizeof(confirm)) == 0);
    static const uint8_t lines[] = {PDA, COOKED, 0x00, 0x03, 0x21, 0x01, 0x30};
    CHECK_EQ(P->pdu_len[1], sizeof(lines));
    CHECK(memcmp(P->pdu[1], lines, sizeof(lines)) == 0);
    CHECK_EQ(w.d.mdm.state, MODEM_COMMAND);
    CHECK_EQ(w.events[DIALUP_EV_OPEN], 1);
    CHECK_EQ(w.last_code[DIALUP_EV_OPEN], IRCOMM_COOKED);

    // DTR off then on reaches the modem.
    static const uint8_t dtr_off[] = {0x20, 0x01, 0x09};   // delta DTR, RTS on
    pda_sdu(dtr_off, sizeof(dtr_off), NULL, 0);
    CHECK(!w.d.mdm.dtr);
    CHECK(!w.d.comm.dtr);
    CHECK(w.d.comm.rts);
    static const uint8_t dtr_on[] = {0x20, 0x01, 0x0f};
    pda_sdu(dtr_on, sizeof(dtr_on), NULL, 0);
    CHECK(w.d.mdm.dtr);

    // A poll gets the lines back.
    int before = w.dce_count;
    static const uint8_t poll[] = {0x22, 0x00};
    pda_sdu(poll, sizeof(poll), NULL, 0);
    CHECK_EQ(w.dce_count, before + 1);
    CHECK_EQ(w.dce, 0x30);

    // Serial data with parameters in the same SDU.
    pda_sdu(dtr_on, sizeof(dtr_on), "AT\r", 3);
    TEXT("AT\r\r\nOK\r\n");
    CHECK_EQ(w.events[DIALUP_EV_COMMAND], 1);
    CHECK_EQ(w.last_code[DIALUP_EV_RESULT], MODEM_OK);
    CHECK(strcmp(w.last_text[DIALUP_EV_RESULT], "OK") == 0);

    // More text than one SDU holds comes in several, in order.
    pda_type("ATI0I3S7?S12?I0\r");
    TEXT("ATI0I3S7?S12?I0\r\r\n115200\r\n\r\nPollen\r\n\r\n050\r\n\r\n050\r\n\r\n115200\r\n\r\nOK\r\n");
    CHECK(w.d.comm.to_guest > 60);

    // The PDA closes IrCOMM: the modem is off.
    static const uint8_t disc[] = {0x80 | COOKED, PDA, 0x02, 0x01};
    pda_pdu(disc, sizeof(disc));
    CHECK_EQ(w.d.comm.mode, IRCOMM_CLOSED);
    CHECK_EQ(w.d.mdm.state, MODEM_OFF);
    CHECK_EQ(w.events[DIALUP_EV_CLOSE], 1);
}

static void test_dial_and_hang_up(void)
{
    setup();
    connect_link();
    open_ircomm();
    pda_type("ATE0\r");
    TEXT("ATE0\r\r\nOK\r\n");
    pda_type("ATDT5551234\r");
    CHECK(strcmp(w.last_text[DIALUP_EV_COMMAND], "DT5551234") == 0);
    run(3500);
    CHECK_EQ(w.d.mdm.state, MODEM_DIALLING);
    TEXT("");
    run(300);
    CHECK_EQ(w.d.mdm.state, MODEM_ONLINE);
    // CONNECT, the CD line up with its delta, then the login prompt.
    TEXT("\r\nCONNECT 115200\r\n\r\n\r\nPollen dial-up\r\n\r\nlogin: ");
    CHECK_EQ(w.dce, 0xb8);
    CHECK_EQ(w.last_code[DIALUP_EV_RESULT], MODEM_CONNECT);
    CHECK_EQ(w.d.phase, DIALUP_LOGIN);
    CHECK_EQ(w.ppp_starts, 0);

    // Nothing typed: the prompt again after 3 s.
    run(3000);
    TEXT("\r\nlogin: ");

    // The first 0x7e skips the prompt: PPP gets it and what follows.
    static const char lcp[] = "\x7e\xff\x7d\x23\xc0\x21\x7e";
    pda_type(lcp);
    CHECK_EQ(w.ppp_starts, 1);
    CHECK_EQ(w.last_code[DIALUP_EV_PPP], 1);
    CHECK_EQ(w.ppp_rx_len, sizeof(lcp) - 1);
    CHECK(memcmp(w.ppp_rx, lcp, sizeof(lcp) - 1) == 0);
    CHECK(dialup_online(&w.d));

    // PPP's bytes go back to the PDA.
    CHECK_EQ(dialup_send(&w.d, (const uint8_t *)"\x7e\x01\x02\x7e", 4), 4);
    run(60);
    TEXT("\x7e\x01\x02\x7e");

    // +++ after the guard time, then ATH: OK, the call ends, CD drops.
    run(1000);
    pda_type("+++");
    run(1100);
    TEXT("\r\nOK\r\n");
    CHECK_EQ(w.d.mdm.state, MODEM_ONLINE_COMMAND);
    // The +++ went to PPP as data meanwhile.
    CHECK_EQ(w.ppp_rx_len, sizeof(lcp) - 1 + 3);
    pda_type("ATH\r");
    TEXT("\r\nOK\r\n");
    CHECK_EQ(w.ppp_stops, 1);
    CHECK_EQ(w.events[DIALUP_EV_HANGUP], 1);
    CHECK_EQ(w.d.mdm.state, MODEM_COMMAND);
    CHECK_EQ(w.dce, 0x38);
    CHECK_EQ(dialup_send(&w.d, (const uint8_t *)"x", 1), 0);

    // Dial again and the far end hangs up: NO CARRIER.
    dial();
    TEXT("\r\nCONNECT 115200\r\n\r\n\r\nPollen dial-up\r\n\r\nlogin: ");
    pda_type("\x7e");
    CHECK_EQ(w.ppp_starts, 2);
    dialup_hang_up(&w.d);
    CHECK_EQ(w.ppp_stops, 1);   // not from inside dialup_hang_up
    run(60);
    TEXT("\r\nNO CARRIER\r\n");
    CHECK_EQ(w.ppp_stops, 2);
    CHECK_EQ(w.d.mdm.state, MODEM_COMMAND);
    CHECK_EQ(w.last_code[DIALUP_EV_RESULT], MODEM_NO_CARRIER);

    // A dial, then the link goes: PPP stops.
    dial();
    pda_type("\x7e");
    CHECK_EQ(w.ppp_starts, 3);
    irlap_disconnect_request(&P->l);
    run(500);
    CHECK(!S->link_up);
    CHECK_EQ(w.ppp_stops, 3);
    CHECK_EQ(w.d.mdm.state, MODEM_OFF);
}

static void test_login(void)
{
    setup();
    connect_link();
    open_ircomm();
    pda_type("ATE0\r");
    dial();
    got();
    // Any login and password, with a backspace, LF ignored.
    pda_type("guest\r\n");
    TEXT("\r\nPassword: ");
    pda_type("pw\bx\r");
    TEXT("\r\nStarting PPP\r\n");
    CHECK_EQ(w.ppp_starts, 1);
    CHECK_EQ(w.last_code[DIALUP_EV_PPP], 0);
    CHECK_EQ(w.ppp_rx_len, 0);
    pda_type("\x7e\xff");
    CHECK_EQ(w.ppp_rx_len, 2);

    // A minute at the prompt with nothing typed hangs up.
    run(1100);
    pda_type("+++");
    run(1100);
    pda_type("ATH\r");
    got();
    CHECK_EQ(w.ppp_stops, 1);
    dial();
    got();
    run(DIALUP_LOGIN_TIMEOUT_MS - 500);
    CHECK_EQ(w.d.mdm.state, MODEM_ONLINE);
    run(600);
    CHECK_EQ(w.d.mdm.state, MODEM_COMMAND);
    const char *t = got();
    size_t tl = strlen(t);
    CHECK(tl >= 14 && strcmp(t + tl - 14, "\r\nNO CARRIER\r\n") == 0);
    CHECK_EQ(w.ppp_starts, 1);
    CHECK_EQ(w.ppp_stops, 1);
}

static void test_direct(void)
{
    setup();
    connect_link();
    open_ircomm();
    got();
    // CLIENT is answered CLIENTSERVER, not echoed, and PPP follows.
    pda_type("CLI");
    TEXT("");
    pda_type("ENT");
    TEXT("CLIENTSERVER");
    CHECK(w.d.direct);
    CHECK_EQ(w.ppp_starts, 1);
    CHECK(strcmp(w.last_text[DIALUP_EV_DIRECT], "CLIENT") == 0);
    CHECK_EQ(w.dce, 0xb8);
    // CLIENT again before the first 0x7e: answered again, not PPP data.
    pda_type("CLIENT");
    TEXT("CLIENTSERVER");
    pda_type("CLI");
    pda_type("ENT");
    TEXT("CLIENTSERVER");
    CHECK_EQ(w.ppp_rx_len, 0);
    CHECK_EQ(w.ppp_starts, 1);
    pda_type("\x7e\xff\x03");
    CHECK_EQ(w.ppp_rx_len, 3);
    // After a 0x7e it's all data.
    pda_type("CLIENT");
    CHECK_EQ(w.ppp_rx_len, 9);
    TEXT("");
    CHECK_EQ(dialup_send(&w.d, (const uint8_t *)"\x7e\x7e", 2), 2);
    run(60);
    TEXT("\x7e\x7e");

    // PPP hangs up: back to an idle modem, CD off.
    dialup_hang_up(&w.d);
    run(60);
    CHECK(!w.d.direct);
    CHECK_EQ(w.ppp_stops, 1);
    CHECK_EQ(w.dce, 0x38);
    pda_type("AT\r");
    TEXT("AT\r\r\nOK\r\n");

    // Something that starts like CLIENT goes to the modem.
    pda_type("CLAT\r");
    TEXT("CLAT\r\r\nOK\r\n");
    CHECK(!w.d.direct);

    // A bare PPP flag on an idle modem: PPP at once.
    pda_type("\x7e\xff\x03\xc0\x21");
    CHECK(w.d.direct);
    CHECK_EQ(w.ppp_starts, 2);
    CHECK(strcmp(w.last_text[DIALUP_EV_DIRECT], "PPP") == 0);
    CHECK_EQ(w.ppp_rx_len, 9 + 5);
    CHECK(memcmp(w.ppp_rx + 9, "\x7e\xff\x03\xc0\x21", 5) == 0);
    TEXT("");

    // The PDA closes IrCOMM: PPP stops.
    static const uint8_t disc[] = {0x80 | COOKED, PDA, 0x02, 0x01};
    pda_pdu(disc, sizeof(disc));
    CHECK_EQ(w.ppp_stops, 2);
    CHECK(!w.d.direct);
}

static void test_raw(void)
{
    setup();
    connect_link();
    static const uint8_t conn[] = {0x80 | RAW, 0x13, 0x01, 0x00};
    pda_pdu(conn, sizeof(conn));
    static const uint8_t confirm[] = {0x80 | 0x13, RAW, 0x81, 0x00};
    expect_last(confirm, sizeof(confirm));
    CHECK_EQ(w.d.comm.mode, IRCOMM_RAW);
    CHECK_EQ(w.d.mdm.state, MODEM_COMMAND);
    // Raw has no credit: holding is IrLAP RNR.
    ircomm_hold(&w.d.comm, true);
    CHECK(S->l.local_busy);
    ircomm_hold(&w.d.comm, false);
    CHECK(!S->l.local_busy);
    static const uint8_t at[] = {RAW, 0x13, 'A', 'T', '\r'};
    pda_pdu(at, sizeof(at));
    static const uint8_t reply[] = {0x13, RAW, 'A', 'T', '\r', '\r', '\n', 'O', 'K', '\r', '\n'};
    expect_last(reply, sizeof(reply));

    // A cooked connect takes the port over.
    static const uint8_t cooked[] = {0x80 | COOKED, PDA, 0x01, 0x00, 0x7f};
    pda_pdu(cooked, sizeof(cooked));
    CHECK_EQ(w.d.comm.mode, IRCOMM_COOKED);
    CHECK(!irlmp_connected(&S->m, RAW));
    CHECK_EQ(w.events[DIALUP_EV_OPEN], 2);
    CHECK_EQ(w.events[DIALUP_EV_CLOSE], 1);
}

// A held dial settled as a data call (a BBS): CONNECT only once settled,
// no prompt, bytes both ways, +++ and ATH, the far end closing.
static void test_data_call(void)
{
    setup_with(&d_ops_held);
    w.hold = true;
    connect_link();
    open_ircomm();
    pda_type("ATE0\r");
    TEXT("ATE0\r\r\nOK\r\n");
    pda_type("ATDT555-1000\r");
    CHECK_EQ(w.dials, 1);
    CHECK(strcmp(w.dialled, "T555-1000") == 0);
    // Rings for as long as it takes.
    run(10000);
    CHECK_EQ(w.d.mdm.state, MODEM_DIALLING);
    TEXT("");
    dialup_dial_done(&w.d, MODEM_CONNECT, true);
    run(60);
    TEXT("\r\nCONNECT 115200\r\n");
    CHECK_EQ(w.d.phase, DIALUP_DATA);
    CHECK_EQ(w.events[DIALUP_EV_DATA], 1);
    CHECK_EQ(w.ppp_starts, 0);
    CHECK_EQ(w.dce, 0xb8);
    CHECK(!dialup_online(&w.d));

    // Both ways, a 0x7e included (no PPP here).
    pda_type("hi\x7e\r");
    CHECK_EQ(w.data_rx_len, 4);
    CHECK(memcmp(w.data_rx, "hi\x7e\r", 4) == 0);
    CHECK_EQ(w.ppp_starts, 0);
    CHECK_EQ(dialup_send_room(&w.d), DIALUP_OUT_BUF);
    CHECK_EQ(dialup_send(&w.d, (const uint8_t *)"Welcome\r\n", 9), 9);
    run(60);
    TEXT("Welcome\r\n");

    // The owner is full: Tiny TP credit is kept back, but what the PDA had
    // credit for still arrives.
    w.full = true;
    run(20);
    CHECK(w.d.comm.held);
    CHECK(w.d.comm.tp.hold);
    unsigned credit = w.d.comm.tp.remote_credit;
    CHECK(credit >= 3);
    pda_type("abc");
    pda_type("def");
    CHECK_EQ(dialup_send(&w.d, (const uint8_t *)"!", 1), 1);   // a PDU that could carry credit
    pda_type("ghi");
    run(100);
    TEXT("!");
    CHECK_EQ(w.d.comm.tp.remote_credit, credit - 3);
    CHECK(w.d.comm.tp.free_credit >= 3);
    CHECK_EQ(w.data_rx_len, 13);
    CHECK(memcmp(w.data_rx + 4, "abcdefghi", 9) == 0);
    // Room again: the credit goes back with the next PDU, or in an update
    // once the PDA runs low.
    w.full = false;
    run(20);
    CHECK(!w.d.comm.held);
    CHECK(!w.d.comm.tp.hold);
    CHECK_EQ(dialup_send(&w.d, (const uint8_t *)"!", 1), 1);
    run(100);
    TEXT("!");
    CHECK_EQ(w.d.comm.tp.free_credit, 0);
    CHECK(w.d.comm.tp.remote_credit > credit - 3);

    // +++ and ATH: the call ends and data_stop comes.
    run(1000);
    pda_type("+++");
    run(1100);
    TEXT("\r\nOK\r\n");
    CHECK_EQ(w.data_stops, 0);
    pda_type("ATH\r");
    TEXT("\r\nOK\r\n");
    CHECK_EQ(w.data_stops, 1);
    CHECK_EQ(w.d.phase, DIALUP_IDLE);
    CHECK_EQ(w.events[DIALUP_EV_HANGUP], 1);
    CHECK_EQ(dialup_send(&w.d, (const uint8_t *)"x", 1), 0);
    // A late settle is ignored.
    dialup_dial_done(&w.d, MODEM_CONNECT, true);
    run(100);
    CHECK_EQ(w.d.mdm.state, MODEM_COMMAND);

    // The far end closes: NO CARRIER, then data_stop from the poll.
    pda_type("ATDT bbs.example.com:23\r");
    CHECK(strcmp(w.dialled, "T bbs.example.com:23") == 0);
    dialup_dial_done(&w.d, MODEM_CONNECT, true);
    // A hang-up before CONNECT is ignored, so bbs.c waits for DIALUP_DATA.
    dialup_hang_up(&w.d);
    CHECK(w.d.phase != DIALUP_DOWN);
    // CONNECT waits for the handshake time from the dial.
    run(500);
    TEXT("");
    run(600);
    TEXT("\r\nCONNECT 115200\r\n");
    dialup_hang_up(&w.d);
    CHECK_EQ(w.data_stops, 1);   // not from inside dialup_hang_up
    run(60);
    TEXT("\r\nNO CARRIER\r\n");
    CHECK_EQ(w.data_stops, 2);
    CHECK_EQ(w.d.mdm.state, MODEM_COMMAND);

    // DL redials; an L that starts a host doesn't.
    pda_type("ATD localhost\r");
    CHECK(strcmp(w.dialled, "localhost") == 0);
    dialup_dial_done(&w.d, MODEM_NO_CARRIER, false);
    run(60);
    TEXT("\r\nNO CARRIER\r\n");
    pda_type("ATDL\r");
    CHECK(strcmp(w.dialled, "localhost") == 0);
    dialup_dial_done(&w.d, MODEM_NO_CARRIER, false);
    run(60);
    TEXT("\r\nNO CARRIER\r\n");
    CHECK_EQ(w.data_stops, 2);

    // A data call, then the link goes: data_stop.
    pda_type("ATDT1\r");
    dialup_dial_done(&w.d, MODEM_CONNECT, true);
    run(1100);
    CHECK_EQ(w.d.phase, DIALUP_DATA);
    irlap_disconnect_request(&P->l);
    run(500);
    CHECK_EQ(w.data_stops, 3);
    CHECK_EQ(w.d.mdm.state, MODEM_OFF);
}

// Held dials that don't become data calls.
static void test_held_dial(void)
{
    setup_with(&d_ops_held);
    w.hold = true;
    connect_link();
    open_ircomm();
    pda_type("ATE0\r");
    got();

    // Refused: BUSY (X4) or NO CARRIER, and no data_stop owed.
    pda_type("ATDT5551000\r");
    dialup_dial_done(&w.d, MODEM_BUSY, false);
    run(60);
    TEXT("\r\nBUSY\r\n");
    pda_type("ATDT5551000\r");
    dialup_dial_done(&w.d, MODEM_NO_CARRIER, false);
    run(60);
    TEXT("\r\nNO CARRIER\r\n");
    CHECK_EQ(w.data_stops, 0);
    // X0 can't hear busy.
    pda_type("ATX0\r");
    got();
    pda_type("ATDT5551000\r");
    dialup_dial_done(&w.d, MODEM_BUSY, false);
    run(60);
    TEXT("\r\nNO CARRIER\r\n");
    pda_type("ATX4\r");
    got();

    // Settled as PPP: the prompt, as for any number.
    pda_type("ATDT5551234\r");
    dialup_dial_done(&w.d, MODEM_CONNECT, false);
    run(1100);
    TEXT("\r\nCONNECT 115200\r\n\r\n\r\nPollen dial-up\r\n\r\nlogin: ");
    CHECK_EQ(w.d.phase, DIALUP_LOGIN);
    pda_type("\x7e");
    CHECK_EQ(w.ppp_starts, 1);
    dialup_hang_up(&w.d);
    run(60);
    TEXT("\r\nNO CARRIER\r\n");
    CHECK_EQ(w.ppp_stops, 1);
    CHECK_EQ(w.data_stops, 0);

    // Given up by a key while held: NO CARRIER and data_stop.
    pda_type("ATDT5551000\r");
    run(500);
    pda_type("x");
    TEXT("\r\nNO CARRIER\r\n");
    CHECK_EQ(w.data_stops, 1);
    dialup_dial_done(&w.d, MODEM_CONNECT, true);
    run(1100);
    CHECK_EQ(w.d.mdm.state, MODEM_COMMAND);
    TEXT("");

    // Given up after it was settled, before CONNECT: data_stop all the same.
    pda_type("ATDT5551000\r");
    dialup_dial_done(&w.d, MODEM_CONNECT, true);
    pda_type("x");
    TEXT("\r\nNO CARRIER\r\n");
    CHECK_EQ(w.data_stops, 2);

    // Nothing settles it: NO CARRIER after S7 (50 s).
    pda_type("ATDT5551000\r");
    run(49000);
    CHECK_EQ(w.d.mdm.state, MODEM_DIALLING);
    run(1100);
    TEXT("\r\nNO CARRIER\r\n");
    CHECK_EQ(w.data_stops, 3);

    // Not held: PPP as before.
    w.hold = false;
    pda_type("ATDT5551234\r");
    run(3800);
    TEXT("\r\nCONNECT 115200\r\n\r\n\r\nPollen dial-up\r\n\r\nlogin: ");
    CHECK_EQ(w.data_stops, 3);
}

// A dial-up link listed as lossy within its first DIALUP_LOSSY_EARLY_FRAMES
// I frames is hung up at once, so the PDA dials again slower. Later ones,
// and links with IrCOMM not open, carry on.
static void test_lossy_drop(void)
{
    setup();
    connect_link();
    CHECK(!dialup_link_lossy(&w.d, 20));   // no IrCOMM yet
    open_ircomm();
    dial();
    CHECK(dialup_link_lossy(&w.d, 30));
    CHECK(S->link_up);                     // not from inside the callback
    run(300);
    CHECK(!S->link_up);
    CHECK(!P->link_up);
    CHECK_EQ(S->l.state, IRLAP_NDM);
    CHECK_EQ(w.events[DIALUP_EV_LOSSY_DROP], 1);
    CHECK_EQ(w.last_code[DIALUP_EV_LOSSY_DROP], 30);
    CHECK_EQ(w.ppp_stops, w.ppp_starts);

    setup();
    connect_link();
    open_ircomm();
    dial();
    CHECK(dialup_link_lossy(&w.d, DIALUP_LOSSY_EARLY_FRAMES));
    run(300);
    CHECK(!S->link_up);

    // A claim that comes before the hang-up may still take the link.
    setup();
    connect_link();
    open_ircomm();
    CHECK(dialup_link_lossy(&w.d, 30));
    dialup_set_sync(&w.d, DIALUP_SYNC_PALM, 1);
    dialup_poll(&w.d);
    dialup_set_sync(&w.d, DIALUP_SYNC_NONE, 1);
    run(300);
    CHECK(S->link_up);
    CHECK_EQ(w.events[DIALUP_EV_LOSSY_DROP], 0);

    setup();
    connect_link();
    open_ircomm();
    dial();
    CHECK(!dialup_link_lossy(&w.d, DIALUP_LOSSY_EARLY_FRAMES + 1));
    run(300);
    CHECK(S->link_up);
    CHECK_EQ(w.events[DIALUP_EV_LOSSY_DROP], 0);
}

void test_dialup(void)
{
    test_lossy_drop();
    test_ias();
    test_cooked();
    test_dial_and_hang_up();
    test_login();
    test_direct();
    test_raw();
    test_data_call();
    test_held_dial();
}
