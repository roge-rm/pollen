// SPDX-License-Identifier: GPL-3.0-or-later
// Ported from Frond's core/src/common/ir/IrComm.cpp (C++ to C).
#include "ircomm.h"
#include <string.h>

// Control parameters (IrCOMM section 4.5).
#define PI_SERVICE_TYPE 0x00
#define PI_PORT_TYPE    0x01
#define PI_DATA_RATE    0x10
#define PI_DTE_LINES    0x20
#define PI_DCE_LINES    0x21
#define PI_POLL         0x22
// DTE line settings: delta DTR, delta RTS, DTR, RTS.
#define DTE_DTR 0x04
#define DTE_RTS 0x08
// SDUs or frames held ready ahead of credit, so data waits in the port and
// not here.
#define AHEAD 2

// Queues a DCE line settings parameter, merged into one already waiting:
// the newest states (high four bits) and every delta (low four) since the
// PDA last heard.
static void queue_lines(ircomm *c, uint8_t value)
{
    if (c->lines_due) {
        c->lines_value = (uint8_t)((value & 0xf0) | ((c->lines_value | value) & 0x0f));
    } else {
        c->lines_value = value;
        c->lines_due = true;
    }
}

// The waiting control parameters, at most 9 bytes. The data rate is a
// big-endian u32, as all IrCOMM values.
static size_t pending(const ircomm *c, uint8_t *out)
{
    size_t n = 0;
    if (c->lines_due) {
        out[n++] = PI_DCE_LINES;
        out[n++] = 1;
        out[n++] = c->lines_value;
    }
    if (c->rate_due) {
        out[n++] = PI_DATA_RATE;
        out[n++] = 4;
        out[n++] = (uint8_t)(c->rate_value >> 24);
        out[n++] = (uint8_t)(c->rate_value >> 16);
        out[n++] = (uint8_t)(c->rate_value >> 8);
        out[n++] = (uint8_t)c->rate_value;
    }
    return n;
}

static void open_port(ircomm *c, ircomm_mode next)
{
    if (c->mode != IRCOMM_CLOSED) {
        c->port->closed(c->user);
    }
    c->mode = next;
    c->service_type = next == IRCOMM_RAW ? IRCOMM_3WIRE_RAW : 0;
    c->dtr = c->rts = true;
    c->rate = 0;
    c->lines_due = c->rate_due = false;
    c->close_reason = 0;
    c->port->opened(c->user);
    if (c->port->guest_lines) {
        c->port->guest_lines(c->user, c->dtr, c->rts);
    }
    // The first SDU tells the PDA the DCE lines; deltas follow as they change.
    c->lines = c->port->lines(c->user);
    if (next == IRCOMM_COOKED) {
        queue_lines(c, c->lines);
    }
}

static void parameters(ircomm *c, const uint8_t *data, size_t n)
{
    for (size_t i = 0; i + 2 <= n;) {
        uint8_t pi = data[i], pl = data[i + 1];
        if (i + 2 + pl > n) {
            break;
        }
        const uint8_t *pv = data + i + 2;
        if (pi == PI_SERVICE_TYPE && pl) {
            c->service_type = pv[0];
        } else if (pi == PI_DTE_LINES && pl) {
            c->dtr = pv[0] & DTE_DTR;
            c->rts = pv[0] & DTE_RTS;
            if (c->port->guest_lines) {
                c->port->guest_lines(c->user, c->dtr, c->rts);
            }
        } else if (pi == PI_DATA_RATE && pl == 4) {
            c->rate = (uint32_t)pv[0] << 24 | (uint32_t)pv[1] << 16 | (uint32_t)pv[2] << 8 | pv[3];
            if (c->port->guest_rate) {
                c->port->guest_rate(c->user, c->rate);
            }
        } else if (pi == PI_POLL) {
            c->lines = c->port->lines(c->user);
            queue_lines(c, c->lines);
        }
        i += 2 + pl;
    }
}

// --- Cooked, on Tiny TP ---

