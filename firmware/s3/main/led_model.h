// SPDX-License-Identifier: GPL-3.0-or-later
// What colour the status LED should be, from the state of the box. Pure:
// led.c feeds it and sends the result to the LED.
#ifndef LED_MODEL_H
#define LED_MODEL_H

#include <stdbool.h>
#include <stdint.h>

#define LED_OFF 0
#define LED_DIM 1
#define LED_NORMAL 2
#define LED_LEVELS 3
#define LED_DEFAULT LED_DIM

// Brightest channel for each setting, out of 255.
#define LED_MAX_DIM 8
#define LED_MAX_NORMAL 24

#define LED_WIFI_DOWN_MS 30000

// The screensaver's glow: amber to green to blue and back over
// LED_GLOW_MS, at half the setting's top. A landing pulses up to the top
// and back in LED_LAND_MS.
#define LED_GLOW_MS 60000
#define LED_LAND_MS 1500

typedef struct {
    uint8_t r, g, b;
} led_rgb;

typedef struct {
    bool beaming;            // a send under way
    bool beam_ok;            // how the last send went
    bool receiving;          // a Put coming in
    uint32_t recv_seq;       // counts files saved
    uint32_t input_seq;      // counts button and encoder input
    bool call_active;
    uint32_t call_bytes;     // moves when the call's data moves
    bool screen_on;
    bool saver_on;           // the screensaver is running (screen_on too)
    uint32_t saver_landings; // counts grains landing on the saver
    bool wifi_saved;
    bool wifi_up;
    bool wifi_setup;         // scanning or joining from the screens
    bool clock_set;
    int hour;                // local, 0 to 23
    uint8_t setting;         // LED_OFF, LED_DIM or LED_NORMAL
} led_in;

typedef struct {
    bool init;
    bool beaming, receiving, call;
    uint32_t recv_seq_at_start;
    bool recv_pending;       // a Put ended, waiting to see if the file was saved
    uint32_t recv_pending_at;
    uint32_t last_recv_seq;
    uint32_t flash_until;
    bool flash_active, flash_ok;
    bool unread;
    uint32_t unread_input;
    uint32_t last_bytes, flicker_at, flicker_until;
    bool flickered;
    bool wifi_timing;
    bool wifi_long;          // down past LED_WIFI_DOWN_MS, kept across the ms wrap
    uint32_t wifi_since;
    uint32_t landings;
    bool land_active;
    uint32_t land_at;
} led_model;

void led_model_init(led_model *m);

// Call every 20 ms or so while the result isn't black, now in ms.
led_rgb led_model_step(led_model *m, const led_in *in, uint32_t now);

const char *led_setting_name(uint8_t setting);

#endif
