# Protocol bench — the fixed-layout RT body, ESP-NOW, and secure transport

## Outcome

Measure and validate the selected radio/crypto/control stack on two boards before CAN,
logging, or display code depends on it. The RT encoding is already selected: D-066 fixes
the fixed-layout body in `docs/14-wire-format.md` and keeps nanopb for `ctl`. The output is
measured evidence — timing, memory, protected-packet behaviour, simultaneous RT/CTL load,
and RF — recorded in a decision-log entry, plus the two boards passing the committed vectors.

This is a software milestone, not another product release.

## Entry gate

Do not write the bench's transport path until MVP-PLAN gate G1 closes. In concrete terms:

- the frozen rules in `docs/14-wire-format.md` are implemented;
- common radio wire-format vector classes 1, 2, and 6–8 pass through the host-built firmware
  harness created in MVP step 2;
- `pair_root_kdf_v1.json` passes exactly, not just a locally invented equivalent derivation.

The specification decisions are D-044 through D-046. Passing their executable firmware
corpus is the entry condition; the Markdown decisions alone are not. Console TypeScript is
not a radio endpoint and is not required to implement these packets.

Vector classes 3–5 are authored from the frozen fixed layout before the bench runs (D-066);
they are an entry condition like classes 1, 2 and 6–8. **They are committed and the host
firmware codec passes them**: `radio_rt_body_v1.json`, `radio_rt_float_v1.json` and
`radio_rt_time_v1.json`, driven by `wire_rt_test`. The bench cannot close until both physical
boards pass them too, which is the half that still needs hardware.

## Hardware

Use two **ESP32-S3-MINI Nano S3-N16R8** boards:

| Board | Bench role |
|---|---|
| 1 | Device-A candidate: RT publisher, CTL server, project-group sender |
| 2 | Test peer on future device-B hardware: RT receiver, CTL client/server, echo peer |

The second board becomes the MVP's receive-only Bridge after this step (D-069); during it, it
runs only test-peer firmware. No CAN transceiver, vehicle, display, or device-B product behavior is required.
One board is enough for codec microbenchmarks; two are required to measure the actual radio,
bidirectional traffic, native LMK behavior, packet loss, and pairwise CTL latency.

## Fixed test configuration

- Pin exact ESP-IDF, nanopb (for `ctl`), protobuf generator and TypeScript generator versions.
  The link uses ESP-IDF's own `esp_now` API (D-073).
- Use the conservative ESP-NOW v1 application-payload ceiling of 250 bytes even when both
  boards support v2 frames.
- Application RT and CTL use ChaCha20-Poly1305 with transmitted epoch/counter replay state.
- RT broadcast uses a test project group key.
- CTL derives directional application keys and the native ESP-NOW LMK independently from a
  test pair root using the frozen HKDF and known-answer vector.
- Beacon traffic uses the fixed `plane = 0x03` bodies and the same sender epoch/counter
  sequence as RT and CTL.
- No dynamic allocation is permitted after the test enters steady state.

## Traffic tests

### Codec and protected-packet corpus

Generate 0-, 1-, 8-, and 16-value telemetry bodies, sparse and full presence masks,
multiple acquisition groups and ages, counter/epoch boundaries, and NaN/Inf. Record
separately:

- RT body size;
- complete application packet size, including `NetHeader` and 16-byte AEAD tag;
- encode, encrypt, authenticate/decrypt, and decode latency;
- task stack high-water mark, static message size, heap activity, and firmware-size delta.

The host-built firmware codec and both boards decode the committed corpus. The fixed layout
has exactly one byte sequence for a given body, and the vectors pin it. A diagnostic
TypeScript decoder may be
useful later, but it is not bench acceptance and does not become Console product code by
accident.

### Broadcast streaming

Board 1 transmits RT at 20, 50, and 60 Hz. Board 2 validates project key, replay window,
dictionary/topic binding, sequence gaps, acquisition ages, and stale-data timing. Exercise:

