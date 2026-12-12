// SPDX-License-Identifier: GPL-3.0-or-later
// FAT storage and the storage task. See storage.h.
#include "storage.h"
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "esp_partition.h"
#include "wear_levelling.h"
#include "diskio_impl.h"
#include "diskio_wl.h"
#include "ff.h"
#include "obex.h"
#include "fatname.h"
#include "owner.h"
#include "usbdrive.h"
#include "uistate.h"
#include "phonefile.h"
#include "usbhost.h"

static const char *TAG = "storage";

// Buffers between the irda task and the storage task. One OBEX packet
// (OBEX_MAX_PACKET) spans at most two, so the irda task holds a Put reply
// while fewer than two are free and the peer can't overrun the pool.
#define BUF_SIZE 4096
#define NBUFS    16
// Where a Put is written until it's whole. One Put at a time.
#define TEMP_PATH STORAGE_INBOX "/.receiving.part"

enum { MSG_OPEN, MSG_DATA, MSG_CLOSE, MSG_ABORT, MSG_FORMAT };

typedef struct {
    uint8_t kind;
    uint32_t id;         // which Put
    uint8_t *buf;        // MSG_OPEN: name\0type\0, MSG_DATA: bytes; back to the pool after
    uint32_t len;
    int64_t length;      // MSG_OPEN: the Length header, -1 if none
} msg;

// Mounted and not being formatted; Puts and sends are refused otherwise.
static atomic_bool available;
// The storage task's own view: FAT mounted on FatFs drive pdrv. The wear
// levelling handle stays mounted throughout; the USB drive uses it while
// the FAT isn't mounted here.
static bool mounted_fs;
static BYTE pdrv = 0xff;
static wl_handle_t wl = WL_INVALID_HANDLE;
static QueueHandle_t free_q, work_q;

// Ownership. users counts storage_acquire holds; s3_has is true while the
// volume is ours (taken back and mounted, or the mount tried).
static atomic_int users;
static atomic_bool s3_has;
static atomic_uint released_ms, wanted_ms;

// Written by the storage task, read by the irda task: the last Put that
// failed and why, and the last Put closed or dropped.
static atomic_uint fail_id, done_id;
static atomic_int fail_code;
static atomic_bool done_ok;

// The irda task's side of the Put under way.
static bool put_hold;       // put_begin acquired the volume and is waiting for it
static uint32_t cur_id;
static uint8_t *cur;        // buffer being filled
static size_t cur_len;
static bool ending;         // put_end(true) sent its close
static bool overflow;       // a buffer wasn't free when needed; data lost
static atomic_bool end_lost;       // the close couldn't be queued; the Put fails

// Free space in KB as of the last mount or Put, UINT32_MAX if not known.
// Written by the storage task (and storage_init before it starts).
static atomic_uint free_kb = UINT32_MAX;
static atomic_uint total_kb = UINT32_MAX;

// --- File names ---

// A name for an object that came with none, from its type.
static const char *unnamed(const char *type)
{
    if (strcasecmp(type, "text/x-vcard") == 0) {
        return "unnamed.vcf";
    }
    if (strcasecmp(type, "text/x-vcalendar") == 0) {
        return "unnamed.vcs";
    }
    if (strcasecmp(type, "text/plain") == 0) {
        return "unnamed.txt";
    }
    return "unnamed";
}

// Makes dir/name, or dir/base-N.ext if that's taken. False if none free.
static bool unique_path(const char *dir, const char *name, char *path, size_t size)
{
    struct stat st;
    snprintf(path, size, "%s/%s", dir, name);
    if (stat(path, &st) != 0) {
        return true;
    }
    const char *dot = strrchr(name, '.');
    size_t base = dot && dot != name ? (size_t)(dot - name) : strlen(name);
    const char *ext = name + base;
    for (int i = 1; i < 1000; i++) {
        snprintf(path, size, "%s/%.*s-%d%s", dir, (int)base, name, i, ext);
        if (stat(path, &st) != 0) {
            return true;
        }
    }
    return false;
}

