// SPDX-License-Identifier: GPL-3.0-or-later
// Renders the screens to PNG on the PC, with the device's own drawing code
// (gfx.c, uidraw.c, uimodel.c). Each scenario fills a ui_view the way ui.c
// would; the PNGs are 4x with a bezel, plus sheet.png with all of them.
//   make -C firmware/s3/preview [OUT=dir]
#include <dirent.h>
#include <errno.h>
#include <png.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "beam.h"
#include "gfx.h"
#include "gfx_icons.h"
#include "qr.h"
#include "saver.h"
#include "uidraw.h"
#include "tzlist.h"

#define SCALE 4
#define BEZEL 10
#define IMG_W (GFX_W * SCALE + 2 * BEZEL)
#define IMG_H (GFX_H * SCALE + 2 * BEZEL)

// Colours, RGB.
static const uint8_t lit[3] = { 0xA8, 0xF0, 0xFF };
static const uint8_t dark[3] = { 0x07, 0x09, 0x0C };
static const uint8_t bezel[3] = { 0x1C, 0x1E, 0x22 };
static const uint8_t edge[3] = { 0x3A, 0x3E, 0x46 };
static const uint8_t sheet_bg[3] = { 0x30, 0x33, 0x38 };
static const uint8_t label[3] = { 0xD0, 0xD4, 0xDA };

typedef struct {
    int w, h;
    uint8_t *rgb;
} image;

static image img_new(int w, int h, const uint8_t c[3])
{
    image im = { w, h, malloc((size_t)w * h * 3) };
    if (!im.rgb) {
        perror("malloc");
        exit(1);
    }
    for (int i = 0; i < w * h; i++) {
        memcpy(im.rgb + i * 3, c, 3);
    }
    return im;
}

static void put(image *im, int x, int y, const uint8_t c[3])
{
    if (x >= 0 && y >= 0 && x < im->w && y < im->h) {
        memcpy(im->rgb + ((size_t)y * im->w + x) * 3, c, 3);
    }
}

static void fill(image *im, int x, int y, int w, int h, const uint8_t c[3])
{
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            put(im, x + i, y + j, c);
        }
    }
}

// gfx_fb as the OLED: lit pixels on near-black inside a thin bezel.
static image render_screen(void)
{
    image im = img_new(IMG_W, IMG_H, bezel);
    fill(&im, 0, 0, IMG_W, 1, edge);
    fill(&im, 0, IMG_H - 1, IMG_W, 1, edge);
    fill(&im, 0, 0, 1, IMG_H, edge);
    fill(&im, IMG_W - 1, 0, 1, IMG_H, edge);
    for (int y = 0; y < GFX_H; y++) {
        for (int x = 0; x < GFX_W; x++) {
            fill(&im, BEZEL + x * SCALE, BEZEL + y * SCALE, SCALE, SCALE,
                 gfx_get(x, y) ? lit : dark);
        }
    }
    return im;
}

static void blit(image *dst, const image *src, int x, int y)
{
    for (int j = 0; j < src->h; j++) {
        for (int i = 0; i < src->w; i++) {
            put(dst, x + i, y + j, src->rgb + ((size_t)j * src->w + i) * 3);
        }
    }
}

static int write_png(const char *path, const image *im)
{
    FILE *f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "%s: %s\n", path, strerror(errno));
        return -1;
    }
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    png_infop info = png_create_info_struct(png);
    if (setjmp(png_jmpbuf(png))) {
        fclose(f);
        return -1;
    }
    png_init_io(png, f);
    png_set_IHDR(png, info, (png_uint_32)im->w, (png_uint_32)im->h, 8, PNG_COLOR_TYPE_RGB,
                 PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);
    for (int y = 0; y < im->h; y++) {
        png_write_row(png, im->rgb + (size_t)y * im->w * 3);
    }
    png_write_end(png, NULL);
    png_destroy_write_struct(&png, &info);
    fclose(f);
    return 0;
}

// --- Sample data (made up) ---

static const ui_file outbox_files[12] = {
    { "AvantGo.prc", 412300, 0, false },     { "Bejeweled.prc", 53248, 0, false },
    { "Bird.pdb", 2100, 0, false },          { "CityTime.prc", 188000, 0, false },
    { "DateBk5.prc", 702000, 0, false },     { "Dopewars.prc", 41000, 0, false },
    { "Kyle's Quest.prc", 97000, 0, false }, { "Mapopolis Springfield.pdb", 3900000, 0, false },
    { "Notes from June.txt", 840, 0, false },{ "PalmReader.prc", 260000, 0, false },
    { "Space Trader.prc", 155000, 0, false },{ "Vexed.prc", 61000, 0, false },
};

static const ui_file inbox_files[5] = {
    { "memo.txt", 312, 0, false },
    { "Jo Example.vcf", 418, 0, false },
    { "Shopping list.txt", 96, 0, false },
    { "TealPaint.prc", 120000, 0, false },
    { "Expense.pdb", 8200, 0, false },
};

static const wifi_net nets[6] = {
    { "Maple Street", -48, true },
    { "TELUS2048", -61, true },
    { "Cafe Guest", -67, false },
    { "SHAW-5G-A1", -72, true },
    { "printer-setup", -80, false },
    { "neighbour", -88, true },
};

