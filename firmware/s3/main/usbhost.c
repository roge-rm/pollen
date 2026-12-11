// SPDX-License-Identifier: GPL-3.0-or-later
// Flash drives in Flash drive mode. See usbhost.h.
//
// Three tasks, stacks in PSRAM, on core 0 away from the irda task: the USB
// host library's events, the mass storage driver's events (its transfers
// complete there), and a worker that mounts and unmounts. The driver's
// callback only queues to the worker, since mounting needs transfers that
// complete on the driver's own task.
#include "usbhost.h"
#include <dirent.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "esp_intr_alloc.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "ff.h"
#include "nvs.h"
#include "usb/usb_host.h"
#include "usb/msc_host.h"
#include "usb/msc_host_vfs.h"
#include "storage.h"

_Static_assert(FF_FS_EXFAT == 1, "exFAT is off: see ffconf_exfat.h");

static const char *TAG = "usbhost";

#define NVS_NS "pollen"
#define NVS_MODE "usbmode"
#define NVS_SAVE_TO "saveto"
// A temp file on the drive left by a beam that never ended.
#define DRIVE_TEMP USBHOST_INBOX "/.receiving.part"

static usb_mode mode = USB_MODE_COMPUTER;
static atomic_int save_to = SAVE_TO_POLLEN;

enum { EV_CONNECTED, EV_GONE };
typedef struct {
    uint8_t kind;
    uint8_t addr;                       // EV_CONNECTED
    msc_host_device_handle_t dev;       // EV_GONE
} usb_ev;

static QueueHandle_t ev_q;
// Guards users, mounted and gone.
static SemaphoreHandle_t mx;
static int users;
static bool mounted;                    // /usb is registered and new holds are allowed
static bool gone;                       // pulled while mounted: unmount when users is 0
static atomic_int state = USBHOST_OFF;
static atomic_uint seq;
static atomic_uint free_kb = UINT32_MAX, total_kb = UINT32_MAX;

// The worker's own.
static msc_host_device_handle_t dev;
static msc_host_vfs_handle_t vfs;

// --- Settings ---

static uint8_t nvs_u8(const char *key, uint8_t def)
{
    nvs_handle_t h;
    uint8_t v = def;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, key, &v) != ESP_OK) {
            v = def;
        }
        nvs_close(h);
    }
    return v;
}

static bool nvs_set(const char *key, uint8_t v)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    bool ok = nvs_set_u8(h, key, v) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

void usbhost_load_settings(void)
{
    uint8_t m = nvs_u8(NVS_MODE, USB_MODE_COMPUTER);
    mode = m < USB_MODES ? (usb_mode)m : USB_MODE_COMPUTER;
    uint8_t s = nvs_u8(NVS_SAVE_TO, SAVE_TO_POLLEN);
    atomic_store(&save_to, s < SAVE_TO_CHOICES ? s : SAVE_TO_POLLEN);
    ESP_LOGI(TAG, "USB mode %s, beams saved to %s", usb_mode_name(mode),
             save_to_name(atomic_load(&save_to)));
}

usb_mode usbhost_mode(void)
{
    return mode;
}

bool usbhost_mode_save(usb_mode m)
{
    return m < USB_MODES && nvs_set(NVS_MODE, (uint8_t)m);
}

int usbhost_save_to(void)
{
    return atomic_load(&save_to);
}

bool usbhost_save_to_set(int s)
{
    if (s < 0 || s >= SAVE_TO_CHOICES || !nvs_set(NVS_SAVE_TO, (uint8_t)s)) {
        return false;
    }
    atomic_store(&save_to, s);
    return true;
}

// --- Holds ---

usbhost_state usbhost_get_state(void)
{
    return (usbhost_state)atomic_load(&state);
}

bool usbhost_mounted(void)
{
    return atomic_load(&state) == USBHOST_MOUNTED;
}

uint32_t usbhost_seq(void)
{
    return atomic_load(&seq);
}

uint32_t usbhost_free_kb(void)
{
    return atomic_load(&free_kb);
}

uint32_t usbhost_total_kb(void)
{
    return atomic_load(&total_kb);
}

bool usbhost_acquire(void)
{
    if (!mx) {
        return false;
    }
    xSemaphoreTake(mx, portMAX_DELAY);
    bool ok = mounted && !gone;
    if (ok) {
        users++;
    }
    xSemaphoreGive(mx);
    return ok;
}

void usbhost_release(void)
{
    xSemaphoreTake(mx, portMAX_DELAY);
    if (users > 0) {
        users--;
    }
    xSemaphoreGive(mx);
}

void usbhost_refresh_free(void)
{
    uint64_t total = 0, free_bytes = 0;
    if (esp_vfs_fat_info(USBHOST_BASE, &total, &free_bytes) == ESP_OK) {
        atomic_store(&free_kb, (uint32_t)(free_bytes / 1024 > UINT32_MAX - 1 ? UINT32_MAX - 1 : free_bytes / 1024));
        atomic_store(&total_kb, (uint32_t)(total / 1024 > UINT32_MAX - 1 ? UINT32_MAX - 1 : total / 1024));
    }
}

