// SPDX-License-Identifier: GPL-3.0-or-later
// The port glue follows Frond's core/src/common/ir/IrPhone.cpp and the
// login prompt Frond's core/src/common/modem/PppServer.cpp, ported to C.
// Direct mode (0x7e or CLIENT on an idle modem) is Pollen's own.
#include "dialup.h"
#include <string.h>

#define PPP_FLAG 0x7e

static const char client[] = "CLIENT";
#define CLIENT_LEN 6
static const uint8_t slp[] = {0xbe, 0xef, 0xed};

static bool reached(uint32_t now, uint32_t at) { return (int32_t)(now - at) >= 0; }

static uint32_t now_ms(dialup *d) { return d->ops->now_ms(d->user); }

static void event(dialup *d, dialup_event ev, int code, const char *text)
{
    if (d->ops->event) {
        d->ops->event(d->user, ev, code, text);
    }
}

static void out_push(dialup *d, const uint8_t *data, size_t n)
{
    for (size_t i = 0; i < n && d->out_len < DIALUP_OUT_BUF; i++) {
        d->out[(d->out_head + d->out_len++) % DIALUP_OUT_BUF] = data[i];
    }
}

static void out_text(dialup *d, const char *text)
{
    out_push(d, (const uint8_t *)text, strlen(text));
}

static size_t out_take(dialup *d, uint8_t *data, size_t max)
{
    size_t n = max < d->out_len ? max : d->out_len;
    for (size_t i = 0; i < n; i++) {
        data[i] = d->out[(d->out_head + i) % DIALUP_OUT_BUF];
    }
    d->out_head = (d->out_head + n) % DIALUP_OUT_BUF;
    d->out_len -= n;
    return n;
}

static void start_ppp(dialup *d, bool skipped)
{
    d->phase = DIALUP_PPP;
    d->ppp_up = true;
    event(d, DIALUP_EV_PPP, skipped, NULL);
    if (d->ops->ppp_start) {
        d->ops->ppp_start(d->user);
    }
}

// The call is over, from either end.
static void line_down(dialup *d)
{
    bool was_ppp = d->ppp_up;
    bool was_data = d->data_owed;
    d->ppp_up = false;
    d->data_owed = false;
    d->data_call = false;
    d->phase = DIALUP_IDLE;
    d->login_stage = 0;
    d->out_len = 0;
    event(d, DIALUP_EV_HANGUP, 0, NULL);
    if (was_ppp && d->ops->ppp_stop) {
        d->ops->ppp_stop(d->user);
    }
    if (was_data && d->ops->data_stop) {
        d->ops->data_stop(d->user);
    }
}

// --- The line: login prompt, then PPP ---

// Takes any login and password, one line each, then starts PPP.
static void login_byte(dialup *d, uint8_t byte, uint32_t now)
{
    if (byte == '\n') {
        return;
    }
    if (byte != '\r') {
        if (byte == 8 || byte == 127) {
            if (d->typed_len) {
                d->typed_len--;
            }
        } else if (byte >= 32 && d->typed_len < sizeof(d->typed) - 1) {
            d->typed[d->typed_len++] = (char)byte;
        }
        return;
    }
    if (d->login_stage == 0) {
        if (!d->typed_len) {
            d->prompt_at = now + DIALUP_PROMPT_REPEAT_MS;
            out_text(d, "\r\nlogin: ");
            return;
        }
        d->typed_len = 0;
        d->login_stage = 1;
        out_text(d, "\r\nPassword: ");
        return;
    }
    d->typed_len = 0;
    out_text(d, "\r\nStarting PPP\r\n");
    start_ppp(d, false);
}

static void line_rx(dialup *d, const uint8_t *data, size_t n, uint32_t now)
{
    for (size_t i = 0; i < n; i++) {
        if (d->phase == DIALUP_LOGIN) {
            if (data[i] != PPP_FLAG) {
                login_byte(d, data[i], now);
                continue;
            }
            start_ppp(d, true);
        }
        if (d->phase == DIALUP_PPP) {
            d->ops->ppp_rx(d->user, data + i, n - i);
        } else if (d->phase == DIALUP_DATA && d->ops->data_rx) {
            d->ops->data_rx(d->user, data + i, n - i);
        }
        return;
    }
}

