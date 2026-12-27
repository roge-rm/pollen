// SPDX-License-Identifier: GPL-3.0-or-later
// Raw mode of the IR host link (docs/ir-host.md): the host's TX bursts out
// of the IR port and what the port hears back to the host, with Pollen's
// own IrDA stack stopped. Plain C with time and the UART injected, so the
// piece, queue, status and echo rules run in the host tests.
//
// Two tasks share it. The session's task (irhost.c) is the producer of a
// raw_queue: TX and SET_RX as the host sent them, each stamped with the time
// it came. The irda task is the consumer and runs a raw_link: it writes the
// bytes to the UART, changes speed, sends TX_DONE, RX_SET and RX, and keeps
// the receiver muted while its own bursts go out. Times are microseconds.
#ifndef RAWLINK_H
#define RAWLINK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "bytering.h"

// The queue's ring, and the TX bytes it holds at most (CAPS tx_queue). The
// ring is bigger so entry headers and the reserve below always fit.
#define RAW_RING_SIZE   65536
#define RAW_TX_QUEUE    32768
// Ring room TX bytes leave free, so a SET_RX or a refusal still fits.
#define RAW_RESERVE     1024
// A burst whose next piece doesn't come within this long ends there.
#define RAW_LATE_US     100000
// The receiver stays muted this long after a TX burst's last bit has left.
// The MCP2122 decodes a pulse within one bit time and the S3 has the byte
// half a bit after its stop bit, both covered by the bit time added at the
// end of TX plus this. Pollen's peers wait at least the 0.5 ms minimum
// turnaround before answering, so nothing real comes in this window.
#define RAW_ECHO_GUARD_US 100
// RX pieces: at most this many bytes, or this long from a piece's first byte.
#define RAW_PIECE_MAX   64
#define RAW_PIECE_US    5000
// A burst ends after 4 byte times of quiet, and at least this long.
#define RAW_QUIET_MIN_US 1000
// Bytes written to the UART ahead of the wire: this long at the burst's
// speed, and at least RAW_AHEAD_MIN bytes. Keeps release quick at 9600.
#define RAW_AHEAD_US    50000
#define RAW_AHEAD_MIN   64
// Bursts written whose last bit hasn't left yet.
#define RAW_INFLIGHT    16

// TX flags and TX_DONE statuses.
#define RAW_MORE 0x01
enum { RAW_SENT = 0, RAW_BAD_BAUD = 1, RAW_CUT = 2, RAW_FULL = 3 };
// RX error bits.
#define RAW_RX_FRAMING 0x01
#define RAW_RX_OVERFLOW 0x02
#define RAW_RX_ECHO    0x04

// --- The queue from the session to the irda task ---

// Entries: u8 kind, u16 payload length, u64 time it came, payload.
enum { RAWQ_TX = 1, RAWQ_SET_RX = 2, RAWQ_FULL = 3, RAWQ_START = 4 };
#define RAWQ_HDR 11

typedef struct {
    bytering ring;
    uint32_t in;            // TX bytes ever queued, the producer's
    uint32_t out;           // TX bytes ever taken, the consumer's
    uint32_t limit;         // RAW_TX_QUEUE
} raw_queue;

// size must be a power of two.
void rawq_init(raw_queue *q, uint8_t *buf, uint32_t size, uint32_t limit);

// Producer. A TX payload as the host sent it (seq, baud, flags, bytes; len at
// least 9): queued if it fits, else a FULL entry for it, so the irda task ends
// the burst in order. RAWQ_NO_ROOM if even that didn't fit.
enum { RAWQ_QUEUED, RAWQ_REFUSED, RAWQ_NO_ROOM };
int rawq_put_tx(raw_queue *q, const uint8_t *p, size_t len, uint64_t now_us);
// Producer. SET_RX's baud; false if there's no room.
bool rawq_put_set_rx(raw_queue *q, uint32_t baud, uint64_t now_us);
// Producer. A new raw claim, number gen: the irda task drops what's before it.
bool rawq_put_start(raw_queue *q, uint16_t gen, uint64_t now_us);

