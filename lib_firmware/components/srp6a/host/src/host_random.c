// The host build's esp_fill_random(): a scripted prefix for known-answer tests, then the
// operating system's random device. See include/obduck/srp6a/host_random.h.

#include "esp_random.h"
#include "obduck/srp6a/host_random.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SCRIPT_CAPACITY 256

static uint8_t script_bytes[SCRIPT_CAPACITY];
static size_t script_length = 0;
static size_t script_position = 0;

void obduck_srp6a_host_random_script(const uint8_t* bytes, size_t length) {
    if (length > SCRIPT_CAPACITY) {
        fprintf(stderr, "host_random: a script of %zu bytes exceeds %d\n", length, SCRIPT_CAPACITY);
        abort();
    }
    memcpy(script_bytes, bytes, length);
    script_length = length;
    script_position = 0;
}

size_t obduck_srp6a_host_random_remaining(void) {
    return script_length - script_position;
}

void esp_fill_random(void* buf, size_t len) {
    if (script_position < script_length) {
        if (len > script_length - script_position) {
            fprintf(stderr, "host_random: a draw of %zu bytes runs past the script\n", len);
            abort();
        }
        memcpy(buf, script_bytes + script_position, len);
        script_position += len;
        return;
    }
    FILE* device = fopen("/dev/urandom", "rb");
    if (device == NULL || fread(buf, 1, len, device) != len) {
        fprintf(stderr, "host_random: the operating system's random device failed\n");
        abort();
    }
    fclose(device);
}

uint32_t esp_random(void) {
    uint32_t value = 0;
    esp_fill_random(&value, sizeof(value));
    return value;
}
