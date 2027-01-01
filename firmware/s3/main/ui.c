// SPDX-License-Identifier: GPL-3.0-or-later
// See ui.h. Controls: the encoder moves the highlight and its press picks;
// on home it turns through the pages and the press opens the inbox (the
// flash drive from the storage page in Flash drive mode). Top left goes
// home, or back from the Wi-Fi, beam-to and flash drive screens (up a
// folder on the drive), top right to the outbox (the inbox from the
// outbox, nothing on beam-to), bottom left to settings, bottom right stops
// a beam or hangs up a call after a confirm. On the inbox in Flash drive
// mode the press copies the file to the drive. Text entry has its own
// buttons (see text_input). A pop-up note takes the next input only to go
// away.
#include "ui.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_system.h"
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
#include "saver.h"
#include "storage.h"
#include "tzlist.h"
#include "uidraw.h"
#include "uimodel.h"
#include "uistate.h"
#include "led.h"
#include "led_model.h"
#include "pair.h"
#include "tls.h"
#include "webproxy.h"
#include "wifi.h"
#include "usbfiles.h"
#include "usbhost.h"
#include "hostlink.h"
#include "irtcp.h"

static const char *TAG = "ui";

#define COLS UI_COLS
#define LIST_ROWS UI_LIST_ROWS

#define BTN_HOME     18          // top left
#define BTN_OUTBOX   8           // top right
#define BTN_SETTINGS 42          // bottom left
#define BTN_CANCEL   41          // bottom right

#define NVS_NS "pollen"
#define NOTE_MS 3000             // a pop-up note goes after this long

// Screen updates: at most every FAST_MS while things change or move on
// screen, else every second.
#define FAST_MS 100
#define SLOW_MS 1000
// File counts for the storage page, read again this often while it shows.
#define COUNT_MS 5000

// A scan that hasn't ended by then has failed. wifi.c stops it at 15 s,
// so this is only a backstop.
#define SCAN_TIMEOUT_MS 20000

// A directory listing, in PSRAM. Longer names are left out.
#define MAX_FILES 100
#define FILE_NAME_MAX UI_FILE_NAME_MAX
typedef ui_file file_entry;

// All of this belongs to the UI task.
static bool oled;
static bool have_input;
static file_entry *files;
static int nfiles;
static phonebook *book;           // the phone book screen's copy, in PSRAM
static ui_list list;              // the list on screen: files or settings
static screen_id scr;
static screen_id back_to;         // where a confirm returns
static action confirm_act;
static bool note_on;              // a pop-up note is up
static bool note_held;            // ...and is a held one (uis_event_hold)
static char note[UIS_TEXT_MAX];
static uint32_t note_at;
static uint32_t last_seen;        // uistate's last_seq the notes have shown
static int page;                  // home page
static uint32_t slide_at;         // when the sliding text last changed
static uint32_t slide_key = 1;    // ...screen, page, highlight and beam name, to see it change
static uint32_t beam_my_id;       // our send's id, from control_send
static uint32_t cancel_starts;    // beam_starts when the cancel confirm opened
static uint32_t cancel_id;        // ...and that send's id
static uint16_t cancel_gen;       // the host claim the take-back confirm is about
static uint32_t recv_seen;        // recv_seq the inbox list has
static char beam_file[FILE_NAME_MAX];
static uistate us;                // copy of the IrDA state, each pass
static uint32_t wake_seen;
static ui_screen_mode mode;       // on, the screensaver or off
static bool led_screen_on, led_saver_on, led_wifi_setup;   // what uistate has for the LED
static uint64_t last_input_ms;   // 64-bit, so idle time never wraps
static uint64_t woke_at;          // when an input last woke the screen
static bool woke;
static uint8_t timeout_min = UI_TIMEOUT_DEFAULT;
static uint8_t saver_style = SAVER_DEFAULT;
static uint16_t saver_secs = UI_SAVER_AFTER_DEFAULT;
static saver sv;                  // the screensaver while it runs
static uint32_t saver_ms;         // ...when it was last stepped
static uint32_t saver_landed;     // ...landings passed on to uistate
static bool unread;               // a file came in since the last input
static uint32_t unread_seq;       // recv_seq it was checked at
static uint8_t contrast = UI_CONTRAST_DEFAULT;

// Activity on home: the call's start, its throughput each second, and the
// speed of a beam either way.
static bool call_was;
static uint32_t call_at;
static ui_hist hist;
static ui_rate rate;
static uint32_t rate_starts;      // beam_starts the rate is for
static bool rate_recv;            // ...or a receive
static uint32_t tick_at;          // last once-a-second sample
static bool wifi_was_up;

// File counts, from the last listing or count; -1 if not known.
static int inbox_n = -1, outbox_n = -1;
static uint32_t counted_at;

// Who to beam to: the discovery's id and the file picked, and where it was
// picked (the outbox or the flash drive), to go back to.
static uint32_t find_my_id;
static char pick_path[sizeof(USBHOST_BASE) + UI_DRIVE_DIR_MAX + FILE_NAME_MAX];
_Static_assert(sizeof(pick_path) <= CONTROL_PATH_MAX, "a picked path must fit a send");
static screen_id pick_from = SCR_OUTBOX;
static ui_list pick_list;         // the list it was picked from, as it was

// The flash drive: the folder on screen, the file picked in it and the
// mount it was read from (usbhost_seq). usb_mode_next is the mode a USB
// mode confirm changes to.
static char drive_dir[UI_DRIVE_DIR_MAX];
static uint32_t drive_size;
static uint32_t drive_seq;
static uint8_t usb_mode_next;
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
static bool qr_full;            // the network QR is up full screen
static ui_dt dt;                  // the clock being set
static char devs[PAIR_MAX][PAIR_ID_MAX + 1];   // paired devices on screen
static int ndev;
static char pair_id[PAIR_ID_MAX + 1];          // a new device, its key on screen
static char pair_lines[2][PAIR_KEY_LINE];      // ...wiped when it goes
static char confirm_name[PAIR_ID_MAX + 1];     // the device a remove confirm is for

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
    if (nvs_get_u8(h, "saver", &v) == ESP_OK && v < SAVER_STYLES) {
        saver_style = v;
    }
    uint16_t secs;
    if (nvs_get_u16(h, "saver_t", &secs) == ESP_OK && ui_saver_after_valid(secs)) {
        saver_secs = secs;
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

static void save_u16(const char *key, uint16_t v)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u16(h, key, v);
        nvs_commit(h);
        nvs_close(h);
    }
}

