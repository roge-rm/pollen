// SPDX-License-Identifier: GPL-3.0-or-later
// Ported from Frond's core/src/common/ir/IrLmp.h (C++ to C), with the
// outgoing connect added.
//
// IrLMP's multiplexer (IrLMP 1.1 section 4) on top of irlap: LSAPs bound to
// callbacks, connect, data and disconnect both ways. One connection a local
// LSAP. No allocation and no platform calls.
//
// Threading: call everything from the task that runs irlap. The platform
// forwards irlap's connect_confirm, data_indication and disconnect_indication
// to irlmp_link_up, irlmp_lap_data and irlmp_link_down, and calls irlmp_poll
// after each irlap_poll.
#ifndef IRLMP_H
#define IRLMP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "irlap.h"

// LSAPs that can be bound at once.
#ifndef IRLMP_MAX_LSAPS
#define IRLMP_MAX_LSAPS 8
#endif
// PDUs IrLMP holds while irlap's queue is full. One is kept for control PDUs.
#ifndef IRLMP_TXQ_DEPTH
#define IRLMP_TXQ_DEPTH 4
#endif
// Control PDUs held when the queue above is full, sent before any more data.
#ifndef IRLMP_CTLQ_DEPTH
#define IRLMP_CTLQ_DEPTH 4
#endif
// Connect user data, both ways (IrLMP 1.1 section 4.3.2).
#define IRLMP_MAX_CONNECT_DATA 60

// Disconnect reasons (section 4.4.2).
#define IRLMP_USER_REQUEST       0x01
#define IRLMP_LAP_DISCONNECT     0x02
#define IRLMP_DATA_DISCONNECTED  0x06
#define IRLMP_NO_CLIENT          0x08

#define IRLMP_IAS_LSAP 0x00
#define IRLMP_CONNECTIONLESS 0x70

// Per-LSAP callbacks, all optional except where said. user is the one given
// to irlmp_bind. data is only valid during the call.
typedef struct irlmp_lsap_ops {
    // The peer connects from peer_lsap. Fill reply with up to
    // IRLMP_MAX_CONNECT_DATA bytes and set *reply_len. Return false to refuse.
    // Unset refuses every connect.
    bool (*connect_indication)(void *user, uint8_t peer_lsap, const uint8_t *data, size_t n,
                               uint8_t *reply, size_t *reply_len);
    // Our irlmp_connect_request was accepted; data is the peer's user data.
    void (*connect_confirm)(void *user, const uint8_t *data, size_t n);
    void (*data_indication)(void *user, const uint8_t *data, size_t n);
    // The peer disconnected or refused our connect, or the link went.
    // Not called for our own irlmp_disconnect_request.
    void (*disconnect_indication)(void *user, uint8_t reason);
    // Called while connected after each received PDU and from irlmp_poll,
    // so the service can queue data.
    void (*pump)(void *user);
} irlmp_lsap_ops;

typedef enum irlmp_lsap_state {
    IRLMP_LSAP_IDLE,
    IRLMP_LSAP_CONNECTING,   // our connect request sent
    IRLMP_LSAP_CONNECTED,
} irlmp_lsap_state;

typedef struct irlmp_lsap {
    bool bound;
    uint8_t lsap;
    uint8_t peer;
    irlmp_lsap_state state;
    const irlmp_lsap_ops *ops;
    void *user;
} irlmp_lsap;

typedef struct irlmp_txq_entry {
    uint16_t len;
    uint8_t data[IRLAP_MAX_DATA];
} irlmp_txq_entry;

typedef struct irlmp_ctlq_entry {
    uint8_t len;
    uint8_t data[4 + IRLMP_MAX_CONNECT_DATA];
} irlmp_ctlq_entry;

typedef struct irlmp {
    irlap *lap;
    irlmp_lsap lsaps[IRLMP_MAX_LSAPS];
    irlmp_txq_entry txq[IRLMP_TXQ_DEPTH];
    uint8_t txq_head, txq_count;
    irlmp_ctlq_entry ctlq[IRLMP_CTLQ_DEPTH];
    uint8_t ctlq_head, ctlq_count;
    unsigned connects;    // connects accepted from peers, for tests and logs
} irlmp;

void irlmp_init(irlmp *m, irlap *lap);

// Binds a local LSAP (0x00 to 0x6f). Returns false if it's taken, out of
// range or the table is full.
bool irlmp_bind(irlmp *m, uint8_t lsap, const irlmp_lsap_ops *ops, void *user);
void irlmp_unbind(irlmp *m, uint8_t lsap);
// The lowest free LSAP from 0x01 up for an outgoing connect, as Palm picks
// them, or 0xff if none. Bind servers first so they keep their numbers.
uint8_t irlmp_free_lsap(const irlmp *m);

// From irlap's callbacks. An irlap reset is link_down then link_up.
void irlmp_link_up(irlmp *m);
void irlmp_link_down(irlmp *m);
void irlmp_lap_data(irlmp *m, const uint8_t *data, size_t n);
// After each irlap_poll: moves held PDUs on to irlap and pumps services.
void irlmp_poll(irlmp *m);

// Connects bound local LSAP lsap to peer_lsap with up to
// IRLMP_MAX_CONNECT_DATA bytes of user data. The answer comes as
// connect_confirm or disconnect_indication.
bool irlmp_connect_request(irlmp *m, uint8_t lsap, uint8_t peer_lsap, const uint8_t *data, size_t n);
// Sends pre then data as one PDU's user data; pre may be NULL. Returns false
// if not connected, too big or there's no room (see irlmp_tx_room).
// Services that stream, like Tiny TP, leave one slot of room for IAS.
bool irlmp_data_request(irlmp *m, uint8_t lsap, const uint8_t *pre, size_t pre_n,
                        const uint8_t *data, size_t n);
void irlmp_disconnect_request(irlmp *m, uint8_t lsap, uint8_t reason);

bool irlmp_connected(const irlmp *m, uint8_t lsap);
// Some LSAP other than IAS's is connected or connecting: a service such as
// IrCOMM or OBEX uses the link.
bool irlmp_in_use(const irlmp *m);
// Most user data bytes in one PDU on this link, 0 with no link.
size_t irlmp_max_data(const irlmp *m);
// Data PDUs that can be queued now.
int irlmp_tx_room(const irlmp *m);

#endif
