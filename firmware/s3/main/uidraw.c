// SPDX-License-Identifier: GPL-3.0-or-later
// See uidraw.h. The frame: a 9 pixel top bar (status icons, the clock and a
// rule), the body from y 10 to 54, and the button labels as tabs in the
// corners, next to their buttons. Lists have five 9 pixel rows. Full-screen
// dialogues (confirm, text entry, joining) have a header with their own
// labels and no status icons.
#include "uidraw.h"
#include "led_model.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "beam.h"
#include "gfx.h"
#include "gfx_icons.h"
#include "qr.h"
#include "tzlist.h"

#define SF (&gfx_font_small)
#define HF (&gfx_font_head)
#define DF (&gfx_font_digits)

#define RULE_Y 8            // under the top bar
#define BODY_Y 10
#define BODY_END 55         // first row below the body
#define TAB_H 9
#define STRIP_Y (GFX_H - TAB_H)
#define ROW_H 9
#define SCROLL_W 4          // the scroll bar, on the right of a list
#define LIST_W (GFX_W - SCROLL_W - 1)
#define AREA_Y (RULE_Y + 1)    // the space between the bars
#define AREA_H (STRIP_Y - AREA_Y)
#define M 2                     // side margin for the home pages

// Set by anything that moves, so ui.c draws again soon.
static bool moving;

// --- Small helpers ---

static void fmt_ip(char *out, size_t size, uint32_t ip)
{
    snprintf(out, size, "%u.%u.%u.%u", (unsigned)(ip & 255), (unsigned)(ip >> 8 & 255),
             (unsigned)(ip >> 16 & 255), (unsigned)(ip >> 24));
}

// Copies as much of src as fits, cut on purpose (snprintf would warn).
static void copy_cut(char *out, size_t size, const char *src)
{
    size_t n = strlen(src);
    if (n >= size) {
        n = size - 1;
    }
    memcpy(out, src, n);
    out[n] = 0;
}

#define DOTS_W 5            // the three dots on cut text

// Text cut to whole characters that fit in w, with three dots on the end
// if it's cut. Returns the width drawn.
static int text_fit(int x, int y, int w, const char *s, gfx_colour c)
{
    int tw = gfx_text_width(SF, s);
    if (tw <= w) {
        gfx_text(x, y, SF, s, c);
        return tw;
    }
    int n = gfx_text_fit(SF, s, w - DOTS_W - 1);
    while (n > 0 && s[n - 1] == ' ') {
        n--;
    }
    int e = n ? gfx_text_n(x, y, SF, s, n, c) : x;
    for (int i = 0; i < 3 && e + 2 * i < x + w; i++) {
        gfx_pixel(e + 2 * i, y + 6, c);
    }
    return e + DOTS_W - x;
}

static void text_right_fit(int right, int y, int w, const char *s, gfx_colour c)
{
    int tw = gfx_text_width(SF, s);
    if (tw > w) {
        tw = w;
    }
    text_fit(right - tw, y, tw, s, c);
}

// Text in a box w wide that, if it doesn't fit, slides across once (ms
// after it was first shown) and then shows cut.
static void text_slide(int x, int y, int w, const char *s, gfx_colour c, uint32_t ms)
{
    int tw = gfx_text_width(SF, s);
    int off = ui_slide(tw, w, ms);
    if (ms < ui_slide_ms(tw, w)) {
        moving = true;
    }
    if (off == 0) {
        text_fit(x, y, w, s, c);
        return;
    }
    gfx_clip(x, y, w, 8);
    gfx_text(x - off, y, SF, s, c);
    gfx_unclip();
}

// Small text centred in the w pixels from x; too wide, it slides.
static void text_centre(int x, int y, int w, const char *s, uint32_t ms)
{
    if (gfx_text_width(SF, s) <= w) {
        gfx_text_centre_in(x, y, w, SF, s, GFX_ON);
    } else {
        text_slide(x, y, w, s, GFX_ON, ms);
    }
}

// Heading text centred in the w pixels from x, clipped if it's wider.
static void head_centre(int x, int y, int w, const char *s)
{
    gfx_clip(x, y, w, HF->height);
    gfx_text_centre_in(x, y, w, HF, s, GFX_ON);
    gfx_unclip();
}

// Top of a block h high, centred in the space between the bars.
static int mid_y(int h)
{
    return AREA_Y + (AREA_H - h) / 2;
}

// An icon beside small text at y, beside the text's middle.
static void text_icon(int x, int y, const gfx_icon *icon)
{
    gfx_draw_icon(x, icon->h >= 8 ? y - 1 : y + (7 - icon->h) / 2, icon, GFX_ON);
}

// An icon and small text centred together in w from x; a long text slides
// in what the icon leaves.
static void icon_text_centre(int x, int y, int w, const gfx_icon *icon, const char *s, uint32_t ms)
{
    int iw = icon->w + 3;
    int tw = gfx_text_width(SF, s);
    if (iw + tw <= w) {
        x += (w - iw - tw) / 2;
        w = iw + tw;
    }
    text_icon(x, y, icon);
    text_slide(x + iw, y, w - iw, s, GFX_ON, ms);
}

// A name and a short value after it, centred together on the screen; a
// long name slides.
static void name_value_centre(int y, const char *name, const char *val, uint32_t ms)
{
    int room = GFX_W - 2 * M;
    int vw = val ? gfx_text_width(SF, val) + 6 : 0;
    int nw = gfx_text_width(SF, name);
    if (nw > room - vw) {
        nw = room - vw;
    }
    int x = M + (room - nw - vw) / 2;
    text_slide(x, y, nw, name, GFX_ON, ms);
    if (val) {
        gfx_text(x + nw + 6, y, SF, val, GFX_ON);
    }
}

// Half the pixels of an icon, for something off or idle.
static void icon_dim(int x, int y, const gfx_icon *icon)
{
    gfx_draw_icon(x, y, icon, GFX_ON);
    for (int j = 0; j < icon->h; j++) {
        for (int i = (j & 1); i < icon->w; i += 2) {
            gfx_pixel(x + i, y + j, GFX_OFF);
        }
    }
}

const gfx_icon *uidraw_file_icon(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (!dot) {
        return &icon_file_other;
    }
    if (strcasecmp(dot, ".prc") == 0 || strcasecmp(dot, ".pqa") == 0) {
        return &icon_file_prc;
    }
    if (strcasecmp(dot, ".pdb") == 0) {
        return &icon_file_pdb;
    }
    if (strcasecmp(dot, ".vcf") == 0 || strcasecmp(dot, ".vcs") == 0) {
        return &icon_file_vcf;
    }
    if (strcasecmp(dot, ".txt") == 0) {
        return &icon_file_txt;
    }
    return &icon_file_other;
}

// --- The frame ---

// The settings label, drawn as a gear.
static const char SETTINGS[] = "Settings";

// A button label: a lit tab in a corner with dark text, a pixel from the
// screen's edge and two from the inside. Returns its width.
static int tab(bool right, bool bottom, const char *s)
{
    bool gear = s == SETTINGS;
    int cw = gear ? icon_gear.w : gfx_text_width(SF, s);
    int w = cw + 3 + (gear ? 1 : 0);
    int x = right ? GFX_W - w : 0;
    int y = bottom ? STRIP_Y : 0;
    gfx_round_fill(x, y, w, TAB_H, 2, GFX_ON);
    // Square on the screen's edges, round inside.
    gfx_fill(right ? x + w - 2 : x, y, 2, TAB_H, GFX_ON);
    gfx_fill(x, bottom ? y + TAB_H - 2 : y, w, 2, GFX_ON);
    int cx = right ? x + 2 : x + 1;
    if (gear) {
        gfx_draw_icon(cx + (right ? 0 : 1), y + 1, &icon_gear, GFX_OFF);
    } else {
        gfx_text(cx, y + 1, SF, s, GFX_OFF);
    }
    return w;
}

typedef struct {
    const gfx_icon *icon;
    bool dim;
    int keep;
    bool anim;                  // changes with time
} bar_icon;

