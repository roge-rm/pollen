// P1 check: listens to the IrDA 3 Click on both header data pins and logs what
// arrives as hex. Nothing is transmitted, so TX and RX can be wired either way.
// The Click as delivered has a fixed 1.8432 MHz clock, so the UARTs run at 115200.
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_log.h"

#define PIN_A   4   // planned S3 TX, Click RX
#define PIN_B   5   // planned S3 RX, Click TX
#define PIN_RST 6
#define BAUD    115200

static const char *TAG = "p1";

// The MCP2122's RX output idles high, so with pull-downs on, the pin that
// reads high is driven by the Click. Only held briefly: a low on the MCP2122's
// TX input makes it send.
static void probe_idle_levels(void)
{
    const int pins[] = {PIN_A, PIN_B};
    for (int i = 0; i < 2; i++) {
        gpio_reset_pin(pins[i]);
        gpio_set_direction(pins[i], GPIO_MODE_INPUT);
        gpio_set_pull_mode(pins[i], GPIO_PULLDOWN_ONLY);
    }
    vTaskDelay(pdMS_TO_TICKS(5));
    for (int i = 0; i < 2; i++) {
        int level = gpio_get_level(pins[i]);
        ESP_LOGI(TAG, "GPIO %d idles %s with pull-down: %s", pins[i], level ? "high" : "low",
                 level ? "driven by the Click (its RX output)" : "not driven (Click input or unconnected)");
        gpio_set_pull_mode(pins[i], GPIO_PULLUP_ONLY);
    }
}

static void listen(void *arg)
{
    int pin = (int)(intptr_t)arg;
    uart_port_t port = pin == PIN_A ? UART_NUM_2 : UART_NUM_1;
    uart_config_t cfg = {
        .baud_rate = BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_driver_install(port, 4096, 0, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(port, &cfg));
    ESP_ERROR_CHECK(uart_set_pin(port, UART_PIN_NO_CHANGE, pin, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    gpio_set_pull_mode(pin, GPIO_PULLUP_ONLY);

    uint8_t buf[32];
    char line[32 * 3 + 1];
    unsigned total = 0;
    for (;;) {
        int n = uart_read_bytes(port, buf, sizeof(buf), pdMS_TO_TICKS(50));
        if (n <= 0) {
            continue;
        }
        total += n;
        for (int i = 0; i < n; i++) {
            sprintf(line + i * 3, "%02x ", buf[i]);
        }
        ESP_LOGI(TAG, "GPIO %d (+%d, %u total): %s", pin, n, total, line);
    }
}

void app_main(void)
{
    gpio_reset_pin(PIN_RST);
    gpio_set_direction(PIN_RST, GPIO_MODE_OUTPUT);
    gpio_set_level(PIN_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(PIN_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(10));

    probe_idle_levels();

    xTaskCreate(listen, "listen_a", 4096, (void *)(intptr_t)PIN_A, 5, NULL);
    xTaskCreate(listen, "listen_b", 4096, (void *)(intptr_t)PIN_B, 5, NULL);
    ESP_LOGI(TAG, "listening on GPIO %d and %d at %d", PIN_A, PIN_B, BAUD);

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(10000));
        ESP_LOGI(TAG, "still listening");
    }
}
