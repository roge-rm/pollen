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

static const uint16_t saver_afters[] = {30, 60, 120, 300};
#define SAVER_AFTERS (sizeof(saver_afters) / sizeof(saver_afters[0]))

uint16_t ui_saver_after_next(uint16_t secs)
{
    for (size_t i = 0; i < SAVER_AFTERS; i++) {
        if (saver_afters[i] == secs) {
            return saver_afters[(i + 1) % SAVER_AFTERS];
        }
    }
    return UI_SAVER_AFTER_DEFAULT;
}

bool ui_saver_after_valid(uint16_t secs)
{
    for (size_t i = 0; i < SAVER_AFTERS; i++) {
        if (saver_afters[i] == secs) {
            return true;
        }
    }
    return false;
}

void ui_fmt_saver_after(char *out, size_t size, uint16_t secs)
{
    if (secs < 60) {
        snprintf(out, size, "%u s", (unsigned)secs);
    } else {
        snprintf(out, size, "%u min", (unsigned)(secs / 60));
    }
}

ui_screen_mode ui_screen_mode_at(uint64_t now_ms, uint64_t last_input_ms, bool saver,
                                 uint16_t saver_secs, uint8_t off_min)
{
    uint64_t idle = now_ms > last_input_ms ? now_ms - last_input_ms : 0;
    uint64_t off_ms = (uint64_t)off_min * 60000u;
    uint64_t saver_ms = (uint64_t)saver_secs * 1000u;
    if (off_min && idle >= off_ms) {
        return UI_SCREEN_OFF;
    }
    if (saver && (!off_min || saver_ms < off_ms) && idle >= saver_ms) {
        return UI_SCREEN_SAVER;
    }
    return UI_SCREEN_ON;
}

bool ui_input_swallowed(ui_screen_mode mode)
{
    return mode != UI_SCREEN_ON;
}

