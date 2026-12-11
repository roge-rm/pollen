// SPDX-License-Identifier: GPL-3.0-or-later
// See phonefile.h. The text and the parsed phone book go in PSRAM.
#include "phonefile.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "control.h"

static const char *TAG = "phone";

#define TEMP_PATH STORAGE_BASE "/phonebook.tmp"

static phonebook *cache;          // in PSRAM, behind cache_mx
static SemaphoreHandle_t cache_mx;
static SemaphoreHandle_t change_mx;   // one phonefile_change at a time

static void *big_alloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : heap_caps_malloc(n, MALLOC_CAP_8BIT);
}

// The file's text into buf (size bytes), cut at size. 0 if it's missing.
static size_t read_text(char *buf, size_t size)
{
    FILE *f = fopen(PHONEBOOK_PATH, "rb");
    if (!f) {
        return 0;
    }
    size_t n = fread(buf, 1, size, f);
    fclose(f);
    return n;
}

void phonefile_init(void)
{
    cache_mx = xSemaphoreCreateMutex();
    change_mx = xSemaphoreCreateMutex();
    cache = heap_caps_calloc(1, sizeof(phonebook), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!cache) {
        cache = calloc(1, sizeof(phonebook));
    }
}

// The copy from text.
static void cache_set(const char *text, size_t len)
{
    if (!cache || !cache_mx) {
        return;
    }
    xSemaphoreTake(cache_mx, portMAX_DELAY);
    phonebook_parse(cache, text, len);
    int count = cache->count;
    bool strict = cache->strict;
    xSemaphoreGive(cache_mx);
    ESP_LOGI(TAG, "phone book: %d entr%s, strict %s", count, count == 1 ? "y" : "ies",
             strict ? "on" : "off");
}

void phonefile_reload(void)
{
    char *text = big_alloc(PHONEBOOK_FILE_MAX);
    if (!text) {
        ESP_LOGW(TAG, "no memory to read the phone book");
        return;
    }
    cache_set(text, read_text(text, PHONEBOOK_FILE_MAX));
    heap_caps_free(text);
}

void phonefile_cached(phonebook *pb)
{
    pb->count = 0;
    pb->strict = false;
    if (!cache || !cache_mx) {
        return;
    }
    xSemaphoreTake(cache_mx, portMAX_DELAY);
    *pb = *cache;
    xSemaphoreGive(cache_mx);
}

static bool take(uint32_t wait_ms, phonefile_result *r)
{
    if (!storage_acquire_wait(wait_ms)) {
        *r = PHONEFILE_NO_DRIVE;
        return false;
    }
    if (!storage_available()) {
        storage_release();
        *r = PHONEFILE_NO_STORAGE;
        return false;
    }
    return true;
}

static phonefile_result change(const char *del, const char *add, int strict, int *removed);

static bool write_text(const char *text, size_t n)
{
    FILE *f = fopen(TEMP_PATH, "wb");
    if (!f) {
        return false;
    }
    bool ok = fwrite(text, 1, n, f) == n;
    ok = fclose(f) == 0 && ok;
    if (ok) {
        // FAT's rename won't replace a file.
        unlink(PHONEBOOK_PATH);
        ok = rename(TEMP_PATH, PHONEBOOK_PATH) == 0;
    }
    if (!ok) {
        unlink(TEMP_PATH);
    }
    return ok;
}

void phonefile_example(void)
{
    struct stat st;
    if (stat(PHONEBOOK_PATH, &st) == 0) {
        return;
    }
    if (write_text(phonebook_example, strlen(phonebook_example))) {
        ESP_LOGI(TAG, "wrote an example %s", PHONEBOOK_PATH);
    } else {
        ESP_LOGW(TAG, "couldn't write %s", PHONEBOOK_PATH);
    }
}

// Entry lines in text, with no limit.
static int count_entries(const char *text, size_t len)
{
    int count = 0;
    const char *p = text, *end = text + len;
    phonebook_entry e;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        size_t n = nl ? (size_t)(nl - p) : (size_t)(end - p);
        count += phonebook_parse_line(p, n, &e);
        p += n + (nl ? 1 : 0);
    }
    return count;
}

bool phonefile_try_route(const char *dialled, phonebook_entry *out, phonebook_route *route)
{
    if (!cache || !cache_mx || xSemaphoreTake(cache_mx, 0) != pdTRUE) {
        return false;
    }
    *route = phonebook_route_dial(cache, dialled, out);
    xSemaphoreGive(cache_mx);
    return true;
}

phonefile_result phonefile_change(const char *del, const char *add, int strict, int *removed)
{
    if (!change_mx) {
        return PHONEFILE_NO_STORAGE;
    }
    xSemaphoreTake(change_mx, portMAX_DELAY);
    phonefile_result r = change(del, add, strict, removed);
    xSemaphoreGive(change_mx);
    return r;
}

static phonefile_result change(const char *del, const char *add, int strict, int *removed)
{
    char *in = big_alloc(PHONEBOOK_FILE_MAX);
    char *out = big_alloc(PHONEBOOK_FILE_MAX);
    phonefile_result r = PHONEFILE_NO_MEMORY;
    if (removed) {
        *removed = 0;
    }
    if (in && out && take(CONTROL_TAKE_MS, &r)) {
        phonefile_example();
        size_t n = read_text(in, PHONEBOOK_FILE_MAX);
        long len = phonebook_rewrite(in, n, out, PHONEBOOK_FILE_MAX, del, add, strict, removed);
        r = PHONEFILE_OK;
        if (len < 0 || n == PHONEBOOK_FILE_MAX) {
            r = PHONEFILE_TOO_BIG;
        } else if (add && count_entries(out, (size_t)len) > PHONEBOOK_MAX) {
            r = PHONEFILE_FULL;
        } else if (!write_text(out, (size_t)len)) {
            r = PHONEFILE_WRITE;
        } else {
            cache_set(out, (size_t)len);
        }
        storage_release();
    }
    heap_caps_free(in);
    heap_caps_free(out);
    return r;
}

const char *phonefile_error(phonefile_result r)
{
    switch (r) {
    case PHONEFILE_OK: return "done";
    case PHONEFILE_NO_DRIVE: return "couldn't get the drive back from the computer";
    case PHONEFILE_NO_STORAGE: return "storage isn't available";
    case PHONEFILE_NO_MEMORY: return "out of memory";
    case PHONEFILE_TOO_BIG: return "the file is too big";
    case PHONEFILE_FULL: return "the phone book is full (64 entries)";
    case PHONEFILE_WRITE: return "couldn't write the file";
    }
    return "?";
}
