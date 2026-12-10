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
#include "wear_levelling.h"
#include "obex.h"

static const char *TAG = "storage";

// Buffers between the irda task and the storage task. One OBEX packet
// (OBEX_MAX_PACKET) spans at most two, so the irda task holds a Put reply
// while fewer than two are free and the peer can't overrun the pool.
#define BUF_SIZE 4096
#define NBUFS    16
// Longest file name kept, in UTF-8 bytes. FAT allows 255 UTF-16 units.
#define NAME_MAX_BYTES 100

enum { MSG_OPEN, MSG_DATA, MSG_CLOSE, MSG_ABORT };

typedef struct {
    uint8_t kind;
    uint32_t id;         // which Put
    uint8_t *buf;        // MSG_OPEN: name\0type\0, MSG_DATA: bytes; back to the pool after
    uint32_t len;
    int64_t length;      // MSG_OPEN: the Length header, -1 if none
} msg;

static bool mounted;
static wl_handle_t wl = WL_INVALID_HANDLE;
static QueueHandle_t free_q, work_q;

// Written by the storage task, read by the irda task: the last Put that
// failed and why, and the last Put closed or dropped.
static atomic_uint fail_id, done_id;
static atomic_int fail_code;
static atomic_bool done_ok;

// The irda task's side of the Put under way.
static uint32_t cur_id;
static uint8_t *cur;        // buffer being filled
static size_t cur_len;
static bool ending;         // put_end(true) sent its close
static bool overflow;       // a buffer wasn't free when needed; data lost

// --- File names ---

// Copies name to out (size outsz) as a FAT-safe name: no control or
// reserved characters, no leading or trailing dots and spaces, cut to
// NAME_MAX_BYTES at a UTF-8 character, keeping a short extension.
static void safe_name(const char *name, char *out, size_t outsz)
{
    char tmp[OBEX_MAX_NAME];
    size_t k = 0;
    for (const char *p = name; *p && k + 1 < sizeof(tmp); p++) {
        unsigned char c = (unsigned char)*p;
        tmp[k++] = c < 0x20 || c == 0x7f || strchr("\"*/:<>?\\|", c) ? '_' : (char)c;
    }
    tmp[k] = 0;
    char *s = tmp;
    while (*s == ' ' || *s == '.') {
        s++;
    }
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '.')) {
        s[--n] = 0;
    }
    size_t max = outsz - 1 < NAME_MAX_BYTES ? outsz - 1 : NAME_MAX_BYTES;
    if (n > max) {
        const char *dot = strrchr(s, '.');
        size_t ext = dot && strlen(dot) <= 10 ? strlen(dot) : 0;
        size_t keep = max - ext;
        while (keep && ((unsigned char)s[keep] & 0xc0) == 0x80) {
            keep--;   // don't split a character
        }
        memmove(s + keep, s + n - ext, ext + 1);
        n = keep + ext;
    }
    memcpy(out, s, n + 1);
}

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

