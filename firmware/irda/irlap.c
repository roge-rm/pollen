// SPDX-License-Identifier: GPL-3.0-or-later
// IrLAP, written from the IrLAP 1.1 spec: discovery (XID), connect with
// parameter negotiation (SNRM/UA), I/RR/RNR exchange with window 1 and
// DISC/RD/DM, in either the primary or the secondary role.
#include <string.h>
#include "irlap.h"

#define PF 0x10

// Unnumbered control fields, P/F bit clear.
#define U_SNRM    0x83
#define U_DISC    0x43   // as a response this is RD
#define U_UA      0x63
#define U_FRMR    0x87
#define U_DM      0x0f
#define U_XID_CMD 0x2f
#define U_XID_RSP 0xaf

// Supervisory frames.
#define S_RR   0x01
#define S_RNR  0x05
#define S_REJ  0x09
#define S_SREJ 0x0d

#define BCAST_CADDR 0x7f
#define BCAST_ADDR  0xffffffffu
#define XID_FI      0x01

// Negotiation parameter ids.
#define PI_BAUD      0x01
#define PI_MAX_TURN  0x82
#define PI_DATA_SIZE 0x83
#define PI_WINDOW    0x84
#define PI_BOFS      0x85
#define PI_MIN_TURN  0x86
#define PI_DISCONNECT 0x08

#define NDM_BAUD 9600
#define NDM_XBOFS 10          // before negotiation, about 10 ms at 9600
#define MAX_XBOFS 160
#define MEDIA_QUIET_MS 500    // air must be quiet this long before discovery
#define MEDIA_GIVE_UP_MS 3000
#define SLOT_MS 70            // per discovery slot, after our XID has gone out
#define BUSY_MARGIN_MS 5      // added to the rx chunk time when a frame is coming in
#define CONNECT_GIVE_UP_MS 3000
#define DISC_RETRIES 3
#define FIRST_POLL_MS 20      // lets the secondary finish its speed change
#define UA_WAIT_MS 1000       // secondary: first frame after our UA, or back to NDM
#define IDLE_POLL_MS 100      // primary's idle poll gap when the config gives none
// Primary's early re-poll.
#define EARLY_MIN_SAMPLES 4   // replies measured before it starts
#define EARLY_FLOOR_MS 50     // shortest wait after our poll is off the air
#define EARLY_MULT 3          // wait is this times the slowest recent start
#define EARLY_MULT_MAX 24     // after collisions
#define EARLY_CLEAN 16        // clean replies before a doubled wait halves again
#define EARLY_TRIES 3         // early re-polls in a row, then only the F-timer
#define EARLY_LATE_SLACK_MS 10
#define EARLY_COLLIDE_POLLS 3 // polls after an early re-poll a garbled reply is blamed on it
// Our own frame heard back is echo for this long after it's off the air,
// plus ten characters' time for the UART's receive timeout.
#define ECHO_GUARD_MS 5

static const uint32_t baud_tab[6] = {2400, 9600, 19200, 38400, 57600, 115200};
static const uint16_t max_turn_tab[4] = {500, 250, 100, 50};
static const uint8_t bofs_tab[8] = {48, 24, 12, 5, 3, 2, 1, 0};
static const uint16_t min_turn_tab[8] = {10000, 5000, 1000, 500, 100, 50, 10, 0};
static const uint8_t disc_tab[8] = {3, 8, 12, 16, 20, 25, 30, 40};
static const uint8_t slot_tab[4] = {1, 6, 8, 16};

typedef struct params {
    uint8_t baud, max_turn, data_size, window, bofs, min_turn, disconnect;
} params;

static int highest_bit(unsigned v)
{
    int b = -1;
    while (v) {
        b++;
        v >>= 1;
    }
    return b;
}