static void line_answer(void *user, uint32_t now)
{
    dialup *d = user;
    d->calls++;
    d->out_len = 0;
    d->typed_len = 0;
    d->login_stage = 0;
    if (d->data_call) {
        d->phase = DIALUP_DATA;
        event(d, DIALUP_EV_DATA, 0, NULL);
        return;
    }
    if (d->no_prompt) {
        start_ppp(d, false);
        return;
    }
    d->phase = DIALUP_LOGIN;
    d->login_start = now;
    d->prompt_at = now + DIALUP_PROMPT_REPEAT_MS;
    out_text(d, "\r\n\r\nPollen dial-up\r\n\r\nlogin: ");
}

static void line_hang_up(void *user)
{
    line_down(user);
}

static void line_from_modem(void *user, const uint8_t *data, size_t n, uint32_t now)
{
    line_rx(user, data, n, now);
}

static size_t line_to_modem(void *user, uint8_t *data, size_t max, uint32_t now)
{
    (void)now;
    return out_take(user, data, max);
}

static bool line_carrier(void *user, uint32_t now)
{
    (void)now;
    return ((dialup *)user)->phase != DIALUP_DOWN;
}

static void line_service(void *user, uint32_t now)
{
    dialup *d = user;
    if (d->phase != DIALUP_LOGIN || d->login_stage != 0 || d->typed_len) {
        return;
    }
    if (reached(now, d->login_start + DIALUP_LOGIN_TIMEOUT_MS)) {
        d->phase = DIALUP_DOWN;
        d->out_len = 0;
    } else if (reached(now, d->prompt_at)) {
        d->prompt_at = now + DIALUP_PROMPT_REPEAT_MS;
        out_text(d, "\r\nlogin: ");
    }
}

static modem_result line_dial(void *user, const char *number)
{
    dialup *d = user;
    d->data_call = false;
    if (!d->ops->dial || !d->ops->dial(d->user, number)) {
        return MODEM_CONNECT;
    }
    d->held = true;
    d->data_owed = true;
    return MODEM_WAIT;
}

static void line_dial_abort(void *user)
{
    dialup *d = user;
    d->held = false;
    d->data_call = false;
    if (d->data_owed) {
        d->data_owed = false;
        if (d->ops->data_stop) {
            d->ops->data_stop(d->user);
        }
    }
}

static void modem_command(void *user, const char *line)
{
    event(user, DIALUP_EV_COMMAND, 0, line);
}

static void modem_result_hook(void *user, modem_result r)
{
    event(user, DIALUP_EV_RESULT, (int)r, modem_result_text(r));
}

static const modem_ops line_ops = {
    .answer = line_answer,
    .hang_up = line_hang_up,
    .from_modem = line_from_modem,
    .to_modem = line_to_modem,
    .carrier = line_carrier,
    .service = line_service,
    .dial_text = line_dial,
    .dial_abort = line_dial_abort,
    .command = modem_command,
    .result = modem_result_hook,
};

// --- The IrCOMM port: the modem, or direct mode ---

static void go_direct(dialup *d, const char *how)
{
    d->direct = true;
    d->flag_seen = false;
    d->match_len = 0;
    d->calls++;
    d->out_len = 0;
    event(d, DIALUP_EV_DIRECT, 0, how);
    if (how == client) {
        out_text(d, "CLIENTSERVER");
    }
    start_ppp(d, false);
}

static void end_direct(dialup *d)
{
    d->direct = false;
    d->match_len = 0;
    line_down(d);
}

// --- Sync claims: a new connection routed to the computer ---

static void sync_lines(dialup *d)
{
    if (d->ops->sync_lines) {
        d->ops->sync_lines(d->user, d->comm.dtr, d->comm.rts, d->comm.rate);
    }
}

static void start_sync(dialup *d, dialup_sync kind, const uint8_t *first, size_t n)
{
    d->fresh = false;
    d->route_len = 0;
    d->phase = DIALUP_SYNC;
    d->sync_kind = kind;
    d->link_gen = d->sync_gen;
    d->out_len = 0;
    event(d, DIALUP_EV_SYNC, (int)kind, kind == DIALUP_SYNC_PALM ? "Palm" : "CE");
    d->ops->sync_start(d->user, kind);
    sync_lines(d);
    d->ops->sync_rx(d->user, first, n);
}

