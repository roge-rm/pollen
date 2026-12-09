// P1 check: drives the MCP2122's 16XCLK from GPIO 7 and logs the SIR frames a
// PDA beams at the Click, with their FCS checked. Nothing is transmitted.
#include <stdio.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/pulse_cnt.h"
#include "driver/uart.h"
#include "esp_log.h"

#define PIN_IR_TX  4   // to the Click's RX (MCP2122 TX input)
#define PIN_IR_RX  5   // from the Click's TX (MCP2122 RX output)
#define PIN_RST    6
#define PIN_CLK    7   // to MCP2122 pin 1 (16XCLK)
#define BAUD       9600
#define IR_UART    UART_NUM_1

static const char *TAG = "p1";

// 16XCLK is 16 times the baud rate, 50% duty from LEDC.
static void start_clock(uint32_t baud)
{
    ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_1_BIT,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = baud * 16,
        .clk_cfg = LEDC_USE_APB_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&timer));
    ledc_channel_config_t ch = {
        .gpio_num = PIN_CLK,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .timer_sel = LEDC_TIMER_0,
        .duty = 1,
    };
    ESP_ERROR_CHECK(ledc_channel_config(&ch));
}

// Counts rising edges on the clock pin for 100 ms to check the clock is running.
static void measure_clock(void)
{
    pcnt_unit_config_t ucfg = {.low_limit = -1, .high_limit = 30000};
    pcnt_unit_handle_t unit;
    ESP_ERROR_CHECK(pcnt_new_unit(&ucfg, &unit));
    pcnt_chan_config_t ccfg = {.edge_gpio_num = PIN_CLK, .level_gpio_num = -1};
    pcnt_channel_handle_t chan;
    ESP_ERROR_CHECK(pcnt_new_channel(unit, &ccfg, &chan));
    pcnt_channel_set_edge_action(chan, PCNT_CHANNEL_EDGE_ACTION_INCREASE, PCNT_CHANNEL_EDGE_ACTION_HOLD);
    ESP_ERROR_CHECK(pcnt_unit_enable(unit));
    ESP_ERROR_CHECK(pcnt_unit_clear_count(unit));
    ESP_ERROR_CHECK(pcnt_unit_start(unit));
    vTaskDelay(pdMS_TO_TICKS(100));
    pcnt_unit_stop(unit);
    int count = 0;
    pcnt_unit_get_count(unit, &count);
    ESP_LOGI(TAG, "16XCLK on GPIO %d: %d Hz (want %d)", PIN_CLK, count * 10, BAUD * 16);
    pcnt_unit_disable(unit);
    pcnt_del_channel(chan);
    pcnt_del_unit(unit);
}

// IrLAP FCS: CRC-16-CCITT, reflected, init 0xffff. A good frame with its FCS
// included leaves 0xf0b8.
static uint16_t fcs16(const uint8_t *p, int n)
{
    uint16_t crc = 0xffff;
    while (n--) {
        crc ^= *p++;
        for (int i = 0; i < 8; i++) {
            crc = (crc & 1) ? (crc >> 1) ^ 0x8408 : crc >> 1;
        }
    }
    return crc;
}

static void log_frame(const uint8_t *f, int n)
{
    char line[3 * 64 + 8];
    int shown = n < 64 ? n : 64;
    for (int i = 0; i < shown; i++) {
        sprintf(line + i * 3, "%02x ", f[i]);
    }
    if (shown < n) {
        sprintf(line + shown * 3, "...");
    }
    bool ok = n >= 4 && fcs16(f, n) == 0xf0b8;
    ESP_LOGI(TAG, "frame %d bytes, FCS %s: %s", n, ok ? "ok" : "BAD", line);
}

// SIR framing: BOF 0xc0 (one or more), data with 0x7d escapes (next byte xor
// 0x20), EOF 0xc1.
static void listen(void *arg)
{
    uint8_t frame[2100];
    int len = -1;   // -1: waiting for BOF
    bool esc = false;
    uint8_t buf[64];
    for (;;) {
        int n = uart_read_bytes(IR_UART, buf, sizeof(buf), pdMS_TO_TICKS(50));
        for (int i = 0; i < n; i++) {
            uint8_t b = buf[i];
            if (b == 0xc0) {
                len = 0;
                esc = false;
            } else if (len < 0) {
                continue;
            } else if (b == 0xc1) {
                log_frame(frame, len);
                len = -1;
            } else if (b == 0x7d) {
                esc = true;
            } else if (len < (int)sizeof(frame)) {
                frame[len++] = esc ? b ^ 0x20 : b;
                esc = false;
            }
        }
    }
}

void app_main(void)
{
    gpio_reset_pin(PIN_RST);
    gpio_set_direction(PIN_RST, GPIO_MODE_OUTPUT);
    gpio_set_level(PIN_RST, 0);

    // 16XCLK is a CMOS input, so the pin should follow our own pull-up and
    // pull-down. If it doesn't, the wire is on a supply pad: don't drive it.
    gpio_reset_pin(PIN_CLK);
    gpio_set_direction(PIN_CLK, GPIO_MODE_INPUT);
    gpio_set_pull_mode(PIN_CLK, GPIO_PULLUP_ONLY);
    vTaskDelay(pdMS_TO_TICKS(5));
    int up = gpio_get_level(PIN_CLK);
    gpio_set_pull_mode(PIN_CLK, GPIO_PULLDOWN_ONLY);
    vTaskDelay(pdMS_TO_TICKS(5));
    int down = gpio_get_level(PIN_CLK);
    gpio_set_pull_mode(PIN_CLK, GPIO_FLOATING);
    ESP_LOGI(TAG, "GPIO %d probe: %d with pull-up, %d with pull-down", PIN_CLK, up, down);
    if (!(up == 1 && down == 0)) {
        ESP_LOGE(TAG, "GPIO %d looks tied to %s, not starting the clock", PIN_CLK, up ? "3V3" : "GND");
        for (;;) {
            vTaskDelay(portMAX_DELAY);
        }
    }

    start_clock(BAUD);
    gpio_input_enable(PIN_CLK);
    measure_clock();

    uart_config_t cfg = {
        .baud_rate = BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_driver_install(IR_UART, 4096, 0, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(IR_UART, &cfg));
    // TX pin left unassigned so nothing is sent; hold the MCP2122's TX input idle high.
    ESP_ERROR_CHECK(uart_set_pin(IR_UART, UART_PIN_NO_CHANGE, PIN_IR_RX, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    gpio_reset_pin(PIN_IR_TX);
    gpio_set_direction(PIN_IR_TX, GPIO_MODE_OUTPUT);
    gpio_set_level(PIN_IR_TX, 1);

    // Out of reset with the clock already running.
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(PIN_RST, 1);

    xTaskCreate(listen, "listen", 6144, NULL, 5, NULL);
    ESP_LOGI(TAG, "listening for SIR frames at %d", BAUD);

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(10000));
        ESP_LOGI(TAG, "still listening");
    }
}
