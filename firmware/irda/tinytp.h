// SPDX-License-Identifier: GPL-3.0-or-later
// Ported from Frond's core/src/common/ir/TinyTp.h (C++ to C), with the
// outgoing connect and segmenting of our own SDUs added.
//
// Tiny TP (IrDA TinyTP 1.1) on an IrLMP LSAP: credit flow control, and
// segmenting and reassembly of SDUs both ways. Same threading as irlmp.
#ifndef TINYTP_H
#define TINYTP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "irlmp.h"

// Largest SDU we reassemble; longer ones are dropped. Offered to the peer as
// MaxSduSize on our own connects when offer_max_sdu is set.
#ifndef TINYTP_MAX_SDU
#define TINYTP_MAX_SDU 4096
#endif
// Bytes of SDUs waiting for credit, two more for each SDU's length.
#ifndef TINYTP_TX_BUF
#define TINYTP_TX_BUF 4096
#endif
// Credit we give at the start and keep topped up: PDUs the peer may send
// unanswered.
#define TINYTP_INITIAL_CREDIT 7
// Connect user data after Tiny TP's own bytes.
#define TINYTP_MAX_CONNECT_DATA (IRLMP_MAX_CONNECT_DATA - 6)

// All optional except connect_indication on a listening one. data is only
// valid during the call.
typedef struct tinytp_ops {
    // The peer connects. Fill reply with up to TINYTP_MAX_CONNECT_DATA bytes
    // and set *reply_len. Return false to refuse.
    bool (*connect_indication)(void *user, const uint8_t *data, size_t n,
                               uint8_t *reply, size_t *reply_len);
    // Our tinytp_connect_request was accepted.
    void (*connect_confirm)(void *user, const uint8_t *data, size_t n);
    void (*data_indication)(void *user, const uint8_t *sdu, size_t n);
    // The peer disconnected or refused, or the link went, or its connect
    // confirm had no Tiny TP byte (reason 0xff). Not called for our own
    // tinytp_disconnect_request or tinytp_abort.
    void (*disconnect_indication)(void *user, uint8_t reason);
    // Room to send: queue SDUs with tinytp_send.
    void (*pump)(void *user);
} tinytp_ops;

typedef struct tinytp {
    irlmp *lmp;
    uint8_t lsap;
    const tinytp_ops *ops;
    void *user;
    // Credit the peer gave us, credit we gave it and haven't seen used, and
    // credit freed since.
    unsigned send_credit, remote_credit, free_credit;
    // Freed credit is kept back, so the peer stops once it has used what
    // it has (tinytp_hold_credit).
    bool hold;
    // The peer's MaxSduSize, 0 if it gave none (then no segmenting).
    uint32_t peer_max_sdu;
    // SDUs waiting, each a 2-byte length then its bytes; tx_off of the first
    // one is already sent.
    uint8_t txbuf[TINYTP_TX_BUF];
    size_t tx_len, tx_off;
    uint8_t rx[TINYTP_MAX_SDU];
    size_t rx_len;
    bool rx_drop;    // the SDU being reassembled is too long
    // tinytp_disconnect_request is waiting for queued SDUs to go.
    bool closing;
    uint8_t close_reason;
    // Set to send MaxSduSize in our connect requests. Off, the request is
    // just the credit byte, as Palm sends it; a Palm T|X answers a connect
    // with parameters by closing the link.
    bool offer_max_sdu;
} tinytp;

// Binds lsap on lmp.
bool tinytp_init(tinytp *t, irlmp *lmp, uint8_t lsap, const tinytp_ops *ops, void *user);
// Connects to peer_lsap with up to TINYTP_MAX_CONNECT_DATA bytes of user data,
// offering MaxSduSize only if offer_max_sdu is set.
bool tinytp_connect_request(tinytp *t, uint8_t peer_lsap, const uint8_t *data, size_t n);
// Queues an SDU of at most tinytp_max_sdu() bytes; it goes as credit comes.
// Returns false if not connected, too big or there's no room.
bool tinytp_send(tinytp *t, const uint8_t *sdu, size_t n);
size_t tinytp_max_sdu(const tinytp *t);
// Queues a byte stream cut into SDUs of tinytp_max_sdu(), for users like
// OBEX that frame their own data. All or nothing: false if it won't all fit.
bool tinytp_send_stream(tinytp *t, const uint8_t *data, size_t n);
// Bytes free for tinytp_send, its length bytes included.
size_t tinytp_tx_free(const tinytp *t);
// SDUs queued and not yet wholly sent.
size_t tinytp_queued(const tinytp *t);
// Connected and not closing.
bool tinytp_connected(const tinytp *t);
// Sends what's queued, then disconnects. Nothing more can be sent meanwhile.
void tinytp_disconnect_request(tinytp *t, uint8_t reason);
// While held, no credit goes back to the peer: it can still send what it
// has credit for (up to TINYTP_INITIAL_CREDIT PDUs), then waits. Released,
// the credit freed meanwhile goes in the next PDU or a credit update.
void tinytp_hold_credit(tinytp *t, bool hold);
// Disconnects now and drops what's queued.
void tinytp_abort(tinytp *t, uint8_t reason);

#endif
