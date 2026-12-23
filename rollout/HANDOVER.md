# Handover

This file tells a new session where the work stands. It is a status record, not a design
document. It decides nothing. A decision belongs in [`../docs/00-decisions.md`](../docs/00-decisions.md)
as a `D-nnn` entry, and a scope change belongs in [`MVP-PLAN.md`](MVP-PLAN.md).

Date of this record: 2026-12-22.

A consolidated review of this checkpoint is recorded in
[`FINAL-REVIEW-2026-09-20.md`](FINAL-REVIEW-2026-09-20.md), against commit `6602d72`, tag
`mvp-checkpoint-2026-09-20`. It is a dated audit record and historical context, not a
specification: the decisions it calls for are recorded in the decision log and the work it
calls for is scheduled in [`MVP-PLAN.md`](MVP-PLAN.md). An implementer does not need to
read it to execute current work.

## Read these four files first

Read them in this order. Each one answers a different question.

1. [`../CLAUDE.md`](../CLAUDE.md) tells you how the documents work. Two kinds of document
   exist and they have opposite rules. If you confuse them, you will damage the repository.
2. [`../PROJECT.md`](../PROJECT.md) gives the vocabulary and the 14 invariants. The words are
   load-bearing. Several invariants are safety rules about a system fitted to a moving car.
3. [`MVP-PLAN.md`](MVP-PLAN.md) gives the execution order and the entry and exit criteria for
   each step.
4. [`MVP-PLAN-implementation-notes.md`](MVP-PLAN-implementation-notes.md) records what was
   actually built, what was skipped, and why. It is long. Read the cross-cutting issues
   section at minimum.

## Prove the state before you trust this file

Run the full check yourself. Do not accept the numbers below without running it.

```bash
. /Users/vazkus/esp/esp-idf-v5.5.5/export.sh && nvm use 22.23.2 && make ci
```

Expected result, all passing:

| Gate | Result |
|---|---|
| Host C++ tests | 41 executables, after the vendored mbedTLS manifest check |
| Schema and tool tests | 232 tests |
| Console tests | 327 tests |
| Firmware | `fw_hub`, `fw_gauge` and `tools/ci/idf_compile_check` build for esp32s3 on ESP-IDF 5.5.5 with no compiler warnings. The first configure fetches esp_tinyusb, tinyusb, LVGL and the panel and touch drivers from the Espressif registry |

These numbers were run on 2026-11-08 against the working tree. Everything since `45251bc` is
still uncommitted: the step 1 Hub work, step 3 and R3's device half. The firmware build may need to run outside a
restricted macOS sandbox because ESP-IDF's Python tooling reads host process information through
`sysctl`.

## Parallel branches are integrated

The two formerly parallel tracks are now merged on `main`. There is still no git remote.

| Commit | Track | Where |
|---|---|---|
| `9bd3a22` | Gauge UX phases 1 and 2: Console display-authoring model, compiler IR, signal catalog and mock service | `GAUGE-UX-plan.md` and `GAUGE-UX-progress.md` hold its plan and its resumable log |
| `b6604ff` | Merge of packages R4 and R5: RT decision, Console protocol hardening and firmware codec cutoff | The six-commit `r5-parallel` track was merged after the Gauge UX checkpoint |

Gauge UX Phase 4 is complete at its pre-hardware boundary. Its editor-session mechanics live under
`app_console/src/display_studio/editor/`, and the sandboxed light/dark editor shell is in
`app_console/src/renderer/`. The Console compiler and C++ interpreter share a committed golden,
the firmware model has bounded semantic validation and explicit safe display states, and the
reported editor/service/runtime defects have regression tests. `GAUGE-UX-progress.md` records the
exact capability boundary and remaining hardware limitations. The LVGL, panel and touch sources now
compile in every firmware build, which is Phase 5's software half. They have not run on a board.

`make help` lists every command. CI runs the same commands, so a private invocation will
drift from CI.

## Six environment traps that cost time

Read [`../.claude/skills/obduck-dev-env/SKILL.md`](../.claude/skills/obduck-dev-env/SKILL.md)
before you debug a build failure. These six caused real failures in recent sessions:

1. ESP-IDF puts `idf.py` on `PATH` for the current shell only. You must source `export.sh` in
   every new shell. The message `idf.py: command not found` almost always means an unsourced
   shell, not a failed install.
2. ESP-IDF carries its own Python 3.14.5 and puts it first on `PATH`. That interpreter has no
   protobuf package. It broke `make schema-validate` until `tools/gen_nanopb.py` was taught to
   search `PATH` for an interpreter that works.
