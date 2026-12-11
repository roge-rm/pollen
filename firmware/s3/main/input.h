// SPDX-License-Identifier: GPL-3.0-or-later
// Rotary encoder (quadrature on PCNT, one step per detent), its switch and
// four buttons, all to GND with internal pull-ups and a 20 ms debounce.
// Events go to a queue read with input_get; a full queue drops new events.
#ifndef INPUT_H
#define INPUT_H

#include <stdbool.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"

#define INPUT_ENC_A   15
#define INPUT_ENC_B   16
#define INPUT_ENC_SW  17
#define INPUT_NBUTTONS 4
// Raw quadrature counts per detent (most encoders give 4).
#define INPUT_COUNTS_PER_DETENT 4

typedef enum {
    INPUT_ENC_STEP,      // value is +1 or -1
    INPUT_ENC_DOWN,      // encoder switch pressed
    INPUT_ENC_UP,
    INPUT_BTN_DOWN,      // gpio is the button's GPIO number
    INPUT_BTN_UP,
} input_type;

typedef struct {
    input_type type;
    int8_t value;
    uint8_t gpio;
    int32_t raw;         // total raw encoder count when the event happened
} input_event;

typedef struct {
    int32_t steps;       // detent steps since boot
    int32_t raw;         // raw counts since boot
    bool sw;             // encoder switch down
    bool btn[INPUT_NBUTTONS];   // down
} input_state;

extern const uint8_t input_button_gpio[INPUT_NBUTTONS];

// Sets up the pins, PCNT and the polling task. False if PCNT or the task
// couldn't be made.
bool input_init(void);
// Next event, false on timeout.
bool input_get(input_event *ev, TickType_t timeout);
void input_get_state(input_state *st);
// Drops the events waiting, e.g. those pressed while the screen was blocked.
void input_flush(void);

#endif