static phonebook book;
static ui_hist hist;

static struct tm clock_at(int h, int m)
{
    struct tm t;
    memset(&t, 0, sizeof(t));
    t.tm_year = 2026 - 1900;
    t.tm_mon = 11;
    t.tm_mday = 10;
    t.tm_wday = 4;
    t.tm_hour = h;
    t.tm_min = m;
    return t;
}

static uint32_t ip4(int a, int b, int c, int d)
{
    return (uint32_t)a | (uint32_t)b << 8 | (uint32_t)c << 16 | (uint32_t)d << 24;
}

// The top bar's state for every screen: Wi-Fi up, a computer on USB.
static void base(ui_view *v, screen_id scr)
{
    memset(v, 0, sizeof(*v));
    v->scr = scr;
    v->now = clock_at(14, 3);
    v->wifi = WIFI_UP;
    snprintf(v->wifi_ssid, sizeof(v->wifi_ssid), "Maple Street");
    v->wifi_ip = ip4(192, 168, 1, 57);
    v->wifi_rssi = -58;
    v->usb_host = v->usb_host_has = true;
    v->free_kb = 1460;
    v->total_kb = 11980;
    v->inbox_n = 5;
    v->outbox_n = 12;
    v->ms = 1000;
    snprintf(v->us.last, sizeof(v->us.last), "Got memo.txt");
}

// --- Scenarios ---

static void sc_status_idle(ui_view *v)
{
    base(v, SCR_STATUS);
}

static void sc_status_wifi_off(ui_view *v)
{
    base(v, SCR_STATUS);
    v->wifi = WIFI_OFF;
    v->wifi_ssid[0] = 0;
    v->wifi_ip = 0;
    v->usb_host = v->usb_host_has = false;
    v->usb_owned = v->usb_available = true;
}

static void sc_home_net(ui_view *v)
{
    base(v, SCR_STATUS);
    v->page = PAGE_NET;
}

static void sc_qr_full(ui_view *v)
{
    base(v, SCR_STATUS);
    v->page = PAGE_NET;
    v->qr_full = true;
}

static void sc_home_drive(ui_view *v)
{
    base(v, SCR_STATUS);
    v->page = PAGE_DRIVE;
}

static void beam_state(ui_view *v)
{
    v->beam_my_id = 3;
    v->us.beaming = true;
    v->us.beam_id = 3;
    v->us.beam_stage = BEAM_SENDING;
    snprintf(v->us.beam_name, sizeof(v->us.beam_name), "Bejeweled.prc");
    v->us.beam_total = 53248;
    v->us.beam_done = 21504;
    v->us.beam_done_id = 2;
    v->us.linked = true;
    v->us.baud = 115200;
    snprintf(v->us.peer, sizeof(v->us.peer), "Jo's Palm");
    v->ir_moving = true;
    v->rate_bps = 9830;
}

static void sc_beaming(ui_view *v)
{
    base(v, SCR_BEAM);
    snprintf(v->beam_file, sizeof(v->beam_file), "Bejeweled.prc");
    beam_state(v);
}

static void sc_home_beaming(ui_view *v)
{
    base(v, SCR_STATUS);
    beam_state(v);
}

// A computer has claimed the IR (docs/ir-host.md).
static void sc_home_irhost(ui_view *v)
{
    base(v, SCR_STATUS);
    v->ir_host = true;
    v->usb_host = true;
    v->usb_host_has = true;
}

// A PDA syncing with the computer.
static void sc_home_sync(ui_view *v)
{
    sc_home_irhost(v);
    v->us.linked = true;
    v->us.baud = 115200;
    v->us.syncing = true;
    snprintf(v->us.peer, sizeof(v->us.peer), "Jo's Palm");
}

// A computer has the IR in raw mode.
static void sc_home_raw(ui_view *v)
{
    sc_home_irhost(v);
    v->ir_raw = true;
    v->us.baud = 115200;
}

// A PDA connected with nothing under way yet.
static void sc_home_linked(ui_view *v)
{
    base(v, SCR_STATUS);
    v->us.linked = true;
    v->us.baud = 57600;
    snprintf(v->us.peer, sizeof(v->us.peer), "Jo's Palm");
}

static void sc_receiving(ui_view *v)
{
    base(v, SCR_STATUS);
    v->us.linked = true;
    v->us.baud = 115200;
    snprintf(v->us.peer, sizeof(v->us.peer), "Jo's Palm");
    v->us.receiving = true;
    snprintf(v->us.recv_name, sizeof(v->us.recv_name), "Kyle's Quest II - The Return.prc");
    v->us.recv_bytes = 61440;
    v->us.recv_total = 97000;
    v->rate_bps = 11200;
    v->ir_moving = true;
    v->slide_ms = 2400;
}