3. The default Node version is still 20. Run `nvm use 22.23.2` in each shell, or set the
   default with `nvm alias default 22.23.2`.
4. The `.gitignore` rule `secrets/` matches a directory of that name at any depth. A source
   directory called `secrets/` becomes invisible to `git status` with no warning. One agent
   lost its source this way.
5. Two ESP-IDF checkouts exist. `~/esp/esp-idf-v5.5.5` is the pinned one. `~/esp/esp-idf` is on
   6.0.1, where `crypto` does not compile because mbedTLS 4 has no `chachapoly.h`. A `build/`
   directory configured under one fails under the other, so delete it. A stale `sdkconfig`
   silently ignores changes to `sdkconfig.defaults`, so delete that too when a default does
   not seem to take effect.
6. Flashing: use `python tools/flash_board.py build/<app>` in a shell where ESP-IDF is
   exported. It needs no buttons for either board (D-070, D-072). esptool's RTS reset after
   writing brings these boards back up in the bootloader, which is why the script resets with
   the watchdog. A bare `python` may be a system interpreter without esptool, and the failure
   is easy to miss.

## What is done

| Work | State |
|---|---|
| W0 foundations | Complete. Repo layout, pinned versions, host test rig, CI, both firmware applications build |
| Step 2 toolchain half | Complete. Generator, dictionary identity, slot append-only check, replay fixture |
| Step 2 vehicle half | Not started. It needs the car and the hardware in the procurement list |
| Gate G1, radio wire format | Closed (2026-12-22). The vectors pass in `make ci` from a clean clone of `main` on ESP-IDF 5.5.5, with no check skipped. The owner chose a clean-clone run over hosted CI |
| Gate G2, USB product protocol | Implemented in both endpoints and passing. The gate is not closed |
| Step 3, Gauge bring-up | Met on hardware (2026-12-22), on one Waveshare 1.43 with a CO5300 panel. The pins are signed off by the owner without a meter, on the vendor's sources. The demo renders at about 40 to 45 fps from simulated values with two partial buffers in internal SRAM; a signal the dictionary lacks shows N/A alone; a held group shows NO DATA while the rest update; touch and swipes work. Open: an I2C read error from the touch controller about every 4 s, and pixel shift seen only in the log. `fw_gauge/README.md` § *Bring-up* is the procedure |
| Step 1, passive CAN capture | Receive half built and host-tested, and run on the board with no bus attached (2026-10-25): USB, SLCAN commands and the transmit refusals work, and a driver crash on `F` was found and fixed. On the car (2026-12-22, ignition on, engine off) it received live traffic: about 1,080 frames per second across 17 IDs at 500 kbit/s, with no errors, drops or malformed lines. No capture was recorded. Listen-only TWAI on GPIO4/GPIO5, LAWICEL SLCAN on a named TinyUSB CDC interface, the mode ladder with modes 1 and 2 refused because no `TX_ENABLE` gate is fitted. See `fw_hub/README.md` for flashing and the car procedure. Open: the gate and its scope check, a recorded capture for step 2, and the reference-adapter cross-check. The default build now carries the Console product protocol on the second USB interface; `fw_hub/README.md` describes the diagnostics build that keeps the log |
| Step 4, the protocol bench | Built (`b405923`) and run on both boards (2026-12-22): role A on the Hub, role B on the Gauge board. Passed: vector classes 1 to 8 on both boards (81 of 81), body 77 B and frame at most 250 B, encode and seal p99 0.37 ms and open and decode p99 0.39 ms at 240 MHz and -O2, hostile inputs refused with no restart, p99 inter-arrival 33.7 ms and no gap over 125 ms in 38 minutes at 60 Hz, heap unchanged over that run. Open: the full one-hour run, the pairwise ctl gate (D-074, D-076; being built), and the zero-allocation gate's wording, because the only allocations are the Wi-Fi driver's, per frame and freed |
| Step 4b, the receive-only Bridge | Built (`1e13a5e`) and run on hardware (2026-12-22): the Hub broadcasts simulated RT, and a second Nano (MAC 44:bd:8d:7a:a0:e0) as Bridge, provisioned by the tool at revision 2, showed the Hub's values, dictionary identity and per-group ages through `watch`, and a held group as stale. Open: the run with the Hub on its own power rather than the Mac, and the Hub switched off |
| Steps 5, 6, 7, 8, 9 | Not started |
| Decisions D-069 to D-073 | D-069 adds the receive-only Bridge as step 4b; D-070 keeps the Gauge's built-in USB port; D-071 drives both 1.43 panel controllers; D-072 lets the Hub reboot into its bootloader over USB; D-073 uses ESP-IDF's `esp_now` API directly. D-074 (ctl transport) and D-076 (fixed ESP-NOW PMK) are approved and being recorded with their implementation; D-075 (Echo) waits for the owner |
| Checkpoint and review record | Commit `6602d72`, tag `mvp-checkpoint-2026-09-20`, is the tree as reviewed; `bed3252` adds the review record |
| CI trustworthiness | Commit `5cb4c94`: the schema job installs PyYAML, the mbedTLS manifest is executed, and a compile check builds every shippable shared component for esp32s3 |
| Decisions D-062 to D-065 | `e932eea` records D-062 to D-064 with their specification rewrites; D-065 records how the nanopb generator is really obtained |
| Package R1, small correctness fixes | Complete. Ten commits from `1aa5680` on, one defect each, every test shown red before its fix, `make ci` green before each. The end-to-end retirement fixture is `test_a_retirement_goes_end_to_end_through_the_supported_workflow` |
| Package R4, the RT decision | Everything that does not need hardware is done. `469e32e` records D-066 and rewrites the current-state documents and the bench; vector classes 3 to 5 are committed and the host codec passes them. The two-board measurements remain |
| Package R5, hardening and cleanup | Complete. Five items, listed below. Both endpoints now encode with a generated codec |
| Package R3, the provisioning slice | Complete (2026-12-22). The tool provisioned the Gauge over its built-in port and the Hub over its product interface, both into one bench project at revision 2, and each kept its configuration across a restart. On the Hub the tool reported a failure after the commit had in fact activated, because the Hub's ports vanish as it restarts; that is fixed and covered by a test, and not re-run on the board. The flash slot store, staging, transport and tool are as built on 2026-11-08 |
| Gauge UX | Phases 1 and 2 are complete at `9bd3a22`; Phase 3 now meets its no-hardware exit gate with the editor, preview, local drafts, and import/export. Phase 5's software half is done with step 3. See `GAUGE-UX-progress.md` |