// The status icons from x, as many as fit before max.
static void status_icons(const ui_view *v, int x, int max)
{
    const uistate *us = &v->us;
    // What to show, left to right, and which to drop first if it's tight
    // (lower goes first).
    bar_icon it[4];
    int n = 0;
    // Wi-Fi: dim when off, bars filling while joining, else signal.
    if (v->wifi == WIFI_OFF) {
        it[n++] = (bar_icon){&icon_wifi_4, true, 3, false};
    } else if (v->wifi != WIFI_UP || !v->wifi_ip) {
        // Bars fill only on the join screen, so a try that never ends
        // doesn't keep the display refreshing.
        if (v->scr == SCR_JOIN) {
            it[n++] = (bar_icon){icon_wifi[1 + v->ms / 400 % 4], false, 5, true};
        } else {
            it[n++] = (bar_icon){icon_wifi[1], false, 5, false};
        }
    } else {
        it[n++] = (bar_icon){icon_wifi[ui_signal_bars(v->wifi_rssi)], false, 5, false};
    }
    // IR: dim when idle, solid when linked, waves while data moves, with a
    // computer when a host has claimed it.
    if (v->ir_host) {
        it[n++] = (bar_icon){&icon_ir_host, false, 6, false};
    } else if (v->ir_moving) {
        it[n++] = (bar_icon){icon_ir_wave[v->ms / 250 % 3], false, 6, true};
    } else if (us->linked) {
        it[n++] = (bar_icon){&icon_ir, false, 4, false};
    } else {
        it[n++] = (bar_icon){&icon_ir, true, 1, false};
    }
    // A call: the internet or a BBS.
    if (us->call_active) {
        it[n++] = (bar_icon){v->bbs_connected ? &icon_term : &icon_globe, false, 7, false};
    }
    // USB: in Flash drive mode a stick, dim with none mounted; else who has
    // the drive, dim with no computer.
    if (v->usb_mode == USB_MODE_DRIVE) {
        it[n++] = (bar_icon){&icon_stick, v->stick != USBHOST_MOUNTED, 2, false};
    } else if (v->usb_host_has) {
        it[n++] = (bar_icon){&icon_computer, false, 2, false};
    } else if (v->usb_host) {
        it[n++] = (bar_icon){&icon_usb, false, 2, false};
    } else {
        it[n++] = (bar_icon){&icon_usb, true, 0, false};
    }
    // Icons are 8 wide with a blank column, and one more pixel between.
    bool show[4];
    int w = -1;
    for (int i = 0; i < n; i++) {
        show[i] = true;
        w += it[i].icon->w + 1;
    }
    while (w > max - x) {
        int drop = -1;
        for (int i = 0; i < n; i++) {
            if (show[i] && (drop < 0 || it[i].keep < it[drop].keep)) {
                drop = i;
            }
        }
        if (drop < 0) {
            break;
        }
        show[drop] = false;
        w -= it[drop].icon->w + 1;
    }
    for (int i = 0; i < n; i++) {
        if (!show[i]) {
            continue;
        }
        moving |= it[i].anim;
        if (it[i].dim) {
            icon_dim(x, 0, it[i].icon);
        } else {
            gfx_draw_icon(x, 0, it[i].icon, GFX_ON);
        }
        x += it[i].icon->w + 1;
    }
}

// Top bar with the labels for the top buttons (NULL for none). The clock
// always shows whole; icons that don't fit before it are left out.
static void top_bar(const ui_view *v, const char *tl, const char *tr)
{
    int x = 1, right = GFX_W - 1;
    if (tl) {
        x = tab(false, false, tl) + 3;
    }
    if (tr) {
        right = GFX_W - tab(true, false, tr) - 3;
    }
    char clock[8];
    ui_fmt_clock(clock, sizeof(clock), &v->now);
    int cw = gfx_text_width(SF, clock);
    gfx_text(right - cw, 1, SF, clock, GFX_ON);
    status_icons(v, x, right - cw - 2);
    gfx_hline(0, RULE_Y, GFX_W, GFX_ON);
}

// A dialogue's header: labels, a title (or NULL) centred between them and
// the rule.
static void dialogue_header(const char *tl, const char *title, const char *tr)
{
    int l = tl ? tab(false, false, tl) : 0;
    int r = tr ? tab(true, false, tr) : 0;
    int x0 = l ? l + 3 : 1, x1 = r ? GFX_W - r - 3 : GFX_W - 1;
    if (title) {
        if (gfx_text_width(SF, title) <= x1 - x0) {
            gfx_text_centre_in(x0, 1, x1 - x0, SF, title, GFX_ON);
        } else {
            text_fit(x0, 1, x1 - x0, title, GFX_ON);
        }
    }
    gfx_hline(0, RULE_Y, GFX_W, GFX_ON);
}

// Bottom labels, and between them an icon and title and a hint for the
// encoder's press, each NULL for none, centred together. The hint goes
// first when it's tight, then the icon.
static void bottom_bar(const char *bl, const char *br, const gfx_icon *icon, const char *title,
                       const char *hint)
{
    int l = bl ? tab(false, true, bl) : 0;
    int r = br ? tab(true, true, br) : 0;
    int x0 = l ? l + 2 : 1, x1 = r ? GFX_W - r - 2 : GFX_W - 1;
    int room = x1 - x0;
    int iw = icon && title ? icon->w + 3 : 0;
    int tw = title ? gfx_text_width(SF, title) : 0;
    int hw = hint ? gfx_text_width(SF, hint) : 0;
    int gap = title && hint ? 8 : 0;
    if (hint && iw + tw + gap + hw > room) {
        if (tw + gap + hw <= room) {
            iw = 0;     // the hint matters more than the icon
        } else {
            hint = NULL;
            hw = gap = 0;
        }
    }
    if (iw + tw > room) {
        iw = 0;         // the title matters more
    }
    if (iw + tw > room) {
        tw = room - iw;
    }
    int x = x0 + (room - iw - tw - gap - hw) / 2;
    if (iw) {
        gfx_draw_icon(x, STRIP_Y + (TAB_H - icon->h) / 2, icon, GFX_ON);
    }
    if (title) {
        text_fit(x + iw, STRIP_Y + 1, tw, title, GFX_ON);
    }
    if (hint) {
        gfx_text(x + iw + tw + gap, STRIP_Y + 1, SF, hint, GFX_ON);
    }
}

// The right-hand button's label: stop a beam or hang up a call.
static const char *cancel_label(const ui_view *v)
{
    if (v->us.beaming) {
        return "Stop";
    }
    if (v->us.call_active) {
        return "Hang up";
    }
    return NULL;
}

// The frame most screens use: home on the top left, the outbox on the top
// right, settings bottom left and cancel bottom right.
static void frame(const ui_view *v, const char *tl, const char *tr, const char *bl,
                  const gfx_icon *icon, const char *title, const char *hint)
{
    top_bar(v, tl, tr);
    bottom_bar(bl, cancel_label(v), icon, title, hint);
}

// --- Lists ---

static int row_y(int i)
{
    return BODY_Y + i * ROW_H;
}

// The highlight on row i, as an inverted rounded bar.
static void highlight(int i)
{
    gfx_round_fill(0, row_y(i), LIST_W, ROW_H, 2, GFX_XOR);
}

static void scroll_bar(const ui_list *l)
{
    if (l->count <= l->rows) {
        return;
    }
    int x = GFX_W - 3, top = BODY_Y, h = l->rows * ROW_H;
    for (int y = top; y < top + h; y += 2) {
        gfx_pixel(x + 1, y, GFX_ON);
    }
    int th = h * l->rows / l->count;
    if (th < 4) {
        th = 4;
    }
    int ty = top + (h - th) * l->top / (l->count - l->rows);
    gfx_fill(x, ty, 3, th, GFX_ON);
}

// A list row: an optional icon, a name that slides when highlighted and
// cut, and a value on the right. The highlight is drawn after.
static void list_row(const ui_view *v, int i, bool sel, const gfx_icon *icon, const char *name,
                     const char *value)
{
    int y = row_y(i);
    int x = 2;
    if (icon) {
        gfx_draw_icon(x, y + (ROW_H - icon->h) / 2, icon, GFX_ON);
        x += icon->w + 3;
    }
    int right = LIST_W - 2;
    if (value && value[0]) {
        // The value gets what the name leaves, and at least half when both
        // are long.
        int vw = gfx_text_width(SF, value);
        int room = right - x - 6;
        int left = room - gfx_text_width(SF, name);
        int most = left > room / 2 ? left : room / 2;
        if (vw > most) {
            vw = most;
        }
        text_right_fit(right, y + 1, vw, value, GFX_ON);
        right -= vw + 6;
    }
    if (sel) {
        text_slide(x, y + 1, right - x, name, GFX_ON, v->slide_ms);
    } else {
        text_fit(x, y + 1, right - x, name, GFX_ON);
    }
}

static void list_empty(const char *s)
{
    gfx_text_centre(GFX_W / 2, 28, SF, s, GFX_ON);
}

// --- Home ---

// The page dots, the first one's centre at x+1.
static void page_dots(int x, int page)
{
    for (int i = 0; i < PAGES; i++) {
        int cx = x + 1 + i * 8;
        if (i == page) {
            gfx_fill(cx - 1, STRIP_Y + 3, 3, 3, GFX_ON);
        } else {
            gfx_pixel(cx, STRIP_Y + 4, GFX_ON);
        }
    }
}

// Home's bottom row: settings, cancel, and the page dots between them,
// after the press hint if there's room.
static void status_strip(const ui_view *v, const char *hint)
{
    int l = tab(false, true, SETTINGS);
    const char *br = cancel_label(v);
    int r = br ? tab(true, true, br) : 0;
    int x0 = l + 2, x1 = r ? GFX_W - r - 2 : GFX_W - 1;
    int dw = (PAGES - 1) * 8 + 3;
    int hw = hint ? gfx_text_width(SF, hint) + 8 : 0;
    if (hw + dw > x1 - x0) {
        hw = 0;
    }
    int x = x0 + (x1 - x0 - hw - dw) / 2;
    if (hw) {
        gfx_text(x, STRIP_Y + 1, SF, hint, GFX_ON);
        x += hw;
    }
    page_dots(x, v->page);
}

