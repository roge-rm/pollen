// SPDX-License-Identifier: GPL-3.0-or-later
// Screen logic from firmware/s3/main/uimodel.c.
#include <stdio.h>
#include <string.h>
#include "check.h"
#include "uimodel.h"

#define STR_EQ(a, b) CHECK(strcmp((a), (b)) == 0)

static void test_list(void)
{
    ui_list l;
    ui_list_init(&l, 0, 7);
    ui_list_move(&l, 1);
    CHECK_EQ(l.sel, 0);
    CHECK_EQ(l.top, 0);

    // Fewer items than rows: no scrolling, stops at the ends.
    ui_list_init(&l, 3, 7);
    ui_list_move(&l, -1);
    CHECK_EQ(l.sel, 0);
    ui_list_move(&l, 5);
    CHECK_EQ(l.sel, 2);
    CHECK_EQ(l.top, 0);

    // More items than rows: scrolls to keep the highlight on screen.
    ui_list_init(&l, 20, 7);
    for (int i = 0; i < 6; i++) {
        ui_list_move(&l, 1);
    }
    CHECK_EQ(l.sel, 6);
    CHECK_EQ(l.top, 0);
    ui_list_move(&l, 1);
    CHECK_EQ(l.sel, 7);
    CHECK_EQ(l.top, 1);
    ui_list_move(&l, 100);
    CHECK_EQ(l.sel, 19);
    CHECK_EQ(l.top, 13);
    ui_list_move(&l, -6);
    CHECK_EQ(l.sel, 13);
    CHECK_EQ(l.top, 13);
    ui_list_move(&l, -1);
    CHECK_EQ(l.sel, 12);
    CHECK_EQ(l.top, 12);
    ui_list_move(&l, -100);
    CHECK_EQ(l.sel, 0);
    CHECK_EQ(l.top, 0);

    // The list shrinks under the highlight.
    ui_list_move(&l, 19);
    ui_list_set_count(&l, 9);
    CHECK_EQ(l.sel, 8);
    CHECK_EQ(l.top, 2);
    ui_list_set_count(&l, 4);
    CHECK_EQ(l.sel, 3);
    CHECK_EQ(l.top, 0);
    ui_list_set_count(&l, 0);
    CHECK_EQ(l.sel, 0);
    CHECK_EQ(l.top, 0);
}

