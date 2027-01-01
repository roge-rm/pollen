// SPDX-License-Identifier: GPL-3.0-or-later
// IrLAP for one connection at a time (IrDA Lite style), primary or secondary,
// over SIR at 9600 to 115200. No allocation and no platform calls: bytes,
// time and baud changes go through the callbacks in irlap_ops.
//
// Threading: every irlap_* call on one link must come from the same task.
// Callbacks are made from inside irlap_rx, irlap_poll and the request calls.
#ifndef IRLAP_H
#define IRLAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "sir.h"

// Largest information field we accept and send. One of 64, 128, 256, 512,
// 1024 or 2048.
#ifndef IRLAP_MAX_DATA
#define IRLAP_MAX_DATA 2048
#endif
// Frames the upper layer can queue for sending, the unacknowledged one included.
#ifndef IRLAP_TXQ_DEPTH
#define IRLAP_TXQ_DEPTH 2
#endif
// Devices kept from one discovery.
#ifndef IRLAP_MAX_DEVICES
#define IRLAP_MAX_DEVICES 8
#endif
// Most received bytes the platform holds before calling irlap_rx, such as
// the UART's rx-full threshold. Timers wait this long for a frame arriving.
#ifndef IRLAP_RX_CHUNK
#define IRLAP_RX_CHUNK 16
#endif
// irlap_disconnect_now's DISC tries and the wait for an answer to each.
#define IRLAP_QUICK_DISC_TRIES 2
#define IRLAP_QUICK_DISC_MS 500
// Reply start times the primary keeps for its early re-poll.
#define IRLAP_LAT_N 16
// A link above IRLAP_LOSSY_BAUD is lossy once we've sent IRLAP_LOSSY_FRAMES I
// frames on it and more than IRLAP_LOSSY_PCT percent of them were sent again.
// Its peer then goes on the lossy list, IRLAP_LOSSY_N entries in RAM, oldest
// replaced, and later connections with it offer IRLAP_LOSSY_BAUD at most. An
// entry lasts IRLAP_LOSSY_MS from when it was added or last matched. A peer
// matches by address, or by discovery nickname and hints, as some PDAs take a
// new address now and then; a name match adds an entry for the new address.
#define IRLAP_LOSSY_BAUD 57600
#define IRLAP_LOSSY_FRAMES 20
#define IRLAP_LOSSY_PCT 15
#define IRLAP_LOSSY_N 8
#define IRLAP_LOSSY_MS (30u * 60 * 1000)
#define IRLAP_MAX_NICKNAME 22
#define IRLAP_MAX_HINTS 4

// Baud rate bits, as in the negotiation parameter.
#define IRLAP_BAUD_9600   0x02
#define IRLAP_BAUD_19200  0x04
#define IRLAP_BAUD_38400  0x08
#define IRLAP_BAUD_57600  0x10
#define IRLAP_BAUD_115200 0x20
#define IRLAP_BAUD_SIR_ALL 0x3e

typedef struct irlap_device {
    uint32_t addr;
    uint8_t hints[IRLAP_MAX_HINTS];
    uint8_t hint_len;
    uint8_t charset;
    char nickname[IRLAP_MAX_NICKNAME + 1];
} irlap_device;

// A lossy list entry. dev.hint_len is 0 when there was no discovery info;
// such an entry only matches by address.
typedef struct irlap_lossy_entry {
    irlap_device dev;           // dev.addr 0 for a free entry
    uint32_t seen_ms;           // added or last matched
} irlap_lossy_entry;

typedef enum irlap_reason {
    IRLAP_REASON_USER,       // we asked for it
    IRLAP_REASON_REMOTE,     // the peer sent DISC, RD or DM
    IRLAP_REASON_TIMEOUT,    // nothing heard for the disconnect time
    IRLAP_REASON_FAILED,     // connect got no UA, the peer refused, or
                             // nothing came after our UA
    IRLAP_REASON_PROTOCOL,   // bad Nr, FRMR or a frame we can't follow
} irlap_reason;

typedef struct irlap_ops {
    // Platform. send must queue all n bytes; set_baud must wait until bytes
    // already sent have left the UART before changing speed.
    void (*send)(void *user, const uint8_t *buf, size_t n);
    uint32_t (*now_ms)(void *user);
    void (*set_baud)(void *user, uint32_t baud);
    uint32_t (*random)(void *user);   // optional, a built-in generator if NULL

    // Upper layer, all optional.
    // A primary found us; dev is its slot 0xff discovery info.
    void (*discovery_indication)(void *user, const irlap_device *dev);
    // Our discovery finished or was stopped. media_busy: it never started, the
    // air was busy.
    void (*discovery_confirm)(void *user, const irlap_device *devs, int n, bool media_busy);
    // A primary wants to connect. Return false to refuse with DM.
    bool (*connect_indication)(void *user, uint32_t peer);
    // The link is up, either role, at the agreed speed.
    void (*connect_confirm)(void *user, uint32_t peer, uint32_t baud);
    // data is only valid during the call.
    void (*data_indication)(void *user, const uint8_t *data, size_t n);
    void (*disconnect_indication)(void *user, irlap_reason reason);
    // The primary reset the link with an SNRM: sequence numbers start over
    // and frames queued for sending are dropped.
    void (*reset_indication)(void *user);
    // peer went on the lossy list: resent of sent I frames on this link at
    // baud, or all 0 when added with irlap_lossy_add.
    void (*lossy)(void *user, uint32_t peer, uint32_t baud, uint32_t resent, uint32_t sent);
    // A connection with peer is capped to IRLAP_LOSSY_BAUD by a list entry
    // matched by nickname and hints, as its address is new. The entry takes
    // peer's address.
    void (*lossy_name_match)(void *user, uint32_t peer, const irlap_device *dev);
} irlap_ops;

