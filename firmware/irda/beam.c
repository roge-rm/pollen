// SPDX-License-Identifier: GPL-3.0-or-later
// Sends one object to a PDA over OBEX. See beam.h.
#include "beam.h"
#include <string.h>

// Hint byte 2's OBEX bit, after a first byte with the extension bit.
#define HINT_EXT  0x80
#define HINT_OBEX 0x20

static uint32_t now(const beam *b)
{
    return b->lap->ops->now_ms(b->lap->user);
}

static void set_stage(beam *b, beam_stage s)
{
    b->stage = s;
    if (b->ops->stage) {
        b->ops->stage(b->user, s, &b->dev);
    }
}

static void finish(beam *b, beam_result r, uint8_t code)
{
    b->stage = BEAM_IDLE;
    b->retry = b->cancel = b->lap_closing = b->restart = false;
    if (b->ops->done) {
        b->ops->done(b->user, r, code);
    }
}

// Closes Tiny TP and then the link, reporting r once irlap is down. For a
// restart there's no Tiny TP or IrLMP close: what's queued is dropped and
// irlap sends DISC at once, dropping the link itself if nothing answers.
// Not from an irlmp or irlap callback when restarting.
static void close_with(beam *b, beam_result r, uint8_t code)
{
    if (b->stage == BEAM_CLOSING || b->stage == BEAM_IDLE) {
        return;
    }
    b->result = r;
    b->code = code;
    b->close_start = now(b);
    set_stage(b, BEAM_CLOSING);
    if (b->restart) {
        irlmp_link_down(b->lmp);   // LSAPs idle, queues empty, Tiny TP and IAS reset
        b->lap_closing = true;
        irlap_disconnect_now(b->lap);
        return;
    }
    ias_client_close(&b->ias);
    tinytp_disconnect_request(&b->tp, IRLMP_USER_REQUEST);
    beam_poll(b);
}

// The link is down after close_with: done, or discovery again for a restart
// (from beam_poll, outside irlap's callback).
static void closed(beam *b)
{
    if (!b->restart || b->cancel) {
        finish(b, b->cancel && b->restart ? BEAM_CANCELLED : b->result, b->code);
        return;
    }
    b->restart = b->lap_closing = false;
    b->slow = true;
    b->tries = 0;
    b->retry = true;
    b->retry_at = now(b) + BEAM_RESTART_WAIT_MS;   // the PDA back to listening
    b->stage = BEAM_DISCOVERING;   // start_discovery reports it
}

// What a lost channel means at this point.
static beam_result lost(const beam *b, beam_result otherwise)
{
    if (b->cancel) {
        return BEAM_CANCELLED;
    }
    return irlap_connected(b->lap) ? otherwise : BEAM_LINK_LOST;
}

// --- OBEX client ---

static bool obex_send(void *user, const uint8_t *data, size_t n)
{
    beam *b = user;
    return tinytp_send_stream(&b->tp, data, n);
}

static long obex_read(void *user, uint32_t off, uint8_t *buf, size_t n)
{
    beam *b = user;
    return b->ops->read(b->user, off, buf, n);
}

static void obex_progress(void *user, uint32_t done, uint32_t total)
{
    beam *b = user;
    if (b->ops->progress) {
        b->ops->progress(b->user, done, total);
    }
}

static void obex_done(void *user, obex_client_result r, uint8_t code)
{
    static const beam_result map[] = {
        [OBEX_CLIENT_OK] = BEAM_OK,
        [OBEX_CLIENT_REFUSED] = BEAM_REFUSED,
        [OBEX_CLIENT_READ_ERROR] = BEAM_READ_ERROR,
        [OBEX_CLIENT_ABORTED] = BEAM_CANCELLED,
        [OBEX_CLIENT_LINK_LOST] = BEAM_LINK_LOST,
        [OBEX_CLIENT_BAD_REPLY] = BEAM_BAD_REPLY,
    };
    beam *b = user;
    beam_result br = map[r];
    if (br == BEAM_LINK_LOST && b->cancel) {
        br = BEAM_CANCELLED;
    }
    close_with(b, br, code);
}

static const obex_client_ops client_ops = {
    .send = obex_send,
    .read = obex_read,
    .progress = obex_progress,
    .done = obex_done,
};

// --- Tiny TP ---