static void test_saver_timing(void)
{
    CHECK_EQ(ui_saver_after_next(30), 60);
    CHECK_EQ(ui_saver_after_next(60), 120);
    CHECK_EQ(ui_saver_after_next(120), 300);
    CHECK_EQ(ui_saver_after_next(300), 30);
    CHECK_EQ(ui_saver_after_next(45), UI_SAVER_AFTER_DEFAULT);
    CHECK(ui_saver_after_valid(30) && ui_saver_after_valid(300));
    CHECK(!ui_saver_after_valid(0) && !ui_saver_after_valid(90));
    char b[16];
    ui_fmt_saver_after(b, sizeof(b), 30);
    CHECK(strcmp(b, "30 s") == 0);
    ui_fmt_saver_after(b, sizeof(b), 120);
    CHECK(strcmp(b, "2 min") == 0);

    // Saver after 1 min, screen off after 2.
    uint32_t t0 = 5000;
    CHECK_EQ(ui_screen_mode_at(t0, t0, true, 60, 2), UI_SCREEN_ON);
    CHECK_EQ(ui_screen_mode_at(t0 + 59999, t0, true, 60, 2), UI_SCREEN_ON);
    CHECK_EQ(ui_screen_mode_at(t0 + 60000, t0, true, 60, 2), UI_SCREEN_SAVER);
    CHECK_EQ(ui_screen_mode_at(t0 + 119999, t0, true, 60, 2), UI_SCREEN_SAVER);
    CHECK_EQ(ui_screen_mode_at(t0 + 120000, t0, true, 60, 2), UI_SCREEN_OFF);
    // Saver off: straight to off.
    CHECK_EQ(ui_screen_mode_at(t0 + 90000, t0, false, 60, 2), UI_SCREEN_ON);
    CHECK_EQ(ui_screen_mode_at(t0 + 120000, t0, false, 60, 2), UI_SCREEN_OFF);
    // Screen off as soon as or sooner than the saver: no saver.
    CHECK_EQ(ui_screen_mode_at(t0 + 60000, t0, true, 60, 1), UI_SCREEN_OFF);
    CHECK_EQ(ui_screen_mode_at(t0 + 59999, t0, true, 60, 1), UI_SCREEN_ON);
    CHECK_EQ(ui_screen_mode_at(t0 + 200000, t0, true, 300, 2), UI_SCREEN_OFF);
    CHECK_EQ(ui_screen_mode_at(t0 + 100000, t0, true, 300, 2), UI_SCREEN_ON);
    // Screen never off: the saver runs on.
    CHECK_EQ(ui_screen_mode_at(t0 + 30000, t0, true, 30, 0), UI_SCREEN_SAVER);
    CHECK_EQ(ui_screen_mode_at(t0 + 99000000, t0, true, 30, 0), UI_SCREEN_SAVER);
    CHECK_EQ(ui_screen_mode_at(t0 + 99000000, t0, false, 30, 0), UI_SCREEN_ON);
    // 64-bit times: past where 32-bit milliseconds wrap (49.7 days) the
    // saver keeps running and a dark screen stays dark.
    uint64_t wrap = (uint64_t)1 << 32;
    CHECK_EQ(ui_screen_mode_at(wrap + 1000, wrap - 256, true, 30, 1), UI_SCREEN_ON);
    CHECK_EQ(ui_screen_mode_at(wrap + 40000, wrap - 256, true, 30, 1), UI_SCREEN_SAVER);
    CHECK_EQ(ui_screen_mode_at(wrap + 61000, wrap - 256, true, 30, 1), UI_SCREEN_OFF);
    CHECK_EQ(ui_screen_mode_at(t0 + wrap + 5, t0, true, 30, 0), UI_SCREEN_SAVER);
    CHECK_EQ(ui_screen_mode_at(t0 + wrap + 5, t0, true, 30, 2), UI_SCREEN_OFF);
    CHECK_EQ(ui_screen_mode_at(t0 + 3 * wrap, t0, false, 30, 10), UI_SCREEN_OFF);
    // A last input after now (shouldn't happen) counts as just now.
    CHECK_EQ(ui_screen_mode_at(t0, t0 + 1000, true, 30, 1), UI_SCREEN_ON);

    // After a wake, input for 300 ms more goes too.
    CHECK(ui_wake_ignored(t0, t0));
    CHECK(ui_wake_ignored(t0 + UI_WAKE_IGNORE_MS - 1, t0));
    CHECK(!ui_wake_ignored(t0 + UI_WAKE_IGNORE_MS, t0));
    CHECK(!ui_wake_ignored(t0 - 1, t0));
    CHECK(ui_wake_ignored(wrap + 100, wrap - 100));

    // The first input with the saver up or the screen off only wakes it;
    // that input makes it the last, so the screen is on for the next.
    CHECK(!ui_input_swallowed(UI_SCREEN_ON));
    CHECK(ui_input_swallowed(UI_SCREEN_SAVER));
    CHECK(ui_input_swallowed(UI_SCREEN_OFF));
    uint32_t press = t0 + 70000;
    ui_screen_mode m = ui_screen_mode_at(press, t0, true, 60, 2);
    CHECK(ui_input_swallowed(m));
    CHECK_EQ(ui_screen_mode_at(press, press, true, 60, 2), UI_SCREEN_ON);
    CHECK_EQ(ui_screen_mode_at(press + 60000, press, true, 60, 2), UI_SCREEN_SAVER);
}

static void test_timeout(void)
{
    CHECK_EQ(ui_timeout_next(1), 2);
    CHECK_EQ(ui_timeout_next(2), 5);
    CHECK_EQ(ui_timeout_next(5), 10);
    CHECK_EQ(ui_timeout_next(10), 0);
    CHECK_EQ(ui_timeout_next(0), 1);
    CHECK_EQ(ui_timeout_next(7), UI_TIMEOUT_DEFAULT);
    CHECK(ui_timeout_valid(0) && ui_timeout_valid(10));
    CHECK(!ui_timeout_valid(3) && !ui_timeout_valid(255));

    CHECK(!ui_sleep_due(1000 + 119999, 1000, 2));
    CHECK(ui_sleep_due(1000 + 120000, 1000, 2));
    CHECK(!ui_sleep_due(5000000, 0, 0));
    // Across the millisecond counter wrapping.
    CHECK(!ui_sleep_due(1000, 0xFFFFFF00u, 1));
    CHECK(ui_sleep_due(60000, 0xFFFFFF00u, 1));

    CHECK_EQ(ui_contrast_value(0), 0x08);
    CHECK_EQ(ui_contrast_value(9), ui_contrast_value(UI_CONTRAST_DEFAULT));
    STR_EQ(ui_contrast_name(2), "high");
}

