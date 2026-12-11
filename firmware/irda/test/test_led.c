// SPDX-License-Identifier: GPL-3.0-or-later
// The status LED's colours (firmware/s3/main/led_model.c).
#include <string.h>
#include "check.h"
#include "led_model.h"

static led_in base(void)
{
    led_in in;
    memset(&in, 0, sizeof(in));
    in.setting = LED_DIM;
    in.hour = 12;
    in.clock_set = true;
    return in;
}

static bool dark(led_rgb c)
{
    return !c.r && !c.g && !c.b;
}

static unsigned maxch(led_rgb c)
{
    unsigned m = c.r > c.g ? c.r : c.g;
    return m > c.b ? m : c.b;
}

void test_led(void)
{
    led_model m;
    led_in in;
    led_rgb c;
    uint32_t t = 1000;

    // Idle is off.
    led_model_init(&m);
    in = base();
    CHECK(dark(led_model_step(&m, &in, t)));

    // Beam: blue pulse, never above the setting's top, rises and falls.
    in.beaming = true;
    unsigned lo = 255, hi = 0;
    for (uint32_t i = 0; i < 2000; i += 20) {
        c = led_model_step(&m, &in, t + i);
        CHECK(c.r == 0 && c.g == 0 && c.b >= 1 && c.b <= LED_MAX_DIM);
        if (c.b < lo) lo = c.b;
        if (c.b > hi) hi = c.b;
    }
    CHECK(lo < hi);
    CHECK_EQ(hi, LED_MAX_DIM);
    // Normal is brighter but still low.
    in.setting = LED_NORMAL;
    hi = 0;
    for (uint32_t i = 0; i < 2000; i += 20) {
        c = led_model_step(&m, &in, t + i);
        if (c.b > hi) hi = c.b;
    }
    CHECK_EQ(hi, LED_MAX_NORMAL);
    in.setting = LED_DIM;

    // Beam ends well: one green flash of 300 ms, then off.
    t += 5000;
    in.beaming = false;
    in.beam_ok = true;
    c = led_model_step(&m, &in, t);
    CHECK(c.g == LED_MAX_DIM && !c.r && !c.b);
    c = led_model_step(&m, &in, t + 280);
    CHECK(c.g == LED_MAX_DIM);
    CHECK(dark(led_model_step(&m, &in, t + 300)));

    // Failed: red.
    t += 1000;
    in.beaming = true;
    led_model_step(&m, &in, t);
    in.beaming = false;
    in.beam_ok = false;
    c = led_model_step(&m, &in, t + 20);
    CHECK(c.r == LED_MAX_DIM && !c.g && !c.b);
    CHECK(dark(led_model_step(&m, &in, t + 400)));

    // A receive that saves its file: blue, then green flash, then blinks
    // until input.
    t += 5000;
    in.receiving = true;
    c = led_model_step(&m, &in, t);
    CHECK(c.b > 0);
    in.receiving = false;
    in.recv_seq = 1;
    c = led_model_step(&m, &in, t + 100);
    CHECK(c.g == LED_MAX_DIM);
    // Screen off: blink short every 3 s.
    uint32_t base_t = (t + 1000) / 3000 * 3000 + 3000;
    CHECK(dark(led_model_step(&m, &in, base_t - 100)));
    c = led_model_step(&m, &in, base_t + 50);
    CHECK(c.g > 0 && !c.r && !c.b && c.g <= LED_MAX_DIM);
    CHECK(dark(led_model_step(&m, &in, base_t + 400)));
    c = led_model_step(&m, &in, base_t + 3050);
    CHECK(c.g > 0);
    // Screen on: off.
    in.screen_on = true;
    CHECK(dark(led_model_step(&m, &in, base_t + 6050)));
    // Input clears it for good.
    in.input_seq++;
    in.screen_on = false;
    CHECK(dark(led_model_step(&m, &in, base_t + 9050)));
    CHECK(dark(led_model_step(&m, &in, base_t + 12050)));

    // A Put that ends and saves a moment later still flashes green.
    t = base_t + 20000;
    in.receiving = true;
    led_model_step(&m, &in, t);
    in.receiving = false;
    CHECK(dark(led_model_step(&m, &in, t + 100)));
    in.recv_seq++;
    c = led_model_step(&m, &in, t + 200);
    CHECK(c.g == LED_MAX_DIM);
    in.input_seq++;
    led_model_step(&m, &in, t + 300);

    // A Put that never saves: red flash after a second.
    t += 10000;
    in.receiving = true;
    led_model_step(&m, &in, t);
    in.receiving = false;
    CHECK(dark(led_model_step(&m, &in, t + 500)));
    CHECK(dark(led_model_step(&m, &in, t + 1400)));
    c = led_model_step(&m, &in, t + 1500);
    CHECK(c.r == LED_MAX_DIM && !c.g);
    CHECK(dark(led_model_step(&m, &in, t + 1900)));

    // Call: steady dim amber, flicker on bytes at most about 4 a second,
    // shown with the screen on.
    t += 10000;
    in.call_active = true;
    in.screen_on = true;
    in.call_bytes = 100;
    led_model_step(&m, &in, t);
    c = led_model_step(&m, &in, t + 20);
    CHECK(c.r > 0 && c.g > 0 && c.g < c.r && !c.b);
    unsigned steady = c.r;
    in.call_bytes += 10;
    c = led_model_step(&m, &in, t + 40);
    CHECK(c.r > steady);
    CHECK_EQ(maxch(c), LED_MAX_DIM);
    c = led_model_step(&m, &in, t + 120);
    CHECK_EQ(c.r, steady);
    int flickers = 0;
    bool was = false;
    for (uint32_t i = 0; i < 1000; i += 10) {
        in.call_bytes++;
        c = led_model_step(&m, &in, t + 1000 + i);
        bool hi_now = c.r > steady;
        if (hi_now && !was) flickers++;
        was = hi_now;
    }
    CHECK(flickers >= 1 && flickers <= 4);
    // A flash beats the call; the call beats a beam.
    in.beaming = true;
    c = led_model_step(&m, &in, t + 3000);
    CHECK(c.r > 0 && c.b == 0);
    in.beaming = false;
    in.beam_ok = true;
    c = led_model_step(&m, &in, t + 3020);
    CHECK(c.g == LED_MAX_DIM && !c.r);
    in.call_active = false;
    in.screen_on = false;
    CHECK(dark(led_model_step(&m, &in, t + 4000)));

    // Wi-Fi saved and down: nothing until 30 s, then a short red blink
    // every 5 s. Not while setting up, not with none saved, not when up.
    led_model_init(&m);
    in = base();
    in.wifi_saved = true;
    t = 100000;
    CHECK(dark(led_model_step(&m, &in, t)));
    CHECK(dark(led_model_step(&m, &in, t + 29000)));
    int blinks = 0;
    for (uint32_t i = 30000; i < 40000; i += 20) {
        c = led_model_step(&m, &in, t + i);
        if (!dark(c)) {
            CHECK(c.r > 0 && !c.g && !c.b);
            blinks++;
        }
    }
    CHECK(blinks >= 2 * 7 && blinks <= 2 * 8);
    // The blink at 5 s after the 30 s mark is short.
    CHECK(dark(led_model_step(&m, &in, t + 30000 + 200)));
    // Setup screens reset the count.
    in.wifi_setup = true;
    CHECK(dark(led_model_step(&m, &in, t + 40000)));
    in.wifi_setup = false;
    CHECK(dark(led_model_step(&m, &in, t + 40020)));
    CHECK(dark(led_model_step(&m, &in, t + 69000)));
    // Up again: off.
    in.wifi_up = true;
    CHECK(dark(led_model_step(&m, &in, t + 75000)));
    in.wifi_up = false;
    in.wifi_saved = false;
    CHECK(dark(led_model_step(&m, &in, t + 76000)));
    CHECK(dark(led_model_step(&m, &in, t + 140000)));
    // Down for 49.7 days, so the 32-bit milliseconds come round to just
    // after it went down: still blinking, no new 30 s wait.
    led_model_init(&m);
    in = base();
    in.wifi_saved = true;
    uint32_t w0 = 0xFFFF0000u;
    led_model_step(&m, &in, w0);
    led_model_step(&m, &in, w0 + 31000);
    blinks = 0;
    for (uint32_t i = 0; i < 20000; i += 20) {
        if (!dark(led_model_step(&m, &in, w0 + 1000 + i))) {
            blinks++;
        }
    }
    CHECK(blinks >= 2 * 3);
    led_model_init(&m);
    in = base();
    t = 100000;

    // Screen on: off.
    in.wifi_saved = true;
    led_model_step(&m, &in, t + 150000);
    in.screen_on = true;
    for (uint32_t i = 30000; i < 40000; i += 20) {
        CHECK(dark(led_model_step(&m, &in, t + 150000 + i)));
    }

    // Quiet hours and the Off setting, with the clock set; before the clock
    // is set the hour means nothing.
    led_model_init(&m);
    in = base();
    in.beaming = true;
    for (int h = 0; h < 24; h++) {
        in.hour = h;
        bool quiet = h >= 23 || h < 7;
        c = led_model_step(&m, &in, 500);
        CHECK(quiet ? dark(c) : !dark(c));
    }
    in.hour = 2;
    in.clock_set = false;
    CHECK(!dark(led_model_step(&m, &in, 500)));
    in.clock_set = true;
    in.hour = 12;
    in.setting = LED_OFF;
    CHECK(dark(led_model_step(&m, &in, 500)));
    in.setting = LED_DIM;
    CHECK(!dark(led_model_step(&m, &in, 500)));

    // Screensaver: a dim glow, never black, at most half the setting's top,
    // drifting amber, green, blue over a minute.
    led_model_init(&m);
    in = base();
    in.screen_on = true;
    in.saver_on = true;
    t = 200000;
    bool amber = false, green = false, blue = false;
    for (uint32_t i = 0; i < LED_GLOW_MS; i += 100) {
        c = led_model_step(&m, &in, t + i);
        CHECK(!dark(c));
        CHECK(maxch(c) <= LED_MAX_DIM / 2);
        if (c.r > c.g && c.r > c.b) amber = true;
        if (c.g > c.r && c.g > c.b) green = true;
        if (c.b > c.r && c.b > c.g) blue = true;
    }
    CHECK(amber && green && blue);
    in.setting = LED_NORMAL;
    for (uint32_t i = 0; i < LED_GLOW_MS; i += 500) {
        c = led_model_step(&m, &in, t + i);
        CHECK(!dark(c) && maxch(c) <= LED_MAX_NORMAL / 2);
    }
    // Slow: never jumps more than a step between 100 ms samples.
    unsigned prev_r = 0;
    for (uint32_t i = 0; i < LED_GLOW_MS; i += 100) {
        c = led_model_step(&m, &in, t + i);
        if (i) CHECK((unsigned)c.r + 1 >= prev_r && c.r <= prev_r + 1);
        prev_r = c.r;
    }
    // A landing pulses up to the top and back.
    t += LED_GLOW_MS;
    in.saver_landings++;
    unsigned top = 0;
    for (uint32_t i = 0; i < LED_LAND_MS; i += 20) {
        c = led_model_step(&m, &in, t + i);
        if (maxch(c) > top) top = maxch(c);
        CHECK(maxch(c) <= LED_MAX_NORMAL);
    }
    CHECK(top >= LED_MAX_NORMAL - 1);
    c = led_model_step(&m, &in, t + LED_LAND_MS + 100);
    CHECK(maxch(c) <= LED_MAX_NORMAL / 2);
    in.setting = LED_DIM;
    // Real events beat the glow: a flash, a call, a beam, an unread file.
    in.beaming = true;
    c = led_model_step(&m, &in, t + 5000);
    CHECK(c.b > 0 && !c.r && !c.g);
    in.beaming = false;
    in.beam_ok = true;
    c = led_model_step(&m, &in, t + 5020);
    CHECK(c.g == LED_MAX_DIM && !c.r && !c.b);
    in.call_active = true;
    c = led_model_step(&m, &in, t + 6000);
    CHECK(c.r > 0 && c.g < c.r && !c.b);
    in.call_active = false;
    in.recv_seq++;
    c = led_model_step(&m, &in, t + 10000);     // in the 200 ms blink
    CHECK(c.g == LED_MAX_DIM / 2 && !c.r && !c.b);
    c = led_model_step(&m, &in, t + 10500);     // between blinks: the glow
    CHECK(!dark(c) && maxch(c) <= LED_MAX_DIM / 2);
    // Off setting and quiet hours: dark.
    in.setting = LED_OFF;
    CHECK(dark(led_model_step(&m, &in, t + 11000)));
    in.setting = LED_DIM;
    in.hour = 23;
    CHECK(dark(led_model_step(&m, &in, t + 11020)));
    in.hour = 6;
    CHECK(dark(led_model_step(&m, &in, t + 11040)));
    in.hour = 12;
    // A landing while the saver is off doesn't pulse later.
    in.input_seq++;
    in.saver_on = false;
    in.saver_landings++;
    CHECK(dark(led_model_step(&m, &in, t + 12000)));
    in.saver_on = true;
    c = led_model_step(&m, &in, t + 12020);
    CHECK(maxch(c) <= LED_MAX_DIM / 2);
    // The screen blanks: back to the screen-off rules, dark when idle.
    in.screen_on = false;
    in.saver_on = false;
    CHECK(dark(led_model_step(&m, &in, t + 13000)));

    CHECK(strcmp(led_setting_name(LED_DIM), "dim") == 0);
    CHECK(strcmp(led_setting_name(9), "dim") == 0);
}
