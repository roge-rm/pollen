// SPDX-License-Identifier: GPL-3.0-or-later
// Ported from Frond's core/src/common/ir/TinyTp.cpp (C++ to C), with the
// outgoing connect and segmenting of our own SDUs added.
#include "tinytp.h"
#include <string.h>

// First byte of each PDU: more-to-come (data) or parameters-present
// (connect), then credit.
#define FLAG_BIT 0x80
#define CREDIT_MASK 0x7f
#define PI_MAX_SDU 0x01

static unsigned min_u(unsigned a, unsigned b) { return a < b ? a : b; }

static size_t pdu_max(const tinytp *t)
{
    size_t m = irlmp_max_data(t->lmp);
    return m > 1 ? m - 1 : 0;
}

size_t tinytp_max_sdu(const tinytp *t)
{
    size_t room = TINYTP_TX_BUF - 2;
    if (!t->peer_max_sdu) {
        size_t p = pdu_max(t);
        return p < room ? p : room;
    }
    return t->peer_max_sdu < room ? t->peer_max_sdu : room;
}

size_t tinytp_tx_free(const tinytp *t)
{
    return TINYTP_TX_BUF - t->tx_len;
}

size_t tinytp_queued(const tinytp *t)
{
    size_t k = 0;
    for (size_t i = 0; i + 2 <= t->tx_len; k++) {
        i += 2 + ((size_t)t->txbuf[i] << 8 | t->txbuf[i + 1]);
    }
    return k;
}

bool tinytp_connected(const tinytp *t)
{
    return irlmp_connected(t->lmp, t->lsap) && !t->closing;
}

static void reset(tinytp *t)
{
    t->send_credit = t->remote_credit = t->free_credit = 0;
    t->peer_max_sdu = 0;
    t->tx_len = t->tx_off = 0;
    t->rx_len = 0;
    t->rx_drop = false;
    t->closing = false;
}

// Reads the peer's connect PDU: its credit, then MaxSduSize if parameters
// are there. Returns where the user data starts.
static size_t take_connect(tinytp *t, const uint8_t *data, size_t n)
{
    reset(t);
    t->send_credit = data[0] & CREDIT_MASK;
    size_t i = 1;
    if (data[0] & FLAG_BIT) {
        // Parameters: their length, then PI, PL, PV; only MaxSduSize is defined.
        size_t length = i < n ? data[i++] : 0;
        size_t end = i + length < n ? i + length : n;
        while (i + 2 <= end) {
            uint8_t pi = data[i], pl = data[i + 1];
            if (i + 2 + pl > end) {
                break;
            }
            if (pi == PI_MAX_SDU) {
                uint32_t v = 0;
                for (size_t k = 0; k < pl && k < 4; k++) {
                    v = v << 8 | data[i + 2 + k];
                }
                t->peer_max_sdu = v;
            }
            i += 2 + pl;
        }
        i = end;
    }
    return i < n ? i : n;
}

// Sends queued SDUs, a segment per credit, and freed credit when the peer runs
// low. The first SDU is cut into PDU-sized segments with the M bit on all
// but the last. One slot of IrLMP's room is left for IAS. A close waiting on
// the queue goes once it's empty.
static void flush(tinytp *t)
{
    if (!irlmp_connected(t->lmp, t->lsap)) {
        return;
    }
    size_t max = pdu_max(t);
    while (t->tx_len && t->send_credit && max && irlmp_tx_room(t->lmp) > 1) {
        size_t len = (size_t)t->txbuf[0] << 8 | t->txbuf[1];
        size_t seg = len - t->tx_off;
        bool more = seg > max;
        if (more) {
            seg = max;
        }
        uint8_t give = t->hold ? 0 : (uint8_t)min_u(t->free_credit, CREDIT_MASK);
        uint8_t head = (uint8_t)((more ? FLAG_BIT : 0) | give);
        if (!irlmp_data_request(t->lmp, t->lsap, &head, 1, t->txbuf + 2 + t->tx_off, seg)) {
            break;
        }
        t->send_credit--;
        t->free_credit -= give;
        t->remote_credit += give;
        t->tx_off += seg;
        if (t->tx_off == len) {
            t->tx_len -= 2 + len;
            memmove(t->txbuf, t->txbuf + 2 + len, t->tx_len);
            t->tx_off = 0;
        }
    }
    // With nothing to carry it, freed credit goes in a dataless PDU once the
    // peer runs low.
    if (t->free_credit && !t->hold && t->remote_credit <= TINYTP_INITIAL_CREDIT / 2 && !t->closing
        && irlmp_tx_room(t->lmp) > 1) {
        uint8_t give = (uint8_t)min_u(t->free_credit, CREDIT_MASK);
        if (irlmp_data_request(t->lmp, t->lsap, NULL, 0, &give, 1)) {
            t->free_credit -= give;
            t->remote_credit += give;
        }
    }
    if (t->closing && !t->tx_len) {
        tinytp_abort(t, t->close_reason);
    }
}

bool tinytp_send(tinytp *t, const uint8_t *sdu, size_t n)
{
    if (!tinytp_connected(t) || n == 0 || n > tinytp_max_sdu(t) || n + 2 > tinytp_tx_free(t)) {
        return false;
    }
    t->txbuf[t->tx_len] = (uint8_t)(n >> 8);
    t->txbuf[t->tx_len + 1] = (uint8_t)n;
    memcpy(t->txbuf + t->tx_len + 2, sdu, n);
    t->tx_len += 2 + n;
    flush(t);
    return true;
}