static void draw_bar(int x, int y, int w, int h, uint64_t done, uint64_t total)
{
    gfx_round_rect(x, y, w, h, 2, GFX_ON);
    int inner = w - 4;
    int fw = total ? (int)((uint64_t)inner * (done > total ? total : done) / total) : 0;
    gfx_fill(x + 2, y + 2, fw, h - 4, GFX_ON);
}

// A bar with no total: a block going to and fro.
static void draw_bar_busy(int x, int y, int w, int h, uint32_t ms)
{
    moving = true;
    gfx_round_rect(x, y, w, h, 2, GFX_ON);
    int bw = 16, run = w - 4 - bw;
    int t = (int)(ms / 40 % (uint32_t)(2 * run));
    int bx = t < run ? t : 2 * run - t;
    gfx_fill(x + 2 + bx, y + 2, bw, h - 4, GFX_ON);
}

static const char *stage_text(uint8_t stage)
{
    switch (stage) {
    case BEAM_DISCOVERING: return "Looking for the PDA";
    case BEAM_CONNECTING: return "Connecting";
    case BEAM_QUERYING: return "Looking up OBEX";
    case BEAM_OPENING: return "Opening";
    case BEAM_SENDING: return "Sending";
    case BEAM_CLOSING: return "Finishing";
    default: return "Starting";
    }
}

// The IR link's speed in bps, "" with no link.
static void fmt_link(char *out, size_t size, const uistate *us)
{
    out[0] = 0;
    if (us->linked) {
        snprintf(out, size, "%lu", (unsigned long)us->baud);
    }
}

// A beam out or in: icon and name, a bar, rate, IR speed and time left, how
// much and who to or from.
static void draw_transfer(const ui_view *v, bool out)
{
    const uistate *us = &v->us;
    const char *name = out ? (us->beaming ? us->beam_name : v->beam_file) : us->recv_name;
    uint32_t done = out ? us->beam_done : us->recv_bytes;
    uint32_t total = out ? us->beam_total : us->recv_total;
    char a[16], b[16], s[40], link[12];
    fmt_link(link, sizeof(link), us);
    int y = mid_y(41) + 1, by = y + 10, ly = y + 23, wy = y + 33;

    icon_text_centre(M, y, GFX_W - 2 * M, uidraw_file_icon(name), name, v->slide_ms);

    if (out && (!us->beaming || us->beam_stage != BEAM_SENDING)) {
        // Before the data: what it's doing.
        moving = true;
        draw_bar_busy(M, by, GFX_W - 2 * M, 9, v->ms);
        const char *what = !us->beaming ? "Starting"
                           : us->beam_slower ? "Trying again slower" : stage_text(us->beam_stage);
        if (link[0]) {
            snprintf(s, sizeof(s), "%s at %s", what, link);
            if (gfx_text_width(SF, s) <= GFX_W - 2 * M) {
                what = s;
            }
        }
        gfx_text_centre_in(0, ly, GFX_W, SF, what, GFX_ON);
    } else {
        if (total) {
            int pct = ui_percent(done, total);
            snprintf(s, sizeof(s), "%d%%", pct);
            int pw = gfx_text_width(SF, "100%") + 3;
            draw_bar(M, by, GFX_W - 2 * M - pw, 9, done, total);
            gfx_text_right(GFX_W - M, by + 1, SF, s, GFX_ON);
        } else {
            draw_bar_busy(M, by, GFX_W - 2 * M, 9, v->ms);
        }
        // The IR speed goes between the rate and the time left, which is
        // just the time then to make room.
        int l = M, r = GFX_W - M;
        if (v->rate_bps) {
            ui_fmt_rate(a, sizeof(a), v->rate_bps);
            l = gfx_text(M, ly, SF, a, GFX_ON) + 4;
        }
        int32_t eta = ui_eta(done, total, v->rate_bps);
        if (eta >= 0) {
            ui_fmt_secs(b, sizeof(b), eta);
            snprintf(s, sizeof(s), link[0] ? "%s" : "%s left", b);
            // A very long time left gives way to the speed.
            int w = gfx_text_width(SF, s);
            if (!link[0] || l + gfx_text_width(SF, link) + 4 + w <= r) {
                gfx_text_right(r, ly, SF, s, GFX_ON);
                r -= w + 4;
            }
        }
        if (link[0]) {
            gfx_text_centre_in(l, ly, r - l, SF, link, GFX_ON);
        }
    }

    // Size, and the PDA's name.
    ui_fmt_size(a, sizeof(a), done);
    if (total) {
        ui_fmt_size(b, sizeof(b), total);
        snprintf(s, sizeof(s), "%s of %s", a, b);
    } else {
        snprintf(s, sizeof(s), "%s", a);
    }
    int sw = gfx_text_width(SF, s);
    gfx_text_right(GFX_W - M, wy, SF, s, GFX_ON);
    text_icon(M, wy, out ? &icon_up : &icon_down);
    const char *who = us->peer[0] ? us->peer : out ? "PDA" : "a PDA";
    text_fit(M + 8, wy, GFX_W - 2 * M - 8 - sw - 4, who, GFX_ON);
}

static void draw_graph(const ui_view *v, int x, int y, int h)
{
    // 60 one-pixel columns two pixels apart, newest on the right, scaled to
    // the busiest second (at least 1 KB).
    gfx_hline(x, y + h - 1, 2 * UI_HIST_LEN - 1, GFX_ON);
    if (!v->hist) {
        return;
    }
    uint32_t max = ui_hist_max(v->hist);
    if (max < 1024) {
        max = 1024;
    }
    for (int age = 0; age < UI_HIST_LEN; age++) {
        uint32_t b = ui_hist_get(v->hist, age);
        int bh = (int)((uint64_t)b * (h - 1) / max);
        if (b && bh == 0) {
            bh = 1;
        }
        gfx_vline(x + 2 * (UI_HIST_LEN - 1 - age), y + h - 1 - bh, bh, GFX_ON);
    }
}

static void draw_call(const ui_view *v)
{
    const uistate *us = &v->us;
    char t[16], a[8], b[8], s[24];
    bool bbs = v->bbs_connected;
    const char *name = bbs ? v->bbs_name : us->peer[0] ? us->peer : "PDA";
    int y = mid_y(42) + 1;
    text_icon(M, y, bbs ? &icon_term : &icon_globe);
    ui_fmt_secs(t, sizeof(t), (int32_t)v->call_secs);
    int tw = gfx_text_width(SF, t);
    gfx_text_right(GFX_W - M, y, SF, t, GFX_ON);
    text_slide(M + 11, y, GFX_W - 2 * M - 11 - tw - 4, name, GFX_ON, v->slide_ms);
    // The IR speed under the name.
    char link[12];
    fmt_link(link, sizeof(link), us);
    if (link[0]) {
        snprintf(s, sizeof(s), "%s bps", link);
        gfx_text(M + 11, y + 9, SF, s, GFX_ON);
    }

    if (!bbs && !v->ppp_line) {
        // Dialled in, not online yet.
        draw_bar_busy(M, y + 19, GFX_W - 2 * M, 9, v->ms);
        gfx_text_centre_in(0, y + 31, GFX_W, SF, "Connecting", GFX_ON);
        return;
    }
    draw_graph(v, (GFX_W - (2 * UI_HIST_LEN - 1)) / 2, y + 18, 15);
    // To the PDA, from the PDA, and the last second.
    uint32_t down = bbs ? v->bbs_in : v->ppp_out;
    uint32_t up = bbs ? v->bbs_out : v->ppp_in;
    ui_fmt_size(a, sizeof(a), down);
    ui_fmt_size(b, sizeof(b), up);
    int sy = y + 34;
    text_icon(M, sy, &icon_down);
    int x = gfx_text(M + 7, sy, SF, a, GFX_ON) + 5;
    text_icon(x, sy, &icon_up);
    gfx_text(x + 7, sy, SF, b, GFX_ON);
    if (v->hist) {
        ui_fmt_rate(s, sizeof(s), ui_hist_get(v->hist, 0));
        gfx_text_right(GFX_W - M, sy, SF, s, GFX_ON);
    }
}

// A PDA syncing with the computer through Pollen.
static void draw_sync(const ui_view *v)
{
    const uistate *us = &v->us;
    int y = mid_y(37) + 1;
    int x = M + icon_ir_host.w + 3;
    text_icon(M, y, &icon_ir_host);
    text_slide(x, y, GFX_W - M - x, us->peer[0] ? us->peer : "PDA", GFX_ON, v->slide_ms);
    // The IR speed at the end of the bar.
    char link[12], t[20];
    fmt_link(link, sizeof(link), us);
    int w = GFX_W - 2 * M;
    if (link[0]) {
        snprintf(t, sizeof(t), "%s bps", link);
        gfx_text_right(GFX_W - M, y + 16, SF, t, GFX_ON);
        w -= gfx_text_width(SF, t) + 4;
    }
    draw_bar_busy(M, y + 15, w, 9, v->ms);
    gfx_text_centre_in(0, y + 28, GFX_W, SF, "Syncing with computer", GFX_ON);
}