static void end_sync(dialup *d, int reason)
{
    d->phase = DIALUP_IDLE;
    d->sync_kind = DIALUP_SYNC_NONE;
    d->out_len = 0;
    event(d, DIALUP_EV_SYNC_END, reason, NULL);
    if (d->ops->sync_stop) {
        d->ops->sync_stop(d->user, reason);
    }
}

static const uint8_t *route_pattern(dialup_sync kind, size_t *n)
{
    if (kind == DIALUP_SYNC_PALM) {
        *n = sizeof(slp);
        return slp;
    }
    *n = CLIENT_LEN;
    return (const uint8_t *)client;
}

static void to_pollen(dialup *d, const uint8_t *data, size_t n, uint32_t now);

// Not the computer's after all: the held bytes go to Pollen's modem first.
static void route_fall_back(dialup *d, uint32_t now)
{
    size_t plen;
    const uint8_t *pat = route_pattern(d->route_kind, &plen);
    size_t held = d->route_len;
    d->fresh = false;
    d->route_len = 0;
    if (held) {
        to_pollen(d, pat, held, now);
    }
}

// The first bytes of a new connection while a claim may be held. Returns
// how many were taken (held, or passed on to a sync connection); the rest
// are Pollen's.
static size_t route(dialup *d, const uint8_t *data, size_t n, uint32_t now)
{
    if (d->route_len == 0) {
        if (d->sync_claim == DIALUP_SYNC_NONE || !d->ops->sync_start || !d->ops->sync_rx) {
            d->fresh = false;
            return 0;
        }
        d->route_kind = d->sync_claim;
    }
    d->route_at = now;
    size_t plen;
    const uint8_t *pat = route_pattern(d->route_kind, &plen);
    for (size_t i = 0; i < n; i++) {
        if (data[i] != pat[d->route_len]) {
            route_fall_back(d, now);
            return i;
        }
        if (++d->route_len == plen) {
            start_sync(d, d->route_kind, pat, plen);
            if (i + 1 < n) {
                d->ops->sync_rx(d->user, data + i + 1, n - i - 1);
            }
            return n;
        }
    }
    return n;
}

static void port_opened(void *user)
{
    dialup *d = user;
    d->direct = false;
    d->match_len = 0;
    d->fresh = true;
    d->route_len = 0;
    d->lossy_drop = false;
    modem_set_power(&d->mdm, true, now_ms(d));
    event(d, DIALUP_EV_OPEN, d->comm.mode, NULL);
}

static void port_closed(void *user)
{
    dialup *d = user;
    d->fresh = false;
    d->route_len = 0;
    if (d->phase == DIALUP_SYNC) {
        int reason = d->releasing ? DIALUP_SYNC_RELEASED
                     : d->comm.close_reason == IRLMP_LAP_DISCONNECT && !d->lap_by_peer
                     ? DIALUP_SYNC_LOST : DIALUP_SYNC_CLOSED;
        end_sync(d, reason);
    }
    if (d->direct) {
        end_direct(d);
    }
    modem_set_power(&d->mdm, false, now_ms(d));
    event(d, DIALUP_EV_CLOSE, 0, NULL);
}

static void port_from_guest(void *user, const uint8_t *data, size_t n)
{
    dialup *d = user;
    uint32_t now = now_ms(d);
    if (d->phase == DIALUP_SYNC) {
        d->ops->sync_rx(d->user, data, n);
        return;
    }
    size_t i = 0;
    if (d->fresh) {
        i = route(d, data, n, now);
        if (d->fresh || d->phase == DIALUP_SYNC) {
            return;
        }
    }
    to_pollen(d, data + i, n - i, now);
}