static void test_format(void)
{
    char s[32];
    ui_fmt_size(s, sizeof(s), 0);
    STR_EQ(s, "0B");
    ui_fmt_size(s, sizeof(s), 1023);
    STR_EQ(s, "1023B");
    ui_fmt_size(s, sizeof(s), 1024);
    STR_EQ(s, "1.0K");
    ui_fmt_size(s, sizeof(s), 1034);
    STR_EQ(s, "1.0K");
    ui_fmt_size(s, sizeof(s), 14565);
    STR_EQ(s, "14K");
    ui_fmt_size(s, sizeof(s), 10239);
    STR_EQ(s, "9.9K");
    ui_fmt_size(s, sizeof(s), 487745);
    STR_EQ(s, "476K");
    ui_fmt_size(s, sizeof(s), 1048575);
    STR_EQ(s, "1023K");
    ui_fmt_size(s, sizeof(s), 1048576);
    STR_EQ(s, "1.0M");
    ui_fmt_size(s, sizeof(s), 12u * 1024 * 1024 - 1);
    STR_EQ(s, "11M");
    ui_fmt_size(s, sizeof(s), 1024ull * 1024 * 1024 - 1);
    STR_EQ(s, "1023M");
    ui_fmt_size(s, sizeof(s), 1024ull * 1024 * 1024);
    STR_EQ(s, "1.0G");
    ui_fmt_size(s, sizeof(s), 5ull * 1024 * 1024 * 1024);
    STR_EQ(s, "5.0G");
    ui_fmt_size(s, sizeof(s), 10ull * 1024 * 1024 * 1024 - 1);
    STR_EQ(s, "9.9G");
    ui_fmt_size(s, sizeof(s), 2000ull * 1024 * 1024 * 1024);
    STR_EQ(s, "2000G");

    CHECK_EQ(ui_percent(0, 0), 0);
    CHECK_EQ(ui_percent(1, 3), 33);
    CHECK_EQ(ui_percent(487744, 487745), 99);
    CHECK_EQ(ui_percent(487745, 487745), 100);
    CHECK_EQ(ui_percent(9, 3), 100);
    CHECK_EQ(ui_percent(4000000000u, 4100000000u), 97);

    ui_fmt_bar(s, sizeof(s), 10, 5, 10);
    STR_EQ(s, "#####.....");
    ui_fmt_bar(s, sizeof(s), 10, 0, 0);
    STR_EQ(s, "..........");
    ui_fmt_bar(s, sizeof(s), 4, 20, 10);
    STR_EQ(s, "####");
    ui_fmt_bar(s, 4, 10, 1, 1);
    STR_EQ(s, "###");

    struct tm tm = {.tm_year = 80, .tm_mon = 0, .tm_mday = 1, .tm_hour = 3, .tm_min = 4};
    ui_fmt_clock(s, sizeof(s), &tm);
    STR_EQ(s, "--:--");
    ui_fmt_date(s, sizeof(s), &tm);
    STR_EQ(s, "");
    tm.tm_year = 126;
    tm.tm_mon = 11;
    tm.tm_mday = 10;
    ui_fmt_clock(s, sizeof(s), &tm);
    STR_EQ(s, "03:04");
    ui_fmt_date(s, sizeof(s), &tm);
    STR_EQ(s, "Dec 10 03:04");

    ui_fmt_row(s, sizeof(s), 21, "Wi-Fi", "off");
    STR_EQ(s, "Wi-Fi             off");
    CHECK_EQ(strlen(s), 21);
    ui_fmt_row(s, sizeof(s), 21, "Wi-Fi", "a very long network name");
    STR_EQ(s, "Wi-Fi a very long net");
    ui_fmt_row(s, sizeof(s), 21, "", "192.168.1.40");
    STR_EQ(s, "         192.168.1.40");
    ui_fmt_row(s, sizeof(s), 21, "A label longer than the row", "x");
    STR_EQ(s, "A label longer than t");
    ui_fmt_row(s, 8, 21, "Call", "none");
    STR_EQ(s, "Call no");
}

