// SPDX-License-Identifier: GPL-3.0-or-later
// See uistate.h.
#include "uistate.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"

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
           st.beam_done = 0; st.beam_total = total);
}

void uis_beam_stage(uint8_t stage)
{
    LOCKED(st.beam_stage = stage);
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

void uis_received(const char *name)
{
    char text[UIS_TEXT_MAX];
    snprintf(text, sizeof(text), "Got %s", name);
    LOCKED(memcpy(st.last, text, sizeof(text)); st.last_seq++; st.recv_seq++);
}

void uis_receive_begin(const char *name)
{
    LOCKED(st.receiving = true; copy(st.recv_name, sizeof(st.recv_name), name);
           st.recv_bytes = 0);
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

void uis_event(const char *fmt, ...)
{
    // Formatted outside the lock.
    char text[UIS_TEXT_MAX];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    LOCKED(memcpy(st.last, text, sizeof(text)); st.last_seq++);
}
