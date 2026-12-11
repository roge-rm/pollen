// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "driver/gpio.h"
#include "driver/pulse_cnt.h"
#include "esp_log.h"
#include "input.h"

static const char *TAG = "input";

#define POLL_MS     5
#define DEBOUNCE_MS 20
#define PARTIAL_MS  300     // idle time before a part-detent count is logged
#define PCNT_LIMIT  1000

const uint8_t input_button_gpio[INPUT_NBUTTONS] = {18, 8, 41, 42};

static QueueHandle_t ev_q;
static pcnt_unit_handle_t pcnt;
static portMUX_TYPE state_lock = portMUX_INITIALIZER_UNLOCKED;
static input_state state;

// One debounced line: it changes after it has read the new level for
// DEBOUNCE_MS in a row.
typedef struct {
    int gpio;
    bool down;
    int count;
} line;

static line sw_line = { .gpio = INPUT_ENC_SW };
static line btn_line[INPUT_NBUTTONS];

static void post(input_type type, int value, int gpio, int32_t raw)
{
    input_event ev = { type, (int8_t)value, (uint8_t)gpio, raw };
    xQueueSend(ev_q, &ev, 0);
}

// True when the debounced level changed.
static bool line_poll(line *l)
{
    bool now = gpio_get_level(l->gpio) == 0;
    if (now == l->down) {
        l->count = 0;
    } else if (++l->count >= DEBOUNCE_MS / POLL_MS) {
        l->down = now;
        l->count = 0;
        return true;
    }
    return false;
}

static void input_task(void *arg)
{
    int last = 0, acc = 0, idle_ms = 0;
    bool partial_logged = false;
    int32_t raw = 0;
    TickType_t wake = xTaskGetTickCount();
    for (;;) {
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(POLL_MS));

        int cur = 0;
        pcnt_unit_get_count(pcnt, &cur);
        // accum_count: the driver keeps counting past the limits, so the
        // count is never cleared and nothing is lost between reads.
        int d = cur - last;
        last = cur;
        if (d) {
            raw += d;
            acc += d;
            idle_ms = 0;
            partial_logged = false;
            taskENTER_CRITICAL(&state_lock);
            state.raw = raw;
            taskEXIT_CRITICAL(&state_lock);
            while (abs(acc) >= INPUT_COUNTS_PER_DETENT) {
                int s = acc > 0 ? 1 : -1;
                acc -= s * INPUT_COUNTS_PER_DETENT;
                taskENTER_CRITICAL(&state_lock);
                state.steps += s;
                taskEXIT_CRITICAL(&state_lock);
                post(INPUT_ENC_STEP, s, 0, raw);
            }
        } else if (acc && !partial_logged && (idle_ms += POLL_MS) >= PARTIAL_MS) {
            ESP_LOGI(TAG, "encoder rests at %d raw count(s) into a detent (raw %d)",
                     acc, (int)raw);
            partial_logged = true;
        }

        if (line_poll(&sw_line)) {
            taskENTER_CRITICAL(&state_lock);
            state.sw = sw_line.down;
            taskEXIT_CRITICAL(&state_lock);
            post(sw_line.down ? INPUT_ENC_DOWN : INPUT_ENC_UP, 0, INPUT_ENC_SW, raw);
        }
        for (int i = 0; i < INPUT_NBUTTONS; i++) {
            if (line_poll(&btn_line[i])) {
                taskENTER_CRITICAL(&state_lock);
                state.btn[i] = btn_line[i].down;
                taskEXIT_CRITICAL(&state_lock);
                post(btn_line[i].down ? INPUT_BTN_DOWN : INPUT_BTN_UP, 0,
                     btn_line[i].gpio, raw);
            }
        }
    }
}

bool input_init(void)
{
    uint64_t mask = (1ULL << INPUT_ENC_A) | (1ULL << INPUT_ENC_B) | (1ULL << INPUT_ENC_SW);
    for (int i = 0; i < INPUT_NBUTTONS; i++) {
        btn_line[i].gpio = input_button_gpio[i];
        mask |= 1ULL << input_button_gpio[i];
    }
    gpio_config_t io = {
        .pin_bit_mask = mask,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    if (gpio_config(&io) != ESP_OK) {
        return false;
    }

    // Both edges of both lines count, which gives 4 counts per full cycle.
    // The hardware counter resets at each limit and the driver adds it in
    // (accum_count, which needs watch points on both limits).
    pcnt_unit_config_t uc = { .low_limit = -PCNT_LIMIT, .high_limit = PCNT_LIMIT,
                              .flags.accum_count = 1 };
    if (pcnt_new_unit(&uc, &pcnt) != ESP_OK ||
        pcnt_unit_add_watch_point(pcnt, PCNT_LIMIT) != ESP_OK ||
        pcnt_unit_add_watch_point(pcnt, -PCNT_LIMIT) != ESP_OK) {
        return false;
    }
    pcnt_glitch_filter_config_t fc = { .max_glitch_ns = 10000 };
    pcnt_chan_config_t ca = { .edge_gpio_num = INPUT_ENC_A, .level_gpio_num = INPUT_ENC_B };
    pcnt_chan_config_t cb = { .edge_gpio_num = INPUT_ENC_B, .level_gpio_num = INPUT_ENC_A };
    pcnt_channel_handle_t cha, chb;
    if (pcnt_unit_set_glitch_filter(pcnt, &fc) != ESP_OK ||
        pcnt_new_channel(pcnt, &ca, &cha) != ESP_OK ||
        pcnt_new_channel(pcnt, &cb, &chb) != ESP_OK) {
        return false;
    }
    pcnt_channel_set_edge_action(cha, PCNT_CHANNEL_EDGE_ACTION_DECREASE,
                                 PCNT_CHANNEL_EDGE_ACTION_INCREASE);
    pcnt_channel_set_level_action(cha, PCNT_CHANNEL_LEVEL_ACTION_KEEP,
                                  PCNT_CHANNEL_LEVEL_ACTION_INVERSE);
    pcnt_channel_set_edge_action(chb, PCNT_CHANNEL_EDGE_ACTION_INCREASE,
                                 PCNT_CHANNEL_EDGE_ACTION_DECREASE);
    pcnt_channel_set_level_action(chb, PCNT_CHANNEL_LEVEL_ACTION_KEEP,
                                  PCNT_CHANNEL_LEVEL_ACTION_INVERSE);
    // The PCNT setup may have reset the pads' pulls.
    gpio_pullup_en(INPUT_ENC_A);
    gpio_pullup_en(INPUT_ENC_B);
    if (pcnt_unit_enable(pcnt) != ESP_OK || pcnt_unit_clear_count(pcnt) != ESP_OK ||
        pcnt_unit_start(pcnt) != ESP_OK) {
        return false;
    }

    ev_q = xQueueCreate(16, sizeof(input_event));
    if (!ev_q) {
        return false;
    }
    return xTaskCreate(input_task, "input", 3072, NULL, 4, NULL) == pdPASS;
}

bool input_get(input_event *ev, TickType_t timeout)
{
    return xQueueReceive(ev_q, ev, timeout) == pdTRUE;
}

void input_flush(void)
{
    xQueueReset(ev_q);
}

void input_get_state(input_state *st)
{
    taskENTER_CRITICAL(&state_lock);
    *st = state;
    taskEXIT_CRITICAL(&state_lock);
}