static wifi_net net(const char *ssid, int rssi, bool secured)
{
    wifi_net n;
    memset(&n, 0, sizeof(n));
    snprintf(n.ssid, sizeof(n.ssid), "%s", ssid);
    n.rssi = (int8_t)rssi;
    n.secured = secured;
    return n;
}

static void test_nets(void)
{
    wifi_net n[6] = {
        net("cafe", -80, false), net("home", -70, true), net("", -40, true),
        net("home", -50, true), net("cafe", -85, true), net("attic", -60, true),
    };
    int c = ui_nets_tidy(n, 6);
    CHECK_EQ(c, 3);
    STR_EQ(n[0].ssid, "home");
    CHECK_EQ(n[0].rssi, -50);
    STR_EQ(n[1].ssid, "attic");
    STR_EQ(n[2].ssid, "cafe");
    CHECK_EQ(n[2].rssi, -80);
    CHECK(!n[2].secured);
    CHECK_EQ(ui_nets_tidy(n, 0), 0);

    CHECK_EQ(ui_signal_bars(-40), 4);
    CHECK_EQ(ui_signal_bars(-55), 4);
    CHECK_EQ(ui_signal_bars(-56), 3);
    CHECK_EQ(ui_signal_bars(-75), 2);
    CHECK_EQ(ui_signal_bars(-85), 1);
    CHECK_EQ(ui_signal_bars(-90), 0);
    char b[8];
    ui_fmt_bars(b, sizeof(b), -60);
    STR_EQ(b, "###.");
    ui_fmt_bars(b, sizeof(b), -95);
    STR_EQ(b, "....");

    CHECK(!ui_pass_valid(""));
    CHECK(!ui_pass_valid("1234567"));
    CHECK(ui_pass_valid("12345678"));
    CHECK(ui_pass_valid("with spaces ok"));
    char p[66];
    memset(p, 'x', 63);
    p[63] = 0;
    CHECK(ui_pass_valid(p));
    memset(p, 'a', 64);
    p[64] = 0;
    CHECK(ui_pass_valid(p));
    p[10] = 'g';
    CHECK(!ui_pass_valid(p));
    memset(p, 'a', 65);
    p[65] = 0;
    CHECK(!ui_pass_valid(p));
    CHECK(!ui_ssid_valid(""));
    CHECK(ui_ssid_valid("a"));
    memset(p, 'a', 33);
    p[33] = 0;
    CHECK(!ui_ssid_valid(p));
    p[32] = 0;
    CHECK(ui_ssid_valid(p));
}