// --- Mounting ---

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void drive_name(char drv[3], BYTE d)
{
    drv[0] = (char)('0' + d);
    drv[1] = ':';
    drv[2] = 0;
}

// Mounts the FAT on the wear levelling handle at STORAGE_BASE, reading it
// fresh. False if there's no FAT it can read.
static bool fat_mount(void)
{
    BYTE d;
    char drv[3];
    FATFS *fs;
    if (wl == WL_INVALID_HANDLE || ff_diskio_get_drive(&d) != ESP_OK) {
        return false;
    }
    drive_name(drv, d);
    if (ff_diskio_register_wl_partition(d, wl) != ESP_OK) {
        return false;
    }
    esp_vfs_fat_conf_t conf = {.base_path = STORAGE_BASE, .fat_drive = drv, .max_files = 4};
    if (esp_vfs_fat_register_cfg(&conf, &fs) != ESP_OK) {
        ff_diskio_unregister(d);
        return false;
    }
    FRESULT fr = f_mount(fs, drv, 1);
    if (fr != FR_OK) {
        ESP_LOGW(TAG, "no FAT to mount (FatFs %d)", fr);
        f_mount(NULL, drv, 0);
        esp_vfs_fat_unregister_path(STORAGE_BASE);
        ff_diskio_unregister(d);
        return false;
    }
    pdrv = d;
    mounted_fs = true;
    return true;
}

// Every file must be closed: FatFs writes a file's data and the FAT out on
// close, and unmounting drops whatever is still cached.
static void fat_unmount(void)
{
    if (!mounted_fs) {
        return;
    }
    char drv[3];
    drive_name(drv, pdrv);
    f_mount(NULL, drv, 0);
    esp_vfs_fat_unregister_path(STORAGE_BASE);
    ff_diskio_unregister(pdrv);
    pdrv = 0xff;
    mounted_fs = false;
}

// After a mount: the folders, no stale temp file, the phone book's copy
// and the free space.
static void after_mount(void)
{
    mkdir(STORAGE_INBOX, 0775);
    mkdir(STORAGE_OUTBOX, 0775);
    unlink(TEMP_PATH);
    unlink(STORAGE_UPLOAD_TEMP);
    usbhost_clean_copies(STORAGE_OUTBOX);
    usbhost_clean_copies(STORAGE_INBOX);
    phonefile_reload();
    uint64_t total = 0, free_bytes = 0;
    esp_vfs_fat_info(STORAGE_BASE, &total, &free_bytes);
    atomic_store(&free_kb, (uint32_t)(free_bytes / 1024));
    atomic_store(&total_kb, (uint32_t)(total / 1024));
    ESP_LOGI(TAG, "mounted %s, %llu KB free of %llu KB", STORAGE_BASE,
             (unsigned long long)free_bytes / 1024, (unsigned long long)total / 1024);
}

static const esp_partition_t *partition(void)
{
    return esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_FAT,
                                    "storage");
}

// Erases the partition and starts wear levelling over again.
static bool wl_fresh(void)
{
    const esp_partition_t *part = partition();
    if (wl != WL_INVALID_HANDLE) {
        wl_unmount(wl);
        wl = WL_INVALID_HANDLE;
    }
    if (!part || esp_partition_erase_range(part, 0, part->size) != ESP_OK) {
        return false;
    }
    return wl_mount(part, &wl) == ESP_OK;
}

static FRESULT mkfs(void)
{
    BYTE d;
    char drv[3];
    if (wl == WL_INVALID_HANDLE || ff_diskio_get_drive(&d) != ESP_OK) {
        return FR_NOT_READY;
    }
    drive_name(drv, d);
    if (ff_diskio_register_wl_partition(d, wl) != ESP_OK) {
        return FR_NOT_READY;
    }
    const size_t work_size = 4096;
    void *work = malloc(work_size);
    FRESULT fr = FR_NOT_ENOUGH_CORE;
    if (work) {
        MKFS_PARM opt = {
            // FAT only: exFAT is on for flash drives (ffconf_exfat.h).
            .fmt = FM_FAT | FM_FAT32 | FM_SFD,
            .n_fat = 2,
            .au_size = 4096,
        };
        fr = f_mkfs(drv, &opt, work, work_size);
        free(work);
    }
    ff_diskio_unregister(d);
    return fr;
}