// --- Helpers ---

static void draw(void);

static void show_note(const char *text)
{
    snprintf(note, sizeof(note), "%s", text);
    note_on = true;
    note_held = false;
    note_at = now_ms();
}

// A note over screen then: two parts, joined with a space.
static void message(const char *a, const char *b, screen_id then)
{
    char t[UIS_TEXT_MAX + 8];
    snprintf(t, sizeof(t), "%s%s%s", a, b[0] ? " " : "", b);
    show_note(t);
    scr = then;
}

// Shows a note now, before something that blocks (taking the drive). It
// goes when the call returns.
static void show_now(const char *a, const char *b)
{
    message(a, b, scr);
    draw();
    note_on = false;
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
        show_now("Getting the drive", "");
    }
    bool got = storage_acquire_wait(CONTROL_TAKE_MS);
    flush_input();
    if (!got) {
        message("Drive: computer", "", SCR_STATUS);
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
    if (nfiles < MAX_FILES) {
        if (strcmp(dir, STORAGE_INBOX) == 0) {
            inbox_n = nfiles;
        } else {
            outbox_n = nfiles;
        }
    }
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

static int set_group = SG_NONE;   // the settings group open, or SG_NONE for the list

static void open_devices(const char *name);

// The list of groups, with the highlight on group.
static void open_groups(int group)
{
    webpass_on = web_pass_is_set();
    set_group = SG_NONE;
    ui_list_init(&list, SG_COUNT, LIST_ROWS);
    ui_list_move(&list, group);
    scr = SCR_SETTINGS;
}

// Opens a group, with the highlight on row sel. Paired devices and About
// have their own screens.
static void open_group(int group, int sel)
{
    const int *items;
    int n = ui_set_items(group, &items);
    webpass_on = web_pass_is_set();
    if (group == SG_PAIRED) {
        open_devices(NULL);
        return;
    }
    if (group == SG_ABOUT) {
        set_group = SG_ABOUT;
        ui_list_init(&list, UI_INFO_ROWS, LIST_ROWS);
        scr = SCR_INFO;
        return;
    }
    set_group = group;
    ui_list_init(&list, n, LIST_ROWS);
    ui_list_move(&list, sel);
    scr = SCR_SETTINGS;
}

// The settings list again, from the Settings button. In a group it goes up
// to the list of groups.
static void open_settings(void)
{
    bool in_group = scr == SCR_SETTINGS || scr == SCR_DEVICES || scr == SCR_INFO;
    open_groups(in_group && set_group != SG_NONE ? set_group : 0);
}

// The group list with the highlight on group, from a screen the group opened.
static void back_to_group(int group)
{
    open_groups(group);
}

// Back to the group that holds item, with the highlight on it.
static void back_to_setting(int item)
{
    for (int g = 0; g < SG_COUNT; g++) {
        const int *items;
        int n = ui_set_items(g, &items);
        for (int i = 0; i < n; i++) {
            if (items[i] == item) {
                open_group(g, i);
                return;
            }
        }
    }
    open_groups(0);
}

// --- Paired devices ---

// Pair a device and the device list, with the highlight on name if it's there.
static void open_devices(const char *name)
{
    ndev = pair_names(devs);
    set_group = SG_PAIRED;
    ui_list_init(&list, ndev + 1, LIST_ROWS);      // Pair a device is row 0
    for (int i = 0; name && i < ndev; i++) {
        if (strcmp(devs[i], name) == 0) {
            ui_list_move(&list, i + 1);
        }
    }
    scr = SCR_DEVICES;
}

// Pairs a new device and shows its key until a press.
static void start_pair(void)
{
    uint8_t key[PAIR_KEY_LEN];
    pair_result r = pair_new(pair_id, key);
    if (r == PAIR_FULL) {
        message("8 devices already,", "remove one first", SCR_DEVICES);
        return;
    }
    if (r != PAIR_OK) {
        message("Couldn't save it", "", SCR_DEVICES);
        return;
    }
    pairlist_key_lines(key, pair_lines[0], pair_lines[1]);
    pairlist_wipe(key, sizeof(key));
    scr = SCR_PAIR_KEY;
}

// --- IR host on Wi-Fi ---

_Static_assert(sizeof(((ui_view *)0)->ir_fp[0]) == IRK_FP_LINE, "fingerprint line");
_Static_assert(sizeof(((ui_view *)0)->ir_key) == IRK_KEY_LEN + 1, "IR key");

static void fill_irhost(ui_view *v)
{
    irtcp_state st;
    irtcp_status(&st);
    v->irhost_on = st.on;
    v->irhost_making = st.making;
    irtcp_key(v->ir_key);
}

static void open_ir_key(void)
{
    irtcp_state st;
    irtcp_status(&st);
    if (st.making) {
        message("Making the key,", "try again soon", SCR_SETTINGS);
    } else if (!st.ready) {
        message("Turn on IR host", "on Wi-Fi first", SCR_SETTINGS);
    } else {
        scr = SCR_IR_KEY;
    }
}

static void leave_pair_key(void)
{
    pairlist_wipe(pair_lines, sizeof(pair_lines));
    open_devices(pair_id);
}

// --- Clock and time zone ---

static void open_date(void)
{
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    ui_dt_init(&dt, &tm);
    scr = SCR_DATE;
}

// Sets the clock from the fields, read as local time in the current zone.
static void date_done(void)
{
    time_t t = ui_dt_to_epoch(&dt);
    struct timeval tv = {.tv_sec = t, .tv_usec = 0};
    if (t == (time_t)-1 || settimeofday(&tv, NULL) != 0) {
        back_to_setting(SET_DATE);
        message("Couldn't set the clock", "", SCR_SETTINGS);
        return;
    }
    ESP_LOGI(TAG, "clock set to %04d-%02d-%02d %02d:%02d local", dt.year, dt.month, dt.day,
             dt.hour, dt.minute);
    back_to_setting(SET_DATE);
    message("Clock set", "", SCR_SETTINGS);
}

// The list has a Custom row first when the saved zone isn't one of ours.
static int tz_custom(void)
{
    char cur[TZ_MAX + 1];
    tz_copy(cur, sizeof(cur));
    return tz_find(cur) < 0 ? 1 : 0;
}

static void open_tz(void)
{
    char cur[TZ_MAX + 1];
    tz_copy(cur, sizeof(cur));
    int z = tz_find(cur);
    int custom = z < 0 ? 1 : 0;
    ui_list_init(&list, tz_zone_count + custom, LIST_ROWS);
    if (z > 0) {
        ui_list_move(&list, z);
    }
    scr = SCR_TZ;
}

static void press_tz(void)
{
    int custom = tz_custom();
    int z = list.sel - custom;
    if (z >= 0 && z < tz_zone_count) {
        if (!tz_set(tz_zones[z].posix)) {
            message("Couldn't save it", "", SCR_TZ);
            return;
        }
        ESP_LOGI(TAG, "time zone %s", tz_zones[z].posix);
    }
    back_to_setting(SET_TZ);
}

// Counts the regular files in dir, -1 if it can't be read. Holding the
// volume.
static int count_dir(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d) {
        return -1;
    }
    int n = 0;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] != '.' && de->d_type != DT_DIR) {
            n++;
        }
    }
    closedir(d);
    return n;
}

