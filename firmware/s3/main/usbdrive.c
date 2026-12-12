// SPDX-License-Identifier: GPL-3.0-or-later
// USB drive over TinyUSB (esp_tinyusb). See usbdrive.h.
//
// esp_tinyusb's MSC storage layer has its own tud_msc_* callbacks and no
// media change, so the ones that touch the medium are replaced here: the
// linker sends TinyUSB's calls to the __wrap_ versions (main/CMakeLists.txt).
// They run on the TinyUSB task. A flash write stalls the cache like the
// storage task's do; CONFIG_UART_ISR_IN_IRAM keeps the IR UART receiving.
#include "usbdrive.h"
#include <stdatomic.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "class/msc/msc_device.h"

static const char *TAG = "usb";

#define ASC_MEDIUM_NOT_PRESENT 0x3a
#define ASC_MEDIUM_CHANGED     0x28

bool __wrap_tud_msc_test_unit_ready_cb(uint8_t lun);
void __wrap_tud_msc_capacity_cb(uint8_t lun, uint32_t *block_count, uint16_t *block_size);
int32_t __wrap_tud_msc_read10_cb(uint8_t lun, uint32_t lba, uint32_t offset, void *buffer,
                                 uint32_t bufsize);
int32_t __wrap_tud_msc_write10_cb(uint8_t lun, uint32_t lba, uint32_t offset, uint8_t *buffer,
                                  uint32_t bufsize);

// Held by each callback that uses the medium and by give and take.
static SemaphoreHandle_t mux;
// Under mux.
static bool host_has;
static bool attention;          // media change not yet reported
static wl_handle_t wl = WL_INVALID_HANDLE;
static size_t sector_size, total_size;
// Read-modify-write of part of a sector. In PSRAM: the flash driver copies
// it through internal RAM itself while the cache is off.
static uint8_t *sector;

static atomic_bool configured, suspended, host_has_flag;
static atomic_uint write_ms;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

// --- Host attach, from the TinyUSB task ---

static void usb_event(tinyusb_event_t *event, void *arg)
{
    if (event->id == TINYUSB_EVENT_ATTACHED) {
        atomic_store(&suspended, false);
        atomic_store(&configured, true);
    } else if (event->id == TINYUSB_EVENT_DETACHED) {
        atomic_store(&configured, false);
    }
}

// TinyUSB's weak ones; CONFIG_TINYUSB_SUSPEND_CALLBACK and _RESUME_ are off.
// With no VBUS sensing an unplug also shows up as a suspend.
void tud_suspend_cb(bool remote_wakeup_en)
{
    atomic_store(&suspended, true);
}

void tud_resume_cb(void)
{
    atomic_store(&suspended, false);
}

// --- SCSI ---

// Takes mux and says whether the host may use the medium now. If not, the
// sense is set for the reply and mux is given back.
static bool medium_ok(uint8_t lun)
{
    xSemaphoreTake(mux, portMAX_DELAY);
    if (!host_has) {
        tud_msc_set_sense(lun, SCSI_SENSE_NOT_READY, ASC_MEDIUM_NOT_PRESENT, 0);
    } else if (attention) {
        attention = false;
        tud_msc_set_sense(lun, SCSI_SENSE_UNIT_ATTENTION, ASC_MEDIUM_CHANGED, 0);
    } else {
        return true;
    }
    xSemaphoreGive(mux);
    return false;
}

uint32_t tud_msc_inquiry2_cb(uint8_t lun, scsi_inquiry_resp_t *resp, uint32_t bufsize)
{
    // Space padded, no terminator.
    memcpy(resp->vendor_id, "Pollen  ", 8);
    memcpy(resp->product_id, "Pollen          ", 16);
    memcpy(resp->product_rev, "1.0 ", 4);
    return sizeof(*resp);
}

bool __wrap_tud_msc_test_unit_ready_cb(uint8_t lun)
{
    if (!medium_ok(lun)) {
        return false;
    }
    xSemaphoreGive(mux);
    return true;
}

void __wrap_tud_msc_capacity_cb(uint8_t lun, uint32_t *block_count, uint16_t *block_size)
{
    *block_count = 0;
    *block_size = 0;
    if (!medium_ok(lun)) {
        return;
    }
    *block_count = total_size / sector_size;
    *block_size = (uint16_t)sector_size;
    xSemaphoreGive(mux);
}

static bool in_range(uint8_t lun, uint32_t lba, size_t addr, uint32_t n)
{
    // Check the LBA first: lba * sector_size wraps in 32 bits for a bad LBA.
    if (lba >= total_size / sector_size || addr + n > total_size || addr + n < addr) {
        tud_msc_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x21, 0);   // LBA out of range
        return false;
    }
    return true;
}

