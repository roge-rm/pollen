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
    irlap_reason close_reason;
    bool waiting_f;             // primary: poll sent, waiting for F
    bool got_data;              // primary: last exchange carried data
    bool ua_wait;               // secondary: UA sent, no frame heard yet
    uint8_t retries;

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

// Either side. Returns false if not connected, too big or the queue is full.
bool irlap_data_request(irlap *l, const uint8_t *data, size_t n);
int irlap_tx_room(const irlap *l);
size_t irlap_max_data(const irlap *l);
// Tell the peer we can't take data for now (RNR). We can still send ours.
void irlap_set_local_busy(irlap *l, bool busy);
void irlap_disconnect_request(irlap *l);

bool irlap_connected(const irlap *l);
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
