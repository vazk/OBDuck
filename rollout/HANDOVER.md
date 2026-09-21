# Handover

This file tells a new session where the work stands. It is a status record, not a design
document. It decides nothing. A decision belongs in [`../docs/00-decisions.md`](../docs/00-decisions.md)
as a `D-nnn` entry, and a scope change belongs in [`MVP-PLAN.md`](MVP-PLAN.md).

Date of this record: 2026-09-20.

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
. /Users/vazkus/esp/esp-idf/export.sh && nvm use 22.23.2 && make ci
```

Expected result, all passing:

| Gate | Result |
|---|---|
| Host C++ tests | 27 executables, 360 cases, after the vendored mbedTLS manifest check |
| Schema tests | 149 tests |
| Console tests | 20 files, 291 tests |
| Firmware | `fw_hub`, `fw_gauge` and `tools/ci/idf_compile_check` build for esp32s3 |

These numbers are the integrated state on `main`. The firmware build may need to run outside a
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
exact capability boundary and remaining hardware limitations. The LVGL/panel/touch sources remain
excluded until Phase 5 pins their dependencies and verifies each board revision.

`make help` lists every command. CI runs the same commands, so a private invocation will
drift from CI.

## Four environment traps that cost time

Read [`../.claude/skills/obduck-dev-env/SKILL.md`](../.claude/skills/obduck-dev-env/SKILL.md)
before you debug a build failure. These four caused real failures in the last session:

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

## What is done

| Work | State |
|---|---|
| W0 foundations | Complete. Repo layout, pinned versions, host test rig, CI, both firmware applications build |
| Step 2 toolchain half | Complete. Generator, dictionary identity, slot append-only check, replay fixture |
| Step 2 vehicle half | Not started. It needs the car and the hardware in the procurement list |
| Gate G1, radio wire format | Implemented and passing on the host. The gate is not closed |
| Gate G2, USB product protocol | Implemented in both endpoints and passing. The gate is not closed |
| Step 3, Gauge bring-up | Logic complete and tested. The display code is written but never compiled |
| Steps 1, 4, 5, 6, 7, 8, 9 | Not started |
| Checkpoint and review record | Commit `6602d72`, tag `mvp-checkpoint-2026-09-20`, is the tree as reviewed; `bed3252` adds the review record |
| CI trustworthiness | Commit `5cb4c94`: the schema job installs PyYAML, the mbedTLS manifest is executed, and a compile check builds every shippable shared component for esp32s3 |
| Decisions D-062 to D-065 | `e932eea` records D-062 to D-064 with their specification rewrites; D-065 records how the nanopb generator is really obtained |
| Package R1, small correctness fixes | Complete. Ten commits from `1aa5680` on, one defect each, every test shown red before its fix, `make ci` green before each. The end-to-end retirement fixture is `test_a_retirement_goes_end_to_end_through_the_supported_workflow` |
| Package R4, the RT decision | Everything that does not need hardware is done. `469e32e` records D-066 and rewrites the current-state documents and the bench; vector classes 3 to 5 are committed and the host codec passes them. The two-board measurements remain |
| Package R5, hardening and cleanup | Complete. Five items, listed below. Both endpoints now encode with a generated codec |
| Package R3, the provisioning slice | The firmware half works on the host, end to end. D-068 names the bundle's contents; `lib_firmware/components/provisioning` validates it, keeps the active configuration in two power-safe slots, and plugs into the dispatcher's commit path. A test provisions a Gauge over real USB records and reads its keys back after a reboot. The Console's bundle builder rebuilds a shared protoc-authored vector byte for byte, and the firmware accepts that vector, so what the Console builds the device accepts. Remaining: the flash-backed slot storage and USB transport in `fw_hub` and `fw_gauge`, and the rest of the command-line tool - key generation, bench secrets, and the serial session |
| Gauge UX | Phases 1 and 2 are complete at `9bd3a22`; Phase 3 now meets its no-hardware exit gate with the editor, preview, local drafts, and import/export. See `GAUGE-UX-progress.md` |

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

- No hardware has ever run any of this code. No ESP32 board was attached at any point.
- Everything under `fw_gauge/main/display/` is written but never compiled. It needs three
  component versions recorded in `versions.json` first. `fw_gauge/README.md` gives the
  four-step recipe.
- The pin map in `main/display/board_pins.hpp` is blank on purpose. Every constant is `-1` and
  the build stops until somebody fills them from the schematic. The published pinout table
  lists a GPIO that does not exist on the ESP32-S3 and assigns two pins twice.
- Gate G1 closes when the vectors pass in CI. There is no git remote, so no workflow has ever
  run. Gate G2 closes after step 5 supplies a real telemetry source.
- Nothing proves the two endpoints agree except the committed `protoc` vectors that both
  sides decode and re-encode. Both reach those bytes through a generated codec now, which
  removes a class of divergence but is not the same as having talked to each other. No
  Console has been connected to a Hub, on any branch.
- The FT3168 touch controller is assumed to share the FT5x06 register map. Nobody has checked
  this against hardware.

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

## Open decisions that block later work

Each one needs a `D-nnn` entry and a rewrite of the affected current-state document. Both
halves, per `CLAUDE.md`.

| Question | Blocks | Why it matters |
|---|---|---|
| `TelemetryEvent.signals` has no stated bound | Step 6 | The current value of 32 cites a bitmap width that D-055 replaced with 16. A `D-nnn` must say whether the bound is one topic or a sum across topics |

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

Step 1 needs the `TX_ENABLE` OR gate, which is not on the bench. The procurement table in
`MVP-PLAN.md` lists what each step needs.

Work that needs no new hardware is scheduled as packages R1 to R5 in
[`MVP-PLAN.md`](MVP-PLAN.md) § *Corrective work packages*. R1 is complete and R4's decision
half is done.

R5 is complete. Start these, in parallel:

1. **R2**, the physical Gauge bring-up, on the two boards on the bench.
2. **R3**, the provisioning slice, now its device-facing half. The firmware core is done and
   host-proved. What is left is what a board needs: slot storage over two flash partitions,
   the USB CDC transport feeding the dispatcher in `fw_hub` and `fw_gauge`, and the
   command-line tool that drives the transaction. Without all three, arriving boards cannot
   be provisioned, and step 5 cannot start. `fw_gauge/main` is the Gauge UX track's file, so
   the Gauge wiring needs agreeing with that track first.
3. **R4**'s remaining half: vector classes 3 to 5 from the frozen layout, then the two-board
   measurements as a `D-nnn`.
4. A git remote and a push, so the hosted workflow runs for the first time. Expect the first
   run to need fixes in the firmware job's action inputs, which were written from
   documentation and never executed.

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