// A computer has the IR in raw mode: Pollen's own IrDA is stopped.
static void draw_raw(const ui_view *v)
{
    char s[24];
    int y = mid_y(37) + 1;
    int x = M + icon_ir_host.w + 3;
    text_icon(M, y, &icon_ir_host);
    gfx_text(x, y, SF, "Computer has IR", GFX_ON);
    snprintf(s, sizeof(s), "Raw, %lu bps", (unsigned long)v->us.baud);
    gfx_text_centre_in(0, y + 16, GFX_W, HF, s, GFX_ON);
    gfx_text_centre_in(0, y + 28, GFX_W, SF, "Beam and dial-up off", GFX_ON);
}

// The clock with the day and date beside it, centred, and under it the Wi-Fi,
// or the PDA and IR speed while one is connected.
static void draw_idle(const ui_view *v)
{
    static const char *const days[7] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday",
                                        "Friday", "Saturday"};
    static const char *const mon[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    char clock[8], date[16], s[32];
    const struct tm *t = &v->now;
    const char *l1 = "Clock not", *l2 = "set yet";
    const gfx_font *f2 = SF;
    ui_fmt_clock(clock, sizeof(clock), t);
    if (t->tm_year >= 120 && t->tm_mon >= 0 && t->tm_mon < 12) {
        l1 = t->tm_wday >= 0 && t->tm_wday < 7 ? days[t->tm_wday] : "";
        snprintf(date, sizeof(date), "%s %d", mon[t->tm_mon], t->tm_mday);
        l2 = date;
        f2 = HF;
    }
    int cw = gfx_text_width(DF, clock);
    int w1 = gfx_text_width(SF, l1), w2 = gfx_text_width(f2, l2);
    int bw = cw + 6 + (w1 > w2 ? w1 : w2);
    bool off = v->wifi == WIFI_OFF, linked = v->us.linked;
    int y = mid_y(DF->height + 4 + (off && !linked ? 7 : 16));
    int x = (GFX_W - bw) / 2;
    gfx_text(x, y, DF, clock, GFX_ON);
    gfx_text(x + cw + 6, y + 1, SF, l1, GFX_ON);
    gfx_text(x + cw + 6, y + 10, f2, l2, GFX_ON);
    // The PDA or the Wi-Fi under it.
    y += DF->height + 4;
    if (linked) {
        text_centre(M, y, GFX_W - 2 * M, v->us.peer[0] ? v->us.peer : "PDA", v->slide_ms);
        snprintf(s, sizeof(s), "%lu bps", (unsigned long)v->us.baud);
        gfx_text_centre_in(0, y + 9, GFX_W, SF, s, GFX_ON);
    } else if (off) {
        gfx_text_centre_in(0, y, GFX_W, SF, "Wi-Fi off", GFX_ON);
    } else {
        text_centre(M, y, GFX_W - 2 * M, v->wifi_ssid, v->slide_ms);
        if (v->wifi == WIFI_UP && v->wifi_ip) {
            fmt_ip(s, sizeof(s), v->wifi_ip);
        } else {
            snprintf(s, sizeof(s), "joining");
        }
        gfx_text_centre_in(0, y + 9, GFX_W, SF, s, GFX_ON);
    }
}

// The QR code of the web pages for an address, kept until the address
// changes. Upper case, so it fits version 1 at 2 pixels a module.
static const qr_code *net_qr(uint32_t ip)
{
    static qr_code q;
    static uint32_t q_ip;
    if (q_ip != ip) {
        char s[16], url[32];
        fmt_ip(s, sizeof(s), ip);
        snprintf(url, sizeof(url), "HTTP://%s/", s);
        q_ip = qr_encode(&q, (const uint8_t *)url, strlen(url), QR_ECC_L, -1) ? ip : 0;
    }
    return q_ip ? &q : NULL;
}

// Full screen QR with a 4 module quiet zone, the address beside it if it
// fits, the two centred together.
static void draw_qr_full(const ui_view *v)
{
    const qr_code *q = net_qr(v->wifi_ip);
    if (!q) {
        return;
    }
    int side = gfx_qr_size(q, 2, 4);
    char ip[16];
    fmt_ip(ip, sizeof(ip), v->wifi_ip);
    int tw = gfx_text_width(SF, ip) + 2;
    if (side + tw > GFX_W) {
        tw = 0;
    }
    int x = (GFX_W - side - tw) / 2;
    if (tw) {
        gfx_text(x + side + 2, (GFX_H - 8) / 2, SF, ip, GFX_ON);
    }
    gfx_qr(x, (GFX_H - side) / 2, 2, 4, q);
}

// The web pages' QR code and, beside it, the network, address and name,
// centred together.
static void draw_net(const ui_view *v)
{
    char ip[20];
    static const char local[] = "pollen.local";
    if (v->wifi == WIFI_OFF) {
        head_centre(0, mid_y(HF->height), GFX_W, "Wi-Fi off");
        return;
    }
    if (v->wifi != WIFI_UP || !v->wifi_ip) {
        int y = mid_y(HF->height + 6 + 8);
        head_centre(0, y, GFX_W, "Joining");
        text_centre(M, y + HF->height + 6, GFX_W - 2 * M, v->wifi_ssid, v->slide_ms);
        return;
    }
    fmt_ip(ip, sizeof(ip), v->wifi_ip);
    const qr_code *qp = net_qr(v->wifi_ip);
    int side = 0, gap = 0, scale = 1;
    if (qp) {
        scale = gfx_qr_size(qp, 2, 1) <= AREA_H ? 2 : 1;
        side = gfx_qr_size(qp, scale, 1);
        gap = 4;
    }
    const gfx_icon *bars = icon_wifi[ui_signal_bars(v->wifi_rssi)];
    int tw = bars->w + 3 + gfx_text_width(SF, v->wifi_ssid);
    int w = gfx_text_width(SF, ip);
    tw = w > tw ? w : tw;
    w = gfx_text_width(SF, local);
    tw = w > tw ? w : tw;
    int room = GFX_W - side - gap - M;
    if (tw > room) {
        tw = room;
    }
    int x = (GFX_W - side - gap - tw) / 2;
    if (qp) {
        gfx_qr(x, AREA_Y + (AREA_H - side) / 2, scale, 1, qp);
    }
    x += side + gap;
    int y = mid_y(30);
    icon_text_centre(x, y, tw, bars, v->wifi_ssid, v->slide_ms);
    text_centre(x, y + 11, tw, ip, v->slide_ms);
    if (gfx_text_width(SF, local) <= tw) {
        gfx_text_centre_in(x, y + 22, tw, SF, local, GFX_ON);
    } else {
        text_fit(x, y + 22, tw, local, GFX_ON);
    }
}

// Free space and a bar, the file counts and who has the drive, centred.
static void draw_drive(const ui_view *v)
{
    char a[8], b[8], s[32], in[16], out[16];
    if (v->usb_owned && !v->usb_available) {
        int y = mid_y(HF->height + 6 + 8);
        head_centre(0, y, GFX_W, "Not formatted");
        gfx_text_centre_in(0, y + HF->height + 6, GFX_W, SF, "Format in Settings", GFX_ON);
        return;
    }
    int y = mid_y(40);
    if (v->free_kb != UINT32_MAX) {
        ui_fmt_size(a, sizeof(a), (uint64_t)v->free_kb * 1024);
        if (v->total_kb != UINT32_MAX && v->total_kb) {
            ui_fmt_size(b, sizeof(b), (uint64_t)v->total_kb * 1024);
            snprintf(s, sizeof(s), "%s free of %s", a, b);
            uint32_t used = v->total_kb > v->free_kb ? v->total_kb - v->free_kb : 0;
            draw_bar(M, y + 10, GFX_W - 2 * M, 8, used, v->total_kb);
        } else {
            snprintf(s, sizeof(s), "%s free", a);
        }
        text_centre(M, y, GFX_W - 2 * M, s, v->slide_ms);
    } else {
        gfx_text_centre_in(0, y, GFX_W, SF, "Free space not known", GFX_ON);
    }
    // File counts, from the last time Pollen had the drive.
    if (v->inbox_n >= 0) {
        snprintf(in, sizeof(in), "%d in", v->inbox_n);
    } else {
        snprintf(in, sizeof(in), "? in");
    }
    if (v->outbox_n >= 0) {
        snprintf(out, sizeof(out), "%d out", v->outbox_n);
    } else {
        snprintf(out, sizeof(out), "? out");
    }
    int cy = y + 22;
    int win = gfx_text_width(SF, in), wout = gfx_text_width(SF, out);
    int x = (GFX_W - (11 + win + 12 + 11 + wout)) / 2;
    text_icon(x, cy, &icon_inbox);
    gfx_text(x + 11, cy, SF, in, GFX_ON);
    x += 11 + win + 12;
    text_icon(x, cy, &icon_outbox);
    gfx_text(x + 11, cy, SF, out, GFX_ON);

    int dy = y + 33;
    if (v->usb_mode == USB_MODE_DRIVE) {
        // The flash drive and its free space.
        char fs[40];
        if (v->stick == USBHOST_MOUNTED && v->stick_free_kb != UINT32_MAX) {
            ui_fmt_size(a, sizeof(a), (uint64_t)v->stick_free_kb * 1024);
            snprintf(fs, sizeof(fs), "Drive: %s free", a);
        } else {
            snprintf(fs, sizeof(fs), "%s", v->stick == USBHOST_MOUNTED ? "Flash drive"
                     : v->stick == USBHOST_UNREADABLE ? "Can't read the drive"
                     : v->stick == USBHOST_MOUNTING ? "Reading the drive" : "No flash drive");
        }
        x = (GFX_W - 11 - gfx_text_width(SF, fs)) / 2;
        if (v->stick == USBHOST_MOUNTED) {
            text_icon(x, dy, &icon_stick);
        } else {
            icon_dim(x, dy - 1, &icon_stick);
        }
        gfx_text(x + 11, dy, SF, fs, GFX_ON);
        return;
    }
    const char *who = v->usb_host_has ? "Drive: computer" : !v->usb_host ? "Drive: unplugged"
                      : v->usb_owned ? "Drive: Pollen" : "Drive: switching";
    x = (GFX_W - 11 - gfx_text_width(SF, who)) / 2;
    if (v->usb_host_has) {
        text_icon(x, dy, &icon_computer);
    } else if (v->usb_host) {
        text_icon(x, dy, &icon_usb);
    } else {
        icon_dim(x, dy - 1, &icon_usb);
    }
    gfx_text(x + 11, dy, SF, who, GFX_ON);
}