// The modem, direct mode and the call: everything that isn't a sync claim's.
static void to_pollen(dialup *d, const uint8_t *data, size_t n, uint32_t now)
{
    size_t i = 0;
    while (i < n) {
        if (d->direct && d->flag_seen) {
            line_rx(d, data + i, n - i, now);
            return;
        }
        if (d->direct) {
            // Before the first 0x7e a repeated CLIENT is answered again and
            // kept from PPP.
            uint8_t b = data[i];
            if (b == PPP_FLAG) {
                if (d->match_len)
                    line_rx(d, (const uint8_t *)client, d->match_len, now);
                d->flag_seen = true;
                d->match_len = 0;
            } else if (b == (uint8_t)client[d->match_len]) {
                i++;
                if (++d->match_len == CLIENT_LEN) {
                    d->match_len = 0;
                    out_text(d, "CLIENTSERVER");
                }
            } else if (d->match_len) {
                line_rx(d, (const uint8_t *)client, d->match_len, now);
                d->match_len = 0;
            } else {
                line_rx(d, &b, 1, now);
                i++;
            }
            continue;
        }
        if (d->mdm.state == MODEM_ONLINE) {
            modem_write(&d->mdm, data + i, n - i, now);
            return;
        }
        uint8_t b = data[i];
        if (!modem_idle(&d->mdm)) {
            modem_write(&d->mdm, &b, 1, now);
            i++;
        } else if (b == (uint8_t)client[d->match_len]) {
            // Held back from the modem, so it isn't echoed.
            i++;
            if (++d->match_len == CLIENT_LEN) {
                d->match_len = 0;
                go_direct(d, client);
            }
        } else if (d->match_len) {
            // Not CLIENT after all: the modem gets what was held, and b is
            // looked at again.
            modem_write(&d->mdm, (const uint8_t *)client, d->match_len, now);
            d->match_len = 0;
        } else if (b == PPP_FLAG) {
            go_direct(d, "PPP");
        } else {
            modem_write(&d->mdm, &b, 1, now);
            i++;
        }
    }
}

static size_t port_to_guest(void *user, uint8_t *data, size_t max)
{
    dialup *d = user;
    if (d->phase == DIALUP_SYNC) {
        return out_take(d, data, max);
    }
    if (!d->direct) {
        modem_service(&d->mdm, now_ms(d));
    }
    size_t n = modem_read(&d->mdm, data, max);
    if (d->direct) {
        n += out_take(d, data + n, max - n);
    }
    return n;
}

static void port_lines(void *user, bool dtr, bool rts)
{
    dialup *d = user;
    (void)rts;
    if (d->phase == DIALUP_SYNC) {
        sync_lines(d);
        return;
    }
    modem_set_dtr(&d->mdm, dtr, now_ms(d));
}

static void port_rate(void *user, uint32_t rate)
{
    dialup *d = user;
    (void)rate;
    if (d->phase == DIALUP_SYNC) {
        sync_lines(d);
    }
}

static uint8_t port_dce_lines(void *user)
{
    dialup *d = user;
    if (d->phase == DIALUP_SYNC) {
        // As a null modem cable: the computer's DTR is DSR and CD, RTS is CTS.
        return (d->host_rts ? IRCOMM_CTS : 0) | (d->host_dtr ? IRCOMM_DSR | IRCOMM_CD : 0);
    }
    bool carrier = d->mdm.state == MODEM_ONLINE || d->mdm.state == MODEM_ONLINE_COMMAND
        || (d->direct && d->phase == DIALUP_PPP);
    return IRCOMM_CTS | IRCOMM_DSR | (carrier ? IRCOMM_CD : 0);
}

static const ircomm_port_ops port_ops = {
    .opened = port_opened,
    .closed = port_closed,
    .from_guest = port_from_guest,
    .to_guest = port_to_guest,
    .guest_lines = port_lines,
    .lines = port_dce_lines,
    .guest_rate = port_rate,
};

bool dialup_init(dialup *d, irlmp *lmp, ias_server *ias, uint8_t cooked_lsap, uint8_t raw_lsap,
                 const dialup_ops *ops, void *user)
{
    memset(d, 0, sizeof(*d));
    d->ops = ops;
    d->user = user;
    d->host_dtr = d->host_rts = true;
    modem_init(&d->mdm, NULL, &line_ops, d);
    return ircomm_init(&d->comm, lmp, ias, cooked_lsap, raw_lsap, &port_ops, d);
}