// Formats the partition, labelled POLLEN, and mounts it. If wear levelling
// won't mount or the format fails, the partition is erased first.
static bool format(void)
{
    fat_unmount();
    if (wl == WL_INVALID_HANDLE) {
        ESP_LOGW(TAG, "wear levelling won't mount, erasing the partition");
        if (!wl_fresh()) {
            ESP_LOGE(TAG, "can't start wear levelling");
            return false;
        }
    }
    FRESULT fr = mkfs();
    if (fr != FR_OK) {
        ESP_LOGW(TAG, "format failed (FatFs %d), erasing the partition", fr);
        if (!wl_fresh() || (fr = mkfs()) != FR_OK) {
            ESP_LOGE(TAG, "format failed (FatFs %d)", fr);
            return false;
        }
    }
    if (!fat_mount()) {
        return false;
    }
    char label[12];
    snprintf(label, sizeof(label), "%d:POLLEN", pdrv);
    fr = f_setlabel(label);
    if (fr != FR_OK) {
        ESP_LOGW(TAG, "couldn't set the volume label (FatFs %d)", fr);
    }
    return true;
}

// True if the volume is blank (erased) or holds a FAT boot sector whose
// sector size isn't the wear levelling one, as left by a build with 512-byte
// sectors. Either way there's nothing on it FatFs can read.
static bool needs_first_format(void)
{
    if (wl == WL_INVALID_HANDLE) {
        return false;
    }
    uint8_t *b = heap_caps_malloc(512, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!b) {
        return false;
    }
    bool format_it = false;
    esp_err_t err = wl_read(wl, 0, b, 512);
    bool blank = err == ESP_OK;
    for (int i = 0; blank && i < 512; i++) {
        blank = b[i] == 0xff;
    }
    if (blank) {
        ESP_LOGW(TAG, "storage is blank");
        format_it = true;
    } else if (err == ESP_OK && b[510] == 0x55 && b[511] == 0xaa &&
        (b[0] == 0xeb || b[0] == 0xe9)) {
        unsigned ss = b[11] | b[12] << 8;
        format_it = (ss == 512 || ss == 1024 || ss == 2048 || ss == 4096) && ss != wl_sector_size(wl);
        if (format_it) {
            ESP_LOGW(TAG, "storage has %u-byte sectors, wear levelling has %u", ss,
                     (unsigned)wl_sector_size(wl));
        }
    }
    free(b);
    return format_it;
}

// --- Ownership: the S3 or the USB host ---

static const char *action_text(owner_action a)
{
    switch (a) {
    case OWNER_TAKE_LATE:
        return "usb: computer still writing after 10 s, taking the drive anyway";
    case OWNER_TAKE_GONE:
        return "usb: computer gone, drive back to Pollen";
    default:
        return "usb: drive back to Pollen";
    }
}

// From the storage task, with no file of its own open when busy is false.
static void ownership_step(bool busy)
{
    static bool host_seen;
    bool host = usb_drive_host();
    if (host != host_seen) {
        host_seen = host;
        ESP_LOGI(TAG, "usb: computer %s", host ? "attached" : "gone");
    }
    owner_in in = {
        .host_has = usb_drive_host_has(),
        .host = host,
        .suspended = usb_drive_suspended(),
        .users = atomic_load(&users),
        .busy = busy || wl == WL_INVALID_HANDLE,
        .now_ms = now_ms(),
        .released_ms = atomic_load(&released_ms),
        .wanted_ms = atomic_load(&wanted_ms),
        .write_ms = usb_drive_write_ms(),
    };
    owner_action a = owner_decide(&in);
    if (a == OWNER_GIVE) {
        // Cleared before users is checked again, and storage_acquire counts
        // before it looks at s3_has, so one of the two always sees the other.
        atomic_store(&s3_has, false);
        if (atomic_load(&users) > 0) {
            atomic_store(&s3_has, true);
            return;
        }
        atomic_store(&available, false);
        fat_unmount();
        usb_drive_give(wl);
        ESP_LOGI(TAG, "usb: drive to the computer");
    } else if (a != OWNER_STAY) {
        usb_drive_take();
        ESP_LOGI(TAG, "%s", action_text(a));
        // Fresh: the host may have changed anything.
        if (fat_mount()) {
            after_mount();
            atomic_store(&available, true);
        } else {
            ESP_LOGE(TAG, "can't mount storage; beams are refused until \"format yes\"");
        }
        atomic_store(&s3_has, true);
    }
}

