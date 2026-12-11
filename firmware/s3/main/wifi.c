// SPDX-License-Identifier: GPL-3.0-or-later
// See wifi.h. A lost connection is tried again after 1 s, doubling up to a
// minute; the timer is the only place connects are started from. A scan
// pauses the timer, as Wi-Fi can't scan while it's joining, and starts it
// again when the scan ends.
#include "wifi.h"
#include <ctype.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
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
// A scan refused because a join is under way: disconnect and try again,
// every SCAN_RETRY_MS up to SCAN_TRIES times.
#define SCAN_RETRY_MS  200
#define SCAN_TRIES     10
// A scan whose done event hasn't come by then is stopped.
#define SCAN_LIMIT_MS  15000
// A network tried from the screen gets this long to give an address.
#define TRY_LIMIT_MS   20000

static esp_netif_t *sta;
static esp_timer_handle_t retry_timer;
static uint32_t retry_ms = RETRY_FIRST_MS;
// ssid and tz are written under str_lock, so wifi_get and tz_copy get whole
// copies. wifi_set and wifi_forget run one at a time under set_mutex, as the
// console and the screen can both call them.
static char ssid[WIFI_SSID_MAX + 1];        // the network joined or being tried
static char saved_ssid[WIFI_SSID_MAX + 1];  // the one in NVS
static portMUX_TYPE str_lock = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t set_mutex;
static char tz[TZ_MAX + 1] = "UTC0";
static atomic_uint sta_ip;
static atomic_bool have_net, connected, connecting, sntp_started;
// Associated with the network in ssid since the last switch_to, so a
// GOT_IP still queued from the old network is ignored.
static atomic_bool assoc_ok;
static atomic_int last_fail = WIFI_FAIL_NONE;

// A network tried from the screen: in RAM until it gives an address. The
// outcome is handled on the event task; the time limit posts TRY_EVENT
// there too. Each try has a number so a late event from an older one is
// dropped.
ESP_EVENT_DEFINE_BASE(TRY_EVENT);
enum { TRY_EV_TIMEOUT };
static esp_timer_handle_t try_timer;
static atomic_int try_st = WIFI_TRY_NONE;
static atomic_uint try_id;
static int64_t try_deadline_us;             // set_mutex
static atomic_int try_fail = WIFI_FAIL_NONE; // the try's own last failure
static atomic_int try_kind;                 // event task: last failure's kind
static atomic_int try_same;                 // ...and how many in a row
static char try_pass[WIFI_PASS_MAX + 1];    // set_mutex
static void try_timeout(void *arg);
static void try_finish(uint32_t id, bool ok, bool timeout);

// Scan results, written by the event task under scan_lock.
static esp_timer_handle_t scan_timer;
static atomic_bool scanning;
static atomic_int scan_st = WIFI_SCAN_IDLE;
static int scan_tries;
static atomic_bool scan_running;   // started; scan_timer is now the 15 s limit
static atomic_bool scan_closing;   // scan_end has run for this scan
static wifi_net scan_nets[WIFI_SCAN_MAX];
static int scan_count;
static portMUX_TYPE scan_lock = portMUX_INITIALIZER_UNLOCKED;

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
    // During a scan the join waits; scan_end starts it again.
    if (atomic_load(&have_net) && !atomic_load(&scanning)) {
        atomic_store(&connecting, true);
        esp_wifi_connect();
    }
}

static wifi_fail fail_from_reason(int reason)
{
    switch (reason) {
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_MIC_FAILURE:
        return WIFI_FAIL_PASSWORD;
    case WIFI_REASON_NO_AP_FOUND:
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
    case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
    case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD:
        return WIFI_FAIL_NOT_FOUND;
    default:
        return WIFI_FAIL_OTHER;
    }
}