bool usbhost_make_inbox(void)
{
    struct stat st;
    if (stat(USBHOST_INBOX, &st) == 0) {
        return S_ISDIR(st.st_mode);
    }
    mkdir(USBHOST_POLLEN, 0775);
    return mkdir(USBHOST_INBOX, 0775) == 0;
}

// --- Copying ---

static bool on_drive(const char *path)
{
    return strncmp(path, USBHOST_BASE "/", sizeof(USBHOST_BASE)) == 0;
}

bool usbhost_copy(const char *src, const char *dir, char *made, size_t made_size)
{
    struct stat st;
    if (stat(src, &st) != 0 || !S_ISREG(st.st_mode)) {
        ESP_LOGW(TAG, "copy: no file %s", src);
        return false;
    }
    uint64_t total = 0, free_bytes = 0;
    if (esp_vfs_fat_info(on_drive(dir) ? USBHOST_BASE : STORAGE_BASE, &total, &free_bytes) == ESP_OK &&
        (uint64_t)st.st_size + 16384 > free_bytes) {
        ESP_LOGW(TAG, "copy: %s is %ld bytes, %llu free", src, (long)st.st_size,
                 (unsigned long long)free_bytes);
        return false;
    }
    const char *slash = strrchr(src, '/');
    const char *name = slash ? slash + 1 : src;
    // Each copy has its own temp file, for a copy from the screen and one
    // from the web at the same time.
    static atomic_uint copy_seq;
    char temp[200], path[400], alt[300], tname[32];
    if (!upath_copy_temp(tname, sizeof(tname), atomic_fetch_add(&copy_seq, 1))) {
        return false;
    }
    int n = snprintf(temp, sizeof(temp), "%s/%s", dir, tname);
    if (n < 0 || (size_t)n >= sizeof(temp)) {
        return false;
    }
    uint8_t *buf = heap_caps_malloc(USBHOST_IO_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        buf = malloc(USBHOST_IO_MAX);
    }
    FILE *in = fopen(src, "rb");
    FILE *out = in && buf ? fopen(temp, "wb") : NULL;
    bool ok = out != NULL;
    // Reads and writes of USBHOST_IO_MAX at most, unbuffered, so no single
    // USB transfer is bigger.
    if (in) {
        setvbuf(in, NULL, _IONBF, 0);
    }
    if (out) {
        setvbuf(out, NULL, _IONBF, 0);
    }
    long left = st.st_size;
    while (ok && left > 0) {
        size_t want = left < USBHOST_IO_MAX ? (size_t)left : USBHOST_IO_MAX;
        size_t r = fread(buf, 1, want, in);
        if (r == 0 || fwrite(buf, 1, r, out) != r) {
            ok = false;
            break;
        }
        left -= (long)r;
    }
    if (out && fclose(out) != 0) {
        ok = false;
    }
    if (in) {
        fclose(in);
    }
    free(buf);
    if (ok) {
        // Its own name, or the first free name-N.
        ok = false;
        for (int i = 0; i < 1000; i++) {
            const char *try = name;
            if (i) {
                if (!upath_numbered(alt, sizeof(alt), name, i)) {
                    break;
                }
                try = alt;
            }
            n = snprintf(path, sizeof(path), "%s/%s", dir, try);
            if (n < 0 || (size_t)n >= sizeof(path)) {
                break;
            }
            if (stat(path, &st) != 0) {
                ok = rename(temp, path) == 0;
                if (ok) {
                    snprintf(made, made_size, "%s", try);
                }
                break;
            }
        }
    }
    if (!ok) {
        unlink(temp);
    }
    ESP_LOGI(TAG, "copy %s to %s: %s", src, dir, ok ? made : "failed");
    return ok;
}

void usbhost_clean_copies(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d) {
        return;
    }
    char path[300];
    struct dirent *de;
    while ((de = readdir(d))) {
        if (upath_is_copy_temp(de->d_name) &&
            snprintf(path, sizeof(path), "%s/%s", dir, de->d_name) < (int)sizeof(path)) {
            ESP_LOGI(TAG, "removing leftover %s", path);
            unlink(path);
        }
    }
    closedir(d);
}

// --- The tasks ---

static void lib_task(void *arg)
{
    for (;;) {
        uint32_t flags = 0;
        usb_host_lib_handle_events(portMAX_DELAY, &flags);
        if (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) {
            usb_host_device_free_all();
        }
    }
}

static void msc_task(void *arg)
{
    for (;;) {
        msc_host_handle_events(portMAX_DELAY);
    }
}

// On the mass storage task: only queues.
static void msc_event(const msc_host_event_t *e, void *arg)
{
    usb_ev ev = {0};
    if (e->event == MSC_DEVICE_CONNECTED) {
        ev.kind = EV_CONNECTED;
        ev.addr = e->device.address;
    } else if (e->event == MSC_DEVICE_DISCONNECTED) {
        ev.kind = EV_GONE;
        ev.dev = e->device.handle;
    } else {
        return;
    }
    if (xQueueSend(ev_q, &ev, 0) != pdTRUE) {
        ESP_LOGE(TAG, "event queue full");
    }
}

