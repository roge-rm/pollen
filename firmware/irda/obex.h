// SPDX-License-Identifier: GPL-3.0-or-later
// IrOBEX 1.2 over a byte stream, written from the spec. Server side:
// Connect, Disconnect, Put (streamed to the platform), Abort, and a refusal
// for everything else. The client is in obex_client.h.
//
// OBEX over Tiny TP with no MaxSduSize means no Tiny TP SAR: one OBEX packet
// can span several SDUs, so obex_rx takes any slice of the stream and
// reassembles packets by their own length field. One packet at a time is
// held, at most OBEX_MAX_PACKET bytes; a file is never buffered.
//
// No allocation and no platform calls. Same threading as tinytp: call
// everything from the task that runs irlap.
#ifndef OBEX_H
#define OBEX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Largest packet we take, offered to the peer in our Connect reply.
#ifndef OBEX_MAX_PACKET
#define OBEX_MAX_PACKET 4096
#endif
// Name as UTF-8 with its NUL; longer names are cut at a character.
#define OBEX_MAX_NAME 256
// Longest name we send or store, in UTF-16 units without the NUL. It keeps
// Name, Type and Length within the 255-byte smallest packet when sending;
// stored names are cut to it too, so a name goes both ways unchanged.
#define OBEX_NAME_UNITS 79
// Replies held while the transport has no room.
#define OBEX_OUT_HELD 16
// Type (an ASCII MIME type) with its NUL; longer ones are cut.
#define OBEX_MAX_TYPE 64

// Opcodes, with the final bit where it's always set.
#define OBEX_OP_CONNECT    0x80
#define OBEX_OP_DISCONNECT 0x81
#define OBEX_OP_PUT        0x02
#define OBEX_OP_GET        0x03
#define OBEX_OP_SETPATH    0x85
#define OBEX_OP_SESSION    0x87
#define OBEX_OP_ABORT      0xff
#define OBEX_FINAL         0x80

// Response codes, final bit set.
#define OBEX_RSP_CONTINUE        0x90
#define OBEX_RSP_SUCCESS         0xa0
#define OBEX_RSP_BAD_REQUEST     0xc0
#define OBEX_RSP_FORBIDDEN       0xc3
#define OBEX_RSP_NOT_FOUND       0xc4
#define OBEX_RSP_NOT_ACCEPTABLE  0xc6
#define OBEX_RSP_TOO_LARGE       0xcd
#define OBEX_RSP_UNSUPPORTED     0xcf
#define OBEX_RSP_INTERNAL_ERROR  0xd0
#define OBEX_RSP_NOT_IMPLEMENTED 0xd1
#define OBEX_RSP_UNAVAILABLE     0xd3
#define OBEX_RSP_DATABASE_FULL   0xe0

// Header IDs. The top two bits give the encoding: 00 UTF-16BE text and 01
// bytes, both with a 2-byte length, 10 one byte, 11 four bytes.
#define OBEX_HI_COUNT       0xc0
#define OBEX_HI_NAME        0x01
#define OBEX_HI_TYPE        0x42
#define OBEX_HI_LENGTH      0xc3
#define OBEX_HI_TIME        0x44
#define OBEX_HI_DESCRIPTION 0x05
#define OBEX_HI_TARGET      0x46
#define OBEX_HI_BODY        0x48
#define OBEX_HI_END_OF_BODY 0x49
#define OBEX_HI_WHO         0x4a
#define OBEX_HI_CONNECTION  0xcb

// put_begin's and put_ready's answer to hold the reply until obex_resume.
#define OBEX_WAIT (-1)

