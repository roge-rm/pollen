#pragma once
#include <stdio.h>
// The arguments are still looked at, so values only logged aren't unused.
static inline void esp_log_stub(const char *tag, ...) { (void)tag; }
#define ESP_LOGI(tag, ...) esp_log_stub((tag), __VA_ARGS__)
#define ESP_LOGW(tag, ...) esp_log_stub((tag), __VA_ARGS__)
#define ESP_LOGE(tag, ...) esp_log_stub((tag), __VA_ARGS__)
