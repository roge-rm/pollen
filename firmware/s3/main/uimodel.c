// SPDX-License-Identifier: GPL-3.0-or-later
// See uimodel.h.
#include "uimodel.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void ui_list_init(ui_list *l, int count, int rows)
{
    l->count = count < 0 ? 0 : count;
    l->rows = rows < 1 ? 1 : rows;
    l->sel = 0;
    l->top = 0;
}

static void keep_visible(ui_list *l)
{
    if (l->sel < l->top) {
        l->top = l->sel;
    }
    if (l->sel >= l->top + l->rows) {
        l->top = l->sel - l->rows + 1;
    }
    int max_top = l->count - l->rows;
    if (max_top < 0) {
        max_top = 0;
    }
    if (l->top > max_top) {
        l->top = max_top;
    }
    if (l->top < 0) {
        l->top = 0;
    }
}

void ui_list_move(ui_list *l, int delta)
{
    if (l->count == 0) {
        l->sel = l->top = 0;
        return;
    }
    int s = l->sel + delta;
    if (s < 0) {
        s = 0;
    }
    if (s >= l->count) {
        s = l->count - 1;
    }
    l->sel = s;
    keep_visible(l);
}

void ui_list_set_count(ui_list *l, int count)
{
    l->count = count < 0 ? 0 : count;
    ui_list_move(l, 0);
}

static const uint8_t timeouts[] = {1, 2, 5, 10, 0};

uint8_t ui_timeout_next(uint8_t min)
{
    size_t n = sizeof(timeouts);
    for (size_t i = 0; i < n; i++) {
        if (timeouts[i] == min) {
            return timeouts[(i + 1) % n];
        }
    }
    return UI_TIMEOUT_DEFAULT;
}

bool ui_timeout_valid(uint8_t min)
{
    return memchr(timeouts, min, sizeof(timeouts)) != NULL;
}

bool ui_sleep_due(uint32_t now_ms, uint32_t last_input_ms, uint8_t min)
{
    return min != 0 && now_ms - last_input_ms >= (uint32_t)min * 60000u;
}

uint8_t ui_contrast_value(uint8_t level)
{
    static const uint8_t v[UI_CONTRAST_LEVELS] = {0x08, 0x50, 0xCF};
    return v[level < UI_CONTRAST_LEVELS ? level : UI_CONTRAST_DEFAULT];
}

const char *ui_contrast_name(uint8_t level)
{
    static const char *n[UI_CONTRAST_LEVELS] = {"low", "medium", "high"};
    return n[level < UI_CONTRAST_LEVELS ? level : UI_CONTRAST_DEFAULT];
}

void ui_fmt_size(char *out, size_t size, uint64_t bytes)
{
    const uint64_t k = 1024, m = 1024 * 1024;
    if (bytes < k) {
        snprintf(out, size, "%uB", (unsigned)bytes);
    } else if (bytes < 10 * k) {
        unsigned t = (unsigned)(bytes * 10 / k);
        snprintf(out, size, "%u.%uK", t / 10, t % 10);
    } else if (bytes < m) {
        snprintf(out, size, "%uK", (unsigned)(bytes / k));
    } else if (bytes < 10 * m) {
        unsigned t = (unsigned)(bytes * 10 / m);
        snprintf(out, size, "%u.%uM", t / 10, t % 10);
    } else {
        snprintf(out, size, "%uM", (unsigned)(bytes / m));
    }
}

int ui_percent(uint64_t done, uint64_t total)
{
    if (total == 0) {
        return 0;
    }
    if (done >= total) {
        return 100;
    }
    return (int)(done * 100 / total);
}

void ui_fmt_bar(char *out, size_t size, int width, uint64_t done, uint64_t total)
{
    if (size == 0) {
        return;
    }
    if (width > (int)size - 1) {
        width = (int)size - 1;
    }
    if (width < 0) {
        width = 0;
    }
    int fill = total ? (int)((done >= total ? total : done) * (uint64_t)width / total) : 0;
    for (int i = 0; i < width; i++) {
        out[i] = i < fill ? '#' : '.';
    }
    out[width] = 0;
}

void ui_fmt_clock(char *out, size_t size, const struct tm *tm)
{
    if (tm->tm_year < 120) {
        snprintf(out, size, "--:--");
    } else {
        snprintf(out, size, "%02d:%02d", tm->tm_hour, tm->tm_min);
    }
}

void ui_fmt_date(char *out, size_t size, const struct tm *tm)
{
    static const char *mon[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                  "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    if (tm->tm_year < 120 || tm->tm_mon < 0 || tm->tm_mon > 11) {
        if (size) {
            out[0] = 0;
        }
        return;
    }
    snprintf(out, size, "%s %d %02d:%02d", mon[tm->tm_mon], tm->tm_mday, tm->tm_hour, tm->tm_min);
}

void ui_fmt_row(char *out, size_t size, int cols, const char *label, const char *value)
{
    if (size == 0) {
        return;
    }
    if (cols > (int)size - 1) {
        cols = (int)size - 1;
    }
    int ll = (int)strlen(label);
    if (ll > cols) {
        ll = cols;
    }
    memcpy(out, label, (size_t)ll);
    int vl = (int)strlen(value);
    int room = cols - ll - (ll ? 1 : 0);
    if (room < 0) {
        room = 0;
    }
    if (vl > room) {
        vl = room;
    }
    int start = cols - vl;
    for (int i = ll; i < start; i++) {
        out[i] = ' ';
    }
    memcpy(out + start, value, (size_t)vl);
    out[cols] = 0;
}

