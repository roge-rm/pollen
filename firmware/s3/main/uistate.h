// SPDX-License-Identifier: GPL-3.0-or-later
// What the screen shows about IrDA, kept apart from the IrDA stack.
//
// Threading: the irda task and the storage task write it with the uis_*
// setters, the UI task reads a copy with uis_get. Every call takes a
// spinlock for a short copy only, so the irda task never waits more than a
// few microseconds. Nothing here calls into the stack or blocks.
#ifndef UISTATE_H
#define UISTATE_H

#include <stdbool.h>
#include <stdint.h>
#include "irlap.h"

#define UIS_NAME_MAX 48
#define UIS_TEXT_MAX 40
// How long a held note (uis_event_hold) is kept from later events.
#define UIS_HOLD_MS 8000
// Devices a discovery for the screen reports.
#define UIS_FOUND_MAX 8

typedef struct {
    uint32_t addr;
    char nick[IRLAP_MAX_NICKNAME + 1];
} uis_device;

typedef struct {
    // IrLAP link, either side.
    bool linked;
    char peer[IRLAP_MAX_NICKNAME + 1];   // nickname, "" if not known
    uint32_t baud;

    // A send (beam.h), from the console or the screen. Sends the screen
    // queued have an id (control.h); the console's are 0.
    bool beaming;
    uint32_t beam_id;                    // the send under way, or the last one
    uint32_t beam_starts;                // counts sends started
    uint8_t beam_stage;                  // beam_stage
    char beam_name[UIS_NAME_MAX];
    uint32_t beam_done, beam_total;
    bool beam_slower;                    // starting over at a lower speed, until connected again
    uint32_t beam_done_id;               // the last send with an id that ended
    bool beam_ok;                        // ...how it went
    char beam_result[UIS_TEXT_MAX];      // ..."Sent" or why it failed

    // A call on the dial-up line, from CONNECT (or the direct link) to hang up.
    bool call_active;
    // An IrCOMM connection the computer has (docs/ir-host.md sync mode).
    bool syncing;

    // A Put coming in.
    bool receiving;
    char recv_name[UIS_NAME_MAX];
    uint32_t recv_bytes;
    uint32_t recv_total;                 // from its Length, 0 if not given

    // A discovery the screen asked for (control_discover): what it found.
    uint32_t found_id;                   // the last one that ended
    bool found_busy;                     // ...didn't run: IR busy
    uint8_t found_n;
    uis_device found[UIS_FOUND_MAX];

    // The last thing that happened, e.g. "Got memo.txt".
    char last[UIS_TEXT_MAX];
    uint32_t last_seq;
    bool last_hold;                      // keep it up longer, over later events
    uint32_t last_at;                    // when it happened, ms since boot (esp_timer)

    // Counts files saved to the inbox.
    uint32_t recv_seq;

    // Counts incoming beams and calls, to wake the screen.
    uint32_t wake_seq;

    // The screen, for the LED: on or off, the screensaver running and the
    // grains it has landed, counts input, Wi-Fi scan or join from the setup
    // screens under way.
    bool screen_on;
    bool saver_on;
    uint32_t saver_landings;
    bool wifi_setup;
    uint32_t input_seq;

    // SIR decoder counts, updated about once a second.
    uint32_t frames_good, frames_bad_fcs, frames_overrun, frames_aborted;
} uistate;

void uis_get(uistate *out);

// Irda task.
void uis_link_up(const char *peer, uint32_t baud);
void uis_baud(uint32_t baud);
void uis_link_down(void);
void uis_beam_start(uint32_t id, const char *name, uint32_t total);
void uis_beam_stage(uint8_t stage);
void uis_beam_progress(uint32_t done, uint32_t total);
// The send starts over at a lower speed: progress back to 0.
void uis_beam_restart(void);
// Ends a send: result is "Sent" or why it failed, for the screen.
void uis_beam_done(bool ok, const char *result);
// A send that never started, with another possibly under way. Only the
// screen's own (id not 0) are kept.
void uis_beam_refused(uint32_t id, const char *result);
void uis_call(bool active);
void uis_sync(bool active);
// total is the Put's Length, 0 if it gave none.
void uis_receive_begin(const char *name, uint32_t total);
void uis_receive_bytes(uint32_t n);
void uis_receive_end(void);
void uis_frames(uint32_t good, uint32_t bad_fcs, uint32_t overrun, uint32_t aborted);
// An incoming beam or call.
void uis_wake(void);
// A discovery for the screen ended: n devices (up to UIS_FOUND_MAX kept),
// or busy if it couldn't run.
void uis_found(uint32_t id, const irlap_device *devs, int n, bool busy);

// UI task.
void uis_screen(bool on, bool saver, bool wifi_setup);
// A grain landed on the Pollen screensaver.
void uis_landing(void);
void uis_input(void);

// Storage task: a file saved to the inbox, also the last event.
void uis_received(const char *name);

// Any task.
void uis_event(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
// The same, for a note that has to be read: it stays up longer, and plain
// events in the next UIS_HOLD_MS are dropped.
void uis_event_hold(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif
