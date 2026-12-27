// SPDX-License-Identifier: GPL-3.0-or-later
// The IR host protocol (docs/ir-host.md): message parser and builders, one
// host session and who owns the IR port. Plain C with no ESP-IDF calls, so
// it runs in the host tests; hostlink.c feeds it from USB.
//
// Threading: a session and the irh_owner it shares are used by one task at a
// time; the caller locks. Times are microseconds from the caller's clock.
#ifndef IRHOST_H
#define IRHOST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "bytering.h"
#include "rawlink.h"

#define IRH_MAGIC        0xB7
#define IRH_VERSION      1
#define IRH_HDR          4
#define IRH_MAX_PAYLOAD  4096
#define IRH_MAX_TEXT     255
// A claim with no valid message from its host for this long is dropped.
#define IRH_CLAIM_TIMEOUT_US 30000000ull
// Sync mode: the DATA window each side starts with, and Pollen's buffer
// toward the PDA (the down ring) is this size.
#define IRH_SYNC_WINDOW 4096
// Pollen sends CREDIT once this much room has come back, or all of it.
#define IRH_CREDIT_STEP 1024

// Message types.
enum {
    IRH_HELLO = 0x01, IRH_CLAIM = 0x02, IRH_RELEASE = 0x03, IRH_PING = 0x04, IRH_KEY = 0x05,
    IRH_TX = 0x10, IRH_SET_RX = 0x11,
    IRH_DATA_H = 0x20, IRH_CREDIT_H = 0x21, IRH_LINE_H = 0x22,
    IRH_CAPS = 0x81, IRH_CLAIMED = 0x82, IRH_REFUSED = 0x83, IRH_RELEASED = 0x84,
    IRH_PONG = 0x85, IRH_KEY_OK = 0x86,
    IRH_TX_DONE = 0x90, IRH_RX_SET = 0x91, IRH_RX = 0x92,
    IRH_DATA_P = 0xA0, IRH_CREDIT_P = 0xA1, IRH_LINK_UP = 0xA2, IRH_LINK_DOWN = 0xA3,
    IRH_LINE_P = 0xA4,
    IRH_ERR = 0xFE,
};

// CLAIM modes, and their bits in CAPS modes (bit mode - 1).
enum { IRH_MODE_NONE = 0, IRH_MODE_RAW = 1, IRH_MODE_PALM = 2, IRH_MODE_CE = 3 };
#define IRH_CLAIM_FORCE 0x01

// Who holds the IR, as in REFUSED.
enum { IRH_HOLDER_NONE = 0, IRH_HOLDER_POLLEN = 1, IRH_HOLDER_USB = 2, IRH_HOLDER_TCP = 3 };

// RELEASED reasons.
enum { IRH_REL_ASKED = 0, IRH_REL_CLOSED = 1, IRH_REL_TIMEOUT = 2, IRH_REL_TAKEN = 3 };

// ERR codes.
enum {
    IRH_ERR_BAD = 1, IRH_ERR_BAUD = 2, IRH_ERR_NOT_CLAIMED = 3, IRH_ERR_BUSY = 4,
    IRH_ERR_TOO_LONG = 5, IRH_ERR_VERSION = 6,
};

// CAPS modes bits.
#define IRH_MODES_SYNC (1u << (IRH_MODE_PALM - 1) | 1u << (IRH_MODE_CE - 1))
#define IRH_MODES_RAW  (1u << (IRH_MODE_RAW - 1))

// LINK_UP kinds and LINK_DOWN reasons.
enum { IRH_KIND_PALM = 1, IRH_KIND_CE = 2 };
enum { IRH_DOWN_CLOSED = 0, IRH_DOWN_LOST = 1, IRH_DOWN_RELEASED = 2 };

// LINE bits. From the host: DTR, RTS. From Pollen: the PDA's lines as the
// host's end of a null modem cable sees them.
#define IRH_LINE_DTR 0x01
#define IRH_LINE_RTS 0x02
#define IRH_LINE_DSR 0x01
#define IRH_LINE_CTS 0x02
#define IRH_LINE_CD  0x04
#define IRH_LINE_RI  0x08

// CAPS bauds: bit 0 9600 up to bit 4 115200.
#define IRH_BAUDS_SIR 0x1F

// What CAPS says. modes is the bits of the modes that work.
typedef struct {
    uint8_t bauds;
    uint16_t tx_queue;
    uint16_t echo_guard_us;
    uint8_t modes;
    const char *firmware;
} irh_caps;