typedef struct irlap_config {
    uint32_t addr;            // device address, 0 for a random one
    uint8_t hints[IRLAP_MAX_HINTS];
    uint8_t hint_len;         // 1 to 4, extension bits are set for you
    const char *nickname;     // ASCII, cut to IRLAP_MAX_NICKNAME
    uint8_t baud_mask;        // IRLAP_BAUD_* bits we allow, 9600 always added
    uint16_t data_size;       // largest frame we take, 0 for IRLAP_MAX_DATA
    uint16_t max_turn_ms;     // 500, 250, 100 or 50; 0 for 500
    uint16_t min_turn_us;     // our receiver recovery time, rounded up to a step
    uint8_t disconnect_s;     // 3, 8, 12, 16, 20, 25, 30 or 40; 0 for 40
    uint8_t slots;            // discovery slots: 1, 6, 8 or 16; 0 for 6
    uint16_t idle_poll_ms;    // primary's wait between polls when idle; 0 for 100
} irlap_config;

// Negotiated link values. tx_* is what we may send, rx_* what the peer may send.
typedef struct irlap_qos {
    uint32_t baud;
    uint16_t tx_data_size;
    uint16_t rx_data_size;
    uint8_t tx_window;
    uint8_t peer_window;      // largest window the peer offered, 1 to 7
    uint16_t tx_max_turn_ms;  // how long the peer lets us hold the line
    uint16_t peer_min_turn_us;
    uint8_t tx_xbofs;         // additional BOFs the peer wants, at our speed
    uint16_t disconnect_ms;
} irlap_qos;

typedef struct irlap_txq_entry {
    uint16_t len;
    uint8_t data[IRLAP_MAX_DATA];
} irlap_txq_entry;

typedef enum irlap_state {
    IRLAP_NDM,          // not connected, answering discovery
    IRLAP_MEDIA_SENSE,  // waiting for a quiet air before our discovery
    IRLAP_QUERY,        // sending our discovery slots
    IRLAP_SETUP,        // SNRM sent, waiting for UA
    IRLAP_NRM_P,        // connected as primary
    IRLAP_PCLOSE,       // primary sent DISC, waiting for UA
    IRLAP_NRM_S,        // connected as secondary
} irlap_state;