### What R5 has landed, in order

| Commit | Item |
|---|---|
| `63180fc` | The Console client refuses to exceed the negotiated pipelining cap, expires requests on a timeout, and retries a state-changing request across a reconnect instead of losing it |
| `f11c5e4` | Secret-store writes fsync the temporary file and the directory, and concurrent writers serialize through a chain instead of colliding on one temporary name |
| `7dc9ee8` | An SLCAN interface is identified by its own harmless version query before any Hello probe is sent |
| `049c29e` | The terminal 254-byte COBS boundary is pinned in the framing corpus |
| `a4a1008` | The USB payload codec is nanopb on the firmware side; `pb.hpp` and `pb.cpp` are gone |
| the Console cutoff | ts-proto on the Console side; `proto_wire.ts` is gone, `messages.ts` is adapters over the generated code, and `wire_guard.ts` carries the strictness that code lacks |

Decisions D-053 to D-066 are recorded, the current-state documents agree with them, and
with R1 complete the code agrees too, except for the Hub-side half of D-063, which is step 5
work. There is still no git remote, so no hosted workflow has ever run.

## What no test proves

Read this section before you report anything as working.

- On the Hub, only the step 1 build has run on hardware. Its USB interfaces, SLCAN commands, receive
  path and the 500 kbit/s rate are observed on the car with the ignition on and the engine off.
  Nothing has been observed with the engine running, and nothing has been cross-checked
  against a second adapter. The October image was built with ESP-IDF 6.0.1 as a one-off, because the shared
  `~/esp/esp-idf` checkout moved off the pinned 5.5.5; the notes record what the 6.x build
  needed. On 2026-12-22 the diagnostics build of the 2026-11-08 sources, on 5.5.5, ran on the
  Hub with no bus attached: it boots listen-only with the TX gate disabled, and TWAI starts at
  500 kbit/s with the TX pin not routed. The default build, with the product protocol on its
  second interface, has not run on a board.
- The step 1 Hub cannot transmit, by design, and that is enforced in firmware only. The TWAI
  TX signal is never routed to GPIO4 and the pin is held HIGH, but invariant 5's hardware
  gate is not fitted. Whether CTX is HIGH between reset and `app_main` is unmeasured;
  `fw_hub/README.md` says how to check it before the car.
- The Gauge has run on one 1.43 board with the display on (2026-12-22): a CO5300, by its
  unshifted picture, since its ID read returns 0xFF. Not observed: the SH8601 path, whether
  the bit-banged ID read is right (0xFF is also what an undriven line reads), the cause of the
  touch controller's read error about every 4 s, long-term burn-in, and invariant 1 on the
  panel: an unknown dictionary was seen to block every widget only in the log, before the
  display was on.