// The largest OBEX packet tinytp_send_stream takes in one go: SDUs of
// tinytp_max_sdu, each with 2 length bytes, in TINYTP_TX_BUF.
static size_t stream_limit(const tinytp *t)
{
    size_t sdu = tinytp_max_sdu(t);
    if (!sdu) {
        return 0;
    }
    size_t whole = TINYTP_TX_BUF / (sdu + 2);
    size_t rest = TINYTP_TX_BUF - whole * (sdu + 2);
    size_t n = whole * sdu + (rest > 2 ? rest - 2 : 0);
    return n < OBEX_MAX_PACKET ? n : OBEX_MAX_PACKET;
}

static void tp_confirm(void *user, const uint8_t *data, size_t n)
{
    (void)data; (void)n;
    beam *b = user;
    if (b->stage != BEAM_OPENING) {
        return;
    }
    // Tiny TP holds the link now, so the IAS connection can go.
    ias_client_close(&b->ias);
    if (b->cancel) {
        close_with(b, BEAM_CANCELLED, 0);
        return;
    }
    set_stage(b, BEAM_SENDING);
    obex_client_init(&b->obex, &client_ops, b);
    if (!obex_client_put(&b->obex, b->name, b->type, b->length, stream_limit(&b->tp))) {
        close_with(b, BEAM_LINK_LOST, 0);   // the channel is too small to carry OBEX
    }
}

static void tp_data(void *user, const uint8_t *sdu, size_t n)
{
    beam *b = user;
    if (b->stage == BEAM_SENDING) {
        obex_client_rx(&b->obex, sdu, n);
    }
}

static void tp_disconnect(void *user, uint8_t reason)
{
    (void)reason;
    beam *b = user;
    if (b->stage == BEAM_OPENING) {
        close_with(b, lost(b, BEAM_NO_OBEX), 0);
    } else if (b->stage == BEAM_SENDING) {
        obex_client_reset(&b->obex);   // its done closes the link
    }
}

static void tp_pump(void *user)
{
    beam *b = user;
    if (b->stage == BEAM_SENDING) {
        obex_client_pump(&b->obex);
    }
}

static const tinytp_ops tp_ops = {
    .connect_confirm = tp_confirm,
    .data_indication = tp_data,
    .disconnect_indication = tp_disconnect,
    .pump = tp_pump,
};

// --- IAS ---

static void ias_done(void *user, uint8_t result, uint32_t value)
{
    beam *b = user;
    if (b->stage != BEAM_QUERYING) {
        ias_client_close(&b->ias);   // kept open otherwise, holding up a close
        return;
    }
    if (b->cancel) {
        close_with(b, BEAM_CANCELLED, 0);
        return;
    }
    if (result == IAS_SUCCESS && value < IRLMP_CONNECTIONLESS) {
        set_stage(b, BEAM_OPENING);
        if (!tinytp_connect_request(&b->tp, (uint8_t)value, NULL, 0)) {
            close_with(b, BEAM_NO_OBEX, 0);
        }
        return;
    }
    // Some devices give their OBEX server under its IrXfer name.
    if (result == IAS_NO_SUCH_CLASS && !b->alt_class && irlap_connected(b->lap)) {
        b->alt_class = true;
        if (ias_client_query(&b->ias, "OBEX:IrXfer", "IrDA:TinyTP:LsapSel", ias_done, b)) {
            return;
        }
    }
    close_with(b, lost(b, BEAM_NO_OBEX), 0);
}

// --- Discovery and the link ---

static void start_discovery(beam *b)
{
    b->tries++;
    b->retry = false;
    set_stage(b, BEAM_DISCOVERING);
    irlap_discovery_request(b->lap);
}

// After a restart: the device sent to before. Its address may have changed,
// so the same nickname and hints count too. Nothing else does, even the only
// device found.
static const irlap_device *pick_again(const beam *b, const irlap_device *devs, int n)
{
    for (int i = 0; i < n; i++) {
        if (devs[i].addr == b->dev.addr) {
            return &devs[i];
        }
    }
    for (int i = 0; i < n; i++) {
        if (strcmp(devs[i].nickname, b->dev.nickname) == 0 && devs[i].hint_len == b->dev.hint_len
            && memcmp(devs[i].hints, b->dev.hints, b->dev.hint_len) == 0) {
            return &devs[i];
        }
    }
    return NULL;
}

