// SPDX-License-Identifier: GPL-3.0-or-later
// The IR host link on Wi-Fi (docs/ir-host.md, Connecting): TLS 1.2 on TCP
// IRTCP_PORT, on the Wi-Fi station only, with Pollen's own EC P-256
// certificate and a random IR key, both kept in NVS. Off by default. One
// session at a time, run by hostlink.c as holder 3.
//
// Threading: the "irtcp" task (PSRAM stack) runs the listener and the
// connection and never touches flash. The certificate and keys are made
// and saved by a short-lived "irhost key" task with an internal stack.
// Everything here may be called from any task.
#ifndef IRTCP_H
#define IRTCP_H

#include <stdbool.h>
#include <stdint.h>
#include "irkey.h"

#define IRTCP_PORT 14239

// From app_main after wifi_init and hostlink_start: loads the setting, key
// and certificate, and starts the task.
bool irtcp_init(void);

bool irtcp_on(void);
// Turns it on or off. The first time on, the certificate and IR key are
// made. Saved by the key task; false if that couldn't start.
bool irtcp_set(bool on);
// A new IR key, saved by the key task; any connection is dropped.
bool irtcp_key_new(void);

typedef struct {
    bool on;
    bool ready;         // the certificate and IR key exist
    bool making;        // the key task is busy
    bool listening;     // on, Wi-Fi up and listening
    bool connected;     // a host passed KEY
    uint32_t peer;      // its address, network order
    uint32_t sessions;  // connections that passed KEY since boot
    uint32_t refused;   // closed at once: a session was up
    uint32_t failed;    // wrong key, no KEY first, or no KEY in time
    uint32_t locked;    // closed at once: the address is locked out
} irtcp_state;

void irtcp_status(irtcp_state *st);
// The IR key; false (out "") before it exists.
bool irtcp_key(char out[IRK_KEY_LEN + 1]);
// The certificate's SHA-256 fingerprint; false before it exists.
bool irtcp_fingerprint(char out[IRK_FP_TEXT]);
bool irtcp_fingerprint_lines(char out[4][IRK_FP_LINE]);

#endif
