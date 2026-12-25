# Vendored ESP-IDF SRP6a (`esp_srp`)

ESP-IDF **v5.5.5**'s SRP6a implementation, byte for byte: the V1 PAKE (D-096). Four source
files and ESP-IDF's LICENSE. Nothing here was edited; only this README and `MANIFEST.sha256`
are OBDuck's.

| File | ESP-IDF v5.5.5 path |
|---|---|
| `include/esp_srp.h` | `components/protocomm/include/crypto/srp6a/esp_srp.h` |
| `src/esp_srp.c` | `components/protocomm/src/crypto/srp6a/esp_srp.c` |
| `src/esp_srp_mpi.c` | `components/protocomm/src/crypto/srp6a/esp_srp_mpi.c` |
| `src/esp_srp_mpi.h` | `components/protocomm/src/crypto/srp6a/esp_srp_mpi.h` |
| `LICENSE` | `LICENSE`, Apache-2.0 (each source also carries `SPDX-License-Identifier: Apache-2.0`) |

## Why vendored, and why not protocomm

D-034 asked for ESP-IDF's `protocomm_security2` to be evaluated first. The spike (D-096) found
its SRP6a sound and its session unfit for a lossy relayed link: one implicit AES-GCM counter
shared by both directions, which a single lost response desynchronises for good. So OBDuck
keeps the SRP6a math and replaces the session with its own class-12 frame and record layer
(`docs/14-wire-format.md` § *V1 provisioning bootstrap — frozen*).

Compiling these files directly, rather than through the protocomm component, keeps out what
that component's `CMakeLists.txt` requires (Bluetooth, an HTTP server, the console, UART,
protobuf-c), and gives the host build the same code as the device (D-057) with no network
(rollout W0). [`../../components/srp6a`](../../components/srp6a) compiles them on both builds.

## What the copy is used with

- **Never `esp_srp_gen_salt_verifier()` or `esp_srp_srv_pubkey()` in product code.** Both draw
  a 16-byte salt as an integer and serialize it at minimal length, so about one salt in 256 is
  15 bytes while 16 are announced: a heap over-read and a correct code refused. C computes the
  salt and verifier itself and calls `esp_srp_set_salt_verifier()` (D-096). The host test uses
  `esp_srp_srv_pubkey()` once, with a salt whose first byte is nonzero, to check ESP-IDF's
  published verifier.
- **Debug logging compiled out.** At debug level `esp_srp.c` prints the setup code, b, x and
  S. The srp6a component forces it off on the device and the host, and
  `tools/ci/check_secret_logging.py` refuses an object that still carries it.
- **Its encodings are normative.** M1 hashes B without leading zero bytes and K hashes S
  without them. Vector class 12 pins both, and `srp6a_test` runs those vectors through this
  copy.

## Verifying and updating

`tools/ci/host_tests.sh` and `tools/tests/test_esp_srp_vendoring.py` run:

```
python3 tools/vendor_esp_srp.py --check
```

It checks the copy against `MANIFEST.sha256`, and, when `$IDF_PATH` (or `--idf`) names an
ESP-IDF tree of the pinned version, that every file is byte-identical to the tree's.

To re-vendor, after the ESP-IDF pin in `versions.json` moves (a D-nnn, not a silent bump):

```
python3 tools/vendor_esp_srp.py --idf /path/to/esp-idf
```

The ESP-IDF mbedTLS that the device links carries Espressif's hardware-MPI port; the host links
upstream Mbed TLS 3.6.6 ([`../mbedtls`](../mbedtls)), whose `bignum` and `sha512` were added for
this copy.
