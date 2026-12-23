---
name: obduck-dev-env
description: Set up, verify, or repair the OBDuck development environment — ESP-IDF for the Hub and Gauge firmware, nanopb and protoc for the schema toolchain, the host C/C++ toolchain for the link_loopback tests, Node/Electron for the Console, and Python for gen_schema.py. Use this skill whenever the user is setting up this repo on a new machine, onboarding someone, or hits a build or tooling failure — "idf.py: command not found", "cmake can't find the toolchain", "nanopb missing", "npm install fails", "how do I build this", "why won't the firmware compile", "set up my environment" — and also whenever a task requires building or running firmware, host tests, or the Console and it is not yet confirmed that the toolchain is present. Check the environment before assuming a build failure is a code bug.
---

# OBDuck development environment

This repository builds four different things with four different toolchains: ESP-IDF
firmware for two device targets, host-built C/C++ for the shared protocol and transport
components, an Electron/TypeScript Console, and Python schema generation. A failure in any
one of them looks like a code problem and usually is not.

**Verify before you install, and verify before you debug.** Most reported "build is broken"
problems in this project are a missing or unsourced toolchain, and the ESP-IDF one recurs in
every new shell.

## Start here, always

Run the environment check before anything else:

```bash
bash .claude/skills/obduck-dev-env/scripts/check_env.sh
```

It reports every component as present or missing with its version, separates what host work
needs from what firmware work needs, and exits non-zero when something required is absent.
Read its output before concluding that a build failure is a code defect.

## What each component is for

Knowing which toolchain a task actually needs saves installing ESP-IDF to run a unit test.

| Component | Needed for | Absent means |
|---|---|---|
| clang or gcc, CMake, Ninja | `lib_firmware` host tests, `link_loopback` | No host tests — the largest verifiable surface in the repo |
| Python 3.9+ | `tools/gen_schema.py`, ESP-IDF's own installer | No schema generation, no ESP-IDF install |
| protoc + nanopb | `schema/control.proto`, `schema/usb.proto` | No generated protocol code |
| Node 18+ and npm | `app_console` build and tests | No Console |
| **ESP-IDF 5.x** | `fw_hub`, `fw_gauge` — firmware only | **Host tests and the Console still work.** Only the device targets are blocked |

That last row matters more than it looks. `CLAUDE.md` requires that protocol and transport
code build and run on the host against `link_loopback` with unit tests, precisely so that the
bulk of the work does not depend on a 2 GB SDK or a board on the desk. If ESP-IDF is missing
and the task is protocol work, do the work and say the firmware target is unverified — do
not stall on the install.

## Version pinning

`rollout/PROTOCOL-BENCH.md` requires exact pinned versions of ESP-IDF, nanopb, the protobuf
generator, and the TypeScript generator before the protocol bench runs, and warns against
following `*` or a moving branch.

**`versions.json` at the repository root is the single source of truth.** The Makefile,
`tools/ci/*`, and the CI workflow all read it through `tools/ci/read_pin.py`. Do not duplicate
a version into a script, a workflow, or a document — read it:

```bash
make versions
```

Install the pinned version, not the newest one. Installing "latest" is how the bench stops
being reproducible and how two developers get different measured results from the same code.

Two caveats recorded in that file that will cost time if missed:

- **`verified` means the version was checked against the upstream release index, not that it
  was installed here.** Check `rollout/MVP-PLAN-implementation-notes.md` for what has actually
  been built and run.
- **nanopb's integration method is still open.** The pinned 0.4.9.2 tag ships no
  `idf_component.yml`, so whether it arrives as a git submodule, an `idf_component.yml` git
  ref, or vendored source is undecided. Whoever adds the first `.proto` decides it and records
  it in `versions.json`. Note that `docs/07-libraries.md` calls nanopb an "ESP component
  registry package" — that claim and `versions.json`'s finding disagree, and the disagreement
  has not been resolved against the live registry.

## ESP-IDF

The install is large (roughly 2-3 GB) and slow, so do it deliberately rather than as a
reflex. Check the pin file for the exact version first and substitute it for `<pinned>`.

```bash
mkdir -p ~/esp
git clone -b <pinned> --recursive https://github.com/espressif/esp-idf.git ~/esp/esp-idf
cd ~/esp/esp-idf && ./install.sh esp32s3
```

Then, **in every shell where you intend to build firmware**:

```bash
. $HOME/esp/esp-idf/export.sh
```

