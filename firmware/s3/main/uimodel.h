// SPDX-License-Identifier: GPL-3.0-or-later
// The screen's pure logic, with no hardware, so it can be tested on the
// host: list scrolling, the screen timeout choices, text formatting, the
// Wi-Fi network list and text entry with the encoder.
#ifndef UIMODEL_H
#define UIMODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>
#include "wifi.h"

// A list of count items shown rows at a time, sel highlighted. top is the
// first item on screen. sel stays in 0..count-1 (0 with an empty list).
typedef struct {
    int count;
    int rows;
    int sel;
    int top;
} ui_list;

void ui_list_init(ui_list *l, int count, int rows);
// Moves the highlight by delta, stopping at the ends, and scrolls so it
// stays on screen.
void ui_list_move(ui_list *l, int delta);
// After the item count changes: keeps sel and top in range.
void ui_list_set_count(ui_list *l, int count);

// Screen timeout choices in minutes, 0 for never. Default 2.
#define UI_TIMEOUT_DEFAULT 2
// The next choice after min, in the order 1, 2, 5, 10, never, 1...
uint8_t ui_timeout_next(uint8_t min);
// One of the choices.
bool ui_timeout_valid(uint8_t min);
// The panel should go off: no input for min minutes (0 is never).
// Times are a free-running millisecond count; differences wrap safely.
bool ui_sleep_due(uint32_t now_ms, uint32_t last_input_ms, uint8_t min);

// Contrast levels, low to high, as the SSD1306's 0x81 value.
#define UI_CONTRAST_LEVELS 3
#define UI_CONTRAST_DEFAULT 2
uint8_t ui_contrast_value(uint8_t level);
const char *ui_contrast_name(uint8_t level);

// A byte count in at most 5 characters: 0B to 1023B, 1.0K to 9.9K, 10K to
// 1023K, 1.0M to 9.9M, 10M up. Rounds down.
void ui_fmt_size(char *out, size_t size, uint64_t bytes);
// done of total as 0 to 100, rounded down; 0 if total is 0.
int ui_percent(uint64_t done, uint64_t total);
// A bar of width characters, '#' for done and '.' for the rest.
void ui_fmt_bar(char *out, size_t size, int width, uint64_t done, uint64_t total);
// HH:MM, or --:-- before the clock is set (a year before 2020).
void ui_fmt_clock(char *out, size_t size, const struct tm *tm);
// "Dec 10 14:03", or "" before 2020 (FAT's 1980 default).
void ui_fmt_date(char *out, size_t size, const struct tm *tm);
// label then value, padded so value ends at column cols (cut if both
// don't fit, label first).
void ui_fmt_row(char *out, size_t size, int cols, const char *label, const char *value);

// Drops hidden networks (no SSID), merges ones with the same SSID keeping
// the strongest, and sorts strongest first. Returns the new count.
int ui_nets_tidy(wifi_net *nets, int count);
// Signal as 0 to 4 bars: 4 from -55 dBm, 3 from -65, 2 from -75, 1 from -85.
int ui_signal_bars(int rssi);
// The bars as 4 characters, "###." for 3.
void ui_fmt_bars(char *out, size_t size, int rssi);
// A password wifi_set takes for a secured network: 8 to 63 characters,
// or 64 hex digits.
bool ui_pass_valid(const char *pass);
// 1 to 32 characters.
bool ui_ssid_valid(const char *ssid);

// Text entry with the encoder: turning runs through the current character
// set, a press adds that character. Space is in every set but digits.
typedef enum {
    UI_SET_LOWER,
    UI_SET_UPPER,
    UI_SET_DIGITS,
    UI_SET_SYMBOLS,
    UI_SETS,
} ui_charset;
#define UI_TEXT_MAX WIFI_PASS_MAX
typedef struct {
    char text[UI_TEXT_MAX + 1];
    int len;
    int max;     // at most UI_TEXT_MAX
    int set;     // ui_charset
    int pos;     // index in the set
} ui_text;

// Empty, lower case, at most max characters.
void ui_text_init(ui_text *t, int max);
// Wipes the text, e.g. a password once it's been used.
void ui_text_clear(ui_text *t);
// Moves through the set by delta, wrapping at the ends.
void ui_text_turn(ui_text *t, int delta);
// The character under the cursor.
char ui_text_char(const ui_text *t);
// Adds it. False when the text is full.
bool ui_text_add(ui_text *t);
// Deletes the last character. False when there's none.
bool ui_text_delete(ui_text *t);
// The next set, lower to upper to digits to symbols, starting at its first.
void ui_text_next_set(ui_text *t);
// Short names for the sets: "abc", "ABC", "123", "#+=".
const char *ui_charset_name(int set);
// The end of the text that fits in cols, with '<' first if it's cut.
void ui_text_view(const ui_text *t, char *out, size_t size, int cols);
// The set around the cursor in cols, the cursor's character in brackets
// in the middle, e.g. "wxy[z] ab".
void ui_text_strip(const ui_text *t, char *out, size_t size, int cols);

#endif