static void draw_status(const ui_view *v)
{
    const uistate *us = &v->us;
    top_bar(v, NULL, "Send");
    // The press opens the inbox, the QR full screen on the network page, or
    // the flash drive on the storage page in Flash drive mode.
    status_strip(v, v->page == PAGE_NET && v->wifi_ip ? "press: QR"
                 : v->page == PAGE_DRIVE && v->usb_mode == USB_MODE_DRIVE ? "press: Drive"
                 : "press: Inbox");
    switch (v->page) {
    case PAGE_NET:
        draw_net(v);
        break;
    case PAGE_DRIVE:
        draw_drive(v);
        break;
    default:
        if (us->beaming) {
            draw_transfer(v, true);
        } else if (us->receiving) {
            draw_transfer(v, false);
        } else if (v->ir_raw) {
            draw_raw(v);
        } else if (us->syncing) {
            draw_sync(v);
        } else if (us->call_active) {
            draw_call(v);
        } else {
            draw_idle(v);
        }
        break;
    }
}

// --- Lists ---

static void draw_files(const ui_view *v)
{
    const ui_list *list = &v->list;
    bool inbox = v->scr == SCR_INBOX;
    char date[24];
    const char *title = inbox ? "Inbox" : "Outbox";
    if (inbox && v->nfiles) {
        // The date of the file under the highlight.
        static const char *const mon[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                            "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
        const struct tm *t = &v->sel_mtime;
        date[0] = 0;
        if (t->tm_year >= 120 && t->tm_mon >= 0 && t->tm_mon < 12) {
            snprintf(date, sizeof(date), "%s %d %d:%02d", mon[t->tm_mon], t->tm_mday, t->tm_hour,
                     t->tm_min);
        }
        if (date[0]) {
            title = date;
        }
    }
    // In Flash drive mode the press copies an inbox file to the drive.
    const char *hint = !v->nfiles ? NULL : !inbox ? "press: Beam"
                       : v->stick == USBHOST_MOUNTED ? "press: To drive" : NULL;
    frame(v, "Home", inbox ? "Send" : "Inbox", SETTINGS, inbox ? &icon_inbox : &icon_outbox,
          title, hint);
    if (v->nfiles == 0) {
        list_empty(inbox ? "Nothing in the inbox" : "Nothing in the outbox");
        return;
    }
    for (int i = 0; i < list->rows && list->top + i < v->nfiles; i++) {
        const ui_file *f = &v->files[list->top + i];
        char sz[8];
        ui_fmt_size(sz, sizeof(sz), f->size);
        bool sel = list->top + i == list->sel;
        list_row(v, i, sel, uidraw_file_icon(f->name), f->name, sz);
        if (sel) {
            highlight(i);
        }
    }
    scroll_bar(list);
}

static const int items_wifi[] = {SET_WIFI, SET_WEBPASS, SET_IRHOST, SET_IRKEY, SET_FORGET};
static const int items_dialup[] = {SET_PHONE, SET_TLS, SET_PLAIN, SET_PROXY, SET_PROXY_PICS, SET_PROXY_PICW,
                                   SET_PROXY_PAGE, SET_PROXY_WIKI};
static const int items_files[] = {SET_INBOX, SET_SAVETO, SET_USBMODE, SET_FORMAT};
static const int items_screen[] = {SET_CONTRAST, SET_SAVER, SET_SAVER_T, SET_TIMEOUT, SET_LED};
static const int items_clock[] = {SET_TZ, SET_DATE};

int ui_set_items(int group, const int **items)
{
    switch (group) {
    case SG_WIFI:
        *items = items_wifi;
        return sizeof(items_wifi) / sizeof(int);
    case SG_DIALUP:
        *items = items_dialup;
        return sizeof(items_dialup) / sizeof(int);
    case SG_FILES:
        *items = items_files;
        return sizeof(items_files) / sizeof(int);
    case SG_SCREEN:
        *items = items_screen;
        return sizeof(items_screen) / sizeof(int);
    case SG_CLOCK:
        *items = items_clock;
        return sizeof(items_clock) / sizeof(int);
    }
    *items = NULL;
    return 0;
}

static void group_text(const ui_view *v, int g, const char **label, char *value, size_t size)
{
    value[0] = 0;
    switch (g) {
    case SG_WIFI:
        *label = "Wi-Fi";
        copy_cut(value, size, v->saved_ssid[0] ? v->saved_ssid : "off");
        break;
    case SG_DIALUP:
        *label = "Dial-up";
        break;
    case SG_PAIRED:
        *label = "Paired devices";
        snprintf(value, size, "%d", v->ndev);
        break;
    case SG_FILES:
        *label = "Files";
        break;
    case SG_SCREEN:
        *label = "Screen";
        break;
    case SG_CLOCK:
        *label = "Clock";
        ui_fmt_clock(value, size, &v->now);
        break;
    default:
        *label = "About";
        break;
    }
}

static void setting_text(const ui_view *v, int item, const char **label, char *value, size_t size)
{
    value[0] = 0;
    switch (item) {
    case SET_INBOX:
        *label = "Open inbox";
        break;
    case SET_WIFI:
        *label = "Network";
        copy_cut(value, size, v->saved_ssid[0] ? v->saved_ssid : "off");
        break;
    case SET_FORGET:
        *label = "Forget Wi-Fi";
        break;
    case SET_TZ:
        *label = "Time zone";
        copy_cut(value, size, tz_short(v->tz));
        break;
    case SET_DATE:
        *label = "Date & time";
        ui_fmt_day(value, size, &v->now);
        break;
    case SET_WEBPASS:
        *label = "Web password";
        snprintf(value, size, "%s", v->webpass_on ? "set" : "off");
        break;
    case SET_PHONE:
        *label = "Phone book";
        break;
    case SET_IRHOST:
        *label = "IR host on Wi-Fi";
        snprintf(value, size, "%s", v->irhost_on ? "on" : "off");
        break;
    case SET_IRKEY:
        *label = "IR key";
        snprintf(value, size, "%s", v->irhost_making ? "making" : v->ir_key[0] ? v->ir_key : "none");
        break;
    case SET_TLS:
        *label = "TLS offload";
        snprintf(value, size, "%s", v->tls_on ? "on" : "off");
        break;
    case SET_PLAIN:
        *label = "Unsecured TLS1";
        snprintf(value, size, "%s", v->plain_on ? "on" : "off");
        break;
    case SET_PROXY:
        *label = "Web proxy";
        snprintf(value, size, "%s", v->proxy_on ? "on" : "off");
        break;
    case SET_PROXY_PICS:
        *label = "Pictures";
        snprintf(value, size, "%s", v->proxy_pics == 2 ? "colour" : v->proxy_pics == 1 ? "grey" : "off");
        break;
    case SET_PROXY_PICW:
        *label = "Picture width";
        snprintf(value, size, "%u", v->proxy_picw);
        break;
    case SET_PROXY_PAGE:
        *label = "Page size";
        snprintf(value, size, "%u KB", v->proxy_page_kb);
        break;
    case SET_PROXY_WIKI:
        *label = "Wikipedia mode";
        snprintf(value, size, "%s", v->proxy_wiki ? "on" : "off");
        break;
    case SET_SAVER:
        *label = "Screensaver";
        snprintf(value, size, "%s", saver_style_name(v->saver_style));
        break;
    case SET_SAVER_T:
        *label = "Saver after";
        ui_fmt_saver_after(value, size, v->saver_secs);
        break;
    case SET_TIMEOUT:
        *label = "Screen off";
        if (v->timeout_min) {
            snprintf(value, size, "%u min", v->timeout_min);
        } else {
            snprintf(value, size, "never");
        }
        break;
    case SET_CONTRAST:
        *label = "Contrast";
        snprintf(value, size, "%s", ui_contrast_name(v->contrast));
        break;
    case SET_LED:
        *label = "LED";
        snprintf(value, size, "%s", led_setting_name(v->led));
        break;
    case SET_USBMODE:
        *label = "USB mode";
        snprintf(value, size, "%s", v->usb_mode == USB_MODE_DRIVE ? "Drive" : "Computer");
        break;
    case SET_SAVETO:
        *label = "Save beams to";
        snprintf(value, size, "%s", save_to_name(v->save_to));
        break;
    case SET_FORMAT:
        *label = "Format storage";
        break;
    default:
        *label = "";
        break;
    }
}

// The list of groups, or the items in one.
static void draw_settings(const ui_view *v)
{
    const ui_list *list = &v->list;
    const int *items;
    int n = v->set_group == SG_NONE ? SG_COUNT : ui_set_items(v->set_group, &items);
    if (v->set_group == SG_NONE) {
        frame(v, "Home", "Send", NULL, NULL, "Settings", NULL);
    } else {
        const char *title;
        char dummy[8];
        group_text(v, v->set_group, &title, dummy, sizeof(dummy));
        frame(v, "Back", "Send", NULL, NULL, title, NULL);
    }
    for (int i = 0; i < list->rows && list->top + i < n; i++) {
        const char *label;
        char value[40];
        int item = list->top + i;
        if (v->set_group == SG_NONE) {
            group_text(v, item, &label, value, sizeof(value));
        } else {
            setting_text(v, items[item], &label, value, sizeof(value));
        }
        bool sel = item == list->sel;
        list_row(v, i, sel, NULL, label, value);
        if (sel) {
            highlight(i);
        }
    }
    scroll_bar(list);
}

static void draw_phonebook(const ui_view *v)
{
    const phonebook *book = v->book;
    const ui_list *list = &v->list;
    frame(v, "Home", "Send", SETTINGS, NULL, "Phone book", "press: Back");
    if (!book || book->count == 0) {
        list_empty("No numbers yet");
        return;
    }
    for (int i = 0; i < list->rows && list->top + i < book->count; i++) {
        const phonebook_entry *e = &book->e[list->top + i];
        bool sel = list->top + i == list->sel;
        list_row(v, i, sel, NULL, e->name, e->number);
        if (sel) {
            highlight(i);
        }
    }
    scroll_bar(list);
}

// Pair a device on top, then the paired ones.
static void draw_devices(const ui_view *v)
{
    const ui_list *list = &v->list;
    frame(v, "Back", "Send", SETTINGS, NULL, "Paired devices", list->sel == 0 ? "press: Pair" : "press: Remove");
    for (int i = 0; i < list->rows && list->top + i <= v->ndev; i++) {
        int item = list->top + i;
        bool sel = item == list->sel;
        list_row(v, i, sel, NULL, item == 0 ? "Pair a device" : v->devs[item - 1], NULL);
        if (sel) {
            highlight(i);
        }
    }
    scroll_bar(list);
}

// A new device's name and key, in big letters if they fit.
static void draw_pair_key(const ui_view *v)
{
    char title[PAIR_ID_MAX + 10];
    snprintf(title, sizeof(title), "Key for %s", v->pair_id);
    dialogue_header(NULL, title, NULL);
    bottom_bar(NULL, NULL, NULL, NULL, "press: Done");
    const gfx_font *f = HF;
    for (int i = 0; i < 2; i++) {
        if (gfx_text_width(HF, v->pair_key[i]) > GFX_W - 2) {
            f = SF;
        }
    }
    int gap = 3;
    int y = mid_y(2 * f->height + gap + 3 + 7);
    for (int i = 0; i < 2; i++) {
        gfx_text_centre_in(0, y + i * (f->height + gap), GFX_W, f, v->pair_key[i], GFX_ON);
    }
    text_centre(M, y + 2 * (f->height + gap) + 1, GFX_W - 2 * M, "Shown once", 0);
}

// The IR key in the title, the certificate's fingerprint below.
static void draw_ir_key(const ui_view *v)
{
    char title[24];
    snprintf(title, sizeof(title), "IR key %s", v->ir_key);
    dialogue_header(NULL, title, NULL);
    bottom_bar(NULL, NULL, NULL, "SHA-256", "press: Done");
    int y = mid_y(4 * ROW_H - 2);
    for (int i = 0; i < 4; i++) {
        gfx_text_centre_in(0, y + i * ROW_H, GFX_W, SF, v->ir_fp[i], GFX_ON);
    }
}

static void draw_info(const ui_view *v)
{
    char s[32], a[8], b[8];
    const uistate *us = &v->us;
    const ui_list *list = &v->list;
    frame(v, "Home", "Send", SETTINGS, NULL, "About", "press: Back");
    for (int i = 0; i < list->rows && list->top + i < UI_INFO_ROWS; i++) {
        const char *label = "";
        const uint8_t *mac = v->mac;
        switch (list->top + i) {
        case 0:
            label = "Version";
            copy_cut(s, sizeof(s), v->version);
            break;
        case 1:
            label = "Built";
            copy_cut(s, sizeof(s), v->built);
            break;
        case 2:
            label = "MAC";
            snprintf(s, sizeof(s), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2],
                     mac[3], mac[4], mac[5]);
            break;
        case 3:
            label = "Heap";
            ui_fmt_size(a, sizeof(a), v->heap_internal);
            ui_fmt_size(b, sizeof(b), v->heap_psram);
            snprintf(s, sizeof(s), "%s, PSRAM %s", a, b);
            break;
        case 4:
            label = "IR frames";
            snprintf(s, sizeof(s), "%lu", (unsigned long)us->frames_good);
            break;
        case 5:
            label = "Bad FCS";
            snprintf(s, sizeof(s), "%lu", (unsigned long)us->frames_bad_fcs);
            break;
        default:
            label = "Overrun/abort";
            snprintf(s, sizeof(s), "%lu/%lu", (unsigned long)us->frames_overrun,
                     (unsigned long)us->frames_aborted);
            break;
        }
        int y = row_y(i) + 1;
        int lw = gfx_text_width(SF, label);
        gfx_text(1, y, SF, label, GFX_ON);
        text_right_fit(LIST_W - 1, y, LIST_W - 2 - lw - 3, s, GFX_ON);
    }
    ui_list l = *list;
    l.count = UI_INFO_ROWS;
    scroll_bar(&l);
}