static void sc_call(ui_view *v)
{
    base(v, SCR_STATUS);
    v->us.linked = true;
    v->us.baud = 115200;
    snprintf(v->us.peer, sizeof(v->us.peer), "Jo's Palm");
    v->us.call_active = true;
    v->ppp_line = true;
    v->ppp_in = 18734;
    v->ppp_out = 412880;
    v->call_secs = 754;
    v->ir_moving = true;
    // A page load or two, then a download.
    ui_hist_reset(&hist);
    uint32_t total = 0;
    ui_hist_tick(&hist, total);
    for (int i = 0; i < 60; i++) {
        uint32_t b = i < 8 ? 0 : i < 14 ? 3000 + 900 * (uint32_t)(i % 3) : i < 22 ? 200 * (uint32_t)(i & 1)
                     : i < 30 ? 5200 + 1500 * (uint32_t)(i % 4) : i < 40 ? 400 * (uint32_t)(i % 2)
                     : 9000 + 1300 * (uint32_t)(i % 5);
        total += b;
        ui_hist_tick(&hist, total);
    }
    v->hist = &hist;
}

static void sc_bbs(ui_view *v)
{
    sc_call(v);
    v->ppp_line = false;
    v->bbs_connected = true;
    snprintf(v->bbs_name, sizeof(v->bbs_name), "Night Owl BBS");
    v->bbs_in = 96000;
    v->bbs_out = 1200;
}

static void sc_outbox(ui_view *v)
{
    base(v, SCR_OUTBOX);
    v->files = outbox_files;
    v->nfiles = 12;
    ui_list_init(&v->list, 12, UI_LIST_ROWS);
    ui_list_move(&v->list, 7);
    v->slide_ms = 2600;
}

static void sc_inbox(ui_view *v)
{
    base(v, SCR_INBOX);
    v->files = inbox_files;
    v->nfiles = 5;
    ui_list_init(&v->list, 5, UI_LIST_ROWS);
    ui_list_move(&v->list, 1);
    v->sel_mtime = clock_at(9, 41);
}

static void sc_pick_wait(ui_view *v)
{
    base(v, SCR_PICK);
    snprintf(v->beam_file, sizeof(v->beam_file), "Vexed.prc");
    v->pick_wait = true;
}

static void sc_pick_list(ui_view *v)
{
    base(v, SCR_PICK);
    snprintf(v->beam_file, sizeof(v->beam_file), "Vexed.prc");
    static const char *nicks[] = { "Jo's Palm", "Palm III", "Palm III" };
    static const uint32_t addrs[] = { 0x048958a8, 0x7d3e1c0f, 0x2b90a4e6 };
    for (int i = 0; i < 3; i++) {
        v->us.found[i].addr = addrs[i];
        snprintf(v->us.found[i].nick, sizeof(v->us.found[i].nick), "%s", nicks[i]);
    }
    v->us.found_n = 3;
    ui_list_init(&v->list, 4, UI_LIST_ROWS);
}

static void sc_pick_none(ui_view *v)
{
    base(v, SCR_PICK);
    snprintf(v->beam_file, sizeof(v->beam_file), "Vexed.prc");
    ui_list_init(&v->list, 1, UI_LIST_ROWS);
}

static void sc_note(ui_view *v)
{
    base(v, SCR_STATUS);
    v->note_on = true;
    snprintf(v->note, sizeof(v->note), "Got Shopping list.txt");
}

static void sc_note_drive(ui_view *v)
{
    base(v, SCR_STATUS);
    v->note_on = true;
    snprintf(v->note, sizeof(v->note), "Drive: computer");
}

static void sc_note_fail(ui_view *v)
{
    base(v, SCR_OUTBOX);
    v->files = outbox_files;
    v->nfiles = 12;
    ui_list_init(&v->list, 12, UI_LIST_ROWS);
    v->note_on = true;
    snprintf(v->note, sizeof(v->note), "Beam failed: no PDA found");
}

static void settings_data(ui_view *v)
{
    snprintf(v->saved_ssid, sizeof(v->saved_ssid), "Maple Street");
    snprintf(v->tz, sizeof(v->tz), "MST7");
    v->webpass_on = true;
    v->timeout_min = 2;
    v->saver_secs = UI_SAVER_AFTER_DEFAULT;
    v->contrast = 2;
    v->led = 1;
    v->ndev = 2;
    v->proxy_pics = 1;
    v->proxy_picw = 160;
    v->proxy_page_kb = 30;
    v->proxy_wiki = true;
}

// The list of groups.
static void sc_settings(ui_view *v)
{
    base(v, SCR_SETTINGS);
    settings_data(v);
    v->set_group = SG_NONE;
    ui_list_init(&v->list, SG_COUNT, UI_LIST_ROWS);
    ui_list_move(&v->list, 1);
}

// A group's rows, with row sel highlighted.
static void group(ui_view *v, int g, int sel)
{
    const int *items;
    base(v, SCR_SETTINGS);
    settings_data(v);
    v->set_group = g;
    ui_list_init(&v->list, ui_set_items(g, &items), UI_LIST_ROWS);
    ui_list_move(&v->list, sel);
}

static void sc_settings_wifi(ui_view *v)
{
    group(v, SG_WIFI, 0);
}

// IR host on Wi-Fi on, with its key.
static void sc_settings_irhost(ui_view *v)
{
    group(v, SG_WIFI, 3);
    v->irhost_on = true;
    snprintf(v->ir_key, sizeof(v->ir_key), "K7QW3RMX");
}

