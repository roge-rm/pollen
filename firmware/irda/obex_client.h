// SPDX-License-Identifier: GPL-3.0-or-later
// IrOBEX 1.2 client, written from the spec: Connect, a Put of one object,
// then Disconnect. The body is pulled through the read callback a packet at
// a time, so the object never has to be in RAM. Only the response code of
// each reply is used (and the max packet of the Connect reply).
//
// One request is outstanding at a time and the next goes when its reply is
// in. No allocation and no platform calls. Same threading as obex: call
// everything from the task that runs irlap.
#ifndef OBEX_CLIENT_H
#define OBEX_CLIENT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "obex.h"

// Name sent, in UTF-16 units with its NUL. Longer names are cut at a
// character, so Name, Type and Length always fit the 255-byte smallest packet.
#define OBEX_CLIENT_MAX_NAME (OBEX_NAME_UNITS + 1)
// Reply bytes kept; the rest of a longer reply is skipped.
#define OBEX_CLIENT_RX_KEEP 64

// read's answer when it failed.
#define OBEX_READ_ERROR (-1)

typedef enum obex_client_result {
    OBEX_CLIENT_OK,
    OBEX_CLIENT_REFUSED,     // the peer answered with an error, code given
    OBEX_CLIENT_READ_ERROR,  // read failed or the object ended early
    OBEX_CLIENT_ABORTED,     // obex_client_abort
    OBEX_CLIENT_LINK_LOST,   // obex_client_reset before the end
    OBEX_CLIENT_BAD_REPLY,   // a reply we can't follow
} obex_client_result;

typedef struct obex_client_ops {
    // Writes a whole packet to the transport. False if there's no room
    // right now; it's tried again from obex_client_pump.
    bool (*send)(void *user, const uint8_t *data, size_t n);
    // Fills buf with up to n bytes of the object from offset off. Returns
    // the bytes read (fewer only at the end) or OBEX_READ_ERROR.
    long (*read)(void *user, uint32_t off, uint8_t *buf, size_t n);
    // Optional, after each Put packet's reply: body bytes the peer has.
    void (*progress)(void *user, uint32_t done, uint32_t total);
    // Once per obex_client_put that returned true. code is the peer's
    // response code for OBEX_CLIENT_REFUSED and BAD_REPLY, else 0.
    void (*done)(void *user, obex_client_result result, uint8_t code);
} obex_client_ops;

typedef enum obex_client_state {
    OBEX_CLIENT_IDLE,
    OBEX_CLIENT_CONNECTING,     // Connect sent
    OBEX_CLIENT_PUTTING,        // a Put packet sent
    OBEX_CLIENT_ABORTING,       // Abort sent
    OBEX_CLIENT_DISCONNECTING,  // Disconnect sent
} obex_client_state;

typedef struct obex_client {
    const obex_client_ops *ops;
    void *user;
    obex_client_state state;

    // The object.
    uint8_t name[2 * OBEX_CLIENT_MAX_NAME];   // UTF-16BE with its NUL
    size_t name_len;
    char type[OBEX_MAX_TYPE];
    uint32_t length;
    uint32_t sent;          // body bytes in packets sent so far
    uint32_t acked;         // body bytes the peer has answered for
    bool final_sent;

    uint16_t tx_limit;      // the transport's largest packet
    uint16_t peer_max;      // the peer's max packet, from its Connect reply

    // The packet being sent; held while send says there's no room.
    uint8_t pkt[OBEX_MAX_PACKET];
    size_t pkt_len;
    bool pkt_waiting;

    // The outcome once known, reported when the exchange is over.
    obex_client_result result;
    uint8_t code;
    bool abort_wanted;

    // Reply reassembly: the first OBEX_CLIENT_RX_KEEP bytes of a packet of
    // need bytes.
    uint8_t rx[OBEX_CLIENT_RX_KEEP];
    size_t have, need;
} obex_client;

void obex_client_init(obex_client *c, const obex_client_ops *ops, void *user);
// Starts Connect, a Put of length bytes named name (UTF-8) with type (an
// ASCII MIME type, or NULL or "" for none), then Disconnect. tx_limit is
// the largest packet the transport takes in one send, at least 255.
// False if busy or tx_limit is too small.
bool obex_client_put(obex_client *c, const char *name, const char *type, uint32_t length,
                     size_t tx_limit);
// Reply bytes from the transport, any slice of the stream.
void obex_client_rx(obex_client *c, const uint8_t *data, size_t n);
// Sends a packet held for transport room. Cheap if nothing is held.
void obex_client_pump(obex_client *c);
// Stops the Put: Abort goes after the reply being waited for, then
// Disconnect, and done reports OBEX_CLIENT_ABORTED.
void obex_client_abort(obex_client *c);
// The transport went. Ends with done if busy: the result already known if
// only the Disconnect was left, else OBEX_CLIENT_LINK_LOST.
void obex_client_reset(obex_client *c);
bool obex_client_busy(const obex_client *c);

// UTF-8 to UTF-16BE with a NUL, cut at a whole character to fit outsz.
// Bad bytes become U+FFFD. Returns the bytes written, NUL included.
size_t obex_utf8_to_utf16be(const char *in, uint8_t *out, size_t outsz);
// UTF-16 units in a UTF-8 string, NUL not counted. More than
// OBEX_NAME_UNITS means the name will be cut when sent.
size_t obex_utf16_units(const char *in);

#endif