// Callbacks. send is required, the rest are optional; with no put_begin
// every Put is refused. Strings and data are only valid during the call.
typedef struct obex_ops {
    // Writes bytes of a packet to the transport, all or none. False if
    // there's no room; the reply is held and tried again from obex_resume.
    bool (*send)(void *user, const uint8_t *data, size_t n);
    // The peer connected or disconnected at the OBEX level.
    void (*connect)(void *user, uint8_t version, uint16_t peer_max);
    void (*disconnect)(void *user);
    // A Put's first body bytes are here. name is UTF-8, "" if none was
    // given; type is "" if none; length is -1 if not given. Return 0 to
    // take it, a response code (e.g. OBEX_RSP_FORBIDDEN) to refuse, or
    // OBEX_WAIT to hold the packet and ask again from obex_resume.
    int (*put_begin)(void *user, const char *name, const char *type, int64_t length);
    // Body bytes, in order. Copy them; never called with 0 bytes.
    void (*put_data)(void *user, const uint8_t *data, size_t n);
    // The Put ended: ok after End-of-Body, not ok after Abort, an error,
    // Disconnect or obex_reset. Called once for each accepted put_begin.
    void (*put_end)(void *user, bool ok);
    // Asked before each Put reply once put_begin took it, also after
    // put_end(true) for the last one. Return 0 to reply now, OBEX_WAIT to
    // hold the reply until obex_resume, or a response code to fail the Put.
    // Holding the reply is the flow control: the peer sends nothing more of
    // the Put until it hears back.
    int (*put_ready)(void *user);
    // A Put still waiting in put_begin was dropped, so put_end won't come.
    void (*put_abandon)(void *user);
} obex_ops;

typedef enum obex_put_state {
    OBEX_PUT_IDLE,
    OBEX_PUT_HEADERS,   // Put started, no body yet, put_begin not called
    OBEX_PUT_BODY,      // put_begin took it
    OBEX_PUT_ENDED,     // put_end(true) called, final reply to send
} obex_put_state;

typedef struct obex {
    const obex_ops *ops;
    void *user;
    bool connected;
    uint8_t peer_version;
    uint16_t peer_max;     // the peer's max packet, 255 until Connect

    // Packet reassembly: have bytes of a packet of need bytes (0 until the
    // length is in). skip counts down an oversized packet being dropped.
    uint8_t pkt[OBEX_MAX_PACKET];
    size_t have, need, skip;
    uint8_t skip_op;

    // The Put under way.
    obex_put_state put;
    char name[OBEX_MAX_NAME];
    char type[OBEX_MAX_TYPE];
    int64_t length;
    // A reply held by put_ready: its code once ready.
    bool waiting;
    uint8_t wait_code;
    // A Put packet held by put_begin's OBEX_WAIT, still in pkt.
    size_t held_len;
    bool held_final;
    // Bytes came while a Put was held, so the next packet is out of turn.
    bool out_of_turn;
    // Reply bytes the transport had no room for.
    uint8_t out[OBEX_OUT_HELD];
    size_t out_len;

    // Counts for tests and logs.
    unsigned packets, puts_ok, puts_failed;
} obex;

void obex_init(obex *o, const obex_ops *ops, void *user);
// Bytes from the transport, any slice of the stream.
void obex_rx(obex *o, const uint8_t *data, size_t n);
// Sends replies held for room, and asks put_begin or put_ready again for a
// held Put. Cheap if nothing is held.
void obex_resume(obex *o);
// The transport connected or went: ends a Put with put_end(false) and
// drops any partial packet.
void obex_reset(obex *o);
bool obex_waiting(const obex *o);

// Walks the headers in p[0..n). Returns false at the end or on a bad
// header (*bad set). Text and byte headers give their payload in val and
// val_len, one and four byte headers give theirs in num.
typedef struct obex_header {
    uint8_t hi;
    const uint8_t *val;
    size_t val_len;
    uint32_t num;
} obex_header;
bool obex_next_header(const uint8_t *p, size_t n, size_t *pos, obex_header *h, bool *bad);

// UTF-16BE (up to a NUL or n bytes) to UTF-8 in out, cut at a whole
// character to fit outsz with its NUL. Bad surrogates become U+FFFD.
// Returns the bytes written, NUL not counted.
size_t obex_utf16be_to_utf8(const uint8_t *in, size_t n, char *out, size_t outsz);

#endif
