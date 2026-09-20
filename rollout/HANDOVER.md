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
| Host C++ tests | 23 executables, 285 cases |
| Schema tests | 123 tests |
| Console tests | 193 tests |
| Firmware | `fw_hub` and `fw_gauge` both build for esp32s3 |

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

Decisions D-053 to D-061 were recorded and applied in the last session. The documents and the
code agree.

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
4. `RtReader` walks from the start of the body on every `group_at()` call. This is quadratic
   over the number of groups and allocation free by design.
5. The Gauge matches a wire group to a declared acquisition group by slot membership. The
   specification permits a positional reading instead. See the open decisions below.

## Open decisions that block later work

Each one needs a `D-nnn` entry and a rewrite of the affected current-state document. Both
halves, per `CLAUDE.md`.

| Question | Blocks | Why it matters |
|---|---|---|
| The RT body carries no acquisition group identifier | Step 5 | The Hub and the Gauge can pick different rules. Freshness then attaches to the wrong signals and nothing reports an error. This defeats invariant 2 |
| `TelemetryEvent.signals` has no stated bound | Step 6 | The current value of 32 cites a bitmap width that D-055 replaced with 16. `docs/17-mvp-usb-protocol.md` must say what bounds the message |
| The pinned nanopb generator has no pip route | CI on a fresh machine | PyPI stops at 0.4.9.1. `versions.json` records a git specification that does not install |
| `tools/obduck_schema/model.py` still allows 32 slots | Step 4 | D-055 settles this at 16. The checker will accept a dictionary the wire cannot carry, and invariant 7 makes that unrepairable |
| Display component versions | Step 3 completion | `lvgl/lvgl 9.6.0`, `espressif/esp_lcd_sh8601 2.0.1`, `espressif/esp_lcd_touch_ft5x06 1.1.1` must go in `versions.json` |

Five questions from the original plan remain open on evidence, not on a decision. They are the
STI signal set, the log storage, the ESP-NOW channel, the nanopb RT gates, and the Gauge power
design. `MVP-PLAN.md` records which work package closes each one.

## What to do next

Step 1 needs the `TX_ENABLE` OR gate, which is not on the bench. The procurement table in
`MVP-PLAN.md` lists what each step needs.

Work that needs no new hardware:

1. Close the acquisition group question, because step 5 cannot start without it.
2. Record the display component versions and compile `fw_gauge/main/display/`.
3. Fix `model.py` to make a slot above 16 an error.
4. Push to a remote so CI runs, which closes gate G1.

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