// Event task or esp_timer task. Starts joining again if it was paused.
static void scan_end(bool ok)
{
    // Once only: the done event and the time limit can both get here.
    if (atomic_exchange(&scan_closing, true)) {
        return;
    }
    esp_timer_stop(scan_timer);
    atomic_store(&scan_running, false);
    atomic_store(&scan_st, ok ? WIFI_SCAN_DONE : WIFI_SCAN_FAILED);
    // Last, so a new scan can't start until this one is wound up.
    atomic_store(&scanning, false);
    if (atomic_load(&have_net) && !atomic_load(&connected) && !esp_timer_is_active(retry_timer)) {
        retry_in(100);
    }
}

static void scan_try(void *arg)
{
    if (!atomic_load(&scanning)) {
        return;
    }
    if (atomic_load(&scan_running)) {
        // The done event never came.
        ESP_LOGW(TAG, "scan took over %d s, stopped", SCAN_LIMIT_MS / 1000);
        esp_wifi_scan_stop();
        scan_end(false);
        return;
    }
    esp_err_t err = esp_wifi_scan_start(NULL, false);
    if (err == ESP_OK) {
        atomic_store(&scan_running, true);
        esp_timer_start_once(scan_timer, (uint64_t)SCAN_LIMIT_MS * 1000);
        return;
    }
    if (err == ESP_ERR_WIFI_STATE && ++scan_tries < SCAN_TRIES) {
        // Still joining: stop that, the scan goes first. The leave isn't a
        // failed join.
        atomic_store(&connecting, false);
        esp_wifi_disconnect();
        esp_timer_start_once(scan_timer, SCAN_RETRY_MS * 1000);
        return;
    }
    ESP_LOGW(TAG, "scan didn't start: %s", esp_err_to_name(err));
    scan_end(false);
}