typedef struct irlap {
    const irlap_ops *ops;
    void *user;
    irlap_config cfg;
    char nickname[IRLAP_MAX_NICKNAME + 1];
    uint32_t addr;
    uint32_t rng;
    uint8_t max_turn_bit, min_turn_bit;   // what we announce
    uint8_t slot_code;                    // discovery flags for cfg.slots

    irlap_state state;
    uint32_t baud;
    uint32_t last_rx_ms;        // any byte heard, for media busy
    uint32_t last_frame_ms;     // last valid frame for this link
    uint32_t deadline;          // current timer
    bool timer_on;
    uint32_t state_start_ms;
    uint32_t tx_busy_ms;        // how long the last frame we sent takes on air

    // Our discovery.
    uint8_t slot;
    irlap_device devs[IRLAP_MAX_DEVICES];
    int ndevs;

    // Answering someone else's discovery.
    uint32_t disc_peer;
    uint8_t disc_slot;
    bool disc_active;
    bool disc_replied;
    uint32_t disc_last_ms;
    uint8_t disc_last_slot;

    // Connection.
    uint32_t peer;
    uint8_t caddr;              // connection address, 7 bits
    irlap_qos qos;
    uint8_t vs, vr;
    bool unacked;               // txq head is sent and waiting for an ack
    bool retransmit;            // the peer asked for it again
    bool remote_busy;
    bool local_busy;
    bool disc_request;
    bool quick_close;           // DISC (or RD) at once, drop the link if unanswered
    uint32_t quick_end_ms;      // secondary: when an unanswered RD drops the link
    irlap_reason close_reason;
    bool waiting_f;             // primary: poll sent, waiting for F
    bool got_data;              // primary: last exchange carried data
    bool ua_wait;               // secondary: UA sent, no frame heard yet
    uint8_t retries;
    uint8_t setup_mask;         // primary: speeds offered in this connection's SNRMs

    // Primary's early re-poll: when the peer hasn't started a reply by a few
    // times its recent slowest start, poll again without waiting for the
    // F-timer. Times in ms.
    uint32_t tx_end_ms;         // when the last frame we sent is off the air
    uint32_t poll_end_ms;       // the same for this round's poll
    uint32_t orig_end_ms;       // the poll before the first early re-poll
    bool rx_seen;               // a byte has come since this round's poll
    bool early_sent;            // this round's poll is an early re-poll
    uint8_t early_recent;       // polls left in which a garbled reply counts as a collision
    uint16_t lat[IRLAP_LAT_N];  // last reply starts, from the end of our poll
    uint8_t lat_n, lat_pos;
    uint8_t early_mult;         // wait is this times the slowest start; 3, doubled per collision
    uint8_t early_clean;        // replies since the last collision or halving
    bool cycle_early;           // an early re-poll went in this poll cycle
    bool cycle_suspect;         // this cycle may draw a second, late answer
    bool last_suspect;          // ...the cycle before did
    bool resend_doubt;          // the resend asked for counts in i_resent_dup
    bool resend_busy;           // ...this one too, as an RNR asked for it
    uint16_t out_len, echo_pos; // out's length and how much has come back as echo

    // Counts for the log, kept across links.
    uint32_t i_sent;            // I frames we sent, resends included
    uint32_t i_resent;          // ...of them sent again: the first never got there
    uint32_t i_resent_dup;      // sent again but not counted in i_resent: asked
                                // for by what may be a late second answer to
                                // an early re-poll, so the frame may have got
                                // there, or by a busy peer's RNR
    uint32_t early_repolls;
    uint32_t f_expiries;        // primary's F-timer ran out
    uint32_t early_backoffs;    // collisions after an early re-poll
    uint32_t stale_replies;     // replies that began too soon to answer our last poll

    // The lossy list and this link's counts for it.
    uint32_t link_i_base, link_resent_base;   // i_sent and i_resent at link up
    bool link_lossy;            // this link's peer is on the list
    irlap_lossy_entry lossy[IRLAP_LOSSY_N];
    uint8_t lossy_next;         // the entry replaced next
    // The peer's discovery info, for matching the list by name: from our
    // discovery for a link we start, from the primary's last discovery XID
    // (disc_info) for one it starts. hint_len 0 when there's none.
    irlap_device peer_dev;
    irlap_device disc_info;

    irlap_txq_entry txq[IRLAP_TXQ_DEPTH];
    uint8_t txq_head, txq_count;

    sir_decoder dec;
    uint8_t out[SIR_ENCODED_MAX(2 + IRLAP_MAX_DATA, 160)];
} irlap;

void irlap_init(irlap *l, const irlap_config *cfg, const irlap_ops *ops, void *user);

// Feed received bytes. Valid frames are acted on and may cause a send.
void irlap_rx(irlap *l, const uint8_t *buf, size_t n);
// Call often (every few ms) to run timers and queued sends.
void irlap_poll(irlap *l);

// Primary side.
void irlap_discovery_request(irlap *l);
// Connect to a discovered device. Returns false if not in NDM.
bool irlap_connect_request(irlap *l, uint32_t peer);
// The same, offering only the speeds in baud_mask (IRLAP_BAUD_* bits) as
// well as the config's limit. For this connection only.
bool irlap_connect_request_max(irlap *l, uint32_t peer, uint8_t baud_mask);

// Either side. Returns false if not connected, too big or the queue is full.
bool irlap_data_request(irlap *l, const uint8_t *data, size_t n);
int irlap_tx_room(const irlap *l);
size_t irlap_max_data(const irlap *l);
// Tell the peer we can't take data for now (RNR). We can still send ours.
void irlap_set_local_busy(irlap *l, bool busy);
void irlap_disconnect_request(irlap *l);
// Primary: drops the frames queued for sending and sends DISC at the next
// chance, without waiting for a reply to the poll out now. With no UA or DM
// after IRLAP_QUICK_DISC_TRIES DISCs, IRLAP_QUICK_DISC_MS apart, the link is
// dropped here with IRLAP_REASON_USER. Secondary: RD at the next poll, and
// the link is dropped the same way if no DISC comes within the same time.
// Otherwise as irlap_disconnect_request.
void irlap_disconnect_now(irlap *l);

// Puts peer on the lossy list, if it isn't already, with the link's
// discovery info if peer is this link's peer.
void irlap_lossy_add(irlap *l, uint32_t peer);
// Whether peer's address is on the list and not expired.
bool irlap_lossy_has(const irlap *l, uint32_t peer);
// Is the resent share of sent I frames over the lossy threshold?
bool irlap_lossy_share(uint32_t resent, uint32_t sent);

bool irlap_connected(const irlap *l);
// Primary: how long after our poll leaves the air the early re-poll waits
// for a reply to start, 0 while it's off (too few replies measured yet).
uint32_t irlap_early_wait(const irlap *l);
uint32_t irlap_addr(const irlap *l);

// Parses an XID frame (address and control included, FCS not). Returns true
// for a discovery XID and fills the fields.
typedef struct irlap_xid {
    bool command;
    uint32_t src, dst;
    uint8_t flags, slot, version;
    bool has_info;
    irlap_device info;
} irlap_xid;
bool irlap_parse_xid(const uint8_t *f, size_t n, irlap_xid *x);

#endif