// Who has the IR port. Shared by every session; Pollen itself has it when
// holder is IRH_HOLDER_NONE.
typedef struct {
    uint8_t holder;         // IRH_HOLDER_NONE, _USB or _TCP
    uint8_t mode;           // the claimed mode, IRH_MODE_NONE when no holder
    bool force;             // the claim took the IR from Pollen's listening
    uint16_t gen;           // counts granted claims, so a new one is told apart
} irh_owner;

// Decides a claim by session who (IRH_HOLDER_USB or _TCP). pollen_busy: Pollen
// has an IR link, a send or a call up. Returns IRH_HOLDER_NONE and records
// the claim if it's granted, else the holder to name in REFUSED and *why.
// Raw mode stops Pollen's own IrDA stack, so it needs force; the sync modes
// leave it running. Nothing takes a link or call that's up.
uint8_t irh_owner_claim(irh_owner *o, uint8_t who, uint8_t mode, bool force, bool pollen_busy,
                        const char **why);
// Drops who's claim, if it has one. True if it had.
bool irh_owner_release(irh_owner *o, uint8_t who);

// --- Builders. Each writes a whole message to out and returns its length
// (header included), or 0 if it doesn't fit in cap. ---

size_t irh_build(uint8_t *out, size_t cap, uint8_t type, const uint8_t *payload, size_t len);
size_t irh_build_hello(uint8_t *out, size_t cap, uint16_t version);
size_t irh_build_caps(uint8_t *out, size_t cap, const irh_caps *c);
size_t irh_build_claim(uint8_t *out, size_t cap, uint8_t mode, uint8_t flags);
size_t irh_build_claimed(uint8_t *out, size_t cap, uint8_t mode, uint32_t data_window);
size_t irh_build_refused(uint8_t *out, size_t cap, uint8_t mode, uint8_t holder, const char *reason);
size_t irh_build_released(uint8_t *out, size_t cap, uint8_t reason);
size_t irh_build_ping(uint8_t *out, size_t cap, uint32_t cookie);
size_t irh_build_pong(uint8_t *out, size_t cap, uint32_t cookie, uint64_t time_us);
size_t irh_build_err(uint8_t *out, size_t cap, uint8_t code, uint8_t about, const char *text);
// Raw mode.
size_t irh_build_tx(uint8_t *out, size_t cap, uint32_t seq, uint32_t baud, uint8_t flags,
                    const uint8_t *bytes, size_t n);
size_t irh_build_tx_done(uint8_t *out, size_t cap, uint32_t seq, uint64_t time_us, uint8_t status);
size_t irh_build_set_rx(uint8_t *out, size_t cap, uint32_t baud);
size_t irh_build_rx_set(uint8_t *out, size_t cap, uint32_t baud, uint64_t time_us);
size_t irh_build_rx(uint8_t *out, size_t cap, uint32_t baud, uint8_t flags, uint64_t start_us,
                    uint64_t end_us, uint8_t errors, const uint8_t *bytes, size_t n);

// --- A session ---

typedef struct {
    // Sends bytes to the host, a whole message at a time.
    void (*write)(void *ctx, const uint8_t *data, size_t n);
    // Pollen has an IR link, a send or a call up now.
    bool (*pollen_busy)(void *ctx);
    void *ctx;
} irh_io;

// Sync mode's link to the irda task. Called on the session's task.
typedef struct {
    // DATA from the host for the PDA; n is never more than room said.
    void (*data)(void *ctx, const uint8_t *d, size_t n);
    // Bytes the buffer toward the PDA can take now, at most IRH_SYNC_WINDOW.
    size_t (*room)(void *ctx);
    // LINE from the host: IRH_LINE_DTR and _RTS, and a rate or 0.
    void (*line)(void *ctx, uint8_t lines, uint32_t rate);
    void *ctx;
    // A sync claim was granted: whatever an older claim left in the buffer
    // toward the PDA is thrown away before the PDA's next LINK_UP, so the
    // new claim's window of IRH_SYNC_WINDOW all fits. Optional.
    void (*new_claim)(void *ctx);
} irh_sync_io;

// What the irda task tells the session about a sync connection, in order
// with the PDA's bytes in the up ring: pos is the ring's bytering_head when
// it happened, so the bytes before it go first.
enum { IRH_EV_LINK_UP = 1, IRH_EV_LINK_DOWN, IRH_EV_LINE };
#define IRH_HINTS_MAX 4
#define IRH_NAME_MAX 22
typedef struct {
    uint8_t type;           // IRH_EV_*
    uint8_t code;           // LINK_UP kind, LINK_DOWN reason, LINE lines
    uint8_t hint_len;
    uint8_t hints[IRH_HINTS_MAX];
    uint32_t addr;          // LINK_UP: the PDA's address
    uint32_t rate;          // LINE: the PDA's data rate or 0
    uint32_t pos;
    char name[IRH_NAME_MAX + 1];   // LINK_UP: its nickname
} irh_sync_event;

