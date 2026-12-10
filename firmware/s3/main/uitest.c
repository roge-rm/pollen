// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "display.h"
#include "input.h"
#include "wifi.h"
#include "uitest.h"

static const char *TAG = "input";

static void log_event(const input_event *ev)
{
    switch (ev->type) {
    case INPUT_ENC_STEP:
        ESP_LOGI(TAG, "encoder %+d (raw %d)", ev->value, (int)ev->raw);
        break;
    case INPUT_ENC_DOWN:
        ESP_LOGI(TAG, "encoder switch down");
        break;
    case INPUT_ENC_UP:
        ESP_LOGI(TAG, "encoder switch up");
        break;
    case INPUT_BTN_DOWN:
        ESP_LOGI(TAG, "button GPIO %d down", ev->gpio);
        break;
    case INPUT_BTN_UP:
        ESP_LOGI(TAG, "button GPIO %d up", ev->gpio);
        break;
    }
}

static void draw(void)
{
    input_state st;
    input_get_state(&st);
    char s[32];
    display_clear();
    display_text(0, 0, "Pollen test");
    display_invert_row(0);
    snprintf(s, sizeof s, "Enc %ld raw %ld", (long)st.steps, (long)st.raw);
    display_text(0, 1, s);
    snprintf(s, sizeof s, "Switch %d: %s", INPUT_ENC_SW, st.sw ? "DOWN" : "up");
    display_text(0, 2, s);
    for (int i = 0; i < INPUT_NBUTTONS; i += 2) {
        snprintf(s, sizeof s, "%2d %-4s %2d %-4s",
                 input_button_gpio[i], st.btn[i] ? "DN" : "up",
                 input_button_gpio[i + 1], st.btn[i + 1] ? "DN" : "up");
        display_text(0, 3 + i / 2, s);
    }
    display_text(0, 5, wifi_connected() ? "Wi-Fi up" : "Wi-Fi down");
    uint32_t ip = wifi_ip();
    if (ip) {
        snprintf(s, sizeof s, "%u.%u.%u.%u", (unsigned)(ip & 255), (unsigned)(ip >> 8 & 255),
                 (unsigned)(ip >> 16 & 255), (unsigned)(ip >> 24));
        display_text(0, 6, s);
    }
    snprintf(s, sizeof s, "OLED 0x%02X", display_address());
    display_text(0, 7, s);
    display_flush();
}

static void ui_task(void *arg)
{
    bool oled = display_init();
    if (oled) {
        ESP_LOGI(TAG, "OLED answered at 0x%02X", display_address());
    } else {
        ESP_LOGW(TAG, "OLED didn't answer at 0x3C or 0x3D, console only");
    }
    for (;;) {
        input_event ev;
        if (input_get(&ev, pdMS_TO_TICKS(500))) {
            log_event(&ev);
        }
        if (oled) {
            draw();
        }
    }
}

void uitest_start(void)
{
    if (!input_init()) {
        ESP_LOGE(TAG, "input setup failed");
        return;
    }
    xTaskCreate(ui_task, "uitest", 4096, NULL, 1, NULL);
}

void uitest_print(void)
{
    input_state st;
    input_get_state(&st);
    printf("input: encoder %ld steps, raw %ld (%d per detent), switch GPIO %d %s\n",
           (long)st.steps, (long)st.raw, INPUT_COUNTS_PER_DETENT, INPUT_ENC_SW,
           st.sw ? "down" : "up");
    for (int i = 0; i < INPUT_NBUTTONS; i++) {
        printf("input: button GPIO %d %s\n", input_button_gpio[i], st.btn[i] ? "down" : "up");
    }
    printf("input: OLED %s\n", display_address() ? "answered" : "not found");
}