int32_t __wrap_tud_msc_read10_cb(uint8_t lun, uint32_t lba, uint32_t offset, void *buffer,
                                 uint32_t bufsize)
{
    if (!medium_ok(lun)) {
        return -1;
    }
    size_t addr = (size_t)lba * sector_size + offset;
    int32_t r = -1;
    if (in_range(lun, lba, addr, bufsize)) {
        if (wl_read(wl, addr, buffer, bufsize) == ESP_OK) {
            r = (int32_t)bufsize;
        } else {
            tud_msc_set_sense(lun, SCSI_SENSE_MEDIUM_ERROR, 0x11, 0);   // unrecovered read error
        }
    }
    xSemaphoreGive(mux);
    return r;
}

// Whole sectors are erased and written; a part sector is read, patched and
// written back.
static esp_err_t write_bytes(size_t addr, const uint8_t *src, size_t n)
{
    while (n) {
        size_t start = addr / sector_size * sector_size;
        size_t off = addr - start;
        size_t k;
        esp_err_t err;
        if (off == 0 && n >= sector_size) {
            k = n / sector_size * sector_size;
            err = wl_erase_range(wl, start, k);
            if (err == ESP_OK) {
                err = wl_write(wl, start, src, k);
            }
        } else {
            k = sector_size - off < n ? sector_size - off : n;
            err = wl_read(wl, start, sector, sector_size);
            if (err == ESP_OK) {
                memcpy(sector + off, src, k);
                err = wl_erase_range(wl, start, sector_size);
            }
            if (err == ESP_OK) {
                err = wl_write(wl, start, sector, sector_size);
            }
        }
        if (err != ESP_OK) {
            return err;
        }
        addr += k;
        src += k;
        n -= k;
    }
    return ESP_OK;
}

int32_t __wrap_tud_msc_write10_cb(uint8_t lun, uint32_t lba, uint32_t offset, uint8_t *buffer,
                                  uint32_t bufsize)
{
    if (!medium_ok(lun)) {
        return -1;
    }
    atomic_store(&write_ms, now_ms());
    size_t addr = (size_t)lba * sector_size + offset;
    int32_t r = -1;
    if (in_range(lun, lba, addr, bufsize)) {
        esp_err_t err = write_bytes(addr, buffer, bufsize);
        if (err == ESP_OK) {
            r = (int32_t)bufsize;
        } else {
            ESP_LOGE(TAG, "write at %u: %s", (unsigned)addr, esp_err_to_name(err));
            tud_msc_set_sense(lun, SCSI_SENSE_MEDIUM_ERROR, 0x03, 0);   // write fault
        }
    }
    atomic_store(&write_ms, now_ms());
    xSemaphoreGive(mux);
    return r;
}

// --- storage.c's side ---

bool usb_drive_host(void)
{
    return atomic_load(&configured);
}

bool usb_drive_suspended(void)
{
    return atomic_load(&suspended);
}

bool usb_drive_host_has(void)
{
    return atomic_load(&host_has_flag);
}

void usb_drive_give(wl_handle_t handle)
{
    xSemaphoreTake(mux, portMAX_DELAY);
    wl = handle;
    sector_size = wl_sector_size(handle);
    total_size = wl_size(handle);
    if (!sector || sector_size == 0 || sector_size > CONFIG_WL_SECTOR_SIZE) {
        // Can't happen with CONFIG_WL_SECTOR_SIZE; serve nothing rather than overrun.
        total_size = 0;
        sector_size = CONFIG_WL_SECTOR_SIZE;
    }
    host_has = true;
    attention = true;
    atomic_store(&host_has_flag, true);
    xSemaphoreGive(mux);
}

void usb_drive_take(void)
{
    xSemaphoreTake(mux, portMAX_DELAY);
    host_has = false;
    attention = false;
    atomic_store(&host_has_flag, false);
    xSemaphoreGive(mux);
}

uint32_t usb_drive_write_ms(void)
{
    return atomic_load(&write_ms);
}

bool usb_drive_init(void)
{
    mux = xSemaphoreCreateMutex();
    sector = heap_caps_malloc(CONFIG_WL_SECTOR_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!mux || !sector) {
        return false;
    }
    tinyusb_config_t cfg = TINYUSB_DEFAULT_CONFIG(usb_event);
    cfg.task.size = 6144;   // wear levelling calls run on it
    esp_err_t err = tinyusb_driver_install(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "TinyUSB didn't start: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}