// The storage page's counts, only when Pollen has the drive already: never
// takes it from the computer for a turn of the encoder.
static void count_files(void)
{
    storage_state st;
    storage_status(&st);
    if (st.host || !st.owned || !st.available) {
        return;
    }
    storage_acquire();
    if (storage_owned() && storage_available()) {
        inbox_n = count_dir(STORAGE_INBOX);
        outbox_n = count_dir(STORAGE_OUTBOX);
    }
    storage_release();
}

// Looks for PDAs to beam the highlighted file to.
static void find_pdas(void)
{
    control_discover(&find_my_id);
    ui_list_init(&list, 1, LIST_ROWS);
    scr = SCR_PICK;
}

static void pick_file(void)
{
    if (list.sel >= nfiles) {
        return;
    }
    pick_list = list;
    pick_from = SCR_OUTBOX;
    snprintf(beam_file, sizeof(beam_file), "%s", files[list.sel].name);
    snprintf(pick_path, sizeof(pick_path), STORAGE_OUTBOX "/%s", beam_file);
    find_pdas();
}

// Back to the list the beam's file was picked from, as it was.
static void back_to_pick(void)
{
    scr = pick_from;
    list = pick_list;
    ui_list_set_count(&list, nfiles);
}

static void start_beam(uint32_t addr);

// From the UI loop: the discovery's result turns into the list.
static bool pick_tick(void)
{
    static uint32_t shown;
    if (scr != SCR_PICK || us.found_id != find_my_id || shown == find_my_id) {
        return false;
    }
    shown = find_my_id;
    // Only one PDA in range: beam to it without asking.
    if (us.found_n == 1) {
        start_beam(us.found[0].addr);
        return true;
    }
    ui_list_init(&list, us.found_n ? us.found_n + 1 : 1, LIST_ROWS);
    return true;
}

static void start_beam(uint32_t addr)
{
    if (!storage_owned()) {
        show_now("Getting the drive", "");
    }
    control_result res = control_send(pick_path, addr, &beam_my_id);
    flush_input();
    if (res == CONTROL_OK) {
        scr = SCR_BEAM;
        return;
    }
    back_to_pick();
    switch (res) {
    case CONTROL_NO_DRIVE:
        message("Drive: computer", "", scr);
        break;
    case CONTROL_NO_STORAGE:
        message("No storage, format", "it in settings", scr);
        break;
    case CONTROL_NO_FLASH:
        message("No flash drive", "", scr);
        break;
    case CONTROL_EMPTY:
        message("The file is empty", "", scr);
        break;
    default:
        message("The file is gone", "", scr);
        break;
    }
}

static void press_pick(void)
{
    bool waiting = us.found_id != find_my_id;
    if (waiting) {
        return;
    }
    if (list.sel < us.found_n) {
        start_beam(us.found[list.sel].addr);
    } else {
        find_pdas();
    }
}

// --- Flash drive ---

static int drive_order(const void *a, const void *b)
{
    const file_entry *x = a, *y = b;
    return udrive_order(x->dir, x->name, y->dir, y->name);
}

// Reads the folder drive_dir on the flash drive into files, folders first.
// Leaves files empty when no drive is mounted; a folder that's gone goes
// back to the root.
static void load_drive(void)
{
    nfiles = 0;
    drive_seq = usbhost_seq();
    if (!files || !usbhost_acquire()) {
        drive_dir[0] = 0;
        return;
    }
    char path[sizeof(USBHOST_BASE) + UI_DRIVE_DIR_MAX + FILE_NAME_MAX + 2];
    snprintf(path, sizeof(path), USBHOST_BASE "/%s", drive_dir);
    DIR *d = opendir(path);
    if (!d && drive_dir[0]) {
        drive_dir[0] = 0;
        d = opendir(USBHOST_BASE);
    }
    if (d) {
        struct dirent *de;
        while (nfiles < MAX_FILES && (de = readdir(d))) {
            size_t len = strlen(de->d_name);
            if (udrive_hidden(de->d_name) || len >= FILE_NAME_MAX) {
                continue;
            }
            file_entry *f = &files[nfiles];
            memcpy(f->name, de->d_name, len + 1);
            f->dir = de->d_type == DT_DIR;
            f->size = 0;
            f->mtime = 0;
            if (!f->dir) {
                struct stat st;
                snprintf(path, sizeof(path), USBHOST_BASE "/%s%s%s", drive_dir,
                         drive_dir[0] ? "/" : "", f->name);
                if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
                    continue;
                }
                f->size = (uint32_t)st.st_size;
                f->mtime = st.st_mtime;
            }
            nfiles++;
        }
        closedir(d);
    }
    usbhost_release();
    qsort(files, nfiles, sizeof(file_entry), drive_order);
}

