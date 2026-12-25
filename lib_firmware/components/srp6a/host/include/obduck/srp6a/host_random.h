#pragma once

// The host build's random source for the vendored esp_srp, which draws its private exponent b
// (and, in esp_srp_srv_pubkey(), the salt) through esp_fill_random().
//
// By default the host reads the operating system's random device. A test scripts the next
// bytes instead, so a known-answer vector's b reproduces its B exactly. Host only: the device
// uses ESP-IDF's esp_fill_random(), which no OBDuck code replaces.

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// The next `length` bytes esp_fill_random() returns are these, in order; at most 256. Once
// they are used up, the operating system's random device takes over again. A draw that would
// run past the end of the script aborts, so a test cannot silently get unscripted bytes.
void obduck_srp6a_host_random_script(const uint8_t* bytes, size_t length);

// Scripted bytes not yet drawn.
size_t obduck_srp6a_host_random_remaining(void);

#ifdef __cplusplus
}
#endif
