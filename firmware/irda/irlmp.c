// SPDX-License-Identifier: GPL-3.0-or-later
// Ported from Frond's core/src/common/ir/IrLmp.cpp (C++ to C), with the
// outgoing connect added.
#include "irlmp.h"
#include <string.h>

// LM-PDU header: the control bit and destination LSAP, then the source LSAP.
#define CONTROL_BIT 0x80
// Control opcodes; bit 7 marks a confirm.
#define OP_CONNECT     0x01
#define OP_DISCONNECT  0x02
#define OP_ACCESS_MODE 0x03
#define OP_CONFIRM     0x80

void irlmp_init(irlmp *m, irlap *lap)
{
    memset(m, 0, sizeof(*m));
    m->lap = lap;
}

static irlmp_lsap *find(irlmp *m, uint8_t lsap)
{
    for (int i = 0; i < IRLMP_MAX_LSAPS; i++) {
        if (m->lsaps[i].bound && m->lsaps[i].lsap == lsap) {
            return &m->lsaps[i];
        }
    }
    return NULL;
}

bool irlmp_bind(irlmp *m, uint8_t lsap, const irlmp_lsap_ops *ops, void *user)
{
    if (lsap >= IRLMP_CONNECTIONLESS || find(m, lsap)) {
        return false;
    }
    for (int i = 0; i < IRLMP_MAX_LSAPS; i++) {
        irlmp_lsap *p = &m->lsaps[i];
        if (!p->bound) {
            memset(p, 0, sizeof(*p));
            p->bound = true;
            p->lsap = lsap;
            p->ops = ops;
            p->user = user;
            return true;
        }
    }
    return false;
}

void irlmp_unbind(irlmp *m, uint8_t lsap)
{
    irlmp_lsap *p = find(m, lsap);
    if (p) {
        p->bound = false;
    }
}

uint8_t irlmp_free_lsap(const irlmp *m)
{
    for (uint8_t lsap = 0x01; lsap < IRLMP_CONNECTIONLESS; lsap++) {
        if (!find((irlmp *)m, lsap)) {
            return lsap;
        }
    }
    return 0xff;
}

// --- Sending ---

static void drain(irlmp *m)
{
    while (m->txq_count && irlap_tx_room(m->lap) > 0) {
        irlmp_txq_entry *e = &m->txq[m->txq_head];
        if (!irlap_data_request(m->lap, e->data, e->len)) {
            break;   // closing; link down clears the queue
        }
        m->txq_head = (uint8_t)((m->txq_head + 1) % IRLMP_TXQ_DEPTH);
        m->txq_count--;
    }
}

static uint8_t *txq_tail(irlmp *m, size_t len)
{
    irlmp_txq_entry *e = &m->txq[(m->txq_head + m->txq_count) % IRLMP_TXQ_DEPTH];
    e->len = (uint16_t)len;
    m->txq_count++;
    return e->data;
}

// Moves queued PDUs on to irlap, and held control PDUs into the queue.
static void flush(irlmp *m)
{
    drain(m);
    while (m->ctlq_count && m->txq_count < IRLMP_TXQ_DEPTH) {
        irlmp_ctlq_entry *c = &m->ctlq[m->ctlq_head];
        memcpy(txq_tail(m, c->len), c->data, c->len);
        m->ctlq_head = (uint8_t)((m->ctlq_head + 1) % IRLMP_CTLQ_DEPTH);
        m->ctlq_count--;
    }
    drain(m);
}

// Whether a control PDU can be queued or held now.
static bool control_room(const irlmp *m)
{
    return m->ctlq_count < IRLMP_CTLQ_DEPTH;
}

// Queues one PDU. Data PDUs leave the last slot for control ones and wait
// behind held control PDUs; control PDUs are held when the queue is full.
static bool send_pdu(irlmp *m, bool control, uint8_t b0, uint8_t b1,
                     const uint8_t *pre, size_t pre_n, const uint8_t *data, size_t n)
{
    size_t len = 2 + pre_n + n;
    if (!irlap_connected(m->lap) || len > irlap_max_data(m->lap)) {
        return false;
    }
    flush(m);
    uint8_t *p;
    if (control) {
        if (!m->ctlq_count && m->txq_count < IRLMP_TXQ_DEPTH) {
            p = txq_tail(m, len);
        } else if (control_room(m) && len <= sizeof(m->ctlq[0].data)) {
            irlmp_ctlq_entry *c = &m->ctlq[(m->ctlq_head + m->ctlq_count) % IRLMP_CTLQ_DEPTH];
            c->len = (uint8_t)len;
            m->ctlq_count++;
            p = c->data;
        } else {
            return false;
        }
    } else {
        if (m->ctlq_count || m->txq_count >= IRLMP_TXQ_DEPTH - 1) {
            return false;
        }
        p = txq_tail(m, len);
    }
    p[0] = b0;
    p[1] = b1;
    if (pre_n) {
        memcpy(p + 2, pre, pre_n);
    }
    if (n) {
        memcpy(p + 2 + pre_n, data, n);
    }
    flush(m);
    return true;
}