bool ui_wake_ignored(uint64_t now_ms, uint64_t woke_ms)
{
    return now_ms >= woke_ms && now_ms - woke_ms < UI_WAKE_IGNORE_MS;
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
    } else if (bytes < 1024 * m) {
        snprintf(out, size, "%uM", (unsigned)(bytes / m));
    } else if (bytes < 10 * 1024 * m) {
        unsigned t = (unsigned)(bytes * 10 / (1024 * m));
        snprintf(out, size, "%u.%uG", t / 10, t % 10);
    } else {
        snprintf(out, size, "%uG", (unsigned)(bytes / (1024 * m)));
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

// --- Throughput history ---

void ui_hist_reset(ui_hist *h)
{
    memset(h, 0, sizeof(*h));
}

void ui_hist_tick(ui_hist *h, uint32_t total)
{
    if (!h->primed) {
        h->primed = true;
        h->last = total;
        return;
    }
    uint32_t d = total >= h->last ? total - h->last : total;
    h->last = total;
    h->v[h->head] = d;
    h->head = (h->head + 1) % UI_HIST_LEN;
    if (h->count < UI_HIST_LEN) {
        h->count++;
    }
}

uint32_t ui_hist_get(const ui_hist *h, int age)
{
    if (age < 0 || age >= h->count) {
        return 0;
    }
    return h->v[(h->head - 1 - age + 2 * UI_HIST_LEN) % UI_HIST_LEN];
}

uint32_t ui_hist_max(const ui_hist *h)
{
    uint32_t m = 0;
    for (int i = 0; i < h->count; i++) {
        uint32_t v = ui_hist_get(h, i);
        if (v > m) {
            m = v;
        }
    }
    return m;
}

// --- Speed and time left ---

void ui_rate_reset(ui_rate *r)
{
    memset(r, 0, sizeof(*r));
}

void ui_rate_add(ui_rate *r, uint32_t ms, uint32_t bytes)
{
    if (r->count) {
        int last = (r->head - 1 + UI_RATE_LEN) % UI_RATE_LEN;
        if (bytes < r->bytes[last]) {
            ui_rate_reset(r);
        }
    }
    r->ms[r->head] = ms;
    r->bytes[r->head] = bytes;
    r->head = (r->head + 1) % UI_RATE_LEN;
    if (r->count < UI_RATE_LEN) {
        r->count++;
    }
}

uint32_t ui_rate_bps(const ui_rate *r)
{
    if (r->count < 2) {
        return 0;
    }
    int last = (r->head - 1 + UI_RATE_LEN) % UI_RATE_LEN;
    int first = (r->head - r->count + UI_RATE_LEN) % UI_RATE_LEN;
    uint32_t dt = r->ms[last] - r->ms[first];
    if (dt < 500) {
        return 0;
    }
    return (uint32_t)((uint64_t)(r->bytes[last] - r->bytes[first]) * 1000 / dt);
}

int32_t ui_eta(uint32_t done, uint32_t total, uint32_t bps)
{
    if (!bps || !total) {
        return -1;
    }
    if (done >= total) {
        return 0;
    }
    uint64_t s = ((uint64_t)(total - done) + bps - 1) / bps;
    return s > 359999 ? 359999 : (int32_t)s;
}

void ui_fmt_rate(char *out, size_t size, uint32_t bps)
{
    uint32_t tenths = (uint32_t)((uint64_t)bps * 10 / 1024);
    if (tenths < 100) {
        snprintf(out, size, "%lu.%lu KB/s", (unsigned long)(tenths / 10),
                 (unsigned long)(tenths % 10));
    } else {
        snprintf(out, size, "%lu KB/s", (unsigned long)(tenths / 10));
    }
}

void ui_fmt_secs(char *out, size_t size, int32_t secs)
{
    if (secs < 0) {
        snprintf(out, size, "-:--");
    } else if (secs >= 3600) {
        snprintf(out, size, "%ld:%02ld:%02ld", (long)(secs / 3600), (long)(secs / 60 % 60),
                 (long)(secs % 60));
    } else {
        snprintf(out, size, "%ld:%02ld", (long)(secs / 60), (long)(secs % 60));
    }
}

// --- Sliding text ---

uint32_t ui_slide_ms(int text_w, int box_w)
{
    int run = text_w - box_w;
    if (run <= 0) {
        return 0;
    }
    return UI_SLIDE_WAIT_MS + (uint32_t)run * 1000 / UI_SLIDE_PX_S + UI_SLIDE_END_MS;
}

int ui_slide(int text_w, int box_w, uint32_t ms)
{
    int run = text_w - box_w;
    if (run <= 0 || ms < UI_SLIDE_WAIT_MS || ms >= ui_slide_ms(text_w, box_w)) {
        return 0;
    }
    uint32_t t = ms - UI_SLIDE_WAIT_MS;
    uint32_t move_ms = (uint32_t)run * 1000 / UI_SLIDE_PX_S;
    if (t >= move_ms) {
        return run;
    }
    return (int)(t * UI_SLIDE_PX_S / 1000);
}

// --- Pop-up notes ---

static bool starts(const char *s, const char *prefix)
{
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

ui_note_kind ui_note_kind_of(const char *text)
{
    if (strstr(text, "failed") || strstr(text, "Failed") || starts(text, "Refused") ||
        strstr(text, "busy") || starts(text, "Couldn't") || starts(text, "No ")) {
        return UI_NOTE_FAIL;
    }
    if (starts(text, "Got ") || starts(text, "Sent ") || strstr(text, "connected") ||
        strstr(text, "call up") || starts(text, "Call up") || strstr(text, "formatted")) {
        return UI_NOTE_OK;
    }
    return UI_NOTE_INFO;
}

int ui_wrap2(const char *s, int cols, char *l1, char *l2, size_t size)
{
    l1[0] = l2[0] = 0;
    if (cols < 1 || size < 2) {
        return 0;
    }
    if ((size_t)cols >= size) {
        cols = (int)size - 1;
    }
    while (*s == ' ') {
        s++;
    }
    int n = (int)strlen(s);
    if (n == 0) {
        return 0;
    }
    int cut = n;
    if (n > cols) {
        // The last space that leaves the first line in cols, else a hard cut.
        cut = cols;
        for (int i = cols; i > 0; i--) {
            if (s[i] == ' ') {
                cut = i;
                break;
            }
        }
    }
    memcpy(l1, s, (size_t)cut);
    l1[cut] = 0;
    const char *rest = s + cut;
    while (*rest == ' ') {
        rest++;
    }
    int m = (int)strlen(rest);
    if (m == 0) {
        return 1;
    }
    if (m > cols) {
        m = cols;
    }
    memcpy(l2, rest, (size_t)m);
    l2[m] = 0;
    return 2;
}

// --- Setting the clock ---

bool ui_leap_year(int year)
{
    return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}

int ui_days_in_month(int year, int month)
{
    static const uint8_t days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month < 1 || month > 12) {
        return 0;
    }
    return month == 2 && ui_leap_year(year) ? 29 : days[month - 1];
}

static int wrap(int v, int lo, int hi)
{
    int n = hi - lo + 1;
    int r = (v - lo) % n;
    return lo + (r < 0 ? r + n : r);
}

static void dt_clamp_day(ui_dt *d)
{
    int dim = ui_days_in_month(d->year, d->month);
    if (d->day > dim) {
        d->day = dim;
    }
    if (d->day < 1) {
        d->day = 1;
    }
}

void ui_dt_init(ui_dt *d, const struct tm *now)
{
    memset(d, 0, sizeof(*d));
    if (now->tm_year < UI_DT_YEAR_MIN - 1900 || now->tm_year > UI_DT_YEAR_MAX - 1900) {
        d->year = 2026;
        d->month = 1;
        d->day = 1;
        return;
    }
    d->year = now->tm_year + 1900;
    d->month = wrap(now->tm_mon + 1, 1, 12);
    d->day = now->tm_mday;
    d->hour = wrap(now->tm_hour, 0, 23);
    d->minute = wrap(now->tm_min, 0, 59);
    dt_clamp_day(d);
}

void ui_dt_turn(ui_dt *d, int delta)
{
    switch (d->field) {
    case UI_DT_YEAR: {
        int y = d->year + delta;
        d->year = y < UI_DT_YEAR_MIN ? UI_DT_YEAR_MIN : y > UI_DT_YEAR_MAX ? UI_DT_YEAR_MAX : y;
        break;
    }
    case UI_DT_MONTH:
        d->month = wrap(d->month + delta, 1, 12);
        break;
    case UI_DT_DAY:
        d->day = wrap(d->day + delta, 1, ui_days_in_month(d->year, d->month));
        break;
    case UI_DT_HOUR:
        d->hour = wrap(d->hour + delta, 0, 23);
        break;
    default:
        d->minute = wrap(d->minute + delta, 0, 59);
        break;
    }
    dt_clamp_day(d);
}

void ui_dt_next(ui_dt *d)
{
    d->field = (d->field + 1) % UI_DT_FIELDS;
}

void ui_dt_to_tm(const ui_dt *d, struct tm *tm)
{
    memset(tm, 0, sizeof(*tm));
    tm->tm_year = d->year - 1900;
    tm->tm_mon = d->month - 1;
    tm->tm_mday = d->day;
    tm->tm_hour = d->hour;
    tm->tm_min = d->minute;
    tm->tm_isdst = -1;
}

time_t ui_dt_to_epoch(const ui_dt *d)
{
    struct tm tm;
    ui_dt_to_tm(d, &tm);
    return mktime(&tm);
}

void ui_fmt_day(char *out, size_t size, const struct tm *tm)
{
    static const char *mon[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                  "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    if (tm->tm_year < 120 || tm->tm_mon < 0 || tm->tm_mon > 11) {
        snprintf(out, size, "not set");
    } else {
        snprintf(out, size, "%s %d", mon[tm->tm_mon], tm->tm_mday);
    }
}