// A made-up key and fingerprint.
static void sc_ir_key(ui_view *v)
{
    base(v, SCR_IR_KEY);
    snprintf(v->ir_key, sizeof(v->ir_key), "K7QW3RMX");
    static const char *fp[4] = {"0A1B 2C3D 4E5F 7081", "92A3 B4C5 D6E7 F809", "1A2B 3C4D 5E6F 8091",
                                "A2B3 C4D5 E6F7 0819"};
    for (int i = 0; i < 4; i++) {
        snprintf(v->ir_fp[i], sizeof(v->ir_fp[i]), "%s", fp[i]);
    }
}

static void sc_settings_dialup(ui_view *v)
{
    group(v, SG_DIALUP, 1);
    v->tls_on = true;
}

// The web proxy rows, scrolled down.
static void sc_settings_proxy(ui_view *v)
{
    group(v, SG_DIALUP, 6);
    v->tls_on = true;
    v->proxy_on = true;
    v->proxy_pics = 2;
}

static void sc_settings_files(ui_view *v)
{
    group(v, SG_FILES, 0);
}

static void sc_settings_screen(ui_view *v)
{
    group(v, SG_SCREEN, 4);
}

static void sc_settings_clock(ui_view *v)
{
    group(v, SG_CLOCK, 0);
}

static char devs[3][PAIR_ID_MAX + 1] = {"dana-1", "dana-2", "office-dana"};

// Pair a device on top, then three devices.
static void sc_devices_top(ui_view *v)
{
    base(v, SCR_DEVICES);
    v->devs = devs;
    v->ndev = 3;
    ui_list_init(&v->list, 4, UI_LIST_ROWS);
}

static void sc_devices(ui_view *v)
{
    sc_devices_top(v);
    ui_list_move(&v->list, 2);
}

static void sc_devices_none(ui_view *v)
{
    base(v, SCR_DEVICES);
    v->devs = devs;
    v->ndev = 0;
    ui_list_init(&v->list, 1, UI_LIST_ROWS);
}

// A made-up key, the widest letters.
static void sc_pair_key(ui_view *v)
{
    base(v, SCR_PAIR_KEY);
    uint8_t key[PAIR_KEY_LEN];
    for (int i = 0; i < PAIR_KEY_LEN; i++) {
        key[i] = (uint8_t)(0x5a ^ (i * 37));
    }
    snprintf(v->pair_id, sizeof(v->pair_id), "dana-3");
    pairlist_key_lines(key, v->pair_key[0], v->pair_key[1]);
}

static void sc_pair_key_wide(ui_view *v)
{
    base(v, SCR_PAIR_KEY);
    snprintf(v->pair_id, sizeof(v->pair_id), "office-dana-1234");
    snprintf(v->pair_key[0], sizeof(v->pair_key[0]), "WWWW MMMM WWWW MMMM");
    snprintf(v->pair_key[1], sizeof(v->pair_key[1]), "WWWW MMMM WQ");
}

static void sc_confirm_device(ui_view *v)
{
    base(v, SCR_CONFIRM);
    v->confirm_act = ACT_FORGET_DEVICE;
    snprintf(v->confirm_name, sizeof(v->confirm_name), "office-dana");
}

// The screensaver rows.
static void sc_settings_saver(ui_view *v)
{
    group(v, SG_SCREEN, 1);
    v->saver_style = SAVER_POLLEN;
    v->saver_secs = 60;
}

static void sc_settings_saver_t(ui_view *v)
{
    group(v, SG_SCREEN, 2);
    v->saver_style = SAVER_WAVES;
    v->saver_secs = 30;
}

// Screensaver frames: style, seed and time since it started.
static saver sv;

static void saver_at(ui_view *v, uint8_t style, uint32_t seed, uint32_t ms)
{
    base(v, SCR_STATUS);
    v->now = clock_at(21, 47);
    saver_init(&sv, style, seed);
    while (ms) {
        uint32_t d = ms > SAVER_FRAME_MS ? SAVER_FRAME_MS : ms;
        saver_step(&sv, d);
        ms -= d;
    }
    v->saver = &sv;
}

// A moment with the clock up, and one with a grain landed.
static uint32_t pollen_clock_ms(void)
{
    saver s;
    saver_init(&s, SAVER_POLLEN, 17);
    while ((int32_t)(s.t - s.clock_until) >= 0) {
        saver_step(&s, SAVER_FRAME_MS);
    }
    return s.t + 1000;
}

static uint32_t pollen_landed_ms(void)
{
    saver s;
    saver_init(&s, SAVER_POLLEN, 17);
    while (!s.landings) {
        saver_step(&s, SAVER_FRAME_MS);
    }
    return s.t + 500;
}

