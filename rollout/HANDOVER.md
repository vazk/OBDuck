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
| Host C++ tests | 23 executables, 290 cases, after the vendored mbedTLS manifest check |
| Schema tests | 147 tests |
| Console tests | 208 tests |
| Firmware | `fw_hub`, `fw_gauge` and `tools/ci/idf_compile_check` build for esp32s3 |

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

Decisions D-053 to D-065 are recorded, the current-state documents agree with them, and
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

## Open decisions that block later work

Each one needs a `D-nnn` entry and a rewrite of the affected current-state document. Both
halves, per `CLAUDE.md`.

| Question | Blocks | Why it matters |
|---|---|---|
| `TelemetryEvent.signals` has no stated bound | Step 6 | The current value of 32 cites a bitmap width that D-055 replaced with 16. A `D-nnn` must say whether the bound is one topic or a sum across topics |
| What the per-device provisioning bundle carries | Package R3 | The commit path verifies bytes and activates nothing; a validator cannot be written before the contents are named |
| The RT representation | Package R4, then step 4 | No group-based nanopb candidate exists, so the bench cannot compare like with like until one is built or the fixed layout is selected |

Three entries that stood here on 2026-09-20 are no longer decisions. The acquisition-group
question closed as D-063. The 32-slot bound in `model.py` and the broken pip note in
`versions.json` are fixes, scheduled as R1 items 1 and 10. The display component versions are
R2's first item.

Five questions from the original plan remain open on evidence, not on a decision. They are the
STI signal set, the log storage, the ESP-NOW channel, the nanopb RT gates, and the Gauge power
design. `MVP-PLAN.md` records which work package closes each one.

## What to do next

Step 1 needs the `TX_ENABLE` OR gate, which is not on the bench. The procurement table in
`MVP-PLAN.md` lists what each step needs.

Work that needs no new hardware is scheduled as packages R1 to R5 in
[`MVP-PLAN.md`](MVP-PLAN.md) § *Corrective work packages*. R1 is complete. Start these, in
parallel:

1. **R2**, the physical Gauge bring-up, on the two boards on the bench.
2. **R3**, the provisioning vertical slice. Its entry is met: the dictionary form is
   settled and the registry workflow is proved end to end. It still needs the `D-nnn`
   naming the bundle's contents before its validator is written.
3. **R4**'s first item, the RT decision, at the design level.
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
