// SPDX-License-Identifier: GPL-3.0-or-later
// Where a dial goes, and BBS calls. bbs_dial looks the number up in the
// phone book's copy in RAM (phonefile.h) on the irda task: the internet
// (PPP) goes on at once and NO CARRIER comes from bbs_pump. A BBS or a host
// is held while the bbs task connects over TCP, Telnet or raw, bridged to
// the line as a dialup data call. One call at a time.
//
// Threading: the irda task calls bbs_dial, bbs_rx, bbs_stop and bbs_pump,
// none of which block. The bbs task waits for the drive, looks the host up,
// connects and moves bytes; a PSRAM ring each way joins the two, as for
// PPP. Toward the BBS, bbs_data_full holds the PDA back (dialup_ops
// data_full) well before the ring is full; `net` drops counts bytes that
// didn't fit all the same.
#ifndef BBS_H
#define BBS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "dialup.h"

// A connect that hasn't finished by then gives NO CARRIER.
#define BBS_CONNECT_MS 20000

// From app_main, before the irda task starts.
bool bbs_init(void);

// Irda task only, as dialup_ops dial, data_rx and data_stop.
bool bbs_dial(void *user, const char *number);
void bbs_rx(void *user, const uint8_t *data, size_t n);
void bbs_stop(void *user);
bool bbs_data_full(void *user);
// Each pass of the irda loop: settles held dials, moves the BBS's bytes to
// the line and hangs up once the BBS has closed and they're all sent.
void bbs_pump(dialup *d);

typedef struct {
    bool connected;
    char name[40];
    uint32_t bytes_in;      // from the BBS, this call
    uint32_t bytes_out;     // to the BBS, this call
    uint32_t drops;         // PDA bytes dropped, ring full, all calls
    uint32_t calls;
} bbs_state;

// Any task.
void bbs_status(bbs_state *st);

#endif