static void sc_saver_pollen_1(ui_view *v) { saver_at(v, SAVER_POLLEN, 17, 2000); }
static void sc_saver_pollen_2(ui_view *v) { saver_at(v, SAVER_POLLEN, 17, pollen_clock_ms()); }
static void sc_saver_pollen_3(ui_view *v)
{
    saver_at(v, SAVER_POLLEN, 17, pollen_landed_ms());
    v->unread = true;
}
static void sc_saver_clock_1(ui_view *v) { saver_at(v, SAVER_CLOCK, 17, 1000); }
static void sc_saver_clock_2(ui_view *v)
{
    saver_at(v, SAVER_CLOCK, 17, 9000);
    v->now.tm_year = 70;
}
static void sc_saver_clock_3(ui_view *v)
{
    saver_at(v, SAVER_CLOCK, 17, 20000);
    v->us.call_active = true;
    v->unread = true;
}
static void sc_saver_waves_1(ui_view *v) { saver_at(v, SAVER_WAVES, 17, 1000); }
static void sc_saver_waves_2(ui_view *v) { saver_at(v, SAVER_WAVES, 17, 90000); }
static void sc_saver_waves_3(ui_view *v)
{
    saver_at(v, SAVER_WAVES, 17, 200000);
    v->unread = true;
}

// The clock never set, so the time zone and date rows show it.
static void sc_settings_time(ui_view *v)
{
    group(v, SG_CLOCK, 0);
    v->now.tm_year = 70;
    snprintf(v->tz, sizeof(v->tz), "EST5");
}

static void sc_date(ui_view *v)
{
    base(v, SCR_DATE);
    snprintf(v->tz, sizeof(v->tz), "MST7MDT,M3.2.0,M11.1.0");
    ui_dt_init(&v->dt, &v->now);
    ui_dt_next(&v->dt);
    ui_dt_next(&v->dt);
}

static void sc_date_unset(ui_view *v)
{
    base(v, SCR_DATE);
    snprintf(v->tz, sizeof(v->tz), "<-0330>3:30");
    struct tm t = {0};
    t.tm_year = 70;
    ui_dt_init(&v->dt, &t);
    for (int i = 0; i < UI_DT_MINUTE; i++) {
        ui_dt_next(&v->dt);
    }
}

static void sc_tz(ui_view *v)
{
    base(v, SCR_TZ);
    snprintf(v->tz, sizeof(v->tz), "MST7");
    ui_list_init(&v->list, tz_zone_count, UI_LIST_ROWS);
    ui_list_move(&v->list, 7);
}

static void sc_tz_custom(ui_view *v)
{
    base(v, SCR_TZ);
    snprintf(v->tz, sizeof(v->tz), "EST5");
    ui_list_init(&v->list, tz_zone_count + 1, UI_LIST_ROWS);
}

static void sc_wifi(ui_view *v)
{
    base(v, SCR_WIFI);
    v->nets = nets;
    v->nnets = 6;
    ui_list_init(&v->list, 6 + 2, UI_LIST_ROWS);
    ui_list_move(&v->list, 1);
    snprintf(v->saved_ssid, sizeof(v->saved_ssid), "Maple Street");
}

static ui_text entry;

static void sc_text(ui_view *v)
{
    base(v, SCR_TEXT);
    ui_text_init(&entry, WIFI_PASS_MAX);
    // "hunter" in lower case, then "22" from the digits, as typed.
    const char *typed = "hunter";
    for (const char *p = typed; *p; p++) {
        for (int i = 0; i < 100 && ui_text_char(&entry) != *p; i++) {
            ui_text_turn(&entry, 1);
        }
        ui_text_add(&entry);
    }
    ui_text_next_set(&entry);
    ui_text_next_set(&entry);
    for (int i = 0; i < 100 && ui_text_char(&entry) != '2'; i++) {
        ui_text_turn(&entry, 1);
    }
    ui_text_add(&entry);
    ui_text_add(&entry);
    ui_text_turn(&entry, 3);
    v->entry = &entry;
    snprintf(v->join_ssid, sizeof(v->join_ssid), "TELUS2048");
}

static void sc_connecting(ui_view *v)
{
    base(v, SCR_JOIN);
    snprintf(v->join_ssid, sizeof(v->join_ssid), "TELUS2048");
    v->join_st = JOIN_WAIT;
    v->join_secs = 7;
}

static void sc_join_failed(ui_view *v)
{
    base(v, SCR_JOIN);
    snprintf(v->join_ssid, sizeof(v->join_ssid), "TELUS2048");
    v->join_st = JOIN_FAILED;
    v->join_fail = WIFI_FAIL_PASSWORD;
}

static void sc_info(ui_view *v)
{
    base(v, SCR_INFO);
    snprintf(v->version, sizeof(v->version), "16ea905-dirty");
    snprintf(v->built, sizeof(v->built), "Dec 10 2026");
    static const uint8_t mac[6] = { 0x34, 0x85, 0x18, 0x7a, 0x2c, 0x90 };
    memcpy(v->mac, mac, 6);
    v->heap_internal = 98304;
    v->heap_psram = 7900000;
    v->us.frames_good = 48213;
    v->us.frames_bad_fcs = 2;
    v->us.frames_overrun = 0;
    v->us.frames_aborted = 5;
    ui_list_init(&v->list, UI_INFO_ROWS, UI_LIST_ROWS);
}

