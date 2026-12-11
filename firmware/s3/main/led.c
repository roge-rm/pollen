// SPDX-License-Identifier: GPL-3.0-or-later
// See led.h.
//
// The task reads uistate and the Wi-Fi, PPP and BBS status about every 20 ms
// while the LED is lit and every 100 ms while it's dark, and writes to the
// LED only when the colour changes. The RMT sends the WS2812 bit stream.
#include "led.h"
#include <time.h>
#include "driver/rmt_tx.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "bbs.h"
#include "led_model.h"
#include "pppserver.h"
#include "uistate.h"
#include "wifi.h"

#define TAG "led"
#define LED_GPIO 48
#define NVS_NS "pollen"
#define ACTIVE_MS 20
#define IDLE_MS 100

static rmt_channel_handle_t chan;
static rmt_encoder_handle_t enc;
static volatile uint8_t setting = LED_DEFAULT;

uint8_t led_get_setting(void)
{
    return setting;
}

void led_set_setting(uint8_t s)
{
    if (s >= LED_LEVELS) {
        return;
    }
    setting = s;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "led", s);
        nvs_commit(h);
        nvs_close(h);
    }
}

static bool hw_init(void)
{
    // 10 MHz ticks of 100 ns. WS2812 bits: 0 is 0.3 us high, 0.9 low; 1 is
    // 0.9 high, 0.3 low.
    rmt_tx_channel_config_t cc = {
        .gpio_num = LED_GPIO,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10000000,
        .mem_block_symbols = 48,
        .trans_queue_depth = 2,
    };
    rmt_bytes_encoder_config_t ec = {
        .bit0 = {.level0 = 1, .duration0 = 3, .level1 = 0, .duration1 = 9},
        .bit1 = {.level0 = 1, .duration0 = 9, .level1 = 0, .duration1 = 3},
        .flags.msb_first = 1,
    };
    if (rmt_new_tx_channel(&cc, &chan) != ESP_OK || rmt_new_bytes_encoder(&ec, &enc) != ESP_OK ||
        rmt_enable(chan) != ESP_OK) {
        return false;
    }
    return true;
}

static void send(led_rgb c)
{
    uint8_t grb[3] = {c.g, c.r, c.b};
    rmt_transmit_config_t tc = {.loop_count = 0};
    if (rmt_transmit(chan, enc, grb, sizeof(grb), &tc) == ESP_OK) {
        rmt_tx_wait_all_done(chan, 20);
    }
}

static void load_setting(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    uint8_t v;
    if (nvs_get_u8(h, "led", &v) == ESP_OK && v < LED_LEVELS) {
        setting = v;
    }
    nvs_close(h);
}

static void led_task(void *arg)
{
    led_model m;
    led_model_init(&m);
    led_rgb shown = {0, 0, 0};
    bool first = true;
    uint32_t wait = IDLE_MS;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(wait));
        uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
        uistate us;
        uis_get(&us);
        led_in in = {
            .beaming = us.beaming,
            .beam_ok = us.beam_ok,
            .receiving = us.receiving,
            .recv_seq = us.recv_seq,
            .input_seq = us.input_seq,
            .call_active = us.call_active,
            .screen_on = us.screen_on,
            .saver_on = us.saver_on,
            .saver_landings = us.saver_landings,
            .wifi_setup = us.wifi_setup,
            .setting = setting,
        };
        if (us.call_active) {
            pppserver_state ps;
            pppserver_status(&ps);
            bbs_state bs;
            bbs_status(&bs);
            in.call_bytes = ps.bytes_in + ps.bytes_out + bs.bytes_in + bs.bytes_out;
        }
        char ssid[WIFI_SSID_MAX + 1];
        wifi_saved_ssid(ssid);
        in.wifi_saved = ssid[0] != 0;
        in.wifi_up = wifi_ip() != 0;
        time_t t = time(NULL);
        struct tm tm;
        localtime_r(&t, &tm);
        in.clock_set = t > 1700000000;
        in.hour = tm.tm_hour;
        led_rgb c = led_model_step(&m, &in, now);
        if (first || c.r != shown.r || c.g != shown.g || c.b != shown.b) {
            send(c);
            shown = c;
            first = false;
        }
        bool lit = c.r || c.g || c.b;
        // Dark but about to blink or flash: keep the faster pace while any
        // animation could start.
        wait = lit || m.flash_active || m.recv_pending ? ACTIVE_MS : IDLE_MS;
    }
}

void led_start(void)
{
    load_setting();
    if (!hw_init()) {
        ESP_LOGW(TAG, "LED on GPIO %d not set up", LED_GPIO);
        return;
    }
    xTaskCreatePinnedToCore(led_task, "led", 3072, NULL, 1, NULL, 0);
}
