// SPDX-License-Identifier: GPL-3.0-or-later
// See led_model.h.
#include "led_model.h"
#include <string.h>

#define FLASH_MS 300
#define PULSE_MS 2000
#define RECV_WAIT_MS 1000
#define FLICKER_MS 60
#define FLICKER_GAP_MS 250
#define RECV_BLINK_PERIOD 3000
#define RECV_BLINK_ON 200
#define WIFI_BLINK_PERIOD 5000
#define WIFI_BLINK_ON 150

void led_model_init(led_model *m)
{
    memset(m, 0, sizeof(*m));
}

const char *led_setting_name(uint8_t setting)
{
    static const char *n[LED_LEVELS] = {"off", "dim", "normal"};
    return n[setting < LED_LEVELS ? setting : LED_DEFAULT];
}

static uint8_t scale(unsigned v, unsigned max)
{
    return (uint8_t)((v * max + 127) / 255);
}

static led_rgb rgb(unsigned r, unsigned g, unsigned b, unsigned max)
{
    led_rgb c = {scale(r, max), scale(g, max), scale(b, max)};
    return c;
}

// Soft amber, green and blue, the glow's stops; pollen yellow for a landing.
static const uint8_t glow_stops[3][3] = {{255, 110, 10}, {70, 200, 40}, {30, 90, 255}};
static const uint8_t land_rgb[3] = {255, 190, 40};

// a to b by f of 256.
static void mix(uint8_t out[3], const uint8_t a[3], const uint8_t b[3], unsigned f)
{
    for (int i = 0; i < 3; i++) {
        out[i] = (uint8_t)((a[i] * (256 - f) + b[i] * f) / 256);
    }
}

// The glow at now, with a landing's pulse over it. Never black.
static led_rgb glow(const led_model *m, uint32_t now, unsigned max)
{
    uint32_t seg_ms = LED_GLOW_MS / 3;
    uint32_t t = now % LED_GLOW_MS;
    unsigned seg = t / seg_ms;
    unsigned f = (t % seg_ms) * 256 / seg_ms;
    uint8_t c[3];
    mix(c, glow_stops[seg], glow_stops[(seg + 1) % 3], f);
    unsigned top = max / 2;
    if (m->land_active) {
        uint32_t a = now - m->land_at, half = LED_LAND_MS / 2;
        unsigned tri = (unsigned)((a < half ? a : LED_LAND_MS - a) * 256 / half);
        mix(c, c, land_rgb, tri);
        top += (max - top) * tri / 256;
    }
    led_rgb out = rgb(c[0], c[1], c[2], top);
    if (!out.r && !out.g && !out.b) {
        out.r = 1;
    }
    return out;
}

static void flash(led_model *m, bool ok, uint32_t now)
{
    m->flash_active = true;
    m->flash_ok = ok;
    m->flash_until = now + FLASH_MS;
}

// The levels the model tracks events with, whatever the LED shows.
static void track(led_model *m, const led_in *in, uint32_t now)
{
    if (!m->init) {
        m->init = true;
        m->last_recv_seq = in->recv_seq;
        m->beaming = in->beaming;
        m->receiving = in->receiving;
        m->recv_seq_at_start = in->recv_seq;
        m->call = in->call_active;
        m->last_bytes = in->call_bytes;
        m->landings = in->saver_landings;
    }
    if (in->saver_landings != m->landings) {
        m->landings = in->saver_landings;
        if (in->saver_on) {
            m->land_active = true;
            m->land_at = now;
        }
    }
    if (m->land_active && (!in->saver_on || now - m->land_at >= LED_LAND_MS)) {
        m->land_active = false;
    }
    if (in->beaming != m->beaming) {
        if (!in->beaming) {
            flash(m, in->beam_ok, now);
        }
        m->beaming = in->beaming;
    }
    if (in->receiving != m->receiving) {
        if (in->receiving) {
            m->recv_seq_at_start = in->recv_seq;
            m->recv_pending = false;
        } else if (in->recv_seq != m->recv_seq_at_start) {
            flash(m, true, now);
        } else {
            // The storage task may save it a moment after the Put ends.
            m->recv_pending = true;
            m->recv_pending_at = now;
        }
        m->receiving = in->receiving;
    }
    if (m->recv_pending) {
        if (in->recv_seq != m->recv_seq_at_start) {
            m->recv_pending = false;
            flash(m, true, now);
        } else if (now - m->recv_pending_at >= RECV_WAIT_MS) {
            m->recv_pending = false;
            flash(m, false, now);
        }
    }
    if (in->recv_seq != m->last_recv_seq) {
        m->last_recv_seq = in->recv_seq;
        m->unread = true;
        m->unread_input = in->input_seq;
    }
    if (m->unread && in->input_seq != m->unread_input) {
        m->unread = false;
    }
    if (m->flash_active && (int32_t)(now - m->flash_until) >= 0) {
        m->flash_active = false;
    }
    if (in->call_active != m->call) {
        m->call = in->call_active;
        m->last_bytes = in->call_bytes;
        m->flickered = false;
    }
    if (m->call && in->call_bytes != m->last_bytes) {
        m->last_bytes = in->call_bytes;
        if (!m->flickered || now - m->flicker_at >= FLICKER_GAP_MS) {
            m->flickered = true;
            m->flicker_at = now;
            m->flicker_until = now + FLICKER_MS;
        }
    }
    bool down = in->wifi_saved && !in->wifi_up && !in->wifi_setup;
    if (!down) {
        m->wifi_timing = false;
        m->wifi_long = false;
    } else if (!m->wifi_timing) {
        m->wifi_timing = true;
        m->wifi_since = now;
    } else if (now - m->wifi_since >= LED_WIFI_DOWN_MS) {
        m->wifi_long = true;
    }
}

led_rgb led_model_step(led_model *m, const led_in *in, uint32_t now)
{
    track(m, in, now);
    led_rgb off = {0, 0, 0};
    unsigned max = in->setting == LED_NORMAL ? LED_MAX_NORMAL
                   : in->setting == LED_DIM ? LED_MAX_DIM : 0;
    if (!max || (in->clock_set && (in->hour >= 23 || in->hour < 7))) {
        return off;
    }
    // Beam results and the beam pulse show with the screen on too, as a beam
    // keeps the screen on.
    if (m->flash_active) {
        return m->flash_ok ? rgb(0, 255, 0, max) : rgb(255, 0, 0, max);
    }
    if (m->call) {
        bool flick = m->flickered && (int32_t)(now - m->flicker_until) < 0;
        return flick ? rgb(255, 85, 0, max) : rgb(128, 43, 0, max);
    }
    if (m->beaming || m->receiving) {
        uint32_t t = now % PULSE_MS;
        uint32_t tri = t < PULSE_MS / 2 ? t : PULSE_MS - t;       // 0 to 1000
        unsigned level = 40 + (unsigned)(tri * 215 / (PULSE_MS / 2));
        led_rgb c = rgb(0, 0, level, max);
        if (!c.b) {
            c.b = 1;
        }
        return c;
    }
    if (in->screen_on && !in->saver_on) {
        return off;
    }
    if (m->unread && now % RECV_BLINK_PERIOD < RECV_BLINK_ON) {
        return rgb(0, 128, 0, max);
    }
    if (m->wifi_long && (now - m->wifi_since) % WIFI_BLINK_PERIOD < WIFI_BLINK_ON) {
        return rgb(255, 0, 0, max);
    }
    if (in->screen_on && in->saver_on) {
        return glow(m, now, max);
    }
    return off;
}
