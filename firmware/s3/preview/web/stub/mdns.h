#pragma once
#include "esp_err.h"
#define mdns_init() ESP_OK
#define mdns_hostname_set(n) ((void)(n))
#define mdns_instance_name_set(n) ((void)(n))
#define mdns_service_add(a, b, c, d, e, f) ((void)0)
