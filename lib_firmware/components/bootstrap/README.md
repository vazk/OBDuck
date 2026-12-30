# bootstrap

Device C's side of the V1 provisioning bootstrap (D-096), normative in
`docs/14-wire-format.md` § *V1 provisioning bootstrap — frozen*, with vector class 12,
`schema/testvectors/provisioning_bootstrap_v1.json`.

| File | What |
|---|---|
| `frame.hpp` | The 16-byte header, fragmentation onto 250-byte ESP-NOW frames, one-message reassembly, malformed frames |
| `record.hpp` | `DISCOVERY`, the transcript hash and key schedule, the record nonce, sealed records |
| `device.hpp` | `BootstrapDevice`: one window, the lockstep and its answer cache, attempts and lockout, the `PAKE_START` rate limit, the 120 s and 300 s timers, the confirming MAC, inner messages |
| `requester.hpp` | The Console's refusals, for host tests and test equipment that play it |

The SRP6a math is `srp6a`'s wrapper around ESP-IDF's `esp_srp.c`. The product records a sealed
session carries reach the caller's `InnerHandler`; which ones C serves over the radio, and the
transaction they run, are `docs/17`'s and land with the Gauge's provisioning path. No firmware
application uses this component yet.

`test/bootstrap_vector_test.cpp` runs every section of the vector file beyond the SRP known
answers: the constants, the key schedule, every frame and sealed record byte for byte,
fragmentation, reassembly and malformed frames, the twelve device scenarios frame by frame with
each b scripted into the random source, and the seven requester cases.

The host builds it only with the `mbedtls` crypto backend, which `srp6a` needs.
