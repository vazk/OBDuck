#pragma once

// Empty on purpose. esp_srp_mpi.h includes mbedtls/entropy.h and uses nothing from it. The
// upstream header set, without MBEDTLS_AES_C in the host configuration, drags in 23 PSA
// headers through ctr_drbg.h; the device build uses ESP-IDF's real headers. See
// lib_firmware/third_party/mbedtls/README.md.
