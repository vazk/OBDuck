# srp6a

ESP-IDF's SRP6a (`esp_srp`), the V1 PAKE (D-096), compiled on the device and the host from the
copy vendored in [`../../third_party/esp_srp`](../../third_party/esp_srp).

| | Device | Host |
|---|---|---|
| Sources | the two vendored `.c` files | the same, plus `host/src/host_random.c` |
| mbedTLS | ESP-IDF's, with its hardware MPI | the vendored upstream 3.6.6, `obduck_mbedtls` |
| `esp_log.h` | ESP-IDF's, `LOG_LOCAL_LEVEL` forced to INFO | `host/private/esp_log.h`: debug calls expand to nothing |
| `esp_random.h` | ESP-IDF's | `host/private/esp_random.h`, scriptable for vectors |
| `mbedtls/entropy.h`, `mbedtls/ctr_drbg.h` | ESP-IDF's | empty stand-ins: `esp_srp_mpi.h` includes them and uses neither |

`test/srp6a_test.cpp` runs vector class 12's SRP known answers
(`schema/testvectors/provisioning_bootstrap_v1.json`) through `esp_srp.c`'s own API, with each
case's b scripted into the random source: B, K and M2 byte for byte, the wrong-code proof
refused, ESP-IDF's published `wifiprov` verifier, and A = N refused.

The component holds the vendored code only. OBDuck's server wrapper (its own salt and verifier,
the A range check, wiping) is part of the class-12 bootstrap slice.