// Consumer, with no raw claim: drops the entries an ended claim left, up to
// the next START.
void rawq_drain(raw_queue *q);

// --- The irda task's side ---

typedef struct {
    // Bytes to the UART; never more than it can take at once.
    void (*write)(void *ctx, const uint8_t *d, size_t n);
    // The last byte written has left the UART.
    bool (*tx_idle)(void *ctx);
    // Moves the UART and the 16XCLK to baud; only called with TX idle.
    void (*set_baud)(void *ctx, uint32_t baud);
    // Drops what the receiver holds and says how many bytes that was.
    size_t (*rx_flush)(void *ctx);
    // A whole message to the host.
    void (*send)(void *ctx, const uint8_t *msg, size_t n);
    void *ctx;
} raw_io;

typedef struct {
    uint32_t seq;
    uint8_t status;
    uint32_t pos;           // bytes written when it ended
    uint64_t pred;          // when its last byte should leave
} raw_done;

typedef struct {
    uint32_t tx_bytes, tx_bursts;
    uint32_t bad_baud, cut, full, dropped;  // TX_DONE 1, 2, 3; bytes of ended bursts
    uint32_t rx_bytes, rx_bursts, rx_pieces;
    uint32_t echo;          // bytes heard while muted
    uint32_t framing, overflow;
    uint32_t lost;          // messages to the host with no room
} raw_counts;

// What raw_step wants next: call again at time at. precise: a TX_DONE or the
// end of a mute is due, so wait for it closely instead of by ticks.
typedef struct {
    uint64_t at;
    bool precise;
} raw_wait;

typedef struct {
    raw_io io;
    raw_queue *q;
    uint32_t baud;
    bool on;
    bool seeking;           // dropping entries until START gen
    uint16_t gen;

    // TX.
    bool entry;             // writing a TX entry's bytes
    uint32_t entry_left;
    bool entry_more;
    bool open;              // a burst waits for more pieces
    uint32_t seq;
    uint64_t last_arrival;  // its last piece came then
    bool dropping;          // the rest of an ended burst is thrown away
    uint32_t drop_seq;
    uint32_t written;       // bytes ever written to the UART
    uint64_t busy_until;    // when the last byte written should leave
    uint64_t seen_busy;     // last time the UART was known busy
    bool tx_active;         // bytes written since the UART was last idle
    raw_done done[RAW_INFLIGHT];
    int ndone;
    bool muted;
    uint64_t mute_until;
    bool echo_flag;         // set bit 2 on the next RX piece

    // RX.
    uint8_t piece[RAW_PIECE_MAX];
    uint8_t plen;
    uint64_t piece_start;
    bool rx_burst;          // bytes heard and no last piece yet
    uint64_t last_end;      // end of the last byte heard
    uint8_t rx_err;

    raw_counts n;
} raw_link;

// The irda task takes the IR for claim gen, at 9600 (the caller has set it).
void raw_start(raw_link *r, const raw_io *io, raw_queue *q, uint16_t gen, uint32_t baud);
// The claim has gone: the queue's entries are dropped. TX still in the UART
// is the caller's to wait for.
void raw_stop(raw_link *r);
// Bytes heard: n of them, the last ending at last_end_us, with error bits
// (RAW_RX_FRAMING, RAW_RX_OVERFLOW) for them. n may be 0 for an error alone.
void raw_rx(raw_link *r, const uint8_t *d, size_t n, uint64_t last_end_us, uint8_t errs);
// Moves TX along, ends bursts and RX pieces that are due. Call after the
// UART's events, and again by the time it returns.
raw_wait raw_step(raw_link *r, uint64_t now_us);

// The SIR speeds; true for 9600, 19200, 38400, 57600 and 115200.
bool raw_baud_ok(uint32_t baud);
// One byte's time on the wire (8N1), in microseconds, rounded down.
uint32_t raw_byte_us(uint32_t baud);

#endif
