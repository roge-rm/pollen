// SPDX-License-Identifier: GPL-3.0-or-later
// The PPP server behind the dial-up line: lwIP PPPoS with Pollen at
// 192.168.250.1 and the PDA at 192.168.250.2, and NAPT out through Wi-Fi.
//
// Threading: lwIP runs in its tcpip thread, the line (dialup.h) on the irda
// task. The irda task calls pppserver_start, _rx, _stop and _pump, none of
// which wait on lwIP: starts and stops go over as tcpip callbacks, bytes
// from the PDA as tcpip input packets, and lwIP's output lands in a ring
// that pppserver_pump hands to the line. A full ring drops the frame.
#ifndef PPPSERVER_H
#define PPPSERVER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "dialup.h"

// 192.168.250.0/24: private and rarely used by home routers.
#define PPP_SERVER_IP "192.168.250.1"
#define PPP_PEER_IP   "192.168.250.2"
// Used for a call when Wi-Fi's own network is in 192.168.250.0/24.
#define PPP_ALT_SERVER_IP "192.168.251.1"
#define PPP_ALT_PEER_IP   "192.168.251.2"

// From app_main, after esp_netif_init and before the irda task starts.
bool pppserver_init(void);

// Irda task only. start and stop follow dialup's ppp_start and ppp_stop,
// rx its ppp_rx.
void pppserver_start(void);
void pppserver_rx(const uint8_t *data, size_t n);
void pppserver_stop(void);
// Each pass of the irda loop: moves lwIP's output to the line and hangs
// the line up once PPP has ended from the PDA's side.
void pppserver_pump(dialup *d);

typedef struct {
    const char *phase;      // lwIP's PPP phase
    bool line;              // a call is up on the line
    bool napt;
    uint32_t server_ip;     // Pollen's address for the current call, network order
    uint32_t peer_ip;       // network order, 0 until IPCP is up
    uint32_t bytes_in;      // from the PDA, this call
    uint32_t bytes_out;     // to the PDA, this call
    uint32_t ring_drops;    // lwIP output frames dropped, ring full, all calls
    uint32_t rx_drops;      // PDA bytes lwIP couldn't take, all calls
    uint32_t calls;
} pppserver_state;

// Any task, for the console.
void pppserver_status(pppserver_state *st);

// lwIP's name for the PPP netif, e.g. "pp0", for binding a socket to it.
// Any task, after pppserver_init.
void pppserver_netif_name(char *out, size_t size);

#endif