static bool send_control(irlmp *m, uint8_t local, uint8_t peer, const uint8_t *body, size_t n,
                         const uint8_t *data, size_t dn)
{
    return send_pdu(m, true, (uint8_t)(CONTROL_BIT | peer), local, body, n, data, dn);
}

static void send_disconnect(irlmp *m, uint8_t local, uint8_t peer, uint8_t reason)
{
    const uint8_t body[2] = {OP_DISCONNECT, reason};
    send_control(m, local, peer, body, 2, NULL, 0);
}

bool irlmp_connect_request(irlmp *m, uint8_t lsap, uint8_t peer_lsap, const uint8_t *data, size_t n)
{
    irlmp_lsap *p = find(m, lsap);
    if (!p || p->state != IRLMP_LSAP_IDLE || peer_lsap >= IRLMP_CONNECTIONLESS
        || n > IRLMP_MAX_CONNECT_DATA) {
        return false;
    }
    // Connect carries a reserved parameter byte before the user data.
    const uint8_t body[2] = {OP_CONNECT, 0x00};
    if (!send_control(m, lsap, peer_lsap, body, 2, data, n)) {
        return false;
    }
    p->state = IRLMP_LSAP_CONNECTING;
    p->peer = peer_lsap;
    return true;
}

bool irlmp_data_request(irlmp *m, uint8_t lsap, const uint8_t *pre, size_t pre_n,
                        const uint8_t *data, size_t n)
{
    irlmp_lsap *p = find(m, lsap);
    if (!p || p->state != IRLMP_LSAP_CONNECTED) {
        return false;
    }
    return send_pdu(m, false, p->peer, lsap, pre, pre_n, data, n);
}

void irlmp_disconnect_request(irlmp *m, uint8_t lsap, uint8_t reason)
{
    irlmp_lsap *p = find(m, lsap);
    if (!p || p->state == IRLMP_LSAP_IDLE) {
        return;
    }
    p->state = IRLMP_LSAP_IDLE;
    send_disconnect(m, lsap, p->peer, reason);
}

bool irlmp_connected(const irlmp *m, uint8_t lsap)
{
    const irlmp_lsap *p = find((irlmp *)m, lsap);
    return p && p->state == IRLMP_LSAP_CONNECTED;
}

bool irlmp_in_use(const irlmp *m)
{
    for (int i = 0; i < IRLMP_MAX_LSAPS; i++) {
        const irlmp_lsap *p = &m->lsaps[i];
        if (p->bound && p->lsap != IRLMP_IAS_LSAP && p->state != IRLMP_LSAP_IDLE) {
            return true;
        }
    }
    return false;
}

size_t irlmp_max_data(const irlmp *m)
{
    size_t lap = irlap_max_data(m->lap);
    return lap > 2 ? lap - 2 : 0;
}

int irlmp_tx_room(const irlmp *m)
{
    if (!irlap_connected(m->lap) || m->ctlq_count) {
        return 0;
    }
    return IRLMP_TXQ_DEPTH - 1 - m->txq_count;
}

// --- Receiving ---

void irlmp_link_up(irlmp *m)
{
    m->txq_head = m->txq_count = 0;
    m->ctlq_head = m->ctlq_count = 0;
}

void irlmp_link_down(irlmp *m)
{
    m->txq_head = m->txq_count = 0;
    m->ctlq_head = m->ctlq_count = 0;
    for (int i = 0; i < IRLMP_MAX_LSAPS; i++) {
        irlmp_lsap *p = &m->lsaps[i];
        if (p->bound && p->state != IRLMP_LSAP_IDLE) {
            p->state = IRLMP_LSAP_IDLE;
            if (p->ops->disconnect_indication) {
                p->ops->disconnect_indication(p->user, IRLMP_LAP_DISCONNECT);
            }
        }
    }
}