bool tinytp_send_stream(tinytp *t, const uint8_t *data, size_t n)
{
    size_t max = tinytp_max_sdu(t);
    if (!tinytp_connected(t) || !max) {
        return false;
    }
    size_t sdus = (n + max - 1) / max;
    if (n + 2 * sdus > tinytp_tx_free(t)) {
        return false;
    }
    while (n) {
        size_t k = n < max ? n : max;
        tinytp_send(t, data, k);
        data += k;
        n -= k;
    }
    return true;
}

static bool lsap_connect(void *user, uint8_t peer, const uint8_t *data, size_t n,
                         uint8_t *reply, size_t *reply_len)
{
    (void)peer;
    tinytp *t = user;
    if (!n || !t->ops->connect_indication) {
        return false;
    }
    size_t i = take_connect(t, data, n);
    size_t user_len = 0;
    if (!t->ops->connect_indication(t->user, data + i, n - i, reply + 1, &user_len)) {
        reset(t);
        return false;
    }
    if (user_len > TINYTP_MAX_CONNECT_DATA) {
        user_len = TINYTP_MAX_CONNECT_DATA;
    }
    // We send no parameters, so the peer's SDUs should fit one PDU;
    // segmented ones are reassembled anyway.
    t->remote_credit = TINYTP_INITIAL_CREDIT;
    reply[0] = TINYTP_INITIAL_CREDIT;
    *reply_len = 1 + user_len;
    return true;
}

static void lsap_confirm(void *user, const uint8_t *data, size_t n)
{
    tinytp *t = user;
    if (!n) {
        // No Tiny TP byte, so no credit: the channel could never send.
        irlmp_disconnect_request(t->lmp, t->lsap, 0xff);
        reset(t);
        if (t->ops->disconnect_indication) {
            t->ops->disconnect_indication(t->user, 0xff);
        }
        return;
    }
    size_t i = take_connect(t, data, n);
    // Our connect request gave this much.
    t->remote_credit = TINYTP_INITIAL_CREDIT;
    if (t->ops->connect_confirm) {
        t->ops->connect_confirm(t->user, data + i, n - i);
    }
}

static void lsap_data(void *user, const uint8_t *data, size_t n)
{
    tinytp *t = user;
    if (!n) {
        return;
    }
    t->send_credit = min_u(127, t->send_credit + (data[0] & CREDIT_MASK));
    // A PDU with no user data is a credit update and uses no credit.
    if (n > 1) {
        if (t->remote_credit) {
            t->remote_credit--;
        }
        t->free_credit++;
        if (!t->rx_drop && t->rx_len + n - 1 <= sizeof(t->rx)) {
            memcpy(t->rx + t->rx_len, data + 1, n - 1);
            t->rx_len += n - 1;
        } else {
            t->rx_drop = true;   // until this SDU's last segment
        }
        if (!(data[0] & FLAG_BIT)) {
            size_t len = t->rx_len;
            bool drop = t->rx_drop;
            t->rx_len = 0;
            t->rx_drop = false;
            if (!drop && t->ops->data_indication) {
                t->ops->data_indication(t->user, t->rx, len);
            }
        }
    }
    flush(t);
}

static void lsap_disconnect(void *user, uint8_t reason)
{
    tinytp *t = user;
    reset(t);
    if (t->ops->disconnect_indication) {
        t->ops->disconnect_indication(t->user, reason);
    }
}

static void lsap_pump(void *user)
{
    tinytp *t = user;
    if (t->ops->pump) {
        t->ops->pump(t->user);
    }
    flush(t);
}

static const irlmp_lsap_ops lsap_ops = {
    .connect_indication = lsap_connect,
    .connect_confirm = lsap_confirm,
    .data_indication = lsap_data,
    .disconnect_indication = lsap_disconnect,
    .pump = lsap_pump,
};

bool tinytp_init(tinytp *t, irlmp *lmp, uint8_t lsap, const tinytp_ops *ops, void *user)
{
    memset(t, 0, sizeof(*t));
    t->lmp = lmp;
    t->lsap = lsap;
    t->ops = ops;
    t->user = user;
    return irlmp_bind(lmp, lsap, &lsap_ops, t);
}

bool tinytp_connect_request(tinytp *t, uint8_t peer_lsap, const uint8_t *data, size_t n)
{
    if (n > TINYTP_MAX_CONNECT_DATA) {
        return false;
    }
    uint8_t pdu[IRLMP_MAX_CONNECT_DATA];
    size_t i = 0;
    if (t->offer_max_sdu) {
        pdu[i++] = FLAG_BIT | TINYTP_INITIAL_CREDIT;
        pdu[i++] = 4;            // parameter bytes
        pdu[i++] = PI_MAX_SDU;
        pdu[i++] = 2;
        pdu[i++] = (uint8_t)(TINYTP_MAX_SDU >> 8);
        pdu[i++] = (uint8_t)TINYTP_MAX_SDU;
    } else {
        pdu[i++] = TINYTP_INITIAL_CREDIT;
    }
    if (n) {
        memcpy(pdu + i, data, n);
    }
    reset(t);
    return irlmp_connect_request(t->lmp, t->lsap, peer_lsap, pdu, i + n);
}

void tinytp_disconnect_request(tinytp *t, uint8_t reason)
{
    if (!irlmp_connected(t->lmp, t->lsap) || !t->tx_len) {
        tinytp_abort(t, reason);
        return;
    }
    t->closing = true;
    t->close_reason = reason;
    flush(t);
}

void tinytp_hold_credit(tinytp *t, bool hold)
{
    t->hold = hold;
}

void tinytp_abort(tinytp *t, uint8_t reason)
{
    irlmp_disconnect_request(t->lmp, t->lsap, reason);
    reset(t);
}