static const irlap_device *pick(const beam *b, const irlap_device *devs, int n)
{
    if (b->slow) {
        return pick_again(b, devs, n);
    }
    if (b->want_addr) {
        for (int i = 0; i < n; i++) {
            if (devs[i].addr == b->want_addr) {
                return &devs[i];
            }
        }
        return NULL;
    }
    for (int i = 0; i < n; i++) {
        if (devs[i].hint_len >= 2 && (devs[i].hints[0] & HINT_EXT)
            && (devs[i].hints[1] & HINT_OBEX)) {
            return &devs[i];
        }
    }
    return n > 0 ? &devs[0] : NULL;
}

void beam_discovery_confirm(beam *b, const irlap_device *devs, int n, bool media_busy)
{
    (void)media_busy;
    if (b->stage != BEAM_DISCOVERING || b->retry) {
        return;
    }
    if (b->cancel) {
        finish(b, BEAM_CANCELLED, 0);
        return;
    }
    const irlap_device *d = pick(b, devs, n);
    if (!d) {
        if (b->tries < (b->slow ? BEAM_RESTART_TRIES : BEAM_DISCOVERY_TRIES)) {
            b->retry = true;   // from beam_poll, outside irlap's callback
            if (b->slow) {
                b->retry_at = now(b) + BEAM_RESTART_GAP_MS;
            }
        } else {
            // The device sent to before is gone: the send failed part way.
            finish(b, b->slow ? BEAM_LINK_LOST : BEAM_NO_DEVICE, 0);
        }
        return;
    }
    b->dev = *d;
    set_stage(b, BEAM_CONNECTING);
    uint8_t speeds = b->slow ? (uint8_t)(IRLAP_BAUD_SIR_ALL & ~IRLAP_BAUD_115200) : IRLAP_BAUD_SIR_ALL;
    if (!irlap_connect_request_max(b->lap, b->dev.addr, speeds)) {
        finish(b, BEAM_BUSY, 0);
    }
}

void beam_link_up(beam *b)
{
    if (b->stage != BEAM_CONNECTING || b->lap->state != IRLAP_NRM_P) {
        return;
    }
    if (b->cancel) {
        close_with(b, BEAM_CANCELLED, 0);
        return;
    }
    b->i_base = b->lap->i_sent;
    b->resent_base = b->lap->i_resent;
    set_stage(b, BEAM_QUERYING);
    b->alt_class = false;
    if (!ias_client_query(&b->ias, "OBEX", "IrDA:TinyTP:LsapSel", ias_done, b)) {
        close_with(b, BEAM_NO_OBEX, 0);
    }
}

void beam_link_down(beam *b, irlap_reason reason)
{
    (void)reason;
    switch (b->stage) {
    case BEAM_CONNECTING:
        finish(b, b->cancel ? BEAM_CANCELLED : BEAM_NO_CONNECT, 0);
        break;
    case BEAM_QUERYING:
    case BEAM_OPENING:
    case BEAM_SENDING:
        // irlmp's link_down usually got here first through the callbacks.
        finish(b, b->cancel ? BEAM_CANCELLED : BEAM_LINK_LOST, 0);
        break;
    case BEAM_CLOSING:
        closed(b);
        break;
    default:
        break;
    }
}

// Too many I frames sent again at a high speed: close and start over slower.
// Never once the final Put is built: it may already be queued or with the
// peer, and starting over would give it the object twice.
static void check_loss(beam *b)
{
    if (b->checked || b->slow || b->cancel || b->lap->state != IRLAP_NRM_P
        || (b->stage != BEAM_QUERYING && b->stage != BEAM_OPENING && b->stage != BEAM_SENDING)) {
        return;
    }
    if (b->stage == BEAM_SENDING
        && (b->obex.final_sent || (b->obex.state != OBEX_CLIENT_CONNECTING
                                   && b->obex.state != OBEX_CLIENT_PUTTING))) {
        b->checked = true;
        return;
    }
    uint32_t sent = b->lap->i_sent - b->i_base;
    if (sent < BEAM_CHECK_FRAMES) {
        return;
    }
    b->checked = true;
    uint32_t resent = b->lap->i_resent - b->resent_base;
    if (b->lap->baud <= BEAM_SLOW_BAUD || !irlap_lossy_share(resent, sent)) {
        return;
    }
    irlap_lossy_add(b->lap, b->lap->peer);   // later links with it start slower
    b->restart = true;
    if (b->ops->restart) {
        b->ops->restart(b->user, b->lap->baud, resent, sent);
    }
    close_with(b, BEAM_LINK_LOST, 0);
}