// Raw mode's link to the irda task. TX and SET_RX go into q (the session is
// its producer), then wake tells the irda task.
typedef struct {
    raw_queue *q;
    void (*wake)(void *ctx);
    void *ctx;
} irh_raw_io;

// The LINE bits for the PDA's DTR and RTS: DTR shows as DSR and CD, RTS as
// CTS. RI never comes from a PDA.
uint8_t irh_line_from_pda(bool dtr, bool rts);

typedef struct {
    uint32_t msgs_in, msgs_out;
    uint32_t errs;              // ERR sent
    uint32_t skipped;           // bytes skipped while looking for a HELLO
    uint32_t claims, refused, timeouts;
    uint32_t links;             // sync connections
    uint32_t data_in, data_out; // sync DATA bytes from and to the host
    uint32_t raw_full;          // TX refused with no room in the queue
} irh_counts;

typedef struct {
    // Set by irh_session_init.
    uint8_t who;                // IRH_HOLDER_USB or _TCP
    irh_owner *owner;
    irh_caps caps;
    irh_io io;
    uint8_t *buf;               // IRH_MAX_PAYLOAD bytes

    bool open;                  // the port is open
    bool hello;                 // HELLO done
    uint64_t last_us;           // last valid message

    // Parser.
    bool hunting;               // after a bad start or length: wait for a HELLO
    uint8_t hdr[IRH_HDR];
    uint8_t hn;                 // header bytes so far, or hunting window bytes
    uint16_t len, got;

    // Sync mode, once irh_session_sync is called.
    bool sync_on;
    irh_sync_io sync;
    uint8_t *out;               // IRH_HDR + IRH_MAX_PAYLOAD, for DATA
    bool link_up;               // LINK_UP sent and no LINK_DOWN since
    uint8_t link_kind;
    uint32_t host_credit;       // DATA bytes Pollen may still send the host
    uint32_t window;            // DATA bytes the host may still send

    // Raw mode, once irh_session_raw is called.
    bool raw_on;
    irh_raw_io raw;

    irh_counts n;
} irh_session;

// buf must hold IRH_MAX_PAYLOAD bytes and live as long as the session.
void irh_session_init(irh_session *s, uint8_t who, irh_owner *owner, const irh_caps *caps,
                      const irh_io *io, uint8_t *buf);
// Turns on sync mode: CLAIMED gives sync claims IRH_SYNC_WINDOW, and DATA,
// CREDIT and LINE work. out must hold IRH_HDR + IRH_MAX_PAYLOAD bytes.
void irh_session_sync(irh_session *s, const irh_sync_io *io, uint8_t *out);
// Turns on raw mode: a raw claim queues a START, and TX and SET_RX go to
// io->q for the irda task.
void irh_session_raw(irh_session *s, const irh_raw_io *io);
// The session holds a raw claim.
bool irh_raw_claimed(const irh_session *s);
// The port opened (DTR on): a new session that waits for HELLO.
void irh_open(irh_session *s, uint64_t now_us);
// The port closed or the cable came out: the claim is dropped, nothing sent.
void irh_close(irh_session *s);
// Bytes from the host.
void irh_feed(irh_session *s, const uint8_t *data, size_t n, uint64_t now_us);
// Call often (every 100 ms or so): drops a claim after 30 s of silence.
void irh_tick(irh_session *s, uint64_t now_us);
// Pollen takes the IR back (cancelled on the device): RELEASED 3.
void irh_take_back(irh_session *s);
// This session holds the IR.
bool irh_claimed(const irh_session *s);

// --- Sync mode, on the session's task. up is the ring of the PDA's bytes
// for the host; the session is its consumer. ---

// Sends up's bytes before ev->pos as DATA (dropped if no link is up), then
// ev. False if the host's credit ran out first: call again later with the
// same ev.
bool irh_sync_deliver(irh_session *s, bytering *up, const irh_sync_event *ev);
// Sends up's bytes before limit (a bytering_head value read before the
// event queue was found empty), as far as the host's credit goes.
void irh_sync_flush(irh_session *s, bytering *up, uint32_t limit);
// CREDIT to the host as the buffer toward the PDA drains. Call each turn.
void irh_sync_tick(irh_session *s);

const char *irh_mode_name(uint8_t mode);

#endif