static void scan_done(void)
{
    uint16_t n = WIFI_SCAN_MAX;
    wifi_ap_record_t *rec = malloc(n * sizeof(*rec));
    if (!rec || esp_wifi_scan_get_ap_records(&n, rec) != ESP_OK) {
        free(rec);
        esp_wifi_clear_ap_list();
        scan_end(false);
        return;
    }
    if (!atomic_load(&scanning)) {
        free(rec);
        return;
    }
    taskENTER_CRITICAL(&scan_lock);
    for (int i = 0; i < n; i++) {
        wifi_net *w = &scan_nets[i];
        memcpy(w->ssid, rec[i].ssid, WIFI_SSID_MAX);
        w->ssid[WIFI_SSID_MAX] = 0;
        w->rssi = rec[i].rssi;
        w->secured = rec[i].authmode != WIFI_AUTH_OPEN;
    }
    scan_count = n;
    taskEXIT_CRITICAL(&scan_lock);
    free(rec);
    ESP_LOGI(TAG, "scan found %u networks", n);
    scan_end(true);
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
        atomic_store(&assoc_ok, false);
        // Only a join that failed counts, not a leave or a lost connection.
        if (atomic_exchange(&connecting, false) && !was) {
            wifi_fail f = fail_from_reason(e->reason);
            atomic_store(&last_fail, f);
            if (atomic_load(&try_st) == WIFI_TRY_RUNNING) {
                atomic_store(&try_fail, f);
                int same = atomic_load(&try_kind) == f ? atomic_load(&try_same) + 1 : 1;
                atomic_store(&try_kind, f);
                atomic_store(&try_same, same);
                // Two wrong passwords or two misses in a row end a try
                // early; one may be a fluke, so it runs to its time limit.
                if (same >= 2 && (f == WIFI_FAIL_PASSWORD || f == WIFI_FAIL_NOT_FOUND)) {
                    try_finish(atomic_load(&try_id), false, false);
                }
            }
        }
        if (!atomic_load(&have_net) || atomic_load(&scanning) ||
            esp_timer_is_active(retry_timer)) {
            return;
        }
        ESP_LOGI(TAG, "%s \"%s\" (reason %d), trying again in %lu s",
                 was ? "lost" : "couldn't join", ssid, e->reason,
                 (unsigned long)(retry_ms / 1000));
        retry_in(retry_ms);
        retry_ms = retry_ms * 2 > RETRY_MAX_MS ? RETRY_MAX_MS : retry_ms * 2;
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        const wifi_event_sta_connected_t *e = data;
        char now_ssid[WIFI_SSID_MAX + 1];
        taskENTER_CRITICAL(&str_lock);
        memcpy(now_ssid, ssid, sizeof(now_ssid));
        taskEXIT_CRITICAL(&str_lock);
        size_t n = e->ssid_len < WIFI_SSID_MAX ? e->ssid_len : WIFI_SSID_MAX;
        if (strlen(now_ssid) == n && memcmp(now_ssid, e->ssid, n) == 0) {
            atomic_store(&assoc_ok, true);
        }
    } else if (base == TRY_EVENT && id == TRY_EV_TIMEOUT) {
        try_finish(*(const uint32_t *)data, false, true);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) {
        if (atomic_load(&scanning)) {
            scan_done();
        } else {
            esp_wifi_clear_ap_list();
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = data;
        if (!atomic_load(&assoc_ok)) {
            return;   // from the network before the last switch
        }
        atomic_store(&sta_ip, e->ip_info.ip.addr);
        atomic_store(&connected, true);
        atomic_store(&connecting, false);
        retry_ms = RETRY_FIRST_MS;
        if (atomic_load(&try_st) == WIFI_TRY_RUNNING) {
            try_finish(atomic_load(&try_id), true, false);
        }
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
        memcpy(saved_ssid, ssid, sizeof(ssid));
        load_str(h, "pass", pass, sizeof(pass));
        char saved[TZ_MAX + 1];
        load_str(h, "tz", saved, sizeof(saved));
        if (saved[0]) {
            strcpy(tz, saved);
        }
        nvs_close(h);
    }
    apply_tz();

    set_mutex = xSemaphoreCreateMutex();
    const esp_timer_create_args_t targs = {.callback = retry_fire, .name = "wifi_retry"};
    ESP_ERROR_CHECK(esp_timer_create(&targs, &retry_timer));
    const esp_timer_create_args_t sargs = {.callback = scan_try, .name = "wifi_scan"};
    ESP_ERROR_CHECK(esp_timer_create(&sargs, &scan_timer));
    const esp_timer_create_args_t yargs = {.callback = try_timeout, .name = "wifi_try"};
    ESP_ERROR_CHECK(esp_timer_create(&yargs, &try_timer));
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    sta = esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    // The network is in Pollen's own NVS keys; Wi-Fi keeps nothing in flash.
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(TRY_EVENT, TRY_EV_TIMEOUT, on_event, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    if (ssid[0]) {
        wifi_config_t wc = {0};
        memcpy(wc.sta.ssid, ssid, strlen(ssid));
        memcpy(wc.sta.password, pass, strlen(pass));
        esp_wifi_set_config(WIFI_IF_STA, &wc);
        memset(&wc, 0, sizeof(wc));
        atomic_store(&have_net, true);
        ESP_LOGI(TAG, "joining \"%s\"", ssid);
    } else {
        ESP_LOGI(TAG, "no network saved; set one with: wifi SSID PASSWORD");
    }
    memset(pass, 0, sizeof(pass));
    ESP_ERROR_CHECK(esp_wifi_start());
}

static bool valid(const char *new_ssid, const char *pass)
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
    return true;
}

static void save(const char *new_ssid, const char *pass)
{
    taskENTER_CRITICAL(&str_lock);
    snprintf(saved_ssid, sizeof(saved_ssid), "%s", new_ssid);
    taskEXIT_CRITICAL(&str_lock);
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_str(h, "ssid", new_ssid);
        nvs_set_str(h, "pass", pass);
        nvs_commit(h);
        nvs_close(h);
    }
}

// Under set_mutex: drops any try in progress.
static void try_drop(void)
{
    atomic_fetch_add(&try_id, 1);
    esp_timer_stop(try_timer);
    atomic_store(&try_st, WIFI_TRY_NONE);
    memset(try_pass, 0, sizeof(try_pass));
}

