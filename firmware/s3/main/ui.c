// SPDX-License-Identifier: GPL-3.0-or-later
// See ui.h. Controls: the encoder moves the highlight and its press picks.
// Top left goes home (status), or back from the Wi-Fi screens, top right to
// the outbox, bottom left to settings, bottom right cancels a beam or hangs
// up a call after a confirm. Text entry has its own buttons (see text_input).
#include "ui.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "nvs.h"
#include "web.h"
#include "webform.h"
#include "beam.h"
#include "control.h"
#include "display.h"
#include "input.h"
#include "pppserver.h"
#include "bbs.h"
#include "phonefile.h"
#include "storage.h"
#include "uimodel.h"
#include "uistate.h"
#include "wifi.h"

static const char *TAG = "ui";

#define COLS DISPLAY_COLS
#define ROWS DISPLAY_ROWS
#define LIST_ROWS (ROWS - 1)     // row 0 is the title

#define BTN_HOME     18          // top left
#define BTN_OUTBOX   8           // top right
#define BTN_SETTINGS 42          // bottom left
#define BTN_CANCEL   41          // bottom right

#define NVS_NS "pollen"
#define MSG_MS 3000              // a message goes after this long

// Screen updates: at most every FAST_MS while things change, else every second.
#define FAST_MS 200
#define SLOW_MS 1000

typedef enum {
    SCR_STATUS,
    SCR_INBOX,
    SCR_OUTBOX,
    SCR_SETTINGS,
    SCR_INFO,
    SCR_PHONE,                   // the phone book, read only
    SCR_BEAM,
    SCR_CONFIRM,
    SCR_MESSAGE,
    SCR_WIFI,                    // scan, then the network list
    SCR_TEXT,                    // text entry for a password or network name
    SCR_JOIN,                    // connecting, then the address or why not
} screen_id;

typedef enum {
    ACT_CANCEL_BEAM,
    ACT_HANG_UP,
    ACT_FORGET_WIFI,
    ACT_FORMAT,
    ACT_FORMAT_SURE,
    ACT_DISCARD_TEXT,
} action;

typedef enum {
    JOIN_WAIT,
    JOIN_UP,
    JOIN_FAILED,
} join_state;

// A scan that hasn't ended by then has failed. wifi.c stops it at 15 s,
// so this is only a backstop.
#define SCAN_TIMEOUT_MS 20000

enum {
    SET_INBOX, SET_WIFI, SET_FORGET, SET_TZ, SET_WEBPASS, SET_PHONE, SET_TIMEOUT, SET_CONTRAST, SET_FORMAT, SET_INFO,
    SET_COUNT,
};

// A directory listing, in PSRAM. Longer names are left out.
#define MAX_FILES 100
#define FILE_NAME_MAX 128
typedef struct {
    char name[FILE_NAME_MAX];
    uint32_t size;
    time_t mtime;
} file_entry;

// All of this belongs to the UI task.
static bool oled;
static bool have_input;
static file_entry *files;
static int nfiles;
static phonebook *book;           // the phone book screen's copy, in PSRAM
static ui_list list;              // the list on screen: files or settings
static screen_id scr;
static screen_id back_to;         // where a confirm or a message returns
static action confirm_act;
static char msg[2][COLS + 1];
static uint32_t msg_at;
static uint32_t beam_my_id;       // our send's id, from control_send
static uint32_t cancel_starts;    // beam_starts when the cancel confirm opened
static uint32_t cancel_id;        // ...and that send's id
static uint32_t recv_seen;        // recv_seq the inbox list has
static char beam_file[FILE_NAME_MAX];
static uistate us;                // copy of the IrDA state, each pass
static uint32_t wake_seen;
static bool asleep;
static uint32_t last_input_ms;
static uint8_t timeout_min = UI_TIMEOUT_DEFAULT;
static uint8_t contrast = UI_CONTRAST_DEFAULT;

// Wi-Fi setup. The list is the networks, then Rescan and Other.
static wifi_net nets[WIFI_SCAN_MAX];
static int nnets;
static bool scan_wait;            // waiting for wifi_scan_start's result
static uint32_t scan_at;
static ui_text entry;             // wiped whenever text entry is left
static bool entry_ssid;           // typing a network name, else a password
static bool entry_web;            // typing the web password
static bool webpass_on;           // read when settings open, not each redraw
static char join_ssid[WIFI_SSID_MAX + 1];
static bool join_hidden;          // typed by hand: an empty password is open
static bool join_secured;
static join_state join_st;
static wifi_fail join_fail;
static uint32_t join_at;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

// --- Settings in NVS ---

static void load_settings(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    uint8_t v;
    if (nvs_get_u8(h, "scr_off", &v) == ESP_OK && ui_timeout_valid(v)) {
        timeout_min = v;
    }
    if (nvs_get_u8(h, "contrast", &v) == ESP_OK && v < UI_CONTRAST_LEVELS) {
        contrast = v;
    }
    nvs_close(h);
}

