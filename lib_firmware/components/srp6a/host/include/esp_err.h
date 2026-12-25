#pragma once

// Host stand-in for ESP-IDF's esp_err.h: the part the vendored esp_srp uses. The values are
// ESP-IDF's own, so a host test compares the codes the device returns.

#include <stdint.h>

typedef int esp_err_t;

#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
