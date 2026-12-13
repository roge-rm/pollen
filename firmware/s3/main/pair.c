// SPDX-License-Identifier: GPL-3.0-or-later
// See pair.h. Nothing here logs a key.
#include "pair.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_random.h"
#include "nvs.h"

static const char *TAG = "pair";

#define NVS_NS "pollen"
#define NVS_KEY "pairs"

static pair_list list;              // under mx
static SemaphoreHandle_t mx;
static void (*on_change)(void);

static void take(void)
{
    xSemaphoreTake(mx, portMAX_DELAY);
}

static void give(void)
{
    xSemaphoreGive(mx);
}

// Saves l, under mx.
static bool save(const pair_list *l)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    bool ok = nvs_set_blob(h, NVS_KEY, l, sizeof(*l)) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

bool pair_init(void)
{
    mx = xSemaphoreCreateMutex();
    if (!mx) {
        return false;
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t n = sizeof(list);
        if (nvs_get_blob(h, NVS_KEY, &list, &n) != ESP_OK || n != sizeof(list) || !pairlist_valid(&list)) {
            if (n == sizeof(list) && list.count) {
                ESP_LOGE(TAG, "saved devices don't make sense, ignored");
            }
            pairlist_wipe(&list, sizeof(list));
        }
        nvs_close(h);
    }
    ESP_LOGI(TAG, "%d paired", list.count);
    return true;
}

void pair_on_change(void (*fn)(void))
{
    on_change = fn;
}

static void changed(void)
{
    if (on_change) {
        on_change();
    }
}

int pair_count(void)
{
    take();
    int n = list.count;
    give();
    return n;
}

int pair_names(char names[PAIR_MAX][PAIR_ID_MAX + 1])
{
    take();
    int n = list.count;
    for (int i = 0; i < n; i++) {
        memcpy(names[i], list.dev[i].id, PAIR_ID_MAX + 1);
    }
    give();
    return n;
}

// Applies a change to a copy, saves it, then uses it.
static pair_result commit(pair_list *copy, pair_result r)
{
    if (r == PAIR_OK) {
        if (save(copy)) {
            list = *copy;
        } else {
            r = PAIR_SAVE;
        }
    }
    pairlist_wipe(copy, sizeof(*copy));
    return r;
}

pair_result pair_new(char id[PAIR_ID_MAX + 1], uint8_t key[PAIR_KEY_LEN])
{
    pair_list copy;
    take();
    copy = list;
    pair_result r = PAIR_FULL;
    if (copy.count < PAIR_MAX && pairlist_next_name(&copy, id)) {
        esp_fill_random(key, PAIR_KEY_LEN);
        r = commit(&copy, pairlist_add(&copy, id, key));
    } else {
        pairlist_wipe(&copy, sizeof(copy));
    }
    give();
    if (r != PAIR_OK) {
        pairlist_wipe(key, PAIR_KEY_LEN);
        return r;
    }
    ESP_LOGI(TAG, "paired %s", id);
    changed();
    return r;
}

pair_result pair_forget(const char *id)
{
    pair_list copy;
    take();
    copy = list;
    pair_result r = commit(&copy, pairlist_remove(&copy, id));
    give();
    if (r == PAIR_OK) {
        ESP_LOGI(TAG, "removed %s", id);
        changed();
    }
    return r;
}

pair_result pair_rename(const char *from, const char *to)
{
    pair_list copy;
    take();
    copy = list;
    pair_result r = commit(&copy, pairlist_rename(&copy, from, to));
    give();
    if (r == PAIR_OK) {
        ESP_LOGI(TAG, "renamed %s to %s", from, to);
        changed();
    }
    return r;
}

bool pair_key(const uint8_t *id, size_t len, uint8_t key[PAIR_KEY_LEN])
{
    take();
    int i = pairlist_find(&list, id, len);
    if (i >= 0 && key) {
        memcpy(key, list.dev[i].key, PAIR_KEY_LEN);
    }
    give();
    return i >= 0;
}