static int lowest_bit(unsigned v)
{
    if (!v) {
        return -1;
    }
    int b = 0;
    while (!(v & 1)) {
        b++;
        v >>= 1;
    }
    return b;
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t now(irlap *l)
{
    return l->ops->now_ms(l->user);
}

// True once t has been reached, safe across wrap.
static bool reached(uint32_t nowv, uint32_t t)
{
    return (int32_t)(nowv - t) >= 0;
}

static uint32_t rnd(irlap *l)
{
    if (l->ops->random) {
        return l->ops->random(l->user);
    }
    uint32_t x = l->rng;   // xorshift32
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    l->rng = x;
    return x;
}

static uint32_t new_addr(irlap *l)
{
    uint32_t a;
    do {
        a = rnd(l);
    } while (a == 0 || a == BCAST_ADDR);
    return a;
}

static void set_baud(irlap *l, uint32_t baud)
{
    if (baud != l->baud) {
        l->baud = baud;
        l->ops->set_baud(l->user, baud);
    }
}

static void set_timer(irlap *l, uint32_t ms)
{
    l->deadline = now(l) + l->tx_busy_ms + ms;
    l->timer_on = true;
}

// XBOFs to put in front of a frame: the peer's additional BOFs plus enough
// bytes to cover its minimum turnaround time.
static unsigned xbofs_for(const irlap *l)
{
    if (l->state != IRLAP_NRM_P && l->state != IRLAP_NRM_S && l->state != IRLAP_PCLOSE) {
        return NDM_XBOFS;
    }
    uint32_t mtt = (uint32_t)l->qos.peer_min_turn_us * l->baud / 10;
    unsigned x = l->qos.tx_xbofs + (unsigned)((mtt + 999999) / 1000000);
    return x > MAX_XBOFS ? MAX_XBOFS : x;
}

static void send_frame(irlap *l, const uint8_t *hdr, size_t hlen, const uint8_t *data, size_t dlen)
{
    size_t n = sir_encode(l->out, sizeof(l->out), xbofs_for(l), hdr, hlen, data, dlen);
    if (!n) {
        return;
    }
    uint32_t t = now(l);
    l->ops->send(l->user, l->out, n);
    l->tx_busy_ms = (uint32_t)((n * 10000 + l->baud - 1) / l->baud);
    l->tx_end_ms = t + l->tx_busy_ms;
    l->out_len = (uint16_t)n;
    l->echo_pos = 0;
}

static void send_u(irlap *l, bool command, uint8_t ctl)
{
    uint8_t h[2] = {(uint8_t)(l->caddr << 1 | (command ? 1 : 0)), ctl};
    send_frame(l, h, 2, NULL, 0);
}

static void send_s(irlap *l, bool command, uint8_t type)
{
    uint8_t h[2] = {(uint8_t)(l->caddr << 1 | (command ? 1 : 0)), (uint8_t)(l->vr << 5 | PF | type)};
    send_frame(l, h, 2, NULL, 0);
}

static void send_rr(irlap *l, bool command)
{
    send_s(l, command, l->local_busy ? S_RNR : S_RR);
}

// Same nickname and hints, and there are some to compare.
static bool same_device(const irlap_device *a, const irlap_device *b)
{
    return a->hint_len && a->hint_len == b->hint_len && memcmp(a->hints, b->hints, a->hint_len) == 0
           && strcmp(a->nickname, b->nickname) == 0;
}

// The list entry for peer, or -1: its address, or dev's nickname and hints,
// on an entry added or matched in the last IRLAP_LOSSY_MS. dev may be NULL
// or have no info.
static int lossy_find(const irlap *l, uint32_t peer, const irlap_device *dev, uint32_t t,
                      bool *by_name)
{
    if (!peer) {
        return -1;
    }
    for (int i = 0; i < IRLAP_LOSSY_N; i++) {
        const irlap_lossy_entry *e = &l->lossy[i];
        if (e->dev.addr == peer && t - e->seen_ms <= IRLAP_LOSSY_MS) {
            if (by_name) {
                *by_name = false;
            }
            return i;
        }
    }
    for (int i = 0; dev && i < IRLAP_LOSSY_N; i++) {
        const irlap_lossy_entry *e = &l->lossy[i];
        if (e->dev.addr && t - e->seen_ms <= IRLAP_LOSSY_MS && same_device(&e->dev, dev)) {
            if (by_name) {
                *by_name = true;
            }
            return i;
        }
    }
    return -1;
}

// Adds an entry for peer over the oldest one.
static void lossy_put(irlap *l, uint32_t peer, const irlap_device *dev, uint32_t t)
{
    irlap_lossy_entry *e = &l->lossy[l->lossy_next];
    memset(e, 0, sizeof(*e));
    if (dev && dev->hint_len) {
        e->dev = *dev;
    }
    e->dev.addr = peer;
    e->seen_ms = t;
    l->lossy_next = (uint8_t)((l->lossy_next + 1) % IRLAP_LOSSY_N);
}

// Whether a connection with peer is capped by the list. A match refreshes
// the entry's time, and one by name also adds an entry for peer's address.
static bool lossy_match(irlap *l, uint32_t peer, const irlap_device *dev)
{
    uint32_t t = now(l);
    bool by_name = false;
    int i = lossy_find(l, peer, dev, t, &by_name);
    if (i < 0) {
        return false;
    }
    irlap_lossy_entry *e = &l->lossy[i];
    e->seen_ms = t;
    if (by_name) {
        irlap_device d = *dev;   // dev may not outlast the entry replaced
        d.addr = peer;
        lossy_put(l, peer, &d, t);
        if (l->ops->lossy_name_match) {
            l->ops->lossy_name_match(l->user, peer, &d);
        }
    } else if (dev && dev->hint_len) {
        e->dev = *dev;   // an entry added without info gets it
        e->dev.addr = peer;
    }
    return true;
}

static void lossy_add(irlap *l, uint32_t peer, const irlap_device *dev, uint32_t baud,
                      uint32_t resent, uint32_t sent)
{
    uint32_t t = now(l);
    if (!peer) {
        return;
    }
    int i = lossy_find(l, peer, NULL, t, NULL);
    if (i >= 0) {
        l->lossy[i].seen_ms = t;
        return;
    }
    lossy_put(l, peer, dev, t);
    if (l->ops->lossy) {
        l->ops->lossy(l->user, peer, baud, resent, sent);
    }
}

bool irlap_lossy_share(uint32_t resent, uint32_t sent)
{
    return (uint64_t)resent * 100 > (uint64_t)sent * IRLAP_LOSSY_PCT;
}

// Counts the whole link, either role: the peer goes on the list the first
// time the share is over the threshold.
static void check_lossy(irlap *l)
{
    if (l->link_lossy || l->baud <= IRLAP_LOSSY_BAUD) {
        return;
    }
    uint32_t sent = l->i_sent - l->link_i_base;
    uint32_t resent = l->i_resent - l->link_resent_base;
    if (sent >= IRLAP_LOSSY_FRAMES && irlap_lossy_share(resent, sent)) {
        l->link_lossy = true;
        lossy_add(l, l->peer, &l->peer_dev, l->baud, resent, sent);
    }
}

// Sends the txq head, again if the peer asked for it, with P/F set.
static void send_i(irlap *l, bool command)
{
    irlap_txq_entry *e = &l->txq[l->txq_head];
    uint8_t ns;
    if (l->unacked) {
        ns = (uint8_t)((l->vs - 1) & 7);
        if (l->resend_doubt) {
            l->i_resent_dup++;
            l->cycle_suspect = true;   // its own late answer may come next cycle
        } else if (l->resend_busy) {
            l->i_resent_dup++;
        } else {
            l->i_resent++;
        }
    } else {
        ns = l->vs;
        l->vs = (uint8_t)((l->vs + 1) & 7);
        l->unacked = true;
    }
    l->retransmit = l->resend_doubt = l->resend_busy = false;
    l->i_sent++;
    check_lossy(l);
    uint8_t h[2] = {(uint8_t)(l->caddr << 1 | (command ? 1 : 0)), (uint8_t)(l->vr << 5 | PF | ns << 1)};
    send_frame(l, h, 2, e->data, e->len);
}

static bool can_send_i(const irlap *l)
{
    if (l->remote_busy) {
        return false;
    }
    return l->unacked ? l->retransmit : l->txq_count > 0;
}

static size_t put_info(const irlap *l, uint8_t *p)
{
    size_t n = 0;
    for (int i = 0; i < l->cfg.hint_len; i++) {
        uint8_t h = l->cfg.hints[i] & 0x7f;
        if (i + 1 < l->cfg.hint_len) {
            h |= 0x80;
        }
        p[n++] = h;
    }
    p[n++] = 0x00;   // charset: ASCII
    size_t nl = strlen(l->nickname);
    memcpy(p + n, l->nickname, nl);
    return n + nl;
}

static void parse_info(const uint8_t *p, size_t n, irlap_device *d)
{
    size_t i = 0;
    d->hint_len = 0;
    while (i < n) {
        uint8_t h = p[i++];
        if (d->hint_len < IRLAP_MAX_HINTS) {
            d->hints[d->hint_len++] = h;
        }
        if (!(h & 0x80)) {
            break;
        }
    }
    d->charset = i < n ? p[i++] : 0;
    size_t nl = n - i;
    if (nl > IRLAP_MAX_NICKNAME) {
        nl = IRLAP_MAX_NICKNAME;
    }
    memcpy(d->nickname, p + i, nl);
    d->nickname[nl] = 0;
    while (nl > 0 && d->nickname[nl - 1] == 0) {
        nl--;
    }
    d->nickname[nl] = 0;
}

bool irlap_parse_xid(const uint8_t *f, size_t n, irlap_xid *x)
{
    if (n < 14) {
        return false;
    }
    uint8_t c = f[1] & (uint8_t)~PF;
    if ((c != U_XID_CMD && c != U_XID_RSP) || f[2] != XID_FI) {
        return false;
    }
    memset(x, 0, sizeof(*x));
    x->command = (f[0] & 1) != 0;
    x->src = rd32(f + 3);
    x->dst = rd32(f + 7);
    x->flags = f[11];
    x->slot = f[12];
    x->version = f[13];
    if (n > 14) {
        x->has_info = true;
        parse_info(f + 14, n - 14, &x->info);
        x->info.addr = x->src;
    }
    return true;
}

// Our negotiation parameters. Type 0 values (baud, disconnect) come from the
// masks given; type 1 values say what we can take.
static size_t put_params(const irlap *l, uint8_t *p, uint8_t baud_mask, uint8_t disc_mask)
{
    size_t n = 0;
    int dbits = highest_bit(l->cfg.data_size / 64);
    p[n++] = PI_BAUD;      p[n++] = 1; p[n++] = baud_mask;
    p[n++] = PI_MAX_TURN;  p[n++] = 1; p[n++] = l->max_turn_bit;
    p[n++] = PI_DATA_SIZE; p[n++] = 1; p[n++] = (uint8_t)((1u << (dbits + 1)) - 1);
    p[n++] = PI_WINDOW;    p[n++] = 1; p[n++] = 0x01;
    p[n++] = PI_BOFS;      p[n++] = 1; p[n++] = 0x80;   // no additional BOFs needed
    p[n++] = PI_MIN_TURN;  p[n++] = 1; p[n++] = l->min_turn_bit;
    p[n++] = PI_DISCONNECT; p[n++] = 1; p[n++] = disc_mask;
    return n;
}

static void parse_params(const uint8_t *p, size_t n, params *v)
{
    memset(v, 0, sizeof(*v));
    size_t i = 0;
    while (i + 2 <= n) {
        uint8_t pi = p[i], pl = p[i + 1];
        if (pl == 0 || i + 2 + pl > n) {
            break;
        }
        uint8_t pv = p[i + 2];   // first byte holds every SIR value
        switch (pi) {
        case PI_BAUD:       v->baud = pv; break;
        case PI_MAX_TURN:   v->max_turn = pv; break;
        case PI_DATA_SIZE:  v->data_size = pv; break;
        case PI_WINDOW:     v->window = pv; break;
        case PI_BOFS:       v->bofs = pv; break;
        case PI_MIN_TURN:   v->min_turn = pv; break;
        case PI_DISCONNECT: v->disconnect = pv; break;
        default: break;
        }
        i += 2 + pl;
    }
}

static uint8_t our_baud_mask(const irlap *l)
{
    return (uint8_t)((l->cfg.baud_mask & IRLAP_BAUD_SIR_ALL) | IRLAP_BAUD_9600);
}

// our_baud_mask for a link with peer: IRLAP_LOSSY_BAUD at most if it's listed.
// dev is its discovery info, if any.
static uint8_t peer_baud_mask(irlap *l, uint32_t peer, const irlap_device *dev)
{
    uint8_t m = our_baud_mask(l);
    if (lossy_match(l, peer, dev)) {
        for (int b = 5; b >= 0 && baud_tab[b] > IRLAP_LOSSY_BAUD; b--) {
            m &= (uint8_t)~(1u << b);
        }
    }
    return m;
}

// Starts this link's counts for the lossy list.
static void link_counts_start(irlap *l)
{
    l->link_i_base = l->i_sent;
    l->link_resent_base = l->i_resent;
    l->link_lossy = irlap_lossy_has(l, l->peer);
}

static uint8_t our_disc_mask(const irlap *l)
{
    int top = 0;
    for (int i = 0; i < 8; i++) {
        if (disc_tab[i] <= l->cfg.disconnect_s) {
            top = i;
        }
    }
    return (uint8_t)((1u << (top + 1)) - 1);
}

// Sets qos from the peer's parameters and the agreed type 0 masks. Where a
// type 1 value has several bits, the safest one is used.
static void apply_qos(irlap *l, const params *peer, uint8_t baud_mask, uint8_t disc_mask)
{
    int b = highest_bit(baud_mask & IRLAP_BAUD_SIR_ALL);
    l->qos.baud = b < 1 ? NDM_BAUD : baud_tab[b];
    int d = highest_bit(disc_mask);
    l->qos.disconnect_ms = (uint16_t)((d < 0 ? 3 : disc_tab[d]) * 1000);

    int t = highest_bit(peer->max_turn & 0x0f);
    l->qos.tx_max_turn_ms = t < 0 ? 500 : max_turn_tab[t];
    int m = lowest_bit(peer->min_turn);
    l->qos.peer_min_turn_us = m < 0 ? 10000 : min_turn_tab[m];
    int x = lowest_bit(peer->bofs);
    unsigned bofs = x < 0 ? 12 : bofs_tab[x];
    l->qos.tx_xbofs = (uint8_t)(bofs * l->qos.baud / 115200);
    l->qos.tx_window = 1;
    int w = highest_bit(peer->window & 0x7f);
    l->qos.peer_window = (uint8_t)(w < 0 ? 1 : w + 1);
    l->qos.rx_data_size = l->cfg.data_size;

    int s = highest_bit(peer->data_size & 0x3f);
    uint32_t size = s < 0 ? 64 : 64u << s;
    if (size > IRLAP_MAX_DATA) {
        size = IRLAP_MAX_DATA;
    }
    // A frame has to fit in the time the peer lets us hold the line, even if
    // every byte of header, data and FCS needs an escape.
    uint32_t cap = l->qos.baud / 10 * l->qos.tx_max_turn_ms / 1000;
    uint32_t mtt = (uint32_t)l->qos.peer_min_turn_us * l->qos.baud / 10000000 + 1;
    while (size > 64 && 2 * (size + 4) + 2 + l->qos.tx_xbofs + mtt > cap) {
        size >>= 1;
    }
    l->qos.tx_data_size = (uint16_t)size;
}

static void reset_link(irlap *l)
{
    l->vs = l->vr = 0;
    l->unacked = l->retransmit = false;
    l->remote_busy = l->disc_request = l->quick_close = false;
    l->waiting_f = l->got_data = false;
    l->ua_wait = false;
    l->retries = 0;
    l->txq_head = l->txq_count = 0;
    l->timer_on = false;
    l->rx_seen = l->early_sent = false;
    l->cycle_early = l->cycle_suspect = l->last_suspect = l->resend_doubt = false;
    l->resend_busy = false;
    l->early_recent = 0;
    l->lat_n = l->lat_pos = 0;
    l->early_mult = EARLY_MULT;
    l->early_clean = 0;
}

static void go_ndm(irlap *l, bool notify, irlap_reason why)
{
    l->state = IRLAP_NDM;
    reset_link(l);
    l->local_busy = false;
    set_baud(l, NDM_BAUD);
    if (notify && l->ops->disconnect_indication) {
        l->ops->disconnect_indication(l->user, why);
    }
}

void irlap_init(irlap *l, const irlap_config *cfg, const irlap_ops *ops, void *user)
{
    memset(l, 0, sizeof(*l));
    l->ops = ops;
    l->user = user;
    l->cfg = *cfg;
    if (l->cfg.hint_len < 1 || l->cfg.hint_len > IRLAP_MAX_HINTS) {
        l->cfg.hint_len = 1;
    }
    const char *nick = cfg->nickname ? cfg->nickname : "";
    strncpy(l->nickname, nick, IRLAP_MAX_NICKNAME);
    if (!l->cfg.data_size || l->cfg.data_size > IRLAP_MAX_DATA) {
        l->cfg.data_size = IRLAP_MAX_DATA;
    }
    if (l->cfg.data_size < 64) {
        l->cfg.data_size = 64;
    }
    if (!l->cfg.disconnect_s) {
        l->cfg.disconnect_s = 40;
    }
    if (!l->cfg.max_turn_ms) {
        l->cfg.max_turn_ms = 500;
    }
    if (!l->cfg.idle_poll_ms) {
        l->cfg.idle_poll_ms = IDLE_POLL_MS;
    }
    l->max_turn_bit = 0x01;
    for (int i = 0; i < 4; i++) {
        if (max_turn_tab[i] >= l->cfg.max_turn_ms) {
            l->max_turn_bit = (uint8_t)(1u << i);
        }
    }
    l->min_turn_bit = 0x01;
    for (int i = 0; i < 8; i++) {
        if (min_turn_tab[i] >= l->cfg.min_turn_us) {
            l->min_turn_bit = (uint8_t)(1u << i);
        }
    }
    int si = 1;
    for (int i = 0; i < 4; i++) {
        if (slot_tab[i] == cfg->slots) {
            si = i;
        }
    }
    l->slot_code = (uint8_t)si;

    uint32_t t = ops->now_ms(user);
    l->rng = (cfg->addr ^ t ^ 0x9e3779b9u) | 1;
    l->addr = cfg->addr ? cfg->addr : new_addr(l);
    l->baud = 0;
    set_baud(l, NDM_BAUD);
    sir_decoder_init(&l->dec);
    l->last_rx_ms = t;
    l->state = IRLAP_NDM;
    l->early_mult = EARLY_MULT;
}

// --- Secondary: answering discovery and SNRM ---

static void send_xid(irlap *l, bool command, uint32_t dst, uint8_t flags, uint8_t slot, bool info)
{
    uint8_t f[14 + IRLAP_MAX_HINTS + 1 + IRLAP_MAX_NICKNAME];
    f[0] = (uint8_t)(BCAST_CADDR << 1 | (command ? 1 : 0));
    f[1] = (command ? U_XID_CMD : U_XID_RSP) | PF;
    f[2] = XID_FI;
    wr32(f + 3, l->addr);
    wr32(f + 7, dst);
    f[11] = flags;
    f[12] = slot;
    f[13] = 0x00;   // IrLAP version
    size_t n = 14;
    if (info) {
        n += put_info(l, f + 14);
    }
    send_frame(l, f, n, NULL, 0);
}

static void xid_as_secondary(irlap *l, const irlap_xid *x)
{
    if (x->dst != BCAST_ADDR && x->dst != l->addr) {
        return;
    }
    uint32_t t = now(l);
    if (x->slot == 0xff) {
        l->disc_active = false;
        if (x->has_info) {
            l->disc_info = x->info;
        }
        if (x->has_info && l->ops->discovery_indication) {
            l->ops->discovery_indication(l->user, &x->info);
        }
        return;
    }
    unsigned slots = slot_tab[x->flags & 3];
    if (x->slot >= slots) {
        return;
    }
    bool fresh = !l->disc_active || l->disc_peer != x->src || x->slot < l->disc_last_slot
                 || t - l->disc_last_ms > 1000;
    if (fresh) {
        if (x->flags & 0x04) {
            l->addr = new_addr(l);   // the primary asked for new addresses
        }
        l->disc_active = true;
        l->disc_peer = x->src;
        l->disc_replied = false;
        l->disc_slot = (uint8_t)(x->slot + rnd(l) % (slots - x->slot));
    }
    l->disc_last_ms = t;
    l->disc_last_slot = x->slot;
    // Answer in our slot, or the next one heard if that XID was lost.
    if (!l->disc_replied && x->slot >= l->disc_slot) {
        l->disc_replied = true;
        send_xid(l, false, x->src, x->flags, x->slot, true);
    }
}

static void snrm_as_secondary(irlap *l, const uint8_t *f, size_t n)
{
    if (n < 11) {
        return;
    }
    uint32_t src = rd32(f + 2), dst = rd32(f + 6);
    uint8_t ca = f[10] >> 1;
    if (dst != l->addr || ca == 0 || ca == BCAST_CADDR) {
        return;
    }
    params peer;
    parse_params(f + 11, n - 11, &peer);
    if (!peer.baud) {
        peer.baud = IRLAP_BAUD_9600;
    }
    if (!peer.disconnect) {
        peer.disconnect = 0x01;
    }
    l->caddr = ca;
    l->peer = src;
    if (l->disc_info.addr == src) {
        l->peer_dev = l->disc_info;
    } else {
        memset(&l->peer_dev, 0, sizeof(l->peer_dev));
    }
    if (l->ops->connect_indication && !l->ops->connect_indication(l->user, src)) {
        send_u(l, false, U_DM | PF);
        return;
    }
    uint8_t bmask = peer.baud & peer_baud_mask(l, src, &l->peer_dev);
    if (!bmask) {
        bmask = IRLAP_BAUD_9600;
    }
    uint8_t dmask = peer.disconnect & our_disc_mask(l);
    if (!dmask) {
        dmask = 0x01;
    }
    reset_link(l);
    l->disc_active = false;
    apply_qos(l, &peer, bmask, dmask);
    link_counts_start(l);

    uint8_t ua[2 + 8 + 24];
    ua[0] = (uint8_t)(ca << 1);
    ua[1] = U_UA | PF;
    wr32(ua + 2, l->addr);
    wr32(ua + 6, src);
    size_t len = 10 + put_params(l, ua + 10, bmask, dmask);
    send_frame(l, ua, len, NULL, 0);   // NDM XBOFs, at 9600

    // If the primary missed the UA it asks again at 9600, which we can't
    // hear at the new speed, so go back to NDM if nothing comes.
    l->state = IRLAP_NRM_S;
    l->last_frame_ms = now(l);
    l->ua_wait = true;
    set_timer(l, UA_WAIT_MS);
    set_baud(l, l->qos.baud);
    if (l->ops->connect_confirm) {
        l->ops->connect_confirm(l->user, l->peer, l->baud);
    }
}

// --- Both roles: sequence numbers ---

// Checks a received Nr against what we have sent. Returns false if it makes
// no sense for window 1. rnr: it came in an RNR.
static bool take_nr(irlap *l, uint8_t nr, bool rnr)
{
    if (l->unacked) {
        if (nr == l->vs) {
            l->unacked = false;
            l->retransmit = l->resend_busy = false;
            l->txq_head = (uint8_t)((l->txq_head + 1) % IRLAP_TXQ_DEPTH);
            l->txq_count--;
            return true;
        }
        if (nr == ((l->vs - 1) & 7)) {
            // Primary: a slow peer that heard both a poll and our early
            // re-poll answers twice, and the second answer comes in the next
            // cycle; the resend it asks for then gets answered twice too.
            // So a resend asked for after such a cycle, with no early re-poll
            // in this one, may be of a frame that arrived.
            l->retransmit = true;
            // A busy peer may drop our frame and say so with RNR. That's flow
            // control, so the resend isn't counted, even if an RR asks again.
            l->resend_busy |= rnr;
            l->resend_doubt = l->state == IRLAP_NRM_P && !l->cycle_early && l->last_suspect;
            return true;
        }
        return false;
    }
    return nr == l->vs;
}

// Takes an I frame. Returns true if it carried new data.
static bool take_i(irlap *l, const uint8_t *f, size_t n)
{
    uint8_t ns = (f[1] >> 1) & 7;
    if (ns != l->vr || l->local_busy) {
        return false;   // a repeat, or we can't take it now; our Nr says so
    }
    l->vr = (uint8_t)((l->vr + 1) & 7);
    if (l->ops->data_indication) {
        l->ops->data_indication(l->user, f + 2, n - 2);
    }
    return true;
}

static void secondary_respond(irlap *l)
{
    if (l->disc_request) {
        send_u(l, false, U_DISC | PF);   // RD
    } else if (can_send_i(l)) {
        send_i(l, false);
    } else {
        send_rr(l, false);
    }
}

static void frame_as_secondary(irlap *l, const uint8_t *f, size_t n)
{
    uint8_t c = f[1];
    bool pf = (c & PF) != 0;
    l->last_frame_ms = now(l);
    l->ua_wait = false;
    l->timer_on = false;
    if ((c & 1) == 0) {
        if (!take_nr(l, c >> 5, false)) {
            l->disc_request = true;
            l->close_reason = IRLAP_REASON_PROTOCOL;
        } else {
            take_i(l, f, n);
        }
    } else if ((c & 3) == 1) {
        if (!take_nr(l, c >> 5, (c & 0x0f) == S_RNR)) {
            l->disc_request = true;
            l->close_reason = IRLAP_REASON_PROTOCOL;
        }
        l->remote_busy = (c & 0x0f) == S_RNR;
    } else {
        uint8_t u = c & (uint8_t)~PF;
        if (u == U_DISC) {
            irlap_reason why = l->disc_request ? l->close_reason : IRLAP_REASON_REMOTE;
            send_u(l, false, U_UA | (c & PF));
            go_ndm(l, true, why);
            return;
        }
        if (u == U_SNRM) {
            // A reset on our connection address: start the sequence numbers
            // over at the same speed and drop what was queued.
            // A close asked for still happens, as quickly as before.
            bool dr = l->disc_request, quick = l->quick_close;
            irlap_reason why = l->close_reason;
            reset_link(l);
            l->disc_request = dr;
            l->quick_close = quick;
            l->close_reason = why;
            send_u(l, false, U_UA | PF);
            if (l->ops->reset_indication) {
                l->ops->reset_indication(l->user);
            }
            return;
        }
        // XID, TEST, UI and the rest are not used on a link, so they only get
        // the poll answered. The spec would have FRMR for ones we don't know.
    }
    if (pf && l->state == IRLAP_NRM_S) {
        secondary_respond(l);
    }
}

// --- Primary ---

uint32_t irlap_early_wait(const irlap *l)
{
    if (l->state != IRLAP_NRM_P || l->lat_n < EARLY_MIN_SAMPLES) {
        return 0;
    }
    uint32_t mx = 0;
    for (int i = 0; i < l->lat_n; i++) {
        if (l->lat[i] > mx) {
            mx = l->lat[i];
        }
    }
    uint32_t w = mx * l->early_mult;
    return w < EARLY_FLOOR_MS ? EARLY_FLOOR_MS : w;
}

static void add_latency(irlap *l, uint32_t ms)
{
    l->lat[l->lat_pos] = (uint16_t)(ms > 0xffff ? 0xffff : ms);
    l->lat_pos = (uint8_t)((l->lat_pos + 1) % IRLAP_LAT_N);
    if (l->lat_n < IRLAP_LAT_N) {
        l->lat_n++;
    }
}

// A reply that met our early re-poll on the air, or came after it: wait
// longer before the next one.
static void early_collision(irlap *l)
{
    l->early_backoffs++;
    l->early_clean = 0;
    l->early_recent = 0;   // one per re-poll
    if (l->early_mult < EARLY_MULT_MAX) {
        l->early_mult = (uint8_t)(l->early_mult * 2);
    }
}

// Starts a round: the poll just sent, early says it's an early re-poll.
static void mark_poll(irlap *l, bool early)
{
    if (early && !l->early_sent) {
        l->orig_end_ms = l->poll_end_ms;
    }
    l->early_sent = early;
    l->poll_end_ms = l->tx_end_ms;
    l->rx_seen = false;
    if (early) {
        l->early_recent = EARLY_COLLIDE_POLLS;
    } else if (l->early_recent) {
        l->early_recent--;
    }
}

// The first byte since our poll: how long the peer took to start.
static void reply_started(irlap *l, uint32_t t)
{
    l->rx_seen = true;
    int32_t lat = (int32_t)(t - l->poll_end_ms);
    if (lat < 0) {
        // Heard while we were still sending.
        if (l->early_recent) {
            early_collision(l);
        }
        return;
    }
    uint32_t mx = 0;
    for (int i = 0; i < l->lat_n; i++) {
        if (l->lat[i] > mx) {
            mx = l->lat[i];
        }
    }
    if (l->early_sent && (uint32_t)lat > 2 * mx + EARLY_LATE_SLACK_MS) {
        // Far slower than usual after an early re-poll: most likely the
        // late reply to the poll before it, so measure from that one.
        early_collision(l);
        add_latency(l, t - l->orig_end_ms);
    } else {
        add_latency(l, (uint32_t)lat);
    }
}

// Primary: whether to poll again now, before the F-timer, as nothing at all
// has come since our poll.
static bool early_due(irlap *l, uint32_t t)
{
    if (l->rx_seen || sir_decoder_busy(&l->dec) || l->retries >= EARLY_TRIES) {
        return false;
    }
    uint32_t w = irlap_early_wait(l);
    if (!w) {
        return false;
    }
    uint32_t at = l->poll_end_ms + w;
    return reached(t, at) && !reached(at, l->deadline);
}

static void primary_send_poll(irlap *l)
{
    l->last_suspect = l->cycle_suspect;
    l->cycle_early = l->cycle_suspect = false;
    if (l->disc_request) {
        send_u(l, true, U_DISC | PF);
        l->state = IRLAP_PCLOSE;
        l->retries = 0;
        if (l->quick_close) {
            l->waiting_f = true;
            set_timer(l, IRLAP_QUICK_DISC_MS);
            return;
        }
    } else if (can_send_i(l)) {
        send_i(l, true);
    } else {
        send_rr(l, true);
    }
    l->waiting_f = true;
    l->got_data = false;
    mark_poll(l, false);
    set_timer(l, l->cfg.max_turn_ms + 100);
}

// Our turn: send at once if there's something to say, or wait a little.
static void primary_turn(irlap *l)
{
    // A wanted resend waits here too while the peer is busy.
    if (l->disc_request || can_send_i(l) || l->got_data) {
        primary_send_poll(l);
    } else {
        set_timer(l, l->cfg.idle_poll_ms);
    }
}

static void frame_as_primary(irlap *l, const uint8_t *f, size_t n)
{
    uint8_t c = f[1];
    bool pf = (c & PF) != 0;
    l->last_frame_ms = now(l);
    if (l->state == IRLAP_PCLOSE) {
        uint8_t u = c & (uint8_t)~PF;
        if (u == U_UA || u == U_DM) {
            go_ndm(l, true, l->close_reason);
        }
        return;
    }
    if (l->quick_close && (c & (uint8_t)~PF) != U_DM) {
        // Closing at once: the answer only hands us the line for the DISC.
    } else if ((c & 1) == 0) {
        if (!take_nr(l, c >> 5, false)) {
            l->disc_request = true;
            l->close_reason = IRLAP_REASON_PROTOCOL;
        } else if (take_i(l, f, n)) {
            l->got_data = true;
        }
    } else if ((c & 3) == 1) {
        if (!take_nr(l, c >> 5, (c & 0x0f) == S_RNR)) {
            l->disc_request = true;
            l->close_reason = IRLAP_REASON_PROTOCOL;
        }
        l->remote_busy = (c & 0x0f) == S_RNR;
    } else {
        uint8_t u = c & (uint8_t)~PF;
        if (u == U_DM) {
            go_ndm(l, true, IRLAP_REASON_REMOTE);
            return;
        }
        if (u == U_DISC) {   // RD: the secondary wants to close
            if (!l->disc_request) {
                l->close_reason = IRLAP_REASON_REMOTE;
            }
            l->disc_request = true;
        } else if (u == U_FRMR) {
            l->disc_request = true;
            l->close_reason = IRLAP_REASON_PROTOCOL;
        }
    }
    if (pf && l->state == IRLAP_NRM_P) {
        l->waiting_f = false;
        l->retries = 0;
        l->timer_on = false;
        if (++l->early_clean >= EARLY_CLEAN && l->early_mult > EARLY_MULT) {
            l->early_mult = (uint8_t)(l->early_mult / 2);
            l->early_clean = 0;
        }
        primary_turn(l);
    }
}

static void send_snrm(irlap *l)
{
    uint8_t f[2 + 9 + 24];
    f[0] = (uint8_t)(BCAST_CADDR << 1 | 1);
    f[1] = U_SNRM | PF;
    wr32(f + 2, l->addr);
    wr32(f + 6, l->peer);
    f[10] = (uint8_t)(l->caddr << 1);
    size_t n = 11 + put_params(l, f + 11, l->setup_mask, our_disc_mask(l));
    send_frame(l, f, n, NULL, 0);
    set_timer(l, l->cfg.max_turn_ms + 100);
}

static void ua_as_primary(irlap *l, const uint8_t *f, size_t n)
{
    if (n < 10 || rd32(f + 2) != l->peer || rd32(f + 6) != l->addr) {
        return;
    }
    params peer;
    parse_params(f + 10, n - 10, &peer);
    uint8_t bmask = peer.baud & l->setup_mask;
    uint8_t dmask = peer.disconnect & our_disc_mask(l);
    if (!bmask) {
        bmask = IRLAP_BAUD_9600;
    }
    if (!dmask) {
        dmask = 0x01;
    }
    reset_link(l);
    apply_qos(l, &peer, bmask, dmask);
    link_counts_start(l);
    l->state = IRLAP_NRM_P;
    l->last_frame_ms = now(l);
    set_baud(l, l->qos.baud);
    l->tx_busy_ms = 0;
    set_timer(l, FIRST_POLL_MS);
    if (l->ops->connect_confirm) {
        l->ops->connect_confirm(l->user, l->peer, l->baud);
    }
}

static void add_device(irlap *l, const irlap_xid *x)
{
    for (int i = 0; i < l->ndevs; i++) {
        if (l->devs[i].addr == x->src) {
            return;
        }
    }
    if (l->ndevs < IRLAP_MAX_DEVICES) {
        l->devs[l->ndevs] = x->info;
        l->devs[l->ndevs].addr = x->src;
        l->ndevs++;
    }
}

// Primary: whether a reply of n bytes (address to data, as decoded) can't
// be the answer to our last poll, as it began before that poll was off the
// air plus our minimum turnaround. A slow peer that heard an early re-poll
// as well answers twice, and the second answer comes this way. Its start is
// taken from when its last byte came less its shortest air time, which is
// never earlier than it really began.
static bool stale_reply(const irlap *l, size_t n)
{
    if (!l->waiting_f) {
        return true;
    }
    uint32_t air = (uint32_t)((n + 4) * 10000 / (l->baud ? l->baud : 9600));
    uint32_t start = l->last_rx_ms - air;
    int m = lowest_bit(l->min_turn_bit);
    uint32_t turn = m < 0 ? 0 : min_turn_tab[m] / 1000;
    // 1 ms for rounding in our own times.
    return (int32_t)(start + 1 - (l->poll_end_ms + turn)) < 0;
}

static void handle_frame(irlap *l, const uint8_t *f, size_t n)
{
    if (n < 2) {
        return;
    }
    bool cmd = (f[0] & 1) != 0;
    uint8_t ca = f[0] >> 1;
    uint8_t u = f[1] & (uint8_t)~PF;
    bool is_u = (f[1] & 3) == 3;
    irlap_xid x;

    switch (l->state) {
    case IRLAP_NDM:
    case IRLAP_MEDIA_SENSE:
        if (!cmd || ca != BCAST_CADDR || !is_u) {
            return;
        }
        if (u == U_XID_CMD && irlap_parse_xid(f, n, &x)) {
            xid_as_secondary(l, &x);
        } else if (u == U_SNRM) {
            if (l->state == IRLAP_MEDIA_SENSE && n >= 11 && rd32(f + 6) == l->addr) {
                // Our discovery never ran; let whoever asked for it know.
                l->state = IRLAP_NDM;
                if (l->ops->discovery_confirm) {
                    l->ops->discovery_confirm(l->user, NULL, 0, false);
                }
                if (l->state != IRLAP_NDM) {
                    return;   // the callback started something new
                }
            }
            snrm_as_secondary(l, f, n);
        }
        break;
    case IRLAP_QUERY:
        if (!cmd && is_u && u == U_XID_RSP && irlap_parse_xid(f, n, &x) && x.dst == l->addr) {
            add_device(l, &x);
        }
        break;
    case IRLAP_SETUP:
        if (cmd || ca != l->caddr || !is_u) {
            return;
        }
        if (u == U_UA) {
            ua_as_primary(l, f, n);
        } else if (u == U_DM) {
            go_ndm(l, true, IRLAP_REASON_FAILED);
        }
        break;
    case IRLAP_NRM_P:
    case IRLAP_PCLOSE:
        if (!cmd && ca == l->caddr) {
            if (l->state == IRLAP_NRM_P && stale_reply(l, n)) {
                // Meant for an earlier poll: keep waiting for the real one.
                l->stale_replies++;
                l->last_frame_ms = now(l);
                l->rx_seen = false;
                return;
            }
            frame_as_primary(l, f, n);
        }
        break;
    case IRLAP_NRM_S:
        if (cmd && ca == l->caddr) {
            frame_as_secondary(l, f, n);
        } else if (cmd && ca == BCAST_CADDR && is_u && u == U_SNRM && n >= 11
                   && rd32(f + 6) == l->addr) {
            // The primary missed our UA and is asking again: start over.
            go_ndm(l, true, IRLAP_REASON_REMOTE);
            snrm_as_secondary(l, f, n);
        }
        break;
    }
}

// How many of buf's first bytes are our own last frame heard back: bytes
// that follow it in order (leading XBOFs may be missed) while it's on the
// air or within the guard after. The first other byte ends the echo.
static size_t echo_len(irlap *l, const uint8_t *buf, size_t n, uint32_t t)
{
    uint32_t guard = ECHO_GUARD_MS + 100000 / (l->baud ? l->baud : 9600);
    if (l->echo_pos >= l->out_len || reached(t, l->tx_end_ms + guard)) {
        return 0;
    }
    size_t i = 0;
    while (i < n && l->echo_pos < l->out_len) {
        while (l->out[l->echo_pos] == SIR_XBOF && buf[i] != SIR_XBOF
               && l->echo_pos + 1 < l->out_len) {
            l->echo_pos++;
        }
        if (buf[i] != l->out[l->echo_pos]) {
            l->echo_pos = l->out_len;
            break;
        }
        l->echo_pos++;
        i++;
    }
    return i;
}

void irlap_rx(irlap *l, const uint8_t *buf, size_t n)
{
    if (!n) {
        return;
    }
    l->last_rx_ms = now(l);
    // Our own echo isn't the peer starting its reply.
    if (echo_len(l, buf, n, l->last_rx_ms) < n && l->state == IRLAP_NRM_P && l->waiting_f
        && !l->rx_seen) {
        reply_started(l, l->last_rx_ms);
    }
    for (size_t i = 0; i < n; i++) {
        size_t fl = sir_decode_byte(&l->dec, buf[i]);
        if (fl) {
            l->tx_busy_ms = 0;
            handle_frame(l, l->dec.buf, fl);
        }
    }
}

// --- Our discovery ---

static void send_query_slot(irlap *l)
{
    send_xid(l, true, BCAST_ADDR, l->slot_code, l->slot, false);
    set_timer(l, SLOT_MS);
}

static void start_query(irlap *l)
{
    l->state = IRLAP_QUERY;
    l->ndevs = 0;
    l->slot = 0;
    send_query_slot(l);
}

static void end_query(irlap *l)
{
    send_xid(l, true, BCAST_ADDR, l->slot_code, 0xff, true);
    l->state = IRLAP_NDM;
    l->timer_on = false;
    if (l->ops->discovery_confirm) {
        l->ops->discovery_confirm(l->user, l->devs, l->ndevs, false);
    }
}

void irlap_poll(irlap *l)
{
    uint32_t t = now(l);
    bool fired = l->timer_on && reached(t, l->deadline);
    // A timer that runs out while a frame is arriving waits for it. The
    // platform hands bytes over up to IRLAP_RX_CHUNK at a time, so allow
    // that many byte times between deliveries, plus a margin.
    uint32_t extend = (uint32_t)((IRLAP_RX_CHUNK * 10000u + l->baud - 1) / l->baud) + BUSY_MARGIN_MS;
    if (fired && sir_decoder_busy(&l->dec) && t - l->last_rx_ms < extend) {
        l->deadline = l->last_rx_ms + extend;
        fired = false;
    }
    if (fired) {
        l->timer_on = false;
        l->tx_busy_ms = 0;
    }

    switch (l->state) {
    case IRLAP_NDM:
        if (l->disc_active && t - l->disc_last_ms > 2000) {
            l->disc_active = false;
        }
        break;
    case IRLAP_MEDIA_SENSE:
        if (t - l->last_rx_ms >= MEDIA_QUIET_MS) {
            start_query(l);
        } else if (t - l->state_start_ms >= MEDIA_GIVE_UP_MS) {
            l->state = IRLAP_NDM;
            if (l->ops->discovery_confirm) {
                l->ops->discovery_confirm(l->user, NULL, 0, true);
            }
        }
        break;
    case IRLAP_QUERY:
        if (fired) {
            if (++l->slot < slot_tab[l->slot_code]) {
                send_query_slot(l);
            } else {
                end_query(l);
            }
        }
        break;
    case IRLAP_SETUP:
        if (fired) {
            if (t - l->state_start_ms >= CONNECT_GIVE_UP_MS) {
                go_ndm(l, true, IRLAP_REASON_FAILED);
            } else {
                send_snrm(l);
            }
        }
        break;
    case IRLAP_NRM_P:
        if (t - l->last_frame_ms >= l->qos.disconnect_ms) {
            go_ndm(l, true, IRLAP_REASON_TIMEOUT);
        } else if (l->waiting_f) {
            if (l->quick_close && (fired || early_due(l, t))) {
                primary_send_poll(l);   // DISC instead of polling again
            } else if (fired) {
                // No answer to our poll: poll again, the reply's Nr says
                // whether our frame got there. Bytes but no frame soon
                // after an early re-poll means the two met on the air.
                l->f_expiries++;
                if (l->rx_seen && l->early_recent) {
                    early_collision(l);
                }
                l->retries++;
                send_rr(l, true);
                mark_poll(l, false);
                set_timer(l, l->cfg.max_turn_ms + 100);
            } else if (early_due(l, t)) {
                // Nothing at all since our poll, long after the peer
                // usually starts: it most likely lost our frame.
                l->early_repolls++;
                l->cycle_early = l->cycle_suspect = true;
                l->retries++;
                send_rr(l, true);
                mark_poll(l, true);
                set_timer(l, l->cfg.max_turn_ms + 100);
            }
        } else if (fired || l->disc_request || can_send_i(l)) {
            primary_send_poll(l);
        }
        break;
    case IRLAP_PCLOSE:
        if (fired) {
            uint8_t tries = l->quick_close ? IRLAP_QUICK_DISC_TRIES : DISC_RETRIES;
            if (++l->retries >= tries || t - l->last_frame_ms >= l->qos.disconnect_ms) {
                go_ndm(l, true, l->close_reason);
            } else {
                send_u(l, true, U_DISC | PF);
                set_timer(l, l->quick_close ? IRLAP_QUICK_DISC_MS : l->cfg.max_turn_ms + 100u);
            }
        }
        break;
    case IRLAP_NRM_S:
        if (fired && l->ua_wait) {
            go_ndm(l, true, IRLAP_REASON_FAILED);
        } else if (l->quick_close && l->disc_request && reached(t, l->quick_end_ms)) {
            go_ndm(l, true, l->close_reason);
        } else if (t - l->last_frame_ms >= l->qos.disconnect_ms) {
            go_ndm(l, true, IRLAP_REASON_TIMEOUT);
        }
        break;
    }
}

void irlap_discovery_request(irlap *l)
{
    if (l->state != IRLAP_NDM) {
        if (l->ops->discovery_confirm) {
            l->ops->discovery_confirm(l->user, NULL, 0, false);
        }
        return;
    }
    l->state = IRLAP_MEDIA_SENSE;
    l->state_start_ms = now(l);
    l->ndevs = 0;
    irlap_poll(l);
}

bool irlap_connect_request(irlap *l, uint32_t peer)
{
    return irlap_connect_request_max(l, peer, IRLAP_BAUD_SIR_ALL);
}

bool irlap_connect_request_max(irlap *l, uint32_t peer, uint8_t baud_mask)
{
    if (l->state != IRLAP_NDM || peer == 0 || peer == BCAST_ADDR) {
        return false;
    }
    reset_link(l);
    l->peer = peer;
    memset(&l->peer_dev, 0, sizeof(l->peer_dev));
    for (int i = 0; i < l->ndevs; i++) {
        if (l->devs[i].addr == peer) {
            l->peer_dev = l->devs[i];
        }
    }
    // Fixed for this connection: irspeed or the lossy list may change before
    // the UA comes.
    l->setup_mask = (uint8_t)((peer_baud_mask(l, peer, &l->peer_dev) & baud_mask) | IRLAP_BAUD_9600);
    do {
        l->caddr = (uint8_t)(rnd(l) & 0x7f);
    } while (l->caddr == 0 || l->caddr == BCAST_CADDR);
    l->state = IRLAP_SETUP;
    l->state_start_ms = now(l);
    send_snrm(l);
    return true;
}

void irlap_lossy_add(irlap *l, uint32_t peer)
{
    if (peer == l->peer && irlap_connected(l)) {
        l->link_lossy = true;
    }
    lossy_add(l, peer, peer == l->peer ? &l->peer_dev : NULL, 0, 0, 0);
}

bool irlap_lossy_has(const irlap *l, uint32_t peer)
{
    return lossy_find(l, peer, NULL, l->ops->now_ms(l->user), NULL) >= 0;
}

bool irlap_connected(const irlap *l)
{
    return l->state == IRLAP_NRM_P || l->state == IRLAP_NRM_S;
}

bool irlap_data_request(irlap *l, const uint8_t *data, size_t n)
{
    if (!irlap_connected(l) || l->disc_request || n > l->qos.tx_data_size
        || l->txq_count >= IRLAP_TXQ_DEPTH) {
        return false;
    }
    irlap_txq_entry *e = &l->txq[(l->txq_head + l->txq_count) % IRLAP_TXQ_DEPTH];
    memcpy(e->data, data, n);
    e->len = (uint16_t)n;
    l->txq_count++;
    return true;
}

int irlap_tx_room(const irlap *l)
{
    return irlap_connected(l) ? IRLAP_TXQ_DEPTH - l->txq_count : 0;
}

size_t irlap_max_data(const irlap *l)
{
    return irlap_connected(l) ? l->qos.tx_data_size : 0;
}

void irlap_set_local_busy(irlap *l, bool busy)
{
    l->local_busy = busy;
}

void irlap_disconnect_request(irlap *l)
{
    switch (l->state) {
    case IRLAP_MEDIA_SENSE:
    case IRLAP_QUERY:
        // Stops our discovery, reporting what was found so far.
        l->state = IRLAP_NDM;
        l->timer_on = false;
        if (l->ops->discovery_confirm) {
            l->ops->discovery_confirm(l->user, l->devs, l->ndevs, false);
        }
        break;
    case IRLAP_SETUP:
        go_ndm(l, true, IRLAP_REASON_USER);
        break;
    case IRLAP_NRM_P:
    case IRLAP_NRM_S:
        if (!l->disc_request) {
            l->disc_request = true;
            l->close_reason = IRLAP_REASON_USER;
        }
        break;
    default:
        break;
    }
}

void irlap_disconnect_now(irlap *l)
{
    if (l->state == IRLAP_NRM_S) {
        // RD goes with the next answer, ahead of anything queued.
        irlap_disconnect_request(l);
        if (!l->quick_close) {
            l->quick_close = true;
            l->quick_end_ms = now(l) + IRLAP_QUICK_DISC_TRIES * IRLAP_QUICK_DISC_MS;
        }
        return;
    }
    if (l->state != IRLAP_NRM_P) {
        irlap_disconnect_request(l);
        return;
    }
    l->txq_head = l->txq_count = 0;
    l->unacked = l->retransmit = false;
    if (!l->disc_request) {
        l->close_reason = IRLAP_REASON_USER;
    }
    l->disc_request = l->quick_close = true;
    if (!l->waiting_f) {
        primary_send_poll(l);
    }
}

uint32_t irlap_addr(const irlap *l)
{
    return l->addr;
}