static bool tp_connect(void *user, const uint8_t *data, size_t n, uint8_t *reply, size_t *reply_len)
{
    ircomm *c = user;
    (void)reply;
    if (c->mode == IRCOMM_RAW) {
        irlmp_disconnect_request(c->lmp, c->raw_lsap, IRLMP_USER_REQUEST);
    }
    open_port(c, IRCOMM_COOKED);
    // Connect user data is a control channel like the start of an SDU.
    if (n) {
        size_t clen = data[0] < n - 1 ? data[0] : n - 1;
        parameters(c, data + 1, clen);
    }
    *reply_len = 0;
    return true;
}

static void tp_data(void *user, const uint8_t *sdu, size_t n)
{
    ircomm *c = user;
    if (!n || c->mode != IRCOMM_COOKED) {
        return;
    }
    size_t clen = sdu[0] < n - 1 ? sdu[0] : n - 1;
    parameters(c, sdu + 1, clen);
    size_t start = 1 + clen;
    if (start < n) {
        c->from_guest += (uint32_t)(n - start);
        c->port->from_guest(c->user, sdu + start, n - start);
    }
}

static void tp_disconnect(void *user, uint8_t reason)
{
    ircomm *c = user;
    if (c->mode == IRCOMM_COOKED) {
        c->mode = IRCOMM_CLOSED;
        c->close_reason = reason;
        c->port->closed(c->user);
    }
}

static void tp_pump(void *user)
{
    ircomm *c = user;
    if (c->mode != IRCOMM_COOKED) {
        return;
    }
    // 3-wire cooked has no line settings, so only 9-wire (or a PDA that
    // hasn't said) gets them.
    uint8_t current = c->port->lines(c->user);
    if (current != c->lines && c->service_type != IRCOMM_3WIRE) {
        uint8_t deltas = (uint8_t)((current ^ c->lines) >> 4);
        queue_lines(c, (uint8_t)(current | deltas));
    }
    c->lines = current;
    tinytp *t = &c->tp;
    while (tinytp_queued(t) < AHEAD && tinytp_queued(t) < t->send_credit) {
        // An SDU never exceeds the PDA's limit: the parameters go whole, or
        // wait if the limit can't take them with the length byte.
        size_t limit = tinytp_max_sdu(t);
        if (limit > IRCOMM_SDU_MAX) {
            limit = IRCOMM_SDU_MAX;
        }
        if (limit == 0 || limit + 2 > tinytp_tx_free(t)) {
            break;
        }
        uint8_t params[9];
        size_t plen = pending(c, params);
        size_t clen = plen < limit ? plen : 0;
        size_t room = limit - 1 - clen;
        c->sdu[0] = (uint8_t)clen;
        memcpy(c->sdu + 1, params, clen);
        size_t got = room ? c->port->to_guest(c->user, c->sdu + 1 + clen, room) : 0;
        if (!got && !clen) {
            break;
        }
        if (clen) {
            c->lines_due = c->rate_due = false;
        }
        c->to_guest += (uint32_t)got;
        tinytp_send(t, c->sdu, 1 + clen + got);
    }
}

static const tinytp_ops tp_ops = {
    .connect_indication = tp_connect,
    .data_indication = tp_data,
    .disconnect_indication = tp_disconnect,
    .pump = tp_pump,
};

// --- 3-wire raw: IrLMP data is the serial data ---

static bool raw_connect(void *user, uint8_t peer_lsap, const uint8_t *data, size_t n,
                        uint8_t *reply, size_t *reply_len)
{
    ircomm *c = user;
    (void)peer_lsap; (void)data; (void)n; (void)reply;
    // One port: a raw connect while cooked is open takes it over.
    if (c->mode == IRCOMM_COOKED) {
        tinytp_abort(&c->tp, IRLMP_USER_REQUEST);
    }
    open_port(c, IRCOMM_RAW);
    *reply_len = 0;
    return true;
}

