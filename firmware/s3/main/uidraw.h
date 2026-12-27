// SPDX-License-Identifier: GPL-3.0-or-later
// Draws the screens into gfx_fb from a ui_view, with no hardware or
// ESP-IDF calls, so the PC preview draws exactly what the device does.
// ui.c fills the view and flushes the panel.
#ifndef UIDRAW_H
#define UIDRAW_H

#include <stdbool.h>
#include <stdint.h>
#include <time.h>
#include "gfx.h"
#include "pairlist.h"
#include "phonebook.h"
#include "saver.h"
#include "uimodel.h"
#include "uistate.h"
#include "usbhost.h"
#include "wifi.h"

#define UI_COLS 21
// List rows of 9 pixels between the top bar and the bottom labels.
#define UI_LIST_ROWS 5
// Rows on the Info screen, which scrolls.
#define UI_INFO_ROWS 7

typedef enum {
    SCR_STATUS,                  // home, with its pages
    SCR_INBOX,
    SCR_OUTBOX,
    SCR_SETTINGS,
    SCR_INFO,
    SCR_PHONE,                   // the phone book, read only
    SCR_BEAM,
    SCR_CONFIRM,
    SCR_WIFI,                    // scan, then the network list
    SCR_TEXT,                    // text entry for a password or network name
    SCR_JOIN,                    // connecting, then the address or why not
    SCR_PICK,                    // looking for PDAs, then who to beam to
    SCR_DATE,                    // setting the date and time by hand
    SCR_TZ,                      // the time zone list
    SCR_DRIVE,                   // a folder on the flash drive
    SCR_DRIVE_FILE,              // what to do with a file on it
    SCR_DEVICES,                 // devices paired for the secure IR link
    SCR_PAIR_KEY,                // a new device's key, shown once
    SCR_IR_KEY,                  // the IR key and certificate fingerprint (irtcp.h)
} screen_id;

// Home pages, turned through with the encoder.
enum {
    PAGE_NOW,                    // the clock, or what's happening
    PAGE_NET,                    // Wi-Fi and a QR code of the web pages
    PAGE_DRIVE,                  // storage
    PAGES,
};

typedef enum {
    ACT_CANCEL_BEAM,
    ACT_HANG_UP,
    ACT_FORGET_WIFI,
    ACT_FORMAT,
    ACT_FORMAT_SURE,
    ACT_DISCARD_TEXT,
    ACT_USB_MODE,                // change the USB mode and restart
    ACT_FORGET_DEVICE,           // remove a paired device
    ACT_TAKE_BACK,               // end the computer's IR claim
} action;

typedef enum {
    JOIN_WAIT,
    JOIN_UP,
    JOIN_FAILED,
} join_state;

// Settings items. Each belongs to one group, listed by ui_set_items.
enum {
    SET_INBOX, SET_WIFI, SET_FORGET, SET_TZ, SET_DATE, SET_WEBPASS, SET_PHONE, SET_TLS, SET_PLAIN, SET_PROXY, SET_PROXY_PICS, SET_PROXY_PICW, SET_PROXY_PAGE, SET_PROXY_WIKI, SET_SAVER, SET_SAVER_T, SET_TIMEOUT, SET_CONTRAST, SET_LED, SET_USBMODE, SET_SAVETO, SET_FORMAT,
    SET_IRHOST, SET_IRKEY,
    SET_COUNT,
};

// Settings groups, in order. SG_NONE is the list of groups itself.
enum {
    SG_NONE = -1,
    SG_WIFI, SG_DIALUP, SG_PAIRED, SG_FILES, SG_SCREEN, SG_CLOCK, SG_ABOUT,
    SG_COUNT,
};

// The items in a group, in order. Paired devices and About have none, they
// open their own screens.
int ui_set_items(int group, const int **items);


#define UI_FILE_NAME_MAX 128
typedef struct {
    char name[UI_FILE_NAME_MAX];
    uint32_t size;
    time_t mtime;
    bool dir;                           // a folder, on the flash drive list
} ui_file;

// A folder on the flash drive, relative to its root (usbfiles.h), short
// enough that /usb/folder/name fits a send's path.
#define UI_DRIVE_DIR_MAX 96