static void save_u8(const char *key, uint8_t v)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, key, v);
        nvs_commit(h);
        nvs_close(h);
    }
}

// --- Drawing helpers ---

static void row(int r, const char *label, const char *value)
{
    char s[COLS + 1];
    ui_fmt_row(s, sizeof(s), COLS, label, value);
    display_text(0, r, s);
}

static void title(const char *t, const char *right)
{
    row(0, t, right ? right : "");
}

static void fmt_ip(char *out, size_t size, uint32_t ip)
{
    snprintf(out, size, "%u.%u.%u.%u", (unsigned)(ip & 255), (unsigned)(ip >> 8 & 255),
             (unsigned)(ip >> 16 & 255), (unsigned)(ip >> 24));
}

// Shows a message now, before something that blocks (taking the drive).
static void show_now(const char *a, const char *b)
{
    display_clear();
    display_text(0, 3, a);
    display_text(0, 4, b);
    display_flush();
}

static void message(const char *a, const char *b, screen_id then)
{
    snprintf(msg[0], sizeof(msg[0]), "%s", a);
    snprintf(msg[1], sizeof(msg[1]), "%s", b);
    msg_at = now_ms();
    back_to = then;
    scr = SCR_MESSAGE;
}

static void confirm(action act, screen_id then)
{
    confirm_act = act;
    back_to = then;
    scr = SCR_CONFIRM;
}

// Drops what was pressed while a call blocked the screen.
static void flush_input(void)
{
    if (have_input) {
        input_flush();
    }
}

// --- Files ---

static int by_name(const void *a, const void *b)
{
    return strcasecmp(((const file_entry *)a)->name, ((const file_entry *)b)->name);
}

static int newest_first(const void *a, const void *b)
{
    const file_entry *x = a, *y = b;
    if (x->mtime != y->mtime) {
        return x->mtime < y->mtime ? 1 : -1;
    }
    return strcasecmp(x->name, y->name);
}

// Takes the drive back from the computer if it has it, then reads dir.
// False, with a message up, if the drive or storage isn't there.
static bool load_dir(const char *dir, bool newest)
{
    nfiles = 0;
    if (!files) {
        message("Out of memory", "", SCR_STATUS);
        return false;
    }
    if (!storage_owned()) {
        show_now("Getting the drive", "from the computer");
    }
    bool got = storage_acquire_wait(CONTROL_TAKE_MS);
    flush_input();
    if (!got) {
        message("The computer has", "the drive", SCR_STATUS);
        return false;
    }
    if (!storage_available()) {
        storage_release();
        message("No storage, format", "it in settings", SCR_STATUS);
        return false;
    }
    DIR *d = opendir(dir);
    if (d) {
        struct dirent *de;
        char path[300];
        while (nfiles < MAX_FILES && (de = readdir(d))) {
            size_t len = strlen(de->d_name);
            if (de->d_name[0] == '.' || len >= FILE_NAME_MAX) {
                continue;
            }
            struct stat st;
            snprintf(path, sizeof(path), "%s/%s", dir, de->d_name);
            if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
                continue;
            }
            file_entry *f = &files[nfiles++];
            memcpy(f->name, de->d_name, len + 1);
            f->size = (uint32_t)st.st_size;
            f->mtime = st.st_mtime;
        }
        closedir(d);
    }
    storage_release();
    qsort(files, nfiles, sizeof(file_entry), newest ? newest_first : by_name);
    return true;
}

static void open_inbox(void)
{
    uistate s;
    uis_get(&s);
    recv_seen = s.recv_seq;
    if (load_dir(STORAGE_INBOX, true)) {
        ui_list_init(&list, nfiles, LIST_ROWS);
        scr = SCR_INBOX;
    }
}

static void open_outbox(void)
{
    if (load_dir(STORAGE_OUTBOX, false)) {
        ui_list_init(&list, nfiles, LIST_ROWS);
        scr = SCR_OUTBOX;
    }
}