static void test_text(void)
{
    ui_text t;
    ui_text_init(&t, 5);
    CHECK_EQ(t.len, 0);
    CHECK_EQ(ui_text_char(&t), 'a');
    STR_EQ(ui_charset_name(t.set), "abc");
    CHECK(!ui_text_delete(&t));

    // Turning wraps both ways; space is last in lower case.
    ui_text_turn(&t, -1);
    CHECK_EQ(ui_text_char(&t), ' ');
    ui_text_turn(&t, 1);
    CHECK_EQ(ui_text_char(&t), 'a');
    ui_text_turn(&t, 2);
    CHECK(ui_text_add(&t));
    ui_text_turn(&t, 27 * 3);
    CHECK_EQ(ui_text_char(&t), 'c');

    ui_text_next_set(&t);
    STR_EQ(ui_charset_name(t.set), "ABC");
    CHECK(ui_text_add(&t));
    ui_text_next_set(&t);
    STR_EQ(ui_charset_name(t.set), "123");
    ui_text_turn(&t, -1);
    CHECK_EQ(ui_text_char(&t), '9');
    CHECK(ui_text_add(&t));
    ui_text_next_set(&t);
    STR_EQ(ui_charset_name(t.set), "#+=");
    CHECK_EQ(ui_text_char(&t), ' ');
    ui_text_turn(&t, -1);
    CHECK_EQ(ui_text_char(&t), '~');
    CHECK(ui_text_add(&t));
    ui_text_next_set(&t);
    STR_EQ(ui_charset_name(t.set), "abc");
    CHECK(ui_text_add(&t));
    STR_EQ(t.text, "cA9~a");
    CHECK_EQ(t.len, 5);
    // Full at max.
    CHECK(!ui_text_add(&t));
    STR_EQ(t.text, "cA9~a");

    CHECK(ui_text_delete(&t));
    STR_EQ(t.text, "cA9~");
    CHECK_EQ(t.len, 4);

    // Every printable ASCII character can be typed.
    int seen[128] = {0};
    for (int s = 0; s < UI_SETS; s++) {
        ui_text u;
        ui_text_init(&u, 1);
        for (int k = 0; k < s; k++) {
            ui_text_next_set(&u);
        }
        for (int i = 0; i < 100; i++) {
            seen[(int)ui_text_char(&u)] = 1;
            ui_text_turn(&u, 1);
        }
    }
    int all = 1;
    for (int c = 32; c < 127; c++) {
        all &= seen[c];
    }
    CHECK(all);

    // The view keeps the end and marks a cut.
    char v[32];
    ui_text_view(&t, v, sizeof(v), 21);
    STR_EQ(v, "cA9~");
    ui_text l;
    ui_text_init(&l, UI_TEXT_MAX);
    for (int i = 0; i < 25; i++) {
        ui_text_turn(&l, 1);
        ui_text_add(&l);
    }
    STR_EQ(l.text, "bcdefghijklmnopqrstuvwxyz");
    ui_text_view(&l, v, sizeof(v), 21);
    STR_EQ(v, "<ghijklmnopqrstuvwxyz");
    CHECK_EQ(strlen(v), 21);
    ui_text_view(&l, v, 8, 21);
    STR_EQ(v, "<uvwxyz");

    // The strip: the cursor's character in brackets in the middle.
    ui_text_init(&l, 8);
    ui_text_strip(&l, v, sizeof(v), 21);
    STR_EQ(v, "stuvwxyz [a]bcdefghij");
    ui_text_next_set(&l);
    ui_text_next_set(&l);
    ui_text_strip(&l, v, sizeof(v), 21);
    STR_EQ(v, "     6789[0]1234     ");

    // Clearing wipes the buffer.
    ui_text_clear(&t);
    CHECK_EQ(t.len, 0);
    int zero = 1;
    for (size_t i = 0; i < sizeof(t.text); i++) {
        zero &= t.text[i] == 0;
    }
    CHECK(zero);
}

static void test_hist(void)
{
    ui_hist h;
    ui_hist_reset(&h);
    CHECK_EQ(ui_hist_max(&h), 0);
    CHECK_EQ(ui_hist_get(&h, 0), 0);
    // The first tick only takes the count.
    ui_hist_tick(&h, 1000);
    CHECK_EQ(h.count, 0);
    ui_hist_tick(&h, 1500);
    ui_hist_tick(&h, 1500);
    ui_hist_tick(&h, 4000);
    CHECK_EQ(h.count, 3);
    CHECK_EQ(ui_hist_get(&h, 0), 2500);
    CHECK_EQ(ui_hist_get(&h, 1), 0);
    CHECK_EQ(ui_hist_get(&h, 2), 500);
    CHECK_EQ(ui_hist_get(&h, 3), 0);
    CHECK_EQ(ui_hist_get(&h, -1), 0);
    CHECK_EQ(ui_hist_max(&h), 2500);
    // A lower count is a new call from 0.
    ui_hist_tick(&h, 300);
    CHECK_EQ(ui_hist_get(&h, 0), 300);
    // Wraps after UI_HIST_LEN, oldest dropped.
    ui_hist_reset(&h);
    ui_hist_tick(&h, 0);
    uint32_t total = 0;
    for (int i = 1; i <= UI_HIST_LEN + 5; i++) {
        total += (uint32_t)i;
        ui_hist_tick(&h, total);
    }
    CHECK_EQ(h.count, UI_HIST_LEN);
    CHECK_EQ(ui_hist_get(&h, 0), UI_HIST_LEN + 5);
    CHECK_EQ(ui_hist_get(&h, UI_HIST_LEN - 1), 6);
    CHECK_EQ(ui_hist_get(&h, UI_HIST_LEN), 0);
    CHECK_EQ(ui_hist_max(&h), UI_HIST_LEN + 5);
    // The counter wrapping at 4 GB reads as a new count, not a huge second.
    ui_hist_reset(&h);
    ui_hist_tick(&h, 0xfffffff0u);
    ui_hist_tick(&h, 0xfffffff8u);
    CHECK_EQ(ui_hist_get(&h, 0), 8);
    ui_hist_tick(&h, 5);
    CHECK_EQ(ui_hist_get(&h, 0), 5);
}

