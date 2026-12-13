// SPDX-License-Identifier: GPL-3.0-or-later
// TLS offload for pMail: a PDA dialled in opens plain TCP to Pollen on port
// 4443 (PPP interface only), sends `TLS1 host port\r\n`, and Pollen opens
// TLS to host:port and passes bytes both ways. tlsreq.h has the protocol
// rules. Off by default; the setting is in NVS `pollen`/`tls`.
//
// Port 4444 is the secure IR link: the same protocol inside a TLS 1.3 PSK
// session with a paired device (tlspsk.h, pair.h). Once a device is
// paired, plain 4443 answers ERR OFF unless the `tlsplain` setting is on.
//
// Threading: two listener tasks and one worker per session (up to 3 across
// both ports), all with stacks in PSRAM, so none of them may write flash.
// Settings are saved from the caller's task.
#ifndef TLS_H
#define TLS_H

#include <stdbool.h>
#include <stdint.h>

#define TLS_PORT 4443
#define TLS_PSK_PORT 4444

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

// Plain TLS1 on 4443 with devices paired. Saved like tls_offload_set.
bool tls_plain_on(void);
bool tls_plain_set(bool on);
// Whether 4443 takes requests now: no devices paired, or the setting on.
bool tls_plain_allowed(void);

#endif
