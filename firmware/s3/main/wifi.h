// SPDX-License-Identifier: GPL-3.0-or-later
// Wi-Fi station for the PDA's internet, the clock from SNTP and the time
// zone. The network and the zone are kept in NVS. The password is never
// logged or printed.
#ifndef WIFI_H
#define WIFI_H

#include <stdbool.h>
#include <stddef.h>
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
// Why a join failed.
typedef enum {
    WIFI_FAIL_NONE,
    WIFI_FAIL_PASSWORD,     // wrong password (auth or handshake failed)
    WIFI_FAIL_NOT_FOUND,    // no network with that name in range
    WIFI_FAIL_TIMEOUT,      // a wifi_try with no address and no failure in 20 s
    WIFI_FAIL_OTHER,
} wifi_fail;
// From the screen: joins the network without saving it. Once it gives an
// address it's saved; after two wrong passwords or two misses in a row, or
// 20 s without an address, Wi-Fi goes back to the saved network.
// False if they don't fit, as wifi_set.
bool wifi_try(const char *ssid, const char *pass);
typedef enum {
    WIFI_TRY_NONE,
    WIFI_TRY_RUNNING,
    WIFI_TRY_OK,        // joined and saved
    WIFI_TRY_FAILED,    // back on the saved network
} wifi_try_state;
// Where the last try is, and its last failure (TIMEOUT if it had none) once
// it has FAILED. why may be NULL.
wifi_try_state wifi_try_get(wifi_fail *why);
// The network saved in NVS, "" if none. It differs from wifi_get's while
// a try is under way.
void wifi_saved_ssid(char out[WIFI_SSID_MAX + 1]);
// Forgets the network and disconnects.
void wifi_forget(void);
// Station address, network order, 0 when there is none.
uint32_t wifi_ip(void);
// Has an address.
bool wifi_connected(void);
// Signal of the network joined in dBm, 0 if none.
int wifi_rssi(void);
typedef enum {
    WIFI_OFF,           // no network saved
    WIFI_JOINING,       // joining, or waiting to try again
    WIFI_UP,            // has an address
} wifi_phase;
// State and the SSID joined or being tried ("" if none), for the screen.
// Any task.
wifi_phase wifi_get(char ssid_out[WIFI_SSID_MAX + 1]);
// Why the last join failed, since the last wifi_set or wifi_try.
wifi_fail wifi_last_fail(void);

// A network found by a scan.
typedef struct {
    char ssid[WIFI_SSID_MAX + 1];   // "" for a hidden network
    int8_t rssi;                    // dBm
    bool secured;
} wifi_net;
#define WIFI_SCAN_MAX 24
typedef enum {
    WIFI_SCAN_IDLE,
    WIFI_SCAN_RUNNING,
    WIFI_SCAN_DONE,
    WIFI_SCAN_FAILED,
} wifi_scan_state;
// Starts a scan without waiting. Retries to join are paused until it ends.
// Any task.
void wifi_scan_start(void);
// Where the scan is. Once DONE, wifi_scan_results copies up to max networks
// (as found, unsorted) and returns how many.
wifi_scan_state wifi_scan_state_get(void);
int wifi_scan_results(wifi_net *out, int max);

// State, SSID, address, signal and DNS, for the console.
void wifi_print(void);

// POSIX TZ string, e.g. "EST5EDT,M3.2.0,M11.1.0". Saved and applied.
bool tz_set(const char *tz);
// For the console task, which is the only one that sets it.
const char *tz_get(void);
// A copy, from any task.
void tz_copy(char *out, size_t size);

#endif