static int stronger_first(const void *a, const void *b)
{
    const wifi_net *x = a, *y = b;
    if (x->rssi != y->rssi) {
        return y->rssi - x->rssi;
    }
    return strcmp(x->ssid, y->ssid);
}

int ui_nets_tidy(wifi_net *nets, int count)
{
    int n = 0;
    for (int i = 0; i < count; i++) {
        if (!nets[i].ssid[0]) {
            continue;
        }
        int j;
        for (j = 0; j < n; j++) {
            if (strcmp(nets[j].ssid, nets[i].ssid) == 0) {
                break;
            }
        }
        if (j < n) {
            if (nets[i].rssi > nets[j].rssi) {
                nets[j] = nets[i];
            }
        } else {
            nets[n++] = nets[i];
        }
    }
    qsort(nets, (size_t)n, sizeof(*nets), stronger_first);
    return n;
}

int ui_signal_bars(int rssi)
{
    return rssi >= -55 ? 4 : rssi >= -65 ? 3 : rssi >= -75 ? 2 : rssi >= -85 ? 1 : 0;
}

void ui_fmt_bars(char *out, size_t size, int rssi)
{
    ui_fmt_bar(out, size, 4, (uint64_t)ui_signal_bars(rssi), 4);
}

bool ui_pass_valid(const char *pass)
{
    size_t n = strlen(pass);
    if (n >= 8 && n < WIFI_PASS_MAX) {
        return true;
    }
    if (n != WIFI_PASS_MAX) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (!isxdigit((unsigned char)pass[i])) {
            return false;
        }
    }
    return true;
}

bool ui_ssid_valid(const char *ssid)
{
    size_t n = strlen(ssid);
    return n >= 1 && n <= WIFI_SSID_MAX;
}

static const char *const charsets[UI_SETS] = {
    "abcdefghijklmnopqrstuvwxyz ",
    "ABCDEFGHIJKLMNOPQRSTUVWXYZ ",
    "0123456789",
    " !\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~",
};

static int set_len(int set)
{
    return (int)strlen(charsets[set]);
}

void ui_text_init(ui_text *t, int max)
{
    memset(t, 0, sizeof(*t));
    t->max = max < 0 ? 0 : max > UI_TEXT_MAX ? UI_TEXT_MAX : max;
}

void ui_text_clear(ui_text *t)
{
    // volatile so the wipe isn't left out as a dead store.
    volatile char *p = t->text;
    for (size_t i = 0; i < sizeof(t->text); i++) {
        p[i] = 0;
    }
    t->len = 0;
}

void ui_text_turn(ui_text *t, int delta)
{
    int n = set_len(t->set);
    t->pos = ((t->pos + delta) % n + n) % n;
}

char ui_text_char(const ui_text *t)
{
    return charsets[t->set][t->pos];
}

bool ui_text_add(ui_text *t)
{
    if (t->len >= t->max) {
        return false;
    }
    t->text[t->len++] = ui_text_char(t);
    t->text[t->len] = 0;
    return true;
}

bool ui_text_delete(ui_text *t)
{
    if (t->len == 0) {
        return false;
    }
    t->text[--t->len] = 0;
    return true;
}

void ui_text_next_set(ui_text *t)
{
    t->set = (t->set + 1) % UI_SETS;
    t->pos = 0;
}

const char *ui_charset_name(int set)
{
    static const char *const names[UI_SETS] = {"abc", "ABC", "123", "#+="};
    return names[set >= 0 && set < UI_SETS ? set : 0];
}

void ui_text_view(const ui_text *t, char *out, size_t size, int cols)
{
    if (size == 0) {
        return;
    }
    if (cols > (int)size - 1) {
        cols = (int)size - 1;
    }
    if (cols < 1) {
        out[0] = 0;
        return;
    }
    if (t->len <= cols) {
        memcpy(out, t->text, (size_t)t->len + 1);
        return;
    }
    out[0] = '<';
    memcpy(out + 1, t->text + t->len - (cols - 1), (size_t)cols - 1);
    out[cols] = 0;
}

void ui_text_strip(const ui_text *t, char *out, size_t size, int cols)
{
    if (size == 0) {
        return;
    }
    if (cols > (int)size - 1) {
        cols = (int)size - 1;
    }
    memset(out, ' ', (size_t)(cols > 0 ? cols : 0));
    out[cols > 0 ? cols : 0] = 0;
    if (cols < 3) {
        return;
    }
    const char *cs = charsets[t->set];
    int n = set_len(t->set);
    int mid = cols / 2;
    // Each side shows at most half the rest of the set, so nothing repeats.
    int side = mid - 1;
    if (side > (n - 1) / 2) {
        side = (n - 1) / 2;
    }
    out[mid - 1] = '[';
    out[mid] = cs[t->pos];
    out[mid + 1] = ']';
    for (int i = 1; i <= side; i++) {
        out[mid - 1 - i] = cs[((t->pos - i) % n + n) % n];
        if (mid + 1 + i < cols) {
            out[mid + 1 + i] = cs[(t->pos + i) % n];
        }
    }
}
