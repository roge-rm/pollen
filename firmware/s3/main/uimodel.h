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

// How long without input before the screensaver, in seconds: 30, 60,
// 120 or 300. Default 60.
#define UI_SAVER_AFTER_DEFAULT 60
// The next choice after secs, round to the first.
uint16_t ui_saver_after_next(uint16_t secs);
bool ui_saver_after_valid(uint16_t secs);
// "30 s", "1 min", "5 min".
void ui_fmt_saver_after(char *out, size_t size, uint16_t secs);

// The screen from the time since the last input: on, the screensaver, or
// off. off_min is the screen-off timeout (0 is never). The saver only runs
// when saver is on and it comes before the screen goes off.
typedef enum {
    UI_SCREEN_ON,
    UI_SCREEN_SAVER,
    UI_SCREEN_OFF,
} ui_screen_mode;
// Times are 64-bit milliseconds, so they never wrap.
ui_screen_mode ui_screen_mode_at(uint64_t now_ms, uint64_t last_input_ms, bool saver,
                                 uint16_t saver_secs, uint8_t off_min);
// Input while the saver runs or the screen is off only brings the screen
// back; it does nothing else.
bool ui_input_swallowed(ui_screen_mode mode);
// Input in the UI_WAKE_IGNORE_MS after a wake goes too, so a spin of the
// encoder that woke the screen doesn't move the highlight.
#define UI_WAKE_IGNORE_MS 300
bool ui_wake_ignored(uint64_t now_ms, uint64_t woke_ms);

// Contrast levels, low to high, as the SSD1306's 0x81 value.
#define UI_CONTRAST_LEVELS 3
#define UI_CONTRAST_DEFAULT 2
uint8_t ui_contrast_value(uint8_t level);
const char *ui_contrast_name(uint8_t level);

// A byte count in at most 5 characters: 0B to 1023B, 1.0K to 9.9K, 10K to
// 1023K, 1.0M to 9.9M, 10M to 1023M, 1.0G to 9.9G, 10G up. Rounds down.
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

// Throughput over the last UI_HIST_LEN seconds: fed a running byte count
// once a second, it keeps the bytes moved in each second.
#define UI_HIST_LEN 60
typedef struct {
    uint32_t v[UI_HIST_LEN];
    int head;            // where the next sample goes
    int count;           // samples kept, up to UI_HIST_LEN
    uint32_t last;       // the count at the last tick
    bool primed;         // last is set
} ui_hist;

void ui_hist_reset(ui_hist *h);
// The first tick after a reset only takes the count. A count lower than
// the last one is a new count from 0 (a new call).
void ui_hist_tick(ui_hist *h, uint32_t total);
// Bytes in the second age seconds ago, 0 the newest; 0 past what's kept.
uint32_t ui_hist_get(const ui_hist *h, int age);
// The biggest sample kept, 0 if none.
uint32_t ui_hist_max(const ui_hist *h);

// Transfer speed from the last few progress samples, about a second apart.
#define UI_RATE_LEN 6
typedef struct {
    uint32_t ms[UI_RATE_LEN];
    uint32_t bytes[UI_RATE_LEN];
    int head, count;
} ui_rate;

void ui_rate_reset(ui_rate *r);
// A sample: bytes done at time ms. Fewer bytes than the last sample start
// it over.
void ui_rate_add(ui_rate *r, uint32_t ms, uint32_t bytes);
// Bytes a second over the samples kept; 0 until they span half a second.
uint32_t ui_rate_bps(const ui_rate *r);
// Seconds left at bps, rounded up, or -1 if not known (no speed or total).
int32_t ui_eta(uint32_t done, uint32_t total, uint32_t bps);
// "0.4 KB/s", "9.9 KB/s", "12 KB/s".
void ui_fmt_rate(char *out, size_t size, uint32_t bps);
// "0:07", "12:05", "1:02:03"; "-:--" for -1.
void ui_fmt_secs(char *out, size_t size, int32_t secs);

// Text wider than its box slides across: still for UI_SLIDE_WAIT_MS, then
// moves UI_SLIDE_PX_S pixels a second to its end, rests there for
// UI_SLIDE_END_MS and goes back to the start, once. Returns the pixels to
// shift it left, ms after it was first shown.
#define UI_SLIDE_WAIT_MS 1200
#define UI_SLIDE_END_MS 1000
#define UI_SLIDE_PX_S 30
int ui_slide(int text_w, int box_w, uint32_t ms);
// How long the slide takes, wait and rest included; 0 if it fits.
uint32_t ui_slide_ms(int text_w, int box_w);

// Pop-up notes: a tick for good news, a cross for a failure.
typedef enum {
    UI_NOTE_INFO,
    UI_NOTE_OK,
    UI_NOTE_FAIL,
} ui_note_kind;
ui_note_kind ui_note_kind_of(const char *text);
// Splits s into two lines of at most cols characters, the first at a space
// where it can be; the second is cut. Returns the lines used (0 for "").
int ui_wrap2(const char *s, int cols, char *l1, char *l2, size_t size);

// Setting the clock by hand: year, month, day, hour and minute in local
// time. Turning changes the field under the cursor: the year stops at its
// ends, the rest wrap, and the day is held to the month's length.
enum {
    UI_DT_YEAR,
    UI_DT_MONTH,
    UI_DT_DAY,
    UI_DT_HOUR,
    UI_DT_MINUTE,
    UI_DT_FIELDS,
};
#define UI_DT_YEAR_MIN 2020
#define UI_DT_YEAR_MAX 2099
typedef struct {
    int year, month, day;    // month and day from 1
    int hour, minute;
    int field;               // UI_DT_*
} ui_dt;

bool ui_leap_year(int year);
// 28 to 31; 0 for a month outside 1 to 12.
int ui_days_in_month(int year, int month);
// From local time now, or 2026-01-01 00:00 if the clock was never set (a
// year before 2020). The cursor on the year.
void ui_dt_init(ui_dt *d, const struct tm *now);
void ui_dt_turn(ui_dt *d, int delta);
// The cursor to the next field, back to the year after the minute.
void ui_dt_next(ui_dt *d);
// As a struct tm for mktime, seconds 0 and tm_isdst -1 (mktime works out
// DST from TZ).
void ui_dt_to_tm(const ui_dt *d, struct tm *tm);
// Seconds since 1970 UTC through mktime, so under the TZ in force.
time_t ui_dt_to_epoch(const ui_dt *d);
// "Dec 10", or "not set" before 2020.
void ui_fmt_day(char *out, size_t size, const struct tm *tm);

#endif