static void open_drive(void)
{
    drive_dir[0] = 0;
    load_drive();
    ui_list_init(&list, nfiles, LIST_ROWS);
    scr = SCR_DRIVE;
}

// Up a folder, with the highlight on the one we came out of.
static void drive_up(void)
{
    char came[FILE_NAME_MAX];
    snprintf(came, sizeof(came), "%s", upath_last(drive_dir));
    upath_up(drive_dir);
    load_drive();
    ui_list_init(&list, nfiles, LIST_ROWS);
    for (int i = 0; i < nfiles; i++) {
        if (files[i].dir && strcmp(files[i].name, came) == 0) {
            ui_list_move(&list, i);
            break;
        }
    }
}

static void press_drive(void)
{
    if (list.sel >= nfiles) {
        return;
    }
    const file_entry *f = &files[list.sel];
    if (f->dir) {
        char next[UI_DRIVE_DIR_MAX];
        if (!upath_join(next, sizeof(next), drive_dir, f->name)) {
            message("Too deep for Pollen", "", SCR_DRIVE);
            return;
        }
        memcpy(drive_dir, next, sizeof(drive_dir));
        load_drive();
        ui_list_init(&list, nfiles, LIST_ROWS);
        return;
    }
    pick_list = list;
    snprintf(beam_file, sizeof(beam_file), "%s", f->name);
    drive_size = f->size;
    ui_list_init(&list, 2, LIST_ROWS);
    scr = SCR_DRIVE_FILE;
}

// The file picked on the drive, as a full path. False if it won't fit.
static bool drive_path(char *out, size_t size)
{
    int n = snprintf(out, size, USBHOST_BASE "/%s%s%s", drive_dir, drive_dir[0] ? "/" : "", beam_file);
    return n > 0 && (size_t)n < size;
}

// Copies the file picked on the drive into the outbox.
static void drive_copy_out(void)
{
    char src[sizeof(pick_path)], made[FILE_NAME_MAX];
    scr = SCR_DRIVE;
    list = pick_list;
    if (!drive_path(src, sizeof(src))) {
        message("Copy failed", "", SCR_DRIVE);
        return;
    }
    show_now("Copying", "");
    bool ok = false;
    if (storage_acquire_wait(CONTROL_TAKE_MS)) {
        if (storage_available() && usbhost_acquire()) {
            ok = usbhost_copy(src, STORAGE_OUTBOX, made, sizeof(made));
            usbhost_release();
            storage_refresh_free();
        }
        storage_release();
    }
    flush_input();
    if (ok && outbox_n >= 0) {
        outbox_n++;
    }
    message(ok ? "Copied to outbox" : "Copy failed", "", SCR_DRIVE);
}

static void press_drive_file(void)
{
    if (list.sel == 0) {
        if (!drive_path(pick_path, sizeof(pick_path))) {
            scr = SCR_DRIVE;
            list = pick_list;
            message("The name is too long", "", SCR_DRIVE);
            return;
        }
        pick_from = SCR_DRIVE;
        find_pdas();
    } else {
        drive_copy_out();
    }
}

// The inbox's press in Flash drive mode: copies the file to the drive's
// Pollen/inbox.
static void inbox_to_drive(void)
{
    if (list.sel >= nfiles || usbhost_mode() != USB_MODE_DRIVE) {
        return;
    }
    if (!usbhost_mounted()) {
        message("No flash drive", "", SCR_INBOX);
        return;
    }
    char src[sizeof(STORAGE_INBOX) + FILE_NAME_MAX + 1], made[FILE_NAME_MAX];
    snprintf(src, sizeof(src), STORAGE_INBOX "/%s", files[list.sel].name);
    show_now("Copying", "");
    bool ok = false;
    if (storage_acquire_wait(CONTROL_TAKE_MS)) {
        if (usbhost_acquire()) {
            ok = usbhost_make_inbox() && usbhost_copy(src, USBHOST_INBOX, made, sizeof(made));
            usbhost_refresh_free();
            usbhost_release();
        }
        storage_release();
    }
    flush_input();
    message(ok ? "Copied to drive" : "Copy failed", "", SCR_INBOX);
}