static void draw_wifi(const ui_view *v)
{
    const ui_list *list = &v->list;
    frame(v, "Back", "Send", SETTINGS, NULL, "Wi-Fi", NULL);
    if (v->scan_wait) {
        moving = true;
        gfx_draw_icon(GFX_W / 2 - 4, 18, icon_wifi[1 + v->ms / 300 % 4], GFX_ON);
        gfx_text_centre(GFX_W / 2, 32, SF, "Scanning", GFX_ON);
        return;
    }
    bool have_saved = v->saved_ssid[0] != 0;
    for (int i = 0; i < list->rows && list->top + i < v->nnets + 2; i++) {
        int item = list->top + i;
        bool sel = item == list->sel;
        if (item == v->nnets) {
            list_row(v, i, sel, NULL, "Scan again", NULL);
        } else if (item == v->nnets + 1) {
            list_row(v, i, sel, NULL, "Other network", NULL);
        } else {
            const wifi_net *n = &v->nets[item];
            int y = row_y(i);
            // The saved network has a tick, secured ones a lock.
            bool mine = have_saved && strcmp(v->saved_ssid, n->ssid) == 0;
            int right = LIST_W - 2;
            if (n->secured) {
                gfx_draw_icon(right - 7, y + 1, &icon_lock, GFX_ON);
                right -= 10;
            }
            if (mine) {
                gfx_draw_icon(right - 7, y, &icon_check, GFX_ON);
                right -= 10;
            }
            gfx_draw_icon(2, y, icon_wifi[ui_signal_bars(n->rssi)], GFX_ON);
            if (sel) {
                text_slide(13, y + 1, right - 13 - 2, n->ssid, GFX_ON, v->slide_ms);
            } else {
                text_fit(13, y + 1, right - 13 - 2, n->ssid, GFX_ON);
            }
        }
        if (sel) {
            highlight(i);
        }
    }
    scroll_bar(list);
}

// The time zones, the saved one ticked. A zone not in the list (set from
// the console or the web pages) shows first as Custom.
static void draw_tz(const ui_view *v)
{
    const ui_list *list = &v->list;
    frame(v, "Back", "Send", SETTINGS, NULL, "Time zone", NULL);
    int custom = tz_find(v->tz) < 0 ? 1 : 0;
    for (int i = 0; i < list->rows && list->top + i < tz_zone_count + custom; i++) {
        int item = list->top + i;
        bool sel = item == list->sel;
        int y = row_y(i);
        const char *name = custom && item == 0 ? "Custom" : tz_zones[item - custom].name;
        bool mine = (custom && item == 0) || strcmp(tz_zones[item - custom].posix, v->tz) == 0;
        int right = LIST_W - 2;
        if (mine) {
            gfx_draw_icon(right - 7, y, &icon_check, GFX_ON);
            right -= 10;
        }
        if (sel) {
            text_slide(2, y + 1, right - 2 - 2, name, GFX_ON, v->slide_ms);
        } else {
            text_fit(2, y + 1, right - 2 - 2, name, GFX_ON);
        }
        if (sel) {
            highlight(i);
        }
    }
    scroll_bar(list);
}