- The pin map in `main/display/board_pins.hpp` comes from the vendor schematic and demo code,
  which agree on every pin, and nobody has checked it against a board. `OBDUCK_GAUGE_PINS_VERIFIED`
  is the owner's sign-off and is defined nowhere. Until it is, the firmware boots, logs why,
  and touches no panel or touch GPIO.
- R3's device glue has provisioned both boards once each. Not observed: torn programming below
  byte granularity, a power cut during a real flash write, staging resumed across a real reboot,
  and whether CAN stays quiet during provisioning, which ran with no bus attached. Both devices store a configuration and neither reads it for the
  radio yet; that is step 5.
- No hosted CI workflow has ever run, because there is no git remote. G1 was closed by a
  clean-clone `make ci` instead, which proves nothing depends on uncommitted files but still
  uses this laptop's toolchains. The workflow would skip the generated-code checks as written,
  because its schema job neither fetches the nanopb generator nor installs the Console's
  packages. Gate G2 closes after step 5 supplies a real telemetry source.
- Nothing proves the two endpoints agree except the committed `protoc` vectors that both
  sides decode and re-encode. Both reach those bytes through a generated codec now, which
  removes a class of divergence. On the host, the real command-line tool has now driven the
  real firmware stack over a pseudo-terminal. No Console or tool has been connected to a
  real board, and the Electron Console's own UI has not driven a session.
- The FT3168 works through the FT5x06 driver on the first board: it answers at 0x38
  (`A3=0x64 A6=0x04 A8=0x11`), registers presses at plausible coordinates, and swipes switch
  views. It also fails an I2C read about every 4 s. The FT5x06 driver writes tuning registers
  0x80 to 0x89 at init and the vendor demo does not, which is the first suspect.

## Where to look first in a code review

These are the places where a test can pass while the code is wrong.

1. `lib_firmware/components/crypto/src/crypto_mbedtls.cpp` calls `std::abort()` when an
   mbedTLS call fails, because three interface functions return `void` and have no way to
   report an error. The alternative is to widen those three functions to return `bool`.
2. The same file runs `aead_open()` in two passes, because mbedTLS overwrites the caller's
   buffer when a tag fails. The contract says a failed open writes nothing. The cost is a
   second pass on receive and nobody has measured it.
3. The repository now holds two vendoring conventions. mbedTLS sits in
   `lib_firmware/third_party/` with a `MANIFEST.sha256`. nanopb sits in
   `lib_firmware/components/` with a `VENDOR.json` and a fetch script.
   `usb_protocol` links that runtime privately, so a nanopb header must not appear in any
   header the dispatcher or the tests include.
4. `RtReader` walks from the start of the body on every `group_at()` call. This is quadratic
   over the number of groups and allocation free by design.
5. The Gauge matches a wire group to a declared acquisition group by slot membership, which
   D-063 makes normative, and `snapshot.cpp` clears every member an emitted group omits
   before refreshing the group's age. The Hub-side half of D-063, emitting every member
   with NaN for a failed one, is step 5 work and has no code yet.
6. `boot_identity` caches command results as a best-effort optimisation. A retry of an
   evicted entry executes again, and that is harmless only because D-064 makes every
   command idempotent by domain state. Step 7 must honour that when it adds the command
   payloads: a marker carries an identity, and `StartLog` returns the session's.
7. `TelemetryPublisher` is a lock-free single-producer, single-consumer triple buffer. A
   second producer or consumer needs a different structure, not a second instance.
8. A string's `max_size` in `schema/*.options` is the protocol's character budget plus one,
   because nanopb's char array carries a terminator. Reading one of those numbers as the
   bound understates every string field by a character.
9. Both endpoints encode with a generated codec now: nanopb on the firmware, ts-proto on the
   Console. Neither generated codec is a whole decoder. `app_console/src/protocol/wire_guard.ts`
   adds what ts-proto leaves out, and deleting a call to it causes no type error - it quietly
   makes the Console accept messages the firmware rejects.
10. `fw_gauge/main/gauge_main.cpp` reads the pin sign-off through `const volatile bool`. Made
    an ordinary constant, the optimiser deletes the display path and the build still passes,
    at about half the size, without linking LVGL.
11. The Gauge's flush blocks on a semaphore given from the DMA ISR, so LVGL code in flash never
    runs from an ISR while provisioning writes flash. The LCD SPI interrupt is deliberately
    not IRAM-flagged: masking it while the cache is off is what keeps its flash-resident
    callback safe.

## Open decisions that block later work