// From the UI loop: a drive plugged in or pulled while its screens show.
static bool drive_tick(void)
{
    if ((scr != SCR_DRIVE && scr != SCR_DRIVE_FILE) || usbhost_seq() == drive_seq) {
        return false;
    }
    if (scr == SCR_DRIVE_FILE || !usbhost_mounted()) {
        drive_dir[0] = 0;
    }
    load_drive();
    ui_list_init(&list, nfiles, LIST_ROWS);
    scr = SCR_DRIVE;
    return true;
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

// --- Drawing ---

// The view handed to uidraw; only the current screen's parts are filled.
static ui_view view;

static void fill_status(ui_view *v)
{
    time_t now = time(NULL);
    localtime_r(&now, &v->now);
    v->wifi = wifi_get(v->wifi_ssid);
    v->wifi_ip = wifi_ip();
    pppserver_state ps;
    pppserver_status(&ps);
    v->ppp_line = ps.line;
    v->ppp_in = ps.bytes_in;
    v->ppp_out = ps.bytes_out;
    bbs_state bs;
    bbs_status(&bs);
    v->bbs_connected = bs.connected;
    snprintf(v->bbs_name, sizeof(v->bbs_name), "%s", bs.name);
    storage_state st;
    storage_status(&st);
    v->usb_host = st.host;
    v->usb_host_has = st.host_has;
    v->usb_owned = st.owned;
    v->usb_available = st.available;
    v->free_kb = storage_free_kb();
    v->total_kb = storage_total_kb();
    v->usb_mode = usbhost_mode();
    v->stick = usbhost_get_state();
    v->stick_free_kb = usbhost_free_kb();
    v->stick_total_kb = usbhost_total_kb();
    v->save_to = usbhost_save_to();
    v->inbox_n = inbox_n;
    v->outbox_n = outbox_n;
    v->wifi_rssi = wifi_rssi();
    v->bbs_in = bs.bytes_in;
    v->bbs_out = bs.bytes_out;
    v->call_secs = us.call_active ? (now_ms() - call_at) / 1000 : 0;
    v->hist = &hist;
    v->rate_bps = ui_rate_bps(&rate);
    // Data on the move: a beam either way, or call bytes in the last second.
    v->ir_moving = us.beaming ? us.beam_stage == BEAM_SENDING
                   : us.receiving || (us.call_active && ui_hist_get(&hist, 0) > 0);
    hostlink_owner_t ho = hostlink_owner();
    v->ir_host = ho.holder != IRH_HOLDER_NONE;
    v->ir_raw = v->ir_host && ho.mode == IRH_MODE_RAW;
    v->page = page;
    v->qr_full = qr_full;
}

static void fill_info(ui_view *v)
{
    const esp_app_desc_t *app = esp_app_get_description();
    snprintf(v->version, sizeof(v->version), "%s", app->version);
    snprintf(v->built, sizeof(v->built), "%s", app->date);
    memset(v->mac, 0, sizeof(v->mac));
    esp_efuse_mac_get_default(v->mac);
    v->heap_internal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    v->heap_psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
}

// Fills the view and draws it. True if something on it moves.
static bool draw_view(void)
{
    ui_view *v = &view;
    uint32_t now = now_ms();
    v->scr = scr;
    v->list = list;
    v->us = us;
    v->ms = now;
    // Sliding text slides once more when the screen, page, highlight or the
    // name of the beam in or out changes.
    uint32_t key = (uint32_t)scr * 4096 + (uint32_t)page * 1024 + (uint32_t)list.sel;
    const char *name = us.beaming ? us.beam_name : us.receiving ? us.recv_name : "";
    for (; *name; name++) {
        key = (key ^ (uint8_t)*name) * 16777619u;
    }
    if (key != slide_key) {
        slide_key = key;
        slide_at = now;
    }
    v->slide_ms = now - slide_at;
    // The top bar is on every screen.
    fill_status(v);
    switch (scr) {
    case SCR_STATUS:
        break;
    case SCR_DRIVE:
    case SCR_DRIVE_FILE:
        v->files = files;
        v->nfiles = nfiles;
        snprintf(v->drive_dir, sizeof(v->drive_dir), "%s", drive_dir);
        snprintf(v->beam_file, sizeof(v->beam_file), "%s", beam_file);
        v->beam_size = drive_size;
        break;
    case SCR_INBOX:
    case SCR_OUTBOX:
        v->files = files;
        v->nfiles = nfiles;
        if (scr == SCR_INBOX && nfiles) {
            localtime_r(&files[list.sel].mtime, &v->sel_mtime);
        }
        break;
    case SCR_DATE:
        v->dt = dt;
        tz_copy(v->tz, sizeof(v->tz));
        break;
    case SCR_TZ:
        tz_copy(v->tz, sizeof(v->tz));
        break;
    case SCR_SETTINGS:
        wifi_saved_ssid(v->saved_ssid);
        tz_copy(v->tz, sizeof(v->tz));
        v->webpass_on = webpass_on;
        v->timeout_min = timeout_min;
        v->saver_style = saver_style;
        v->saver_secs = saver_secs;
        v->contrast = contrast;
        v->led = led_get_setting();
        v->tls_on = tls_offload_on();
        v->plain_on = tls_plain_allowed();
        v->proxy_on = webproxy_on();
        v->proxy_pics = (uint8_t)webproxy_pictures();
        v->proxy_picw = (uint16_t)webproxy_picture_width();
        v->proxy_page_kb = (uint8_t)webproxy_page_kb();
        v->proxy_wiki = webproxy_wiki();
        fill_irhost(v);
        v->ndev = pair_count();
        v->set_group = set_group;
        break;
    case SCR_DEVICES:
        v->devs = devs;
        v->ndev = ndev;
        break;
    case SCR_PAIR_KEY:
        snprintf(v->pair_id, sizeof(v->pair_id), "%s", pair_id);
        memcpy(v->pair_key, pair_lines, sizeof(v->pair_key));
        break;
    case SCR_IR_KEY:
        fill_irhost(v);
        irtcp_fingerprint_lines(v->ir_fp);
        break;
    case SCR_INFO:
        fill_info(v);
        break;
    case SCR_PHONE:
        v->book = book;
        break;
    case SCR_BEAM:
    case SCR_PICK:
        snprintf(v->beam_file, sizeof(v->beam_file), "%s", beam_file);
        v->beam_my_id = beam_my_id;
        v->pick_wait = us.found_id != find_my_id;
        break;
    case SCR_CONFIRM:
        v->confirm_act = confirm_act;
        v->usb_mode_next = usb_mode_next;
        snprintf(v->confirm_name, sizeof(v->confirm_name), "%s", confirm_name);
        break;
    case SCR_WIFI:
        v->scan_wait = scan_wait;
        v->nets = nets;
        v->nnets = nnets;
        if (!scan_wait) {
            wifi_saved_ssid(v->saved_ssid);
        }
        break;
    case SCR_TEXT:
        v->entry = &entry;
        v->entry_ssid = entry_ssid;
        v->entry_web = entry_web;
        snprintf(v->join_ssid, sizeof(v->join_ssid), "%s", join_ssid);
        break;
    case SCR_JOIN:
        snprintf(v->join_ssid, sizeof(v->join_ssid), "%s", join_ssid);
        v->join_st = join_st;
        v->join_fail = join_fail;
        v->join_secs = (now - join_at) / 1000;
        break;
    }
    v->note_on = note_on;
    snprintf(v->note, sizeof(v->note), "%s", note);
    v->saver = mode == UI_SCREEN_SAVER ? &sv : NULL;
    v->unread = unread;
    bool moving = uidraw(v);
    display_flush();
    // The key only stays in the view while it's drawn.
    pairlist_wipe(v->pair_key, sizeof(v->pair_key));
    return moving;
}

static void draw(void)
{
    draw_view();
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
    case ACT_TAKE_BACK:
        hostlink_take_back(cancel_gen);
        break;
    case ACT_FORGET_DEVICE: {
        pair_result r = pair_forget(confirm_name);
        open_devices(NULL);
        if (r == PAIR_OK) {
            message("Removed", confirm_name, SCR_DEVICES);
        } else if (r != PAIR_MISSING) {
            message("Couldn't save it", "", SCR_DEVICES);
        }
        break;
    }
    case ACT_FORGET_WIFI:
        wifi_forget();
        wifi_was_up = false;
        message("Wi-Fi forgotten", "", SCR_SETTINGS);
        break;
    case ACT_FORMAT:
        confirm(ACT_FORMAT_SURE, back_to);
        break;
    case ACT_DISCARD_TEXT:
        leave_entry(entry_web ? SCR_SETTINGS : SCR_WIFI);
        break;
    case ACT_USB_MODE: {
        // Not under a file being written either way, by a beam or by the
        // computer.
        storage_state st;
        storage_status(&st);
        if (us.beaming || us.receiving) {
            message("Busy, try after", "the beam", SCR_SETTINGS);
        } else if (st.host_has) {
            message("Unplug the", "computer first", SCR_SETTINGS);
        } else if (!usbhost_mode_save((usb_mode)usb_mode_next)) {
            message("Couldn't save it", "", SCR_SETTINGS);
        } else {
            ESP_LOGI(TAG, "USB mode %s, restarting", usb_mode_name(usb_mode_next));
            show_now("Restarting", "");
            vTaskDelay(pdMS_TO_TICKS(500));
            esp_restart();
        }
        break;
    }
    case ACT_FORMAT_SURE:
        if (!storage_owned()) {
            show_now("Getting the drive", "");
        }
        control_result res = control_format();
        flush_input();
        if (res == CONTROL_OK) {
            message("Formatting", "", SCR_STATUS);
        } else {
            message("Drive: computer", "", SCR_SETTINGS);
        }
        break;
    }
}