- minimum, normal, and worst-case message sizes;
- streaming enable/disable while the low-rate status path remains alive;
- `ProjectBeacon` discovery of the sender MAC from receive metadata, followed by pairwise
  `GetStatus` proof before the peer binding is committed;
- byte-exact `ProjectBeacon` and `StatusBeacon`, periodic one-second transmission while RT is
  stopped, and the bounded immediate status-beacon rate;
- deliberate packet loss, duplication, corruption, and stale epoch/counter injection;
- a foreign-project broadcast with the same logical source address but a different key,
  which must be received at RF/link level and rejected by application authentication.

ESP-NOW broadcast is the radio delivery primitive here; “multicast” in product discussion
means the same one-to-many application behavior, not IP multicast.

### Bidirectional pairwise CTL

With native LMK encryption enabled and application CTL authentication still active, test in
both directions:

- `GetStatus` with the all-zero bootstrap nonce and an authenticated status response;
- bounded `EchoRequest`/`EchoResponse` payloads at several sizes;
- status in both directions where the test role exposes it;
- `SetStreaming`, `StartLog`, and the other Hub mutations from board 2, all authenticated
  correctly but rejected with `PERMISSION_DENIED` and no state change;
- wrong key, unknown sender, stale project revision, replayed frame, unsupported critical
  message, timeout, retry exhaustion, and explicit failure reporting.

Run pairwise queries and unauthorized-mutation tests while the 60 Hz RT stream is active. CTL
may take longer under load, but it must not block or visibly stall RT.

### Reset and persistence

- Reboot either board repeatedly and prove `epoch` is persisted/incremented before the first
  protected transmission.
- Simulate reset between persistence and send boundaries.
- Exercise counter exhaustion behavior without performing billions of sends.
- Confirm old-epoch frames and replayed pairwise requests are rejected after reboot. Command
  boot-nonce/idempotency behavior is tested through the Console/Hub host harness and direct
  USB path, because the radio test peer has no mutation authority.

## Acceptance gates

- Full 16-value RT body ≤ **180 bytes**; the fixed layout is 93 bytes of body for one group.
- Complete protected ESP-NOW application payload ≤ **250 bytes**.
- Encode and encrypt on the sender, and authenticate/decode on the receiver, each ≤ **1 ms**
  at the selected production clock configuration; report p50, p95, p99, and maximum.
- No heap allocation in our code in steady state, and no fall in free heap over the run, and no
  unbounded queue (D-092). Steady state starts 10 s after the first RT frame is sent (A) or
  received (C). (a) A heap trace of at least 60 s in steady state finds no allocation by OBDuck
  code, nanopb, mbedTLS or the display stack; every traced allocation is inside ESP-IDF's Wi-Fi or
  ESP-NOW driver. (b) Over the one-hour run, free heap at the end is not below free heap at the
  start of steady state, and the minimum-free-heap mark taken one minute into steady state does
  not fall.
- At 60 Hz, p99 RT inter-arrival ≤ **100 ms** and no unexplained gap ≥ **500 ms** during the
  one-hour two-node bench run.
- A normal pairwise CTL query succeeds or fails explicitly within **500 ms** while 60 Hz RT
  is active.
- The host firmware runner and both boards pass the same semantic and boundary vectors.
- Final selected-RT vector classes 3–5 pass; together with G1, all MVP wire-format vector
  classes 1–8 now pass. Command-authority/boot-identity class 9 closes with the Console/Hub
  command implementation in step 7.
- Malformed, oversized, replayed, foreign-project, and unknown-critical inputs fail closed
  without reset, leak, or state corruption.

## Decision record

Commit the report and vectors under `schema/testvectors/` and add a new decision-log entry
with dependency versions, packet-size distribution, timing distribution, memory/code-size
cost, and RF results. There is one RT encoding in the product firmware; the bench confirms
its numbers, it does not reopen the choice.

Two boards close the codec and transport decision. They do **not** replace the later MVP RF
validation with three and eventually eight Gauges in their installed vehicle positions.
