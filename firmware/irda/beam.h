// SPDX-License-Identifier: GPL-3.0-or-later
// Sends one object to a PDA: IrLAP discovery as primary, connect to the
// device picked, IAS lookup of its OBEX LSAP, Tiny TP connect, OBEX Connect,
// Put and Disconnect, Tiny TP close and IrLAP disconnect. irlap is then back
// in NDM, answering discovery and connects as a secondary again.
//
// The platform forwards irlap's discovery_confirm, connect_confirm and
// disconnect_indication to beam_discovery_confirm, beam_link_up and
// beam_link_down (after irlmp's own), and calls beam_poll after irlmp_poll.
// No allocation and no platform calls. Same threading as irlmp.
#ifndef BEAM_H
#define BEAM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "irlap.h"
#include "irlmp.h"
#include "ias.h"
#include "tinytp.h"
#include "obex_client.h"

// Discoveries tried before giving up on finding the device.
#define BEAM_DISCOVERY_TRIES 3
// How long the Tiny TP close may take before IrLAP disconnects anyway, in ms.
#define BEAM_CLOSE_MS 2000
// Above BEAM_SLOW_BAUD, once BEAM_CHECK_FRAMES I frames have gone out on the
// link, more than IRLAP_LOSSY_PCT percent of them sent again starts the send
// over at BEAM_SLOW_BAUD. Once per send, and not once the final Put is built.
// The device goes on irlap's lossy list too.
#define BEAM_SLOW_BAUD IRLAP_LOSSY_BAUD
#define BEAM_CHECK_FRAMES IRLAP_LOSSY_FRAMES
// After the link is dropped for a restart: wait this long (ms) so the PDA can
// go back to listening, then discover up to BEAM_RESTART_TRIES times,
// BEAM_RESTART_GAP_MS apart: about 5 s in all.
#define BEAM_RESTART_WAIT_MS 2000
#define BEAM_RESTART_TRIES 5
#define BEAM_RESTART_GAP_MS 500

typedef enum beam_result {
    BEAM_OK,
    BEAM_NO_DEVICE,      // no device found, or not the one asked for
    BEAM_NO_CONNECT,     // the device didn't take our IrLAP connect
    BEAM_NO_OBEX,        // no OBEX in its IAS, or its Tiny TP refused us
    BEAM_REFUSED,        // the OBEX server answered with an error, code given
    BEAM_LINK_LOST,      // the link or the channel went before the end
    BEAM_READ_ERROR,     // the read callback failed
    BEAM_CANCELLED,      // beam_cancel
    BEAM_BAD_REPLY,      // an OBEX reply we can't follow
    BEAM_BUSY,           // a PDA connected to us meanwhile
} beam_result;

typedef enum beam_stage {
    BEAM_IDLE,
    BEAM_DISCOVERING,
    BEAM_CONNECTING,     // IrLAP connect sent
    BEAM_QUERYING,       // IAS query
    BEAM_OPENING,        // Tiny TP connect sent
    BEAM_SENDING,        // OBEX under way
    BEAM_CLOSING,        // Tiny TP closing, then IrLAP disconnect
} beam_stage;

typedef struct beam_ops {
    // The object's bytes, as obex_client_ops.read.
    long (*read)(void *user, uint32_t off, uint8_t *buf, size_t n);
    // Optional. A new stage; dev is the device picked from BEAM_CONNECTING on.
    void (*stage)(void *user, beam_stage stage, const irlap_device *dev);
    // Optional. Body bytes the peer has, after each Put packet.
    void (*progress)(void *user, uint32_t done, uint32_t total);
    // Once per beam_start that returned true. code is the OBEX response
    // code for BEAM_REFUSED and BEAM_BAD_REPLY, else 0.
    void (*done)(void *user, beam_result result, uint8_t code);
    // Optional. The link at baud lost too much (resent of sent I frames), so
    // the send closes it and starts over at BEAM_SLOW_BAUD. The stage goes
    // to BEAM_CLOSING, then BEAM_DISCOVERING, and progress starts from 0.
    void (*restart)(void *user, uint32_t baud, uint32_t resent, uint32_t sent);
} beam_ops;

typedef struct beam {
    irlap *lap;
    irlmp *lmp;
    const beam_ops *ops;
    void *user;
    ias_client ias;
    tinytp tp;
    obex_client obex;

    beam_stage stage;
    uint32_t want_addr;     // 0 for the first device found
    int tries;
    bool retry;             // run discovery again from beam_poll
    irlap_device dev;
    bool alt_class;         // asked IAS for OBEX:IrXfer after OBEX
    bool cancel;
    bool lap_closing;       // irlap_disconnect_request made
    uint32_t close_start;
    beam_result result;
    uint8_t code;

    // Falling back to BEAM_SLOW_BAUD.
    bool checked;           // the loss check is done for this send
    bool restart;           // closing to start over
    bool slow;              // connecting at BEAM_SLOW_BAUD at most
    uint32_t i_base, resent_base;   // irlap's counts at link up
    uint32_t retry_at;      // no discovery retry before this, in ms

    // The object.
    char name[OBEX_MAX_NAME];
    char type[OBEX_MAX_TYPE];
    uint32_t length;
} beam;

// Binds two free LSAPs on lmp for the IAS client and Tiny TP.
bool beam_init(beam *b, irlap *lap, irlmp *lmp, const beam_ops *ops, void *user);
// Sends length bytes as name (UTF-8) with type (NULL or "" for none) to the
// device at addr, or the first one found if addr is 0 (one with the OBEX
// hint first). False if a send is under way or irlap isn't idle in NDM.
bool beam_start(beam *b, uint32_t addr, const char *name, const char *type, uint32_t length);
// Stops the send: OBEX Abort if a Put is under way, else the link is closed.
// done follows with BEAM_CANCELLED.
void beam_cancel(beam *b);
bool beam_busy(const beam *b);

// From irlap's callbacks.
void beam_discovery_confirm(beam *b, const irlap_device *devs, int n, bool media_busy);
void beam_link_up(beam *b);
void beam_link_down(beam *b, irlap_reason reason);
// After each irlmp_poll.
void beam_poll(beam *b);

const char *beam_result_text(beam_result r);

#endif