static void sc_phonebook(ui_view *v)
{
    base(v, SCR_PHONE);
    static const char *rows[][2] = {
        { "5551000", "Night Owl BBS" },
        { "5551001", "Particle Board" },
        { "5551002", "The Lighthouse Telnet BBS" },
        { "5552600", "Underground" },
        { "5559999", "Pollen web pages" },
        { "5550123", "Test line" },
    };
    memset(&book, 0, sizeof(book));
    for (int i = 0; i < 6; i++) {
        snprintf(book.e[i].number, sizeof(book.e[i].number), "%s", rows[i][0]);
        snprintf(book.e[i].name, sizeof(book.e[i].name), "%s", rows[i][1]);
    }
    book.count = 6;
    v->book = &book;
    ui_list_init(&v->list, 6, UI_LIST_ROWS);
    ui_list_move(&v->list, 2);
}

static void sc_confirm(ui_view *v)
{
    base(v, SCR_CONFIRM);
    v->confirm_act = ACT_FORMAT;
}

// --- Flash drive mode ---

static const ui_file drive_files[9] = {
    { "Games", 0, 0, true },             { "Palm OS 4", 0, 0, true },
    { "Photos", 0, 0, true },            { "Backup 2003.zip", 18400000, 0, false },
    { "CityTime.prc", 188000, 0, false },{ "Mapopolis Springfield.pdb", 3900000, 0, false },
    { "notes.txt", 2200, 0, false },     { "Space Trader.prc", 155000, 0, false },
    { "Vexed.prc", 61000, 0, false },
};

static const ui_file games_files[4] = {
    { "Old", 0, 0, true },
    { "Bejeweled.prc", 53248, 0, false },
    { "Dopewars.prc", 41000, 0, false },
    { "Kyle's Quest.prc", 97000, 0, false },
};

// Flash drive mode with a drive mounted, nothing on the computer side.
static void drive_base(ui_view *v, screen_id scr)
{
    base(v, scr);
    v->usb_host = v->usb_host_has = false;
    v->usb_owned = v->usb_available = true;
    v->usb_mode = USB_MODE_DRIVE;
    v->stick = USBHOST_MOUNTED;
    v->stick_free_kb = 3100000;
    v->stick_total_kb = 7800000;
    v->save_to = SAVE_TO_DRIVE;
}

static void sc_drive_home(ui_view *v)
{
    drive_base(v, SCR_STATUS);
    v->page = PAGE_DRIVE;
}

static void sc_drive_home_none(ui_view *v)
{
    drive_base(v, SCR_STATUS);
    v->page = PAGE_DRIVE;
    v->stick = USBHOST_NONE;
}

static void sc_drive_root(ui_view *v)
{
    drive_base(v, SCR_DRIVE);
    v->files = drive_files;
    v->nfiles = 9;
    ui_list_init(&v->list, 9, UI_LIST_ROWS);
    ui_list_move(&v->list, 1);
}

static void sc_drive_files(ui_view *v)
{
    sc_drive_root(v);
    ui_list_move(&v->list, 4);
}

static void sc_drive_folder(ui_view *v)
{
    drive_base(v, SCR_DRIVE);
    snprintf(v->drive_dir, sizeof(v->drive_dir), "Games");
    v->files = games_files;
    v->nfiles = 4;
    ui_list_init(&v->list, 4, UI_LIST_ROWS);
    ui_list_move(&v->list, 2);
}

static void sc_drive_empty(ui_view *v)
{
    drive_base(v, SCR_DRIVE);
    snprintf(v->drive_dir, sizeof(v->drive_dir), "Games/Old");
    ui_list_init(&v->list, 0, UI_LIST_ROWS);
}

static void sc_drive_none(ui_view *v)
{
    drive_base(v, SCR_DRIVE);
    v->stick = USBHOST_NONE;
    ui_list_init(&v->list, 0, UI_LIST_ROWS);
}

static void sc_drive_unreadable(ui_view *v)
{
    drive_base(v, SCR_DRIVE);
    v->stick = USBHOST_UNREADABLE;
    ui_list_init(&v->list, 0, UI_LIST_ROWS);
}

static void sc_drive_file(ui_view *v)
{
    drive_base(v, SCR_DRIVE_FILE);
    snprintf(v->beam_file, sizeof(v->beam_file), "Kyle's Quest.prc");
    v->beam_size = 97000;
    ui_list_init(&v->list, 2, UI_LIST_ROWS);
}

static void sc_drive_file_copy(ui_view *v)
{
    sc_drive_file(v);
    ui_list_move(&v->list, 1);
}

static void sc_drive_inbox(ui_view *v)
{
    sc_inbox(v);
    v->usb_host = v->usb_host_has = false;
    v->usb_mode = USB_MODE_DRIVE;
    v->stick = USBHOST_MOUNTED;
}

static void sc_drive_settings(ui_view *v)
{
    group(v, SG_FILES, 2);
    v->usb_host = v->usb_host_has = false;
    v->usb_mode = USB_MODE_DRIVE;
    v->stick = USBHOST_MOUNTED;
    v->save_to = SAVE_TO_DRIVE;
}

static void sc_confirm_usb(ui_view *v)
{
    base(v, SCR_CONFIRM);
    v->confirm_act = ACT_USB_MODE;
    v->usb_mode_next = USB_MODE_DRIVE;
}

static void sc_drive_note(ui_view *v)
{
    sc_drive_root(v);
    v->note_on = true;
    snprintf(v->note, sizeof(v->note), "Copied to outbox");
}

// The test sheets draw straight with gfx, not through a view.