static void open_phonebook(void)
{
    if (!book) {
        book = heap_caps_malloc(sizeof(phonebook), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (!book) {
        message("Out of memory", "", SCR_SETTINGS);
        return;
    }
    // The copy in RAM, so the computer keeps the drive.
    phonefile_cached(book);
    ui_list_init(&list, book->count, LIST_ROWS);
    scr = SCR_PHONE;
}

static void open_settings(void)
{
    webpass_on = web_pass_is_set();
    ui_list_init(&list, SET_COUNT, LIST_ROWS);
    scr = SCR_SETTINGS;
}

static void start_beam(void)
{
    if (list.sel >= nfiles) {
        return;
    }
    snprintf(beam_file, sizeof(beam_file), "%s", files[list.sel].name);
    char path[FILE_NAME_MAX + 32];
    snprintf(path, sizeof(path), STORAGE_OUTBOX "/%s", beam_file);
    if (!storage_owned()) {
        show_now("Getting the drive", "from the computer");
    }
    control_result res = control_send(path, &beam_my_id);
    flush_input();
    switch (res) {
    case CONTROL_OK:
        scr = SCR_BEAM;
        break;
    case CONTROL_NO_DRIVE:
        message("The computer has", "the drive", SCR_OUTBOX);
        break;
    case CONTROL_NO_STORAGE:
        message("No storage, format", "it in settings", SCR_OUTBOX);
        break;
    case CONTROL_NO_FILE:
        message("The file is gone", "", SCR_OUTBOX);
        break;
    }
}

// --- Wi-Fi setup ---

static void open_wifi(void)
{
    nnets = 0;
    ui_list_init(&list, 2, LIST_ROWS);
    scan_wait = true;
    scan_at = now_ms();
    wifi_scan_start();
    scr = SCR_WIFI;
}

// From the UI loop: picks up the scan's result.
static bool scan_tick(uint32_t now)
{
    if (!scan_wait) {
        return false;
    }
    wifi_scan_state st = wifi_scan_state_get();
    if (st == WIFI_SCAN_DONE) {
        nnets = ui_nets_tidy(nets, wifi_scan_results(nets, WIFI_SCAN_MAX));
        ui_list_init(&list, nnets + 2, LIST_ROWS);
    } else if (st == WIFI_SCAN_FAILED || now - scan_at >= SCAN_TIMEOUT_MS) {
        nnets = 0;
        ui_list_init(&list, 2, LIST_ROWS);
        if (scr == SCR_WIFI) {
            message("The scan failed", "", SCR_WIFI);
        }
    } else {
        return false;
    }
    scan_wait = false;
    return true;
}

static void open_entry(bool ssid)
{
    entry_ssid = ssid;
    entry_web = false;
    ui_text_init(&entry, ssid ? WIFI_SSID_MAX : WIFI_PASS_MAX);
    scr = SCR_TEXT;
}

static void open_web_entry(void)
{
    entry_ssid = false;
    entry_web = true;
    ui_text_init(&entry, WEB_PASS_MAX);
    scr = SCR_TEXT;
}

static void leave_entry(screen_id to)
{
    ui_text_clear(&entry);
    scr = to;
}

// Tries the network and waits on the join screen. Wi-Fi saves it once it
// gives an address. pass is wiped by the caller.
static void join(const char *pass)
{
    if (!wifi_try(join_ssid, pass)) {
        message("Wi-Fi didn't take", "that network", SCR_WIFI);
        return;
    }
    join_st = JOIN_WAIT;
    join_fail = WIFI_FAIL_NONE;
    join_at = now_ms();
    scr = SCR_JOIN;
}

// From the UI loop: the try's outcome, from wifi.c, which also times it out.
static bool join_tick(void)
{
    if (scr != SCR_JOIN || join_st != JOIN_WAIT) {
        return false;
    }
    wifi_fail why;
    wifi_try_state t = wifi_try_get(&why);
    if (t == WIFI_TRY_OK) {
        join_st = JOIN_UP;
    } else if (t == WIFI_TRY_FAILED || t == WIFI_TRY_NONE) {
        // NONE: the console set a network meanwhile.
        join_st = JOIN_FAILED;
        join_fail = t == WIFI_TRY_FAILED ? why : WIFI_FAIL_OTHER;
    } else {
        return false;
    }
    return true;
}

static void press_network(void)
{
    if (list.sel == nnets) {
        open_wifi();
    } else if (list.sel == nnets + 1) {
        join_hidden = true;
        join_secured = true;
        open_entry(true);
    } else if (list.sel < nnets) {
        snprintf(join_ssid, sizeof(join_ssid), "%s", nets[list.sel].ssid);
        join_hidden = false;
        join_secured = nets[list.sel].secured;
        if (join_secured) {
            open_entry(false);
        } else {
            join("");
        }
    }
}

// Done on the web password: empty turns it off.
static void web_entry_done(void)
{
    if (entry.len && !web_pass_valid(entry.text)) {
        message("4 to 64 characters", "", SCR_TEXT);
        return;
    }
    bool ok = web_pass_set(entry.text);
    bool off = entry.len == 0;
    webpass_on = web_pass_is_set();
    leave_entry(SCR_SETTINGS);
    message(!ok ? "Couldn't save it" : off ? "Web password off" : "Web password set", "", SCR_SETTINGS);
}

static void entry_done(void)
{
    if (entry_web) {
        web_entry_done();
        return;
    }
    if (entry_ssid) {
        if (!ui_ssid_valid(entry.text)) {
            message("A name is 1 to 32", "characters", SCR_TEXT);
            return;
        }
        memcpy(join_ssid, entry.text, (size_t)entry.len + 1);   // ui_ssid_valid: at most 32
        ui_text_clear(&entry);
        open_entry(false);
        return;
    }
    if (entry.len == 0 && join_hidden) {
        // A hidden network with no password is an open one.
        join_secured = false;
        leave_entry(SCR_JOIN);
        join("");
        return;
    }
    if (!ui_pass_valid(entry.text)) {
        message("8 to 63 characters,", "or 64 hex digits", SCR_TEXT);
        return;
    }
    join(entry.text);
    ui_text_clear(&entry);
}

// Text entry: the encoder picks a character and its press adds it, bottom
// left deletes, bottom right changes the set, top right is done and top left
// cancels.
static void text_input(const input_event *ev, int btn)
{
    if (ev->type == INPUT_ENC_STEP) {
        ui_text_turn(&entry, ev->value);
    } else if (ev->type == INPUT_ENC_DOWN) {
        ui_text_add(&entry);
    } else if (btn == BTN_SETTINGS) {
        ui_text_delete(&entry);
    } else if (btn == BTN_CANCEL) {
        ui_text_next_set(&entry);
    } else if (btn == BTN_OUTBOX) {
        entry_done();
    } else if (btn == BTN_HOME) {
        if (entry.len) {
            confirm(ACT_DISCARD_TEXT, SCR_TEXT);
        } else {
            leave_entry(entry_web ? SCR_SETTINGS : SCR_WIFI);
        }
    }
}

// --- Screens ---

static void draw_status(void)
{
    char s[32], a[8], b[8];
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    ui_fmt_clock(s, sizeof(s), &tm);
    title("Pollen", s);

    char ssid[WIFI_SSID_MAX + 1];
    wifi_phase wp = wifi_get(ssid);
    if (wp == WIFI_OFF) {
        row(1, "Wi-Fi", "off");
    } else {
        row(1, "Wi-Fi", ssid);
        uint32_t ip = wifi_ip();
        if (wp == WIFI_UP && ip) {
            fmt_ip(s, sizeof(s), ip);
            row(2, "", s);
        } else {
            row(2, "", "connecting");
        }
    }

    if (us.receiving) {
        ui_fmt_size(a, sizeof(a), us.recv_bytes);
        snprintf(s, sizeof(s), "getting %s", a);
    } else if (us.beaming) {
        snprintf(s, sizeof(s), "beam %d%%", ui_percent(us.beam_done, us.beam_total));
    } else if (us.linked) {
        snprintf(s, sizeof(s), "%.8s %lu", us.peer[0] ? us.peer : "PDA", (unsigned long)us.baud);
    } else {
        snprintf(s, sizeof(s), "idle");
    }
    row(3, "IR", s);

    pppserver_state ps;
    pppserver_status(&ps);
    bbs_state bs;
    bbs_status(&bs);
    if (bs.connected && us.call_active) {
        row(4, "Call", bs.name);
    } else if (ps.line) {
        ui_fmt_size(a, sizeof(a), ps.bytes_in);
        ui_fmt_size(b, sizeof(b), ps.bytes_out);
        snprintf(s, sizeof(s), "in %s out %s", a, b);
        row(4, "Call", s);
    } else {
        row(4, "Call", us.call_active ? "connecting" : "none");
    }

    storage_state st;
    storage_status(&st);
    row(5, "USB", st.host_has ? "computer has it" : !st.host ? "no computer"
                  : st.owned ? "Pollen has it" : "changing hands");

    uint32_t kb = storage_free_kb();
    if (st.owned && !st.available) {
        row(6, "Free", "not formatted");
    } else if (kb == UINT32_MAX) {
        row(6, "Free", "?");
    } else {
        ui_fmt_size(a, sizeof(a), (uint64_t)kb * 1024);
        row(6, "Free", a);
    }
    display_text(0, 7, us.last);
}

static void draw_files(const char *name)
{
    char s[COLS + 1], sz[8];
    if (nfiles == 0) {
        title(name, "");
        display_text(0, 2, "(empty)");
        return;
    }
    if (scr == SCR_INBOX) {
        // The date of the file under the highlight.
        struct tm tm;
        localtime_r(&files[list.sel].mtime, &tm);
        ui_fmt_date(s, sizeof(s), &tm);
        title(name, s);
    } else {
        snprintf(s, sizeof(s), "%d/%d", list.sel + 1, nfiles);
        title(name, s);
    }
    for (int i = 0; i < LIST_ROWS && list.top + i < nfiles; i++) {
        const file_entry *f = &files[list.top + i];
        ui_fmt_size(sz, sizeof(sz), f->size);
        // The name is cut so the size fits.
        char nm[COLS + 1];
        snprintf(nm, sizeof(nm), "%.*s", COLS - 1 - (int)strlen(sz), f->name);
        row(1 + i, nm, sz);
        if (list.top + i == list.sel) {
            display_invert_row(1 + i);
        }
    }
}

static void setting_text(int item, const char **label, char *value, size_t size)
{
    char ssid[WIFI_SSID_MAX + 1];
    value[0] = 0;
    switch (item) {
    case SET_INBOX:
        *label = "Inbox";
        break;
    case SET_WIFI:
        *label = "Wi-Fi";
        wifi_saved_ssid(ssid);
        snprintf(value, size, "%s", ssid[0] ? ssid : "off");
        break;
    case SET_FORGET:
        *label = "Forget Wi-Fi";
        break;
    case SET_TZ:
        *label = "Time zone";
        tz_copy(value, size);
        break;
    case SET_WEBPASS:
        *label = "Web password";
        snprintf(value, size, "%s", webpass_on ? "set" : "off");
        break;
    case SET_PHONE:
        *label = "Phone book";
        break;
    case SET_TIMEOUT:
        *label = "Screen off";
        if (timeout_min) {
            snprintf(value, size, "%u min", timeout_min);
        } else {
            snprintf(value, size, "never");
        }
        break;
    case SET_CONTRAST:
        *label = "Contrast";
        snprintf(value, size, "%s", ui_contrast_name(contrast));
        break;
    case SET_FORMAT:
        *label = "Format storage";
        break;
    default:
        *label = "Info";
        break;
    }
}

static void draw_settings(void)
{
    title("Settings", "");
    for (int i = 0; i < LIST_ROWS && list.top + i < SET_COUNT; i++) {
        const char *label;
        char value[COLS + 1];
        setting_text(list.top + i, &label, value, sizeof(value));
        row(1 + i, label, value);
        if (list.top + i == list.sel) {
            display_invert_row(1 + i);
        }
    }
}

// Name and number, the number in full and the name cut to fit.
static void draw_phonebook(void)
{
    char s[COLS + 1];
    if (book->count == 0) {
        title("Phone book", "");
        display_text(0, 2, "(empty)");
        return;
    }
    snprintf(s, sizeof(s), "%d/%d", list.sel + 1, book->count);
    title("Phone book", s);
    for (int i = 0; i < LIST_ROWS && list.top + i < book->count; i++) {
        const phonebook_entry *e = &book->e[list.top + i];
        char num[COLS + 1], nm[COLS + 1];
        snprintf(num, sizeof(num), "%.*s", COLS / 2, e->number);
        snprintf(nm, sizeof(nm), "%.*s", COLS - 1 - (int)strlen(num), e->name);
        row(1 + i, nm, num);
        if (list.top + i == list.sel) {
            display_invert_row(1 + i);
        }
    }
}

static void draw_info(void)
{
    char s[COLS + 1], a[8], b[8];
    title("Info", "");
    const esp_app_desc_t *app = esp_app_get_description();
    row(1, "Version", app->version);
    row(2, "Built", app->date);
    uint8_t mac[6] = {0};
    esp_efuse_mac_get_default(mac);
    snprintf(s, sizeof(s), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3],
             mac[4], mac[5]);
    row(3, "MAC", s);
    ui_fmt_size(a, sizeof(a), heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    ui_fmt_size(b, sizeof(b), heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    snprintf(s, sizeof(s), "%s PSRAM %s", a, b);
    row(4, "Heap", s);
    snprintf(s, sizeof(s), "%lu", (unsigned long)us.frames_good);
    row(5, "IR frames", s);
    snprintf(s, sizeof(s), "%lu", (unsigned long)us.frames_bad_fcs);
    row(6, "Bad FCS", s);
    snprintf(s, sizeof(s), "%lu/%lu", (unsigned long)us.frames_overrun,
             (unsigned long)us.frames_aborted);
    row(7, "Overrun/abort", s);
}

static const char *stage_text(uint8_t stage)
{
    switch (stage) {
    case BEAM_DISCOVERING: return "Looking for a PDA";
    case BEAM_CONNECTING: return "Connecting";
    case BEAM_QUERYING: return "Looking up OBEX";
    case BEAM_OPENING: return "Opening";
    case BEAM_SENDING: return "Sending";
    case BEAM_CLOSING: return "Closing";
    default: return "Starting";
    }
}

static void draw_beam(void)
{
    char s[COLS + 1], a[8], b[8];
    title("Beam", "");
    display_text(0, 1, beam_file);
    if (us.beam_done_id == beam_my_id) {
        if (us.beam_ok) {
            display_text(0, 3, "Sent");
        } else {
            display_text(0, 3, "Failed:");
            // Up to two rows of the reason.
            display_text(0, 4, us.beam_result);
            if (strlen(us.beam_result) > COLS) {
                display_text(0, 5, us.beam_result + COLS);
            }
        }
        return;
    }
    if (!us.beaming) {
        display_text(0, 3, "Starting");
        return;
    }
    display_text(0, 3, stage_text(us.beam_stage));
    ui_fmt_size(a, sizeof(a), us.beam_done);
    ui_fmt_size(b, sizeof(b), us.beam_total);
    snprintf(s, sizeof(s), "%s of %s", a, b);
    char pct[6];
    snprintf(pct, sizeof(pct), "%d%%", ui_percent(us.beam_done, us.beam_total));
    row(5, s, pct);
    ui_fmt_bar(s, sizeof(s), COLS, us.beam_done, us.beam_total);
    display_text(0, 6, s);
}

static void draw_wifi(void)
{
    char s[COLS + 1], saved[WIFI_SSID_MAX + 1];
    if (scan_wait) {
        title("Wi-Fi", "");
        display_text(0, 3, "Scanning");
        return;
    }
    snprintf(s, sizeof(s), "%d found", nnets);
    title("Wi-Fi", s);
    wifi_saved_ssid(saved);
    bool have_saved = saved[0] != 0;
    for (int i = 0; i < LIST_ROWS && list.top + i < nnets + 2; i++) {
        int item = list.top + i;
        if (item == nnets) {
            row(1 + i, " Rescan", "");
        } else if (item == nnets + 1) {
            row(1 + i, " Other...", "");
        } else {
            // '>' for the saved network, '*' for a password, then bars.
            const wifi_net *n = &nets[item];
            char bars[8], right[12], name[COLS + 1];
            ui_fmt_bars(bars, sizeof(bars), n->rssi);
            snprintf(right, sizeof(right), "%c%s", n->secured ? '*' : ' ', bars);
            bool mine = have_saved && strcmp(saved, n->ssid) == 0;
            snprintf(name, sizeof(name), "%c%.*s", mine ? '>' : ' ', COLS - 7, n->ssid);
            row(1 + i, name, right);
        }
        if (item == list.sel) {
            display_invert_row(1 + i);
        }
    }
}

static void draw_text(void)
{
    char s[COLS + 1], n[8];
    title(entry_web ? "Web password" : entry_ssid ? "Network name" : "Password", "done");
    snprintf(n, sizeof(n), "%d", entry.len);
    row(1, entry_web ? "user pollen" : entry_ssid ? "" : join_ssid, n);
    ui_text_view(&entry, s, sizeof(s), COLS);
    display_text(0, 3, s);
    ui_text_strip(&entry, s, sizeof(s), COLS);
    display_text(0, 5, s);
    row(7, "del", ui_charset_name((entry.set + 1) % UI_SETS));
}

static void draw_join(void)
{
    char s[COLS + 1];
    title("Wi-Fi", "");
    switch (join_st) {
    case JOIN_WAIT:
        display_text(0, 2, "Connecting to");
        display_text(0, 3, join_ssid);
        snprintf(s, sizeof(s), "%lu s", (unsigned long)((now_ms() - join_at) / 1000));
        display_text(0, 5, s);
        break;
    case JOIN_UP:
        display_text(0, 2, "Connected to");
        display_text(0, 3, join_ssid);
        fmt_ip(s, sizeof(s), wifi_ip());
        display_text(0, 4, s);
        break;
    case JOIN_FAILED:
        display_text(0, 2, join_fail == WIFI_FAIL_PASSWORD ? "Wrong password"
                         : join_fail == WIFI_FAIL_NOT_FOUND ? "Network not found"
                         : join_fail == WIFI_FAIL_TIMEOUT ? "No answer in 20 s"
                         : "Couldn't connect");
        display_text(0, 3, join_ssid);
        display_text(0, 6, "Press to try again");
        break;
    }
}

static void draw_confirm(void)
{
    static const char *text[][2] = {
        [ACT_CANCEL_BEAM] = {"Cancel the beam?", ""},
        [ACT_HANG_UP] = {"Hang up the call?", ""},
        [ACT_FORGET_WIFI] = {"Forget the Wi-Fi", "network?"},
        [ACT_FORMAT] = {"Format storage?", "Erases every file."},
        [ACT_FORMAT_SURE] = {"Really erase inbox", "and outbox?"},
        [ACT_DISCARD_TEXT] = {"Throw away what", "you typed?"},
    };
    title("Confirm", "");
    display_text(0, 2, text[confirm_act][0]);
    display_text(0, 3, text[confirm_act][1]);
    display_text(0, 6, "Press to confirm");
}

static void draw(void)
{
    display_clear();
    switch (scr) {
    case SCR_STATUS: draw_status(); break;
    case SCR_INBOX: draw_files("Inbox"); break;
    case SCR_OUTBOX: draw_files("Outbox"); break;
    case SCR_SETTINGS: draw_settings(); break;
    case SCR_INFO: draw_info(); break;
    case SCR_PHONE: draw_phonebook(); break;
    case SCR_BEAM: draw_beam(); break;
    case SCR_CONFIRM: draw_confirm(); break;
    case SCR_MESSAGE:
        display_text(0, 3, msg[0]);
        display_text(0, 4, msg[1]);
        break;
    case SCR_WIFI: draw_wifi(); break;
    case SCR_TEXT: draw_text(); break;
    case SCR_JOIN: draw_join(); break;
    }
    display_flush();
}

// --- Input ---

static void do_confirmed(void)
{
    scr = back_to;
    switch (confirm_act) {
    case ACT_CANCEL_BEAM:
        // Only the beam the confirm was about.
        if (us.beaming && us.beam_starts == cancel_starts) {
            control_cancel(cancel_id);
        }
        break;
    case ACT_HANG_UP:
        control_hang_up();
        break;
    case ACT_FORGET_WIFI:
        wifi_forget();
        message("Wi-Fi forgotten", "", SCR_SETTINGS);
        break;
    case ACT_FORMAT:
        confirm(ACT_FORMAT_SURE, back_to);
        break;
    case ACT_DISCARD_TEXT:
        leave_entry(entry_web ? SCR_SETTINGS : SCR_WIFI);
        break;
    case ACT_FORMAT_SURE:
        if (!storage_owned()) {
            show_now("Getting the drive", "from the computer");
        }
        control_result res = control_format();
        flush_input();
        if (res == CONTROL_OK) {
            message("Formatting", "", SCR_STATUS);
        } else {
            message("The computer has", "the drive", SCR_SETTINGS);
        }
        break;
    }
}

static void press_setting(void)
{
    switch (list.sel) {
    case SET_INBOX:
        open_inbox();
        break;
    case SET_WIFI:
        open_wifi();
        break;
    case SET_TZ:
        message("Set from the serial", "console: tz", SCR_SETTINGS);
        break;
    case SET_FORGET:
        confirm(ACT_FORGET_WIFI, SCR_SETTINGS);
        break;
    case SET_TIMEOUT:
        timeout_min = ui_timeout_next(timeout_min);
        save_u8("scr_off", timeout_min);
        break;
    case SET_CONTRAST:
        contrast = (contrast + 1) % UI_CONTRAST_LEVELS;
        display_contrast(ui_contrast_value(contrast));
        save_u8("contrast", contrast);
        break;
    case SET_FORMAT:
        confirm(ACT_FORMAT, SCR_SETTINGS);
        break;
    case SET_PHONE:
        open_phonebook();
        break;
    case SET_WEBPASS:
        open_web_entry();
        break;
    case SET_INFO:
        scr = SCR_INFO;
        break;
    }
}

static void press_cancel(void)
{
    if (us.beaming) {
        cancel_starts = us.beam_starts;
        cancel_id = us.beam_id;
        confirm(ACT_CANCEL_BEAM, scr);
    } else if (us.call_active) {
        confirm(ACT_HANG_UP, scr);
    } else {
        message("Nothing to cancel", "", scr);
    }
}

static void on_input(const input_event *ev)
{
    bool press = ev->type == INPUT_ENC_DOWN;
    bool step = ev->type == INPUT_ENC_STEP;
    int btn = ev->type == INPUT_BTN_DOWN ? ev->gpio : -1;

    // A confirm takes a press; anything else backs out and does nothing more.
    if (scr == SCR_CONFIRM) {
        if (press) {
            do_confirmed();
        } else {
            scr = back_to;
        }
        return;
    }
    if (scr == SCR_MESSAGE) {
        scr = back_to;
        return;
    }
    if (scr == SCR_TEXT) {
        text_input(ev, btn);
        return;
    }
    if (btn == BTN_HOME && scr == SCR_WIFI) {
        open_settings();
        return;
    }
    if (btn == BTN_HOME && scr == SCR_JOIN) {
        scr = SCR_WIFI;
        return;
    }
    if (btn == BTN_HOME) {
        scr = SCR_STATUS;
        return;
    }
    if (btn == BTN_OUTBOX) {
        open_outbox();
        return;
    }
    if (btn == BTN_SETTINGS) {
        open_settings();
        return;
    }
    if (btn == BTN_CANCEL) {
        press_cancel();
        return;
    }
    switch (scr) {
    case SCR_STATUS:
        // A press only: a turn mustn't take the drive from the computer.
        if (press) {
            open_inbox();
        }
        break;
    case SCR_INBOX:
        if (step) {
            ui_list_move(&list, ev->value);
        }
        break;
    case SCR_OUTBOX:
        if (step) {
            ui_list_move(&list, ev->value);
        } else if (press) {
            start_beam();
        }
        break;
    case SCR_SETTINGS:
        if (step) {
            ui_list_move(&list, ev->value);
        } else if (press) {
            press_setting();
        }
        break;
    case SCR_INFO:
        if (press) {
            open_settings();
        }
        break;
    case SCR_PHONE:
        if (step) {
            ui_list_move(&list, ev->value);
        } else if (press) {
            open_settings();
        }
        break;
    case SCR_WIFI:
        if (step) {
            ui_list_move(&list, ev->value);
        } else if (press && !scan_wait) {
            press_network();
        }
        break;
    case SCR_JOIN:
        if (press && join_st == JOIN_UP) {
            scr = SCR_STATUS;
        } else if (press && join_st == JOIN_FAILED) {
            if (join_secured) {
                open_entry(false);
            } else {
                join("");
            }
        }
        break;
    case SCR_BEAM:
        // Once the result is up a press goes back to the list.
        if (press && us.beam_done_id == beam_my_id) {
            open_outbox();
        }
        break;
    default:
        break;
    }
}

static void ui_task(void *arg)
{
    oled = display_init();
    if (oled) {
        ESP_LOGI(TAG, "OLED answered at 0x%02X", display_address());
        display_contrast(ui_contrast_value(contrast));
    } else {
        ESP_LOGW(TAG, "OLED didn't answer at 0x3C or 0x3D, console only");
    }
    uis_get(&us);
    wake_seen = us.wake_seq;
    last_input_ms = now_ms();
    uistate prev;
    memcpy(&prev, &us, sizeof(us));   // memcpy both ways so padding compares equal
    uint32_t drawn_at = 0;
    bool dirty = true;
    for (;;) {
        input_event ev;
        bool got = false;
        if (have_input) {
            got = input_get(&ev, pdMS_TO_TICKS(100));
        } else {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        uint32_t now = now_ms();
        uis_get(&us);
        bool acts = got && (ev.type == INPUT_ENC_STEP || ev.type == INPUT_ENC_DOWN ||
                            ev.type == INPUT_BTN_DOWN);
        if (acts) {
            last_input_ms = now;
            if (asleep) {
                // The first input only wakes the screen.
                asleep = false;
                display_power(true);
            } else {
                on_input(&ev);
            }
            dirty = true;
        }
        if (us.wake_seq != wake_seen) {
            wake_seen = us.wake_seq;
            last_input_ms = now;
            if (asleep) {
                asleep = false;
                display_power(true);
                if (scr == SCR_TEXT || scr == SCR_CONFIRM) {
                    ui_text_clear(&entry);
                }
                scr = SCR_STATUS;
                dirty = true;
            }
        }
        // A beam in either direction keeps the screen on.
        if (us.beaming || us.receiving) {
            last_input_ms = now;
        }
        // A file saved while the inbox is open: list it again.
        if (us.recv_seq != recv_seen && scr == SCR_INBOX) {
            open_inbox();
            dirty = true;
        }
        if (scan_tick(now)) {
            dirty = true;
        }
        if (join_tick()) {
            dirty = true;
        }
        if (scr == SCR_MESSAGE && now - msg_at >= MSG_MS) {
            scr = back_to;
            dirty = true;
        }
        if (!oled) {
            continue;
        }
        if (!asleep && ui_sleep_due(now, last_input_ms, timeout_min)) {
            asleep = true;
            display_power(false);
            continue;
        }
        if (asleep) {
            continue;
        }
        bool changed = memcmp(&us, &prev, sizeof(us)) != 0 ||
                       (scr == SCR_JOIN && join_st == JOIN_WAIT);
        if (dirty || (changed && now - drawn_at >= FAST_MS) || now - drawn_at >= SLOW_MS) {
            draw();
            drawn_at = now;
            memcpy(&prev, &us, sizeof(us));
            dirty = false;
        }
    }
}

void ui_start(void)
{
    load_settings();
    files = heap_caps_malloc(MAX_FILES * sizeof(file_entry), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!files) {
        files = malloc(MAX_FILES * sizeof(file_entry));
    }
    have_input = input_init();
    if (!have_input) {
        ESP_LOGE(TAG, "input setup failed");
    }
    // Core 0: the irda task has core 1 to itself for IrLAP timing.
    xTaskCreatePinnedToCore(ui_task, "ui", 6144, NULL, 1, NULL, 0);
}

void ui_print_input(void)
{
    input_state st;
    input_get_state(&st);
    printf("input: encoder %ld steps, raw %ld (%d per detent), switch GPIO %d %s\n",
           (long)st.steps, (long)st.raw, INPUT_COUNTS_PER_DETENT, INPUT_ENC_SW,
           st.sw ? "down" : "up");
    for (int i = 0; i < INPUT_NBUTTONS; i++) {
        printf("input: button GPIO %d %s\n", input_button_gpio[i], st.btn[i] ? "down" : "up");
    }
    printf("input: OLED %s\n", display_address() ? "answered" : "not found");
}