// Who to beam to: searching, then the PDAs found and a row to search again.
static void draw_pick(const ui_view *v)
{
    const uistate *us = &v->us;
    const ui_list *list = &v->list;
    frame(v, "Back", NULL, SETTINGS, NULL, "Beam to", NULL);
    if (v->pick_wait) {
        moving = true;
        int y = mid_y(34) + 1;
        icon_text_centre(M, y, GFX_W - 2 * M, uidraw_file_icon(v->beam_file), v->beam_file,
                         v->slide_ms);
        gfx_draw_icon((GFX_W - 12) / 2, y + 14, icon_ir_wave[v->ms / 250 % 3], GFX_ON);
        gfx_text_centre_in(0, y + 26, GFX_W, SF, "Looking for PDAs", GFX_ON);
        return;
    }
    int n = us->found_n;
    if (n == 0) {
        int y = mid_y(HF->height + 8 + ROW_H);
        head_centre(0, y, GFX_W, us->found_busy ? "IR is busy" : "No PDAs found");
        // One row, "Try again", lower down.
        y += HF->height + 8;
        int w = gfx_text_width(SF, "Try again") + 16;
        gfx_text_centre_in(0, y + 1, GFX_W, SF, "Try again", GFX_ON);
        gfx_round_fill((GFX_W - w) / 2, y, w, ROW_H, 2, GFX_XOR);
        return;
    }
    for (int i = 0; i < list->rows && list->top + i < n + 1; i++) {
        int item = list->top + i;
        bool sel = item == list->sel;
        if (item == n) {
            list_row(v, i, sel, NULL, "Search again", NULL);
        } else {
            const char *nick = us->found[item].nick[0] ? us->found[item].nick : "No name";
            // Two PDAs with the same name (Palm OS 4 ones all say "Palm III")
            // get the end of their IR address to tell them apart.
            bool same = false;
            for (int j = 0; j < n && !same; j++) {
                same = j != item && strcmp(us->found[j].nick, us->found[item].nick) == 0;
            }
            char tail[8];
            snprintf(tail, sizeof(tail), "%04lx", (unsigned long)(us->found[item].addr & 0xffff));
            list_row(v, i, sel, &icon_right, nick, same ? tail : NULL);
        }
        if (sel) {
            highlight(i);
        }
    }
    scroll_bar(list);
}

// --- Flash drive ---

// A folder on the flash drive: folders first, then files, or why there's
// nothing to show.
static void draw_drive_list(const ui_view *v)
{
    const ui_list *list = &v->list;
    bool root = !v->drive_dir[0];
    const char *title = root ? "Flash drive" : upath_last(v->drive_dir);
    const char *hint = NULL;
    // In a folder its name takes the hint's place.
    if (root && v->stick == USBHOST_MOUNTED && v->nfiles) {
        hint = v->files[list->sel].dir ? "press: Open" : "press: Pick";
    }
    frame(v, root ? "Home" : "Back", "Send", SETTINGS, &icon_stick, title, hint);
    if (v->stick != USBHOST_MOUNTED) {
        const char *a = "No flash drive", *b = "Plug one in";
        if (v->stick == USBHOST_UNREADABLE) {
            a = "Can't read it";
            b = "FAT32 or exFAT only";
        } else if (v->stick == USBHOST_MOUNTING) {
            a = "Reading the drive";
            b = "";
        } else if (v->stick == USBHOST_OFF) {
            a = "USB mode: Computer";
            b = "Change it in Settings";
        }
        int y = mid_y(b[0] ? HF->height + 6 + 7 : HF->height - 1);
        head_centre(0, y, GFX_W, a);
        if (b[0]) {
            gfx_text_centre_in(0, y + HF->height + 6, GFX_W, SF, b, GFX_ON);
        }
        return;
    }
    if (v->nfiles == 0) {
        list_empty("Empty folder");
        return;
    }
    for (int i = 0; i < list->rows && list->top + i < v->nfiles; i++) {
        const ui_file *f = &v->files[list->top + i];
        bool sel = list->top + i == list->sel;
        char sz[8] = "";
        if (!f->dir) {
            ui_fmt_size(sz, sizeof(sz), f->size);
        }
        list_row(v, i, sel, f->dir ? &icon_folder : uidraw_file_icon(f->name), f->name, sz);
        if (sel) {
            highlight(i);
        }
    }
    scroll_bar(list);
}

// A file on the drive: its name and size, then what to do with it.
static void draw_drive_file(const ui_view *v)
{
    static const char *const items[] = {"Beam", "Copy to outbox"};
    static const gfx_icon *const icons[] = {&icon_ir, &icon_outbox};
    frame(v, "Back", "Send", SETTINGS, NULL, NULL, "press: Pick");
    icon_text_centre(M, row_y(0) + 1, GFX_W - 2 * M, uidraw_file_icon(v->beam_file), v->beam_file,
                     v->slide_ms);
    char sz[8], s[24];
    ui_fmt_size(sz, sizeof(sz), v->beam_size);
    snprintf(s, sizeof(s), "%s on the drive", sz);
    gfx_text_centre_in(0, row_y(1) + 2, GFX_W, SF, s, GFX_ON);
    for (int i = 0; i < 2; i++) {
        bool sel = i == v->list.sel;
        list_row(v, i + 3, sel, icons[i], items[i], NULL);
        if (sel) {
            highlight(i + 3);
        }
    }
}

// --- Beam ---

static void draw_beam(const ui_view *v)
{
    frame(v, "Home", "Send", SETTINGS, NULL, "Beaming", NULL);
    draw_transfer(v, true);
}

// --- Dialogues ---

// Yes on the bottom right (or the press), No on the top left.
static void draw_confirm(const ui_view *v)
{
    static const char *const words[][2] = {
        [ACT_CANCEL_BEAM] = {"Stop the beam?", ""},
        [ACT_HANG_UP] = {"Hang up?", "The PDA goes offline."},
        [ACT_FORGET_WIFI] = {"Forget Wi-Fi?", "Pollen stops joining it."},
        [ACT_FORMAT] = {"Format storage?", "Erases every file."},
        [ACT_FORMAT_SURE] = {"Really erase?", "Inbox and outbox go."},
        [ACT_DISCARD_TEXT] = {"Throw it away?", "What you typed goes."},
        [ACT_USB_MODE] = {"Restart now?", ""},
        [ACT_FORGET_DEVICE] = {"Remove device?", ""},
        [ACT_TAKE_BACK] = {"Take the IR back?", "The computer loses it."},
    };
    // The last format confirm takes the encoder press only.
    bool press_only = v->confirm_act == ACT_FORMAT_SURE;
    dialogue_header("No", NULL, NULL);
    bottom_bar(NULL, press_only ? NULL : "Yes", NULL, NULL, "press: Yes");
    const char *a = words[v->confirm_act][0], *b = words[v->confirm_act][1];
    if (v->confirm_act == ACT_USB_MODE) {
        b = v->usb_mode_next == USB_MODE_DRIVE ? "USB mode: Drive" : "USB mode: Computer";
    } else if (v->confirm_act == ACT_FORGET_DEVICE) {
        b = v->confirm_name;
    }
    int h = b[0] ? HF->height + 6 + 7 : HF->height - 1;
    int y = mid_y(h);
    head_centre(0, y, GFX_W, a);
    if (b[0]) {
        text_centre(M, y + HF->height + 6, GFX_W - 2 * M, b, 0);
    }
}

static void draw_text(const ui_view *v)
{
    char s[UI_TEXT_MAX + 2], n[8];
    const ui_text *entry = v->entry;
    dialogue_header("Cancel", v->entry_web ? "Web password" : v->entry_ssid ? "Network" : "Password",
                    "Done");
    snprintf(n, sizeof(n), "%d", entry->len);
    int nw = gfx_text_width(SF, n);
    gfx_text_right(GFX_W - 1, 11, SF, n, GFX_ON);
    const char *ctx = v->entry_web ? "User: pollen" : v->entry_ssid ? "Hidden network name" : v->join_ssid;
    text_fit(1, 11, GFX_W - nw - 6, ctx, GFX_ON);

    // The text so far, its end showing, with a cursor.
    gfx_round_rect(0, 20, GFX_W, 12, 2, GFX_ON);
    ui_text_view(entry, s, sizeof(s), 19);
    int x = gfx_text(3, 22, SF, s, GFX_ON);
    gfx_hline(x, 29, 5, GFX_ON);

    // The wheel of characters: the one a press adds in a box, its
    // neighbours either side.
    ui_text t = *entry;
    int len = 0;
    do {
        ui_text_turn(&t, 1);
        len++;
    } while (t.pos != entry->pos && len < 100);
    int side = (len - 1) / 2;
    if (side > 6) {
        side = 6;
    }
    char ch = ui_text_char(entry);
    int cx = GFX_W / 2;
    gfx_round_fill(cx - 7, 34, 15, 17, 3, GFX_ON);
    if (ch == ' ') {
        gfx_hline(cx - 3, 46, 7, GFX_OFF);
        gfx_vline(cx - 3, 44, 2, GFX_OFF);
        gfx_vline(cx + 3, 44, 2, GFX_OFF);
    } else {
        char c1[2] = {ch, 0};
        gfx_text_centre(cx + 1, 37, HF, c1, GFX_OFF);
    }
    for (int k = 1; k <= side; k++) {
        for (int dir = -1; dir <= 1; dir += 2) {
            t = *entry;
            ui_text_turn(&t, dir * k);
            char c = ui_text_char(&t);
            int px = cx + dir * (4 + 8 * k) - 2;
            if (c == ' ') {
                gfx_hline(px, 44, 5, GFX_ON);
            } else {
                char c1[2] = {c, 0};
                gfx_text(px, 39, SF, c1, GFX_ON);
            }
        }
    }
    bottom_bar("Del", ui_charset_name((entry->set + 1) % UI_SETS), NULL, NULL, NULL);
}