Each one needs a `D-nnn` entry and a rewrite of the affected current-state document. Both
halves, per `CLAUDE.md`.

| Question | Blocks | Why it matters |
|---|---|---|
| The bench's zero-allocation gate counts the Wi-Fi driver's own per-frame allocations, which are freed at once and do not grow | Closing step 4 | Reword the gate to "none in our code, and no growth", or accept the driver's |
| A half-stale group: the Bridge shows STALE beside values still inside their own max age | Step 5 | Whether a group's staleness blanks all its members (invariant 2 is per acquisition group) or each signal keeps its own age limit |
| The radio receive queue drops the newest frame of any plane when full | Step 5 | Latest-wins for RT and FIFO for ctl would sit above `link`, in the session |
| `TelemetryEvent.signals` has no stated bound | Step 6 | The current value of 32 cites a bitmap width that D-055 replaced with 16. A `D-nnn` must say whether the bound is one topic or a sum across topics |
| No MVP step installs a layout, though MVP acceptance requires adding one without a firmware rebuild | Step 9 | Gauge UX phases 6 and 7 are the only work that delivers it, and `MVP-PLAN.md` does not schedule them |
| Whether a Gauge's project revision must match the Hub's at join | Step 5 | Adding a Gauge bumps the project revision and existing Gauges keep the older one |
| Built, with no `D-nnn` yet: the pinned panel driver is `espressif/esp_lcd_sh8601` where D-006 names the Waveshare fork; `Hello.hardware_revision` carries the hardware string, capped at 24 characters; a device restarts if the connection drops while a commit reply is held; bench secrets are a 0600 JSON file because `SecretStore` needs Electron; the Hub's second USB interface is a build-time choice between product protocol and log | Nothing | Each changes or extends something the documents state. Record them, or change them |
| V1 flash encryption breaks the staging store's progress bitmap and unaligned writes | V1 | The staging format has to change when flash encryption arrives |

Four entries that stood here on 2026-09-20 are no longer decisions. What the provisioning
bundle carries closed as D-068. The acquisition-group
question closed as D-063. The 32-slot bound in `model.py` and the broken pip note in
`versions.json` are fixes, scheduled as R1 items 1 and 10. The display component versions are
R2's first item.

Five questions from the original plan remain open on evidence, not on a decision. They are the
STI signal set, the log storage, the ESP-NOW channel, the bench's timing and RF gates for the
selected RT stack, and the Gauge power design. `MVP-PLAN.md` records which work package
closes each one. The RT encoding itself closed as D-066.

## What to do next

The order agreed on 2026-12-22 puts the radio on the laptop before any vehicle work (D-069).

1. **Housekeeping is done** (2026-12-22). The work is committed, G1 is closed, and the
   diagnostics build and the compile check build without warnings.
2. **What is left of the first bench session:** metering CTX on the Hub while RESET is held.
   Step 3 and R3 are complete, and both boards flash without buttons.
3. **Finish step 4.** The ctl transport (D-074, D-076) is being built; then the bench's pairwise
   gate and the PMK checks on the boards, a full one-hour run, and the measurements recorded as
   a `D-nnn`, which is R4's remaining half. The zero-allocation gate needs rewording first: the
   Wi-Fi driver allocates per frame and frees, and nothing grows.
4. **Finish step 4b:** the Hub on its own power, then switched off while `watch` runs.
5. **Step 5 on the simulated source**, then step 2's vehicle half, which needs a recorded
   capture from the car, then step 5's exit on real signals.

Step 1's transmit half waits for the `TX_ENABLE` OR gate, and its cross-check for a reference
USB-CAN adapter. Neither is on the bench and neither blocks items 1 to 4. The procurement table
in `MVP-PLAN.md` lists what each step needs.

R1, R4's decision half and R5 are complete. See [`MVP-PLAN.md`](MVP-PLAN.md) § *Corrective
work packages*.

An implementer of one package reads this file, `PROJECT.md`, the relevant current-state
specification, `docs/00-decisions.md` and the package. The review record is not required
reading.

## How the last session worked

This method produced the current state. You can match it or replace it, but know what it was.

- Agents ran in parallel on paths that did not overlap. Each one reported what it skipped and
  why.
- Every test suite was proved able to fail. An agent injected a defect, watched the suite catch
  it, and restored the file. Counts are in the notes file.
- Test vectors are anchored outside this repository where possible. `radio_aead_v1.json`
  carries the published RFC 8439 vector, so the crypto is pinned to a standard and not only to
  its own generator.
- Agents reported problems in the specification instead of picking an interpretation quietly.
  Most of the open decisions above came from that rule.