void beam_poll(beam *b)
{
    check_loss(b);
    if (b->stage == BEAM_DISCOVERING && b->retry) {
        if ((int32_t)(now(b) - b->retry_at) < 0) {
            return;
        }
        if (b->lap->state != IRLAP_NDM) {
            finish(b, BEAM_BUSY, 0);   // a PDA connected to us between tries
        } else {
            start_discovery(b);
        }
        return;
    }
    if (b->stage != BEAM_CLOSING || b->lap_closing) {
        return;
    }
    if (!irlap_connected(b->lap)) {
        closed(b);
        return;
    }
    // Let the Tiny TP and IrLMP disconnects go out before the link closes.
    bool sent = !irlmp_connected(b->lmp, b->tp.lsap) && !irlmp_connected(b->lmp, b->ias.lsap)
                && !b->lmp->txq_count
                && !b->lmp->ctlq_count && !b->lap->txq_count;
    if (sent || now(b) - b->close_start >= BEAM_CLOSE_MS) {
        b->lap_closing = true;
        irlap_disconnect_request(b->lap);
    }
}

// --- Setup and control ---

bool beam_init(beam *b, irlap *lap, irlmp *lmp, const beam_ops *ops, void *user)
{
    memset(b, 0, sizeof(*b));
    b->lap = lap;
    b->lmp = lmp;
    b->ops = ops;
    b->user = user;
    obex_client_init(&b->obex, &client_ops, b);
    uint8_t l = irlmp_free_lsap(lmp);
    if (l == 0xff || !ias_client_init(&b->ias, lmp, l)) {
        return false;
    }
    // Palm drops the link when its last LSAP connection closes, so IAS
    // stays connected until Tiny TP is.
    b->ias.keep_open = true;
    l = irlmp_free_lsap(lmp);
    return l != 0xff && tinytp_init(&b->tp, lmp, l, &tp_ops, b);
}

bool beam_start(beam *b, uint32_t addr, const char *name, const char *type, uint32_t length)
{
    if (b->stage != BEAM_IDLE || b->lap->state != IRLAP_NDM) {
        return false;
    }
    size_t k = 0;
    for (; name && name[k] && k + 1 < sizeof(b->name); k++) {
        b->name[k] = name[k];
    }
    b->name[k] = 0;
    k = 0;
    for (; type && type[k] && k + 1 < sizeof(b->type); k++) {
        b->type[k] = type[k];
    }
    b->type[k] = 0;
    b->length = length;
    b->want_addr = addr;
    b->tries = 0;
    b->cancel = b->retry = b->lap_closing = false;
    b->checked = b->restart = b->slow = false;
    b->retry_at = now(b);
    b->result = BEAM_OK;
    b->code = 0;
    memset(&b->dev, 0, sizeof(b->dev));
    start_discovery(b);
    return true;
}

void beam_cancel(beam *b)
{
    bool again = b->cancel;
    b->cancel = true;
    switch (b->stage) {
    case BEAM_DISCOVERING:
        if (b->retry) {
            finish(b, BEAM_CANCELLED, 0);
        } else {
            irlap_disconnect_request(b->lap);   // stops discovery, confirm follows
        }
        break;
    case BEAM_CONNECTING:
        irlap_disconnect_request(b->lap);       // link_down follows
        break;
    case BEAM_QUERYING:
    case BEAM_OPENING:
        close_with(b, BEAM_CANCELLED, 0);
        break;
    case BEAM_SENDING:
        // First an OBEX Abort; a second cancel doesn't wait for the peer.
        if (again) {
            close_with(b, BEAM_CANCELLED, 0);
        } else {
            obex_client_abort(&b->obex);
        }
        break;
    default:
        break;
    }
}

bool beam_busy(const beam *b)
{
    return b->stage != BEAM_IDLE;
}

const char *beam_result_text(beam_result r)
{
    switch (r) {
    case BEAM_OK: return "sent";
    case BEAM_NO_DEVICE: return "no device found";
    case BEAM_NO_CONNECT: return "the device didn't connect";
    case BEAM_NO_OBEX: return "no OBEX service";
    case BEAM_REFUSED: return "refused";
    case BEAM_LINK_LOST: return "link lost";
    case BEAM_READ_ERROR: return "file read failed";
    case BEAM_CANCELLED: return "cancelled";
    case BEAM_BAD_REPLY: return "bad OBEX reply";
    case BEAM_BUSY: return "busy, a PDA connected";
    }
    return "?";
}
