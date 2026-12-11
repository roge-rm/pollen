// SPDX-License-Identifier: GPL-3.0-or-later
#include <string.h>
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "display.h"
#include "gfx.h"

static const char *TAG = "display";

#define PIN_SDA   1
#define PIN_SCL   2
#define I2C_HZ    400000
#define I2C_TO_MS 100
#define PAGES     8

static i2c_master_bus_handle_t bus;
static i2c_master_dev_handle_t dev;
static uint8_t addr;

static esp_err_t cmd(const uint8_t *c, size_t n)
{
    uint8_t buf[8];
    buf[0] = 0x00;                       // control byte: commands follow
    memcpy(buf + 1, c, n);
    return i2c_master_transmit(dev, buf, n + 1, I2C_TO_MS);
}

bool display_init(void)
{
    i2c_master_bus_config_t bc = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = PIN_SDA,
        .scl_io_num = PIN_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    if (i2c_new_master_bus(&bc, &bus) != ESP_OK) {
        ESP_LOGW(TAG, "I2C bus setup failed");
        return false;
    }
    static const uint8_t try[] = { 0x3C, 0x3D };
    for (int i = 0; i < 2 && !addr; i++) {
        if (i2c_master_probe(bus, try[i], I2C_TO_MS) == ESP_OK) {
            addr = try[i];
        }
    }
    if (!addr) {
        i2c_del_master_bus(bus);
        return false;
    }
    i2c_device_config_t dc = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = I2C_HZ,
    };
    if (i2c_master_bus_add_device(bus, &dc, &dev) != ESP_OK) {
        addr = 0;
        return false;
    }
    static const uint8_t init[] = {
        0xAE,             // display off
        0xD5, 0x80,       // clock
        0xA8, 0x3F,       // 64 rows
        0xD3, 0x00,       // no offset
        0x40,             // start line 0
        0x8D, 0x14,       // charge pump on
        0x20, 0x00,       // horizontal addressing
        0xA1, 0xC8,       // not mirrored
        0xDA, 0x12,       // COM pins
        0x81, 0xCF,       // contrast
        0xD9, 0xF1,       // pre-charge
        0xDB, 0x40,       // VCOM level
        0xA4, 0xA6,       // follow RAM, not inverted
        0xAF,             // display on
    };
    for (size_t i = 0; i < sizeof init; ) {
        size_t n = (init[i] == 0xD5 || init[i] == 0xA8 || init[i] == 0xD3 || init[i] == 0x8D ||
                    init[i] == 0x20 || init[i] == 0xDA || init[i] == 0x81 || init[i] == 0xD9 ||
                    init[i] == 0xDB) ? 2 : 1;
        if (init[i] == 0xA1) {
            n = 2;                       // A1 then C8
        }
        if (cmd(init + i, n) != ESP_OK) {
            ESP_LOGW(TAG, "0x%02X didn't acknowledge the setup", addr);
            addr = 0;
            return false;
        }
        i += n;
    }
    display_clear();
    display_flush();
    return true;
}

uint8_t display_address(void)
{
    return addr;
}

void display_clear(void)
{
    gfx_clear();
}

void display_text(int col, int row, const char *s)
{
    if (row < 0 || row >= DISPLAY_ROWS || col < 0 || col >= DISPLAY_COLS) {
        return;
    }
    gfx_text_n(col * 6, row * 8, &gfx_font_small, s, DISPLAY_COLS - col, GFX_ON);
}

void display_invert_row(int row)
{
    if (row < 0 || row >= DISPLAY_ROWS) {
        return;
    }
    gfx_invert(0, row * 8, GFX_W, 8);
}

void display_power(bool on)
{
    uint8_t c = on ? 0xAF : 0xAE;
    if (addr && cmd(&c, 1) != ESP_OK) {
        ESP_LOGW(TAG, "write failed");
    }
}

void display_contrast(uint8_t level)
{
    uint8_t c[2] = { 0x81, level };
    if (addr && cmd(c, 2) != ESP_OK) {
        ESP_LOGW(TAG, "write failed");
    }
}

void display_flush(void)
{
    if (!addr) {
        return;
    }
    static const uint8_t window[] = { 0x21, 0, GFX_W - 1, 0x22, 0, PAGES - 1 };
    static const uint8_t data_ctl = 0x40;       // control byte: data follows
    i2c_master_transmit_multi_buffer_info_t parts[2] = {
        { .write_buffer = &data_ctl, .buffer_size = 1 },
        { .write_buffer = gfx_fb, .buffer_size = sizeof(gfx_fb) },
    };
    if (cmd(window, sizeof window) != ESP_OK ||
        i2c_master_multi_buffer_transmit(dev, parts, 2, I2C_TO_MS) != ESP_OK) {
        ESP_LOGW(TAG, "write failed");
    }
}
