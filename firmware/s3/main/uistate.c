// SPDX-License-Identifier: GPL-3.0-or-later
// See uistate.h.
#include "uistate.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "beam.h"

static uistate st;
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;

#define LOCKED(body) do { taskENTER_CRITICAL(&lock); body; taskEXIT_CRITICAL(&lock); } while (0)

static void copy(char *dst, size_t size, const char *src)
{
    if (!src) {
        src = "";
    }
    size_t n = strnlen(src, size - 1);
    memcpy(dst, src, n);
    dst[n] = 0;
}

// Sets the last event. A plain one is dropped while a held one is fresh.
// Call with the lock held.
static void put_last(const char *text, bool hold)
{
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    if (!hold && st.last_hold && now - st.last_at < (uint32_t)UIS_HOLD_MS) {
        return;
    }
    copy(st.last, sizeof(st.last), text);
    st.last_hold = hold;
    st.last_at = now;
    st.last_seq++;
}

void uis_get(uistate *out)
{
    LOCKED(memcpy(out, &st, sizeof(st)));
}

void uis_link_up(const char *peer, uint32_t baud)
{
    LOCKED(st.linked = true; copy(st.peer, sizeof(st.peer), peer); st.baud = baud);
}

void uis_baud(uint32_t baud)
{
    LOCKED(st.baud = baud);
}

void uis_link_down(void)
{
    LOCKED(st.linked = false; st.peer[0] = 0);
}

void uis_beam_start(uint32_t id, const char *name, uint32_t total)
{
    LOCKED(st.beaming = true; st.beam_id = id; st.beam_starts++; st.beam_stage = 0; copy(st.beam_name, sizeof(st.beam_name), name);
           st.beam_done = 0; st.beam_total = total; st.beam_slower = false);
}

void uis_beam_stage(uint8_t stage)
{
    bool connecting = stage == BEAM_CONNECTING;
    LOCKED(st.beam_stage = stage; st.beam_slower = st.beam_slower && !connecting);
}

void uis_beam_restart(void)
{
    LOCKED(st.beam_slower = true; st.beam_done = 0);
}

void uis_beam_progress(uint32_t done, uint32_t total)
{
    LOCKED(st.beam_done = done; st.beam_total = total);
}

void uis_beam_done(bool ok, const char *result)
{
    LOCKED(st.beaming = false; st.beam_ok = ok;
           copy(st.beam_result, sizeof(st.beam_result), result); st.beam_done_id = st.beam_id);
}

void uis_beam_refused(uint32_t id, const char *result)
{
    if (id) {
        LOCKED(st.beam_ok = false; copy(st.beam_result, sizeof(st.beam_result), result);
               st.beam_done_id = id);
    }
}

void uis_call(bool active)
{
    LOCKED(st.call_active = active);
}

void uis_sync(bool active)
{
    LOCKED(st.syncing = active);
}

void uis_received(const char *name)
{
    char text[UIS_TEXT_MAX];
    snprintf(text, sizeof(text), "Got %s", name);
    LOCKED(put_last(text, false); st.recv_seq++);
}

void uis_receive_begin(const char *name, uint32_t total)
{
    LOCKED(st.receiving = true; copy(st.recv_name, sizeof(st.recv_name), name);
           st.recv_bytes = 0; st.recv_total = total);
}

void uis_receive_bytes(uint32_t n)
{
    LOCKED(st.recv_bytes += n);
}

void uis_receive_end(void)
{
    LOCKED(st.receiving = false);
}

void uis_frames(uint32_t good, uint32_t bad_fcs, uint32_t overrun, uint32_t aborted)
{
    LOCKED(st.frames_good = good; st.frames_bad_fcs = bad_fcs; st.frames_overrun = overrun;
           st.frames_aborted = aborted);
}

void uis_wake(void)
{
    LOCKED(st.wake_seq++);
}

void uis_screen(bool on, bool saver, bool wifi_setup)
{
    LOCKED(st.screen_on = on; st.saver_on = saver; st.wifi_setup = wifi_setup);
}

void uis_landing(void)
{
    LOCKED(st.saver_landings++);
}

void uis_input(void)
{
    LOCKED(st.input_seq++);
}

void uis_found(uint32_t id, const irlap_device *devs, int n, bool busy)
{
    // Copied outside the lock, then in at once.
    uis_device found[UIS_FOUND_MAX];
    if (n > UIS_FOUND_MAX) {
        n = UIS_FOUND_MAX;
    }
    if (n < 0) {
        n = 0;
    }
    memset(found, 0, sizeof(found));
    for (int i = 0; i < n; i++) {
        found[i].addr = devs[i].addr;
        copy(found[i].nick, sizeof(found[i].nick), devs[i].nickname);
    }
    LOCKED(memcpy(st.found, found, sizeof(found)); st.found_n = (uint8_t)n;
           st.found_busy = busy; st.found_id = id);
}

void uis_event(const char *fmt, ...)
{
    // Formatted outside the lock.
    char text[UIS_TEXT_MAX];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    LOCKED(put_last(text, false));
}

void uis_event_hold(const char *fmt, ...)
{
    char text[UIS_TEXT_MAX];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    LOCKED(put_last(text, true));
}