static void press_setting(void)
{
    if (set_group == SG_NONE) {
        open_group(list.sel, 0);
        return;
    }
    const int *items;
    ui_set_items(set_group, &items);
    switch (items[list.sel]) {
    case SET_INBOX:
        open_inbox();
        break;
    case SET_WIFI:
        open_wifi();
        break;
    case SET_TZ:
        open_tz();
        break;
    case SET_DATE:
        open_date();
        break;
    case SET_FORGET:
        confirm(ACT_FORGET_WIFI, SCR_SETTINGS);
        break;
    case SET_SAVER:
        saver_style = saver_style_next(saver_style);
        save_u8("saver", saver_style);
        break;
    case SET_SAVER_T:
        saver_secs = ui_saver_after_next(saver_secs);
        save_u16("saver_t", saver_secs);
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
    case SET_LED:
        led_set_setting((led_get_setting() + 1) % LED_LEVELS);
        break;
    case SET_TLS:
        if (!tls_offload_set(!tls_offload_on())) {
            message("Couldn't save it", "", SCR_SETTINGS);
        }
        break;
    case SET_PLAIN:
        if (pair_count() == 0) {
            message("On until a device", "is paired", SCR_SETTINGS);
        } else if (!tls_plain_set(!tls_plain_on())) {
            message("Couldn't save it", "", SCR_SETTINGS);
        }
        break;
    case SET_PROXY:
        if (!webproxy_set(!webproxy_on())) {
            message("Couldn't save it", "", SCR_SETTINGS);
        }
        break;
    case SET_PROXY_PICS:
        if (!webproxy_set_pictures((webproxy_pictures_mode)((webproxy_pictures() + 1) % 3))) {
            message("Couldn't save it", "", SCR_SETTINGS);
        }
        break;
    case SET_PROXY_PICW:
        if (!webproxy_set_picture_width(webproxy_picture_width() == 160 ? 320 : 160)) {
            message("Couldn't save it", "", SCR_SETTINGS);
        }
        break;
    case SET_PROXY_PAGE: {
        int kb = webproxy_page_kb();
        if (!webproxy_set_page_kb(kb == 16 ? 30 : kb == 30 ? 60 : 16)) {
            message("Couldn't save it", "", SCR_SETTINGS);
        }
        break;
    }
    case SET_PROXY_WIKI:
        if (!webproxy_set_wiki(!webproxy_wiki())) {
            message("Couldn't save it", "", SCR_SETTINGS);
        }
        break;
    case SET_USBMODE:
        usb_mode_next = usbhost_mode() == USB_MODE_DRIVE ? USB_MODE_COMPUTER : USB_MODE_DRIVE;
        confirm(ACT_USB_MODE, SCR_SETTINGS);
        break;
    case SET_SAVETO:
        if (usbhost_mode() != USB_MODE_DRIVE) {
            message("Set USB mode to", "Drive first", SCR_SETTINGS);
        } else if (!usbhost_save_to_set(usbhost_save_to() == SAVE_TO_DRIVE ? SAVE_TO_POLLEN
                                        : SAVE_TO_DRIVE)) {
            message("Couldn't save it", "", SCR_SETTINGS);
        }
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
    case SET_IRHOST:
        if (!irtcp_set(!irtcp_on())) {
            message("Couldn't save it", "", SCR_SETTINGS);
        }
        break;
    case SET_IRKEY:
        open_ir_key();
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
    } else if (hostlink_host_owns_ir()) {
        cancel_gen = hostlink_owner().gen;
        confirm(ACT_TAKE_BACK, scr);
    } else {
        message("Nothing to cancel", "", scr);
    }
}