// Makes inbox/name, or inbox/base-N.ext if that's taken. False if none free.
static bool unique_path(const char *name, char *path, size_t size)
{
    struct stat st;
    snprintf(path, size, STORAGE_INBOX "/%s", name);
    if (stat(path, &st) != 0) {
        return true;
    }
    const char *dot = strrchr(name, '.');
    size_t base = dot && dot != name ? (size_t)(dot - name) : strlen(name);
    const char *ext = name + base;
    for (int i = 1; i < 1000; i++) {
        snprintf(path, size, STORAGE_INBOX "/%.*s-%d%s", (int)base, name, i, ext);
        if (stat(path, &st) != 0) {
            return true;
        }
    }
    return false;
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

static void storage_task(void *arg)
{
    FILE *fp = NULL;
    bool failed = false;
    char name[OBEX_MAX_NAME], type[OBEX_MAX_TYPE], path[160];
    uint32_t size = 0;
    int64_t started = 0;
    msg m;
    for (;;) {
        xQueueReceive(work_q, &m, portMAX_DELAY);
        switch (m.kind) {
        case MSG_OPEN: {
            snprintf(name, sizeof(name), "%s", (const char *)m.buf);
            snprintf(type, sizeof(type), "%s", (const char *)m.buf + strlen((const char *)m.buf) + 1);
            xQueueSend(free_q, &m.buf, portMAX_DELAY);
            fp = NULL;
            failed = false;
            size = 0;
            started = esp_timer_get_time();
            char safe[NAME_MAX_BYTES + 1];
            safe_name(name, safe, sizeof(safe));
            if (!safe[0]) {
                snprintf(safe, sizeof(safe), "%s", unnamed(type));
            }
            uint64_t total = 0, free_bytes = 0;
            if (m.length > 0 && esp_vfs_fat_info(STORAGE_BASE, &total, &free_bytes) == ESP_OK
                && (uint64_t)m.length + 16384 > free_bytes) {
                ESP_LOGW(TAG, "\"%s\" is %lld bytes, %llu free", name, (long long)m.length,
                         (unsigned long long)free_bytes);
                fail(m.id, OBEX_RSP_DATABASE_FULL);
                failed = true;
                path[0] = 0;
                break;
            }
            if (!unique_path(safe, path, sizeof(path))) {
                fail(m.id, OBEX_RSP_INTERNAL_ERROR);
                failed = true;
                path[0] = 0;
                break;
            }
            fp = fopen(path, "wb");
            if (!fp) {
                ESP_LOGE(TAG, "can't create %s: %s", path, strerror(errno));
                fail(m.id, errno_code());
                failed = true;
            }
            break;
        }
        case MSG_DATA:
            if (fp && !failed && fwrite(m.buf, 1, m.len, fp) != m.len) {
                ESP_LOGE(TAG, "writing %s: %s", path, strerror(errno));
                fail(m.id, errno_code());
                failed = true;
            }
            size += m.len;
            xQueueSend(free_q, &m.buf, portMAX_DELAY);
            break;
        case MSG_CLOSE:
        case MSG_ABORT: {
            bool ok = m.kind == MSG_CLOSE && fp && !failed;
            if (fp) {
                if (fclose(fp) != 0 && ok) {
                    ESP_LOGE(TAG, "closing %s: %s", path, strerror(errno));
                    fail(m.id, errno_code());
                    ok = false;
                }
                fp = NULL;
                if (!ok) {
                    unlink(path);
                }
            }
            int ms = (int)((esp_timer_get_time() - started) / 1000);
            ESP_LOGI(TAG, "put \"%s\" type \"%s\", %lu bytes, %s: %s (%d ms)", name, type,
                     (unsigned long)size, ok ? path : "deleted", ok ? "ok" : "failed", ms);
            atomic_store(&done_ok, ok);
            atomic_store(&done_id, m.id);
            break;
        }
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

int storage_put_begin(const char *name, const char *type, int64_t length)
{
    if (!mounted) {
        return OBEX_RSP_UNAVAILABLE;
    }
    // One for the name, one to fill, one spare. Short only right after an
    // aborted Put the storage task is still writing out.
    if (uxQueueMessagesWaiting(free_q) < 3) {
        return OBEX_RSP_UNAVAILABLE;
    }
    cur_id++;
    ending = false;
    overflow = false;
    uint8_t *nb;
    xQueueReceive(free_q, &nb, 0);
    size_t nl = strlen(name), tl = strlen(type);
    memcpy(nb, name, nl + 1);
    memcpy(nb + nl + 1, type, tl + 1);
    if (!post(MSG_OPEN, nb, nl + tl + 2, length)) {
        give_back(nb);
        return OBEX_RSP_UNAVAILABLE;
    }
    xQueueReceive(free_q, &cur, 0);
    cur_len = 0;
    return 0;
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
    // The work queue holds every buffer plus room for these, so this goes.
    if (!post(ok ? MSG_CLOSE : MSG_ABORT, NULL, 0, 0)) {
        ESP_LOGE(TAG, "work queue full at the end of a put");
    }
    ending = true;
}

int storage_put_ready(void)
{
    if (overflow) {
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

bool storage_init(void)
{
    esp_vfs_fat_mount_config_t cfg = {
        .format_if_mount_failed = true,
        .max_files = 4,
        .allocation_unit_size = 4096,
    };
    esp_err_t err = esp_vfs_fat_spiflash_mount_rw_wl(STORAGE_BASE, "storage", &cfg, &wl);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "can't mount storage: %s", esp_err_to_name(err));
        return false;
    }
    mkdir(STORAGE_INBOX, 0775);
    mkdir(STORAGE_OUTBOX, 0775);
    uint64_t total = 0, free_bytes = 0;
    esp_vfs_fat_info(STORAGE_BASE, &total, &free_bytes);
    ESP_LOGI(TAG, "mounted %s, %llu KB free of %llu KB", STORAGE_BASE,
             (unsigned long long)free_bytes / 1024, (unsigned long long)total / 1024);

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
    xTaskCreate(storage_task, "storage", 6144, NULL, 5, NULL);
    mounted = true;
    return true;
}
