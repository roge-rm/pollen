// SPDX-License-Identifier: GPL-3.0-or-later
// Wi-Fi station for the PDA's internet, the clock from SNTP and the time
// zone. The network and the zone are kept in NVS. The password is never
// logged or printed.
#ifndef WIFI_H
#define WIFI_H

#include <stdbool.h>
#include <stdint.h>

#define WIFI_SSID_MAX 32
#define WIFI_PASS_MAX 64
#define TZ_MAX        63

// From app_main after nvs_flash_init and esp_netif_init: applies the time
// zone and connects to the saved network, if any.
void wifi_init(void);
// Saves the network and connects to it. pass is "" for an open network.
// False if they don't fit Wi-Fi's limits: a password is 8 to 63
// characters, or 64 hex digits.
bool wifi_set(const char *ssid, const char *pass);
// Forgets the network and disconnects.
void wifi_forget(void);
// Station address, network order, 0 when there is none.
uint32_t wifi_ip(void);
// Has an address.
bool wifi_connected(void);
// State, SSID, address, signal and DNS, for the console.
void wifi_print(void);

// POSIX TZ string, e.g. "EST5EDT,M3.2.0,M11.1.0". Saved and applied.
bool tz_set(const char *tz);
const char *tz_get(void);

#endif