static void set_state(usbhost_state s)
{
    atomic_store(&state, s);
    atomic_fetch_add(&seq, 1);
}

static void mount(uint8_t addr)
{
    if (dev) {
        ESP_LOGW(TAG, "a second drive, left alone");
        return;
    }
    set_state(USBHOST_MOUNTING);
    esp_err_t err = msc_host_install_device(addr, &dev);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "drive didn't answer (%s)", esp_err_to_name(err));
        dev = NULL;
        set_state(USBHOST_NONE);
        return;
    }
    msc_host_device_info_t info;
    if (msc_host_get_device_info(dev, &info) == ESP_OK) {
        ESP_LOGI(TAG, "drive %04x:%04x, %lu sectors of %lu bytes", info.idVendor, info.idProduct,
                 (unsigned long)info.sector_count, (unsigned long)info.sector_size);
    }
    // Never formats: a drive we can't read may hold someone's files.
    const esp_vfs_fat_mount_config_t cfg = {
        .format_if_mount_failed = false,
        .max_files = 4,
        .allocation_unit_size = 0,
    };
    err = msc_host_vfs_register(dev, USBHOST_BASE, &cfg, &vfs);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "no FAT32 or exFAT volume on the drive (%s)", esp_err_to_name(err));
        vfs = NULL;
        set_state(USBHOST_UNREADABLE);
        return;
    }
    unlink(DRIVE_TEMP);
    usbhost_clean_copies(USBHOST_INBOX);
    usbhost_refresh_free();
    ESP_LOGI(TAG, "mounted at %s, %lu KB free of %lu KB", USBHOST_BASE,
             (unsigned long)usbhost_free_kb(), (unsigned long)usbhost_total_kb());
    xSemaphoreTake(mx, portMAX_DELAY);
    mounted = true;
    gone = false;
    xSemaphoreGive(mx);
    set_state(USBHOST_MOUNTED);
}

static void unmount(msc_host_device_handle_t which)
{
    if (!dev || which != dev) {
        return;
    }
    // No new holds from here; the ones out finish with errors.
    xSemaphoreTake(mx, portMAX_DELAY);
    gone = true;
    xSemaphoreGive(mx);
    atomic_store(&state, USBHOST_NONE);
    for (int waited = 0;; waited += 50) {
        xSemaphoreTake(mx, portMAX_DELAY);
        int u = users;
        xSemaphoreGive(mx);
        if (u == 0) {
            break;
        }
        if (waited % 10000 == 0) {
            ESP_LOGW(TAG, "drive pulled, waiting for %d hold(s) to end", u);
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    if (vfs) {
        msc_host_vfs_unregister(vfs);
        vfs = NULL;
    }
    msc_host_uninstall_device(dev);
    dev = NULL;
    xSemaphoreTake(mx, portMAX_DELAY);
    mounted = false;
    gone = false;
    xSemaphoreGive(mx);
    atomic_store(&free_kb, UINT32_MAX);
    atomic_store(&total_kb, UINT32_MAX);
    set_state(USBHOST_NONE);
    ESP_LOGI(TAG, "drive gone, unmounted");
}

static void worker_task(void *arg)
{
    for (;;) {
        usb_ev ev;
        xQueueReceive(ev_q, &ev, portMAX_DELAY);
        if (ev.kind == EV_CONNECTED) {
            mount(ev.addr);
        } else {
            unmount(ev.dev);
        }
    }
}

static bool task(TaskFunction_t fn, const char *name, uint32_t stack, UBaseType_t prio)
{
    return xTaskCreatePinnedToCoreWithCaps(fn, name, stack, NULL, prio, NULL, 0,
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
}

bool usbhost_start(void)
{
    if (mode != USB_MODE_DRIVE) {
        return false;
    }
    mx = xSemaphoreCreateMutex();
    ev_q = xQueueCreate(4, sizeof(usb_ev));
    if (!mx || !ev_q) {
        return false;
    }
    // Interrupts on this core (core 0, from app_main), away from the irda task.
    const usb_host_config_t host_cfg = {
        .skip_phy_setup = false,
        .intr_flags = ESP_INTR_FLAG_LOWMED,
    };
    esp_err_t err = usb_host_install(&host_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "USB host won't start (%s)", esp_err_to_name(err));
        return false;
    }
    if (!task(lib_task, "usblib", 3072, 4)) {
        ESP_LOGE(TAG, "no memory for the USB task");
        return false;
    }
    const msc_host_driver_config_t msc_cfg = {
        .create_backround_task = false,
        .callback = msc_event,
    };
    err = msc_host_install(&msc_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mass storage driver won't start (%s)", esp_err_to_name(err));
        return false;
    }
    if (!task(msc_task, "usbmsc", 3072, 4) || !task(worker_task, "usbdisk", 4096, 3)) {
        ESP_LOGE(TAG, "no memory for the USB tasks");
        return false;
    }
    set_state(USBHOST_NONE);
    ESP_LOGI(TAG, "USB host up, waiting for a flash drive");
    return true;
}
