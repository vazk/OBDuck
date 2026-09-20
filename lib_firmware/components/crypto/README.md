# `crypto` — the primitives, behind one thin interface

SHA-256, HMAC-SHA256, HKDF-SHA256 and ChaCha20-Poly1305: exactly what
[`../../../docs/14-wire-format.md`](../../../docs/14-wire-format.md) names and nothing else.
No key storage, no protocol, no policy — those belong to
[`pair_keys`](../pair_keys), [`wire`](../wire) and [`boot_identity`](../boot_identity).

## Why there is an interface at all

**D-057 selects mbedTLS on both the host and the device** — one backend, so host tests
exercise the code that ships. mbedTLS also comes with ESP-IDF, so the firmware gains no new
dependency. libsodium was considered and rejected; the reasoning is in
[`../../../docs/07-libraries.md`](../../../docs/07-libraries.md) § *Crypto*.

The interface remains, and not as a leftover: it is what let that decision be made from
measurement rather than guesswork, and it is what keeps the logic above host-testable, for
the same reason invariant 9 puts an interface under the transport.
[`include/obduck/crypto/crypto.hpp`](include/obduck/crypto/crypto.hpp) is the contract and a
backend `.cpp` satisfies it.

| Backend | File | State |
|---|---|---|
| `mbedtls` | [`src/crypto_mbedtls.cpp`](src/crypto_mbedtls.cpp) | **The default on both builds (D-057).** ESP-IDF's copy on the device, [`../../third_party/mbedtls`](../../third_party/mbedtls) on the host |
| `portable` | [`src/crypto_portable.cpp`](src/crypto_portable.cpp) | Kept selectable as the cross-check. Not what ships |

Selected by the CMake cache variable `OBDUCK_CRYPTO_BACKEND`. An unknown value is a
configure-time error, not a silent fallback. `backend_name()` reports which one is linked, so
a vector run states what it actually proved.

```
cmake -S lib_firmware -B build/host -DOBDUCK_CRYPTO_BACKEND=portable
```

**Keep `portable` alive.** Two independent implementations passing the same published
known-answer vectors is worth more than either alone: it is the only check in this repository
that can catch a vector that agrees with the code because both were derived from the same
mistake. Every case in [`test/crypto_test.cpp`](test/crypto_test.cpp) passes under both.

## What the mbedTLS backend does, and what it costs

Four primitives, four mbedTLS calls — `mbedtls_sha256_*`, `mbedtls_md_hmac`,
`mbedtls_hkdf_*`, `mbedtls_chachapoly_*`. Three things are worth knowing before reading the
file.

**`aead_open()` runs two passes, on purpose.** `mbedtls_chachapoly_auth_decrypt()` writes the
plaintext first and zeroizes the output buffer if the tag then fails, which overwrites
whatever the caller had there. The contract in `crypto.hpp` is stronger — a failed open
writes *nothing* — so the tag is computed first against a discarded 64-byte stack window and
the caller's buffer is only touched once it has verified. The cost is a second ChaCha20 pass
over the ciphertext on receive. The alternative, reimplementing RFC 8439 § 2.8.1 padding on
top of `mbedtls_poly1305` to get the tag without a keystream, would put this component's own
framing between the caller and mbedTLS, which is what the backend exists to avoid.

**HMAC and HKDF allocate; the RT path does not.** `mbedtls_md_setup()` `calloc()`s a small
context, and mbedTLS has no stack-only HMAC in its public API. `sha256()`, `aead_seal()` and
`aead_open()` — the per-frame path — are entirely stack. `hmac_sha256()`, `hkdf_extract()`
and `hkdf_expand()` run at provisioning and join (D-057), not per frame.

**A failure mbedTLS reports and this interface cannot.** `sha256()`, `hmac_sha256()` and
`hkdf_extract()` return `void`. When an mbedTLS call inside them fails — a `calloc()` that
did not return, an error out of an accelerated SHA port — the backend has no way to say so,
and the two ways out are to emit a digest that is wrong but plausible, or to stop. It stops:
`std::abort()`, which is a crashed test on the host and an ESP-IDF panic with a backtrace on
the device. Emitting a zero MAC would substitute a predictable key for a real one, which is
the failure PROJECT.md invariants 1 and 13 exist to forbid. Nothing an argument to this
interface can express reaches that path.

## The device build

The backend needs four mbedTLS modules that **ESP-IDF ships turned off** —
`CONFIG_MBEDTLS_CHACHA20_C`, `_POLY1305_C`, `_CHACHAPOLY_C` and `_HKDF_C` are all
`default n`. [`Kconfig`](Kconfig) selects them, so the requirement travels with the component
instead of being copied into every application's `sdkconfig.defaults` where two copies can
drift. If they are ever off anyway, `src/crypto_mbedtls.cpp` fails on an `#error` that says
which ones and why, rather than on a confusing missing symbol.

`fw_hub` and `fw_gauge` name `crypto` in their `COMPONENTS` list. `main` does not use it yet,
so without that line the device half of this component would never be compiled and "the same
backend on both builds" would be an assertion rather than a fact. Nothing links it, so it
costs a compile and not flash.

## How it is proved

[`test/crypto_test.cpp`](test/crypto_test.cpp) runs **published** vectors — FIPS 180-4's
worked examples, RFC 4231 §4.2/4.3/4.4/4.7/4.8, RFC 5869 appendix A.1/A.2/A.3, and
RFC 8439 §2.8.2 — before any OBDuck vector runs anywhere.

That ordering is the point. OBDuck's own corpus in `schema/testvectors/` was generated with
these algorithms, so checking the primitives only against ourselves could be self-consistently
wrong in both places at once. The RFC values are the external anchor. The test is written
against the interface, so it proves whichever backend is linked.

`a_tag_differing_in_any_single_byte_is_refused_not_just_an_early_one` exists because the
other tamper cases do not catch a prefix-only tag comparison: they flip the tag's *first*
byte, which any comparison refuses. It flips each of the sixteen in turn, and each of
thirty-two bytes at the `constant_time_equal()` level.

## Rules

- **Nothing in the RT path allocates.** `sha256()`, `aead_seal()` and `aead_open()` use fixed
  structs in caller or stack storage. HMAC and HKDF are the documented exception above.
- `aead_open()` writes to the plaintext buffer **only after the tag verifies**. A caller never
  sees unauthenticated bytes, and a failed open leaves the buffer exactly as it was.
- Tag and secret comparison is constant time, over the **whole** length. Never a prefix,
  never an early exit.
- `hkdf_expand()` refuses a zero-length or over-long request rather than emitting a short key.
- `secure_zero()` may not be elided as a dead store.
