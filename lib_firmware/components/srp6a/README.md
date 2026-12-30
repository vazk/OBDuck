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

Beside the vendored code, `src/srp_server.cpp` is OBDuck's server wrapper,
`obduck::srp6a::SrpServer`, which is all device C calls. It computes the salt's verifier itself
and hands it to `esp_srp_set_salt_verifier()`, never calling the two functions with the
15-byte-salt defect; refuses an A that is not 384 bytes in `[1, N - 1]` before `esp_srp.c` sees
it; pads B to 384 bytes; uses one `esp_srp` handle per attempt; and zeroes the session key
before `esp_srp_free()` releases it. It also holds the code rule (`code_from_draw()`,
`draw_code()`) and M2 as a requester computes it. `test/srp_server_test.cpp` runs the same SRP
section through it, with the code-draw cases and the `wifiprov` anchor for its own verifier.

Two properties of the vendored copy the wrapper cannot change: `esp_srp_exchange_proofs()`
compares M1 with `memcmp()`, and `esp_srp_get_session_key()` frees its copy of S without zeroing
it. The bootstrap that uses this is [`../bootstrap`](../bootstrap).
