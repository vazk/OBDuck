# MVP execution plan

## What this document is

[`MVP.md`](MVP.md) defines **what MVP is and when it is done** — scope, topology, non-goals,
acceptance. This document defines **how it gets built**: `MVP.md`'s delivery order expanded
into work packages with entry and exit criteria, the gates that must close before certain
steps can start, and the package that closes each open decision.

It does not restate MVP scope and it does not change it. Where this plan and `MVP.md`
disagree about *what* is being built, `MVP.md` wins. For byte-level rules,
[`../docs/14-wire-format.md`](../docs/14-wire-format.md) wins over both.

This is a delivery-stage document. A work package omitted here is deferred from MVP, not
removed from the target architecture in [`../PROJECT.md`](../PROJECT.md).

Device names follow D-043: **A is the Hub**, **B is the Bridge**, **C is the Gauge**.

## Bench state — 2026-09-19

| | Status |
|---|---|
| ESP32-S3-MINI Nano S3-N16R8 | 2 on hand — the Hub prototype and the protocol bench's second board, which becomes the Bridge in step 4b |
| SN65HVD230 | on hand |
| Waveshare ESP32-S3-Touch-AMOLED-1.43 | **2 on hand.** Acceptance asks for three — see [The third Gauge](#the-third-gauge). Blocks nothing before step 9 |
| ESP32-S3 GPIO budget for the Hub | all required pins available — confirmed, so 4-bit SDMMC is not at risk |
| 2014 Subaru WRX STI | available daily — vehicle work is a continuous track, not batched sessions |
| `TX_ENABLE` OR gate, SD breakout, RTC, reference USB-CAN adapter | **not on hand** — see [Procurement](#procurement) |

Daily vehicle access does not remove the need for the host replay fixture in step 2. A
recorded capture replayed on the laptop is what makes the decode pipeline repeatable; the car
is not a test harness.

---

## Ordering

**This plan follows [`MVP.md`](MVP.md) § *Delivery order*.** Its nine steps are the spine and
they keep their numbers.

[`../docs/12-system-overview.md`](../docs/12-system-overview.md) § 7 now summarizes this same
order; this file remains the authoritative detailed execution schedule. Step 5 deliberately
fans out to Gauges before the Console provisioning wizard arrives in step 6. **That ordering
costs nothing in security, because it does not put the fleet on improvised keys.** Per D-060,
step 5 loads real, randomly generated keys through the USB provisioning transaction both
endpoints implement as G2 work, driven by a command-line tool instead of the wizard UI. No
key material enters the source tree, so there is no development-key build flavour to contain —
see [Step 5](#step-5--the-hub-broadcasts-rt-to-the-gauges).

`MVP.md`'s list is a list of product milestones. Two kinds of work it assumes but does not
enumerate are added here without renumbering anything:

- **W0 — Foundations**, before step 1. Repo skeleton, toolchain pin, host test rig.
- **Gates G1 and G2**, each blocking a specific later step. D-044 through D-047 now freeze
  their design answers. G1 remains open until firmware host tests pass the committed radio
  vectors; G2 remains open until the firmware C/C++ and Console TypeScript USB endpoints pass
  the same corpus. A decision written in Markdown is necessary, but is not a completed
  implementation gate.

```mermaid
flowchart TD
    W0["W0 — foundations<br/>skeleton, toolchain, host rig"]
    S1["1 — passive CAN capture<br/>Hub wiring, SLCAN, mode ladder"]
    S2["2 — vehicle profile<br/>schema + replay fixture"]
    G1{{"G1 — verify radio<br/>wire-format gates"}}
    S3["3 — Gauge bring-up<br/>simulated values"]
    S4["4 — protocol bench"]
    S4B["4b — receive-only Bridge<br/>simulated rt to the laptop"]
    S5["5 — Hub broadcasts rt<br/>to the Gauges"]
    G2{{"G2 — verify MVP USB<br/>product protocol"}}
    S6["6 — MVP Console<br/>project, provision, live view"]
    S7["7 — Console commands<br/>Gauge status"]
    S8["8 — commanded logging"]
    S9["9 — in-car RF<br/>and acceptance"]

    W0 --> S1 --> S2 --> G1 --> S4
    W0 --> S3 --> S4 --> S4B --> S5 --> S6 --> S7 --> S8 --> S9
    S2 --> S5
    S2 --> G2
    G2 --> S6
```

Steps 1–2 (vehicle track) and step 3 (display track) are independent and run in parallel.
Step 4b (D-069) follows the bench and puts the radio on the laptop through a receive-only
Bridge before any vehicle data exists. By the owner's choice, step 2's vehicle half runs after
step 4b, and step 5 may start on the Hub's simulated source; step 5's exit still needs step 2.
G1's specification half is already frozen and can be implemented during those tracks. Its
firmware-host verification depends on step 2's schema generator/vector harness and must close
before step 4 starts. G2 also follows step 2, but it can run in parallel with G1 and step 4;
it proves the direct USB contract across firmware and Console TypeScript before step 6. One
half of G2 is needed earlier than the gate itself: step 5 provisions real keys over the USB
provisioning transaction (D-060), so that transaction must work on the firmware side while
step 5 runs. The gate as a whole still closes after step 5, because its live-telemetry corpus
needs step 5's real telemetry source. Start G2 as soon as step 2's harness exists.

### Current blocking-gate status

| Concern | Design answer | Remaining implementation before dependent work |
|---|---|---|
| Pair-root derivation | Frozen in D-044; exact HKDF and known-answer JSON exist | Firmware implementation passes the known-answer vector |
| `epoch` / `boot_nonce` | Frozen independent in D-045; zero-nonce `GetStatus` is the sole exception | Firmware replay tests pass G1; firmware/Console command semantics pass step 7 |
| Project and status beacons | Frozen fixed bodies in D-046 | Body/protected-packet vectors and bench behavior pass |
| MVP USB product protocol | Framing, messages, transactions, safety boundaries, and first vector frozen in D-047/`17-mvp-usb-protocol.md` | `usb.proto` plus bounded firmware/TypeScript implementations; the provisioning transaction works on the firmware side before step 5 loads real keys (D-060); the G2 subset passes before step 6, commands in step 7, and logs in step 8 |
| Schema/code generation | Assigned to step 2 | `gen_schema.py`, firmware host runner, generated TypeScript types, and USB runner foundation exist in CI |

This means **W0 may begin now**. After W0, step 3 can start immediately; step 1 can start when
the TX gate and reference adapter are on hand; step 2 follows the trusted step-1 capture.
Radio transport work in step 4 may not begin until G1 passes, and the MVP Console's
product-USB workflow in step 6 may not begin until G2 passes.

---

## W0 — Foundations

*Before step 1. Partially complete.*

**Done.** The target directories and names now match [`../CLAUDE.md`](../CLAUDE.md) § *Repo
shape*: `fw_hub/ fw_bridge/ fw_gauge/ lib_firmware/ app_console/ schema/ hardware/ tools/`.
Software-target and schema directories have scope READMEs; `hardware/` and `tools/` remain
empty until their first W0/step artifacts. The stale `desktop/` and `firmware/` directories
are gone. D-043 settled the device names that D-042 left ambiguous, and the current-state
documents were rewritten to match.

`fw_tpms_tool/` is deliberately **not** created. Device D is not in the current rollout, and
an empty directory for a deferred device is exactly the "cheap to add" reasoning the scope
rule rejects.

**Remaining**

- Pin exact versions in one place, referenced by CI: ESP-IDF 5.x, nanopb, the protobuf
  generator, `ts-proto`, Python, and the Node ≥ 22.12 / Electron ≥ 41.7.2 Console baseline
  from D-058. The nanopb runtime is vendored into `lib_firmware` and its generator pinned
  with pip, per D-059. [`PROTOCOL-BENCH.md`](PROTOCOL-BENCH.md) requires these pinned before
  the bench runs; pinning them now means the bench inherits them instead of choosing them
  under time pressure. Do not follow `*` or a moving branch.
- Scaffold `fw_hub`, `fw_gauge`, and `lib_firmware` as buildable ESP-IDF/CMake targets with a
  shared component and host-test target. `fw_bridge` remains documentation-only for MVP.
- Scaffold `app_console` as a buildable Electron + TypeScript application with unit tests;
  this is an MVP executable target, not UI work that begins only after the firmware is done.
- Name one primary MVP host OS and verify serial discovery plus protected-secret storage on
  it. Other desktop platforms are best-effort until V1; cross-platform packaging must not
  block the first working Console.
- `link_loopback` and the host test rig in [`../lib_firmware`](../lib_firmware), so protocol
  and transport code builds and runs on the laptop from the first commit. Per `CLAUDE.md`,
  protocol logic that can only be tested on hardware is not acceptable. The host build uses
  the same mbedTLS backend as the device (D-057), so vendor it or record a documented install
  step rather than losing the offline clean-checkout build.
- Define root-level documented commands for firmware configure/build, host tests, Console
  build/test, and schema validation; CI runs the same commands.
- CI skeleton: firmware compile, Console build/unit tests, host unit tests, and a slot
  append-only check stub for step 2.

**Exit** — both MVP firmware applications compile against one trivial shared component, its
host test runs, the Electron application builds and passes one unit test, CI executes those
same paths, and all pinned versions plus the primary MVP host OS are recorded.

---

## Step 1 — Passive CAN capture from the STI over USB

*Vehicle track. Entry: W0, `TX_ENABLE` OR gate in hand.*

System overview calls this "the smallest genuinely useful slice", and it is: the Hub on the
laptop's USB speaking LAWICEL SLCAN on a dedicated CDC interface, needing no radio, no
Bridge, and no Console protocol. It points `can-utils`, python-can and compatible SavvyCAN
setups at the car immediately.

Includes the Hub prototype wiring and the pin-budget artifact that
[`../docs/03-hardware.md`](../docs/03-hardware.md) requires *before* the CAN gate or SD
breakout is wired. The only GPIO table in that document is for the conditional CAN-FD
variant — MCP2518FD, TCAN1043, dual CAN — and none of that is MVP hardware. Pin availability
is confirmed, so this is a recording exercise, not a feasibility one.

Implement CAN modes 0, 1 and 2 from
[`../docs/15-can-modes.md`](../docs/15-can-modes.md). Mode 3 is not MVP and no code for it is
written.

**Artifacts**

- `hardware/mvp-hub/pin-budget.md` — board vendor and revision, full GPIO assignment,
  strapping-pin state, PSRAM mode, SD interface, and what each unused pin is reserved for.
- SLCAN on its own logical CDC interface, never wrapped in COBS and never multiplexed with
  the Console product protocol.
- Mode ladder with mode 0 as the power-on default, and a way to read the current mode.

**Exit**

- **`TX_ENABLE` verified on a scope before the board ever touches the car**: deasserted holds
  TXD recessive (HIGH). `15-can-modes.md` is emphatic that an AND gate here forces a
  permanent dominant level, jams the entire vehicle bus, and takes modules offline — "the
  single most destructive mistake available in this design, and it is one inverted gate
  away." Verify the polarity. Do not assume it.
- No 120 Ω termination fitted; if the dev board has one it is cut, and that is recorded.
- The Hub powers up in listen-only and reports its mode.
- `candump` shows live STI traffic through the Hub.
- The Hub's capture is cross-checked against the reference USB-CAN adapter — same bus, same
  frames. This is what makes step 2's data trustworthy.

**Status (2026-12-22).** The receive half is met on the car: the Hub powers up listen-only,
reports its mode, and live traffic arrives through SLCAN (17 IDs, about 1,080 frames per
second, ignition on, engine off). No termination is fitted. Not met: the `TX_ENABLE` gate and
its scope check, because the gate is not on the bench, and the reference-adapter cross-check,
because no reference adapter is either. No capture has been recorded yet.

---

## Step 2 — Vehicle profile and a host-side CAN replay fixture

*Vehicle track. Entry: step 1. Closes open question 1. Its vehicle half is scheduled after
step 4b (D-069).*

Two halves: the STI `VehicleProfile`, and the schema toolchain that consumes it. The second
half is on the critical path for the Hub, the Gauge, the Console **and** the protocol bench.
G1 needs generated firmware artifacts plus a host firmware vector runner; G2 additionally
needs generated TypeScript types and a Console-side USB vector runner.

Follow [`MVP.md`](MVP.md) § *Vehicle scope*. Start passive-only. The output is a profile — a
DBC plus a diagnostic companion file — not STI constants spread through Hub firmware.

**Artifacts**

- `schema/vehicle/subaru-wrx-sti-2014/` — DBC, diagnostic companion, fingerprints, provenance
  and replay captures kept together, so later vehicles join the same database and are
  exercised by the same host tests.
- A recorded answer to: bus rate, ECU part number, which frames appear passively, which
  signals need OBD/SSM/UDS requests, and where ISO-TP is required.
- Measured diagnostic polling budget. Measure it; do not assume 20–60 Hz per signal.
- `tools/gen_schema.py` — `signals.yaml` → `sigdict_generated.h` (C) → `signals.ts` (Console)
  → `schema/testvectors/`.
- `schema/control.proto` plus nanopb `.options` giving every `bytes` and `string` field a
  fixed `max_size`, so manifest decoding allocates nothing.
- A host firmware vector runner in `lib_firmware` tests for radio/common formats, plus the
  TypeScript test-harness foundation in `app_console` for schemas and the G2 USB corpus.
  Each consumes the committed vectors for formats that its production endpoint implements.
- The host-side replay fixture that plays captures through the decode pipeline.
- CI enforcement of slot append-only: never renumbered, never reused, retired slots
  tombstoned, a unit or meaning change treated as a rename.

**Exit**

- The initial signal set is selected — `MVP.md` suggests RPM, vehicle speed, throttle,
  coolant, intake temperature, manifold pressure/boost, control module voltage from PID `0x42`
  (D-061), and one status bit. If the capture turns up a true battery voltage among the SSM
  parameters, it is appended as a new slot; renaming the `0x42` slot to mean something else
  would cost a permanent tombstone under invariant 7.
- The profile decodes a stored capture to engineering units on the host, through the fixture.
- Adding one signal to `signals.yaml` regenerates C, TypeScript and vectors; CI fails on a
  renumbered slot.
- A deliberately invalid firmware vector fails the firmware runner. A deliberately invalid
  shared USB/schema vector fails both endpoint runners, proving G2 executes both sides rather
  than merely compiling generated types.
- If essential gauge signals are not broadcast passively, an allowlisted diagnostic poller
  opens as an explicit MVP substage — enabled as a local USB operation, behind the physical TX
  gate, and **never** exposed as a generic CAN transmit command.

---

## Gate G1 — Implement and verify the frozen MVP wire-format gates

*Blocks step 4. Specification complete; implementation depends on step 2's schema toolchain.*

[`../docs/14-wire-format.md`](../docs/14-wire-format.md) states that these rules must be
frozen **before transport code is written**. D-044 through D-046 and the rewritten wire-format
document now close the design gap. This gate owns the remaining executable proof before the
protocol bench begins.

**1. Pair-root HKDF — frozen by D-044.** RFC 5869 HKDF-SHA-256, the exact salt and labels,
canonical ID ordering, output sizes, and a known-answer vector are specified in
[`14-wire-format.md`](../docs/14-wire-format.md#mvpv1-private-fleet-pairwise-key-separation--frozen).
The machine-readable vector is
[`pair_root_kdf_v1.json`](../schema/testvectors/pair_root_kdf_v1.json).

**2. `boot_nonce` versus `epoch` — frozen by D-045.** They remain independent. `epoch` is
persisted sender state that prevents AEAD nonce reuse. `boot_nonce` is a fresh random command-
target identity that rejects commands captured before a target reboot. `GetStatus` is the only
zero-nonce bootstrap exception. The precise validation and request-cache order is in
[`14-wire-format.md`](../docs/14-wire-format.md#epoch-and-boot_nonce-are-independent).

**3. MVP beacon frames — frozen by D-046.** `plane = 0x03` has two fixed bodies:

- `ProjectBeacon`, from which a Gauge learns a candidate Hub radio MAC before pairwise
  `GetStatus` proves and commits the binding;
- `StatusBeacon`, which stays alive when telemetry is stopped and exposes the current boot
  nonce and visible Hub state.

Their byte layouts, one-second cadence, state-change rate limit, group authentication, and
non-authoritative security semantics are in
[`14-wire-format.md`](../docs/14-wire-format.md#beacon-plane--fixed-mvp-framing).

**Vector staging without a circular dependency.** Of the twelve classes in
`14-wire-format.md` § *Test vectors are part of the specification*:

| Vectors | Stage | Why |
|---|---|---|
| 1, 2, 6–8 — nonce, AEAD, replay window, pair-root KDF, beacons | **G1, before bench** | Firmware radio rules the bench assumes rather than decides |
| 3–5 — RT encode/decode, endianness/float, time width | **Authored from the frozen layout before step 4** | D-066 selected the fixed layout, so these are hand-authored like classes 1–8 and are a bench entry condition rather than its output. They are committed and the host codec passes them; the two boards are what remain |
| 9 — command authority and boot identity | **Step 7** | The Console and Hub are the MVP command endpoints; verify these semantics when the command feature is implemented rather than making Console TypeScript implement radio framing |
| 10–11 — administrator/runtime-control envelopes and device-management envelope | **V1** | These envelopes exist to be opaque to the Bridge as a courier. MVP's Bridge only receives telemetry and relays nothing (D-069); Console↔Hub and Console↔Gauge are direct USB. MVP needs the keys and an authenticated-at-rest roster, not the nested envelope byte format |
| 12 — provisioning bootstrap | **V1** | Specific to the displayed-code PAKE flow, which is V1 |

That split is a scope judgement, not a licence to skip work: 10–12 remain V1 deliverables and
the keys they protect still exist in MVP.

**Exit**

- **Specification half complete:** `14-wire-format.md` contains the KDF, both beacons, and
  epoch/boot-nonce rules; D-044 through D-046 record the decisions.
- **Gate closes only when** vector classes 1, 2, and 6–8 are committed under
  `schema/testvectors/` and the host-built firmware implementation passes them in `make ci`,
  run from a clean clone of the committed tree on the pinned toolchain, with the nanopb
  generator fetched and the Console's packages installed so that no check is skipped. The
  owner chose this over a hosted CI run. The current KDF vector is the first of that corpus,
  not the whole gate. Step 4 adds classes 3–5 and verifies the complete radio contract on
  both boards before the bench itself closes.

**Status (2026-12-22).** Closed. A clean clone of `main` at `1d3d965` passes `make ci` on
ESP-IDF 5.5.5, including the firmware vector runners for classes 1, 2 and 6–8, and its
generated nanopb and ts-proto code checks as up to date once the generator is fetched and the
Console's packages are installed. The implementation notes give the commands.

---

## Step 3 — Gauge bring-up with simulated values

*Display track. Entry: W0. Parallel with steps 1–2.*

SH8601 panel bring-up, FT3168 touch, LVGL 9 gauge rendering — driven by a local simulated
signal source, so this needs no radio, no protocol decision and no vehicle. That is why
`MVP.md` puts it before the bench.

Check `esp-bsp` for this exact board before writing panel bring-up by hand; per
[`../docs/07-libraries.md`](../docs/07-libraries.md) it may remove the whole job.

Two things from [`../docs/03-hardware.md`](../docs/03-hardware.md) that are cheap now and
expensive later: design gauges as small dirty regions from the start, and implement
pixel-shift burn-in mitigation before the panel has 100 hours on it, not after.

**Exit**

- A gauge renders smoothly from simulated values, with two partial buffers in internal SRAM
  rather than one full framebuffer in PSRAM.
- The layout interpreter resolves signals **by name through the dictionary**, never by
  hardcoded slot index (invariant 8). Proven by rendering a layout that names a signal added
  after the firmware was built.
- **Invariant 1**: an unknown dictionary renders nothing — never a value in wrong units.
- **Invariant 2**: a widget whose acquisition group exceeds its declared `max_age_ms` shows
  no-data, never a frozen last reading. Verified by holding one group stale while other
  groups keep updating — not by stopping the feed, which is the easy case that proves
  nothing.

---

## Step 4 — Protocol bench

*Entry: step 3, G1. Closes open question 2; pre-screens open question 3.*

Execute [`PROTOCOL-BENCH.md`](PROTOCOL-BENCH.md) as written on the two S3-N16R8 boards. Board
2 runs test-peer firmware during the bench. It is the Bridge hardware: step 4b replaces that
firmware with the receive-only Bridge.

One addition the bench document does not currently require: a **channel pre-screen**. Scan
and record candidate ESP-NOW channels on the bench so step 9's in-car run starts from a short
list rather than from scratch. The bench cannot close open question 3 — only the installed car
can — but it can narrow it.

**Exit**

- Every acceptance gate in `PROTOCOL-BENCH.md` met and reported with p50, p95, p99 and max.
- Vector classes 3–5 for the fixed RT layout pass the firmware host runner and both boards;
  with G1, radio wire-format classes 1–8 now pass. Class 9 closes in step 7.
- The bench's measurements recorded as a `D-nnn` with dependency versions, packet-size
  distribution, timing distribution, and memory and code-size cost. The encoding itself is
  D-066 and is not reopened here.

**Status (2026-12-22).** Run on both boards. Met: vector classes 1 to 8 on both boards, the size
gates, both 1 ms timing gates at 240 MHz and -O2 (they failed at the tail at 160 MHz and -Og),
hostile inputs refused, and at 60 Hz a p99 inter-arrival of 33.7 ms with no gap over 125 ms in a
38-minute run. Not met: the one-hour run, the pairwise ctl gate (D-074 to D-079 are recorded and
vector class 13 is committed; the transport is not built), and the zero-allocation gate, which counts the Wi-Fi driver's own per-frame
allocations; nothing grows. D-092 words the gate: the existing bench data meets its part (a),
every traced allocation being `wifi_malloc` and freed, but not yet part (b), which needs the
one-hour run, where the bench ran 38 minutes. The channel pre-screen shortlists
1, 10 and 3; channel 6 was the worst on the bench.

---

## Step 4b — The receive-only Bridge

*Entry: step 4 and R3's exit. Added by D-069; runs before step 2's vehicle half.*

The first product use of the radio. The Hub broadcasts RT from a simulated source, and a Bridge
on the laptop's USB shows it with no cable to the car. The Bridge is the protocol bench's second
board, running product firmware instead of test-peer firmware.

**Artifacts**

- The Hub publishes one topic of simulated values under its provisioned broadcast key, with
  per-acquisition-group ages, starting automatically after safe startup (D-049).
- `fw_bridge`: receive RT, authenticate it with the broadcast key, decode it against the
  provisioned dictionary, track per-group freshness, and serve `SubscribeTelemetry` and
  `TelemetryEvent` on the built-in USB-Serial-JTAG port, with a diagnostics build that gives the
  port to the log instead (D-070).
- A Bridge role in the provisioning bundle and in the command-line tool (D-069).
- A `watch` command in the tool that subscribes and prints live values with their ages. The
  Console's own live view is step 6.
- The decode and freshness logic host-tested over `link_loopback`; only the radio and USB glue is
  device-only.

**Exit**

- With the Bridge on the laptop and no cable from the laptop to the Hub, `watch` shows the
  Hub's values, their dictionary identity and per-group ages.
- A group held stale by the simulated source shows no data while other groups keep updating,
  and a Hub that is switched off shows no data within 500 ms.
- The Bridge's firmware has no radio send path.
- `ExecuteCommand` sent to the Bridge is refused and changes no Hub state.
- `fw_bridge` builds in `make firmware-build`.

**Status (2026-12-22).** Built and run on hardware with a second Nano as the Bridge. Met: `watch`
shows the Hub's values, dictionary identity and per-group ages; a held group shows no data while
others update; no radio send path, enforced by a symbol check in `make firmware-build`; the
build. ExecuteCommand's refusal is proven on the host.

**Status (2026-12-29).** Met. The Hub on its own power, away from the laptop, was tested by the owner and works.

**Status (2026-12-26).** The Hub switched off: met. With `watch` on the Bridge at 20 Hz and the
Hub unplugged twice, every group was STALE by about 500 ms (to the 50 ms sampling) and no stale
value was shown. The Hub was still powered from the laptop's USB, with the Bridge's values coming
over the radio; the Hub on its own power, away from the laptop, is the one item not yet shown.

---

## Step 5 — The Hub broadcasts `rt` to the Gauges

*Entry: step 4b, plus a working firmware-side USB provisioning transaction and a host tool
that drives it. It may start on the Hub's simulated source; its exit needs step 2's real
signals (D-069). One Gauge first, then the full set.*

The first complete radio path: real STI signals, through the selected RT encoding, over
ESP-NOW broadcast, rendered on the Gauges brought up in step 3.

**This step runs before the Console provisioning wizard exists, which is `MVP.md`'s order and
the direction being executed. It does not run on improvised keys.** Per D-060, the bench fleet
is keyed the way the product is:

- Keys are **real and randomly generated** — one 32-byte A/C pair root per Gauge, the project
  broadcast key, and the derived directional CTL keys and native LMKs.
- They are written over the **USB provisioning transaction specified in
  [`17-mvp-usb-protocol.md`](../docs/17-mvp-usb-protocol.md)**, the same transaction the
  Console will use, implemented on the firmware side as G2 work that runs in parallel with
  steps 3–5. A command-line tool drives it; step 6 adds the wizard UI over the same mechanism.
- The Hub and Gauges **read those keys from storage exactly as they will in production**, so
  step 5 exercises the shipping code path instead of one that ships to nobody.

**There is therefore no development-key build flavour.** That is not a weakened mitigation; it
is the absence of the hazard a mitigation would have been managing. No key material enters the
source tree, so there is nothing to grep for, no flavour for CI to refuse, and no exception
anyone has to remember at release time.

What system overview § 7 warns about is not hardcoded keys as such but the silence of the
failure they produce: a board keyed from committed material keeps working perfectly,
indistinguishable from a provisioned one, on secrets anyone can read out of the repository
history, with nothing to indicate it. Keys that were never committed cannot put a board in
that state. An unprovisioned board has no keys, cannot join the project, and fails loudly
instead.

The command-line provisioning tool is **early step-6 work, not scaffolding to be discarded.**
It drives the transaction the wizard will drive, and it remains the headless path for bench
and CI provisioning afterwards.

**Exit**

- The Hub publishes one topic of real decoded signals with correct per-acquisition-group ages.
- Both Gauges render live values and the dictionary content hash they are bound to.
- Every device on the bench runs on keys generated at provisioning and read from storage. No
  key material exists in the source tree or in any build artifact.
- The provisioned bench project starts RT automatically after safe startup. Local bench
  control can stop and restart it, and the low-rate status beacon survives a stop; the Console
  command surface is added in step 7.
- Timestamps are stamped at the Hub at acquisition, not when a consumer sees the frame.

**Status (2026-12-24).** The host half is built; nothing has run on a board. The Gauge reads its
bundle, joins its Hub through the project beacon and a pairwise GetStatus proof, installs it at
`0x01` with its LMK, and renders RT from a receive path it now shares with the Bridge, where a
stale group blanks whole (D-084). An unprovisioned Gauge waits for provisioning; the demo
dictionary is gone. The Hub loads its roster and installs each Gauge at its own address, answers
ctl GetStatus, runs on the radio runner, and allows nine encrypted peers. Bundles carry and check
logical addresses (D-084). Not met: everything on the boards, and real signals (WP5).

---

## Gate G2 — Implement and verify the frozen MVP USB product protocol

*Blocks step 6. Starts after step 2 and closes after step 5 supplies the real telemetry source.
Specification is complete; implementation uses step 2's generator and vector harness and may
otherwise run in parallel with G1 and steps 3–5.*

D-047 and [`17-mvp-usb-protocol.md`](../docs/17-mvp-usb-protocol.md) now freeze the separate
MVP product protocol: record framing, version behavior, bounded messages, provisioning and
log resume, local-only safety surfaces, and the Console's focused scope. SLCAN remains a
different CDC interface and is never wrapped in the product protocol.

**Artifacts**

- `schema/usb.proto` and nanopb bounds for every variable-size field.
- Firmware C/C++ and Console TypeScript implementations of the stable envelope,
  discovery/status, provisioning transaction, and live-telemetry message families.
- The shared vector/failure corpus listed in the specification, beginning with
  [`usb_framing_v1.json`](../schema/testvectors/usb_framing_v1.json), plus host parser fuzzing.

**Exit** — the G2 subset in `17-mvp-usb-protocol.md` passes in firmware C/C++ and Console
TypeScript, parser fuzzing passes, telemetry backpressure does not block acquisition, and
dispatcher tests prove `SetCanMode` and `SetDiagnosticPoller` cannot be reached over radio.
Command vectors close in step 7 and log-transfer vectors close in step 8.

**Status (2026-12-23).** Started. D-081 bounds `TelemetryEvent.signals` by one topic, 16. The Hub
now serves `SubscribeTelemetry` and `TelemetryEvent` from its own RT, latest-wins, so a Console
that stops reading costs dropped events, never an RT frame. Framing, items 1 to 3, is shared and
passes in both endpoints, and backpressure is proven on both sides. An audit on 2026-12-23 listed
what was missing, and its round closed:
- item 7 on `ctl_dispatch`, the radio dispatcher production uses;
- fuzzing of all twenty G2 payloads on both sides, seeded from the corpus up to the full payload;
- a dispatcher fuzz that can fail;
- an enum of 2³¹ or more, read negative by the Console and through a C enum by the firmware.

Then the shared exchange corpus for items 4 to 6, `usb_exchanges_v1.json`, was written from docs/17
alone and is run by both endpoints. **Met on the host.** Left as precision, not coverage: docs/17
does not fix the status of most provisioning refusals, most detail codes, or the per-connection
cache's rules. The corpus accepts any non-OK status there until a decision fixes them.

---

## Step 6 — MVP Console: project management, USB provisioning, and live telemetry

*Entry: step 5, G2.*

Deliver the first complete `app_console` slice, not only a provisioning dialog. It creates and
reopens the project, keeps secrets in the OS-protected store, discovers directly attached Hub
and Gauge product interfaces, displays device/protocol compatibility, provisions the fleet,
and shows bounded decoded live telemetry from the Hub.

The provisioning flow from `MVP.md` § *Electron project and USB provisioning* generates a
reserved Hub ID, broadcast key, channel and telemetry plan; provisions each Gauge over USB
with its own 32-byte pair root; then connects the Hub last, binds the reserved ID to its
factory MAC, and writes the complete roster. Use the transaction and atomic-commit rules in
[`17-mvp-usb-protocol.md`](../docs/17-mvp-usb-protocol.md). Live view uses
`SubscribeTelemetry`/`TelemetryEvent`; it is decoded product data, not raw CAN and not the
ESP-NOW RT packet format.

"Hub last" is the normal wizard flow, not a protocol limitation — Gauges may be prepared
first and show `Waiting for vehicle unit`.

**Exit**

- The Electron application builds and starts through the normal repository workflow, creates
  and reopens an STI project, and identifies a directly connected Hub or Gauge without
  guessing serial-port order.
- Public project files contain only secret references; project keys are stored through the
  selected OS-protected-store adapter and never appear in logs.
- Each Gauge holds a distinct pair root. No root or derived key is reused across edges.
- Gauges learn the Hub's radio MAC from the group-authenticated project beacon and add it as
  an encrypted unicast peer using the derived native LMK.
- Add, replace and remove operations increment `project_revision` and update the Hub plus the
  affected devices.
- The Console displays decoded live Hub telemetry with dictionary identity and visible
  reconnect/backpressure behavior; it does not implement the ESP-NOW RT decoder.
- Portable backup, restore and full rotation are V1 and are not built here.

**Status (2026-12-24).** The project model and the main process are built. Project keys live
behind a named adapter: Electron's OS-protected store, or a 0600 file the headless CLI alone uses,
with a migration from one to the other. The project carries the Console ID and Gauge addresses
(D-084); add, replace and remove bump the revision, and replace and remove rotate the broadcast key (D-086). The
main process serves projects, discovery by `Hello`, provisioning and live telemetry over one
typed IPC contract. The renderer has three tabs: project and provisioning (discovery by
`Hello`, the wizard with Gauges first and the Hub last, "Waiting for vehicle unit"), live telemetry
and the Hub (stale groups as no data, reconnect and backpressure shown, the dictionary's hash), and
Display Studio. It ran offscreen against the real main process. Not met: a run of the wizard
against the boards.

---

## Step 7 — Console-only commands and encrypted Gauge status reconciliation

*Entry: step 6.*

The MVP Console operation set includes state-changing `SetStreaming`, `SelectTelemetryPlan`,
`StartLog`, `StopLog`, and `AddLogMarker`, plus non-mutating `GetStatus` and `GetLogStatus`.
It is available only over the Console's direct product USB connection. Every mutation is
idempotent and carries `sender_id`, `request_id`, `project_revision` and the Hub's current
`boot_nonce`; product-protocol `GetStatus` retrieves that nonce without requiring it first.

The A/C pairwise application-AEAD plus native-LMK unicast path is retained for non-mutating
`GetStatus`, peer proof, and status reconciliation. A Gauge has no runtime/logging control
permission. The radio dispatcher must reject a state-changing request from C even if its
pairwise transport authentication and boot nonce are valid.

With a valid active configuration, the Hub starts RT automatically after safe startup.
Console `SetStreaming` overrides that state for the current boot only; it is not persisted.
This boot policy does not change CAN mode and never starts logging.

Configure and test **at least nine encrypted peers** on the Hub. ESP-IDF allows 17 but
defaults to seven; eight Gauges plus a future Bridge needs nine, and the SDK default is not
sufficient.

**Exit**

- **Invariant 6**: permissions come from the Hub's authenticated policy and the Hub enforces
  them. Capability fields, roles and MAC addresses authorize nothing — tested by sending each
  runtime/logging mutation from an authenticated Gauge and receiving `PERMISSION_DENIED`
  without any state change.
- A Console retry of the same `request_id` returns the recorded result and does not apply
  twice, including after a USB reconnect during the same Hub boot.
- A Console command captured before the Hub reboots is rejected on the stale boot nonce.
- Gauges cannot mutate streaming, logging, telemetry plans, CAN mode, or poller state.
- Firmware C/C++ and Console TypeScript both pass wire-format class 9 and the complete
  `ExecuteCommand` retry/authority corpus from `17-mvp-usb-protocol.md`.
- After `SetStreaming{enabled:false}`, a Hub reboot with the same valid project resumes RT
  without any Console or Gauge command; logging remains stopped and CAN mode is unchanged.
- **No build contains development key material and no development-key build flavour exists**
  (D-060). Every device in the fleet, bench units included, runs on keys generated at
  provisioning and read from storage; a search of the source tree and build outputs for key
  material finds none, because none was ever committed.

**Status (2026-12-23).** The Hub's and the Console's USB halves are built. `ExecuteCommand` goes
through `CommandTarget` only (D-082). It carries GetStatus; SetStreaming for the current boot, with
RT stopping and restarting and a truthful streaming flag; SelectTelemetryPlan; and the log commands,
which answer `WRONG_STATE` until storage exists. A retry returns the recorded result byte for byte,
also after a reconnect, and a stale nonce is refused before the cache. The Console has its command
client: a builder that refuses what a Console may not send, a decoder behind the wire guard, and
boot-nonce tracking. Wire-format class 9,
[`command_authority_v1.json`](../schema/testvectors/command_authority_v1.json), passes in both
endpoints, and D-083 settled the two answers it found unstated. The firmware fuzzes every command
payload, and the Console fuzzes the response decoder. D-060's search exists and finds nothing:
`tools/check_key_material.py`, run by `make firmware-build`, as far as the keys on the laptop that
runs it reach. The Console's command surface is built end to end: `hub_get_status` and
`hub_execute_command` over IPC, the zero-nonce bootstrap, retries with identical bytes across a
timeout or a reconnect, a stale nonce answered by reading GetStatus again, `REQUEST_ID_CONFLICT`
never a success, the log commands shown as needing storage, and a Hub pane in the window, tested
against a scripted Hub. Not met, all on boards:
- the radio half: a Gauge's GetStatus and its refused mutations through `ctl_dispatch`;
- nine encrypted peers on the Hub;
- streaming resuming after a reboot with logging stopped.

---

## Step 7b — Installing a layout on a Gauge over USB

*Entry: step 7 (D-089).*

A layout made in Display Studio is compiled into a display bundle and installed on a directly
attached Gauge over its product USB port. The Gauge stages it, verifies its length and SHA-256,
validates it against the bounded layout model (D-067), activates it atomically, and keeps the
previous bundle to roll back to. Radio delivery is V1 (V1-B5).

**Exit**

- The bundle's wire format is frozen by a decision, with golden vectors that the TypeScript
  encoder and the C++ decoder both pass, and malformed inputs and fuzzing on both sides.
- One Console edit is compiled, transferred, activated, rebooted and rendered on each supported
  board geometry.
- An interrupted, corrupt or refused transfer leaves the previous layout active.
- A display is identified, and its layout is assigned by its stable device ID, never by port.

**Status (2026-12-29).** Built on the host (D-094, D-100, D-105, D-110). The bundle is display
bundle format 2, frozen (`DisplayBundleV2`, with the seven compiled Gauge styles), installed by the
USB object transfer `0x0060`–`0x0065`, with vector class 17 and an object-transfer corpus that the
Gauge firmware and the Console both run. The Gauge decodes and
judges it, keeps two slots and falls back at boot, restarts to activate, and answers
`IdentifyGauge`; with no layout it shows the built-in one with a notice. Display Studio compiles,
identifies, installs with progress, cancels, resumes and reinstalls the previous layout, by stable
ID. MVP supports the round 1.43 panel (D-094). Not met: a run on the board.

---

## Step 8 — Explicit start/stop recording in the Console

*Entry: step 7 (D-095).*

The MVP Hub has no log storage, so the Console records the log. The operator starts and stops a
recording; nothing else does, and a Gauge cannot start, stop or mark one. The Console's main
process writes every `TelemetryEvent` it receives from the Hub over USB, or from a Bridge, as it
arrives, before the window's coalescing. The Hub's own log, on storage it holds, waits until the
Hub has that storage.

**Exit**

- **Invariant 11**: a recording carries the dictionary itself, with its hash, the project and
  revision, the Hub's stable ID and the Console ID, not only a hash.
- Every record carries the Hub's acquisition times, values, validity and group ages, and the
  counts of events dropped on the device and in the Console. Markers and the stop reason are
  records.
- A power cut on the laptop loses at most the last second; a reader ignores a torn last record.
- The Console can list, open and export recordings.
- Raw CAN is confirmed absent from the recording; it stays a development capture path through the
  USB CAN interface.

**Status (2026-12-24).** Built in the Console (D-095): start, stop and mark from a live view,
every event written before the window's coalescing with the dictionary embedded, flushed each
second, listed and exported to CSV. Not met: a run against a Hub.

---

## Step 9 — In-car RF, stale-data, power-cycle and bus-safety tests

*Entry: step 8. Closes open questions 3 and 5.*

Run `MVP.md` § *RF validation* in the installed vehicle, engine running, with the intended
number and placement of Gauges plus nearby phone, hotspot and Bluetooth traffic. Then walk
`MVP.md` § *MVP acceptance* and record the result of every bullet.

**Exit — all measured and recorded**

- At 50 Hz, 99th-percentile telemetry inter-arrival ≤ 100 ms per Gauge.
- No unexplained telemetry gap ≥ 500 ms in a 60-minute run.
- Command success or explicit failure within 500 ms.
- A jammed or disconnected Gauge shows `NO DATA` within 500 ms and never freezes its last
  value.
- Cold-start to first valid gauge value measured and reported.
- The Hub powers up unable to transmit CAN and exposes its current mode.
- Adding a signal or layout requires reprovisioning but **no Gauge firmware rebuild** — this
  is phase 1's real acceptance test and the thing the dictionary indirection was bought for.

If RF targets fail, investigate antenna placement and channel choice first. The wired display
fallback is an extension gate in
[`../docs/08-open-questions.md`](../docs/08-open-questions.md), not a hedge to start building.

---

## The third Gauge

`MVP.md` asks for three in three places — the outcome, delivery step 5, and acceptance — and
[`../PROJECT.md`](../PROJECT.md) says phase 1 is done when "you can drive the car with three
gauges live on the dash." **No document justifies the number**, so it is worth being precise
about what the third unit actually buys, because two are on hand.

What three tests that two does not:

| Property | Proven at | Note |
|---|---|---|
| Broadcast fan-out is genuinely one-to-many | **2** | One ESP-NOW broadcast frame costs the same airtime regardless of how many devices receive it. The `rt` path at three is identical to the `rt` path at two |
| Layout binding by stable device ID | **2** | Two distinct IDs already exercise it |
| `Identify display` action | **2** | |
| Encrypted-peer count above the SDK default of seven | **8** | Neither two nor three approaches it. This is a step-7 configuration test, not a display-count test |
| Realistic in-car RF loading and placement | the intended installed count | This is what step 9 measures |

So the third Gauge is the **target dash configuration**, not a protocol threshold that two
fails. Steps 1 through 8 execute completely on two units. Only step 9's acceptance run needs
the third, and only because acceptance is written that way.

**Recommendation:** order a third now so it is on the bench before step 9, and do not treat it
as a blocker before then. Reducing MVP acceptance to two units is a scope change to `MVP.md`
and `PROJECT.md` — it is available, but the whole point of the acceptance bullet is proving
the dash configuration works in the car, and that is worth keeping.

## Open decisions and who closes them

[`README.md`](README.md) lists five and
[`../docs/08-open-questions.md`](../docs/08-open-questions.md) lists six. Those two files
state the questions; this table owns the schedule. Six entries remain open and close on
evidence a work package produces; the rest are settled in
[`../docs/00-decisions.md`](../docs/00-decisions.md) and are listed here with the decision
that settled them.

| Question | Closed by | Evidence that closes it |
|---|---|---|
| Which STI signals are passive, which need polling | Step 2 | Capture log plus the first `VehicleProfile` decoding it |
| Where the MVP log is stored | Step 1 → confirmed step 8 | Pin budget artifact; survived power-loss write test |
| Which ESP-NOW channel | Step 4 pre-screen → step 9 | Bench short-list; installed-car RF run |
| The RT encoding | **closed** | D-066 — the fixed layout; nanopb stays for `ctl`. Step 4 measures the selected stack and records its numbers |
| How prototype Gauges are powered | Step 9 | Bench supply or USB for MVP; the fused harness is V1 |
| Console scope: focused tool or CAN workbench | **closed** | D-047 — focused tool; SavvyCAN/python-can for RE |
| Pair-root HKDF | **closed design; G1 verifies** | D-044, frozen vector and firmware known-answer test |
| `boot_nonce` versus `epoch` | **closed design; G1 and step 7 verify** | D-045 — G1 verifies sender epoch/replay, including D-054's rule that a higher epoch is accepted and resets the replay window; step 7 verifies target-boot command freshness |
| Project/status beacon framing | **closed design; G1 verifies** | D-046 — fixed beacon plane and bodies |
| MVP USB product protocol | **closed design; G2 verifies** | D-047 and `17-mvp-usb-protocol.md` |
| Protocol `major` and `minor` values | **closed** | D-053 — major `1`, minor `0`, normative in `14-wire-format.md`; a higher minor is accepted, never a reason to refuse |
| RT topic width — 16 or 32 slots | **closed** | D-055 — 16 slots under either candidate, `present` narrowed to 16 bits, so step 4 measures one payload shape |
| Canonical serialization behind the dictionary hash | **closed** | D-056 — `obduck/sigdict-canonical/v1`; the canonical text is itself the stored artifact |
| Crypto backend for SHA-256, HMAC, HKDF and ChaCha20-Poly1305 | **closed; W0 implements** | D-057 — mbedTLS on host and device behind a thin interface; W0 preserves the offline clean-checkout build by vendoring or a documented install step |
| Console Node and Electron baseline | **closed; W0 records** | D-058 — Node ≥ 22.12 and Electron ≥ 41.7.2 in `versions.json`, `app_console/package.json` engines, and CI setup |
| How nanopb is obtained | **closed; W0 implements** | D-059 — runtime vendored into `lib_firmware` at the pinned version, generator pinned with pip; it is not a component-registry package |
| Key material for step 5, before the wizard exists | **closed** | D-060 — real keys over the USB provisioning transaction driven by a command-line tool; no development-key build flavour exists |
| The MVP voltage signal | **closed** | D-061 — control module voltage from PID `0x42`; a true battery voltage found in step 2 is a new appended slot, not a rename |
| Target-to-device naming | **closed** | D-043 — Hub, Bridge, Gauge |
| Tombstone form and the canonical grammar | **closed; R1 implements** | D-062 — a tombstone is four lines, `retired_in` moves to the slot registry, and `14-wire-format.md` states the full grammar with the v1 bounds |
| Acquisition-group identity and omitted members | **closed; R1 and step 5 implement** | D-063 — membership identity, complete emitted groups with NaN for a failed member, receiver clears omitted members. R1 lands the receiver rule; step 5 lands the Hub's publisher |
| Command request IDs and idempotency | **closed; R1 and step 7 implement** | D-064 — random 32-bit request IDs, every command idempotent by domain state, the result cache best-effort. R1 corrects the code and its test; step 7 defines the marker and session identities |
| `TelemetryEvent.signals` bound | Step 6 entry | A `D-nnn` stating whether the bound is one topic, which is 16, or a sum across topics. The current 32 in `schema/usb.options` cites pre-D-055 reasoning |
| Per-device provisioning bundle contents | **closed; R3 implements** | D-068 — identity, keys, the roster, the channel and the canonical dictionary. The vehicle profile, telemetry plan, display layout and permissions are deferred to later bundle formats, not rejected |
| How the nanopb generator is obtained | **closed** | D-065 — the `generator/` directory of a fetched checkout of the pinned tag; there is no pip route and `versions.json` no longer claims one |
| Where display bundle format 2 and the Gauge styles fall in the rollout | **closed** | D-110 — MVP: step 7b installs format 2, and MVP's Gauges draw the compiled styles |
| Secure Boot v2 and flash encryption flow | **not MVP** | See below |

**Secure Boot and flash encryption are V1, and MVP prototypes are explicitly unsecured
development units.** [`V1.md`](V1.md) lists them as V1 work and `08-open-questions.md` asks
for the production manufacturing and recovery flow; `MVP.md`'s non-goals never mention them,
which leaves the omission implicit. Make it explicit, because the eFuse operations are
one-way and a unit burned early is a unit you cannot debug.

## Corrective work packages from the 2026-09-20 review

[`FINAL-REVIEW-2026-09-20.md`](FINAL-REVIEW-2026-09-20.md) reviewed commit `a9daf03`. Its
findings are scheduled here as five packages, R1 to R5, which run alongside the numbered
steps rather than replacing them. R1 and R2 start together. R3 starts once R1 has settled the
dictionary form. R4 is a decision first and bench work second. R5 waits for its named
triggers.

Each package owns the paths it lists. Two packages never edit the same file; where one file is
named twice the package that owns it is stated, and the other waits. Every code change in R1
lands as one commit per defect, with a test shown red before the change and green after, and
`make ci` green before the commit is called done.

### R1 — Small correctness fixes

*Complete on 2026-09-20: commits `46c7975` to the one that adds the end-to-end retirement
test, one defect per commit, each test shown red before its fix and `make ci` green before
the commit. The exit fixture is `test_a_retirement_goes_end_to_end_through_the_supported_workflow`
in `tools/tests/test_generator.py`.*

**Purpose.** Close the verified defects that are cheap to fix and expensive to carry,
especially the three in irreversible paths: slot allocation, the canonical form, and command
identity.

**Entry.** Commit `df833f9`, which records D-062 to D-064.

**Owned paths.** `tools/obduck_schema/`, `tools/tests/`, `tools/testdata/slots/`,
`schema/generated/` and `schema/testvectors/` as regenerated outputs only,
`lib_firmware/components/gauge_ui/`, `lib_firmware/components/wire/`,
`lib_firmware/components/boot_identity/`, `lib_firmware/components/usb_protocol/`,
`app_console/src/protocol/`, and the pip note in `versions.json`.

**Items, in order.** Each names the test that must fail first.

1. **Schema and Gauge bounds agree.** `model.py` refuses a slot index above 15 (D-055), a
   revision above 65535, more than eight groups, and names or units longer than the Gauge's
   buffers; `emit_c.py` emits 16, not 32. Red test: a fixture with slot 16, and one with slot
   20, must be refused by `check_slots.py` and by the model.
2. **The lock accepts a legal retirement and requires currency.** `lock.py` compares only
   `name`, `unit` and `type` when the *current* signal is retired, and `gen_schema.py --check`
   fails when a slot in `signals.yaml` is absent from `slots.lock.json`. Red tests: retire a
   slot from `baseline.yaml` against `baseline.lock.json` without a `source` line; append a
   slot without `--update-lock` and run `--check`.
3. **Tombstones are four lines (D-062).** The generator drops `retired_in`; the model requires
   it as an unsigned integer on a retired signal and refuses it on an active one; the lock
   records and freezes it; the parser requires all four keys on a tombstone and rejects the
   active-only keys there. A tombstone vector generated from `tools/testdata/slots/` joins the
   generated set and is checked by `--check`; the C++ and Python parsers both consume it. Red
   test: feed the generator's own tombstone text to the C++ parser.
4. **A receiver clears omitted members (D-063).** `SignalSnapshot::apply_group()` clears every
   active slot of the identified group absent from `present` before applying. Red test: hold
   one member out while a sibling in the same group keeps updating; the held member renders
   no-data.
5. **The Console opens negotiation only on success.** `UsbClient` sets `negotiated` only when
   the Hello status is `OK` and the advertised range covers its own major and minor. Red test:
   a Hello reply carrying `INTERNAL_ERROR` leaves `hello_completed` false.
6. **Epoch loading is tri-state.** `EpochStore::load_epoch()` distinguishes found, never
   stored, and error, and `begin_boot()` halts on error before any transmission. Red test: a
   store that reports an error must not yield a sequencer that issues a nonce.
7. **Command identity is honest (D-064).** The Console draws request IDs from a secure random
   source, nonzero; the misleading cache test is renamed to what it proves and the header
   comment corrected. Red test: two Console instances started fresh do not produce the same
   first request ID.
8. **`TelemetryPublisher` is safe across tasks.** A sequence-protected double buffer, so
   `publish()` from acquisition and `take()` from the USB writer cannot tear an event. Red
   test: a host thread pair publishing and taking concurrently never observes a torn event.
9. **Varint strictness.** The C++ reader rejects a tenth byte with bits above the 64th; the
   TypeScript reader matches; the TypeScript writer refuses negative or out-of-range integers.
   Red test: shared rejected-input vectors in `usb_messages_v1.json` fail both decoders.
10. **The nanopb pip note is true.** `versions.json` and `tools/requirements.txt` say how the
    generator is actually obtained.

**Exit.** All ten landed; `make ci` green; the end-to-end retirement fixture passes: an active
locked signal is retired through the supported command, the real canonical tombstone is
produced, the Gauge parses it, the updated lock is required, and deletion, reuse,
un-retirement and identity changes are still refused.

### R2 — Physical Gauge bring-up

**Purpose.** Compile and run the display layer, the highest-risk uncompiled code in the
repository, on the two boards already on the bench. This completes step 3.

**Entry.** The board schematic. Nothing in R1 blocks it.

**Owned paths.** `fw_gauge/`, the display component pins in `versions.json`,
`docs/10-display-ui.md` for the corrected pin table, and the notes file.

**Items.** Fill `board_pins.hpp` from the schematic and confirm each pin with a meter; record
`lvgl/lvgl`, `espressif/esp_lcd_sh8601` and `espressif/esp_lcd_touch_ft5x06` in
`versions.json`; add `main/idf_component.yml`; enable the display sources; compile; flash;
run the step-3 demo. Verify panel initialisation, the FT3168 register-map assumption, pixel
shift, and that a group held stale by the simulated source renders no-data on the panel.

**Exit.** Step 3's four exit criteria met on hardware and recorded, with what the FT3168
actually needed written down.

**Status (2026-12-22).** Step 3's exit criteria are met on one board, a Waveshare 1.43 with a
CO5300 panel. Two items stay open, below.

| Item | State |
|---|---|
| Fill `board_pins.hpp` from the schematic | Done from the vendor schematic and demo code, which agree on every pin. Confirming each pin on the unit is the owner's, and `OBDUCK_GAUGE_PINS_VERIFIED` stays undefined until then |
| Record the display pins and add the manifest | Done. Five exact pins in `versions.json`, `fw_gauge/main/idf_component.yml`, checked by `tools/tests/test_versions_pins.py` |
| Enable the display sources and compile | Done. In every firmware build, no warnings |
| Flash and run the step-3 demo | Done. About 40 to 45 fps from simulated values, average frame 7.5 ms, two partial buffers in internal SRAM. The owner signed off the pins on the vendor's sources; the unit is enclosed, so nothing was metered |
| Panel initialisation, the FT3168 assumption, pixel shift, stale group on the panel | Panel: a CO5300, ID read 0xFF, picture unshifted. FT3168: works through the FT5x06 driver; presses and swipes register, with an I2C read error about every 4 s, open. Stale group: NO DATA on the panel while the others update. Pixel shift: logged every 30 s, not yet watched on the panel |

### R3 — The provisioning vertical slice

**Purpose.** Make `CommitProvision` do what `17-mvp-usb-protocol.md` says: validate, persist,
and atomically activate a configuration. Step 5 provisions real keys through this path
(D-060) and cannot start without it.

**Entry.** R1 items 1 to 3 landed, so the dictionary form the bundle carries is settled, and a
`D-nnn` naming the bundle's contents. Met: D-068 names them.

**Owned paths.** The bundle schema under `schema/` and its shared vector
`schema/testvectors/provisioning_bundle_v1.json`, the commit path in
`lib_firmware/components/usb_protocol/src/dispatcher.cpp` once R1 has left it, the
`lib_firmware/components/provisioning/` component, `fw_hub/main/`, and the command-line
provisioning tool. The tool's code lives in `app_console/src/provisioning/`, not `tools/`: it
drives the transaction the wizard will drive, so it reuses the Console's protocol code rather
than becoming a third implementation of it. `fw_gauge/main/` belongs to the Gauge UX track, so
the Gauge's provisioning wiring is agreed with that track before either edits it.

**Items.** Define the serialized per-device bundle; bounded decoding and semantic validation of
target hardware, stable IDs, permissions, keys, references and limits; flash-backed inactive
staging with persistent transaction metadata; an active-configuration store with an atomic
switch and recovery; the real SHA-256 injected; the transaction driven by the host tool
before any wizard exists; power-loss tests at every activation boundary.

**Exit.** Transaction-sequence steps 5 and 6 of `17-mvp-usb-protocol.md` implemented; a Hub and
a Gauge provisioned by the tool reboot into the new configuration; power loss at every
boundary leaves the previous configuration active.

**Status (2026-12-22).** Complete. The tool provisioned a Gauge and a Hub on real boards into one
bench project, and each restarted into its configuration and kept it. The table records how each
piece was built.

| Item | State |
|---|---|
| Define the serialized per-device bundle | Done. D-068 and `schema/provisioning.proto` |
| Bounded decoding and semantic validation | Done. `provisioning/bundle.hpp`, 29 tests, each rule seen failing first, including every case of the shared vector |
| Active-configuration store, atomic switch, recovery | Done. `provisioning/config_store.hpp`, two slots, digest written last |
| Power-loss tests at every activation boundary | Done. A cut at every byte and every erase of a commit leaves exactly the old configuration or exactly the new one |
| The real SHA-256 injected | Done. The end-to-end test uses it |
| Commit path wired to validation and persistence | Done. An injected activator; a build without one refuses every commit |
| Flash-backed inactive staging with persistent transaction metadata | Done. `FlashStagingStore`, proved on the host with a power cut at every byte and erase. Its `esp_partition` glue has not run on a board |
| Flash slot storage and USB transport in `fw_hub` and `fw_gauge` | Done and compiling for both. `provisioning_flash`, `usb_transport` and `product_stack`. The session logic is host-tested; the TinyUSB and flash glue has not run on a board |
| Bundles built by the Console | Done. `app_console/src/provisioning/bundle_builder.ts` rebuilds the shared vector's protoc bytes exactly, and the firmware accepts those bytes, so what the Console builds the device accepts. It refuses first, on the same rules, anything the device would refuse |
| The command-line tool that drives the transaction | Done. `app_console/src/provisioning/provision_cli.ts`. A test drives it over node-serialport against the real firmware stack on a pseudo-terminal, with a cable bump, a power cut and a lost commit reply |

The exit needs hardware for its last clause: a board provisioned by the tool rebooting into its
configuration. Everything before that runs on a laptop today.

### R4 — The RT representation and the bench

**Purpose.** Stop carrying two RT representations without a decision, then measure the one
that ships.

**Status.** The decision is made: D-066 selects the fixed layout and re-scopes the bench.
`PROTOCOL-BENCH.md`, `MVP.md` and the current-state documents say so.

**Owned paths.** `schema/testvectors/` for vector classes 3–5, the `wire` component's tests,
`PROTOCOL-BENCH.md`, and `docs/00-decisions.md` for the measurement entry.

**Done.** Vector classes 3–5 are authored from the frozen layout and committed, and the
`wire` host tests drive them in both directions. They were authored by a separate
implementation working from the field table in `docs/14-wire-format.md`, not dumped from the
C++ codec, which is what makes them evidence that two implementations agree rather than
evidence that one is self-consistent.

**Remaining items.** Run the two-board timing, memory, protected-packet, simultaneous-load
and RF tests. Record the measurements as a `D-nnn`. Both need hardware that is not on the
bench.

**Exit.** Classes 3–5 committed and passing on the host **and both boards**, and a `D-nnn`
carrying the measurements. The host half is met; the boards are not.

### R5 — Later hardening and cleanup

**Purpose.** Items that are real but wait for a named trigger.

**Owned paths.** `app_console/src/secret_store/` and `app_console/src/protocol/` after R1,
`schema/testvectors/`, and the READMEs and notes named below.

**Items and triggers.** Their triggers fired together once step 6 came into view, so the
package was implemented on branch `r5-parallel` and then merged into `main` rather than left
waiting.

| Item and its trigger | State |
|---|---|
| Before step 6 drives the protocol: the negotiated pipelining cap, request timeouts, and cross-reconnect retry above the client | Done, `c4fc7e5` |
| Before real project keys are stored: fsync and writer serialization in the secret store | Done, `097f7d2` |
| Before step 6: SLCAN identification by a harmless query before any Hello probe | Done, `a79005b` |
| At any time: the terminal 254-byte COBS boundary vector | Done, `08fe3ef` |
| Before step 7 expands the message set: one production protobuf path per endpoint, nanopb and `ts-proto`, and removal of the hand-written message codecs | Done. Firmware `2430012`; the Console commit follows it |
| At any time: the stale text in `versions.json`, the component READMEs, `app_console/README.md` and the status line of `PROJECT.md`; archiving the implementation notes by work package behind a short current-state index | Mostly done. `versions.json`, the `usb_protocol` and `wire` READMEs, the G2 note the cutoff made wrong, `docs/07-libraries.md`'s serialization verdicts, and the status banners in `PROJECT.md` and `README.md`. Outstanding: `app_console/README.md`, owned by the Gauge UX track, and archiving the implementation notes |

**What the cutoff left behind, and why it is not smaller.** A generated codec is not a whole
decoder. ts-proto skips a known field carrying the wrong wire type, enforces no `max_size` or
`max_count`, and its writer wraps a negative integer silently. All three are refused by this
protocol and enforced by nanopb on the other endpoint, so `app_console/src/protocol/wire_guard.ts`
walks every payload before it is decoded, against tables that `tools/gen_ts_proto.py` generates
from the same `.proto` and `.options`. Removing that walk causes no type error. It makes the two
endpoints accept different messages, which is the one thing a frozen wire format may not allow.

**Exit.** Met. Neither endpoint carries a hand-written codec, and `make schema-validate` fails
when either generated output is stale.

## Procurement

Each item blocks a named step. Ordering now keeps steps 1 and 2 off the critical path.

| Item | Blocks | Note |
|---|---|---|
| SN74LVC1G32 or equivalent 2-input OR gate | **Step 1** | `TX_ENABLE`. An AND gate here jams the vehicle bus — see `15-can-modes.md` |
| Known-good USB-CAN adapter | **Step 2** | `MVP.md` wants the first capture taken with one, and `03-hardware.md` wants it as the reference the Hub is checked against |
| microSD breakout | **Step 8** | Pins are confirmed available, so 4-bit SDMMC is the working plan; step 1's pin budget records the final choice |
| PCF85063 RTC + coin cell | **Step 8** | *Possibly deferrable in MVP* — the Console can supply `boot_utc` over USB at log start, and `14-wire-format.md` already keeps wall-clock mapping out of the hot path. Decide it explicitly rather than omitting it silently |
| Third Gauge | **Step 9** | See [The third Gauge](#the-third-gauge). Blocks nothing before then |
| Bench supply with µA resolution, logic analyser | Steps 1, 9 | From `03-hardware.md` § *Bench setup you will want regardless* |

A bench ECU is **not** an MVP prerequisite. It is mandatory for phase 2 per D-003, and MVP's
equivalent is step 2's host replay fixture built from real captures.

## What this plan deliberately does not do

Per the scope rule in [`README.md`](README.md) — "useful later", "cheap to add", and "the
abstraction can support it" are not reasons to pull work forward.

- **No Bridge relay.** MVP's Bridge, step 4b, only receives telemetry (D-069). Relaying
  commands, logs, configuration or objects through it, and the envelopes that needs, are V1.
- **No wireless provisioning, PAKE, or `protocomm_security2` spike.** V1.
- **No admin or device-management envelope byte formats.** V1, for the reason given in G1.
- **No OTA, Secure Boot, flash encryption, or signed update path.** V1.
- **No CAN mode 3, `MAINTENANCE_RX`, ECU package staging, or any UDS write service.** The
  safety ladder in `15-can-modes.md` is defined early so the boundary exists; that is not a
  licence to implement dormant programming code.
- **No wired display fallback, CAN FD, TPMS tool, or Wi-Fi/IP path.** Each has a named trigger
  in `08-open-questions.md` and none of those triggers has fired.

None of these are rejections. They are deferrals from this release, and the target
architecture in [`../PROJECT.md`](../PROJECT.md) still contains them.