static void test_rate(void)
{
    ui_rate r;
    char s[16];
    ui_rate_reset(&r);
    CHECK_EQ(ui_rate_bps(&r), 0);
    ui_rate_add(&r, 1000, 0);
    CHECK_EQ(ui_rate_bps(&r), 0);
    // Under half a second apart: not yet.
    ui_rate_add(&r, 1400, 4000);
    CHECK_EQ(ui_rate_bps(&r), 0);
    ui_rate_add(&r, 2000, 10240);
    CHECK_EQ(ui_rate_bps(&r), 10240);
    // Only the last UI_RATE_LEN samples count.
    for (int i = 3; i <= 10; i++) {
        ui_rate_add(&r, 1000u * (uint32_t)i, 10240u + 2048u * (uint32_t)(i - 2));
    }
    CHECK_EQ(ui_rate_bps(&r), 2048);
    // The millisecond clock wrapping.
    ui_rate_reset(&r);
    ui_rate_add(&r, 0xfffffc18u, 0);
    ui_rate_add(&r, 1000, 3000);
    CHECK_EQ(ui_rate_bps(&r), 1500);
    // Fewer bytes: a new transfer.
    ui_rate_add(&r, 2000, 100);
    CHECK_EQ(r.count, 1);
    CHECK_EQ(ui_rate_bps(&r), 0);

    CHECK_EQ(ui_eta(0, 1000, 0), -1);
    CHECK_EQ(ui_eta(0, 0, 100), -1);
    CHECK_EQ(ui_eta(1000, 1000, 100), 0);
    CHECK_EQ(ui_eta(2000, 1000, 100), 0);
    CHECK_EQ(ui_eta(0, 1000, 100), 10);
    CHECK_EQ(ui_eta(1, 1000, 100), 10);
    CHECK_EQ(ui_eta(0, 1001, 100), 11);
    CHECK_EQ(ui_eta(0, 0xffffffffu, 1), 359999);

    ui_fmt_rate(s, sizeof(s), 0);
    STR_EQ(s, "0.0 KB/s");
    ui_fmt_rate(s, sizeof(s), 1536);
    STR_EQ(s, "1.5 KB/s");
    ui_fmt_rate(s, sizeof(s), 10239);
    STR_EQ(s, "9.9 KB/s");
    ui_fmt_rate(s, sizeof(s), 10240);
    STR_EQ(s, "10 KB/s");
    ui_fmt_rate(s, sizeof(s), 11 * 1024 + 1000);
    STR_EQ(s, "11 KB/s");

    ui_fmt_secs(s, sizeof(s), -1);
    STR_EQ(s, "-:--");
    ui_fmt_secs(s, sizeof(s), 7);
    STR_EQ(s, "0:07");
    ui_fmt_secs(s, sizeof(s), 725);
    STR_EQ(s, "12:05");
    ui_fmt_secs(s, sizeof(s), 3723);
    STR_EQ(s, "1:02:03");
}