### Two checkouts on this machine

`~/esp/esp-idf` moved to v6.0.1, where `crypto` does not compile because mbedTLS 4 has no
`mbedtls/chachapoly.h`. The pinned version lives beside it, cloned shallow so that it stays
small, and shares `~/.espressif`:

```bash
git clone -b v5.5.5 --depth 1 --recursive --shallow-submodules --jobs 8 https://github.com/espressif/esp-idf.git ~/esp/esp-idf-v5.5.5
cd ~/esp/esp-idf-v5.5.5 && ./install.sh esp32s3
. ~/esp/esp-idf-v5.5.5/export.sh
```

A build directory configured under one checkout fails under the other: delete it. A stale
`sdkconfig` silently ignores changes to `sdkconfig.defaults`: delete that too when a default
does not seem to take effect.

### The gotcha that will bite repeatedly

`export.sh` sets `IDF_PATH` and puts `idf.py` on `PATH` **for the current shell only**. It is
not a one-time global install. `idf.py: command not found` almost always means the current
shell has not sourced it — not that the install failed. Each new terminal, each new agent
session, and each CI job needs its own source step.

Confirm with `echo $IDF_PATH` before concluding anything is wrong with the installation.

### Building a firmware target

```bash
cd fw_hub && idf.py set-target esp32s3 && idf.py build
```

The MVP boards are ESP32-S3-MINI Nano S3-N16R8 (Hub, and the protocol bench peer) and the
Waveshare ESP32-S3-Touch-AMOLED-1.43 (Gauge). Both are `esp32s3`. `docs/03-hardware.md`
insists on recording the exact board vendor and revision, strapping-pin state, and PSRAM mode
before wiring anything — similar "Nano" boards are not assumed pin-compatible.

## Host C/C++ tests

This is the path that must always work, because it is where the protocol contract is actually
proven. On macOS the compiler comes from the Xcode command line tools:

```bash
xcode-select --install
```

CMake and Ninja come from Homebrew if absent:

```bash
brew install cmake ninja
```

Build and run the host tests using the repository's documented root commands rather than
inventing a private invocation — CI runs those same commands, and a private one will drift
from them. Look for a `Makefile` or equivalent at the repository root and read its targets.

## Python and the schema toolchain

`tools/gen_schema.py` turns `schema/signals.yaml` into the C header the firmware uses, the
TypeScript the Console uses, and the committed test vectors. Prefer a virtual environment so
the repo's pinned generator versions do not fight the system Python:

```bash
python3 -m venv .venv && . .venv/bin/activate && pip install -r tools/requirements.txt
```

nanopb supplies the constrained protobuf codec. Every `bytes`, `string`, and repeated field
needs a fixed `max_size` in the `.options` file so decoding allocates nothing — this is a
hard requirement of the RT path, not a preference. `protoc` alone is not sufficient; the
nanopb generator is a separate component, available through pip or the ESP component
registry.

## Node and the Console

```bash
cd app_console && npm install && npm run build && npm test
```

`docs/07-libraries.md` flags the real hazard here: native modules. `node-serialport` needs
prebuilds, and an Electron version bump can force a native rebuild that fails in ways that
look like application bugs. If `npm install` fails on a native module, check the Electron and
Node versions against the pin file before debugging the module itself.

## Verifying the whole environment

After setup, prove each layer independently rather than assuming one working build implies
the others:

1. `bash .claude/skills/obduck-dev-env/scripts/check_env.sh` — every required component present.
2. Host tests pass through the documented root command.
3. `cd app_console && npm test` passes.
4. `python3 tools/gen_schema.py` regenerates without error, and the generated files are
   unchanged (the generator is deterministic; a diff means something is wrong).
5. Firmware only if ESP-IDF is installed and sourced: `cd fw_hub && idf.py build`.

If a step fails, fix that layer before moving on. A green host test says nothing about the
Console, and a building Console says nothing about the firmware.

## Recording what you had to do

When setup needed a step this skill does not describe — a different install path, a version
conflict, a platform quirk — add it here. That is the whole point of the skill existing
rather than the knowledge living in one person's shell history. Keep the tone of the
surrounding repo docs: state the problem, the fix, and why.

Project-wide setup findings that affect the build also belong in
`rollout/MVP-PLAN-implementation-notes.md` under cross-cutting issues, so the implementation
record and the setup instructions stay consistent with each other.