// Fields in a row in the heading font, centred, the one under the cursor
// (cur, or -1) inverted. parts alternate fields and separators.
static void dt_row(int y, const char *const *parts, int n, int cur)
{
    int w = 0;
    for (int i = 0; i < n; i++) {
        w += gfx_text_width(HF, parts[i]);
    }
    int x = (GFX_W - w) / 2;
    for (int i = 0; i < n; i++) {
        int pw = gfx_text_width(HF, parts[i]);
        gfx_text(x, y, HF, parts[i], GFX_ON);
        if (i % 2 == 0 && i / 2 == cur) {
            gfx_round_fill(x - 2, y - 1, pw + 3, 14, 2, GFX_XOR);
        }
        x += pw;
    }
}

// Setting the clock: the date, then the time, then the zone they're in.
static void draw_date(const ui_view *v)
{
    char y[8], mo[4], d[4], h[4], mi[4];
    const ui_dt *dt = &v->dt;
    dialogue_header("Back", "Date & time", "Done");
    snprintf(y, sizeof(y), "%04d", dt->year);
    snprintf(mo, sizeof(mo), "%02d", dt->month);
    snprintf(d, sizeof(d), "%02d", dt->day);
    snprintf(h, sizeof(h), "%02d", dt->hour);
    snprintf(mi, sizeof(mi), "%02d", dt->minute);
    const char *date[] = {y, " - ", mo, " - ", d};
    const char *time[] = {h, " : ", mi};
    dt_row(13, date, 5, dt->field <= UI_DT_DAY ? dt->field : -1);
    dt_row(28, time, 3, dt->field >= UI_DT_HOUR ? dt->field - UI_DT_HOUR : -1);
    int z = tz_find(v->tz);
    char s[TZ_MAX + 10];
    if (z < 0) {
        snprintf(s, sizeof(s), "Custom: %s", v->tz);
    } else {
        snprintf(s, sizeof(s), "%s time", tz_zones[z].name);
    }
    text_centre(M, 44, GFX_W - 2 * M, s, v->slide_ms);
    bottom_bar(SETTINGS, cancel_label(v), NULL, NULL, "press: next");
}

static void draw_join(const ui_view *v)
{
    char s[24];
    const char *hint = NULL;
    int y;
    dialogue_header("Back", "Wi-Fi", "Send");
    switch (v->join_st) {
    case JOIN_WAIT:
        moving = true;
        y = mid_y(HF->height + 4 + 8 + 5 + 9);
        head_centre(0, y, GFX_W, "Connecting");
        snprintf(s, sizeof(s), "%lu s", (unsigned long)v->join_secs);
        name_value_centre(y + HF->height + 4, v->join_ssid, s, v->slide_ms);
        draw_bar_busy(M, y + HF->height + 17, GFX_W - 2 * M, 9, v->ms);
        break;
    case JOIN_UP: {
        y = mid_y(HF->height + 4 + 8 + 2 + 8);
        int cw = icon_check.w + 4 + gfx_text_width(HF, "Connected");
        int x = (GFX_W - cw) / 2;
        gfx_draw_icon(x, y + 2, &icon_check, GFX_ON);
        gfx_text(x + icon_check.w + 4, y, HF, "Connected", GFX_ON);
        text_centre(M, y + HF->height + 4, GFX_W - 2 * M, v->join_ssid, v->slide_ms);
        fmt_ip(s, sizeof(s), v->wifi_ip);
        gfx_text_centre_in(0, y + HF->height + 14, GFX_W, SF, s, GFX_ON);
        hint = "press: Home";
        break;
    }
    case JOIN_FAILED:
        y = mid_y(HF->height + 4 + 8);
        head_centre(0, y, GFX_W,
                    v->join_fail == WIFI_FAIL_PASSWORD ? "Wrong password"
                    : v->join_fail == WIFI_FAIL_NOT_FOUND ? "Not found"
                    : v->join_fail == WIFI_FAIL_TIMEOUT ? "No answer"
                    : "Couldn't connect");
        name_value_centre(y + HF->height + 4, v->join_ssid,
                          v->join_fail == WIFI_FAIL_TIMEOUT ? "20 s" : NULL, v->slide_ms);
        hint = "press: try again";
        break;
    }
    bottom_bar(SETTINGS, cancel_label(v), NULL, NULL, hint);
}

// --- Pop-up note ---

// A box over the body with an icon and up to two lines, centred together.
static void draw_note(const ui_view *v)
{
    char l1[24], l2[24];
    ui_note_kind kind = ui_note_kind_of(v->note);
    const gfx_icon *icon = kind == UI_NOTE_OK ? &icon_check : kind == UI_NOTE_FAIL ? &icon_cross
                           : NULL;
    if (strncmp(v->note, "Drive:", 6) == 0 || strncmp(v->note, "Getting the drive", 17) == 0) {
        icon = &icon_computer;
    }
    int h = 32, x = 6, w = GFX_W - 12, y = mid_y(h);
    int iw = icon ? icon->w + 3 : 0;
    int cols = (w - 12 - iw) / 6;
    int lines = ui_wrap2(v->note, cols, l1, l2, sizeof(l1));
    int tw = gfx_text_width(SF, l1);
    if (lines > 1 && gfx_text_width(SF, l2) > tw) {
        tw = gfx_text_width(SF, l2);
    }
    int gx = x + (w - iw - tw) / 2;
    // The body cleared (the bars stay), then a two pixel frame.
    gfx_fill(0, AREA_Y, GFX_W, AREA_H, GFX_OFF);
    gfx_round_rect(x, y, w, h, 3, GFX_ON);
    gfx_round_rect(x + 1, y + 1, w - 2, h - 2, 2, GFX_ON);
    if (icon) {
        gfx_draw_icon(gx, y + (h - 8) / 2, icon, GFX_ON);
    }
    if (lines <= 1) {
        gfx_text_centre_in(gx + iw, y + 12, tw, SF, l1, GFX_ON);
    } else {
        gfx_text_centre_in(gx + iw, y + 7, tw, SF, l1, GFX_ON);
        gfx_text_centre_in(gx + iw, y + 17, tw, SF, l2, GFX_ON);
    }
}

bool uidraw(const ui_view *v)
{
    moving = false;
    gfx_unclip();
    gfx_clear();
    if (v->saver) {
        unsigned ev = 0;
        if (v->us.beaming || v->us.receiving) {
            ev |= SAVER_EV_BEAM;
        }
        if (v->us.call_active) {
            ev |= v->bbs_connected ? SAVER_EV_BBS : SAVER_EV_CALL;
        }
        if (v->unread) {
            ev |= SAVER_EV_UNREAD;
        }
        saver_draw(v->saver, &v->now, ev);
        return true;
    }
    if (v->qr_full) {
        draw_qr_full(v);
        return moving;
    }
    switch (v->scr) {
    case SCR_STATUS: draw_status(v); break;
    case SCR_INBOX:
    case SCR_OUTBOX: draw_files(v); break;
    case SCR_SETTINGS: draw_settings(v); break;
    case SCR_INFO: draw_info(v); break;
    case SCR_PHONE: draw_phonebook(v); break;
    case SCR_BEAM: draw_beam(v); break;
    case SCR_CONFIRM: draw_confirm(v); break;
    case SCR_WIFI: draw_wifi(v); break;
    case SCR_TEXT: draw_text(v); break;
    case SCR_JOIN: draw_join(v); break;
    case SCR_PICK: draw_pick(v); break;
    case SCR_DATE: draw_date(v); break;
    case SCR_TZ: draw_tz(v); break;
    case SCR_DRIVE: draw_drive_list(v); break;
    case SCR_DRIVE_FILE: draw_drive_file(v); break;
    case SCR_DEVICES: draw_devices(v); break;
    case SCR_PAIR_KEY: draw_pair_key(v); break;
    case SCR_IR_KEY: draw_ir_key(v); break;
    }
    if (v->note_on) {
        draw_note(v);
    }
    return moving;
}