void storage_acquire(void)
{
    if (atomic_load(&users) == 0) {
        atomic_store(&wanted_ms, now_ms());
    }
    atomic_fetch_add(&users, 1);
}

void storage_release(void)
{
    // The time first, so the hand back never sees users at 0 with an old time.
    atomic_store(&released_ms, now_ms());
    atomic_fetch_sub(&users, 1);
}

bool storage_owned(void)
{
    return atomic_load(&s3_has);
}

bool storage_acquire_wait(uint32_t ms)
{
    storage_acquire();
    int64_t until = esp_timer_get_time() + (int64_t)ms * 1000;
    while (!storage_owned()) {
        if (esp_timer_get_time() > until) {
            storage_release();
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return true;
}

void storage_status(storage_state *st)
{
    st->host = usb_drive_host();
    st->host_has = usb_drive_host_has();
    st->owned = storage_owned();
    st->available = storage_available();
    st->users = atomic_load(&users);
}

// --- The storage task: the only one that writes files ---

static void fail(uint32_t id, int code)
{
    atomic_store(&fail_code, code);
    atomic_store(&fail_id, id);
}

static int errno_code(void)
{
    return errno == ENOSPC ? OBEX_RSP_DATABASE_FULL : OBEX_RSP_INTERNAL_ERROR;
}

// Where the Put under way is going: Pollen's inbox, or the flash drive's
// (holding the drive) when beams are saved there.
static bool to_drive;
static const char *put_dir = STORAGE_INBOX;
static const char *put_temp = TEMP_PATH;

// Drops a Put's file that won't be kept, and the drive's hold.
static void drop_file(FILE **fp)
{
    if (*fp) {
        fclose(*fp);
        unlink(put_temp);
        *fp = NULL;
    }
    if (to_drive) {
        to_drive = false;
        usbhost_release();
    }
}

// Each Put is written to a temp file and renamed into the inbox on a good
// close.
static void storage_task(void *arg)
{
    FILE *fp = NULL;
    bool failed = false;
    char name[OBEX_MAX_NAME], type[OBEX_MAX_TYPE], path[160];
    uint32_t size = 0;
    int64_t started = 0;
    msg m;
    for (;;) {
        if ((fp || to_drive) && atomic_load(&end_lost)) {
            // The close never reached us, so end the file and drop the
            // drive's hold here.
            drop_file(&fp);
        }
        ownership_step(fp != NULL);
        if (xQueueReceive(work_q, &m, pdMS_TO_TICKS(50)) != pdTRUE) {
            continue;
        }
        switch (m.kind) {
        case MSG_OPEN: {
            snprintf(name, sizeof(name), "%s", (const char *)m.buf);
            snprintf(type, sizeof(type), "%s", (const char *)m.buf + strlen((const char *)m.buf) + 1);
            xQueueSend(free_q, &m.buf, portMAX_DELAY);
            // The last Put's close never came.
            drop_file(&fp);
            failed = false;
            size = 0;
            started = esp_timer_get_time();
            to_drive = save_to_drive(usbhost_mode(), usbhost_save_to(), usbhost_mounted()) &&
                       usbhost_acquire();
            if (to_drive && !usbhost_make_inbox()) {
                ESP_LOGW(TAG, "can't make %s, saving to Pollen", USBHOST_INBOX);
                usbhost_release();
                to_drive = false;
            }
            put_dir = to_drive ? USBHOST_INBOX : STORAGE_INBOX;
            put_temp = to_drive ? USBHOST_INBOX "/.receiving.part" : TEMP_PATH;
            uint64_t total = 0, free_bytes = 0;
            if (m.length > 0 && esp_vfs_fat_info(to_drive ? USBHOST_BASE : STORAGE_BASE, &total, &free_bytes) == ESP_OK
                && (uint64_t)m.length + 16384 > free_bytes) {
                ESP_LOGW(TAG, "\"%s\" is %lld bytes, %llu free", name, (long long)m.length,
                         (unsigned long long)free_bytes);
                fail(m.id, OBEX_RSP_DATABASE_FULL);
                failed = true;
                break;
            }
            fp = fopen(put_temp, "wb");
            if (fp && to_drive) {
                // BUF_SIZE writes straight through, so no USB transfer is
                // bigger (usbhost.h).
                setvbuf(fp, NULL, _IONBF, 0);
            }
            if (!fp) {
                ESP_LOGE(TAG, "can't create %s: %s", put_temp, strerror(errno));
                fail(m.id, errno_code());
                failed = true;
            }
            break;
        }
        case MSG_DATA:
            if (fp && !failed && fwrite(m.buf, 1, m.len, fp) != m.len) {
                ESP_LOGE(TAG, "writing %s: %s", put_temp, strerror(errno));
                fail(m.id, errno_code());
                failed = true;
            }
            // Sync every 64 KB so a reset mid-Put leaves a temp file that
            // owns its clusters, and the unlink at mount frees them.
            if (fp && !failed && (size + m.len) / 65536 != size / 65536) {
                fflush(fp);
                fsync(fileno(fp));
            }
            size += m.len;
            xQueueSend(free_q, &m.buf, portMAX_DELAY);
            break;
        case MSG_CLOSE:
        case MSG_ABORT: {
            bool ok = m.kind == MSG_CLOSE && fp && !failed;
            path[0] = 0;
            if (fp) {
                if (fclose(fp) != 0 && ok) {
                    ESP_LOGE(TAG, "closing %s: %s", put_temp, strerror(errno));
                    fail(m.id, errno_code());
                    ok = false;
                }
                fp = NULL;
            }
            if (ok) {
                char safe[OBEX_MAX_NAME];
                bool cut;
                fat_safe_name(name, safe, sizeof(safe), OBEX_NAME_UNITS, &cut);
                if (cut) {
                    ESP_LOGW(TAG, "\"%s\" cut to %d characters", name, OBEX_NAME_UNITS);
                }
                if (!safe[0]) {
                    snprintf(safe, sizeof(safe), "%s", unnamed(type));
                }
                if (!unique_path(put_dir, safe, path, sizeof(path)) || rename(put_temp, path) != 0) {
                    ESP_LOGE(TAG, "can't save %s: %s", path, strerror(errno));
                    fail(m.id, OBEX_RSP_INTERNAL_ERROR);
                    ok = false;
                }
            }
            if (!ok) {
                unlink(put_temp);
            }
            int ms = (int)((esp_timer_get_time() - started) / 1000);
            ESP_LOGI(TAG, "put \"%s\" type \"%s\", %lu bytes, %s: %s (%d ms)", name, type,
                     (unsigned long)size, ok ? path : "deleted", ok ? "ok" : "failed", ms);
            if (ok) {
                uis_received(path + strlen(put_dir) + 1);
            } else {
                uis_event("Receive failed");
            }
            if (to_drive) {
                usbhost_refresh_free();
                to_drive = false;
                usbhost_release();
            } else {
                uint64_t total = 0, free_bytes = 0;
                if (esp_vfs_fat_info(STORAGE_BASE, &total, &free_bytes) == ESP_OK) {
                    atomic_store(&free_kb, (uint32_t)(free_bytes / 1024));
                }
            }
            atomic_store(&done_ok, ok);
            atomic_store(&done_id, m.id);
            storage_release();   // the Put's hold, from storage_put_begin
            break;
        }
        case MSG_FORMAT:
            drop_file(&fp);
            ESP_LOGW(TAG, "formatting storage, everything on it goes");
            if (format()) {
                after_mount();
                phonefile_example();
                atomic_store(&available, true);
                uis_event("Storage formatted");
            } else {
                ESP_LOGE(TAG, "storage stays unavailable");
                uis_event("Format failed");
            }
            storage_release();   // the caller's hold
            break;
        }
    }
}

// --- The irda task's side ---

static bool post(uint8_t kind, uint8_t *buf, size_t len, int64_t length)
{
    msg m = {.kind = kind, .id = cur_id, .buf = buf, .len = (uint32_t)len, .length = length};
    return xQueueSend(work_q, &m, 0) == pdTRUE;
}

// Returns a buffer to the pool unsent.
static void give_back(uint8_t *buf)
{
    if (buf) {
        xQueueSend(free_q, &buf, 0);
    }
}

// Ends put_begin's hold when the Put won't go ahead.
static int refuse(int code)
{
    if (put_hold) {
        put_hold = false;
        storage_release();
    }
    return code;
}

int storage_put_begin(const char *name, const char *type, int64_t length)
{
    // The hold is taken once, then put_begin is asked again until the
    // volume is back from the host. It passes to the Put once accepted.
    if (!put_hold) {
        put_hold = true;
        storage_acquire();
    }
    if (!storage_owned()) {
        return OBEX_WAIT;
    }
    if (!atomic_load(&available)) {
        return refuse(OBEX_RSP_UNAVAILABLE);
    }
    // One for the name, one to fill, one spare. Short only right after an
    // aborted Put the storage task is still writing out; obex asks again.
    if (uxQueueMessagesWaiting(free_q) < 3) {
        return OBEX_WAIT;
    }
    cur_id++;
    ending = false;
    overflow = false;
    atomic_store(&end_lost, false);
    uint8_t *nb;
    xQueueReceive(free_q, &nb, 0);
    size_t nl = strlen(name), tl = strlen(type);
    memcpy(nb, name, nl + 1);
    memcpy(nb + nl + 1, type, tl + 1);
    if (!post(MSG_OPEN, nb, nl + tl + 2, length)) {
        give_back(nb);
        return refuse(OBEX_RSP_UNAVAILABLE);
    }
    // The storage task releases it after the Put's close or abort.
    put_hold = false;
    xQueueReceive(free_q, &cur, 0);
    cur_len = 0;
    return 0;
}

void storage_put_abandon(void)
{
    refuse(0);
}

void storage_put_data(const uint8_t *data, size_t n)
{
    while (n && !overflow) {
        if (!cur && xQueueReceive(free_q, &cur, 0) != pdTRUE) {
            cur = NULL;
            overflow = true;
            break;
        }
        size_t k = BUF_SIZE - cur_len < n ? BUF_SIZE - cur_len : n;
        memcpy(cur + cur_len, data, k);
        cur_len += k;
        data += k;
        n -= k;
        if (cur_len == BUF_SIZE) {
            if (!post(MSG_DATA, cur, cur_len, 0)) {
                give_back(cur);
                overflow = true;
            }
            cur = NULL;
            cur_len = 0;
        }
    }
}

void storage_put_end(bool ok)
{
    ok = ok && !overflow;
    if (ok && cur && cur_len) {
        if (!post(MSG_DATA, cur, cur_len, 0)) {
            give_back(cur);
            ok = false;
            overflow = true;
        }
    } else {
        give_back(cur);
    }
    cur = NULL;
    cur_len = 0;
    // The work queue holds every buffer plus room for these, so this should
    // go. If not, the Put fails now and the next MSG_OPEN or a reboot
    // deletes the temp file.
    if (!post(ok ? MSG_CLOSE : MSG_ABORT, NULL, 0, 0)) {
        ESP_LOGE(TAG, "work queue full at the end of a put");
        atomic_store(&end_lost, true);
        storage_release();   // the storage task won't; it keeps the file until the next Put
    }
    ending = true;
}

int storage_put_ready(void)
{
    if (overflow || atomic_load(&end_lost)) {
        return OBEX_RSP_INTERNAL_ERROR;
    }
    if (ending) {
        // The final reply waits until the file is closed.
        if (atomic_load(&done_id) != cur_id) {
            return OBEX_WAIT;
        }
        if (atomic_load(&done_ok)) {
            return 0;
        }
        return atomic_load(&fail_id) == cur_id ? atomic_load(&fail_code) : OBEX_RSP_INTERNAL_ERROR;
    }
    if (atomic_load(&fail_id) == cur_id) {
        return atomic_load(&fail_code);
    }
    return uxQueueMessagesWaiting(free_q) >= 2 ? 0 : OBEX_WAIT;
}

// --- Setup ---

bool storage_available(void)
{
    return atomic_load(&available);
}

uint32_t storage_free_kb(void)
{
    return atomic_load(&free_kb);
}

uint32_t storage_total_kb(void)
{
    return atomic_load(&total_kb);
}

void storage_refresh_free(void)
{
    uint64_t total = 0, free_bytes = 0;
    if (storage_available() && esp_vfs_fat_info(STORAGE_BASE, &total, &free_bytes) == ESP_OK) {
        atomic_store(&free_kb, (uint32_t)(free_bytes / 1024));
    }
}

bool storage_format(void)
{
    if (!work_q) {
        return false;
    }
    bool was = atomic_exchange(&available, false);
    msg m = {.kind = MSG_FORMAT};
    if (xQueueSend(work_q, &m, 0) != pdTRUE) {
        atomic_store(&available, was);
        return false;
    }
    return true;
}

bool storage_init(bool usb_device)
{
    phonefile_init();
    free_q = xQueueCreate(NBUFS, sizeof(uint8_t *));
    work_q = xQueueCreate(NBUFS + 8, sizeof(msg));
    for (int i = 0; i < NBUFS; i++) {
        uint8_t *b = heap_caps_malloc(BUF_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!b) {
            b = malloc(BUF_SIZE);
        }
        if (!b) {
            ESP_LOGE(TAG, "no memory for buffers");
            return false;
        }
        xQueueSend(free_q, &b, 0);
    }
    // Only formats by itself when there's nothing readable on it: a FAT that
    // won't mount may still hold files, and a computer can format it over USB.
    const esp_partition_t *part = partition();
    esp_err_t err = part ? wl_mount(part, &wl) : ESP_ERR_NOT_FOUND;
    if (err != ESP_OK) {
        wl = WL_INVALID_HANDLE;
        ESP_LOGE(TAG, "wear levelling won't mount (%s)", esp_err_to_name(err));
    }
    if (fat_mount()) {
        after_mount();
        atomic_store(&available, true);
    } else if (needs_first_format()) {
        // Erased, or left by an older build whose files can't be read here.
        ESP_LOGW(TAG, "formatting storage, everything on it goes");
        if (format()) {
            after_mount();
            phonefile_example();
            atomic_store(&available, true);
            uis_event("Storage formatted");
        } else {
            ESP_LOGE(TAG, "can't format storage; beams are refused");
        }
    } else {
        ESP_LOGE(TAG, "can't mount storage; beams are refused until \"format yes\"");
    }
    // Ours until the storage task hands it to a host.
    atomic_store(&s3_has, true);
    // In Flash drive mode the port is a USB host, so the volume stays ours.
    if (!usb_device) {
        ESP_LOGI(TAG, "USB in Flash drive mode, storage stays with Pollen");
    } else if (!usb_drive_init()) {
        ESP_LOGE(TAG, "no USB drive");
    }
    // Started either way, so the console can format.
    xTaskCreate(storage_task, "storage", 6144, NULL, 5, NULL);
    return mounted_fs;
}
