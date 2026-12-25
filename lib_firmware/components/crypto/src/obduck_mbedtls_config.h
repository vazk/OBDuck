#pragma once

// mbedTLS build configuration for the HOST build of the `mbedtls` backend.
//
// This file is OBDuck's, not upstream's. It is handed to the vendored mbedTLS sources in
// ../../../third_party/mbedtls via -DMBEDTLS_CONFIG_FILE, which replaces upstream's default
// `mbedtls/mbedtls_config.h` outright - so what is not enabled here does not exist in the
// host build.
//
// The device build never sees this file. There, mbedTLS comes from ESP-IDF and is
// configured by `sdkconfig` (CONFIG_MBEDTLS_*); the crypto component's Kconfig selects the
// four modules below so the two builds enable the same set.
//
// Six modules, because docs/14-wire-format.md names four primitives and nothing else:
//
//   MD + SHA256              sha256(), and the HMAC the md layer provides
//   HKDF                     hkdf_extract() and hkdf_expand(), which are HMAC-SHA256 above
//   CHACHA20 + POLY1305      the two halves CHACHAPOLY composes
//   CHACHAPOLY               aead_seal() and aead_open()
//
// and two more for ESP-IDF's SRP6a, the V1 PAKE (D-096), which the srp6a component compiles
// from lib_firmware/third_party/esp_srp:
//
//   BIGNUM                   the 3072-bit modular arithmetic of SRP6a
//   SHA512                   SRP6a's hash
//
// No TLS, no X.509, no PSA, no RNG, no AES. If a future backend function needs a module,
// enabling it here is a deliberate line in this file and a matching Kconfig `select` - not
// something a default config quietly supplied.

#define MBEDTLS_MD_C
#define MBEDTLS_SHA256_C
#define MBEDTLS_HKDF_C
#define MBEDTLS_CHACHA20_C
#define MBEDTLS_POLY1305_C
#define MBEDTLS_CHACHAPOLY_C
#define MBEDTLS_BIGNUM_C
#define MBEDTLS_SHA512_C