// Under set_mutex: leaves the current network and joins new_ssid, or
// nothing if it's "".
static void switch_to(const char *new_ssid, const char *pass)
{
    size_t sl = strlen(new_ssid), pl = strlen(pass);
    atomic_store(&have_net, false);
    esp_timer_stop(retry_timer);
    // The leave this causes isn't a failed join, and the old address goes
    // now so the screen doesn't show it for the new network.
    atomic_store(&connecting, false);
    atomic_store(&connected, false);
    atomic_store(&sta_ip, 0);
    atomic_store(&assoc_ok, false);
    esp_wifi_disconnect();
    atomic_store(&last_fail, WIFI_FAIL_NONE);
    wifi_config_t wc = {0};
    memcpy(wc.sta.ssid, new_ssid, sl);
    memcpy(wc.sta.password, pass, pl);
    esp_wifi_set_config(WIFI_IF_STA, &wc);
    memset(&wc, 0, sizeof(wc));
    taskENTER_CRITICAL(&str_lock);
    memcpy(ssid, new_ssid, sl + 1);
    taskEXIT_CRITICAL(&str_lock);
    retry_ms = RETRY_FIRST_MS;
    if (sl) {
        atomic_store(&have_net, true);
        retry_in(100);
    }
}

bool wifi_set(const char *new_ssid, const char *pass)
{
    if (!valid(new_ssid, pass)) {
        return false;
    }
    xSemaphoreTake(set_mutex, portMAX_DELAY);
    try_drop();
    save(new_ssid, pass);
    switch_to(new_ssid, pass);
    xSemaphoreGive(set_mutex);
    return true;
}

bool wifi_try(const char *new_ssid, const char *pass)
{
    if (!valid(new_ssid, pass)) {
        return false;
    }
    xSemaphoreTake(set_mutex, portMAX_DELAY);
    try_drop();
    snprintf(try_pass, sizeof(try_pass), "%s", pass);
    atomic_store(&try_fail, WIFI_FAIL_NONE);
    atomic_store(&try_kind, WIFI_FAIL_NONE);
    atomic_store(&try_same, 0);
    atomic_store(&try_st, WIFI_TRY_RUNNING);
    switch_to(new_ssid, pass);
    try_deadline_us = esp_timer_get_time() + (int64_t)TRY_LIMIT_MS * 1000;
    esp_timer_start_once(try_timer, (uint64_t)TRY_LIMIT_MS * 1000);
    xSemaphoreGive(set_mutex);
    return true;
}

// esp_timer task: hands the time limit to the event task.
static void try_timeout(void *arg)
{
    uint32_t id = atomic_load(&try_id);
    esp_event_post(TRY_EVENT, TRY_EV_TIMEOUT, &id, sizeof(id), 0);
}

// Event task: try id worked (ok) or didn't. Saves the network that worked,
// or goes back to the saved one. A timeout before the deadline is from an
// older try's timer.
static void try_finish(uint32_t id, bool ok, bool timeout)
{
    // Never wait here: a task holding set_mutex can be waiting on Wi-Fi,
    // which can be waiting on this task. Whoever holds it is setting,
    // trying or forgetting a network, which replaces this try anyway.
    if (xSemaphoreTake(set_mutex, 0) != pdTRUE) {
        return;
    }
    if (atomic_load(&try_st) != WIFI_TRY_RUNNING || id != atomic_load(&try_id) ||
        (timeout && esp_timer_get_time() < try_deadline_us)) {
        xSemaphoreGive(set_mutex);
        return;
    }
    esp_timer_stop(try_timer);
    char now_ssid[WIFI_SSID_MAX + 1];
    taskENTER_CRITICAL(&str_lock);
    memcpy(now_ssid, ssid, sizeof(now_ssid));
    taskEXIT_CRITICAL(&str_lock);
    if (ok) {
        save(now_ssid, try_pass);
        memset(try_pass, 0, sizeof(try_pass));
        atomic_store(&try_st, WIFI_TRY_OK);
        ESP_LOGI(TAG, "saved \"%s\"", now_ssid);
        xSemaphoreGive(set_mutex);
        return;
    }
    // The last failure seen, or a timeout if there was none.
    if (atomic_load(&try_fail) == WIFI_FAIL_NONE) {
        atomic_store(&try_fail, WIFI_FAIL_TIMEOUT);
    }
    memset(try_pass, 0, sizeof(try_pass));
    char old_ssid[WIFI_SSID_MAX + 1] = "", old_pass[WIFI_PASS_MAX + 1] = "";
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        load_str(h, "ssid", old_ssid, sizeof(old_ssid));
        load_str(h, "pass", old_pass, sizeof(old_pass));
        nvs_close(h);
    }
    ESP_LOGI(TAG, "\"%s\" didn't join, back to %s%s%s", now_ssid,
             old_ssid[0] ? "\"" : "no network", old_ssid, old_ssid[0] ? "\"" : "");
    switch_to(old_ssid, old_pass);
    memset(old_pass, 0, sizeof(old_pass));
    atomic_store(&try_st, WIFI_TRY_FAILED);
    xSemaphoreGive(set_mutex);
}

