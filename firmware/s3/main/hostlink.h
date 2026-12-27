// SPDX-License-Identifier: GPL-3.0-or-later
// The IR host link (docs/ir-host.md) over the CDC serial port next to the
// USB drive, in Computer mode only, and over TLS on Wi-Fi (irtcp.c), and
// who owns the IR port.
//
// Threading: both sessions run on the "irhost" task (internal stack, no
// flash access). hostlink_owner is a single atomic load, cheap enough for
// the irda task to call on every turn.
//
// Raw mode: the host's TX and SET_RX go to the irda task through a raw_queue
// (RAW_RING_SIZE, PSRAM) and its replies come back whole through a 16 KB
// ring (PSRAM) the irhost task forwards.
//
// Sync mode: the irda task hands the PDA's bytes to the irhost task through
// the up ring (32 KB, PSRAM) and LINK_UP, LINK_DOWN and LINE through a queue
// whose entries say where in the ring they happened; the host's DATA comes
// back through the down ring (IRH_SYNC_WINDOW, PSRAM) and its LINE through
// two atomics. Nothing here blocks the irda task.
#ifndef HOSTLINK_H
#define HOSTLINK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "irhost.h"

// Starts the irhost task and, with usb_port (Computer mode), the CDC port.
// Call after usb_drive_init.
bool hostlink_start(bool usb_port);

typedef struct {
    uint8_t holder;     // IRH_HOLDER_NONE (Pollen has the IR), _USB or _TCP
    uint8_t mode;       // IRH_MODE_*, IRH_MODE_NONE with no holder
    uint16_t gen;       // changes with each claim granted
} hostlink_owner_t;

// Who has the IR now. In raw mode the irda task stops IrLAP while holder is
// set and mode is IRH_MODE_RAW, and starts raw afresh when gen changes.
hostlink_owner_t hostlink_owner(void);
// A computer has claimed the IR.
bool hostlink_host_owns_ir(void);
// Pollen takes claim gen back (cancelled on the device, or Pollen got busy
// first): RELEASED 3 to its host, from the irhost task. Any task.
void hostlink_take_back(uint16_t gen);

typedef struct {
    bool started;       // the irhost task runs
    bool usb_port;      // the CDC port exists (Computer mode)
    bool port_open;     // DTR on
    bool hello;         // HELLO done
    hostlink_owner_t owner;
    irh_counts n;
    uint32_t write_drops;   // bytes not sent: the port closed or the host stopped reading
    bool tcp_open;          // a network session passed KEY
    bool tcp_hello;
    irh_counts tcp_n;
    uint32_t tcp_write_drops;
    bool link_up;           // a sync connection is the holder's
    uint8_t link_kind;      // ...IRH_KIND_PALM or _CE
    uint32_t up_waiting;    // PDA bytes waiting for the host's credit
    uint32_t lost;          // PDA bytes or events with no room (should stay 0)
    uint32_t raw_queued;    // raw TX bytes waiting for the irda task
    uint32_t raw_lost;      // raw messages to the host with no room
} hostlink_status_t;

void hostlink_status(hostlink_status_t *out);

// --- Sync mode, from the irda task only. All do nothing in Drive mode. ---

// A sync connection starts: kind IRH_KIND_*, the PDA's address, hints and
// nickname. Its first bytes follow in hostlink_sync_rx.
void hostlink_sync_up(uint8_t kind, uint32_t addr, const uint8_t *hints, uint8_t hint_len,
                      const char *name);
// The PDA's bytes for the host.
void hostlink_sync_rx(const uint8_t *data, size_t n);
// The up ring is too full to take what a held PDA may still send.
bool hostlink_sync_full(void);
// The connection ended, reason IRH_DOWN_*.
void hostlink_sync_down(uint8_t reason);
// The PDA's lines (IRH_LINE_*) and data rate.
void hostlink_sync_line(uint8_t lines, uint32_t rate);
// The host's DATA for the PDA: what's waiting in one piece, then how much
// was taken.
size_t hostlink_down_peek(const uint8_t **data);
void hostlink_down_consume(size_t n);
// The host's last LINE, if one came since the last call: IRH_LINE_DTR and
// _RTS, and the rate or 0.
bool hostlink_host_line(uint8_t *lines, uint32_t *rate);

// --- Raw mode, from the irda task only ---

// The host's TX and SET_RX (the irda task is the consumer); NULL in Drive mode.
raw_queue *hostlink_raw_queue(void);
// Called on the irhost task when something was queued, to wake the irda task.
void hostlink_raw_set_wake(void (*fn)(void));
// A whole message for the host; sent while the raw claim lasts.
void hostlink_raw_send(const uint8_t *msg, size_t n);

// --- The network session, from the irtcp task only ---

// Called when Pollen has bytes for the host, on the irhost task.
void hostlink_tcp_set_wake(void (*fn)(void));
// A connection passed KEY: a new session that waits for HELLO. Anything
// left from the last one is dropped.
void hostlink_tcp_begin(void);
// The connection closed: the session ends and its claim goes, as with DTR
// off.
void hostlink_tcp_end(void);
// The session's host stopped reading Pollen's messages for 5 s and the
// session has ended: drop the connection.
bool hostlink_tcp_stalled(void);
// Bytes from the host: all or none, false if they don't fit now.
bool hostlink_tcp_put(const uint8_t *d, size_t n);
size_t hostlink_tcp_room(void);
// Pollen's bytes for this session's host, in one piece, then how many went.
size_t hostlink_tcp_peek(const uint8_t **data);
void hostlink_tcp_consume(size_t n);

#endif
