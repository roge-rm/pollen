// SPDX-License-Identifier: GPL-3.0-or-later
// See wifi.h. A lost connection is tried again after 1 s, doubling up to a
// minute; the timer is the only place connects are started from.
#include "wifi.h"
#include <ctype.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs.h"

static const char *TAG = "wifi";

#define NVS_NS "pollen"
#define RETRY_FIRST_MS 1000
#define RETRY_MAX_MS   60000

static esp_netif_t *sta;
static esp_timer_handle_t retry_timer;
static uint32_t retry_ms = RETRY_FIRST_MS;
static char ssid[WIFI_SSID_MAX + 1];
static char tz[TZ_MAX + 1] = "UTC0";
static atomic_uint sta_ip;
static atomic_bool have_net, connected, connecting, sntp_started;

static void load_str(nvs_handle_t h, const char *key, char *out, size_t size)
{
    size_t len = size;
    if (nvs_get_str(h, key, out, &len) != ESP_OK) {
        out[0] = 0;
    }
}

static void retry_in(uint32_t ms)
{
    esp_timer_stop(retry_timer);
    esp_timer_start_once(retry_timer, (uint64_t)ms * 1000);
}

static void retry_fire(void *arg)
{
    if (atomic_load(&have_net)) {
        atomic_store(&connecting, true);
        esp_wifi_connect();
    }
}

static void clock_set(struct timeval *tv)
{
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char buf[32];
    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S %Z", &tm);
    ESP_LOGI(TAG, "clock set from SNTP: %s", buf);
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (atomic_load(&have_net)) {
            retry_in(10);
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *e = data;
        bool was = atomic_exchange(&connected, false);
        atomic_store(&sta_ip, 0);
        atomic_store(&connecting, false);
        if (!atomic_load(&have_net) || esp_timer_is_active(retry_timer)) {
            return;
        }
        ESP_LOGI(TAG, "%s \"%s\" (reason %d), trying again in %lu s",
                 was ? "lost" : "couldn't join", ssid, e->reason,
                 (unsigned long)(retry_ms / 1000));
        retry_in(retry_ms);
        retry_ms = retry_ms * 2 > RETRY_MAX_MS ? RETRY_MAX_MS : retry_ms * 2;
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = data;
        atomic_store(&sta_ip, e->ip_info.ip.addr);
        atomic_store(&connected, true);
        atomic_store(&connecting, false);
        retry_ms = RETRY_FIRST_MS;
        ESP_LOGI(TAG, "joined \"%s\", address " IPSTR, ssid, IP2STR(&e->ip_info.ip));
        if (!atomic_exchange(&sntp_started, true)) {
            esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
            cfg.sync_cb = clock_set;
            cfg.wait_for_sync = false;
            esp_netif_sntp_init(&cfg);
        }
    }
}

static void apply_tz(void)
{
    setenv("TZ", tz, 1);
    tzset();
}

void wifi_init(void)
{
    char pass[WIFI_PASS_MAX + 1] = "";
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        load_str(h, "ssid", ssid, sizeof(ssid));
        load_str(h, "pass", pass, sizeof(pass));
        char saved[TZ_MAX + 1];
        load_str(h, "tz", saved, sizeof(saved));
        if (saved[0]) {
            strcpy(tz, saved);
        }
        nvs_close(h);
    }
    apply_tz();

    const esp_timer_create_args_t targs = {.callback = retry_fire, .name = "wifi_retry"};
    ESP_ERROR_CHECK(esp_timer_create(&targs, &retry_timer));
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    sta = esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    // The network is in Pollen's own NVS keys; Wi-Fi keeps nothing in flash.
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    if (ssid[0]) {
        wifi_config_t wc = {0};
        memcpy(wc.sta.ssid, ssid, strlen(ssid));
        memcpy(wc.sta.password, pass, strlen(pass));
        esp_wifi_set_config(WIFI_IF_STA, &wc);
        atomic_store(&have_net, true);
        ESP_LOGI(TAG, "joining \"%s\"", ssid);
    } else {
        ESP_LOGI(TAG, "no network saved; set one with: wifi SSID PASSWORD");
    }
    memset(pass, 0, sizeof(pass));
    ESP_ERROR_CHECK(esp_wifi_start());
}

bool wifi_set(const char *new_ssid, const char *pass)
{
    size_t sl = strlen(new_ssid), pl = strlen(pass);
    if (sl == 0 || sl > WIFI_SSID_MAX || (pl && (pl < 8 || pl > WIFI_PASS_MAX))) {
        return false;
    }
    if (pl == WIFI_PASS_MAX) {
        for (size_t i = 0; i < pl; i++) {
            if (!isxdigit((unsigned char)pass[i])) {
                return false;
            }
        }
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_str(h, "ssid", new_ssid);
        nvs_set_str(h, "pass", pass);
        nvs_commit(h);
        nvs_close(h);
    }
    atomic_store(&have_net, false);
    esp_timer_stop(retry_timer);
    esp_wifi_disconnect();
    wifi_config_t wc = {0};
    memcpy(wc.sta.ssid, new_ssid, sl);
    memcpy(wc.sta.password, pass, pl);
    esp_wifi_set_config(WIFI_IF_STA, &wc);
    memset(&wc, 0, sizeof(wc));
    memcpy(ssid, new_ssid, sl + 1);
    retry_ms = RETRY_FIRST_MS;
    atomic_store(&have_net, true);
    retry_in(100);
    return true;
}

void wifi_forget(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_key(h, "ssid");
        nvs_erase_key(h, "pass");
        nvs_commit(h);
        nvs_close(h);
    }
    atomic_store(&have_net, false);
    esp_timer_stop(retry_timer);
    esp_wifi_disconnect();
    wifi_config_t wc = {0};
    esp_wifi_set_config(WIFI_IF_STA, &wc);
    ssid[0] = 0;
}

uint32_t wifi_ip(void)
{
    return atomic_load(&sta_ip);
}

bool wifi_connected(void)
{
    return atomic_load(&connected);
}

void wifi_print(void)
{
    if (!atomic_load(&have_net)) {
        printf("wifi: off, no network saved\n");
        return;
    }
    if (!atomic_load(&connected)) {
        printf("wifi: %s \"%s\"\n", atomic_load(&connecting) ? "joining" : "waiting to try again",
               ssid);
        return;
    }
    esp_netif_ip_info_t ip = {0};
    esp_netif_get_ip_info(sta, &ip);
    wifi_ap_record_t ap = {0};
    int rssi = esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0;
    esp_netif_dns_info_t dns = {0};
    esp_netif_get_dns_info(sta, ESP_NETIF_DNS_MAIN, &dns);
    printf("wifi: connected to \"%s\", address " IPSTR ", gateway " IPSTR ", signal %d dBm, "
           "DNS " IPSTR "\n", ssid, IP2STR(&ip.ip), IP2STR(&ip.gw), rssi,
           IP2STR(&dns.ip.u_addr.ip4));
}

bool tz_set(const char *new_tz)
{
    size_t n = strlen(new_tz);
    if (n == 0 || n > TZ_MAX) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (new_tz[i] <= ' ' || new_tz[i] > '~') {
            return false;
        }
    }
    strcpy(tz, new_tz);
    apply_tz();
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_str(h, "tz", tz);
        nvs_commit(h);
        nvs_close(h);
    }
    return true;
}

const char *tz_get(void)
{
    return tz;
}
