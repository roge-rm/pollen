// SPDX-License-Identifier: GPL-3.0-or-later
// The board's WS2812 on GPIO 48 as a status light (led_model.c says what it
// shows). The setting is the NVS key `led` in namespace `pollen`.
#ifndef LED_H
#define LED_H

#include <stdint.h>

// Starts the LED task. Call after nvs_flash_init.
void led_start(void);

// Off, dim or normal (led_model.h), saved to NVS.
void led_set_setting(uint8_t setting);
uint8_t led_get_setting(void);

#endif
