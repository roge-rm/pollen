// SPDX-License-Identifier: GPL-3.0-or-later
// TLS offload for pMail: a PDA dialled in opens plain TCP to Pollen on port
// 4443 (PPP interface only), sends `TLS1 host port\r\n`, and Pollen opens
// TLS to host:port and passes bytes both ways. tlsreq.h has the protocol
// rules. Off by default; the setting is in NVS `pollen`/`tls`.
//
// Threading: a listener task and one worker per session (up to 3), all
// with stacks in PSRAM, so none of them may write flash. The setting is
// saved from the caller's task.
#ifndef TLS_H
#define TLS_H

#include <stdbool.h>
#include <stdint.h>

#define TLS_PORT 4443

// From app_main, after pppserver_init.
bool tls_offload_init(void);

// Any task.
bool tls_offload_on(void);
// Saves it to NVS; false if that failed (the new value is still used).
// Sessions already open carry on.
bool tls_offload_set(bool on);

typedef struct {
    int open;           // sessions running now
    uint32_t total;     // requests since boot
    uint32_t refused;   // answered with ERR
} tls_state;

void tls_offload_status(tls_state *st);

#endif
