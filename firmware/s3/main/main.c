// P0 check: blinks the dev board's RGB LED and logs on the CH343 port.
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "led_strip.h"

// WS2812 on most N16R8 dev boards; some use GPIO 38.
#define LED_GPIO 48

static const char *TAG = "pollen";

void app_main(void)
{
    led_strip_handle_t led;
    led_strip_config_t strip = {
        .strip_gpio_num = LED_GPIO,
        .max_leds = 1,
    };
    led_strip_rmt_config_t rmt = {
        .resolution_hz = 10 * 1000 * 1000,
    };
    ESP_ERROR_CHECK(led_strip_new_rmt_device(&strip, &rmt, &led));

    for (int n = 0;; n++) {
        if (n & 1) {
            led_strip_clear(led);
        } else {
            led_strip_set_pixel(led, 0, 0, 16, 4);
            led_strip_refresh(led);
        }
        ESP_LOGI(TAG, "blink %d", n);
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}
