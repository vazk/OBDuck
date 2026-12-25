#pragma once

// Host stand-in for ESP-IDF's esp_log.h, for the vendored esp_srp only.
//
// ESP_LOGD, ESP_LOGV and ESP_LOG_BUFFER_HEX_LEVEL expand to nothing, so their arguments are
// never compiled: esp_srp.c logs the setup code, b, x and S at debug level (D-096). Errors,
// warnings and information go to stderr.

#include <stdio.h>

#define ESP_LOG_NONE 0
#define ESP_LOG_ERROR 1
#define ESP_LOG_WARN 2
#define ESP_LOG_INFO 3
#define ESP_LOG_DEBUG 4
#define ESP_LOG_VERBOSE 5

#define ESP_LOGE(tag, format, ...) fprintf(stderr, "E (%s) " format "\n", tag, ##__VA_ARGS__)
#define ESP_LOGW(tag, format, ...) fprintf(stderr, "W (%s) " format "\n", tag, ##__VA_ARGS__)
#define ESP_LOGI(tag, format, ...) fprintf(stderr, "I (%s) " format "\n", tag, ##__VA_ARGS__)
#define ESP_LOGD(tag, format, ...) do { } while (0)
#define ESP_LOGV(tag, format, ...) do { } while (0)
#define ESP_LOG_BUFFER_HEX_LEVEL(tag, buffer, length, level) do { } while (0)