static void sheet_fonts(void)
{
    gfx_unclip();
    gfx_clear();
    gfx_text(0, 0, &gfx_font_head, "Pollen Heading", GFX_ON);
    gfx_text(0, 13, &gfx_font_small, "Small 5x7: AaBb 0123 !?", GFX_ON);
    gfx_text(0, 22, &gfx_font_digits, "12:34", GFX_ON);
    // Inverted heading in a rounded box.
    gfx_round_fill(64, 21, 64, 14, 4, GFX_ON);
    gfx_text_centre(96, 22, &gfx_font_head, "Inverted", GFX_OFF);
    // Clipped text: cut at the box.
    gfx_rect(64, 37, 64, 11, GFX_ON);
    gfx_clip(66, 38, 60, 9);
    gfx_text(66, 39, &gfx_font_small, "Clipped text runs on", GFX_ON);
    gfx_unclip();
    // Shapes.
    gfx_round_rect(0, 44, 20, 20, 6, GFX_ON);
    gfx_line(24, 63, 44, 44, GFX_ON);
    gfx_line(24, 44, 44, 63, GFX_ON);
    gfx_rect(48, 50, 14, 14, GFX_ON);
    gfx_fill(51, 53, 8, 8, GFX_ON);
    gfx_text(66, 52, &gfx_font_head, "Wide Fill", GFX_ON);
}

static void sheet_icons(void)
{
    gfx_unclip();
    gfx_clear();
    static const gfx_icon *const all[] = {
        &icon_wifi_0, &icon_wifi_1, &icon_wifi_2, &icon_wifi_3, &icon_wifi_4,
        &icon_ir, &icon_phone, &icon_usb, &icon_computer, &icon_lock, &icon_clock,
        &icon_globe, &icon_term, &icon_inbox, &icon_outbox,
        &icon_file_prc, &icon_file_pdb, &icon_file_vcf, &icon_file_txt, &icon_file_other,
        &icon_check, &icon_cross, &icon_up, &icon_down, &icon_right,
        &icon_ir_wave_0, &icon_ir_wave_1, &icon_ir_wave_2,
        &icon_battery_0, &icon_battery_2, &icon_battery_4,
    };
    // Icons on the left 72 columns, a little apart.
    int x = 0, y = 0;
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
        int step = all[i]->w + (all[i]->w > 8 ? 3 : 2);
        if (x + all[i]->w > 72) {
            x = 0;
            y += 11;
        }
        gfx_draw_icon(x, y + (8 - all[i]->h) / 2, all[i], GFX_ON);
        x += step;
    }

    static qr_code q;
    const char *url = "HTTP://192.168.100.200/";
    if (qr_encode(&q, (const uint8_t *)url, strlen(url), QR_ECC_L, -1)) {
        int side = gfx_qr_size(&q, 2, 2);
        gfx_qr(GFX_W - side, (GFX_H - side) / 2, 2, 2, &q);
    }
}

typedef struct {
    const char *name;
    void (*view)(ui_view *v);   // a screen through uidraw
    void (*raw)(void);          // or drawn straight, kept off the sheet
} scenario;