static void test_slide(void)
{
    // Fits: never moves.
    CHECK_EQ(ui_slide(50, 50, 5000), 0);
    CHECK_EQ(ui_slide(10, 50, 5000), 0);
    // 60 px too wide: still, then 30 px a second, then rests at the end.
    CHECK_EQ(ui_slide(110, 50, 0), 0);
    CHECK_EQ(ui_slide(110, 50, UI_SLIDE_WAIT_MS - 1), 0);
    CHECK_EQ(ui_slide(110, 50, UI_SLIDE_WAIT_MS + 1000), 30);
    CHECK_EQ(ui_slide(110, 50, UI_SLIDE_WAIT_MS + 1999), 59);
    CHECK_EQ(ui_slide(110, 50, UI_SLIDE_WAIT_MS + 2000), 60);
    CHECK_EQ(ui_slide(110, 50, UI_SLIDE_WAIT_MS + 2000 + UI_SLIDE_END_MS - 1), 60);
    // Then back to the start for good.
    uint32_t cycle = UI_SLIDE_WAIT_MS + 2000 + UI_SLIDE_END_MS;
    CHECK_EQ(ui_slide_ms(110, 50), cycle);
    CHECK_EQ(ui_slide_ms(50, 50), 0);
    CHECK_EQ(ui_slide(110, 50, cycle), 0);
    CHECK_EQ(ui_slide(110, 50, cycle + UI_SLIDE_WAIT_MS + 1000), 0);
    // Never past the end.
    for (uint32_t t = 0; t < 3 * cycle; t += 37) {
        int o = ui_slide(110, 50, t);
        CHECK(o >= 0 && o <= 60);
    }
}

static void test_notes(void)
{
    char a[24], b[24];
    CHECK_EQ(ui_note_kind_of("Got memo.txt"), UI_NOTE_OK);
    CHECK_EQ(ui_note_kind_of("Sent Vexed.prc"), UI_NOTE_OK);
    CHECK_EQ(ui_note_kind_of("Wi-Fi connected"), UI_NOTE_OK);
    CHECK_EQ(ui_note_kind_of("Beam failed: no device"), UI_NOTE_FAIL);
    CHECK_EQ(ui_note_kind_of("Format: IR busy"), UI_NOTE_FAIL);
    CHECK_EQ(ui_note_kind_of("Refused x.prc"), UI_NOTE_FAIL);
    CHECK_EQ(ui_note_kind_of("Call ended"), UI_NOTE_INFO);

    CHECK_EQ(ui_wrap2("", 10, a, b, sizeof(a)), 0);
    STR_EQ(a, "");
    CHECK_EQ(ui_wrap2("Sent x", 10, a, b, sizeof(a)), 1);
    STR_EQ(a, "Sent x");
    STR_EQ(b, "");
    // Breaks at the last space that fits.
    CHECK_EQ(ui_wrap2("Beam failed: no device", 14, a, b, sizeof(a)), 2);
    STR_EQ(a, "Beam failed:");
    STR_EQ(b, "no device");
    // Exactly cols: one line.
    CHECK_EQ(ui_wrap2("0123456789", 10, a, b, sizeof(a)), 1);
    // A space right after cols still breaks there.
    CHECK_EQ(ui_wrap2("0123456789 ab", 10, a, b, sizeof(a)), 2);
    STR_EQ(a, "0123456789");
    STR_EQ(b, "ab");
    // No space: a hard cut, the rest cut to cols too.
    CHECK_EQ(ui_wrap2("abcdefghijklmnopqrstuvwxyz", 10, a, b, sizeof(a)), 2);
    STR_EQ(a, "abcdefghij");
    STR_EQ(b, "klmnopqrst");
    // cols bigger than the buffer is held to it.
    CHECK_EQ(ui_wrap2("abcdefghijklmnopqrstuvwxyz0123456789", 99, a, b, 8), 2);
    STR_EQ(a, "abcdefg");
    STR_EQ(b, "hijklmn");
}

