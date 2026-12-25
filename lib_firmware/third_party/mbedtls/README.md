# Vendored mbedTLS — the host build's copy

Upstream **Mbed TLS 3.6.6**, byte for byte, reduced to the files the four primitives in
[`../../components/crypto`](../../components/crypto) and the vendored SRP6a in
[`../esp_srp`](../esp_srp) actually reach. **This copy is for the
host build only.** The device gets mbedTLS from ESP-IDF, and D-057 is explicit that the
device copy is not a second dependency to track.

Nothing in `include/` or `library/` was edited. Only `README.md` and `MANIFEST.sha256` are
OBDuck's.

## Why the sources are in the repository

[D-057](../../../docs/00-decisions.md) selects mbedTLS on both builds and leaves one thing
open: how the host obtains its copy. The requirement is
[`MVP-PLAN.md`](../../../rollout/MVP-PLAN.md) W0's — **host tests build offline from a clean
checkout.** That is not a convenience. It is what makes `make host-test` a fixed point: no
network at configure time, no package index that can move, nothing to install before the
tests are a valid answer.

| Option | Verdict |
|---|---|
| **Vendored source subset** (this) | ✅ Offline from a clean checkout, pinned by content rather than by a version string, and reviewable — 44 files, ~21k lines |
| Vendored full upstream tree | ❌ Same property, ~8 MB and ~4000 files of tests, sample programs and TLS/X.509 code this repository does not build. Provenance is easier; everything else is worse |
| `brew install mbedtls` / `apt install libmbedtls-dev` | ❌ **Spends the W0 property.** It also stops being the pinned version: whatever the distribution ships is what the tests prove, and macOS and Linux CI would not agree |
| CMake `FetchContent` at a pinned tag | ❌ Needs the network at configure time. A pinned URL is still a fetch, and W0's property is about a clean checkout with no network, not about reproducibility alone |

The honest cost of vendoring: **a security release of mbedTLS is a manual re-vendor here**,
not a package bump, and a reviewer has 13k lines of third-party source in their diff the
first time. Against that, the version this repository tests is the version it tests on every
machine forever, and `versions.json` already says 3.6.6 rather than "whatever is installed".

The pin is deliberately the same upstream base ESP-IDF v5.5.5 carries (Espressif's fork of
3.6.6), so the host and the device run the same algorithms from the same release. Espressif's
fork is *not* what is vendored here — it carries ESP32 hardware ports that mean nothing on a
laptop.

## Why this is not a component

[`../../components/nanopb`](../../components/nanopb) vendors its dependency *as* a component,
and this one deliberately does not. nanopb has to be compiled for the device, because ESP-IDF
does not ship it. mbedTLS does ship with ESP-IDF — and a directory named `mbedtls` under
`lib_firmware/components/` would be discovered by ESP-IDF as a component and collide with the
one ESP-IDF already provides. So it lives outside the component tree, and only the host build
ever compiles it.

## What is here

| | |
|---|---|
| `library/*.c` | The 11 modules: `sha256`, `md`, `hkdf`, `chacha20`, `poly1305`, `chachapoly`, `platform_util`, `constant_time`, and for SRP6a `bignum`, `bignum_core`, `sha512` |
| `library/*.h` | The 9 private headers those 11 include |
| `include/mbedtls/*.h` | The 23 public headers reached from them |
| `LICENSE` | Upstream's, unchanged. Apache-2.0 OR GPL-2.0-or-later, at the user's choice |

The file list is not a guess: it is the `cc -MM` closure of those 11 sources and of the two
vendored `esp_srp` sources under
[`../../components/crypto/src/obduck_mbedtls_config.h`](../../components/crypto/src/obduck_mbedtls_config.h),
which replaces upstream's default configuration and enables eight modules and nothing else. No
TLS, no X.509, no PSA, no RNG, no AES.

D-096 added the last eight files (`bignum.h`, `bignum.c`, `bignum_core.c`, `bignum_core.h`,
`bignum_core_invasive.h`, `bignum_internal.h`, `bn_mul.h`, `sha512.c`) for ESP-IDF's SRP6a,
taken from the same release tarball. Espressif's fork changes `bignum.h` and `bignum.c` to add
its hardware-MPI hooks (`MBEDTLS_BIGNUM_ALT`, `MBEDTLS_MPI_EXP_MOD_ALT`), so those two are
upstream's and differ from the copies in ESP-IDF; `sha512.c` is identical in both.
`esp_srp_mpi.h` also includes `mbedtls/entropy.h` and `mbedtls/ctr_drbg.h` and uses nothing from
either. Without `MBEDTLS_AES_C` those two would pull in 23 PSA headers, so the host build
satisfies them with two empty headers in
[`../../components/srp6a/host/private`](../../components/srp6a/host/private) instead of
vendoring headers nothing reads.

**A missing file cannot degrade the build quietly.** A `.c` left out is an undefined symbol at
link time and a `.h` left out is a failed `#include`; neither can silently produce a different
implementation.

## Verifying and updating

`MANIFEST.sha256` is ordinary `shasum` output. `tools/ci/host_tests.sh` and the schema test
suite (`tools/tests/test_mbedtls_vendoring.py`) both run
`python3 tools/ci/check_manifest.py lib_firmware/third_party/mbedtls/MANIFEST.sha256`, which
also fails on a file added beside the vendored ones. By hand, with no script:

```
cd lib_firmware/third_party/mbedtls && shasum -a 256 -c MANIFEST.sha256
```

Those hashes are of upstream's files, so the same command run against an extracted upstream
tree gives the same digests. The release this copy was taken from:

```
https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.6/mbedtls-3.6.6.tar.bz2
sha256  8fb65fae8dcae5840f793c0a334860a411f884cc537ea290ce1c52bb64ca007a
```

To move to a new release: bump `mbedtls.version` in
[`../../../versions.json`](../../../versions.json) first — **that is a D-nnn, not a silent
bump**, and it should stay on the base the pinned ESP-IDF carries — then copy the same paths
out of the new tarball, regenerate `MANIFEST.sha256` with
`shasum -a 256 $(awk '{print $2}' MANIFEST.sha256) > MANIFEST.sha256`, and run
`make host-test`. If the new release added a file the closure needs, the build says so.