static void on_input(const input_event *ev)
{
    bool press = ev->type == INPUT_ENC_DOWN;
    bool step = ev->type == INPUT_ENC_STEP;
    int btn = ev->type == INPUT_BTN_DOWN ? ev->gpio : -1;

    // The full screen QR goes with any input too.
    if (qr_full) {
        qr_full = false;
        return;
    }
    // A note goes with any input, which does nothing else.
    if (note_on) {
        note_on = false;
        return;
    }
    // A confirm: the press or bottom right is yes, top left is no, the rest
    // do nothing.
    if (scr == SCR_CONFIRM) {
        // The last format confirm takes the press only.
        if (press || (btn == BTN_CANCEL && confirm_act != ACT_FORMAT_SURE)) {
            do_confirmed();
        } else if (btn == BTN_HOME) {
            scr = back_to;
        }
        return;
    }
    if (scr == SCR_TEXT) {
        text_input(ev, btn);
        return;
    }
    // A new key stays up until a press or a button.
    if (scr == SCR_PAIR_KEY) {
        if (press || btn >= 0) {
            leave_pair_key();
        }
        return;
    }
    if (scr == SCR_IR_KEY) {
        if (press || btn >= 0) {
            back_to_setting(SET_IRKEY);
        }
        return;
    }
    if (btn == BTN_HOME && scr == SCR_WIFI) {
        back_to_setting(SET_WIFI);
        return;
    }
    if (btn == BTN_HOME && scr == SCR_SETTINGS && set_group != SG_NONE) {
        back_to_group(set_group);
        return;
    }
    if (btn == BTN_HOME && scr == SCR_DEVICES) {
        back_to_group(SG_PAIRED);
        return;
    }
    // Setting the clock: back cancels, done sets it.
    if (btn == BTN_HOME && scr == SCR_DATE) {
        back_to_setting(SET_DATE);
        return;
    }
    if (btn == BTN_OUTBOX && scr == SCR_DATE) {
        date_done();
        return;
    }
    if (btn == BTN_HOME && scr == SCR_TZ) {
        back_to_setting(SET_TZ);
        return;
    }
    if (btn == BTN_HOME && scr == SCR_JOIN) {
        scr = SCR_WIFI;
        return;
    }
    if (btn == BTN_HOME && scr == SCR_PICK) {
        back_to_pick();
        return;
    }
    if (btn == BTN_HOME && scr == SCR_DRIVE && drive_dir[0]) {
        drive_up();
        return;
    }
    if (btn == BTN_HOME && scr == SCR_DRIVE_FILE) {
        scr = SCR_DRIVE;
        list = pick_list;
        ui_list_set_count(&list, nfiles);
        return;
    }
    if (btn == BTN_OUTBOX && scr == SCR_PICK) {
        return;
    }
    if (btn == BTN_HOME) {
        scr = SCR_STATUS;
        return;
    }
    if (btn == BTN_OUTBOX) {
        if (scr == SCR_OUTBOX) {
            open_inbox();
        } else {
            open_outbox();
        }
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
        // A turn changes page (never touching the drive), a press opens the
        // inbox from any page.
        if (step) {
            int p = page + ev->value;
            page = p < 0 ? 0 : p >= PAGES ? PAGES - 1 : p;
            if (page == PAGE_DRIVE) {
                count_files();
                counted_at = now_ms();
            }
        } else if (press && page == PAGE_NET && wifi_ip()) {
            qr_full = true;
        } else if (press && page == PAGE_DRIVE && usbhost_mode() == USB_MODE_DRIVE) {
            open_drive();
        } else if (press) {
            open_inbox();
        }
        break;
    case SCR_INBOX:
        if (step) {
            ui_list_move(&list, ev->value);
        } else if (press) {
            inbox_to_drive();
        }
        break;
    case SCR_DRIVE:
        if (step) {
            ui_list_move(&list, ev->value);
        } else if (press) {
            press_drive();
        }
        break;
    case SCR_DRIVE_FILE:
        if (step) {
            ui_list_move(&list, ev->value);
        } else if (press) {
            press_drive_file();
        }
        break;
    case SCR_OUTBOX:
        if (step) {
            ui_list_move(&list, ev->value);
        } else if (press) {
            pick_file();
        }
        break;
    case SCR_PICK:
        if (step) {
            ui_list_move(&list, ev->value);
        } else if (press) {
            press_pick();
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
        if (step) {
            // Scrolls, with no highlight.
            int t = list.top + ev->value;
            int max = UI_INFO_ROWS - LIST_ROWS;
            list.top = t < 0 ? 0 : t > max ? max : t;
        } else if (press) {
            back_to_group(SG_ABOUT);
        }
        break;
    case SCR_PHONE:
        if (step) {
            ui_list_move(&list, ev->value);
        } else if (press) {
            back_to_setting(SET_PHONE);
        }
        break;
    case SCR_DEVICES:
        if (step) {
            ui_list_move(&list, ev->value);
        } else if (press && list.sel == 0) {
            start_pair();
        } else if (press) {
            snprintf(confirm_name, sizeof(confirm_name), "%s", devs[list.sel - 1]);
            confirm(ACT_FORGET_DEVICE, SCR_DEVICES);
        }
        break;
    case SCR_DATE:
        if (step) {
            ui_dt_turn(&dt, ev->value);
        } else if (press) {
            ui_dt_next(&dt);
        }
        break;
    case SCR_TZ:
        if (step) {
            ui_list_move(&list, ev->value);
        } else if (press) {
            press_tz();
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
            page = PAGE_NOW;
        } else if (press && join_st == JOIN_FAILED) {
            if (join_secured) {
                open_entry(false);
            } else {
                join("");
            }
        }
        break;
    case SCR_BEAM:
        // The result shows as a note over the outbox (see activity).
        break;
    default:
        break;
    }
}

// Once a second: the call's throughput, a beam's speed, file counts for
// the storage page.
static void tick_second(uint32_t now)
{
    if (us.call_active) {
        pppserver_state ps;
        pppserver_status(&ps);
        bbs_state bs;
        bbs_status(&bs);
        ui_hist_tick(&hist, bs.connected ? bs.bytes_in + bs.bytes_out
                     : ps.bytes_in + ps.bytes_out);
    }
    if (us.beaming) {
        if (rate_recv || rate_starts != us.beam_starts) {
            rate_recv = false;
            rate_starts = us.beam_starts;
            ui_rate_reset(&rate);
        }
        ui_rate_add(&rate, now, us.beam_done);
    } else if (us.receiving) {
        if (!rate_recv) {
            rate_recv = true;
            ui_rate_reset(&rate);
        }
        ui_rate_add(&rate, now, us.recv_bytes);
    }
    if (scr == SCR_STATUS && page == PAGE_DRIVE && now - counted_at >= COUNT_MS) {
        counted_at = now;
        count_files();
    }
}

// Starts, ends and events from the other tasks: the call's clock, notes,
// and the beam screen going back to the outbox with its result.
static bool activity(uint32_t now)
{
    bool dirty = false;
    if (us.call_active != call_was) {
        call_was = us.call_active;
        if (call_was) {
            call_at = now;
            ui_hist_reset(&hist);
        }
        dirty = true;
    }
    if (!us.beaming && !us.receiving && rate.count) {
        ui_rate_reset(&rate);
    }
    // A held note waits for the screen to be on, while it's fresh. Signed,
    // as it may have come after now was read.
    bool fresh = us.last_hold && (int32_t)(now - us.last_at) < UIS_HOLD_MS;
    // A held note that's up is only replaced by another.
    bool held = note_on && note_held && now - note_at < UIS_HOLD_MS;
    if (us.last_seq != last_seen && !(fresh && mode != UI_SCREEN_ON)) {
        last_seen = us.last_seq;
        if (mode == UI_SCREEN_ON && (!held || us.last_hold)) {
            show_note(us.last);
            note_held = us.last_hold;
            held = note_held;
        }
        dirty = true;
    }
    bool up = wifi_ip() != 0;
    if (up != wifi_was_up) {
        wifi_was_up = up;
        // The join screen says so itself.
        if (up && mode == UI_SCREEN_ON && scr != SCR_JOIN && !held) {
            show_note("Wi-Fi connected");
        }
        dirty = true;
    }
    if (scr == SCR_BEAM && us.beam_done_id == beam_my_id) {
        // The event's note says how it went.
        back_to_pick();
        dirty = true;
    }
    if (note_on && now - note_at >= (note_held ? UIS_HOLD_MS : NOTE_MS)) {
        note_on = false;
        dirty = true;
    }
    return dirty;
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
    unread_seq = us.recv_seq;
    last_seen = us.last_seq;
    last_input_ms = (uint64_t)(esp_timer_get_time() / 1000);
    uistate prev;
    memcpy(&prev, &us, sizeof(us));   // memcpy both ways so padding compares equal
    uint32_t drawn_at = 0;
    bool dirty = true, moving = false;
    for (;;) {
        input_event ev;
        bool got = false;
        uint32_t wait = mode == UI_SCREEN_SAVER ? SAVER_FRAME_MS : FAST_MS;
        if (have_input) {
            got = input_get(&ev, pdMS_TO_TICKS(wait));
        } else {
            vTaskDelay(pdMS_TO_TICKS(wait));
        }
        uint64_t now64 = (uint64_t)(esp_timer_get_time() / 1000);
        uint32_t now = (uint32_t)now64;
        uis_get(&us);
        if (us.recv_seq != unread_seq) {
            unread_seq = us.recv_seq;
            unread = true;
        }
        bool acts = got && (ev.type == INPUT_ENC_STEP || ev.type == INPUT_ENC_DOWN ||
                            ev.type == INPUT_BTN_DOWN);
        if (acts) {
            last_input_ms = now64;
            if (ui_input_swallowed(mode)) {
                // With the saver up or the screen off, the first input only
                // brings the screen back as it was; the rest of a spin or a
                // bounce in the next UI_WAKE_IGNORE_MS goes too. Neither
                // counts as seeing an unread file.
                woke = true;
                woke_at = now64;
            } else if (!(woke && ui_wake_ignored(now64, woke_at))) {
                woke = false;
                uis_input();
                unread = false;
                on_input(&ev);
            }
            dirty = true;
        }
        if (us.wake_seq != wake_seen) {
            wake_seen = us.wake_seq;
            last_input_ms = now64;
            if (mode != UI_SCREEN_ON) {
                if (scr == SCR_TEXT || scr == SCR_CONFIRM) {
                    ui_text_clear(&entry);
                }
                scr = SCR_STATUS;
                dirty = true;
            }
            if (scr == SCR_STATUS) {
                page = PAGE_NOW;
                dirty = true;
            }
        }
        // A beam in either direction keeps the screen on.
        if (us.beaming || us.receiving) {
            last_input_ms = now64;
        }
        ui_screen_mode m = oled ? ui_screen_mode_at(now64, last_input_ms, saver_style != SAVER_OFF,
                                                    saver_secs, timeout_min)
                                : UI_SCREEN_ON;
        if (m != mode) {
            if (m == UI_SCREEN_OFF) {
                display_power(false);
            } else if (mode == UI_SCREEN_OFF) {
                display_power(true);
            }
            if (m == UI_SCREEN_SAVER) {
                saver_init(&sv, saver_style, esp_random());
                saver_ms = now;
                saver_landed = 0;
            }
            if (m != UI_SCREEN_ON) {
                note_on = false;
            }
            mode = m;
            dirty = true;
        }
        if (now - tick_at >= 1000) {
            tick_at = now;
            tick_second(now);
        }
        if (activity(now)) {
            dirty = true;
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
        if (pick_tick()) {
            dirty = true;
        }
        if (drive_tick()) {
            dirty = true;
        }
        // Only while the setup screens show, so the Wi-Fi-down blink isn't
        // held off by a setup screen left under the saver or a dark screen.
        bool wifi_setup = mode == UI_SCREEN_ON &&
                          (scr == SCR_WIFI || scr == SCR_JOIN || (scr == SCR_TEXT && !entry_web));
        bool screen_on = oled && mode != UI_SCREEN_OFF;
        bool saver_on = oled && mode == UI_SCREEN_SAVER;
        if (screen_on != led_screen_on || saver_on != led_saver_on ||
            wifi_setup != led_wifi_setup) {
            led_screen_on = screen_on;
            led_saver_on = saver_on;
            led_wifi_setup = wifi_setup;
            uis_screen(led_screen_on, led_saver_on, led_wifi_setup);
        }
        if (!oled || mode == UI_SCREEN_OFF) {
            continue;
        }
        if (mode == UI_SCREEN_SAVER) {
            if (dirty || now - drawn_at >= SAVER_FRAME_MS) {
                saver_step(&sv, now - saver_ms);
                saver_ms = now;
                for (; saver_landed != sv.landings; saver_landed++) {
                    uis_landing();
                }
                draw_view();
                drawn_at = now;
                memcpy(&prev, &us, sizeof(us));
                dirty = false;
            }
            continue;
        }
        bool changed = memcmp(&us, &prev, sizeof(us)) != 0 || moving;
        if (dirty || (changed && now - drawn_at >= FAST_MS) || now - drawn_at >= SLOW_MS) {
            moving = draw_view();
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