// Everything a screen shows. Only the parts the current screen uses need
// filling in. Lists are pointed to, not copied. The top bar is filled on
// every screen.
typedef struct {
    screen_id scr;
    ui_list list;                       // the list on screen
    uistate us;                         // copy of the IrDA state
    uint32_t ms;                        // a free-running clock, for animation
    uint32_t slide_ms;                  // since the sliding text last changed

    // Top bar, and home.
    int page;
    bool qr_full;                       // the network QR alone, filling the screen
    int wifi_rssi;
    bool ir_moving;                     // data going over IR now
    bool ir_host;                       // a computer has the IR (hostlink.h)
    bool ir_raw;                        // ...in raw mode, with IrLAP stopped
    uint32_t call_secs;
    const ui_hist *hist;                // bytes a second over the call
    uint32_t rate_bps;                  // the beam or receive under way
    uint32_t bbs_in, bbs_out;
    uint32_t total_kb;                  // UINT32_MAX if not known
    int inbox_n, outbox_n;              // -1 if not known

    // The screensaver, drawn instead of the screen when set; unread is a
    // received file not looked at yet, for its icon.
    const saver *saver;
    bool unread;

    // A pop-up note over the screen.
    bool note_on;
    char note[UIS_TEXT_MAX];

    // Status.
    struct tm now;                      // local time
    wifi_phase wifi;
    char wifi_ssid[WIFI_SSID_MAX + 1];  // joined or being tried
    uint32_t wifi_ip;                   // network order, 0 if none
    bool ppp_line;                      // a PPP call is up
    uint32_t ppp_in, ppp_out;
    bool bbs_connected;
    char bbs_name[40];
    bool usb_host, usb_host_has, usb_owned, usb_available;
    uint32_t free_kb;                   // UINT32_MAX if not known

    // Flash drive mode: the mode in use, the drive and its space (UINT32_MAX
    // if not known), where beams are saved, the folder on screen and, for a
    // USB mode confirm, the mode it changes to.
    uint8_t usb_mode;                   // usb_mode
    uint8_t stick;                      // usbhost_state
    uint32_t stick_free_kb, stick_total_kb;
    uint8_t save_to;
    char drive_dir[UI_DRIVE_DIR_MAX];
    uint8_t usb_mode_next;

    // Inbox and outbox.
    const ui_file *files;
    int nfiles;
    struct tm sel_mtime;                // local time of the highlighted file

    // Phone book.
    const phonebook *book;

    // Settings.
    char saved_ssid[WIFI_SSID_MAX + 1];
    char tz[TZ_MAX + 1];                // also the time zone list and clock
    bool webpass_on;
    uint8_t timeout_min;
    uint8_t saver_style;
    uint16_t saver_secs;
    uint8_t contrast;
    uint8_t led;
    bool tls_on;                        // TLS offload for pMail
    bool plain_on;                      // plain TLS1 on 4443 takes requests
    bool proxy_on;                      // web proxy for the PDA's browser
    uint8_t proxy_pics;                 // 0 off, 1 grey, 2 colour
    uint16_t proxy_picw;                // picture width in pixels, 160 or 320
    uint8_t proxy_page_kb;              // page part size, 16, 30 or 60
    bool proxy_wiki;                    // Wikipedia mode
    bool irhost_on;                     // IR host on Wi-Fi
    bool irhost_making;                 // ...its certificate or key is being made
    char ir_key[9];                     // its IR key, "" before it's made
    char ir_fp[4][20];                  // the certificate's SHA-256, 4 lines
    int ndev;                           // paired devices
    int set_group;                      // the settings group open, or SG_NONE

    // Paired devices, and a new one's name and key.
    char (*devs)[PAIR_ID_MAX + 1];
    char pair_id[PAIR_ID_MAX + 1];
    char pair_key[2][PAIR_KEY_LINE];

    // Info.
    char version[32];
    char built[16];
    uint8_t mac[6];
    uint32_t heap_internal, heap_psram;

    // Beam, and who to beam to (the devices are in us.found).
    char beam_file[UI_FILE_NAME_MAX];
    uint32_t beam_size;                 // the file on the drive screen
    uint32_t beam_my_id;
    bool pick_wait;                     // the discovery is still going

    // Wi-Fi list, text entry and joining.
    const wifi_net *nets;
    int nnets;
    bool scan_wait;
    const ui_text *entry;
    bool entry_ssid, entry_web;
    char join_ssid[WIFI_SSID_MAX + 1];
    join_state join_st;
    wifi_fail join_fail;
    uint32_t join_secs;

    // Setting the clock, in local time.
    ui_dt dt;

    // Confirm.
    action confirm_act;
    char confirm_name[PAIR_ID_MAX + 1]; // the device to remove
} ui_view;

// Clears gfx_fb and draws the screen, or the screensaver. True if
// something on it moves (text sliding, IR waves, a search, the saver), so
// it wants drawing again soon.
bool uidraw(const ui_view *v);

// The file type icon for a name, by its extension.
const gfx_icon *uidraw_file_icon(const char *name);

#endif