static void connect_indication(irlmp *m, uint8_t local, uint8_t peer, const uint8_t *data, size_t n)
{
    // With no room for the confirm, the connect is left unanswered and the
    // peer tries again or gives up.
    if (!control_room(m)) {
        return;
    }
    irlmp_lsap *p = local < IRLMP_CONNECTIONLESS ? find(m, local) : NULL;
    if (!p || !p->ops->connect_indication) {
        send_disconnect(m, local, peer, IRLMP_NO_CLIENT);
        return;
    }
    // A second connect replaces the first, as after a peer restart.
    if (p->state != IRLMP_LSAP_IDLE) {
        p->state = IRLMP_LSAP_IDLE;
        if (p->ops->disconnect_indication) {
            p->ops->disconnect_indication(p->user, IRLMP_USER_REQUEST);
        }
    }
    // User data follows the opcode and its reserved parameter byte.
    size_t skip = n < 2 ? n : 2;
    uint8_t reply[IRLMP_MAX_CONNECT_DATA];
    size_t reply_len = 0;
    if (!p->ops->connect_indication(p->user, peer, data + skip, n - skip, reply, &reply_len)) {
        send_disconnect(m, local, peer, IRLMP_NO_CLIENT);
        return;
    }
    if (reply_len > IRLMP_MAX_CONNECT_DATA) {
        reply_len = IRLMP_MAX_CONNECT_DATA;
    }
    p->state = IRLMP_LSAP_CONNECTED;
    p->peer = peer;
    m->connects++;
    const uint8_t body[2] = {OP_CONNECT | OP_CONFIRM, 0x00};
    send_control(m, local, peer, body, 2, reply, reply_len);
}

static void control(irlmp *m, uint8_t local, uint8_t peer, const uint8_t *data, size_t n)
{
    if (!n) {
        return;
    }
    uint8_t opcode = data[0];
    irlmp_lsap *p = find(m, local);
    if (opcode == OP_CONNECT) {
        connect_indication(m, local, peer, data, n);
    } else if (opcode == (OP_CONNECT | OP_CONFIRM)) {
        if (p && p->state == IRLMP_LSAP_CONNECTING && p->peer == peer) {
            p->state = IRLMP_LSAP_CONNECTED;
            size_t skip = n < 2 ? n : 2;
            if (p->ops->connect_confirm) {
                p->ops->connect_confirm(p->user, data + skip, n - skip);
            }
        }
    } else if (opcode == OP_DISCONNECT) {
        if (p && p->state != IRLMP_LSAP_IDLE && p->peer == peer) {
            p->state = IRLMP_LSAP_IDLE;
            if (p->ops->disconnect_indication) {
                p->ops->disconnect_indication(p->user, n > 1 ? data[1] : 0xff);
            }
        }
    } else if (opcode == OP_ACCESS_MODE) {
        // Exclusive mode isn't offered: confirm with status "failure" and
        // multiplexed mode.
        const uint8_t body[3] = {OP_ACCESS_MODE | OP_CONFIRM, 0x01, 0x00};
        send_control(m, local, peer, body, 3, NULL, 0);
    }
}

static void pump(irlmp *m)
{
    for (int i = 0; i < IRLMP_MAX_LSAPS; i++) {
        irlmp_lsap *p = &m->lsaps[i];
        if (p->bound && p->state == IRLMP_LSAP_CONNECTED && p->ops->pump) {
            p->ops->pump(p->user);
        }
    }
}

void irlmp_lap_data(irlmp *m, const uint8_t *data, size_t n)
{
    if (n < 2) {
        return;
    }
    uint8_t local = data[0] & 0x7f, peer = data[1] & 0x7f;
    if (data[0] & CONTROL_BIT) {
        control(m, local, peer, data + 2, n - 2);
    } else if (local < IRLMP_CONNECTIONLESS) {
        irlmp_lsap *p = find(m, local);
        if (!p || p->state != IRLMP_LSAP_CONNECTED || p->peer != peer) {
            // Data for a connection that isn't there.
            send_disconnect(m, local, peer, IRLMP_DATA_DISCONNECTED);
        } else if (p->ops->data_indication) {
            p->ops->data_indication(p->user, data + 2, n - 2);
        }
    }
    // Queue replies now so they go out in this turn.
    pump(m);
    flush(m);
}

void irlmp_poll(irlmp *m)
{
    flush(m);
    if (irlap_connected(m->lap)) {
        pump(m);
        flush(m);
    }
}