wifi_try_state wifi_try_get(wifi_fail *why)
{
    if (why) {
        *why = atomic_load(&try_fail);
    }
    return atomic_load(&try_st);
}

void wifi_saved_ssid(char out[WIFI_SSID_MAX + 1])
{
    taskENTER_CRITICAL(&str_lock);
    memcpy(out, saved_ssid, WIFI_SSID_MAX + 1);
    taskEXIT_CRITICAL(&str_lock);
    out[WIFI_SSID_MAX] = 0;
}

void wifi_forget(void)
{
    xSemaphoreTake(set_mutex, portMAX_DELAY);
    try_drop();
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_key(h, "ssid");
        nvs_erase_key(h, "pass");
        nvs_commit(h);
        nvs_close(h);
    }
    taskENTER_CRITICAL(&str_lock);
    saved_ssid[0] = 0;
    taskEXIT_CRITICAL(&str_lock);
    switch_to("", "");
    xSemaphoreGive(set_mutex);
}

wifi_phase wifi_get(char ssid_out[WIFI_SSID_MAX + 1])
{
    taskENTER_CRITICAL(&str_lock);
    memcpy(ssid_out, ssid, WIFI_SSID_MAX + 1);
    taskEXIT_CRITICAL(&str_lock);
    ssid_out[WIFI_SSID_MAX] = 0;
    if (!atomic_load(&have_net)) {
        return WIFI_OFF;
    }
    return atomic_load(&connected) ? WIFI_UP : WIFI_JOINING;
}

wifi_fail wifi_last_fail(void)
{
    return atomic_load(&last_fail);
}

void wifi_scan_start(void)
{
    if (atomic_exchange(&scanning, true)) {
        return;
    }
    atomic_store(&scan_closing, false);
    atomic_store(&scan_st, WIFI_SCAN_RUNNING);
    scan_tries = 0;
    atomic_store(&scan_running, false);
    esp_timer_stop(retry_timer);
    esp_timer_stop(scan_timer);
    esp_timer_start_once(scan_timer, 10 * 1000);
}

wifi_scan_state wifi_scan_state_get(void)
{
    return atomic_load(&scan_st);
}

int wifi_scan_results(wifi_net *out, int max)
{
    taskENTER_CRITICAL(&scan_lock);
    int n = scan_count < max ? scan_count : max;
    memcpy(out, scan_nets, n * sizeof(*out));
    taskEXIT_CRITICAL(&scan_lock);
    return n;
}

uint32_t wifi_ip(void)
{
    return atomic_load(&sta_ip);
}

bool wifi_connected(void)
{
    return atomic_load(&connected);
}

int wifi_rssi(void)
{
    wifi_ap_record_t ap;
    if (!atomic_load(&connected) || esp_wifi_sta_get_ap_info(&ap) != ESP_OK) {
        return 0;
    }
    return ap.rssi;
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
    taskENTER_CRITICAL(&str_lock);
    strcpy(tz, new_tz);
    taskEXIT_CRITICAL(&str_lock);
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

void tz_copy(char *out, size_t size)
{
    if (!size) {
        return;
    }
    taskENTER_CRITICAL(&str_lock);
    size_t n = strnlen(tz, size - 1);
    memcpy(out, tz, n);
    taskEXIT_CRITICAL(&str_lock);
    out[n] = 0;
}