static void test_dt(void)
{
    CHECK(ui_leap_year(2024));
    CHECK(!ui_leap_year(2026));
    CHECK(!ui_leap_year(2100));
    CHECK(ui_leap_year(2000));
    CHECK_EQ(ui_days_in_month(2026, 2), 28);
    CHECK_EQ(ui_days_in_month(2028, 2), 29);
    CHECK_EQ(ui_days_in_month(2026, 4), 30);
    CHECK_EQ(ui_days_in_month(2026, 12), 31);
    CHECK_EQ(ui_days_in_month(2026, 0), 0);
    CHECK_EQ(ui_days_in_month(2026, 13), 0);

    // Never set: 2026-01-01 00:00, the cursor on the year.
    ui_dt d;
    struct tm tm = {0};
    tm.tm_year = 70;
    ui_dt_init(&d, &tm);
    CHECK_EQ(d.year, 2026);
    CHECK_EQ(d.month, 1);
    CHECK_EQ(d.day, 1);
    CHECK_EQ(d.hour, 0);
    CHECK_EQ(d.minute, 0);
    CHECK_EQ(d.field, UI_DT_YEAR);

    // From the clock.
    tm = (struct tm){0};
    tm.tm_year = 126;
    tm.tm_mon = 11;
    tm.tm_mday = 10;
    tm.tm_hour = 20;
    tm.tm_min = 15;
    ui_dt_init(&d, &tm);
    CHECK_EQ(d.year, 2026);
    CHECK_EQ(d.month, 12);
    CHECK_EQ(d.day, 10);
    CHECK_EQ(d.hour, 20);
    CHECK_EQ(d.minute, 15);

    // The year stops at its ends.
    ui_dt_turn(&d, -100);
    CHECK_EQ(d.year, UI_DT_YEAR_MIN);
    ui_dt_turn(&d, 1000);
    CHECK_EQ(d.year, UI_DT_YEAR_MAX);
    d.year = 2028;

    // Month wraps both ways.
    ui_dt_next(&d);
    CHECK_EQ(d.field, UI_DT_MONTH);
    ui_dt_turn(&d, 1);
    CHECK_EQ(d.month, 1);
    ui_dt_turn(&d, -1);
    CHECK_EQ(d.month, 12);
    ui_dt_turn(&d, -25);
    CHECK_EQ(d.month, 11);

    // Day wraps at the month's end.
    ui_dt_next(&d);
    CHECK_EQ(d.field, UI_DT_DAY);
    d.day = 30;
    ui_dt_turn(&d, 1);
    CHECK_EQ(d.day, 1);
    ui_dt_turn(&d, -1);
    CHECK_EQ(d.day, 30);

    // Jan 31 to February is held to the 29th in a leap year, 28 otherwise.
    d.month = 1;
    d.day = 31;
    d.field = UI_DT_MONTH;
    ui_dt_turn(&d, 1);
    CHECK_EQ(d.month, 2);
    CHECK_EQ(d.day, 29);
    d.field = UI_DT_YEAR;
    ui_dt_turn(&d, 1);
    CHECK_EQ(d.year, 2029);
    CHECK_EQ(d.day, 28);
    d.field = UI_DT_DAY;
    ui_dt_turn(&d, 1);
    CHECK_EQ(d.day, 1);
    ui_dt_turn(&d, -2);
    CHECK_EQ(d.day, 27);

    // Hour and minute wrap, with no carry.
    d.field = UI_DT_HOUR;
    d.hour = 23;
    ui_dt_turn(&d, 1);
    CHECK_EQ(d.hour, 0);
    CHECK_EQ(d.day, 27);
    ui_dt_turn(&d, -1);
    CHECK_EQ(d.hour, 23);
    ui_dt_next(&d);
    CHECK_EQ(d.field, UI_DT_MINUTE);
    d.minute = 58;
    ui_dt_turn(&d, 3);
    CHECK_EQ(d.minute, 1);
    CHECK_EQ(d.hour, 23);
    ui_dt_turn(&d, -122);
    CHECK_EQ(d.minute, 59);
    // After the minute, back to the year.
    ui_dt_next(&d);
    CHECK_EQ(d.field, UI_DT_YEAR);

    // To a struct tm for mktime.
    d = (ui_dt){2027, 3, 14, 2, 30, UI_DT_DAY};
    ui_dt_to_tm(&d, &tm);
    CHECK_EQ(tm.tm_year, 127);
    CHECK_EQ(tm.tm_mon, 2);
    CHECK_EQ(tm.tm_mday, 14);
    CHECK_EQ(tm.tm_hour, 2);
    CHECK_EQ(tm.tm_min, 30);
    CHECK_EQ(tm.tm_sec, 0);
    CHECK_EQ(tm.tm_isdst, -1);

    char s[16];
    ui_fmt_day(s, sizeof(s), &tm);
    STR_EQ(s, "Mar 14");
    tm.tm_year = 70;
    ui_fmt_day(s, sizeof(s), &tm);
    STR_EQ(s, "not set");
}

void test_uimodel(void)
{
    test_list();
    test_timeout();
    test_saver_timing();
    test_format();
    test_nets();
    test_text();
    test_hist();
    test_rate();
    test_slide();
    test_notes();
    test_dt();
}