static const scenario scenarios[] = {
    { "home-idle", sc_status_idle, NULL },
    { "home-wifi-off", sc_status_wifi_off, NULL },
    { "home-network", sc_home_net, NULL },
    { "home-network-qr", sc_qr_full, NULL },
    { "home-storage", sc_home_drive, NULL },
    { "home-beaming", sc_home_beaming, NULL },
    { "home-linked", sc_home_linked, NULL },
    { "home-irhost", sc_home_irhost, NULL },
    { "home-sync", sc_home_sync, NULL },
    { "home-raw", sc_home_raw, NULL },
    { "home-receiving", sc_receiving, NULL },
    { "home-call-ppp", sc_call, NULL },
    { "home-call-bbs", sc_bbs, NULL },
    { "note-got", sc_note, NULL },
    { "outbox-scrolled", sc_outbox, NULL },
    { "pick-looking", sc_pick_wait, NULL },
    { "pick-found", sc_pick_list, NULL },
    { "pick-none", sc_pick_none, NULL },
    { "beaming", sc_beaming, NULL },
    { "note-failed", sc_note_fail, NULL },
    { "inbox", sc_inbox, NULL },
    { "settings", sc_settings, NULL },
    { "settings-wifi", sc_settings_wifi, NULL },
    { "settings-irhost", sc_settings_irhost, NULL },
    { "ir-key", sc_ir_key, NULL },
    { "settings-dialup", sc_settings_dialup, NULL },
    { "settings-proxy", sc_settings_proxy, NULL },
    { "settings-files", sc_settings_files, NULL },
    { "settings-screen", sc_settings_screen, NULL },
    { "settings-clock", sc_settings_clock, NULL },
    { "settings-time", sc_settings_time, NULL },
    { "devices-top", sc_devices_top, NULL },
    { "devices", sc_devices, NULL },
    { "devices-none", sc_devices_none, NULL },
    { "pair-key", sc_pair_key, NULL },
    { "pair-key-wide", sc_pair_key_wide, NULL },
    { "confirm-device", sc_confirm_device, NULL },
    { "settings-saver", sc_settings_saver, NULL },
    { "settings-saver-after", sc_settings_saver_t, NULL },
    { "saver-pollen-1", sc_saver_pollen_1, NULL },
    { "saver-pollen-clock", sc_saver_pollen_2, NULL },
    { "saver-pollen-landed", sc_saver_pollen_3, NULL },
    { "saver-clock-1", sc_saver_clock_1, NULL },
    { "saver-clock-unset", sc_saver_clock_2, NULL },
    { "saver-clock-events", sc_saver_clock_3, NULL },
    { "saver-waves-1", sc_saver_waves_1, NULL },
    { "saver-waves-2", sc_saver_waves_2, NULL },
    { "saver-waves-event", sc_saver_waves_3, NULL },
    { "date-time", sc_date, NULL },
    { "date-time-unset", sc_date_unset, NULL },
    { "time-zone", sc_tz, NULL },
    { "time-zone-custom", sc_tz_custom, NULL },
    { "wifi-list", sc_wifi, NULL },
    { "text-entry", sc_text, NULL },
    { "connecting", sc_connecting, NULL },
    { "join-failed", sc_join_failed, NULL },
    { "info", sc_info, NULL },
    { "phonebook", sc_phonebook, NULL },
    { "confirm-format", sc_confirm, NULL },
    { "drive-home", sc_drive_home, NULL },
    { "drive-home-none", sc_drive_home_none, NULL },
    { "drive-root", sc_drive_root, NULL },
    { "drive-root-files", sc_drive_files, NULL },
    { "drive-folder", sc_drive_folder, NULL },
    { "drive-empty", sc_drive_empty, NULL },
    { "drive-none", sc_drive_none, NULL },
    { "drive-unreadable", sc_drive_unreadable, NULL },
    { "drive-file", sc_drive_file, NULL },
    { "drive-file-copy", sc_drive_file_copy, NULL },
    { "drive-copied", sc_drive_note, NULL },
    { "drive-inbox", sc_drive_inbox, NULL },
    { "drive-settings", sc_drive_settings, NULL },
    { "confirm-usb-mode", sc_confirm_usb, NULL },
    { "note-drive", sc_note_drive, NULL },
    { "gfx-fonts", NULL, sheet_fonts },
    { "gfx-icons-qr", NULL, sheet_icons },
};
#define NSCEN ((int)(sizeof(scenarios) / sizeof(scenarios[0])))

// A label under a sheet cell: the small font at 2x.
static void draw_label(image *im, int x, int y, const char *s)
{
    gfx_unclip();
    gfx_clear();
    gfx_text(0, 0, &gfx_font_small, s, GFX_ON);
    int w = gfx_text_width(&gfx_font_small, s);
    for (int j = 0; j < 8; j++) {
        for (int i = 0; i < w && i < GFX_W; i++) {
            if (gfx_get(i, j)) {
                fill(im, x + i * 2, y + j * 2, 2, 2, label);
            }
        }
    }
}

static void mkdirs(const char *path)
{
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    mkdir(tmp, 0755);
}

// Deletes the PNGs a run before left in dir, so a renumbered list leaves
// no strays.
static void remove_pngs(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d) {
        return;
    }
    struct dirent *e;
    char path[600];
    while ((e = readdir(d)) != NULL) {
        size_t n = strlen(e->d_name);
        if (n > 4 && strcmp(e->d_name + n - 4, ".png") == 0) {
            snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
            unlink(path);
        }
    }
    closedir(d);
}

int main(int argc, char **argv)
{
    const char *out = argc > 1 ? argv[1] : "/srv/downloads/temp/debug/pollen/ui-preview";
    mkdirs(out);
    remove_pngs(out);
    enum { COLS = 4, GAP = 16, LABEL = 24 };
    int nsheet = 0;
    for (int i = 0; i < NSCEN; i++) {
        nsheet += scenarios[i].view != NULL;
    }
    int rows = (nsheet + COLS - 1) / COLS;
    image sheet = img_new(GAP + COLS * (IMG_W + GAP), GAP + rows * (IMG_H + LABEL + GAP), sheet_bg);
    char path[600];
    int failed = 0, cell = 0;
    for (int i = 0; i < NSCEN; i++) {
        const scenario *s = &scenarios[i];
        if (s->view) {
            static ui_view v;
            s->view(&v);
            uidraw(&v);
        } else {
            s->raw();
        }
        image im = render_screen();
        snprintf(path, sizeof(path), "%s/%02d-%s.png", out, i + 1, s->name);
        failed |= write_png(path, &im) != 0;
        if (s->view) {
            // The gfx test sheets stay as files only.
            int cx = GAP + (cell % COLS) * (IMG_W + GAP);
            int cy = GAP + (cell / COLS) * (IMG_H + LABEL + GAP);
            blit(&sheet, &im, cx, cy);
            char name[64];
            snprintf(name, sizeof(name), "%02d %s", i + 1, s->name);
            draw_label(&sheet, cx, cy + IMG_H + 6, name);
            cell++;
        }
        free(im.rgb);
    }
    snprintf(path, sizeof(path), "%s/sheet.png", out);
    failed |= write_png(path, &sheet) != 0;
    free(sheet.rgb);
    printf("%d screens and sheet.png in %s\n", NSCEN, out);
    return failed;
}