static void raw_data(void *user, const uint8_t *data, size_t n)
{
    ircomm *c = user;
    if (c->mode != IRCOMM_RAW) {
        return;
    }
    c->from_guest += (uint32_t)n;
    c->port->from_guest(c->user, data, n);
}

static void raw_disconnect(void *user, uint8_t reason)
{
    ircomm *c = user;
    if (c->mode == IRCOMM_RAW) {
        c->mode = IRCOMM_CLOSED;
        c->close_reason = reason;
        c->port->closed(c->user);
    }
}

static void raw_pump(void *user)
{
    ircomm *c = user;
    if (c->mode != IRCOMM_RAW) {
        return;
    }
    // Leaves one slot of IrLMP's room for IAS, as Tiny TP does.
    for (int sent = 0; sent < AHEAD && irlmp_tx_room(c->lmp) > 1; sent++) {
        size_t max = irlmp_max_data(c->lmp);
        if (max > IRCOMM_SDU_MAX) {
            max = IRCOMM_SDU_MAX;
        }
        size_t got = c->port->to_guest(c->user, c->sdu, max);
        if (!got) {
            break;
        }
        c->to_guest += (uint32_t)got;
        irlmp_data_request(c->lmp, c->raw_lsap, NULL, 0, c->sdu, got);
    }
}

static const irlmp_lsap_ops raw_ops = {
    .connect_indication = raw_connect,
    .data_indication = raw_data,
    .disconnect_indication = raw_disconnect,
    .pump = raw_pump,
};

void ircomm_hold(ircomm *c, bool hold)
{
    if (hold == c->held) {
        return;
    }
    c->held = hold;
    tinytp_hold_credit(&c->tp, hold);
    if (c->raw_lsap) {
        // Set for raw, and always cleared, whatever the mode is by now.
        irlap_set_local_busy(c->lmp->lap, hold && c->mode == IRCOMM_RAW);
    }
}

void ircomm_set_rate(ircomm *c, uint32_t rate)
{
    if (c->mode == IRCOMM_COOKED) {
        c->rate_value = rate;
        c->rate_due = true;
    }
}

void ircomm_close(ircomm *c)
{
    if (c->mode == IRCOMM_COOKED) {
        tinytp_disconnect_request(&c->tp, IRLMP_USER_REQUEST);
    } else if (c->mode == IRCOMM_RAW) {
        irlmp_disconnect_request(c->lmp, c->raw_lsap, IRLMP_USER_REQUEST);
    } else {
        return;
    }
    c->mode = IRCOMM_CLOSED;
    c->close_reason = IRLMP_USER_REQUEST;
    c->port->closed(c->user);
}

bool ircomm_init(ircomm *c, irlmp *lmp, ias_server *ias, uint8_t cooked_lsap, uint8_t raw_lsap,
                 const ircomm_port_ops *port, void *user)
{
    memset(c, 0, sizeof(*c));
    c->lmp = lmp;
    c->raw_lsap = raw_lsap;
    c->port = port;
    c->user = user;
    if (!tinytp_init(&c->tp, lmp, cooked_lsap, &tp_ops, c)) {
        return false;
    }
    if (raw_lsap && !irlmp_bind(lmp, raw_lsap, &raw_ops, c)) {
        return false;
    }
    // Service types we take, and a serial port.
    const uint8_t params[] = {PI_SERVICE_TYPE, 1,
                              IRCOMM_3WIRE_RAW | IRCOMM_3WIRE | IRCOMM_9WIRE,
                              PI_PORT_TYPE, 1, 0x01};
    bool ok = ias_add_integer(ias, "IrDA:IrCOMM", "IrDA:TinyTP:LsapSel", cooked_lsap);
    if (raw_lsap) {
        ok = ok && ias_add_integer(ias, "IrDA:IrCOMM", "IrDA:IrLMP:LsapSel", raw_lsap);
    }
    return ok && ias_add_octets(ias, "IrDA:IrCOMM", "Parameters", params, sizeof(params));
}