// An incoming link with IrCOMM open that isn't a sync's, nor one a sync claim
// may still take.
static bool lossy_can_drop(const dialup *d)
{
    return d->comm.lmp->lap->state == IRLAP_NRM_S && d->comm.mode != IRCOMM_CLOSED
           && d->phase != DIALUP_SYNC && !(d->fresh && d->sync_claim != DIALUP_SYNC_NONE);
}

void dialup_poll(dialup *d)
{
    if (d->lossy_drop) {
        d->lossy_drop = false;
        if (lossy_can_drop(d)) {   // a sync may have taken it since
            irlap_disconnect_now(d->comm.lmp->lap);
            event(d, DIALUP_EV_LOSSY_DROP, (int)d->lossy_sent, NULL);
        }
    }
    bool full = d->phase == DIALUP_DATA && d->ops->data_full && d->ops->data_full(d->user);
    if (d->phase == DIALUP_SYNC) {
        full = d->ops->sync_full && d->ops->sync_full(d->user);
    }
    ircomm_hold(&d->comm, full);
    if (d->fresh && d->route_len && reached(now_ms(d), d->route_at + DIALUP_ROUTE_MS)) {
        route_fall_back(d, now_ms(d));
    }
    if (d->phase == DIALUP_SYNC) {
        return;
    }
    if (d->direct) {
        if (d->phase == DIALUP_DOWN) {
            end_direct(d);
        }
        return;
    }
    modem_service(&d->mdm, now_ms(d));
}

void dialup_dial_done(dialup *d, modem_result r, bool data)
{
    if (!d->held) {
        return;
    }
    d->held = false;
    d->data_call = r == MODEM_CONNECT && data;
    if (!d->data_call) {
        d->data_owed = false;
    }
    modem_dial_done(&d->mdm, r, now_ms(d));
}

static bool carrying(const dialup *d)
{
    return d->phase == DIALUP_PPP || d->phase == DIALUP_DATA || d->phase == DIALUP_SYNC;
}

size_t dialup_send(dialup *d, const uint8_t *data, size_t n)
{
    if (!carrying(d)) {
        return 0;
    }
    size_t room = DIALUP_OUT_BUF - d->out_len;
    if (n > room) {
        n = room;
    }
    out_push(d, data, n);
    return n;
}

size_t dialup_send_room(const dialup *d)
{
    return carrying(d) ? DIALUP_OUT_BUF - d->out_len : 0;
}

void dialup_hang_up(dialup *d)
{
    if (d->phase == DIALUP_LOGIN || d->phase == DIALUP_PPP || d->phase == DIALUP_DATA) {
        d->phase = DIALUP_DOWN;
        d->out_len = 0;
    }
}

bool dialup_online(const dialup *d)
{
    return d->phase == DIALUP_PPP;
}

bool dialup_set_sync(dialup *d, dialup_sync claim, uint16_t gen)
{
    if (claim != DIALUP_SYNC_NONE && (d->sync_claim == DIALUP_SYNC_NONE || gen != d->sync_gen)) {
        d->host_dtr = d->host_rts = true;
    }
    d->sync_claim = claim;
    d->sync_gen = gen;
    if (d->fresh && d->route_len && claim != d->route_kind) {
        route_fall_back(d, now_ms(d));
    }
    if (d->phase != DIALUP_SYNC || (claim == d->sync_kind && gen == d->link_gen)) {
        return false;
    }
    d->releasing = true;
    ircomm_close(&d->comm);
    d->releasing = false;
    return true;
}

void dialup_sync_lines(dialup *d, bool dtr, bool rts, uint32_t rate)
{
    d->host_dtr = dtr;
    d->host_rts = rts;
    if (rate && d->phase == DIALUP_SYNC) {
        ircomm_set_rate(&d->comm, rate);
    }
}

void dialup_lap_down(dialup *d, bool by_peer)
{
    d->lap_by_peer = by_peer;
}

bool dialup_link_lossy(dialup *d, uint32_t sent)
{
    if (sent > DIALUP_LOSSY_EARLY_FRAMES || !lossy_can_drop(d)) {
        return false;
    }
    d->lossy_drop = true;
    d->lossy_sent = sent;
    return true;
}

bool dialup_syncing(const dialup *d)
{
    return d->phase == DIALUP_SYNC;
}
