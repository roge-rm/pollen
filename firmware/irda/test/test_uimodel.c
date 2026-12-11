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
    ui_fmt_size(s, sizeof(s), 5ull * 1024 * 1024 * 1024);
    STR_EQ(s, "5120M");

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

void test_uimodel(void)
{
    test_list();
    test_timeout();
    test_format();
    test_nets();
    test_text();
}
