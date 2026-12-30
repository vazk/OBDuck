# MVP implementation notes

Running log of what has actually been built against [`MVP-PLAN.md`](MVP-PLAN.md). One entry
per work area. `MVP-PLAN.md` says what *should* happen; this file says what *did*, what was
skipped and why, and what needs a human.

**This file is append-and-amend, not a design document.** It does not decide anything. A
decision belongs in [`../docs/00-decisions.md`](../docs/00-decisions.md) as a `D-nnn`, and a
scope change belongs in `MVP-PLAN.md`. If an implementer wants to change the design, they
record the need here and stop.

---

## Environment — verified 2026-09-20

| Tool | State | Consequence |
|---|---|---|
| clang 15.0.0, CMake 3.24.1 | present | Host C/C++ builds and tests are real and verifiable |
| Node 22.23.2, npm 10.9.8 | present | Console builds and tests are real and verifiable. Installed for D-058; Node 20.20.2 is still on the machine under `nvm` and no longer satisfies `app_console`'s engines |
| Python 3.12.8 | present | Generator and vector tooling verifiable |
| protoc 29.0 | present | nanopb generator itself not yet confirmed |
| **ESP-IDF** | **ABSENT** — no `idf.py`, no `IDF_PATH`, no `~/esp` | **No firmware target build has been compiled or run.** ESP-IDF CMake files are written to spec and are *unverified* |

> **The single most important constraint on this session.** Everything claimed as "passing"
> below is host-built and host-run. Anything requiring ESP-IDF, a board, or the vehicle is
> written-but-unverified and is labelled as such. This aligns with `CLAUDE.md`'s rule that
> protocol and transport code must build and run on the host against `link_loopback` — the
> verifiable half is also the half that matters most — but it means **no claim here should be
> read as "works on hardware".**

## Committed test vectors — independently verified 2026-09-20

Both pre-existing vectors were recomputed from the specifications by an independent
implementation before any code was written against them. This matters because every
downstream implementation inherits these values; a wrong vector would have been copied into
firmware and the Console and looked correct in CI.

| Vector | Spec | Result |
|---|---|---|
| [`pair_root_kdf_v1.json`](../schema/testvectors/pair_root_kdf_v1.json) | `14-wire-format.md` § *pairwise key separation — frozen* (D-044) | **All 7 expected values reproduce exactly** — salt, PRK, both CTL directions, LMK, both join-proof directions |
| [`usb_framing_v1.json`](../schema/testvectors/usb_framing_v1.json) | `17-mvp-usb-protocol.md` § *Record framing — frozen v1* (D-047) | **All values reproduce exactly** — CRC-16/CCITT-FALSE `0x7e01`, 18-byte decoded record, COBS wire form, and COBS round-trip |

---

<!-- SECTION:build-foundations -->
## W0 — Build foundations — 2026-09-20

Covers the W0 *Remaining* list except the host-OS/serial/secret-store item, which belongs to
Console foundations below.

### Done

**Toolchain pinned in one machine-readable place.** [`../versions.json`](../versions.json) is
the only file in the repository that names a toolchain version. `tools/ci/read_pin.py` reads
it, the root `Makefile` and `.github/workflows/ci.yml` both go through that, and nothing
duplicates a number. Every value below was checked against the upstream release index on
2026-09-20 — meaning the version *exists*, not that it was installed here.

| Pin | Value | Why this one |
|---|---|---|
| ESP-IDF | `v5.5.5` | Newest 5.x patch; `docs/07-libraries.md` requires 5.x and prefers the `esp_driver_twai` node API that arrives in 5.5. The `espressif/idf:v5.5.5` image exists |
| nanopb | `0.4.9.2` (git tag `nanopb-0.4.9.2`) | Latest release. See *Needs attention* — there is no ESP component-registry package |
| protobuf generator | `grpcio-tools==1.68.0`, `protobuf==5.29.0`, protoc `29.0` | `grpcio-tools==1.68.0` is the exact pin in nanopb 0.4.9.2's own `extra/requirements.txt`, and protoc 29.0 is what is installed here |
| `ts-proto` | `2.12.4` | npm `dist-tags.latest` |
| Python | `3.12.8` | Installed and used here |
| Node | `20.20.2` | Installed and used here; satisfies `app_console`'s engines range |
| `espressif/esp-now` | **not adopted**, candidate `2.4.0` recorded | `PROTOCOL-BENCH.md` asks for it to be pinned *if* adopted. Adopting it means setting `adopted: true` here first |

**`lib_firmware` builds and its tests run on the host.** `components/link` defines the link
interface — `Address`, `Frame`, `Status`, `Link` — carrying opaque bytes and nothing else.
`components/link_loopback` is an in-memory implementation with explicit delivery: frames
queue on `send()` and cross the wire only on `pump()`, so a test controls timing and a
failure reproduces. The harness in `host/test_support/` is dependency-free, so a clean
checkout builds its tests offline.

```
make host-test
```

```
== Configure (cmake version 3.24.1) ==
== Build ==
== CTest ==
1/2 Test #1: link_test ........................   Passed    0.01 sec
2/2 Test #2: link_loopback_test ...............   Passed    0.01 sec
100% tests passed, 0 tests failed out of 2
```

Two executables, 17 cases (5 + 12). They cover unicast addressing, broadcast fan-out to every
peer but the sender, delivery ordering, a full 250-byte payload surviving byte for byte,
rejection of oversized/empty/null payloads, `UNKNOWN_PEER` for an unattached address,
`QUEUE_FULL` instead of a silent drop, endpoint detach, and a frame sent from inside a
receive handler landing in the *next* pump rather than looping.

`a_caller_holding_only_the_link_interface_can_publish` is invariant 9 in executable form: it
never names `LoopbackLink` after construction, so nothing in it can depend on which link is
underneath.

**The harness was proved able to fail.** A rig that cannot report a failure proves nothing, so
three deliberately wrong assertions were compiled against the built libraries in a scratch
directory: two failed as expected, the pass reported `pass`, file/line and actual-vs-expected
printed, exit code 1. Nothing from that check is in the repository.

**Component convention defined and documented** in
[`../lib_firmware/README.md`](../lib_firmware/README.md), for the two agents adding radio
wire format and USB protocol components next. The load-bearing part is that one
`CMakeLists.txt` serves both builds — `idf_component_register(...)` then `return()`, host
build below — so the ESP-IDF source list and the host source list are the same list and
cannot drift. Public headers under `include/obduck/<component>/`, one namespace per component
nested in `obduck`, host target `obduck_<component>`, and a new component is added to
`lib_firmware/CMakeLists.txt` by hand because a component with no host test is exactly what
`CLAUDE.md` forbids.

**`fw_hub` and `fw_gauge` scaffolded** as ESP-IDF applications with `main/` holding `app_main`
and nothing else. Both point `EXTRA_COMPONENT_DIRS` at `lib_firmware/components` and set
`COMPONENTS main`, which limits the build to `main`'s dependency closure so `link_loopback`
never reaches product firmware. Both `app_main` bodies call into the `link` component, which
is what W0's exit criterion actually asks to be proved. `fw_bridge` was not touched.

**Root command surface.** `make help` lists every documented command; CI invokes the same
targets rather than its own copies.

| Command | State |
|---|---|
| `make host-test` | Real. Passes |
| `make schema-validate` | Real. Passes — runs `tools/check_slots.py` then `tools/gen_schema.py --check` |
| `make slot-check` | Real. Passes |
| `make console-build` / `console-lint` / `console-test` | Real. All pass (48 Console tests) |
| `make firmware-build` | Reports `SKIPPED` with a reason and builds nothing — no ESP-IDF here |
| `make versions` | Prints every pin |
| `make ci` | Runs all of the above in CI order. Exit 0, with the firmware skip visible |

**CI skeleton** in [`../.github/workflows/ci.yml`](../.github/workflows/ci.yml): `host-tests`
(matrix `ubuntu-latest` + `macos-latest`), `schema`, `console`, `firmware-compile`. The
firmware job runs `tools/ci/build_firmware.sh` inside the pinned `espressif/idf` image via
`espressif/esp-idf-ci-action@v1`, and that script re-reads `versions.json` and **fails CI** if
the running ESP-IDF is not the pinned one, so the pin cannot be bypassed by editing the
workflow alone.

Skips are loud by construction. `tools/ci/lib.sh` prints `SKIPPED: <reason>`, raises a
`::warning::` annotation, and writes a block into the GitHub job summary. The firmware job
additionally emits a standing warning that these CMake files have never been compiled. A
green tick on this workflow means nothing until its job summary is read.

### Skipped

| Not done | Reason |
|---|---|
| `fw_bridge` scaffold | `MVP.md` lists "no device B" as an explicit non-goal; the directory exists to settle naming |
| `fw_tpms_tool/` | Device D is not in the rollout. Creating it is the "cheap to add" reasoning the scope rule rejects |
| Any wire-format, USB-protocol, AEAD, nanopb or `.proto` code | Not W0. G1, G2 and the following wave own it |
| `link_espnow`, `link_usb` | Not W0 |
| Loss/latency/reorder injection in `link_loopback` | No test needs it yet. It should be added by whoever writes the test that does, measured against `PROTOCOL-BENCH.md` numbers rather than invented |
| npm dependency caching in the `console` CI job | `actions/setup-node`'s cache fails the job when the lockfile path is missing. A false red is worse than a slower job |
| A root `README.md` pointer to `make help` | Out of the paths this work package owns. See *Needs attention* |

One deletion worth recording: a `tools/ci/check_slots.py` stub was written and then removed.
The real `tools/check_slots.py` landed from the schema work package while this was in
progress, so `tools/ci/slot_check.sh` now delegates to it. The wrapper still refuses to be
quietly green — if `schema/signals.yaml` exists and `tools/check_slots.py` does not, it fails
and says invariant 7 is unenforced.

### Unverified

**Everything requiring ESP-IDF.** No firmware target has been configured, compiled, linked or
flashed. Written to spec and never executed:

- `fw_hub/CMakeLists.txt`, `fw_gauge/CMakeLists.txt`, both `main/CMakeLists.txt`, both
  `sdkconfig.defaults`, both `app_main` bodies.
- The `if(ESP_PLATFORM) ... return()` dual-build split in both component `CMakeLists.txt`
  files. The host half runs; the ESP-IDF half has never been parsed by ESP-IDF.
- `set(COMPONENTS main)` actually excluding `link_loopback` from the image.
- That the `link` component compiles for `esp32s3` with IDF 5.5.5's toolchain.
- `tools/ci/build_firmware.sh` past its ESP-IDF-absent branch, including the version-mismatch
  check and both `idf.py build` invocations.

**The entire GitHub workflow.** There is no git remote on this repository, so no run has ever
happened. The `espressif/esp-idf-ci-action@v1` input names (`esp_idf_version`, `target`,
`path`, `command`) are written from its documented API and not confirmed by execution. Expect
the first push to need a fix.

**Pin interoperability.** Each version was confirmed to exist. No two of them have been
installed together and no generator has been run: nanopb 0.4.9.2 against protoc 29.0, and
`ts-proto` 2.12.4 against the same `.proto` files, are both untested here.

### Needs attention

1. **CMake on this machine is an x86_64 binary** (`/usr/local/bin/cmake`) on an arm64 Mac, so
   the host build and its tests run under Rosetta. They pass, but "verified on Apple silicon"
   is not strictly what happened. Installing an arm64 CMake removes the ambiguity; the CI
   `macos-latest` leg builds natively and covers it in the meantime.
2. **ESP-IDF 6.0 and 6.1 exist.** `v5.5.5` was pinned because `docs/07-libraries.md` and
   `CLAUDE.md` both say 5.x. Moving to 6.x is a decision with a `D-nnn`, not a silent bump —
   but somebody should decide before the bench locks numbers to a line that is already one
   major behind.
3. **nanopb is not on the Espressif component registry** and its 0.4.9.2 tag ships no
   `idf_component.yml`, so how it enters the build (git submodule, `idf_component.yml` git
   ref, or vendored) is undecided. Whoever adds the first `.proto` decides it and records it
   in `versions.json`.
4. **`ts-proto` is pinned in `versions.json` but is not yet in `app_console`'s dependencies.**
   When G2 adds it, it must go in at exactly `2.12.4` or the two pins disagree. The general
   boundary: `versions.json` owns versions shared across languages; `app_console` owns its own
   npm tree through `package-lock.json`.
5. **`espressif/esp-idf-ci-action@v1` is a moving tag.** The ESP-IDF version itself comes from
   `versions.json`, so the toolchain is pinned, but the action wrapping it is not. Pin it to a
   commit SHA if that matters.
6. **No git remote.** CI cannot run and the `firmware-compile` job cannot be proven until one
   exists and something is pushed.
7. **Step 5 needs a build-system guarantee that does not exist yet.** `MVP-PLAN.md` step 5
   promises "CI refuses to tag or release that flavour" for the development-key build. That is
   a release job, there is no release workflow, and this is a safety claim the plan makes
   about CI. It belongs in `.github/workflows/` before step 5 starts, not after.
8. **`make console-build` runs `npm ci` inside `app_console`.** That populates `node_modules/`
   (gitignored). Expected, but worth knowing before someone is surprised by a dirty-looking
   tree.

### Problems

1. **W0's exit criterion cannot be met on this machine, and the plan does not say what to do
   about that.** `MVP-PLAN.md` W0 *Exit* requires "both MVP firmware applications compile
   against one trivial shared component". ESP-IDF is not installed and installing it was not
   in scope, so W0 is **not closed** — it is closed for everything except firmware compilation,
   which is blocked on a toolchain install plus a CI run. The plan should either name the
   install as a W0 task or state that CI is where the criterion closes.
2. **`docs/07-libraries.md` claims nanopb has an "ESP component registry package".** Queries
   for `nanopb/nanopb` and `espressif/nanopb` on `components.espressif.com` both return
   not-found, and nanopb's own `nanopb-0.4.9.2` tag has no `idf_component.yml`. The sentence
   is either wrong or refers to something that has moved. It is load-bearing, because it is
   the stated reason nanopb is cheap to adopt.
3. **`fw_hub/README.md` cites work packages that do not exist.** It says the Hub is "Built
   across W1–W3, W8, W10 and W11 of `MVP-PLAN.md`". `MVP-PLAN.md` has W0, steps 1–9, and gates
   G1/G2 — there is no step 10 or 11. `fw_gauge/README.md` has the same `W`-prefixed style
   ("W3 ... and W5") but happens to land on steps that exist. Left unchanged rather than
   guessed at: which steps actually build the Hub is a scope statement, not a typo fix.
4. **`MVP-PLAN.md` W0 *Done* is now stale.** It states that "`hardware/` and `tools/` remain
   empty until their first W0/step artifacts". `tools/` now holds the schema generator, the
   slot checker and `tools/ci/`. Minor, but this paragraph is the first thing a new
   implementer reads.

<!-- END:build-foundations -->

<!-- SECTION:console-foundations -->
## W0 — Console foundations — 2026-09-20

`app_console` is a buildable, startable Electron + TypeScript application with a unit test
runner and the two host adapters step 6 needs. Everything below was executed on this machine;
nothing in this section is written-but-unrun unless it says so.

### Done

Scaffolded `app_console` as an Electron main/preload/renderer application compiled by plain
`tsc` — no bundler. A bundler buys fast refresh for UI work that does not exist yet, and
costs a second toolchain to keep pinned. `dist/` is cleaned before every build so a renamed
source file cannot linger and be loaded.

Two adapters, and a reserved empty `src/protocol/` with a README stating that the USB
protocol agent owns it and that neither adapter may acquire protocol knowledge.

| Command | Result |
|---|---|
| `npm ci` / `npm install` | 235 packages, ~30 s, no build step for the native module |
| `npm run build` | clean + `tsc` + asset copy, no errors |
| `npm run typecheck` | clean, sources and tests |
| `npm run lint` | clean |
| `npm test` | **48 tests in 3 files, all passing**, 0.2 s |
| `npm start` | window opens and the process stays up; no stderr |
| `npm run verify:host` | **all checks passed, exit 0** |

The root wiring landed concurrently and fits without changes on either side:
`make console-build`, `make console-lint` and `make console-test` all ran green here.
`tools/ci/console.sh` looks for npm scripts named `build`, `test` and `lint` and uses
`npm ci` when a lockfile is present — which it is, and committed.

`verify:host` is the second test tier: it runs inside Electron and covers what a unit test
structurally cannot. On this machine it reported Electron 39.8.10, Chromium 142, Node 22.22.1
in-process, enumerated 2 serial ports into 2 device groups, round-tripped a 32-byte value
through `safeStorage` and a reopened store file, confirmed the plaintext is absent from that
file, and then started the real window offscreen and confirmed the preload bridge crossed the
context-isolation boundary and IPC completed. It exits non-zero on any failure, so CI can run
it as a gate where a desktop session exists.

The lint rules encode the repository's binding naming style (`snake_case` functions and
variables, `PascalCase` types, `UPPER_CASE` constants). Verified non-vacuous: a probe file
with `badName`, `anotherBad` and `interface lowerType` produced three errors and was deleted.

**Serial discovery.** `list_serial_ports` normalizes `node-serialport`'s records — lowercase
hex USB ids, blank strings to null — and `group_ports_by_device` collects the ports of one
physical device, keyed on the USB serial number when there is one and on bus location when
there is not. `select_probe_candidates` returns a device's interfaces in a defined probe
order. The step-6 phrase "without guessing serial-port order" is addressed structurally: a
caller probes the interfaces of an identified device, never a position in a global list. A
device with no USB serial number is flagged `has_stable_key: false` rather than silently
treated as identifiable.

**Protected secret store.** `SecretStore` maps an opaque reference to `safeStorage`
ciphertext held in a file under the Console's application data directory — deliberately not
next to a project file, so the project document can carry references only. Writes go through
a temporary file and a rename. References are validated against a bounded charset. The
encryption backend is an injected interface, which is what lets the store's logic be unit
tested outside Electron. `SecretValue` keeps key bytes in a private field and redacts under
`util.inspect` (so `console.log`), string interpolation and `JSON.stringify`; getting the
bytes out requires `expose()`, one greppable token in review. Comparison is
`timingSafeEqual`.

### Decisions recorded

Recorded in [`../app_console/README.md`](../app_console/README.md) § *Recorded decisions*,
with the reasoning. See *Needs attention* about whether the host-OS choice needs a `D-nnn`.

| Decision | Choice | Short reason |
|---|---|---|
| Primary MVP host OS | **macOS 14.3, darwin 23.3.0, arm64** | The developer's machine, and the only platform the Console has been run on. Linux and Windows best-effort until V1. No macOS-only code: the one platform-dependent function takes the platform as a parameter and is tested for all three |
| Protected secret store | **Electron `safeStorage`** | Ships with Electron, so no native module to rebuild per Electron ABI — exactly the pain `docs/07-libraries.md` warns about. `keytar` was archived by its maintainers in 2023 and adds a native module plus libsecret on Linux. Revisit for V1 |
| Serial library | **`node-serialport` 13.0.0** | As recommended. N-API bindings, so the prebuild loads in Electron with no rebuild — confirmed by running enumeration inside Electron |

### Problems found

**`.gitignore` silently swallowed the secret-store source directory.** The repository rule
`secrets/` is a good rule — it is there so provisioning material can never be committed — but
it matches any directory of that name anywhere, including source. `app_console/src/secrets/`
was invisible to `git status` until this was noticed. Fixed by renaming the directory to
`src/secret_store/`, not by weakening the ignore rule; a comment in `secret_store.ts` says
why, so nobody renames it back. **Worth a wider check:** any other target that grows a
`secrets/` source directory will hit the same trap without warning.

**`node-serialport` never enumerates the macOS path you are supposed to open.**
`@serialport/bindings-cpp` reads `kIODialinDeviceKey`, so every macOS port comes back as
`/dev/tty.*` and the `/dev/cu.*` callout twin — which the kernel does publish, confirmed
against `/dev` on this machine — is never listed. The first version of this adapter filtered
dial-in paths out, which on macOS would have discarded every port including the Hub's.
`SerialPortDescriptor` now carries both `path` (as reported) and `open_path` (what to open).
Anything written against a list of paths from `SerialPort.list()` on macOS needs to know
this.

**`docs/17-mvp-usb-protocol.md` says interface descriptors must name the functions "so the
Console does not guess from serial-port order". On macOS the Console cannot read them.**
macOS supplies no `pnpId`, so `SerialPort.list()` exposes no interface number and no
interface name string — only Linux (`-ifNN`) and Windows (`&MI_NN`) do. On the primary host
OS the Hub's two CDC interfaces are therefore indistinguishable before opening them. The
requirement is still right and interface descriptors should still be named for Linux, Windows
and for anyone using a USB inspector, but **step 6 cannot satisfy it by reading descriptors
through `node-serialport`.** It must probe each of an identified device's interfaces with
`Hello` and identify by the response. This package provides the grouping and probe ordering
that makes that possible; the probing itself is G2/step-6 work. If reading the descriptor
strings is genuinely required, that needs `usb`/libusb, which reintroduces a native
dependency and should be an explicit decision, not a quiet import.

### Skipped

| Not built | Why |
|---|---|
| Project document model, provisioning wizard, live telemetry view, layout editor | Steps 6–8. `rollout/README.md`'s scope rule — "useful later" is not a reason |
| Any USB protocol code | Owned by the G2 agent. `src/protocol/` is reserved and empty |
| `ts-proto` and `uPlot` | Their consumers are step 2 and step 6. `versions.json` pins `ts_proto` 2.12.4 and says it belongs in `app_console` devDependencies; it is **not** installed, because `schema/` holds no `.proto` yet and a generator with nothing to generate is the "cheap to add" reasoning the scope rule rejects. Whoever writes the first `.proto` adds it at that exact pin |
| Packaging, code signing, notarisation, auto-update | `MVP-PLAN.md` § W0 says cross-platform packaging must not block the first working Console. There is no `electron-builder`/Forge config and no distributable |
| Type-aware ESLint rules | Needs a project service wired across three tsconfigs and is slower. `npm run typecheck` already covers type errors |
| A `LICENSE` file / `license` field | `D-007` discusses GPLv3 for the Electron app but leaves the question open and the repository has no `LICENSE`. Writing one into `package.json` would invent a decision. Field deliberately omitted |

### Unverified

- **Windows and Linux.** Not run, not compiled, not installed there. The `pnpId` parsing for
  both, and `safeStorage`'s Linux keyring behaviour, are written to the documented behaviour
  and covered by unit tests against fixtures — which proves the parser, not the platform.
- **Enumeration against real OBDuck hardware.** The only devices attached to this machine
  during verification were two Bluetooth serial ports. Enumeration itself ran for real; no
  ESP32-S3 has been plugged in, so no Hub or Gauge has ever been grouped. The two-interface
  Hub case exists only as a test fixture.
- **`verify:host` in CI.** It needs a desktop session. On a Linux runner it needs `xvfb` and
  a keyring, or it will fail on `safeStorage` — correctly, since there would be no OS
  protection.

### Needs attention

**The host-OS choice may need a `D-nnn`.** `MVP-PLAN.md` § W0 exit asks for the primary MVP
host OS to be "recorded", and I recorded it in `app_console/README.md`. But `CLAUDE.md` says a
decision belongs in `docs/00-decisions.md`, and this one constrains packaging, CI runners and
V1 notarisation work. A human should decide whether it is a decision or an implementation
note. I did not write to `docs/` — not my path, and inventing a `D-nnn` unilaterally is
exactly what the append-only log rule exists to prevent.

**Node 20 caps the Console's Electron and Vitest versions, and carries an audit finding.**
The bench has Node 20.20.2. Electron 40+ and Vitest 5 both require Node ≥ 22.12, so the pins
are Electron 39.8.10 and Vitest 4.1.11. Electron 39 depends on `extract-zip`, which carries
two **high**-severity advisories (`GHSA-jmr9-qjv8-65gv`, `GHSA-7pqw-9j4j-h8q3`), and
`npm audit` reports them. Specifics, so this is not read as worse than it is: `extract-zip`
is an **install-time, dev-only** dependency used by `@electron/get` to unpack the Electron
release archive; it is not in the shipped application and not reachable at runtime. There is
no patched `extract-zip` in the range Electron 39 accepts, so an `overrides` pin cannot fix
it — the advisories are cleared by Electron ≥ 41.7.2, which needs Node ≥ 22.12. **Decision
for a human: bump the repository's Node baseline to 22.12+, or accept a known `npm audit`
finding.** Relevant to whoever wires CI, since `npm audit --audit-level=high` will fail
today.

**`versions.json` and the Console's npm pins need reconciling.** `versions.json` calls itself
"the single source of truth" for pinned versions and says not to duplicate a version into a
script or a document, but it carries no Electron, TypeScript, Vitest or ESLint pin. Those
live in `app_console/package.json` and `package-lock.json`, which is where npm pins have to
live — `npm ci` reads the lockfile, not a JSON file elsewhere in the tree. Both are exact
pins, so nothing is unpinned; there are simply two registries of record. Someone should
decide whether `versions.json` mirrors them for visibility (and accepts the drift risk) or
explicitly states that npm-managed pins are out of its scope.

**Electron version churn.** Electron ships a new major roughly every eight weeks and drops
support for old ones quickly. Pinning is right, but this pin has a shelf life measured in
months, and the Node-baseline question above will come back each time it is bumped.

**Native module, one dependency deep.** `node-serialport` is the only native dependency and
its N-API prebuild loaded in Electron with no rebuild, which is the good outcome
`docs/07-libraries.md` asks for. It stops being the good outcome the moment anything is added
that needs `electron-rebuild`. Keep the count at one if possible.

**Packaging and notarisation are untouched and are not free.** A signed, notarised macOS
build needs an Apple Developer account, a Developer ID certificate, and a notarisation step
in CI. None of that exists. It is correctly deferred, but it is lead-time work, not a switch
to flip late.

**The secret store's threat model should be revisited at V1.** `safeStorage` protects against
a project file being copied off the machine. It does not protect against code running as the
signed-in user, which can ask the same Keychain entry to decrypt. That is consistent with
MVP, where `docs/17-mvp-usb-protocol.md` already calls an MVP device a development unit whose
flash is not extraction-resistant. It stops being consistent when V1 adds flash encryption
and Secure Boot.

<!-- END:console-foundations -->

<!-- SECTION:schema-toolchain -->
## Step 2 — Schema toolchain — 2026-09-20 *(toolchain half done; vehicle half not started)*

Step 2 has two halves. This is the software half: the generator, the dictionary identity, the
slot rule, the vector corpus and the host replay fixture. The vehicle half — a real capture, a
real DBC, a measured polling budget, the ECU part number — needs the car and has not happened.
**Everything in `schema/vehicle/` and every scaling number in `schema/signals.yaml` is a
placeholder.** Read *Provisional versus real* below before trusting any decoded value.

### Done

| Artifact | What it is |
|---|---|
| [`../tools/gen_schema.py`](../tools/gen_schema.py) | The generator. `signals.yaml` → `sigdict_generated.h`, `signals.ts`, the canonical serialization, and two vector files. `--check` compares the committed outputs against a fresh generation and fails if any is stale; `--update-lock` is the only writer of the slot registry |
| [`../schema/signals.yaml`](../schema/signals.yaml) | The `SignalDictionary`: the eight MVP signals, three of them passive and five polled, in three acquisition groups. Single source of truth |
| [`../schema/control.proto`](../schema/control.proto) + [`.options`](../schema/control.options) | `ctl` messages: `CtlEnvelope`, `ObjectManifest`, `DeviceInfo`, the seven-command MVP set, `CommandResult`, `StatusReport`, `LogStatus`. Every `bytes` and `string` field bounded |
| [`../schema/generated/`](../schema/generated) | `sigdict_generated.h`, `signals.ts`, `sigdict_canonical_v1.txt`. Generated, committed, never hand-edited |
| `../schema/slots.lock.json` | The append-only slot registry. A new file at the `schema/` root — see *Needs attention* |
| [`../tools/check_slots.py`](../tools/check_slots.py) | The invariant-7 CI check |
| [`../tools/check_proto_options.py`](../tools/check_proto_options.py) | Fails if any protobuf field can allocate at decode time |
| [`../tools/run_vectors.py`](../tools/run_vectors.py) | The host endpoint runner for the two step-2 vector formats |
| [`../tools/replay_capture.py`](../tools/replay_capture.py) | The host CAN replay fixture |
| [`../tools/make_synthetic_capture.py`](../tools/make_synthetic_capture.py) | Generates the synthetic capture, so no vehicle log is ever committed |
| [`../tools/run_tests.py`](../tools/run_tests.py) | 123 host tests |
| `../schema/vehicle/subaru-wrx-sti-2014/` | PLACEHOLDER profile: DBC, diagnostic companion, provenance, one synthetic capture |

**Commands, and what they actually printed.**

```
$ python3 tools/gen_schema.py --check
gen_schema: up to date; dictionary sha256 cd494d9097edb51d1e5a5b80d179126d907a9abee89a58d81a7b5203a9263c53

$ shasum -a 256 schema/generated/sigdict_canonical_v1.txt
cd494d9097edb51d1e5a5b80d179126d907a9abee89a58d81a7b5203a9263c53  schema/generated/sigdict_canonical_v1.txt

$ python3 tools/check_slots.py
check_slots: OK - 8 slot(s) in the registry; signals.yaml has 8 active and 0 tombstoned; registry history not compared (no committed copy)

$ python3 tools/check_proto_options.py
check_proto_options: OK - control.proto: 63 field(s), 22 bounded, accepted by libprotoc 29.0

$ python3 tools/run_vectors.py
run_vectors: OK - 53 checks passed

$ python3 tools/run_vectors.py --vectors tools/testdata/invalid_vectors
run_vectors: FAIL - 50 passed, 3 failed
    identity/sha256: computed cd494d90...c53, vector says cd494d90...c50
    decode/coolant_c: decoded 87.0, vector expects 88.0
    decode/negative/short_dbc_frame: expected a rejection, got decoded
    [exit 1]

$ python3 tools/run_tests.py
Ran 123 tests in 3.1s
OK

$ bash tools/ci/schema_validate.sh
== tools/check_slots.py ==     check_slots: OK - ...
== gen_schema.py --check ==    gen_schema: up to date; ...
```

The last one matters: `tools/ci/schema_validate.sh` and `tools/ci/slot_check.sh` were written
by the CI work in parallel with this, against a stated contract. The contract is met — CI calls
`python3 tools/gen_schema.py --check` and `python3 tools/check_slots.py` and both now exist with
those interfaces.

**Dictionary identity.** The full SHA-256 of the canonical serialization, as
`14-wire-format.md` requires. The canonicalization itself had to be *invented*, because no
document defines it — see *Problems*. It is `obduck/sigdict-canonical/v1`: US-ASCII, LF, one
`key=value` per line, slots zero padded and ascending, numbers as canonical decimal text
produced by string normalisation rather than by float formatting (so `0.250`, `+0.25` and
`0.25` are one value in every language), free-text `description` and `note` excluded. **The
canonical text is itself the artifact that is hashed and stored**, which is what makes
invariant 11 hold: the bytes in a run directory are exactly the bytes the hash covers.
Stability is tested two ways — the same input hashes identically across independent loads, and
`shasum` agrees with the generator — and four things that must move the identity (unit, source,
`max_age_ms`, an added signal) are tested to move it.

**Slot append-only.** `tools/check_slots.py` compares `signals.yaml` against
`schema/slots.lock.json`, the registry of every slot index ever issued. `name`, `unit`, `type`
and `source` are the identity fields: changing any of them is a rename, so the check refuses
it and tells you to retire and append. `group`, `max_age_ms` and `log_hz` are sampling policy
and may be edited in place — they still move the dictionary hash, because the identity is the
full content. Names are never reused either, not even a retired one, because layouts bind by
name (invariant 8). The check also compares the committed registry against `git show HEAD:` so
a violation cannot be laundered by regenerating the registry in the same commit.

Seven deliberately broken fixtures in `tools/testdata/slots/` prove it, each breaking exactly
one rule, plus two that must pass:

| Fixture | Verdict |
|---|---|
| `renumbered.yaml`, `reused_slot.yaml`, `unit_changed.yaml`, `meaning_changed.yaml`, `name_reused.yaml` | rejected against `baseline.lock.json` |
| `unretired.yaml`, `deleted_tombstone.yaml` | rejected against `tombstoned.lock.json` |
| `legal_append.yaml`, `tombstoned.yaml` | accepted |

`meaning_changed.yaml` is the one worth reading: same name, same unit, a source repointed from
the coolant PID to the intake-air PID. That is the silent-wrong-data failure invariant 1
exists to prevent, and nothing but the `source` field in the registry catches it.

**A deliberately invalid vector fails the runner** — the step-2 exit criterion.
`tools/testdata/invalid_vectors/` holds corrupted copies of both committed vector files and
`tools/run_vectors.py` rejects them, as shown above. Each shipped vector file also carries a
`negative` array whose cases must *fail* to decode; a runner that skips them is caught, which is
the third failure in that output.

**Host replay fixture.** `tools/replay_capture.py` plays a `candump -l` capture through
profile decode into dictionary slots and prints engineering units grouped by acquisition group,
each group carrying its own age. 616 synthetic frames, 600 decoded, 16 ignored, 0 errors. The
seam for a real capture is the `--capture` argument and nothing else: `candump -l` is the format
step 1 already produces, so a real recording drops into
`schema/vehicle/subaru-wrx-sti-2014/captures/` and the same command prints the same shape.

The fixture earned its keep immediately. Three findings from running it, not from reading:

- A first draft put all three passive signals in one acquisition group. They arrive in two
  different frames, so they are two acquisition events and must be two groups. Corrected.
- `map_kpa` had `max_age_ms: 500` inside a poll cycle that makes any polled signal about 1 s
  old, so it rendered stale in every single sample. Corrected to 1500, with the real answer
  deferred to the measured polling budget.
- The polled group sits at age ~900 ms while the passive groups sit at 10–50 ms in the same
  sample. That is exactly why freshness is per group and not per frame, and it is now a test:
  hold one group stale, keep the others updating, and only the stale group's widgets go dark.

**Generated output is verified by the toolchains that consume it**, not just eyeballed.
`sigdict_generated.h` compiles clean under `clang -std=c11 -Wall -Wextra -Werror` and
`clang++ -std=c++17`, and the probe resolves `map_kpa` to slot 5 and an unknown name to
`SLOT_INVALID`. `signals.ts` type-checks under `tsc --strict` (TypeScript 5.9.3, borrowed
read-only from `app_console/node_modules`). Both are skip-if-absent tests, not assumptions.
**ESP-IDF is not installed, so no firmware build has been attempted** — the header is valid,
warning-clean C, and that is all this proves.

### Provisional versus real

The single thing not to get wrong later. Nothing here has been near a car.

| | Real | Placeholder |
|---|---|---|
| `sti2014.dbc` | nothing | **every frame id, bit offset, byte order, scale and offset is invented.** Two frames exist so the reader exercises Intel and Motorola bit order |
| `diagnostics.yaml` | the PID numbers and their transforms are standard service-01 definitions (SAE J1979) and will not change when the car is captured | whether a 2014 STI answers any of them, how fast, the request/response ids, and the 200 ms poll cycle |
| `signals.yaml` | the signal *set* (`MVP.md` § Vehicle scope), the names, the units, the engineering meanings | which source each signal comes from, every `max_age_ms`, every `log_hz`, both group rates |
| `captures/synthetic_idle_v1.log` | the file format — a real `candump -l` drops in unchanged | the traffic. Generated by `tools/make_synthetic_capture.py`, deterministic, no vehicle data, no VIN, no identifiers. A test asserts no service-09 PID-02 response is present so a real capture cannot be committed carrying one |
| `signal_decode_v1.json` | the decode arithmetic | the numbers it is applied to. The file says so in a `provisional` flag and a `provisional_note` |
| The toolchain itself | all of it. The generator, identity, slot rule, vector runner and fixture are finished work that does not change when the car is captured | — |

The provisional state is machine-visible, not just documented: `signals.yaml` carries
`provisional: true` with a required reason, the header defines
`OBDUCK_SIGDICT_PROVISIONAL 1`, `signals.ts` exports `SIGDICT_PROVISIONAL = true`, the
decode vector sets `"provisional": true`, and `replay_capture.py` prints a banner. The flag is
part of the canonical serialization, so **the dictionary hash changes the moment real data
lands** and no consumer can keep a placeholder binding by accident.

When the capture arrives: replace the DBC, correct `diagnostics.yaml`, fix the sources and
rates in `signals.yaml`, set `provisional: false` in all three, run
`python3 tools/gen_schema.py`, and commit the new hash. If a unit or meaning changes in the
process, `check_slots.py` will stop you — that is the point. Retire and append.

### Skipped

- **No RT frame encoding.** `control.proto` deliberately contains no `TelemetryFrame`. Step 4's
  bench chooses nanopb or the fixed layout and `MVP-PLAN.md` says only one survives; defining
  one now would pre-empt it. A test asserts the name is absent.
- **No `dict_id` assignment.** The 1-byte session-bound id is assigned by the Hub at join and
  bound to the full hash in `JoinAccept`. Nothing in a host generator can produce it. The full
  hash it binds to is generated, and the header carries both the bytes and the hex.
- **Vector classes 1–12 of `14-wire-format.md` are not mine.** Step 2 owns the generator and the
  vector *harness*; the radio classes belong to G1 and the firmware runner.
- ~~**No nanopb generation was run.**~~ Done by the D-059 pass below: the runtime is vendored
  in `lib_firmware/components/nanopb`, `control.pb.*` and `usb.pb.*` are generated and
  committed, and `tools/gen_nanopb.py --check` is the staleness gate.
- **No ISO-TP reassembly.** The host fixture decodes single-frame responses and raises an
  explicit error on a first-frame PCI. No MVP signal needs multi-frame, and a half-written
  reassembler is worse than a refusal.
- **The DBC reader is a subset.** `BO_`/`SG_`, both bit orders, signed and unsigned, linear
  scaling. Multiplexed signals, `SG_MUL_VAL_` and value tables raise rather than decode. A real
  STI DBC may well use multiplexing; extend the reader then, and do not work around it in
  callers.

### Needs attention

| What | Who |
|---|---|
| **The real capture and DBC.** Everything in *Provisional versus real* depends on it | Step 2, vehicle half |
| **The measured polling budget.** `MVP-PLAN.md` says measure, do not assume. The placeholder is 200 ms per PID round robin, which makes any polled signal ~1 s old and forces `map_kpa`'s `max_age_ms` up to 1500 | Step 2, vehicle half |
| **ECU part number and bus rate** — still `UNKNOWN` and *assumed 500 kbit/s* in `provenance.yaml` | Step 2, vehicle half |
| **Is a polled MAP fast enough for a boost gauge?** At the placeholder cycle it is not. If the car does not broadcast manifold pressure passively, either the gauge is slow or the poll cycle prioritises it | Human decision, after the capture |
| **Is PID 0x42 good enough to drive a voltage gauge?** The naming half is closed - D-061 makes the slot `control_module_voltage_v`, because that is what 0x42 measures. Whether it tracks the battery closely enough for a gauge is still unanswered, and a true battery voltage found among the SSM parameters is a new appended slot, never a rename | Human decision, after the capture |
| ~~**`schema/slots.lock.json` must not be gitignored**~~ Closed. `.gitignore` now names the registry, `schema/generated/` and the vendored nanopb tree as committed on purpose, and `tools/tests/test_nanopb.py` runs `git check-ignore` over all three so a future rule fails a test instead of deleting a directory | Done |
| **`versions.json` has no Python-package section.** `tools/requirements.txt` pins `PyYAML==6.0.3`, which duplicates a version outside the file that says it is the single source of truth. Add it there and generate or delete `requirements.txt` | Whoever owns `versions.json` |
| **CI does not yet run `run_tests.py`, `run_vectors.py` or `check_proto_options.py`.** `tools/ci/schema_validate.sh` runs the slot check and `gen_schema --check` only. The other three are one line each | Whoever owns `tools/ci/` |
| **`schema/README.md` does not mention `generated/` or `slots.lock.json`** and predates both. Not in this work's paths | Reviewer |
| **`check_proto_options.py` checks every `.proto` in `schema/`.** When `usb.proto` lands it will require a `usb.options` with a bound on every `bytes`, `string` and repeated field, and will fail the build until it has one. That is the intent, not an accident | USB-protocol work |
| **The git-history half of the slot check has never run against a real commit**, because nothing here is committed. Its comparison is unit-tested directly; the three lines of `git show HEAD:` plumbing are exercised only in the no-committed-copy path | Next commit |

### Problems

Found in the documents, not worked around silently.

1. **No document defines the canonical serialization, yet two documents depend on its hash.**
   `14-wire-format.md` and `09-versioning.md` both say the dictionary's identity is "the full
   SHA-256 of its canonical serialization" and neither says what that serialization is. Without
   a definition the identity is not reproducible, and `dict_id`, the run-log header and the
   join handshake all bind to it. This work defines `obduck/sigdict-canonical/v1` and tags every
   artifact with the name so a later change is visible rather than silent. **It needs a `D-nnn`
   to freeze it**, and the rules it fixes are decisions someone should agree with rather than
   inherit: what is excluded (free text), what is included (tombstones, the provisional flag),
   and the number normalisation.

2. **`13-logging.md` calls the stored canonical form `dicts/<sha256>.yaml`.** A canonical YAML
   subset is a much harder thing to define than a line-oriented text file, and the choice is
   load-bearing because the stored bytes are what the hash covers. This work emits
   `sigdict_canonical_v1.txt`. Either that document's extension is loose shorthand, or the
   canonicalization has to be YAML-shaped — decide it in the same `D-nnn`.

3. **Is the vehicle profile's content hash part of the dictionary identity?** `PROJECT.md` says
   the `SignalDictionary` is "derived from a profile plus a selection", which could be read
   either way. This work includes the profile *id* and excludes its *hash*: a Gauge binds to the
   wire contract, not to how the Hub obtained the bytes, and the profile hash already travels
   separately in the project document and the run header. The safety hole that reading would
   open — a scaling fix in the DBC changing meaning without moving the dictionary hash — is
   closed by putting each signal's `source` inside the identity and treating a source change as
   a rename. Worth confirming explicitly.

4. **The two RT candidates disagree about topic width and nothing reconciles them.**
   `14-wire-format.md`'s fixed layout has a 32-slot `present` bitmap; `MVP.md`'s nanopb
   candidate caps a topic at 16 with `max_count: 16`. A dictionary of 17 signals is legal under
   one and silently broken under the other, and the encoding is not chosen until step 4. The
   generator hard-fails above 32 and warns above 16, naming both documents. Step 4 must close it.

5. **`09-versioning.md`'s tombstone example contradicts its own argument.** It shows
   `retired_in: "schema 0x4A2F"` — a 16-bit schema id — in the same repository whose wire format
   spends a section explaining that a 16-bit dictionary hash collides and must not be used.
   `retired_in` is free text here, so nothing depends on it, but the example teaches the wrong
   habit.

6. **`MVP.md` § Vehicle scope asks for "battery voltage"** and standard OBD-II has no such PID.
   The nearest is 0x42, control module voltage. Recorded as a placeholder and listed above as a
   decision, not silently substituted.

<!-- END:schema-toolchain -->

<!-- SECTION:g1-radio -->
## G1 — Radio wire format — 2026-09-20

The frozen MVP radio wire format from [`../docs/14-wire-format.md`](../docs/14-wire-format.md),
implemented as host-buildable, host-tested C++ under `lib_firmware/components/`, with vector
classes 1, 2, 6, 7 and 8 committed. Everything claimed here was built and run on this machine.
**No part of it has been compiled by ESP-IDF or run on a board, and CI has never executed** —
see *Gate status* and *Unverified*.

### Done

Six new components, following the convention in
[`../lib_firmware/README.md`](../lib_firmware/README.md): one `CMakeLists.txt` serving both
builds with a single source list, public headers under `include/obduck/<component>/`, one
namespace per component, and a hand-added line in `lib_firmware/CMakeLists.txt`.

| Component | What it owns | Depends on |
|---|---|---|
| [`crypto`](../lib_firmware/components/crypto) | SHA-256, HMAC-SHA256, HKDF-SHA256, ChaCha20-Poly1305, constant-time compare, secure zero — behind one thin interface with a selectable backend | — |
| [`pair_keys`](../lib_firmware/components/pair_keys) | D-044 pair-root derivation for one peer edge | `crypto` |
| [`wire`](../lib_firmware/components/wire) | `NetHeader` and the version gate, nonce construction, the sender's epoch/counter sequence, replay windows, frame protect/open | `crypto`, `link` |
| [`beacon`](../lib_firmware/components/beacon) | D-046 plane `0x03`: both fixed bodies, receive verdicts, peer binding, cadence and rate limit | `link` |
| [`boot_identity`](../lib_firmware/components/boot_identity) | D-045 command-target `boot_nonce` and the duplicate-result cache | `crypto` |
| [`vectors`](../lib_firmware/components/vectors) | Host-test support: reads the committed JSON so no test carries a copy of the expected bytes | — |

**`NetHeader` and the bootstrap prefix.** Twelve bytes at the frozen offsets, little-endian
throughout. `check_version_prefix()` takes a raw pointer and a length, reads bytes 0–2, and
reads nothing else for any outcome — `NOT_OURS` drops silently, `INCOMPATIBLE_MAJOR` reports
both versions and stops. The refusal path is explicit and `wire_header_test` proves it by
passing a buffer that is *exactly three bytes long*, so any read past the prefix runs off the
end, and by asserting that after `INCOMPATIBLE_MAJOR` the parsed `dst`, `src`, `plane`, `epoch`
and `counter` are all still zero.

**Nonce and epoch.** `src || epoch || counter || 0x00 × 5`. `NonceSequencer` loads the
persisted epoch, increments it, and persists the new value *before* it will issue a single
nonce; `EpochStore` is an interface so the persistence is exercised on the host. Two failures
are terminal and a halted sequencer issues nothing ever again: `EPOCH_EXHAUSTED` (the device
stops and demands a re-key rather than wrapping) and `PERSIST_FAILED` (transmitting would risk
reusing an epoch after a reboot). The counter is one cross-plane sequence shared by `rt`, `ctl`
and beacon, and a test asserts that.

**AEAD.** ChaCha20-Poly1305 with the twelve header bytes *as received* used as associated data,
and the nonce derived from the header, so a receiver is never told the nonce. `aead_open()`
writes to the plaintext buffer only after the tag verifies.

**Replay window.** Per `src`, highest `(epoch, counter)` plus a 64-bit bitmap. A rejected frame
never updates the window. `check()` evaluates without recording and `check_and_update()`
records, so a frame cannot move the window before its tag verifies. `ReplayTable` is indexed
directly by the one-byte `src`: no eviction policy, no "table full" path, and no lookup a flood
of forged source addresses can slow down.

**Pair-root HKDF.** Reproduces all seven values in `pair_root_kdf_v1.json` exactly. The API is
shaped against the four failures the specification names: no function returns more than one
key, `begin()` always runs Extract, the salt is computed internally so a caller cannot
substitute a zero one, and every ID is `std::array<uint8_t, 16>` so no textual UUID can reach
it. The test also asserts the **label strings themselves**, not only the digests.

**`boot_nonce`.** Validation in the specification's order: fault → the `GetStatus` zero-nonce
exception → the nonce match → *then* the request-ID cache. `the_boot_nonce_is_checked_before_
the_request_id_is_looked_up` sets up a cached entry for the request ID and requires
`REJECT_STALE_BOOT_NONCE`, so an implementation that looked the ID up first fails.
`the_boot_nonce_is_not_derived_from_the_transport_epoch` drives a `NonceSequencer` and a
`CommandTarget` together: the sender reboots three times and the target identity does not move;
the target reboots and the sender's epoch does not move.

**Beacons.** Both bodies byte-exact at 76 and 32 bytes. `ProjectBeacon` has **no MAC member** —
the candidate Hub MAC reaches `HubPeerBinding` only as a parameter the caller sourced from link
receive metadata, so there is nothing in the body to accidentally trust. A pending candidate
returns `KEEP_VERIFIED_PEER` and never evicts a verified peer; only
`confirm_with_pairwise_proof()` commits or replaces a binding. `BeaconScheduler` is pure logic
over a caller-supplied 64-bit monotonic millisecond clock, with no timers and no streaming
input at all — which is the structural form of "continues while RT streaming is stopped".

**Committed vectors** — new files, nothing existing was touched:

| File | Class | Contents |
|---|---|---|
| [`radio_nonce_v1.json`](../schema/testvectors/radio_nonce_v1.json) | 1 | 8 nonce cases, 5 epoch-boot cases, plus counter-rollover and epoch-exhaustion sequences |
| [`radio_aead_v1.json`](../schema/testvectors/radio_aead_v1.json) | 2 | 4 full frames (empty body, short body, the 222-byte maximum, unicast `ctl`) and 14 negative cases |
| [`radio_replay_v1.json`](../schema/testvectors/radio_replay_v1.json) | 6 | 11 sequences, 51 steps with expected verdicts |
| [`radio_beacon_v1.json`](../schema/testvectors/radio_beacon_v1.json) | 8 | Both bodies, both protected packets, 7 receive verdicts, 5 decode failures, reserved-bit case |
| `pair_root_kdf_v1.json` | 7 | Already committed. Reproduces exactly; not modified |

They were generated by a **separate implementation written from `14-wire-format.md`**, with
ChaCha20-Poly1305 from Python's `cryptography` package rather than from this C++. Two
independent readings of the specification agreeing is the point; a round trip through one
implementation would not be. Every key in them is test-only filler.

`radio_aead_v1.json` also carries the published **RFC 8439 §2.8.2** vector, and
`crypto_test.cpp` runs FIPS 180-4, RFC 4231, RFC 5869 and RFC 8439 vectors before any OBDuck
vector runs. Without those external anchors the whole corpus could be self-consistently wrong,
since the same algorithms generated it.

**Commands actually run.**

```
make host-test
```

```
== Configure (cmake version 3.24.1) ==
== Build ==
== CTest ==
 1/16 Test  #1: link_test ........................   Passed    0.36 sec
 2/16 Test  #2: link_loopback_test ...............   Passed    0.35 sec
 3/16 Test  #3: vectors_test .....................   Passed    0.38 sec
 4/16 Test  #4: crypto_test ......................   Passed    0.36 sec
 5/16 Test  #5: pair_keys_test ...................   Passed    0.36 sec
 6/16 Test  #6: wire_header_test .................   Passed    0.40 sec
 7/16 Test  #7: wire_nonce_test ..................   Passed    0.38 sec
 8/16 Test  #8: wire_replay_test .................   Passed    0.49 sec
 9/16 Test  #9: wire_frame_test ..................   Passed    0.39 sec
10/16 Test #10: beacon_test ......................   Passed    0.37 sec
11/16 Test #11: boot_identity_test ...............   Passed    0.37 sec
12/16 Test #12: usb_framing_test .................   Passed    0.38 sec
13/16 Test #13: usb_messages_test ................   Passed    0.40 sec
14/16 Test #14: usb_dispatcher_test ..............   Passed    0.35 sec
15/16 Test #15: usb_telemetry_test ...............   Passed    0.37 sec
16/16 Test #16: usb_fuzz_test ....................   Passed    0.36 sec

100% tests passed, 0 tests failed out of 16
```

Tests 12–16 are the G2 USB work package, which landed in the same tree while this ran; see its
own section. **G1 adds nine executables and 98 cases** — `vectors_test` 7, `crypto_test` 11,
`pair_keys_test` 9, `wire_header_test` 10, `wire_nonce_test` 12, `wire_replay_test` 10,
`wire_frame_test` 10, `beacon_test` 17, `boot_identity_test` 12 — to the 17 that already
existed. The build is `-Wall -Wextra -Wpedantic -Werror` and is clean.

`make schema-validate` still passes and `python3 tools/run_vectors.py` still reports
`run_vectors: OK - 53 checks passed`, so the four new files disturb nothing in `schema/`.

**The suite was proved able to fail.** Fifteen deliberate defects were introduced one at a
time into the *implementation* — not the tests — rebuilt and run:

| Defect | Caught |
|---|---|
| Nonce serialized big-endian | yes |
| Epoch incremented after first transmit instead of before | yes |
| Replay bitmap shifted by 64 without the edge guard | yes |
| A rejected replay still advances the window | yes |
| An incompatible major accepted instead of refused | yes |
| The `NetHeader` not passed as associated data | yes |
| A KDF label loses its `0x00` delimiter | yes |
| The ESP-NOW LMK sliced from the CTL label instead of its own | yes |
| One SHA-256 round constant wrong | yes |
| The Poly1305 tag comparison reduced to a prefix check | yes |
| The request-ID cache consulted before the boot nonce | yes |
| A state-changing command accepts the zero wildcard nonce | yes |
| A pending beacon candidate evicts the verified peer | yes |
| A higher project revision treated as current | yes |
| The status-beacon rate limit removed | yes |

15 introduced, 15 detected. Every file was restored, verified by content, and a from-scratch
rebuild (`rm -rf build/host && make host-test`) passes. Nothing from that exercise is in the
repository.

One thing that exercise taught, worth knowing before anyone repeats it: restoring a file with
`shutil.copy2` also restores its mtime, so `make` sees an *older* file and does not rebuild.
The first "restored" run still failed because it was linking the broken object files. Always
delete the build directory after a check like this rather than trusting an incremental build.

**Cross-compiler check.** Configured and built with `g++-14` as well as Apple clang 15, because
CI's `ubuntu-latest` leg uses GCC and `-Werror` makes a compiler-specific warning a failure.
Clean build, every test passes.

### Gate status

**G1 is not closed.** `MVP-PLAN.md` says the gate closes when classes 1, 2 and 6–8 are
committed **and the host-built firmware implementation passes them in CI**.

| Half | State |
|---|---|
| Vectors committed under `schema/testvectors/` | **done** — classes 1, 2, 6, 7, 8 |
| Host-built firmware implementation passes them | **done locally**, 11/11, on Apple clang 15 and GCC 14 |
| Passes them **in CI** | **not demonstrated.** There is still no git remote, so no workflow run has ever happened |

The remaining step is mechanical — `.github/workflows/ci.yml` already runs `make host-test`, so
the new executables are picked up with no workflow change — but it is not done, and "it will
work" is not a gate closing. This is the same blocker recorded under *Cross-cutting issues*, and
G1 is now one of the things waiting on it.

Everything else G1 asked for exists. Step 4 may not begin until CI has actually run these.

### Decisions needed

**1. The crypto backend needs a `D-nnn`.** This is the real one.

[`../docs/07-libraries.md`](../docs/07-libraries.md) names two providers and prefers neither
clearly enough to act on: libsodium is called "preferred" and is available as an IDF component,
while mbedTLS ships with IDF and is backed by the S3's hardware AES/SHA/HMAC peripherals. No
decision entry picks one, so this work did not pick one either.

What was done instead: the primitives sit behind
[`obduck/crypto/crypto.hpp`](../lib_firmware/components/crypto/include/obduck/crypto/crypto.hpp),
selected by the CMake cache variable `OBDUCK_CRYPTO_BACKEND`, with one working backend
(`portable`) so the tests actually run. `crypto_test.cpp` is written against the interface, so
it proves whichever backend is linked, and `backend_name()` makes a test run state what it
proved. Adding a backend is one `.cpp` and one branch in that component's `CMakeLists.txt`;
nothing above the header changes. Same reasoning as invariant 9.

**Recommendation: mbedTLS for the ESP-IDF build, keeping `portable` as the host default.**

- It already ships with ESP-IDF, so it adds no dependency to pin in `versions.json` and no
  component-registry question of the kind nanopb has turned out to be.
- The S3 accelerates SHA-256, which is the expensive part of the pair-root KDF at join, and
  gives the HMAC peripheral and eFuse key block a path in later. Neither candidate accelerates
  ChaCha20-Poly1305 — the S3 has no ChaCha engine — so that cost is identical either way.
- libsodium's hard-to-misuse API is a real advantage, but the misuse surface here is one
  header wide and is already constrained by it.

**The cost of that recommendation, stated plainly:** if the target links mbedTLS and the host
links `portable`, the host tests do not exercise the code that ships. The mitigation is that
every vector is a known-answer vector, so the mbedTLS backend must pass the *same*
`crypto_test.cpp` and the *same* committed corpus, on the host if mbedTLS can be built there
and on the target otherwise. That is a real task, not a formality, and it belongs in the
decision entry.

The alternative worth weighing: adopt libsodium for **both** builds and delete the portable
backend. That gives one implementation everywhere, which is the strongest correctness argument
available, and costs the "host tests build offline from a clean checkout" property that W0
deliberately bought. I did not spend that property unilaterally.

**2. Whether `14-wire-format.md` should state the current protocol major and minor.** See
*Problems*, item 1. This build uses 1.0.

### Skipped

| Not done | Why |
|---|---|
| RT body encoding, and vector classes 3–5 | The step 4 bench chooses between nanopb and the fixed-layout candidate. `frame.hpp` carries an opaque body, and `radio_aead_v1.json` says in so many words that its body bytes are filler and not an `rt` layout |
| `ctl` fragmentation, ARQ, `ObjectManifest`, staging | Not G1. The `ctl` plane appears here only as a `plane` value and a set of frames in the AEAD vectors |
| Permission enforcement, and vector class 9 | Invariant 6 / D-048 — a Gauge refused a Hub mutation — is `MVP-PLAN.md` step 7. Pulling it into G1 would be inventing the authority model early. The seam is `CommandClass` plus the caller's own permission check, documented in `boot_identity/README.md` |
| Administrator/device-management envelopes (classes 10–11), provisioning bootstrap (class 12) | V1, per the G1 staging table |
| `link_espnow` | The components above are written against `link` and were exercised on the host. Nothing here needs a radio to be tested, which is the point |
| Generating the vector files from a committed tool | `tools/` belongs to the schema work package and another agent was working in it concurrently. The generator was a scratch script; the JSON is committed and the C++ reads it, so the corpus is reproducible by inspection even though the script is not in the tree. Worth folding into `tools/gen_schema.py` or a sibling later |
| Updating the *Components today* table in `lib_firmware/README.md`, and `schema/README.md` | Outside the paths this work package owns. Both are now stale — see *Problems*, item 7 |

### Unverified

- **Every ESP-IDF half.** The `if(ESP_PLATFORM) idf_component_register(...) return()` block in
  all six new `CMakeLists.txt` files has never been parsed by ESP-IDF, because ESP-IDF is not
  installed here. The `REQUIRES` lists (`crypto`, `link`) are written to the documented API and
  are unverified. `components/vectors` registers with **no sources** so it contributes nothing
  to a target build; that is also unverified.
- **Anything on hardware.** No board has run a byte of this. The two-board bench in step 4 is
  where the wire format is proved between two real endpoints; G1 proves it against itself and
  against committed vectors, which is a different and weaker claim.
- **Memory and timing on the target.** `ReplayTable` is a fixed 256 windows — about 4 KB of
  static state — and `CommandTarget` holds a fixed 16-entry cache. Both are sized from the
  address space and the command model, not measured. The AEAD cost per frame at 50 Hz has not
  been measured on an S3; `PROTOCOL-BENCH.md` is where that number comes from.
- **The portable backend's side-channel behaviour.** Constant time where it matters
  (`constant_time_equal`, and the tag comparison inside `aead_open`), but nothing has been
  analysed for power or timing leakage, and no third party has reviewed it.
- **CI**, as above. No run has happened on this repository, ever.

### Problems

Defects and gaps found in the specifications while implementing them. None was resolved
unilaterally in `docs/`.

1. **`14-wire-format.md` freezes the offsets of `major` and `minor` but never states their
   current values.** The document is emphatic that these two bytes decide compatibility before
   anything else is parsed, and then does not say what this protocol's numbers are. The only
   place in the repository that names one is `rollout/MVP.md`'s candidate `TelemetryFrame`
   (`protocol_major = 1`), which is a message field in an encoding that may not even be
   selected. This build uses **major 1, minor 0**, recorded in
   `wire/include/obduck/wire/net_header.hpp`. The normative document should state the pair, and
   state where a minor bump is recorded.

2. **"whenever `counter` would exceed `0xFFFF0000`" is ambiguous by one.** Implemented as
   `0xFFFF0000` being the largest *issuable* counter, so the epoch rolls when the next value
   would be `0xFFFF0001`. The other reading makes `0xFFFEFFFF` the last. It changes one nonce
   out of four billion and nothing about safety, but two implementations that disagree produce
   different frames at the boundary and the vector would catch it as a failure with no stated
   right answer. Worth one clarifying word.

3. **The replay rule does not say what a *higher* epoch does.** It states "Lower epoch →
   reject. Same epoch, counter already seen or below the window → reject" and stops. A higher
   epoch is implemented as accept-and-restart-the-window, which is the only reading consistent
   with an epoch changing on every sender boot — but it is an inference, and it is the case
   that lets a rebooted Hub be heard again, so it deserves a sentence.

4. **`GetStatus` with a wrong *non-zero* boot nonce is unspecified.** The document grants
   `GetStatus` the all-zero wildcard "when the caller does not yet know the current value" and
   says nothing about a caller that thinks it knows and is wrong. Implemented as
   `REJECT_STALE_BOOT_NONCE` — fail closed, and the condition is worth surfacing. A reading that
   accepts it is defensible too, since `GetStatus` is non-mutating.

5. **`boot_nonce` is public within the project by construction, and the document does not say
   so.** It is published in `StatusBeacon`, which is group-authenticated under the broadcast key
   that every enrolled device holds. So every enrolled device learns the current value
   immediately. That is fine for its actual job — it is a *freshness* token, not a secret — but
   the wording "command-target identity" reads like a credential, and a later reader could
   easily treat possession of it as evidence of anything. One sentence saying it is deliberately
   not secret would close that off.

6. **Vector class 8 asks for something a JSON vector cannot express.** It requires "candidate
   MAC binding to receive metadata rather than an untrusted body field" — but the whole point is
   that the MAC is *not in the body*, so there are no bytes to put in a vector file. It is
   addressed structurally instead: `ProjectBeacon` has no MAC member, and `beacon_test` covers
   the binding rules including the insider case. `radio_beacon_v1.json` records the requirement
   in its `semantics` list so it is not silently dropped. The class-8 wording should say this is
   a code-level property.

7. **Two READMEs are now stale and are outside this package's paths.**
   `lib_firmware/README.md` § *Components today* lists only `link` and `link_loopback`; there are
   now eight components. `schema/README.md` describes the vector corpus without the four radio
   files. Both are one-paragraph edits for whoever owns them.

8. **`espnow_channel` in `ProjectBeacon` cannot fail in the way the table implies.** It is
   described as a "sanity check; receiver is already on this channel" — and a receiver on
   channel *N* can only receive a beacon on channel *N*, so a mismatch means the sender wrote
   the wrong number, not that the receiver is on the wrong channel. Implemented as
   `WRONG_CHANNEL`, evaluated last so it can never pre-empt the identity checks. Harmless, but
   the field buys less than its description suggests.

9. **`14-wire-format.md` § *Test vectors* numbers class 7 as pair-root KDF while `MVP-PLAN.md`
   writes the G1 set as "1, 2, and 6–8".** Those agree — 1, 2, 6, 7, 8 — but only if the reader
   notices that the already-committed KDF vector is the 7. `MVP-PLAN.md` says so elsewhere
   ("The current KDF vector is the first of that corpus"), so this is a readability note, not a
   contradiction. Recorded because the first thing this work package had to do was confirm it.

<!-- END:g1-radio -->

<!-- SECTION:g2-usb -->
## G2 — USB product protocol — 2026-09-20 *(subset implemented and passing; gate not closed)*

The frozen protocol in [`../docs/17-mvp-usb-protocol.md`](../docs/17-mvp-usb-protocol.md) now
exists in both product-USB endpoints: `lib_firmware/components/usb_protocol` and
`app_console/src/protocol`. Both run the same committed vector corpus, both fuzz, and the
D-048 authority boundary is enforced and tested. Everything below was executed on this
machine.

### Done

| Artifact | What it is |
|---|---|
| [`../schema/usb.proto`](../schema/usb.proto) + [`.options`](../schema/usb.options) | The G2 payloads and the frozen `UsbMessageType` registry. Imports `control.proto` for `StatusCode`, `CanMode`, `DeviceRole` and `StatusReport` rather than redefining them |
| `../lib_firmware/components/usb_protocol/` | Framing, bounded protobuf codec, G2 messages, dispatcher, telemetry publisher. 59 host tests in five executables |
| `../app_console/src/protocol/` | The same protocol as the Console client: framing, codec, messages, authority guard, telemetry sink, `UsbClient`. 145 tests |
| `../schema/testvectors/usb_framing_cases_v1.json` | 7 complete records: the specification's own vector, empty payload, embedded zeros, 256 zero bytes, the 254-byte COBS run boundary, the 2048-byte maximum, and an event |
| `../schema/testvectors/usb_framing_failures_v1.json` | 17 failure streams plus a resynchronisation case, each naming the **first** failing check |
| `../schema/testvectors/usb_messages_v1.json` | 22 payload vectors encoded by `protoc`, 1 tolerance case, 8 rejection cases |
| `../schema/testvectors/usb_authority_v1.json` | The frozen registry with its per-type properties, the status/detail code tables, and 11 dispatcher outcomes |

**Commands, and what they actually printed.**

```
$ python3 tools/check_proto_options.py
check_proto_options: OK - control.proto: 63 field(s), 22 bounded, accepted by libprotoc 29.0
check_proto_options: OK - usb.proto: 92 field(s), 28 bounded, accepted by libprotoc 29.0

$ make host-test
12/16 Test #12: usb_framing_test .................   Passed    0.02 sec
13/16 Test #13: usb_messages_test ................   Passed    0.05 sec
14/16 Test #14: usb_dispatcher_test ..............   Passed    0.03 sec
15/16 Test #15: usb_telemetry_test ...............   Passed    0.05 sec
16/16 Test #16: usb_fuzz_test ....................   Passed   11.37 sec
100% tests passed, 0 tests failed out of 16

$ npm test        # in app_console
Test Files  9 passed (9)
     Tests  193 passed (193)      # 48 pre-existing plus 145 from src/protocol

$ npm run lint && npm run typecheck
(clean)

$ make ci
exit 0, with the ESP-IDF firmware job reporting SKIPPED
```

Per executable: `usb_framing_test` 15, `usb_messages_test` 9, `usb_dispatcher_test` 22,
`usb_telemetry_test` 7, `usb_fuzz_test` 6. On the Console: `framing.test.ts` 45,
`messages.test.ts` 38, `authority.test.ts` 37, `usb_client.test.ts` 18, `fuzz.test.ts` 4,
`vector_corpus.test.ts` 3.

**The vector corpus is shared, and both endpoints execute all of it.** The framing bytes were
produced by an independent implementation of the specification; the protobuf bytes were
produced by `protoc --encode`, never by either endpoint. Each payload case is checked in both
directions — protoc's bytes must decode into the named fields *and* the decoded message must
re-encode to protoc's bytes exactly, because round-tripping alone passes for a codec that is
consistently wrong. Every case carries its `protoc_text`, so any value can be reproduced with
one `protoc` command. The corpus's own presence and size are asserted, so a file that shrank
to nothing could not make the loops vacuous.

**Validation order is implemented as an order, and tested as one.** Decoded length, magic,
supported major, flags/request-ID, declared payload length, maximum length, CRC. A record that
fails several checks reports the earliest, which is what stops a peer speaking a different
protocol from being reported as a cable fault. Three tests drive this directly, including
bad-magic-plus-bad-flags-plus-bad-CRC and unsupported-major-plus-bad-flags.

**Nothing in the firmware parse path allocates.** `usb_fuzz_test` replaces global
`operator new` and requires a count of **zero** across 200 000 hostile streams and 120 000
random payloads. The counter is itself tested — a deliberate `new int` inside the guard must
register — because a zero-allocation claim measured by a counter that never fires is worthless.
The Console's reader holds two fixed buffers and the fuzzer asserts their combined byte length
is unchanged after the run.

**The fuzzers feed hostile input, not valid input.** Nine mutation classes: bit flips,
truncation, a delimiter injected mid-record, every delimiter stripped, a lying COBS code byte,
appended noise, head splicing, a 2 000-byte run that never delimits, and uniform noise up to
4 200 bytes. Seeded from the committed vectors with a deterministic PRNG so a failure
reproduces from its seed. Both fuzzers assert the generator actually produced accepts *and*
rejects, so a mutation set that silently degraded to "always rejected" would fail. The
firmware fuzzer additionally builds and passes clean under sanitizers:

```
clang++ -std=c++17 -g -O1 -fsanitize=address,undefined -Ilib_firmware/components/usb_protocol/include -Ilib_firmware/components/vectors/include -Ilib_firmware/host/test_support -Ilib_firmware/components/usb_protocol/test -DOBDUCK_TESTVECTORS_DIR='"<repo>/schema/testvectors"' lib_firmware/components/usb_protocol/src/*.cpp lib_firmware/components/vectors/src/*.cpp lib_firmware/host/test_support/obduck_test_main.cpp lib_firmware/components/usb_protocol/test/usb_fuzz_test.cpp -o usb_fuzz_asan
6 run, 0 failed
```

**The D-048 boundary is enforced before a payload is parsed and before any state is touched.**
A dispatcher constructed for a radio transport refuses `SetCanMode`, `SetDiagnosticPoller`,
`ExecuteCommand` and the whole provisioning family with `PERMISSION_DENIED`; an authenticated
Gauge is refused every Hub mutation on *either* transport. `transport_authenticated` is
deliberately not an input to that decision — in the Console the function does not even take
the argument. Beyond the 11 corpus checks there is a sweep over every type the registry marks
as mutating, so a type added later cannot quietly become reachable from a Gauge, and a
20 000-iteration flood test asserts every single answer was `PERMISSION_DENIED` and that no
state moved.

**Telemetry backpressure is tested as a property of acquisition, not of a queue.** The same
10 000 acquisitions are run under a reader that keeps up, one that reads every hundredth
event, and one that never reads; the acquisition count is identical in all three and
`delivered + dropped + pending == published` holds. The publisher holds one slot, so a stalled
Console costs constant memory and constant producer time; `publish()` returns `void` and has no
failure path, so there is no way for backpressure to reach the sampling side at all. The
Console mirrors it: 100 events with no render produce 99 coalesced and the next event is
sequence 100, and the device's own `dropped_since_last` is tracked separately from the
Console's coalescing — they mean different things and an operator needs both.

**The transaction is implemented end to end and every failure in the specification is tested:**
begin/chunk/status/commit, duplicate chunk accepted idempotently with `next_offset` unchanged,
conflicting overlap refused `INTEGRITY_FAILED`, non-contiguous chunk refused, wrong target,
unsupported bundle format, rollback revision, oversized bundle, a second transaction refused
`BUSY` without explicit `replace_pending`, abort that clears only its own staging, a commit
whose staged bytes do not match the manifest, a commit naming a different hash, an incomplete
bundle, cable removal mid-transfer followed by resume, and duplicate commit answering
`already_active`. After every failure the test asserts the active project revision and project
id are unchanged (invariant 14).

**Both test suites were proved able to fail.** Nine deliberate breaks, each applied, observed,
and reverted; nothing from them is in the repository.

| Break | Caught by |
|---|---|
| CRC initial value `0xffff` → `0x0000` | 6 of 15 firmware framing tests, 17 of 45 Console framing tests |
| CRC checked before magic | 3 firmware tests, including the ordering test by name |
| `transport_authenticated` allowed to excuse a Gauge mutation | 2 firmware dispatcher tests, 4 Console authority tests |
| One `new uint8_t[]` added to the record parse path | the firmware allocation assertion |
| Telemetry publisher made to queue instead of drop | 5 firmware telemetry tests |
| Console telemetry sink made to keep the first event | 2 Console client tests |
| Console `read_bytes` made to truncate at the bound | 2 Console message tests |

### Gate status — **G2 is not closed**

The executable criteria in `MVP-PLAN.md` § Gate G2 *Exit* are met on the host:

- the G2 subset of `17-mvp-usb-protocol.md` passes in firmware C/C++ **and** Console
  TypeScript, against one shared corpus;
- parser fuzzing passes, with zero allocation and clean under ASan/UBSan;
- telemetry backpressure does not block acquisition, measured rather than asserted;
- dispatcher tests prove `SetCanMode` and `SetDiagnosticPoller` cannot be reached over radio.

Two things stop it closing, and neither is code in this work package.

1. **`MVP-PLAN.md` says G2 "closes after step 5 supplies the real telemetry source."** Steps 3
   to 5 have not happened. Every telemetry test here runs against a synthetic publisher and the
   dictionary identity is the placeholder `signals.yaml` hash, which changes the moment a real
   capture lands.
2. **No ESP-IDF, so no firmware target has ever compiled this component.** The host half of
   `components/usb_protocol/CMakeLists.txt` runs; the `idf_component_register(...)` half has
   never been parsed by ESP-IDF. Nothing here should be read as "works on hardware".

### Decisions needed

1. **Detail codes need a home.** The specification freezes the eleven top-level status codes
   and says a response preamble carries `detail_code`, but never enumerates or scopes them. Two
   endpoints cannot produce an actionable refusal without agreeing, so a 23-value registry was
   defined and pinned in `usb_authority_v1.json`, which both endpoints test against. It needs a
   `D-nnn` or a section in `17-mvp-usb-protocol.md`; it should not stay an implementation
   detail that happens to match.
   **Partly closed since.** R3 found that only the Console checked its registry against the
   corpus; the firmware now checks its enum in both directions. The registry grew to 25 values,
   and D-068 records the two R3 appended, 23 and 24, and why. The registry as a whole still has
   no section in `17-mvp-usb-protocol.md`.
2. **`TelemetryEvent` width was chosen at 32 and needs confirming.** The specification does not
   bound it. 32 is the widest topic any dictionary may legally contain
   (`tools/gen_schema.py` hard-fails above that) and *not* the nanopb RT candidate's 16: a USB
   event is a Console view over a reliable link and is not bound by the 250-byte ESP-NOW
   budget that produced 16. The widest event in the corpus, at 32 signals and 8 groups,
   encodes to 500 bytes, well inside the 2048-byte cap. This is adjacent to the open RT
   topic-width question already recorded under *Cross-cutting issues*, and step 4 should close
   both together.
3. **Is the provisioning family local-USB-only?** The specification says so outright for
   `SetCanMode`, `SetDiagnosticPoller` and `ExecuteCommand`, and says MVP "authorizes secret
   provisioning through direct physical USB possession", but never states the provisioning
   types as a local-only surface. Both endpoints treat them as local-only, on the grounds that
   V1 wireless provisioning is a separate protocol in `16-v1-wireless-provisioning.md` rather
   than a radio alias of these types. Confirm it or say the opposite; it is a safety surface
   either way.
4. ~~**nanopb and ts-proto were not adopted, and the integration method is still open.**~~
   **Closed for the firmware, open for the Console.** At the time of this entry both endpoints
   used a small bounded hand-written codec whose output was checked byte for byte against
   `protoc --encode`, and the integration question was left out of a protocol gate on purpose.
   D-059 then vendored the runtime and D-065 recorded how the generator is obtained, and the
   firmware's swap was carried out in `2430012` as predicted: mechanical, against the same
   vectors. The Console's followed it. Neither endpoint has a hand-written codec now. See
   *Corrective packages R1, R4 and R5* below.

### Skipped

| Not built | Why |
|---|---|
| `ExecuteCommand` (0x0050) payloads | Step 7. D-052 stages conformance by the feature that consumes it. The type is in the registry, is marked local-USB-only, and the dispatcher answers `UNSUPPORTED` for it |
| `ListLogs`/`OpenLog`/`ReadLogChunk`/`CloseLog` (0x0030–0x0033) | Step 8, same reason |
| `IdentifyGauge` (0x0023) | It sits in the telemetry block by number but is not telemetry, and the G2 list in `17-mvp-usb-protocol.md` does not name it. Registered and answered `UNSUPPORTED`; it belongs with the step-6 wizard that has a button for it |
| `GetCanMode`/`SetCanMode`/`SetDiagnosticPoller` payloads | Not in the G2 families. The *authority* around them is implemented and tested, which is what the gate asks for |
| Provisioning UI, project model, serial I/O | Step 6. `UsbClient` owns no I/O by design |
| A radio transport for this protocol | G1 owns the radio. `TransportOrigin::RADIO` exists so the refusal can be tested, not because anything routes product records over ESP-NOW |
| Generated nanopb/ts-proto code | See *Decisions needed* 4. Since superseded: both endpoints encode with generated code, the firmware from `2430012` and the Console in the commit after it |

### Unverified

- **Everything requiring ESP-IDF.** `components/usb_protocol/CMakeLists.txt`'s
  `idf_component_register` branch has never been parsed. The component depends on nothing, so
  it should compile for `esp32s3`, but "should" is the whole point of this list.
- **Anything on real hardware.** No ESP32-S3 has been attached. The Hub's two CDC interfaces,
  the `Hello` probe that distinguishes them, and the 2048-byte record over a real CDC endpoint
  are all untested against a device.
- **Staging metadata across a reboot.** The specification says MVP staging "persists until
  commit, `AbortProvision`, or an explicitly confirmed `BeginProvision`". The `StagingStore`
  seam covers the staged *bytes*; the transaction id, manifest and `next_offset` live in the
  dispatcher and are lost if the object is destroyed. Disconnect and reconnect — which is what
  the Console's resume path exercises — is tested and works, because `connection_reset()`
  deliberately preserves staging. Surviving a power cycle needs a flash-backed implementation
  of that interface plus its metadata, and that is firmware storage work, not protocol work.
  *Done 2026-11-08: see the R3 device-half section.*
  What *is* guaranteed either way, and is tested: the active configuration never changes before
  a successful commit.
- **The digest is a stand-in in tests.** `Digest` is an injected interface; the host tests
  supply a deterministic 32-byte function, not SHA-256. What is under test is that a commit
  whose whole-object digest does not match the manifest is refused and changes nothing.
  Production must inject the real SHA-256 — and when `components/crypto` exposes one, this is
  where it plugs in.
- **The 64-bit fields in the Console decoder top out at 2^53.** A varint above
  `Number.MAX_SAFE_INTEGER` is a decode failure rather than a silently rounded number. Every
  `uint64` in `usb.proto` is a byte count or a monotonic microsecond count and stays far below
  that, but the two endpoints do not have identical numeric ranges and that is worth knowing
  before somebody adds a 64-bit identifier.

### Problems

Found in the documents and the tooling, not worked around silently.

1. **`tools/tests/test_generator.py` fails, and it is not a G2 defect alone.**
   `python3 tools/run_tests.py` reports `108 passed, 1 failed`:
   `test_one_edit_regenerates_c_typescript_and_vectors` asserts that *every* file in
   `schema/testvectors/` changes when `signals.yaml` changes, with a hard-coded allowlist of
   two files that are known not to. Five radio vectors and four USB vectors have since landed,
   none of which `gen_schema.py` generates. The test fails on `radio_nonce_v1.json` first and
   would fail on the USB files next. **The fix is to invert the rule**: assert that the vectors
   the generator writes (`sigdict_identity_v1.json`, `signal_decode_v1.json`) changed and that
   every other committed vector is byte-identical. That is strictly stronger and needs no
   allowlist maintenance. Not fixed here: `tools/` is outside this work package's paths.
   **`make ci` does not run `run_tests.py`, so CI is green while this is red** — which is
   exactly how a test like this stays broken.

2. **The specification requires interface descriptors the Console cannot read on its primary
   host OS.** `17-mvp-usb-protocol.md` § Scope and authority: "Interface descriptors must name
   the functions so the Console does not guess from serial-port order." On macOS
   `node-serialport` exposes no `pnpId`, so no interface number and no interface name reach the
   Console and the Hub's two CDC interfaces are indistinguishable before one is opened. The
   requirement is right for Linux, Windows and anyone with a USB inspector, and the descriptors
   should still be named — but the document states it as though it works everywhere, and it
   does not. The Console identifies an interface by opening it and sending `Hello`, built on the
   grouping and probe order in `app_console/src/serial/`. The W0 Console package found the
   enumeration limitation first; this records the consequence for the protocol document. **The
   sentence should say that descriptor naming is required of the device and that the Console
   identifies an interface by probing, because a host OS may expose neither.**

3. **The ordered validation and the unsupported-major reply contradict each other if read
   literally.** § Record framing says the receiver "validates, in order: decoded length at
   least 18, magic, supported major, flags/request-ID relationship, declared payload length,
   maximum length, and CRC", and § Version behavior says that under an unsupported major the
   device replies "if and only if the record is a structurally valid `Hello` request with a
   valid CRC". An implementation that returns at the supported-major check — which is what "in
   order" reads as — never learns whether the CRC is valid and so can never send that reply.
   Both endpoints resolve it by recording the *first* failure and continuing to validate, so
   the reported error is still `UNSUPPORTED_MAJOR` while the later checks have run. **The
   document should say that the ordering governs which failure is reported, not where
   validation stops.**

4. **The maximum-length check is unreachable through a conforming receiver.** Check 6
   (`payload_length` above 2048) can only fire when check 5 passed, which requires the record to
   be at least 2067 bytes — and a receiver whose buffers are sized from the frozen 2075/2066
   limits, as the same section requires, can never hold one. It is implemented and tested by
   calling the validator directly, and the vector is marked `validate_only`. Not a defect, but
   an implementer will look for a way to reach it and there is not one; the document could say
   so.

5. **`GetProvisionStatus` takes a transaction id and the specification does not say what to
   answer when it names a transaction that is not staged.** § Transaction sequence step 4 says
   it "returns the manifest hash and `next_offset`", and step 4's purpose is for the Console to
   discover that its transaction is *not* the staged one. Echoing the request would defeat that,
   so both endpoints report the staged transaction's identity regardless of what was asked, with
   `transaction_active: false` when staging is clean. Worth stating explicitly.

6. **`docs/17-mvp-usb-protocol.md` never bounds `TelemetryEvent`,** which is the one G2 message
   whose size is not derivable from the document. See *Decisions needed* 2.

7. **`make ci` still does not run `check_proto_options.py`.** It is the only thing that proves
   every `bytes`, `string` and repeated field in `usb.proto` is bounded, which is the property
   that keeps decoding allocation-free in firmware. It is one line in
   `tools/ci/schema_validate.sh`, it was already raised by the step-2 work package, and
   `usb.proto` makes it more consequential than it was.

8. **The firmware fuzzer adds about 11 seconds to `make host-test`,** which is most of the
   suite's 12-second runtime. It is worth it — it is the thing that would catch an allocation
   or an out-of-bounds read — but if CI time becomes a problem the iteration counts are the
   knob, and lowering them should be a deliberate choice rather than a quiet edit. A
   sanitizer build is not a CTest target for the same reason; the command is above and belongs
   in a nightly job rather than every push.

9. **`components/usb_protocol`'s host tests depend on `components/vectors`,** which the G1 work
   package added and registered in `lib_firmware/CMakeLists.txt` while this was in progress.
   That is the right dependency — the alternative is a second JSON reader — but it means the USB
   tests stop building if that component is renamed or restructured.

<!-- END:g2-usb -->

<!-- SECTION:console-node22 -->
## D-058 applied — Console on Node 22 and Electron 41 — 2026-09-20

The bump `versions.json` recorded as OUTSTANDING is now in `app_console/package.json`. Node
22.23.2 (npm 10.9.8) was installed with `nvm install 22.23.2` — the exact pin, not `nvm
install 22` — and everything below ran on it.

| Field | Was | Now |
|---|---|---|
| `engines.node` | `^20.19.0 \|\| ^22.12.0 \|\| >=24` | `^22.12.0 \|\| >=24` |
| `electron` | `39.8.10` | `41.10.7` |
| `vitest` | `4.1.11` | `5.0.1` |

`package-lock.json` was regenerated from a deleted `node_modules` and lockfile, and `npm ci`
reinstalls from it cleanly. The tree shrank from 235 packages to 176.

### The advisory is cleared, not suppressed

| | `npm audit --audit-level=high` |
|---|---|
| Before | **2 high**, exit 1 — `extract-zip *` via `electron`, both advisories `GHSA-jmr9-qjv8-65gv` and `GHSA-7pqw-9j4j-h8q3`. npm's only offer was `--force` down to `electron@0.4.1` |
| After | **0 vulnerabilities**, exit 0 — and `npm audit` with no threshold at all also reports 0 |

Electron 41 depends on `@electron-internal/extract-zip` rather than the published
`extract-zip`, which is what removes the transitive path. The threshold was not lowered and no
`overrides` entry was added.

### Verification

| Command | Result |
|---|---|
| `npm ci` | clean, 176 packages, ~5 s, **no native rebuild step** |
| `npm run build` | clean |
| `npm run typecheck` | clean, sources and tests |
| `npm run lint` | clean |
| `npm test` | **193 passed in 9 files** on vitest 5.0.1. No test, config or source change was needed |
| `npm run verify:host` | **1 check FAILED** — the `safeStorage` check. See below |

Both gates were proved able to fail before being trusted. Changing `MAX_PAYLOAD_SIZE` from
2048 to 2047 in `src/protocol/usb_constants.ts` turned 3 tests red and exited 1; a
deliberately camelCase scratch file made `npm run lint` report the naming-convention rule and
exit 1. Both were reverted, and the constants file was checksummed before and after to prove
it came back byte-identical.

### The `verify:host` failure is a Keychain authorization, not an Electron 41 defect

`safeStorage` reported no protected backend, with
`keychain_password_mac.mm:149 Keychain lookup failed: ... userCanceledErr (-128)`. The other
three checks passed on Electron 41: serial enumeration found the same 2 ports in 2 device
groups, and the window started with the preload bridge crossing context isolation and IPC
completing.

Isolated by A/B on the same machine, the same `dist/`, and minutes apart: **Electron 39.8.10
passes the identical check; Electron 41.10.7 fails only this one.** The cause is that the
prebuilt Electron binary is ad-hoc (linker) signed with no designated requirement, so the
`Electron Safe Storage` login-keychain item — created 07:43Z today by the Electron 39 run —
authorizes that binary's code hash alone. Chromium's line 149 is the branch taken when the
item *is* found and access is refused; had it been absent, a new one would have been created
silently. The Console's backend is behaving correctly by refusing rather than degrading.

**This needs a human and was not done here:** clearing the stale `Electron Safe Storage` item
from the login keychain lets Electron 41 create one it owns. Deleting a keychain item is the
user's call, so `verify:host` is red until someone makes it. The trap is now documented in
[`../app_console/README.md`](../app_console/README.md) § *Protected secret store*, because it
will recur on every Electron upgrade until V1 ships a signed application.

### `node-serialport` needed no rebuild

The reason it was chosen. `@serialport/bindings-cpp@13.0.0` declares `napi_versions: [8]`;
`npm ci` ran no `node-gyp` step and left no `build/` directory, and the same
`prebuilds/darwin-x64+arm64/` binary enumerated ports inside both Electron majors — while
Electron's in-process Node moved from 22.22.1 to 24.18.0. A two-major Electron bump is exactly
the event that would have exposed an ABI-bound module, and nothing had to be reinstalled.

### Left alone deliberately

- `versions.json` — already correct; both its `node` and `electron` notes still say
  `OUTSTANDING (later code pass)` about the `package.json` bump, which is now stale prose in a
  file this work package does not own.
- `eslint@9.39.5` now installs with a `no longer supported` deprecation warning. Out of D-058's
  scope, and the README pins ESLint to 9.x because that is the major typescript-eslint 8
  supports, so moving it is a separate decision.
- `app_console/README.md` § *What exists now* still calls `src/protocol/` "Reserved and empty".
  The G2 work package filled it; correcting that table belongs to whoever owns that entry.

<!-- END:console-node22 -->

<!-- SECTION:g1-d053-d055 -->
## G1 follow-up — D-053, D-054 and D-055 applied to the radio code — 2026-09-20

Three recorded decisions landed against `lib_firmware/components/wire/`. `docs/14-wire-format.md`
was already rewritten to match them; this entry is the code catching up. Everything claimed
here was built and run on this machine, with ESP-IDF v5.5.5 now installed, so the firmware
compile below is real rather than written-but-unverified.

### Done

**D-055 — `present` narrows from `u32` to `u16`; a topic carries at most 16 slots.**

The RT body encoding did not exist to narrow. The G1 entry above records it as deliberately
skipped, because step 4's bench has not chosen between nanopb and the fixed layout, and
`frame.hpp` carries an opaque body. But D-055's arithmetic is a claim about produced bytes —
105 for a single-group 16-signal frame, 113 for three groups carrying the same 16 — and no
code in the repository produced either number. So the fixed-layout body codec was written:

| File | What it is |
|---|---|
| `components/wire/include/obduck/wire/rt.hpp` | Body header, acquisition group, the 16-slot `present` bitmap, encode and an in-place reader |
| `components/wire/src/rt.cpp` | Implementation |
| `components/wire/test/wire_rt_test.cpp` | 13 cases, byte-exact |

`MAX_SLOTS_PER_TOPIC` is 16 and a `static_assert` ties it to the width of the bitmap field,
so the two cannot drift: widening one without the other stops the build rather than producing
a frame nobody can decode. Every loop over slots is bounded by that constant rather than by
the storage type of the bitmap, which is the specific way a narrowing like this leaves a
stale 32 behind.

The sizes the document states are asserted against bytes the encoder actually produced,
through a real `protect_frame()` rather than by repeating the arithmetic:

```
one group,    16 signals: body=77  frame=105
three groups, 16 signals: body=85  frame=113
```

**No committed vector file was added for this layout.** Vector class 3 is *selected* RT
encode/decode, and committing one before the bench runs would freeze its output. The
byte-exact expectations live in the host test instead, and that choice is written into
`components/wire/README.md` so the next reader does not have to infer it.

**D-053 — protocol major 1, minor 0; a differing minor is accepted in either direction.**

The values were already right. The *rule* had one executable case — a single header parsed
with minor 9 — which a build with a minor ceiling would pass by accident. It now has four:

- `this_build_speaks_the_major_and_minor_the_decision_log_froze` — the literal `0xA7`, `1`, `0`.
- `every_minor_value_is_accepted_in_either_direction` — all 256 minors through
  `check_version_prefix()` and `parse_net_header()`, each `OK`, with the rest of the header
  parsed exactly as it would be for our own minor.
- `no_minor_value_rescues_a_differing_major` — all 255 × 256 (major, minor) pairs with a
  differing major, each `INCOMPATIBLE_MAJOR`.
- `a_frame_from_a_higher_minor_opens_and_delivers_its_body` — end to end through
  `open_frame()` for all 256 minors. The minor byte is inside the AAD, so this also proves a
  frame authenticates with a minor the receiver has never seen; a receiver that normalised
  the header before authenticating would fail the tag instead.

A fifth, `a_frame_from_a_differing_major_is_refused_before_any_crypto_runs`, rewrites the
major *after* sealing so the tag is valid for the original bytes. An implementation that
authenticated first would answer `AUTH_FAILED` and hide the real reason.

"Ignore unrecognised fields" also reaches the RT reader: bytes after the last declared group
are reported by `trailing_bytes()` rather than refused, because that is where a
backward-compatible addition within major 1 lands.

**D-054 — a higher epoch is accepted and resets the replay window.**

`ReplayWindow` already did the right thing; G1 flagged it as an inference and asked for a
sentence in the normative document, which D-054 supplied. What was missing was the vector
data. `schema/testvectors/radio_replay_v1.json` gains three rules and five sequences —
11 sequences / 51 steps becomes 16 / 79:

| Sequence | What it pins |
|---|---|
| `an_epoch_advance_clears_the_bitmap_so_old_counters_are_new_again` | A counter rejected as a duplicate under epoch 5 is accepted under epoch 6, and the ordinary rules resume immediately |
| `the_epoch_may_advance_by_any_distance_with_no_bound` | A 65534-epoch jump is accepted |
| `the_first_frame_of_a_higher_epoch_is_accepted_with_no_re_proof_first` | The first frame at the new epoch carries data, and the fresh window is a whole window and not an unbounded memory |
| `a_counter_the_old_window_could_not_represent_is_accepted_after_the_advance` | `REJECT_BELOW_WINDOW` under the old epoch, `ACCEPT` under the new one — the frame a Hub sends first after a power cycle |
| `one_sender_advancing_its_epoch_does_not_disturb_another` | The reset is per `src` |

Five host cases go with them, including
`an_epoch_advance_that_fails_to_authenticate_never_reaches_the_window`: a forged frame
claiming epoch 60000 under a foreign key, opened and rejected, with the window proven
unmoved. That condition — "accepted **if it authenticates**" — is the entire defence against
the residual risk D-054 names, and the component keeps `check()` and `check_and_update()`
separate precisely so the ordering is the caller's to get right.

`the_committed_corpus_still_carries_the_epoch_advance_cases` walks the vector file and
requires an advance, an unbounded one, and a counter reused under the new epoch to be
present, so a corpus that quietly lost them fails rather than passing with nothing to say.

### Commands actually run

```
make host-test
```

`100% tests passed, 0 tests failed out of 18`, from a clean `build/host`. The suite is now
18 executables and 204 cases, up from 16 and 174; this work package adds `wire_rt_test` and
23 cases (`wire_header_test` 10 -> 13, `wire_replay_test` 10 -> 15, `wire_frame_test`
10 -> 12, `wire_rt_test` 13). The remaining executable and 7 cases are the concurrent nanopb
work package. The build is `-Wall -Wextra -Wpedantic -Werror` and is clean.

```
. /Users/vazkus/esp/esp-idf/export.sh
make firmware-build
```

ESP-IDF v5.5.5, target `esp32s3`, both `fw_hub` and `fw_gauge`. **This does not compile
`wire`.** Both applications set `COMPONENTS main crypto` and their `main` requires only
`link`, so `wire`, `beacon`, `boot_identity`, `usb_protocol` and `nanopb` are outside the
dependency closure: their `CMakeLists.txt` is evaluated during ESP-IDF's requirements pass,
and then nothing in them is compiled. `find build/fw_hub build/fw_gauge -name 'rt.cpp.obj'`
returns nothing.

So `make firmware-build` passing is not evidence that this work package builds for the
target, and it was not treated as such. A throwaway ESP-IDF project was built instead, with
`EXTRA_COMPONENT_DIRS` pointing at symlinks to `link`, `crypto`, `wire`, `beacon` and
`boot_identity` only, and an `app_main` that encodes an RT body, protects a frame, parses it
back and runs a replay window — so the components are compiled *and* linked into an image
rather than merely compiled:

```
idf.py -C <scratch>/idfcheck -B <scratch>/idfcheck/build -DIDF_TARGET=esp32s3 build
obduck_wire_idf_check.bin binary size 0x28e40 bytes. Smallest app partition is 0x100000 bytes.
Project build complete.
```

Zero warnings from the xtensa GCC 14.2.0 toolchain. Nothing from that project is in the
repository — see *Needs attention* item 3 for the durable fix.

```
make schema-test
make console-test
```

Both unchanged by this work; neither reads `radio_*.json`.

**The suite was proved able to fail.** Eleven defects were introduced one at a time into the
*implementation* — never into a test — rebuilt and run:

| Defect | Caught |
|---|---|
| `present` widened back to a 32-slot bitmap | yes (build fails on the `static_assert`) |
| Group header sized as if `present` were still a `u32` | yes |
| `present` serialized big-endian | yes |
| Values written in descending slot order | yes |
| A group that runs off the end accepted instead of refused | yes |
| `t_us` truncated to 32 bits | yes |
| A higher minor refused instead of accepted | yes |
| A differing major excused when the minor matches | yes |
| A higher epoch rejected instead of accepted | yes |
| An epoch advance keeps the old counter bitmap | yes |
| A bound placed on how far the epoch may advance | yes |

11 introduced, 11 detected. Each file was restored by writing its original bytes back — which
moves the mtime forward, avoiding the stale-object trap the G1 entry describes — and every
restored file's SHA-256 was compared against its pre-injection value.

### Needs attention

**1. `tools/obduck_schema/model.py` still enforces the old 32-slot bound, and it is now
wrong.** Lines 20-24 read:

```python
# The RT fixed-layout candidate carries a u32 `present` bitmap, so a topic can
# never exceed 32 slots (docs/14-wire-format.md). The nanopb RT candidate caps a
# topic at 16 (rollout/MVP.md). The encoding is not selected until step 4, so a
# topic above the nanopb cap is a warning, and above the bitmap it is an error.
MAX_SLOTS_PER_TOPIC = 32
NANOPB_RT_SLOT_BUDGET = 16
```

D-055 settles exactly the disagreement that comment describes: 16 is the bound under either
candidate, so slot 16 and above must be an **error**, not a warning. Today `signals.yaml`
uses slots 0-7, so nothing is currently mis-validated — but the checker would accept a
dictionary the wire format cannot carry, and invariant 7 makes that unrepairable: slots are
append-only and never renumbered, so a dictionary grown past 16 cannot be fixed afterwards.
That is the trap D-055 exists to close, and it is still open on the schema side.

`tools/` belongs to the schema work package and was not touched here. The change is
`MAX_SLOTS_PER_TOPIC = 16`, deleting `NANOPB_RT_SLOT_BUDGET` and its warning path, and
rewording the comment to cite D-055.

**3. No ESP-IDF build compiles the shared components.** As above: `fw_hub/CMakeLists.txt` and
`fw_gauge/CMakeLists.txt` both set `COMPONENTS main crypto`, and `main` requires only `link`.
`crypto` is named explicitly, with a comment saying a device half no build ever compiles is
an assertion rather than a fact — the same argument applies to every other component, and
none of them is named. The result is that `make firmware-build` can stay green while `wire`,
`beacon`, `boot_identity`, `usb_protocol` or `nanopb` stop compiling for the target
entirely.

Two ways to fix it, and they are not equivalent:

- Add the components to `COMPONENTS` in both applications, as `crypto` already is. Cheapest,
  and it keeps `make firmware-build` meaning what a reader assumes it means.
- Or add a small ESP-IDF compile-check application under `fw_*/` whose `main` requires every
  shippable component, and build it in CI. Keeps the product images honest about what they
  actually link.

Either way it belongs to whoever owns `fw_hub/` and `fw_gauge/`; this work package owns
neither. Until then, "compiles for ESP-IDF" for anything outside `main`, `link` and `crypto`
has to be demonstrated the way it was demonstrated above, and repeated by hand every time.

**2. `usb_protocol`'s `MAX_TELEMETRY_SIGNALS = 32` needs a decision, not necessarily a
change.** `components/usb_protocol/include/obduck/usb_protocol/messages.hpp` caps a
`TelemetryEvent` at 32 signals, and `schema/usb.proto` negotiates the same value through
`SizeLimits.max_telemetry_signals`. That is the USB product protocol
(`docs/17-mvp-usb-protocol.md`), which states no 16-slot bound of its own, and a single
`TelemetryEvent` could legitimately aggregate more than one topic. So it is not obviously a
defect — but it is the other place in the tree that says 32 about telemetry, and whether the
two numbers are related should be answered rather than left to coincidence. That component
belongs to the G2 work package.

### Two red targets that are not this work package's

Both were confirmed to be independent of these changes and are recorded so the next person
does not spend the time again.

**`make schema-test` fails: 121 tests, 2 failures and 1 error.** All three are
`tools/tests/test_generator.py` walking `schema/generated/` and requiring every file there to
carry the `Generated by tools/gen_schema.py` preamble and to be pure ASCII. The newly
committed `control.pb.c`, `control.pb.h`, `usb.pb.c` and `usb.pb.h` come from
`tools/gen_nanopb.py` instead, carry nanopb's own preamble, and contain a non-ASCII byte.
Proved independent by reverting this work package's `radio_replay_v1.json` edit and running
`python3 tools/run_tests.py` again: identical `FAILED (failures=2, errors=1)`. The fix is in
`tools/`, which belongs to the schema work package — either those three assertions learn
about generated nanopb sources, or the nanopb outputs move out of `schema/generated/`.

**`make host-test` under GCC 14 fails to build `usb_messages_test`.** Five
`-Werror=dangling-reference` errors at `usb_messages_test.cpp` lines 152, 185, 215, 228 and
240; Apple clang 15 does not diagnose it. CI's `ubuntu-latest` leg uses GCC, so this will be
a red CI run the first time CI executes. It belongs to the G2 work package. Everything this
work package owns — all seven `wire`, `beacon` and `boot_identity` executables — builds
warning-free under `g++-14` and passes.

### Unverified

- **Anything on hardware.** `fw_hub` and `fw_gauge` now compile for `esp32s3`, which is more
  than G1 could claim, but no board has run a byte of this and the two-board bench has not
  happened.
- **The RT candidate itself.** `rt.hpp` implements the fixed-layout *candidate*. Step 4 may
  still select nanopb, in which case this codec becomes the fallback specification's
  reference implementation rather than the shipping one. Nothing here decides that, and the
  16-slot bound holds either way.
- **Cost on the target.** `RtGroup` is 68 bytes and a caller sizes its own array of them;
  nothing has been measured for stack or cycles on an S3.
- **CI**, as in the G1 entry. No workflow run has ever happened on this repository.

<!-- END:g1-d053-d055 -->

<!-- SECTION:schema-d056-d059-d061 -->
## Schema toolchain follow-up — D-061, D-059 and D-056 applied — 2026-09-20

Three recorded decisions landed against `schema/`, `tools/` and a new vendored component.
Everything below was run on this machine with ESP-IDF v5.5.5 installed.

### Done

**D-061 — slot 6 is `control_module_voltage_v`.** Renamed from `battery_v`, with the
description rewritten to say what PID `0x42` actually measures and that a true battery
voltage found later is a **new appended slot**. `provenance.yaml` and `diagnostics.yaml` no
longer call `0x42` a "stand-in for battery voltage"; both now frame the open question as
*whether it is good enough for a gauge*, which is the half D-061 leaves open.

**Rename, not tombstone — and why that is legitimate here.** Invariant 7 makes a name change
a rename requiring a tombstone, and the checker enforced it exactly as designed:

```
$ python3 tools/check_slots.py
check_slots: FAIL - invariant 7: slots are append-only
    slot 6: name changed from 'battery_v' to 'control_module_voltage_v'. ...

$ python3 tools/gen_schema.py --update-lock
gen_schema: slot registry violation (invariant 7):
    slot 6: name changed from 'battery_v' to 'control_module_voltage_v'. ...
    [exit 3]
```

`--update-lock` refusing to launder it is the important half. The registry was rebuilt only
after establishing that **no slot has ever been issued outside this working tree**:

```
$ git ls-files schema/ | wc -l
       0
$ git show HEAD:schema/slots.lock.json
fatal: path 'schema/slots.lock.json' exists on disk, but not in 'HEAD'
```

Nothing in `schema/` is committed. `slots.lock.json` has never been in a commit, which is
why `check_slots.py` has always printed *"registry history not compared (no committed
copy)"*. No device is provisioned, no run log exists, and no dictionary hash has been bound
into a `JoinAccept` or a log header. Invariant 7 protects consumers that bound to a hash, and
there are none. D-061 says the same thing in words: *"An accurate name costs nothing today."*

So this is a pre-release correction, not an invariant violation — but it is available
**once**. From the first commit of `schema/`, `lock.check_registry_against_git` compares the
working registry against `git show HEAD:` and the same edit becomes a tombstone-plus-append
forever. The mechanism is deliberately awkward: rebuilding the registry means deleting an
untracked file, which nobody does by accident and which shows up as a diff once the tree is
committed.

**The dictionary hash moved**, which is correct and expected:

```
4514481ddf05316de42e3db9903f61e63bbf2bce475de7d949bdd98e40f56ad1   before
cd494d9097edb51d1e5a5b80d179126d907a9abee89a58d81a7b5203a9263c53   after
```

**D-059 — the nanopb runtime is vendored and the outputs are generated.**

| Artifact | What it is |
|---|---|
| `../lib_firmware/components/nanopb/` | The runtime at `nanopb-0.4.9.2`, byte for byte: three `.c` files, four headers, `LICENSE.txt` |
| `.../VENDOR.json` | Upstream tag, commit `160d4f09e5fabb2b66aa2dea32d4f38ace2c4b3f`, and a SHA-256 per file |
| `../tools/vendor_nanopb.py` | Fetches the pinned tag, vendors it, writes the manifest; `--check` verifies it offline |
| `../tools/gen_nanopb.py` | `schema/*.proto` -> `schema/generated/*.pb.{c,h}`; `--check` is the CI staleness gate |
| `../schema/generated/control.pb.{c,h}`, `usb.pb.{c,h}` | Generated and committed |
| `.../test/nanopb_runtime_test.cpp` | Seven host cases: round-trip, the bounds as measured struct sizes, oversize refused, exact-bound accepted |

`make schema-nanopb` does both steps. `tools/ci/schema_validate.sh` runs both `--check`s; the
vendor check is offline and always runs, the generation check skips **loudly** without a
generator rather than going green.

**Two silent failure modes are now caught rather than assumed.**

*The options file that stops being found.* nanopb does not warn. Hiding `usb.options`
produces a perfectly good header in which every bound is gone:

```
$ mv schema/usb.options schema/usb.options.tmp
$ python3 tools/gen_nanopb.py --check
gen_nanopb: generated code is not allocation-free:
    usb.pb.h: 28 pb_callback_t field(s)
    [exit 2]
```

That is the whole RT-path requirement failing quietly. Three things watch for it now:
`check_proto_options.py` reads the `.options` text, `gen_nanopb.py` counts callbacks in its
own output, and `nanopb_runtime_test.cpp` measures the C structs a compiler produced.

*The generator that drifts from the runtime.* Pointing at a 0.4.9.1 checkout — the newest
version PyPI can actually reach — is refused:

```
$ python3 tools/gen_nanopb.py --check --nanopb-root build/vendor/nanopb-0.4.9.1
gen_nanopb: the nanopb generator reports nanopb-0.4.9.1 but versions.json pins
nanopb-0.4.9.2 and the vendored runtime is nanopb-0.4.9.2. [exit 2]
```

**`.gitignore` does not swallow the vendored tree.** Verified with `git check-ignore` over
every file, and `tools/tests/test_nanopb.py` now runs that check over the vendored tree,
`schema/generated/` and `slots.lock.json`. Adding `src/` to `.gitignore` fails the test,
which is how it was proven.

**D-056 — the canonical serialization is frozen.** `tools/obduck_schema/canonical.py` no
longer claims to *define* `obduck/sigdict-canonical/v1`. `docs/14-wire-format.md` defines it
normatively; the docstring now says the module is one implementation of that specification
and that the document wins where they disagree.

### Also repaired, because this work broke or exposed it

- **The deliberately invalid vector corpus was hand-corrupted**, so it rotted the moment the
  dictionary hash moved: `run_vectors.py` began reporting *four* failures including
  `decode/dictionary_binding: the vector was generated against a different dictionary`. The
  step-2 exit criterion would still have "passed" while proving something else.
  `tools/make_invalid_vectors.py` derives it from the committed vectors instead, applying the
  corruptions each file documents in its own `invalidations` array, and a test runs `--check`.
  Back to `50 passed, 3 failed` with exactly the documented findings.
- **`test_generator.py` assumed everything in `schema/generated/` came from `gen_schema.py`.**
  It now names both generators' outputs, the same way it already named `GENERATED_VECTORS`,
  and additionally asserts the nanopb artifacts do **not** change when `signals.yaml` does.
- **`schema/usb.proto` and `usb.options` contained `§` and em-dashes.** nanopb copies a
  `.proto`'s comments straight into the C header, so those bytes landed in a file two
  toolchains compile — the cross-toolchain problem `gen_schema.py` already refuses to create
  in its own output. Both files are now US-ASCII, with a test that fails at the source.

### Commands, and what they actually printed

```
$ python3 tools/gen_schema.py --check
gen_schema: up to date; dictionary sha256 cd494d9097edb51d1e5a5b80d179126d907a9abee89a58d81a7b5203a9263c53

$ shasum -a 256 schema/generated/sigdict_canonical_v1.txt
cd494d9097edb51d1e5a5b80d179126d907a9abee89a58d81a7b5203a9263c53  schema/generated/sigdict_canonical_v1.txt

$ make schema-validate
== tools/check_slots.py ==     check_slots: OK - 8 slot(s) ...
== gen_schema.py --check ==    gen_schema: up to date; ...
== vendor_nanopb.py --check == vendor_nanopb: OK - nanopb-0.4.9.2, 8 file(s) match the manifest
== gen_nanopb.py --check ==    gen_nanopb: up to date; nanopb-0.4.9.2, 4 file(s)

$ make schema-test
Ran 123 tests in 6.2s   OK

$ make host-test
100% tests passed, 0 tests failed out of 18     (204 cases)

$ make firmware-build
Project build complete.   fw_hub 0x277b0 bytes, fw_gauge 0x276f4 bytes
```

**The ESP-IDF half of the vendored runtime was compiled separately**, because `fw_hub` and
`fw_gauge` set `COMPONENTS main`, so ESP-IDF builds only `main`'s dependency closure and
nothing requires `nanopb` yet. A throwaway project with `COMPONENTS main nanopb` linked it
for `esp32s3`:

```
   text   data    bss    dec    filename
   1008      0      0   1008   pb_common.c.obj
   2852      0      0   2852   pb_encode.c.obj
   4280      0      0   4280   pb_decode.c.obj
    844      0      0    844   control.pb.c.obj
   1432      0      0   1432   usb.pb.c.obj
```

Clean on `xtensa-esp32s3-elf-gcc` 14.2.0, about 10.4 KB of flash for runtime plus both
message sets. `make firmware-build` does **not** cover this; the first application code that
encodes a `ctl` message adds `nanopb` to its `REQUIRES` and CI starts covering it then.

### Needs attention

| What | Who |
|---|---|
| **`versions.json`'s `generator_pip_spec` does not work.** `pip install git+https://github.com/nanopb/nanopb@nanopb-0.4.9.2` fails with *"does not appear to be a Python project"* — the repository root has no `setup.py` and no `pyproject.toml` at that tag. The PyPI wheel is built by `extra/poetry/poetry_build.sh`, which repackages `generator/` into a `nanopb` module first, and PyPI stops at 0.4.9.1 regardless. **There is no pip route to the pinned version at all.** `tools/vendor_nanopb.py` fetches the tag directly instead, which also guarantees generator and runtime come from one checkout. The pin's wording needs a decision | Whoever owns `versions.json`; probably a `D-nnn` |
| **`TelemetryEvent.signals max_count:32` is unsettled — see below.** Not changed, deliberately | Whoever owns `docs/17-mvp-usb-protocol.md` |
| **`model.MAX_SLOTS_PER_TOPIC = 32` predates D-055.** Its comment still describes the 32-versus-16 conflict as open and treats 16 as a warning threshold. D-055 settled it: a topic carries at most 16 slots. Collapsing the two constants is a D-055 application, not this pass's | Whoever applies D-055 to `tools/` |
| **`versions.json` pins `protobuf==5.29.0`; the host has 6.33.5.** The nanopb generator runs as a `protoc` plugin and worked, but that is a skew against a recorded pin | Whoever owns `versions.json` |
| **CI still does not run `run_tests.py`, `run_vectors.py` or `check_proto_options.py`.** Unchanged from the step-2 entry; `schema_validate.sh` now also runs the two nanopb checks | Whoever owns `tools/ci/` |

### `TelemetryEvent.signals`: a specification gap, not a number to pick

`schema/usb.options` sets `max_count:32` while D-055 bounds a radio topic at 16. The USB
product protocol is a separate transport, so 32 may well be deliberate — but
**`docs/17-mvp-usb-protocol.md` does not settle it**, and the justification written in
`usb.options` has since become false. The evidence:

- The document says only that `TelemetryEvent` carries *"bounded signal identifiers/values"*.
  It fixes no number, unlike `max_record_payload` (2048 in major 1) and `max_provision_chunk`
  (at most 1024), which it states explicitly.
- `SizeLimits.max_telemetry_signals` is advertised per device, and the document says a device
  rejects an excess rather than truncating — but never says what the device must advertise.
- `usb.options` justifies 32 as *"the widest topic any dictionary may legally contain
  (tools/gen_schema.py hard-fails above 32)"*. **That is now wrong twice over.** The 32 in
  `model.py` is the dead `u32 present` bitmap width, and D-055 replaced it with 16.
- `TelemetryEvent` carries `dictionary_sha256`, not a topic id, so it is arguably a
  whole-dictionary view — and D-055 says a dictionary may hold several topics. On that
  reading 16 is too low, but 32 is still arbitrary: it is inherited from the bitmap, not
  derived from anything about USB.
- Size does not decide it. `obduck_usb_TelemetryEvent_size` is **857 bytes** at 32 signals,
  well inside the 2048-byte payload cap, so both 16 and 32 are affordable.

There is also a concrete coupling: `schema/testvectors/usb_messages_v1.json` case
`telemetry_event_max_width` carries exactly 32 signals. Lowering the bound to 16 invalidates
a committed hand-authored vector owned by the USB-protocol work.

**The document has to say what a `TelemetryEvent` is bounded by** — one topic, one
dictionary, or the payload cap — and then the number follows. Guessing would freeze an
arbitrary width into a product protocol whose envelope is explicitly frozen across majors.

<!-- END:schema-d056-d059-d061 -->

<!-- SECTION:step3-gauge-bringup -->
## Step 3 — Gauge bring-up with simulated values — 2026-09-20

Everything below was built and run on this machine with ESP-IDF v5.5.5 installed. **No board
was attached** — `ls /dev/cu.*` shows only Bluetooth ports — so nothing here has rendered a
pixel.

### Where the split falls

One new component, [`../lib_firmware/components/gauge_ui`](../lib_firmware/components/gauge_ui),
holds everything that decides *what* to draw: the runtime signal dictionary, the layout
interpreter, per-acquisition-group freshness, the burn-in policy and the simulated signal
source. `fw_gauge/main/` holds the wiring plus the device-only rendering layer.

The load-bearing decision is that **the dictionary is runtime data, not a compiled-in
header.** `fw_gauge` embeds `schema/generated/sigdict_canonical_v1.txt` as bytes with
`EMBED_TXTFILES` and parses it at boot. Nothing in `gauge_ui` or `fw_gauge` includes
`sigdict_generated.h`; exactly one translation unit in the repository does, and it is the test
fixture whose job is to prove a signal was absent from the compiled-in dictionary. Without
that, invariant 8's exit criterion cannot be more than an assertion.

### Exit criteria

| Criterion | Status |
|---|---|
| Layout interpreter resolves by name through the dictionary, never by slot index | `Widget` has no slot field. `gauge_layout_test.a_layout_renders_a_signal_that_did_not_exist_when_the_firmware_was_built` asserts `oil_pressure_kpa` is absent from the build-time dictionary, renders the layout and gets `UNAVAILABLE`, then appends the slot to the canonical text, rebinds, and gets a value in the unit the *dictionary* supplied |
| **Invariant 1** — unknown dictionary renders nothing | `is_renderable()` requires a parse *and* a binding to an authenticated identity. A parsed-but-unbound dictionary renders `BLOCKED`/NaN for every widget. A widget whose declared unit disagrees with the dictionary's is `UNAVAILABLE` |
| **Invariant 2** — one group stale while others update | `gauge_freshness_test.one_group_goes_stale_while_the_other_groups_keep_updating` holds `polled_obd` while `passive_engine` and `passive_vehicle` keep publishing at 50 Hz, and asserts the frame timeout had **not** fired. Both stale mechanisms are covered: the Hub reporting a growing age, and the frames simply ceasing to mention the group |
| Gauge renders smoothly from simulated values with two partial buffers in internal SRAM | Written, **not compiled, not run**. See *Unverified* |

### Commands actually run

```
make host-test
```

`100% tests passed, 0 tests failed out of 23` — up from 18 executables and 206 cases to 23 and
285. The five new executables are `gauge_dictionary_test` (31), `gauge_layout_test` (15),
`gauge_freshness_test` (15), `gauge_sim_source_test` (9) and `gauge_burn_in_test` (9).
`-Wall -Wextra -Wpedantic -Werror`, clean.

```
. ~/esp/esp-idf/export.sh
make firmware-build
```

`obduck_gauge.bin` is 0x2ee90 bytes, up from 0x276f4. **This build now compiles and links
`gauge_ui`, `wire` and `crypto` into the product image**, because `main` requires `gauge_ui`
and `gauge_ui` requires the other two. That is a partial answer to the G1 entry's *Needs
attention* item 3: `wire` is no longer a component that only a throwaway scratch project ever
built. `beacon`, `boot_identity`, `usb_protocol` and `nanopb` are still outside both
applications' dependency closures. Zero warnings from xtensa GCC 14.2.0.

```
make ci
```

Exit code 0. 23 host executables, 123 schema tests, 193 Console tests, both firmware images.

### The suite was proved able to fail

Fourteen defects were introduced one at a time into the **implementation**, never into a test,
rebuilt and run. 14 introduced, 14 detected. Each file was restored by writing its original
bytes back and its SHA-256 compared with the pre-injection value.

| Defect | Caught by |
|---|---|
| `resolve()` uses the widget's position as a slot index instead of its name | `gauge_layout_test` |
| A parsed dictionary is renderable without an authenticated binding | both |
| The widget's declared unit is not checked against the dictionary's | `gauge_layout_test` |
| Any first line accepted as the canonical form | `gauge_dictionary_test` |
| Age is the sender's report only, never advanced by locally elapsed time | `gauge_freshness_test` |
| Freshness evaluated per frame instead of per acquisition group | `gauge_freshness_test` |
| A widget that is not showing a value keeps its previous number | both |
| A retired slot resolves by name | `gauge_dictionary_test` |
| One age applied to slots from two acquisition groups | `gauge_freshness_test` |
| `dict_id`/`topic_id` not checked against the bound dictionary | `gauge_freshness_test` |
| D-055 slot bound widened back to 32 | build fails on the `static_assert` in `rt_adapter.hpp` |
| A second slot may reuse an existing signal name | `gauge_dictionary_test` |
| Burn-in radius ceiling raised from 4 px to 40 px | `gauge_burn_in_test` |
| The simulated source ignores each group's declared rate | `gauge_sim_source_test` |

One of these is worth recording for what it showed rather than what it broke: making
`slot_for_name()` resolve retired slots was caught by `gauge_dictionary_test` but **not** by
`gauge_layout_test`, because the interpreter independently re-checks `status` after resolving.
That redundancy is deliberate and now known to be real.

### Needs attention

**1. `esp-bsp` does not cover this board, and neither does Waveshare's own BSP set.**
`MVP-PLAN.md` step 3 and `docs/07-libraries.md` both say to check first because it "may remove
the whole job". Checked on 2026-09-20: `espressif/esp-bsp` carries 26 BSPs and none is a
Waveshare AMOLED; `waveshareteam/Waveshare-ESP32-components` has 1.32″, 1.75″, 1.8″, 2.06″ and
2.16″ AMOLED boards but **no 1.43″**. Panel bring-up is genuinely this project's job. The
registry does supply the SH8601 driver itself, so no init table is hand-written.

**2. There is no FT3168 touch driver in the registry.** `espressif/esp_lcd_touch_ft5x06` is
used on the assumption that the FT3168 shares the FocalTech FT5x06/FT6x36 touch-register
layout. That assumption is **unverified** and is the most likely thing to be wrong on first
power-on; the fallback is a direct `driver/i2c_master` implementation of the same two reads.

**3. Three dependency pins are needed in `versions.json`, which this work package does not
own.** Latest releases as read from the registry on 2026-09-20; none is installed or compiled
here.

| Component | Version |
|---|---|
| `lvgl/lvgl` | `9.6.0` |
| `espressif/esp_lcd_sh8601` | `2.0.1` |
| `espressif/esp_lcd_touch_ft5x06` | `1.1.1` |

`docs/07-libraries.md` names `waveshare/esp_lcd_sh8601` (latest `2.0.0`) rather than the
Espressif one. Both expose `esp_lcd_new_panel_sh8601` and the same config macros, so the code
builds against either, but the two documents should be made to agree.

**4. The RT body carries no acquisition-group identifier, so the Gauge derives one.** A group's
identity is inferred from the dictionary group its present slots belong to, and a group whose
slots span two acquisition groups is refused rather than guessed at. The alternative reading —
that group *k* in the frame is acquisition group *k* in the dictionary — is equally consistent
with `docs/14-wire-format.md`, which says neither. **This should be stated normatively before
step 5**, because the Hub and the Gauge will otherwise each pick one.

**5. `max_age_ms = 0` is refused as a declaration.** `signals.yaml` says 65535 is the stale
sentinel and not a legal value; it does not say anything about 0, which would make a signal
permanently stale. Refusing it is this component's judgement, not a written rule.

### Unverified

- **Everything under `fw_gauge/main/display/`.** The SH8601 QSPI bring-up, the FT3168 touch and
  the LVGL 9 rendering are written and **never compiled**, because they need the three
  registry components above and every version in this repository is pinned in `versions.json`.
  Writing those versions into a manifest would create a second source of truth for them, so
  the manifest is not written. `fw_gauge/README.md` has the four-step activation recipe.
  *Superseded 2026-11-08: see the step 3 section below.*
- **The pin map is deliberately blank.** Every constant in `main/display/board_pins.hpp` is
  `-1` and the file `#error`s unless `OBDUCK_GAUGE_PINS_VERIFIED` is defined, because
  `docs/10-display-ui.md` records that the published pinout table lists a GPIO that does not
  exist on ESP32-S3 and double-assigns two others. A plausible guess compiled into firmware
  looks like knowledge; driving a QSPI clock onto the SD card's chip select is hardware
  damage, not a failed build. *Superseded 2026-11-08: see the step 3 section below.*
- **The buffer strategy is arithmetic, not measurement.** Two 466 × 40 px partial buffers,
  37,280 B each, 74,560 B total in internal SRAM against a 434 KB full frame. Nothing has
  measured the frame rate, the QSPI clock ceiling, or the actual internal-SRAM headroom on a
  board.
- **The step-3 dictionary binds to the identity it computes for itself**, because there is no
  radio to supply one. That is the single line in `gauge_main.cpp` that is not production
  shaped and it is commented as such; in step 5 the identity comes from the authenticated
  `JoinAccept`.

<!-- END:step3-gauge-bringup -->

<!-- SECTION:open-issues -->
## Corrective packages R1, R4 and R5 — 2026-09-20

The [2026-09-20 review](FINAL-REVIEW-2026-09-20.md) of commit `a9daf03` was scheduled as five
packages in `MVP-PLAN.md`. This entry records what was executed, on which branch, and what each
piece does *not* prove. R2 had not started when it was written, and still has not. R3 started
later the same day and has its own entry below.

**Method, held to throughout.** One defect per commit. The test that catches it was written
first and watched fail, then the fix made it pass. `make ci` was green before each commit was
called done. Where a fix was a decision rather than a defect, the `D-nnn` and the current-state
rewrite landed together in one commit, as `CLAUDE.md` requires.

### Before the packages

| Commit | What |
|---|---|
| `671af29` | Made a fresh CI run trustworthy: the schema job installs PyYAML, the vendored mbedTLS manifest check is executed rather than merely present, and `tools/ci/idf_compile_check` builds every shippable shared component for esp32s3. Without it a shared component could be host-clean and never compiled for the target while both products stayed green |
| `df833f9` | D-062, D-063 and D-064 with their specification rewrites |
| `775c2e7` | The packages themselves |

### R1 — small correctness fixes, complete

Ten commits, `46c7975` through `2c4f5bc`, in the order the package lists them.

| Commit | Defect closed |
|---|---|
| `46c7975` | The schema model accepted a slot above 15 and emitted a 32-slot bound, against D-055's 16 |
| `5bda0d7` | The lock refused a legal retirement, and `--check` passed on a registry missing a slot |
| `00d720a` | A tombstone's canonical form (D-062), proved by feeding the generator's own output to the C++ parser |
| `cf90f75` | A receiver kept rendering a member that an emitted acquisition group omitted (D-063) |
| `e391e63` | The Console opened negotiation on a Hello reply that had refused it |
| `37960cd` | A persisted epoch that could not be read yielded a sequencer that still issued nonces |
| `6f0c59c` | Request IDs were predictable, and the result cache's comment claimed a guarantee it did not give (D-064) |
| `2d85517` | `TelemetryPublisher` could tear an event between the acquisition and USB tasks. Proved red three times out of three before the fix, then a lock-free triple buffer |
| `26fbebb` | A ten-byte varint could overflow, and out-of-domain integers were accepted |
| `2c4f5bc` | Not a defect: the end-to-end retirement fixture the package exits on |

`9296fed` sits inside this range and records D-065, that the nanopb generator runs from a
fetched checkout because no pip route to the pinned version exists.

### R4 — the RT decision, design half only

`fe7bee5` records D-066: the RT body *is* the fixed layout, nanopb stays on the `ctl` plane,
and the bench measures the selected stack rather than choosing between two. The bench document,
`MVP.md`, `docs/12`, `docs/14`, `docs/08` and the firmware comments were rewritten to match, so
the repository no longer carries two RT representations without a decision.

**Vector classes 3 to 5 are now committed**, as `radio_rt_body_v1.json`,
`radio_rt_float_v1.json` and `radio_rt_time_v1.json`, with `wire_rt_test` driving them in both
directions.

They were authored by a separate implementation reading the field table in
`docs/14-wire-format.md`, deliberately without consulting `rt.cpp`. That is the whole value of
a vector: bytes dumped from the codec under test prove only that it is self-consistent. The two
agreed on the first run, including the 105-byte and 113-byte frame sizes the document states.
The float class pins bit patterns rather than decimal literals, because NaN compares unequal to
itself and `-0.0 == +0.0`, so a test written with `==` would pass against a codec that silently
normalised either one.

Both files were then corrupted on purpose, one body byte and one float bit pattern, and the
suite caught each.

**Still not done, and it needs hardware.** The two-board timing, memory, protected-packet,
simultaneous-load and RF measurements. No board has been attached. Nothing here is a
measurement.

### R5 — hardening and cleanup, four of five items

Developed on branch `r5-parallel` from `94008f1`, then merged into `main` by `8e12237`.

| Commit | Item |
|---|---|
| `c4fc7e5` | The Console client exceeded the pipelining cap it had negotiated, never timed a request out, and lost a state-changing request across a reconnect |
| `097f7d2` | Secret-store writes reported success before the bytes were durable, and two concurrent writers raced on one temporary filename |
| `a79005b` | A Hello probe was sent at an SLCAN interface. It is now identified by its own version query first, and probed only when the reply says it is not SLCAN |
| `08fe3ef` | The terminal 254-byte COBS boundary, the case where a maximal run ends the payload, was not in the framing corpus |
| `2430012` | The firmware's half of the codec cutoff |

**The codec cutoff, firmware half.** `messages.cpp` no longer walks the wire: it
converts between the typed structs and the generated nanopb structs. `pb.hpp` and `pb.cpp` are
deleted and the bounded field types move to `bounded.hpp`. Two schema changes were forced and
are worth knowing about:

1. **A string's `max_size` is its character budget plus one.** nanopb sizes a `char` array with
   room for a terminator, so a 96-character `human_detail` is `max_size: 97`. Reading one of
   those numbers as the protocol's bound understates every string field by one character. The
   bound the protocol states did not move.
2. **`usb.proto` gained `ResponsePreamble`.** The hand-written decoder could read a bare status
   submessage with no enclosing message; nanopb needs the message to exist. It is decode-only
   and is never a message type of its own.

`decode_response_preamble()` now requires the status to be present, which is what it always
meant. The rejected corpus encodes `ResponseStatus` on its own, so the test nests it as field 1
before reading it back — otherwise the case would pass for the wrong reason, a missing preamble
rather than the 97-character string it is named for.

**The codec cutoff, Console half, and the part worth reading.** `proto_wire.ts` is deleted,
`messages.ts` drops from 1712 lines to about 900 and is adapters over ts-proto output, and
`tools/gen_ts_proto.py` generates that output the way `tools/gen_nanopb.py` generates the
firmware's. The generated files are committed so `npm run build` needs neither protoc nor a
generator, and `make schema-validate` fails when they are stale.

What took the time was not the swap. It was that **a generated codec is not a decoder for this
protocol**, in three separate ways, each of which a round-trip test passes happily:

1. ts-proto *skips* a known field that carries the wrong wire type, because the protobuf
   specification permits it. D-053 says a receiver ignores fields it does not know, which is
   not the same sentence.
2. Nothing generated enforces a length. nanopb enforces every `max_size` and `max_count` on
   the firmware from `schema/*.options`. Without an equivalent the two endpoints would accept
   different messages.
3. `BinaryWriter.uint32(-1)` writes `0xffffffff` and reports success.

So `app_console/src/protocol/wire_guard.ts` walks every payload before it is decoded, against
`generated/descriptors.ts` - per-field wire types, bounds and varint widths, generated from the
same `.proto` and `.options` that produce nanopb's. Encoding keeps explicit domain checks. Two
injected defects confirmed the tests catch this: disabling the guard failed 9 tests, disabling
only the bounds check failed 5.

Two findings that are not obvious:

- **The first attempt refused every telemetry event.** The walker treated every varint scalar
  as a `uint32`, and `monotonic_us` is a `uint64` - about 71 minutes of uptime before a Hub
  became undecodable. The descriptor now carries each varint field's width.
- **protobufjs was the wrong runtime.** ts-proto 2.x emits imports from
  `@bufbuild/protobuf/wire`, not protobufjs, and protobufjs at the version available on
  2026-09-20 carried an unfixed critical advisory. `@bufbuild/protobuf` is pinned in
  `versions.json` as a runtime dependency; `npm audit` reports nothing.

### What none of this proves

- **No hardware.** Nothing in R1, R4 or R5 has run on a board. R4's decision is a decision, not
  a measurement.
- **The two endpoints are not proved to agree by talking to each other.** They are proved to
  agree with the same committed `protoc` vectors. Both reach those bytes through a generated
  codec now, which removes a class of divergence but is not a conversation.
- **The guard is only as good as its generated tables.** It refuses what `descriptors.ts`
  describes. A field added to a `.proto` with no bound in the matching `.options` is caught by
  `tools/check_proto_options.py`, not by anything in the Console.
- **Nothing is pushed.** R5 is merged into `main`, but there is still no git remote, so none of
  this has ever been through a hosted CI run.

## R3 — the provisioning slice, firmware core and Console builder — 2026-09-20

Started because the hardware was delayed and R3 sits on the critical path to it: step 5 cannot
start without keys provisioned over USB, and D-060 forbids development keys. Without R3 the
boards would arrive and sit idle.

### What was decided

D-068 names the bundle's contents. Most of it was already implied by `17-mvp-usb-protocol.md`,
`MVP.md` and least privilege. One point was genuinely open and was put to the owner: how a
Gauge gets its dictionary. It rides in the Gauge's bundle; pushing it over `ctl` is deferred.

Two things were deliberately kept out of format 1 because they have no runtime format yet: the
vehicle profile and the telemetry plan. The display layout is out because it is its own object
with its own transfer, which also keeps this work clear of the Gauge UX track's unfrozen
format.

### What was built

| Piece | Where |
|---|---|
| Bundle schema, generated for both endpoints | `schema/provisioning.proto` and `.options` |
| Validation against every D-068 rule | `lib_firmware/components/provisioning/bundle.hpp` |
| Active configuration in two power-safe slots | `provisioning/config_store.hpp` |
| The commit path's activator, and its hook in the dispatcher | `provisioning/usb_activator.hpp`, `usb_protocol/dispatcher.hpp` |
| Two detail codes, in the corpus and both endpoints | `usb_authority_v1.json`, 23 and 24 |
| The Console's bundle builder | `app_console/src/provisioning/bundle_builder.ts` |
| A shared vector, authored by protoc, proving the two agree | `schema/testvectors/provisioning_bundle_v1.json` |

The store is two slots with the digest written last. A slot is valid only when a SHA-256 over
its header and payload matches, so it becomes valid in its final write. The active slot is
never written, and the choice of which slot to write is made from what flash actually holds,
not from cached state.

### The Console's half, and the proof the two agree

The builder lives in `app_console/src/provisioning/` rather than `tools/`, where the plan first
put the command-line tool. The tool drives the same transaction the wizard will, and putting it
beside the Console's protocol code avoids a third implementation of that protocol.

`provisioning_bundle_v1.json` follows the rule every vector here follows: its bytes come from
`protoc --encode`, not from either endpoint, and each case carries its protoc text. It holds two
accepted bundles and eleven rejected ones. The firmware accepts every accepted case and refuses
every rejected one with the error it names. The Console builder rebuilds each accepted case's
bytes exactly from its fields. Together that proves what the Console builds, the device accepts,
without either endpoint's output being the reference.

The builder also refuses, before a byte is sent, anything the device would refuse at commit. A
bad key is then a defect reported at the desk rather than a failed commit diagnosed over USB.

The vector's dictionary is a placeholder, because the vector pins the bundle's structure and
rules. The canonical grammar has its own suite, and the firmware tests validate the real
committed dictionary inside a bundle.

### What the tests found that the design did not

- **The validator would have refused every first provisioning.** It compared the bundle to the
  device's own stable ID, and a factory-fresh device has none until its first commit assigns
  one. Found while reading how `BeginProvision` already handles that case. The activator now
  compares against the manifest's target, which `BeginProvision` has tied to the device's ID
  whenever one exists.
- **Hello kept reporting no stable ID after a first provisioning**, for the rest of that boot.
  The dispatcher now adopts the assigned ID on a successful commit.
- **The firmware never checked its detail registry against the corpus.** The Console did. A
  test now checks the firmware enum in both directions.
- **NOR flash made the power-cut sweep subtler than it looked.** Programming `0xFF` onto an
  erased byte changes nothing, so a digest ending in `0xFF` completes its slot one byte early.
  The sweep asserts the switch happens inside the digest's own write rather than on its last
  byte, which is the property that matters.

### How the tests were kept honest

Each suite was run against a stub before the real code. Two of the store's tests passed
against a store that did nothing: one sweep whose loop never ran, and one check on a slot that
was never valid. Both now assert their own preconditions.

The activator's first end-to-end tests also passed for the wrong reason. Repeat provisionings
reused a transaction ID, so the dispatcher answered from its "already active" path and never
reached the activator, and one of those tests was named for a rollback check it never made.
Fixing that surfaced a second problem: reused request IDs with new payloads on one connection
are `REQUEST_ID_CONFLICT`, correctly. Each provisioning in the tests now has its own
transaction and its own request IDs.

Mutations were injected after the fact into each piece whose tests came second, and each was
caught: validity ignoring the digest, a commit writing the active slot, a sequence that never
advances, reporting active without persisting, skipping validation, and collapsing every
refusal to one code. The builder's tests passed first time, so two more were run against it,
and both were caught: writing the roster in reverse, and dropping the Hub's stable ID from a
Gauge's bundle.

### Two tracks took the same decision number

The Gauge UX track recorded its layout decision as D-067 in the shared checkout while this
work recorded the bundle decision as D-067 on its branch. Both took the next free number from
the same log. The decision log is append-only and a number is an identity, so the bundle
decision was renumbered to D-068 before it merged, and the log keeps landing order. Commits on
the branch from before the renumbering still say D-067 in their messages; the renumbering
commit is the record of the change.

The lesson for parallel tracks: a decision's number is only settled when it lands on `main`.

### What none of this proves

*The four bullets below were superseded on 2026-11-08 by the R3 device-half section: the code now
exists. None of it has run on a board.*

- **No flash has been written.** The store runs against memory that behaves like NOR flash.
  The ESP-IDF partition driver behind `SlotStorage` does not exist yet.
- **No USB CDC transport feeds the dispatcher on a device.** The end-to-end test builds records
  in memory.
- **No tool drives the transaction.** The Console can build a bundle, but nothing yet generates a
  project's IDs and keys, keeps them outside the repository, opens a serial port and runs the
  session. A person cannot provision a board today, even with one on the desk.
- **Staging does not survive a reboot.** A power cut mid-transfer means starting again, which
  costs seconds for a bundle this size but is not what `17-mvp-usb-protocol.md` step 4
  describes.
- **The dictionary's `source` field has no length bound** in the schema model, so the bundle's
  8 KB dictionary limit is a ceiling with headroom rather than a derived maximum.

## Step 1 — Passive CAN capture, receive half — 2026-10-25 *(listen-only over SLCAN; TX gate not fitted)*

Started on the owner's request with one Hub board, an SN65HVD230 breakout and daily car
access. The `TX_ENABLE` OR gate and the reference USB-CAN adapter are still not on the bench,
so this is step 1 without its transmit half and without its two hardware exit checks.

### The bench as found

| | |
|---|---|
| CAN pins | TX GPIO4, RX GPIO5, chosen by the owner and checked against the S3's strapping, flash, PSRAM and USB pins. Recorded in `hardware/mvp-hub/pin-budget.md`, which also starts that step 1 artifact |
| Breakout | Pins 3.3V, GND, CANH, CANL, CRX, CTX. No 120 Ω fitted. **No `Rs` pin**, so the transceiver's standby mode is not available as a stopgap mute |
| Board USB | One native USB-C, no UART bridge |

### What was built

| Piece | Where |
|---|---|
| Frame, bitrates, the mode ladder, the diagnostic allowlist, the transmit policy, and `Bus` over a `Controller` seam | `lib_firmware/components/can` |
| A recording fake controller, exported to other components' tests | `can/test_support/obduck/can/fake_controller.hpp`, target `obduck_can_fake` |
| LAWICEL SLCAN over `Bus` | `lib_firmware/components/slcan` |
| The TWAI controller, device only | `lib_firmware/components/can_twai` |
| TinyUSB with two named CDC interfaces, and the wiring between them, SLCAN and TWAI | `fw_hub/main` |
| esp_tinyusb 2.4.0 and tinyusb 0.21.0~2, pinned in both places, with a test that they agree | `versions.json`, `fw_hub/main/idf_component.yml`, `tools/tests/test_versions_pins.py` |

### Choices made here, and why

- **No transmitting mode exists on this board.** `board_pins.hpp` says no gate is fitted, the
  gates therefore read disabled, and the ladder refuses modes 1 and 2. A `static_assert` makes
  setting the constant to true fail to compile until the gate's sense input is read, so a
  fitted gate cannot be declared without being wired. Nothing in this build requests a mode
  change; that is `SetCanMode`, on the product interface.
- **In listen-only the TWAI TX signal is not routed to the pin at all.** The 5.5 driver accepts
  a listen-only node with no TX GPIO. GPIO4 is a plain output held HIGH instead, set first in
  `app_main` and again after every stop, because the driver's teardown leaves the pin floating.
  This is firmware defence in depth, not invariant 5's gate, and the README says so.
- **`O` in mode 0 opens a receiving channel.** python-can and `slcand` send `O`, and a refusal
  would leave the tool with nothing. Transmit commands then answer BELL one by one.
- **Acceptance filters and custom bit timing answer BELL** rather than being acknowledged and
  ignored.
- **The second CDC interface carries the log for now.** docs/17 gives the Hub SLCAN and the
  product interface. The product transport is R3 and not written, the board has no UART
  bridge, and esp_tinyusb allows two CDC interfaces. R3 replaces the log interface; when it
  does, the log needs another home or goes away on this board. This is an implementation stage,
  not a design change, so it has no `D-nnn`. *Superseded 2026-11-08: the second interface is now
  a build-time choice, product protocol by default. See the R3 device-half section.*
- **The TinyUSB pins are written twice.** The component manager reads only the manifest and
  `dependencies.lock` is gitignored, so the manifest must pin exactly. The new test makes the
  copy checkable.

### Commands actually run

- `make host-test` from a clean `build/host`: 30 executables pass, including `can_mode_test`
  (12 cases), `can_bus_test` (13) and `slcan_test` (24).
- `idf.py -C fw_hub -B build/fw_hub build`: clean, no warnings in the new sources. Image 0x41290
  bytes. `sdkconfig` shows two CDC interfaces and no secondary console.
- `python3 tools/run_tests.py --pattern "test_versions_pins*"`: 3 pass.
- python-can 4.5.0 against the real `slcan::Session` on a pseudo-terminal, in a scratch
  harness that was not committed: it sent `C`, `S6`, `O`, `O`, `V`, then a `t7DF` frame;
  it received every delivered frame; the controller started once, listen-only; nothing was
  transmitted and the session counted one refusal. The second `O` is python-can's own and
  answers BELL, which python-can reads and ignores.

### The suites were proved able to fail

Ten defects were injected, one at a time, and the suites rebuilt and run. Nine were caught at
once: transmit ignoring listen-only, mode 0 not forcing listen-only, a wrong extended
diagnostic mask, mode 2 without the unrestricted policy, mode 1 without the gate, `L` opening
normal, an off-by-one in the command buffer, and a transmit parser accepting trailing
characters. The tenth, a restart that skipped stopping the controller, passed. The fake now
counts a start that was not preceded by a stop, two tests assert that count is zero, and the
same mutation is caught. An eleventh, mode 1 permitting any data frame, was caught by both
`can_mode_test` and `slcan_test`. The pin test was also run with `==` loosened to `>=` in the
manifest, and it failed.

**A trap in running mutations this way.** A file restored within the same second as the build
of its mutated copy keeps a timestamp make considers current, so the next build silently keeps
the mutated object. One run here reported a failure that came from a stale binary, not the
code, and a mutation that broke the build under `-Werror` looked uncaught because the old
binary ran. The verdicts above come from a second run that waits a second, touches the file
after each change, checks the build succeeded, and confirms the suite is green again after
each restore.

### First board session — 2026-10-25

The Hub board was flashed and driven from the laptop over its two USB ports, with no CAN bus
attached.

- **It enumerated as designed.** `OBDuck Hub (MVP prototype)`, serial from the MAC, ports
  `…1` (SLCAN) and `…3` (log). The status line read `can mode LISTEN_ONLY, tx gate disabled`.
- **The first `F` after `O` reset the Hub.** The ESP-IDF TWAI driver accepts
  `tx_queue_depth = 0` for a listen-only node and creates no queue, but `twai_node_get_info()`
  calls `uxQueueSpacesAvailable()` on that queue unconditionally, and FreeRTOS asserts on a
  NULL queue. The panic text was not visible, because this board brings out no UART, so the
  cause was read from the driver source and confirmed by the fix: `can_twai` now always gives
  the driver a queue. Listen-only still routes no TX pin and the driver still refuses to
  transmit. The status line now also reports the last reset reason, which is how the next
  crash will show up.
- **After the fix**, on the board: `V0101`, `N2E04`; `S6` and `O` accepted; the controller
  started listen-only with the TX pin not routed; an OBD request `t7DF…` and an extended
  `T18DB33F1…` both answered BELL and were counted as refused; `M` and an `S` while open
  answered BELL; `C` stopped the controller.
- **`F` read `F20`, error passive, with no frames received.** The board's CANH and CANL went to
  no bus and no termination, so this is read as noise on a floating transceiver rather than a
  defect. Not yet checked on a terminated bus.

**The image on the board was built with ESP-IDF 6.0.1, not the pinned 5.5.5.** The shared
`~/esp/esp-idf` checkout moved to v6.0.1 during the session, and the owner chose a one-off 6.x
build over a second 5.5.5 checkout. Three things had to give, none of them committed:
picolibc's `hal/assert.h` breaks under C++ with `-Werror`, so a scratch defaults file selected
newlib; mbedTLS 4 has no `mbedtls/chachapoly.h`, so `crypto` was dropped from
`fw_hub/CMakeLists.txt` for that build and the line restored; and the build used its own
directory and `sdkconfig`. Those three are the start of a 6.x port's list, not a decision to
move. The fix itself compiled under 5.5.5's toolchain only as part of the earlier `make ci`
run's sources; the changed `can_twai.cpp` and `hub_main.cpp` have not been rebuilt against
5.5.5.

### Second board session — 2026-12-22

The diagnostics build of the 2026-11-08 sources, built with ESP-IDF 5.5.5, was flashed to the Hub
over native USB from download mode, with no CAN bus attached. esptool reported an ESP32-S3
(QFN56) revision v0.2 with 8 MB embedded PSRAM (AP_3v3), and all three images verified by hash.
After a RESET the Hub enumerated as `OBDuck Hub (MVP prototype)` with two ports. The log port
printed `can mode LISTEN_ONLY, tx gate disabled` every 10 s, and when an SLCAN host opened a
channel it printed `started at 500000 bit/s, listen-only, TX pin not routed`. No frame arrived,
as expected with no bus. Bench checks 2 and 3, the CTX voltage during RESET and the termination,
were not part of this session.

Two things cost time when flashing. esptool's reset after writing leaves this board in the ROM
bootloader, so RESET has to be tapped by hand. In download mode `ioreg` names the device
`USB JTAG_serial debug unit`, with an underscore where the slash is, so a script waiting for
the slash never sees it.

The diagnostics build compiles with two `-Wunused-function` warnings in `fw_hub/main/hub_usb.cpp`:
the product interface's callbacks are unused when the log takes the second interface. `make ci`
builds only the default variant, so it does not see them. *Fixed 2026-12-22: the two callbacks
are compiled only where the product interface exists.*

### On the car — 2026-12-22

The diagnostics build, wired to the OBD-II port on pins 6, 14 and ground, powered from the
laptop's USB with the laptop on battery. With the ignition off the bus was silent. With the
ignition on and the engine off, `tools/can_monitor` received about 1,080 frames per second
across 17 standard IDs, at rates from 20 to 101 Hz, all with DLC 8. The Hub reported no
controller errors, no drops and no refused transmits, and the monitor saw no malformed lines
and no BELLs. That is the first evidence that 500 kbit/s is the right rate: a wrong rate gives
bus errors and no valid frames. No capture was recorded, so step 2 still has no input.

**A USB dropout looked like a car problem and was not.** Moved off the dock onto the laptop's
own USB-C port, the Hub enumerated, then dropped within a second, and afterwards the laptop
saw no cable at all on either port. The kernel log said `cableChangeOccurred: cable
disconnected`, which is the USB-C port losing the cable, not the device resetting, and there
was no over-current event. Unplugged from the car and re-plugged, the Hub came straight back;
reconnected to the car with the cable held still, USB stayed up through ground, CANH, CANL and
ignition. The likely cause is the harness tugging the board's USB-C socket. `log show` with a
`cableChangeOccurred` predicate separates the two cases quickly.

### A bench monitor page

`tools/can_monitor` was added on the owner's request for something to watch at the car instead
of a log file. It serves a loopback-only page from the Hub's SLCAN and log ports: connection,
valid-frame count and rate, the `F` flags, the Hub's status line, per-ID data with changed bytes
highlighted, and decodes the user types in. It ships no STI decode, because none is known and
the committed DBC is a placeholder; a typed decode is labelled a candidate and shows NO DATA
after a second without its frame. Checked against the real Hub (connection, flags and status
parsed, no frames as expected with nothing on the bus) and against the scratch pty harness
feeding invented frames (rates, highlighting, a decode, and NO DATA once the source stopped).
`tools/tests/test_can_monitor.py` has 12 tests.

### What none of this proves

- **Nothing has seen a CAN frame.** *Superseded 2026-12-22: live traffic received on the car;
  see above.* Pin parking, the receive interrupt and the bitrate on the
  car are compiled, not observed. The USB descriptors and the SLCAN command path are now
  observed on the board.
- **CTX during reset is unknown.** From reset to `app_main` nothing in firmware holds GPIO4.
  The README's bench procedure measures it and calls for a 10 kΩ pull-up if it is not HIGH.
- **Step 1 is not complete.** Its exit needs the `TX_ENABLE` gate verified on a scope,
  `candump`-equivalent traffic from the STI, and a cross-check against a reference adapter.
  Modes 1 and 2 are written and host-tested as policy but cannot be entered on this hardware.
- **The bitrate is assumed.** 500 kbit/s is the expected STI rate. Step 2 records the real one.
  *Superseded 2026-12-22: frames arrive at 500 kbit/s with no bus errors.*

## Step 3 / R2 — the Gauge display, up to the first flash — 2026-11-08 *(compiled; no board has run it)*

Done on the owner's request, in parallel with R3's device half, with no board attached. The owner
will validate on the device. Every firmware result below was built with ESP-IDF v5.5.5 from
`~/esp/esp-idf-v5.5.5`, installed beside the shared checkout because `crypto` does not compile on
6.0.1.

### Findings from the vendor's material

| Question | Finding | Source |
|---|---|---|
| Pins | CS 9, CLK 10, D0 to D3 11 to 14, RESET 21, touch SDA 47, SCL 48. TE, touch INT and touch RST are not wired | Schematic and demo V3, ESP-IDF and Arduino `07_LVGL_Test`, agree on every pin. The MCU and display sheets use different net names, joined only by the GPIO table printed on the schematic |
| Panel controller | The product page says "SH8601/C05300" and does not say which a unit carries. The demo reads RDID1 (0xDA) and chooses an init table and a 6-column X offset | Product page, demo |
| Touch | The product page says "FT3168/FT6146". The FT3168 datasheet v0.6 has no register map | Evidence for FT5x06 compatibility is precedent: the demo's reads of 0x02 to 0x06 and a Waveshare BSP's note |
| USB | USB-C goes straight to GPIO19 and GPIO20 through 22 ohm. There is no USB-UART bridge. UART0 is on J10 | Schematic |
| Battery ADC | GPIO4, not GPIO5. `docs/10-display-ui.md` corrected | Schematic, demo's ADC1_CH3 |
| GPIO42 (`OLED_EN`) | Reaches the panel only through R9, marked NC. R2 holds enable high and the firmware leaves GPIO42 alone | Schematic |

Not established: which panel and touch controller the owner's unit carries, what a real CO5300
returns (the datasheet says 0x33, the vendor constant says 0xFF, and 0xFF is also what an undriven
line reads), FT3168 register semantics, and the mounting orientation.

### Traps that would have compiled and then failed on the panel

All fixed before the first compile succeeded, and none of the fixes has been observed working.

- `lv_obj` gesture bubbling delivered swipes to the screen, not the root, so swipes never fired.
- Brightness used a bare `0x51` instead of the 32-bit QSPI command encoding.
- `esp_lcd_panel_io_rx_param` reads D1 and the panel answers on D0, hence a bit-banged ID read.
  The firmware frames it with CS per the datasheets; the vendor leaves CS low.
- The registry driver's default init sequence is not for this panel.
- A 3.5 KB main stack would overflow in LVGL. It is 16 KB now.
- `apply_palette` invalidated whole widgets on every update.
- Partial areas were not rounded to even boundaries.

### Choices made here, and why

- **The pin sign-off moved from build time to boot time.** `make ci` has to compile the display
  code, and an `#error` until a person signs off made that impossible. The firmware now builds
  unconditionally and, until `OBDUCK_GAUGE_PINS_VERIFIED` is defined, logs why and touches no
  panel or touch GPIO. The macro is still the owner's and nothing sets it.
- **The sign-off is read through `const volatile bool`.** Without it the optimiser deleted the
  display path and the build "passed" at 348 KB without linking LVGL at all.
- **Two controllers with selection at boot.** The brief for this work asked for it where cheap,
  and that brief was written without having read D-036 or `docs/03-hardware.md`, which say one
  controller and no detection. `docs/10-display-ui.md` was rewritten to what is built, so it
  disagrees with D-036 until the owner decides. See the handover's open decisions.
  *Resolved 2026-12-22 by D-071: the owner's first unit is a CO5300.*
- **The flush blocks on a semaphore given from the DMA ISR**, so LVGL code in flash never runs
  from an ISR once provisioning writes flash. It gives up rendering during DMA, so the second
  partial buffer buys less than it would otherwise.
- **The demo shifts pixels every 30 s** so that the check takes seconds. The shipping three-minute
  default in `gauge_ui` is unchanged.

### Build surprises

C++ rejects the drivers' designated-initialiser macros, so those configs are filled by hand. LVGL
9.6 deprecates `lv_obj_add_flag`. A stale `sdkconfig` silently ignores changes to
`sdkconfig.defaults`; the one in the tree said 2 MB flash and was deleted. The vendor demo's own
`sdkconfig` says 4 MB on this 16 MB board.

## R3 — the device half and the command-line tool — 2026-11-08 *(host-proved and compiled; no board has run it)*

Completes everything in R3 that does not need a board, and wires both applications.

### What was built

| Piece | Where |
|---|---|
| Power-cut-safe flash staging: record, progress bitmap, scrub at boot | `FlashStagingStore` in `lib_firmware/components/provisioning` |
| Device state and identity for `Hello` | `device_state` in the same component |
| A host device behind a pseudo-terminal | `provisioning/test/provision_device_sim.cpp` |
| Record session logic (host-tested), FreeRTOS pump and TinyUSB output (device only) | `lib_firmware/components/usb_transport` |
| `esp_partition` glue, device only | `lib_firmware/components/provisioning_flash` |
| The wiring both applications share | `lib_firmware/components/product_stack` |
| Hub and Gauge wiring, partition tables | `fw_hub/main`, `fw_hub/partitions.csv`, `fw_gauge/main/gauge_usb.*`, `fw_gauge/partitions.csv` |
| The tool: project store, session, serial link, command line | `app_console/src/provisioning/` |

Both partition tables carry `prov_a` and `prov_b` of 12 KB and `prov_stage` of 16 KB. They are
sized from nanopb's bundle maximum of 8883 B, enforced at compile time and at boot.

### Choices made here, and why

- **The Hub's second interface is a build-time choice**, product protocol by default.
  `sdkconfig.diagnostics` builds the log variant, and that image cannot be provisioned. In the
  default build failures reach the operator through `human_detail` and the fault flags. SLCAN is
  never multiplexed. The Gauge has no SLCAN, so it carries the product protocol and the log at
  once.
- **Secrets are a 0600 JSON file in a 0700 directory** the tool refuses to create inside any git
  work tree, because `SecretStore` needs Electron and the tool runs in Node.
- Decisions these imply are listed in the handover's open decisions. None has a `D-nnn` yet.

### The suites were proved able to fail

`provisioning_staging_test` was red 18 of 19 against a stub and `usb_transport_session_test` 12 of
12. `provisioning_device_state_test` was red 5 of 7; the two that passed were shown red later by
mutation. The dispatcher's four new seam cases were written with the code, so their red came from
mutation. 13 mutations on the C++ side and 8 on the Console side were each confirmed red, among
them digest check removed, data before claim, restart before queue, keys in the public file, 0644
secrets and resume from 0. Two mutants survived at first: one exposed a real gap in the
progress-hole test, which was strengthened, and one was badly chosen and replaced.

The power-cut sweep over the whole transaction takes every unit at the edges and every third unit
across chunk bodies. A full-resolution run also passed, in about 15 s.

### Surprises

- `make` went red with mutant behaviour after a mutation was restored within the same second as a
  build, because the objects were stale. Touching the sources fixed it.
- The product interface buffers the `V\r` SLCAN probe with no delimiter, so the tool sends a 0x00
  before `Hello`.
- The tool has to install its response waiter before writing: a fast device answers before the
  write completes.
- PTY hangup differs by OS: macOS returns read 0 with POLLHUP and Linux returns EIO.
- A `back()` on an empty reply vector in a test crashed and looked like a hang.

### Cost

About 18 KB of extra static memory plus heap on the Hub. The Gauge keeps the buffers in PSRAM. Hub
image 324,816 B in a 1 MB partition, Gauge 756,096 B in 3 MB.

### Flash writes against the running display

Verified from source and the linked ELF: `panel.cpp` sets no `intr_flags`, so the LCD SPI interrupt
is masked while the cache is off, which is what keeps its flash-resident callback safe.
`on_color_trans_done`, `spi_intr` and `xQueueGiveFromISR` are in IRAM. The display buffers are
internal DMA memory. Assumed, unmeasured: a slow sector erase, 400 ms at the datasheet maximum, may
exceed `FLUSH_TIMEOUT_MS` of 200 and count a harmless flush timeout during provisioning.

### Commands actually run

`make ci` on v5.5.5: 33 host programs and 456 cases, 166 schema tests, 23 Console files and 313
tests, lint clean, all three firmware builds, no compiler warnings. *Corrected 2026-12-22: the
compile check had one warning this run never printed, because an earlier build had already
compiled the file; a clean clone showed it. See the G1 section below.* Both applications were then
built again from a blank configuration in a scratch directory: the resulting `sdkconfig` matches
the tree's exactly, and the Gauge image is the same size.

### What none of this proves

- **No board has run any of it.** See the handover's list for the items, which is kept current.
- **The PTY test proves the protocol, not the USB.** It runs the real tool and the real firmware
  stack, and replaces TinyUSB and flash with a pseudo-terminal and memory.
- **R3's exit is not met.** It needs a Hub and a Gauge provisioned by the tool on real boards and
  rebooting into the new configuration.
- **Neither device uses what it stores.** The renderer stays on the embedded dictionary and no
  radio reads the keys. That is step 5.

## Step 3 on the board, display off — 2026-12-22

The Gauge firmware on the Waveshare 1.43 board for the first time, with the pins not signed
off, so no display GPIO was driven. The board came with its factory firmware, which left the
S3's built-in USB-Serial-JTAG port in place, so the first flash needed no buttons.

**The embedded dictionary was refused.** Every widget reported `BLOCKED` under
`DICTIONARY_UPDATING`. `EMBED_TXTFILES` appends a NUL, the length taken from its symbols counts
it (1,843 bytes for a 1,842-byte file), and the canonical parser requires the last byte to be a
newline. Invariant 1 did its job and rendered nothing, but the step 3 demo would have shown a
blank screen once the display was on. `fw_gauge` now uses `EMBED_FILES`. The refusal was logged
once at boot, before any host had the port open, so it was never seen: the periodic status line
now carries the dictionary's state.

**The owner asked to keep the built-in port** for flashing, which TinyUSB had taken. The Gauge
now serves the product protocol on it, with a diagnostics build that gives it to the log
(D-070). The test that pinned TinyUSB in both firmwares now asserts the reverse: TinyUSB in the
Gauge's manifest would take the port away again and still build. The test was shown failing
with TinyUSB put back.

**Flashing over the built-in port cost four attempts, for four different reasons.**

- Entering download mode by the buttons and then flashing with esptool's default reset: the
  reset rebooted the chip into the old TinyUSB image, whose own USB replaced the port in
  mid-handshake (`Device not configured`).
- With `--before no_reset`, a bare `python` was a system Python 3.14 without esptool. The
  error went to a filtered output and was missed.
- After writing, the RTS reset brought the chip up in download mode (`boot:0x0`), whether or
  not the default reset had run first. The watchdog reset boots the application (`boot:0x8`).
- The port buffers output while no host reads it, so a reader opened later sees a stale ROM
  banner first. One was mistaken for a reset the reader had caused.

Once the new firmware was on the board, esptool reached download mode through the port with
the application running, and the watchdog reset returned to the application: no buttons.
Opening the port with DTR and RTS low resets the chip into its application, which is why the
log is read from the first boot line.

**What the log showed**, diagnostics build: the ROM banner, the partition table with
`prov_a`, `prov_b` and `prov_stage` where `partitions.csv` puts them, then dictionary
`obduck_mvp` rev 1, 8 signals in 3 groups, identity `cd494d90…`, the same identity
`gen_schema.py` reports. Three of four widgets resolved. `engine_rpm`, `coolant_c` and
`vehicle_speed` carried moving values; `oil_pressure_kpa` was `UNAVAILABLE`. When the demo held
coolant's group at 20.8 s, the widget kept its last value with a growing age, 240 ms then
1,250 ms, and showed `NO_DATA` from 23.0 s while the others kept updating. Burn-in shifts were
logged. Internal RAM free 240,711 B, lowest 208,680 B; main stack free 7,932 B.

**Not proven:** anything on the panel or touch, which need the sign-off; provisioning over the
built-in port with the real tool, including whether the reset on opening the port gets in its
way; and the Hub, which keeps TinyUSB and the buttons.

## Step 3 on the board, display on — 2026-12-22

The owner signed off the pins without a meter: the unit is in an enclosure, so the evidence is
the vendor schematic and demo code agreeing on every pin and the unit's factory firmware having
driven its panel. The firmware's own checks would have caught a wrong pin: it reads the panel ID
and the touch controller before driving anything further. The sign-off comment says all this.

**Panel.** `RDID1` read 0xFF on all three bytes, so the firmware assumed CO5300 and said so
loudly. The picture showed no 6-column shift, which a SH8601 driven with CO5300 settings would,
so the unit is a CO5300. D-036's "definitively SH8601" is wrong for the owner's first board. The
picture is the right way up and the colours are right; the vendor demo's 90-degree software
rotation was not needed.

**Touch.** The FT3168 answers at 0x38 (`A3=0x64 A6=0x04 A8=0x11`) and works through the FT5x06
driver: 15 presses at plausible coordinates, and swipes switch between the demo's two views. An
I2C read fails about every 4 s, touched or not. The driver's tuning-register writes at init,
which the vendor demo does not make, are the first suspect.

**The needle stepped, at about 12 fps, and three causes were measured one at a time.** Raising
the CPU from 160 to 240 MHz and the optimisation level from `-Og` to `-O2` gained only about a
quarter. Letting LVGL draw the next chunk while the previous one transfers, through LVGL 9's
flush-wait callback, and keeping the main loop on a fixed 20 ms cadence, took it to about 28
fps. A new pixels-per-frame counter then showed about 110,000 pixels a frame, half the screen:
every value update set the indicator's opacity style, and a style change invalidates the whole
object. Setting it only on change brought a frame to about 6,500 pixels, 7.5 ms on average and
about 14 ms at worst, and 40 to 45 fps, where the 50 Hz loop and the dirty-epsilon set the
ceiling. The owner confirmed the needle is smooth. `apply_palette`'s comment had warned about
exactly this; the opacity call sat outside it.

**Colours, at the owner's request.** LVGL's default arc colours had shown through as navy on
light grey. The dial is thicker and orange on a dark track, values and labels are orange with
the labels slightly dimmer, and NO DATA is red. The labels had been drawn at 60% opacity on top
of their muted colour, under 40% bright in effect; raising the colour alone barely helped until
the opacity went.

**Provisioning ran with the display on.** The default build after the sign-off drives the panel,
and the Gauge was provisioned on it: flash writes and rendering coexisted with no reset. Flush
timeouts during the write were not looked at.

**Opening the port without touching DTR and RTS** does not reset the chip; opening it with both
set low resets it into the application. The touch counters were read the first way.

## The ctl decisions recorded; the transport not built — 2026-12-22

The owner approved D-074 (the ctl transport), D-075 (Echo) and D-076 (a fixed ESP-NOW PMK). The
agent building the transport stopped when the session ended, at a clean point: the decisions are
recorded with the docs/14 rewrite, Echo is in `control.proto`, `link_espnow` sets the PMK, and vector
class 13 (`radio_ctl_fragment_v1.json`, 27 valid frames and 29 refusals written with `struct.pack`
from docs/14's tables) is checked by a separate decoder that fails on a corrupted copy. Nothing
half-built was left in the tree.

What implementing the drafts showed, recorded in the handover's open decisions so the next session
settles them before writing the transport: D-074's index rules contradict its own ACK and NACK
frames; how a multi-fragment request ends is ambiguous; several frame-level details are unspecified;
critical is marked twice; and Echo's `BUSY` stretches the registry. The single-fragment request can
never reach `RETRY_EXHAUSTED`, because its sends fall at 0, 60, 180 and 420 ms and the 500 ms deadline
comes first.

Two smaller findings. D-075 did not grow `CtlEnvelope.body`, which at 200 bytes could not carry a
1024-byte echo; it is now 1034, not 1033, because nanopb pads an odd-sized bytes array and would then
accept 1034, which a test caught. And ESP-IDF 5.5.5's real default for encrypted ESP-NOW peers on
the esp32s3 is 7, not the 6 that `esp_now.h`'s stale macro and the draft both say.

## Step 4 bench and step 4b Bridge on the boards — 2026-12-22

**The bench** (`5fbe890`, `6b1c2de`) ran on the Hub's Nano as role A and the Gauge board as role B,
both flashed without buttons. The owner's sessions were driven by a script holding both ports, in
`bench.py capture`'s log format.

- Both boards passed all 81 cases of vector classes 1 to 8. The radio formats agree on hardware,
  not only on the host.
- At ESP-IDF's 160 MHz and -Og, encode and seal passed but open and decode failed the 1 ms gate at
  the tail: p99 0.96 ms, max 1.76 ms. At 240 MHz and -O2, the Gauge's production settings, encode
  and seal ran at p99 0.37 ms and open and decode at p99 0.39 ms, max 0.63 ms, over 130,000 frames.
  Open costs about twice seal, because `aead_open` runs two passes (the handover's code-review item 2);
  that is now a measured cost.
- 38 minutes at 60 Hz: p99 inter-arrival 33.7 ms, longest gap 125 ms. Live-data loss was about 6 %,
  with bursts of at most 5 frames; the report's "missing" count also includes the counters the
  beacons consume. The first 0.3 s of the long capture held stale records left in board B's USB
  buffer from before the capture, which looked like a 43-second outage; the report tool should drop
  records buffered before a capture starts.
- Every traced allocation came from `wifi_malloc`: 8 bytes per send on A, a frame-sized buffer per
  receive on B, each freed. Free heap was identical at the start and end of the 38-minute run on both
  boards. The gate as written counts these; it needs rewording to "none in our code, and no growth".
- The channel scan heard 9 networks on channel 6, the bench's, and one at -33 dBm on channel 7.
  The sweep delivered every probe on channels 1, 2, 3, 4, 10, 12 and 13, and lost probes on 6, where
  the signal was also 19 dB weaker than on channel 1. Shortlist for step 9: 1, 10, 3.
- Known report-tool defects, left: keys cut at 19 characters, the widest per-second line can lose its
  trailing fields, and records buffered before a capture are counted.

**The Bridge** (`2c0af46`) ran on a second Nano, MAC 44:bd:8d:7a:a0:e0, which arrived running
Espressif's default TinyUSB image, so its first flash needed BOOT and RESET. The Hub, reflashed
without buttons, kept its revision-2 configuration and began broadcasting. The tool provisioned the
Bridge as `bridge-1` at revision 2, and `watch` showed the Hub's values with the Hub's times and
per-group ages, the dictionary identity matching the Hub's, and the held group as STALE with its age
climbing and its values as `--`, while the other groups updated. Flashing it, esptool's watchdog reset
raised "Device error" as the board left the bus, after all three images had verified; flash_board.py
reports that as a failure.

**Choices the Bridge build made where the specification is silent, to record:** dict_id is bound from
the Hub's ProjectBeacon, because a receive-only Bridge never joins; 500 ms with no RT frame makes
every group stale; a group is stale on its strictest member's max age while each signal's own value
stays shown until its own max age, so a half-stale group can show STALE beside numbers; times and
ages are the Hub's. The simulated source sweeps every signal from 0 to 100, so RPM never passes 100
and the voltage reaches 99 V.

## R3 on the Hub, and button-free flashing for it — 2026-12-22

**The Hub's default build ran on a board for the first time, and looked hung.** Neither port
answered, not even the SLCAN version query that had worked that morning in the diagnostics
build. A product-debug variant, product protocol on the second interface and the log on the
first instead of SLCAN, answered `Hello` at once, which moved the suspicion to the one thing that
had run first against the default build: the new bootloader trigger.

**The trigger stalled the bus.** The log showed the 1200-baud request arriving, four times, since
macOS sets the line coding repeatedly on open and close. The Hub then handed the PHY to the
USB-Serial-JTAG controller and restarted into download mode, but the host never saw it leave: no
disconnect, so the old TinyUSB device and its ports stayed listed and answered nothing, and the
bootloader behind them was never enumerated. The fix drops off the bus with `tud_disconnect()`,
waits 300 ms, and only then switches the PHY and restarts. Repeated requests are ignored once one
is under way. With that, `tools/flash_board.py build/fw_hub` reflashed the Hub with no buttons.

**A port's name does not identify a board.** The owner unplugged the Gauge and put the Hub in the
same socket, and the Hub's bootloader came up as `/dev/cu.usbmodem2101`, the name the Gauge's
port had had. The first version of the script, and the session's own watcher, looked for a port
that was new by name and never found it. The script now matches the bootloader to the Hub by the
chip's MAC, which the ROM's USB-Serial-JTAG carries as `44:BD:8D:7C:2E:04` and the Hub's TinyUSB
ports as `44BD8D7C2E04`. A test with the Gauge's port present asserts it is never chosen.

**The tool reported a failure for a commit that had succeeded.** The Hub accepted the bundle at
revision 2 and restarted, as transaction step 6 requires; the tool then printed `failed: the port
is not open`. Its reconnect opened the port just before the Hub's restart removed it, and the
SLCAN probe written before `Hello` went straight to the link, so the vanished port surfaced as an
ordinary error, not a lost link to retry. The Gauge never showed this because its built-in port
survives a restart. `connect()` now treats both of its writes as able to lose the link, and a
fake device that vanishes under the first write after a commit reproduces the Hub's timing; the
test failed before the fix. The fix has not been re-run against the Hub, because provisioning it
again would move the project revision past the Gauge's.

**R3's exit is met.** `status` afterwards: the Hub provisioned at revision 2, with the device ID
the bench project reserved for it and the Gauge's project ID.

## Gate G1, closed by a clean-clone run — 2026-12-22

The owner chose a clean-clone `make ci` over hosted CI. G1's exit wording in `MVP-PLAN.md` now
says so. The run was on `main` at `1d3d965` with ESP-IDF 5.5.5 and Node 22.23.3:

```
git clone /Users/vazkus/workspace/esp-obd2-ecosystem /tmp/obduck-clean
cd /tmp/obduck-clean && python3 tools/vendor_nanopb.py --fetch && (cd app_console && npm ci)
. ~/esp/esp-idf-v5.5.5/export.sh && make ci
```

Then check the output for `SKIPPED` and `warning:`. Both must be absent. In this session the
first run came before the fetch and the install; the two generated-code checks it skipped
were then run on the same clone and reported up to date.

**The clean clone found two things the working tree hid.**

- `make schema-validate` skips its nanopb and ts-proto staleness checks, and exits 0, when the
  generator has not been fetched or the Console's packages are not installed. `make ci` runs it
  before `console-build`, so on a fresh clone the ts-proto check is always skipped. The hosted
  workflow's schema job would skip both, because it neither fetches nor installs. Hence the
  steps before `make ci` above.
- The compile check had a `-Wpmf-conversions` warning: `compile_check_main.cpp` converted a
  member-function pointer to `const void*`. The 2026-11-08 runs never printed it, because an
  agent had already compiled that file and `make ci` rebuilt incrementally. It now keeps the
  member pointer, and `nm` shows the linker still resolves `ProductPump::start`. A claim of
  "no warnings" needs a build from scratch behind it.

The two `-Wunused-function` warnings in the Hub's diagnostics build were fixed at the same
time. From-scratch builds of the compile check and of both Hub variants now print no warnings.

## D-077 settles the ctl transport's open points — 2026-12-23

The owner approved fourteen answers, recorded as D-077, before any transport code was written.
That followed the rule the drafts set: a byte-level choice made quietly in bench code would
have frozen it by accident. `docs/14` § CTL plane now carries them, and its "Not yet specified"
list is gone. Vector class 13 has no provisional case left; it gains bare-`CLOSE` frames for the
two new close codes, 12 `UNKNOWN_STREAM` and 13 `RATE_LIMITED`. Its separate decoder test was
changed first and failed three ways against the old file, and it fails on a copy with one byte
changed.

D-077 states two consequences beyond the fourteen points, because class 13 already tested them
as provisional: an empty `NACK` is `MALFORMED`, and bytes after a record are ignored (D-053).
The `control.proto` comment changes reach the generated `control.pb.h` and `control.ts`, which
carry the comments; no field or descriptor changed.

The stream-ID rule (high bit by logical address) assumes each peer knows the other's logical
address. On the radio it does, from the frame header. In the provisioning bundle a Gauge has
none: the step-5 decision in the handover's open decisions.

## D-078: a hole between D-077's rules 2 and 3 — 2026-12-23

Writing the fragmenter showed that no final message with *L* mod 211 in 208 to 210 can be sent.
Every fragment but the last must carry 211 bytes, and a `DATA|CLOSE` has room for only 207. One
fragment is too small and two need 211 in the first. An `EchoResponse` with a 200-byte payload
is 210 bytes as a `CtlEnvelope`, so the bench's own echo sizes would have hit it. D-077 was
already committed, and the log is append-only, so the fix is D-078. The owner chose it from three
options: those bytes travel in a plain `DATA` at `frag_total − 2`, and an empty `DATA|CLOSE`
follows. Offsets stay 211 × *k*. Only 208 to 210 bytes are allowed there, so the frame check can
still refuse every other short fragment by itself. Both the C++ codec and the separate Python
decoder refused the new valid frame before the change.

## D-111 to D-113, and V1 on `main` — 2026-12-29

The owner took the recommendations for Phase A's first three open questions, deferred the next
two (the stream slots, to V1-B1's bench run; one result cache or two, to Phase C's wiring), and
asked for everything on `main` and pushed. The lead built each decision.

- **D-111, the Console's AEAD** (`5d7093f`). `aead.ts` now calls `@noble/ciphers` 2.5.0, pinned
  exactly. RFC 8439's known answer lives in `aead_known_answer.ts`: `aead.test.ts` runs it under
  Node, and `verify/host_check.ts` inside Electron. With the old `aead.ts`, that check failed in
  Electron with `Unknown cipher`; with this one it passes. That run also shows that the CommonJS
  build loads the ESM-only package in Electron 41's Node 24.
- **D-112, `GetLogStatus`** (`32e1692`). The class 10 generator gains `get_log_status_is_a_read`,
  six steps, by addition only. Both runners failed it first: the Hub with `DEADLINE_EXPIRED`,
  the Console in 16 tests. The shared detail table gains code 4, so classes 11 and 16 each gain
  one constants line.
- **D-113, answers bound to requests** (`cceffe1`). docs/14 only: the Console already applied it.
- **What surprised.**
  - **`make ci`'s `npm ci` follows a symlinked `node_modules`.** The worktree had linked the main
    checkout's `app_console/node_modules`, and the first Phase A `make ci` emptied it, leaving
    the other session's Console without packages. `npm ci` in the main checkout restored it from
    its own lockfile. Recorded as an environment trap.
  - **This session's shell has `ELECTRON_RUN_AS_NODE=1`**, set by VS Code, so Electron first ran
    as Node and `verify:host` failed for a reason unrelated to the change.
- **What it does not prove.** The class runners still run under Node only. In Electron, only the
  known answer has run on `aead.ts`. Nothing carries a `LogStatus` body yet (V1-B4).

Gates: make ci on `cceffe1`, with no compiler warnings: host ctest 89 of 89 and the same under ASan
and UBSan; tools/run_tests.py 453 (5 font checks skipped); vitest 2,862 in 84 files, with
typecheck and lint clean; every firmware target, the Bridge's no-send check, no key material.
`npm run verify:host` passed inside Electron 41.10.7.

## V1 Phase A: classes 10, 11, 12 and 16 in code, and nine pairwise peers — 2026-12-29

The first V1 batch, from [`execution/05-v1-handoff.md`](execution/05-v1-handoff.md)'s Phase A.
Four agents built it in worktrees, all from `76ad900`. The lead cherry-picked their nine commits
onto `feat/v1-courier`, ran `make ci` once on the merged tree, and rebased the branch onto `main`
at D-110. Nothing is wired into a `fw_*`
app: that is Phase C.

- **Class 10 and 11 at the Hub and the Gauge** (`e6eeb79` to `4df2d5e`). docs/14 named a
  `schema/admin.proto` that did not exist; it is now written from docs/14's field tables, and
  `test_proto.py` encodes all 120 `protoc_text` bodies of both vector files with protoc against
  `body_hex`. There are three new components:
  - `e2e_envelope`: the 52-byte header, seal and open, gate steps 1 to 6, and the challenge table;
  - `hub_admin`: the four keys from `project_admin_key`, the roster's ten checks over a pending
    record in RAM, and the runtime's eight steps;
  - `gauge_management`: `InstallManagerPeer` over a state model.

  The runners open every answer under the file's own keys, so a key-derivation defect shows in
  every scenario. They run 100 scenario steps in class 10 and 20 in class 11, and reseal 91 and
  17 requests.
- **Class 12 at the Gauge and class 16 everywhere** (`d4d329f`, `03c4b81`).
  - `srp6a` gains OBDuck's server wrapper. It draws its own 16-byte salt and verifier, so it never
    reaches ESP-IDF's 15-byte-salt defect. It refuses an out-of-range A before `esp_srp.c` sees
    it, uses one handle per attempt, and wipes the key.
  - `bootstrap` holds the frame, the record, the device state machine and a C++ requester for
    host tests.
  - `join_proof` holds the three bodies, the Hub's and the Bridge's verifiers, and the Gauge's
    prover, with every compare in constant time. The Bridge's verifier holds no broadcast key,
    no `project_admin_key` and no `device_management_root`.
- **The Console's classes 10, 11 and 12** (`3285d0f`, `ca417f3`).
  - The SRP6a client is copied from ESP-IDF's `srp6a.py`, and the bootstrap client is new. Both
    use Node's `crypto` and BigInt, with no new dependency.
  - Answers are read per D-098: only a sealed answer that echoes this request's challenge and
    transaction, or request ID, settles anything.
  - The bodies are encoded by hand: `gen_ts_proto.py` does not yet generate `admin.proto`.
- **Nine pairwise peers** (`37256d2`, `b439188`). `MAX_CTL_PEERS` is 9.
  - The Hub's roster is its own 8, with a static_assert that it stays below the peer bound, so
    the ninth slot is the Bridge's.
  - `fw_bridge` sets nine encrypted ESP-NOW peers; `fw_hub` already did. Both now refuse a build
    whose `sdkconfig` allows fewer than `MAX_CTL_PEERS`.
  - `nine_peers_test` runs a Hub-shaped and a Bridge-shaped centre over `link_loopback`.
  - Each peer slot costs 104 B in `RadioSession`, 216 B in `CtlTransport` and 16 B in
    `CtlDispatcher`. In `.bss`, `fw_hub` grows by 336 B, `fw_bridge` by 104 B and `fw_gauge` by
    104 B.
  - The Bridge's no-send build check is unchanged: the Bridge has no send path yet.
- **Each runner was seen failing on injected defects**, 42 in all; the commits list them.
  Examples: a swapped direction key, the revision checked before the cache, a replayed sequence
  accepted, A = 0 accepted, a truncated tag compare, and the open bound counted across peers.
  One plausible defect passed class 16: checking the tag before the project and verifier IDs.
  Its vectors cannot see the order of those two rules.
- **Gaps found, none decided in code.** Each agent's recommendation follows the gap.
  - Class 12's lockout delay: docs/14 defers it to docs/16, which sets none. Unbuilt; 60 s.
  - Class 12, a multi-fragment sealed message whose fragments differ in `minor`: the replace
    rule names only seq, kind and frag_total. The code takes the first fragment's AAD. Add "any
    byte 0 to 13 differs" to the rule, with a vector.
  - Class 12, fragments from two MACs before confirm: unspecified. A fragment from another MAC
    replaces the message in progress.
  - Class 12's small choices, built and unpinned by any vector:
    - the rate window counts an earlier start only under 1000 ms;
    - `window_seconds_left` rounds down;
    - `inner_type` 0x00 draws ERROR 1;
    - an esp_srp allocation failure, or u = 0, drops the request;
    - seq 0xFFFF ends the session.
  - The vendored esp_srp compares M1 with `memcmp` and frees S unwiped. Accept it: b is fresh
    per attempt, with three attempts.
  - Class 16: the Gauge's rule does not mention `version`. Say it ignores any but 1, with a
    vector. Add a vector with a wrong target and a bad tag, to fix rules 4 and 5's order.
  - Class 16, the Bridge's pending peer across its reboot: unspecified. It belongs with
    provisioning bundle format 2. `reboot()` refuses for the Bridge.
  - Class 10, roster step 8 says another transaction's pending record "is aborted and
    replaced", but the vector keeps it when step 9 refuses. Say the replacement happens at
    step 10.
  - Class 10, an expired pending record at steps 7 and 8: unspecified. Delete it at expiry.
  - Class 10, step 10 "persists" a pending record that boot deletes. Say RAM, or say why.
  - Class 11, a failed slot write, verify or activation: no answer. Use
    `INTERNAL_ERROR / CONFIGURATION_STORE_FAILED (24)`, as on USB.
  - A target with no boot identity: the code mirrors `ctl_dispatch`. Runtime commands answer
    `INTERNAL_ERROR / NONE`, and challenge requests get no answer. docs/14 should say so.
  - Vector gaps:
    - class 11 never challenges after a reboot;
    - its fixture lacks the other Gauge's root;
    - class 10 and 11 steps do not record their header overrides;
    - class 12 steps do not record sealed requests' inner plaintext;
    - two class 12 scenarios advance C's seq before the Console's first request.

    Record each in the files.
  - `GetLogStatus`'s deadline, binding a sealed answer to its request, the stream slots and the
    shared result cache are in the handover's *Open decisions*.
- **What surprised.**
  - **Electron 41's BoringSSL has no ChaCha20-Poly1305.** The Console's envelope code passes under
    Node but fails inside the app. The cipher sits behind `aead.ts` alone. This blocks V1-B2.
  - **`GetLogStatus` cannot succeed as docs/14 is written.** Its deadline must be 0, but only
    `GetStatus` is exempt from the deadline check. Both endpoints follow the check order.
  - **Nine peers against four stream slots.** With nine peers asking without pause while RT
    runs, some went unanswered for 4 s: BUSY gives no turn. A request every 100 ms from each was
    served. Nothing says how many slots a V1 Hub or Bridge needs.
  - **The agents shared one scratchpad.** One agent's injection script replaced another's, which
    left a defect and a `.bak` file in a worktree. Both were found and removed before commit;
    each agent now keeps its files in its own subfolder. Give each agent its own scratchpad path
    in the brief.
- **What it does not prove.** None of this has run on a board. SRP6a's time and heap on an S3,
  the envelopes under the radio's frame sizes, and nine native LMK peers remain unmeasured. The
  pending roster record, the Gauge's last `transaction_id` across a restart, and the result
  cache shared with USB `ExecuteCommand` are RAM models only. Persisting them is Phase C, and two
  of them wait on owner decisions.

Gates for the batch: make ci on the merged tree: host ctest 89 of 89, and the same under ASan
and UBSan; tools/run_tests.py 453 (5 font checks skipped under ESP-IDF's Python); vitest 2,845 in
83 files, with typecheck and lint clean; every firmware target with no compiler warnings, the
Bridge's no-send check, and no key material. The first run failed two generator tests:
`test_generator.py` did not list `admin.pb.h` and `admin.pb.c`, which the class 10 agent's run
of `test_proto` and `test_nanopb` alone did not reach. `5f39234` fixed it, and the targets after
the failure then ran.

## D-106: the owner's review of the designer's renders, built — 2026-12-29

The designer sent reference renders of every style, palette, kind and state, 1,540 images,
pixel-identical to our golden images where the two overlap. The firmware drew all 1,540 from the
same inputs, one agent per style compared them, and the owner chose a response to each of 13
differences on a review page. They chose to own the styles rather than send changes back (D-106).
Three agents built it in worktrees; the lead merged and ran the batch's gates.

- **Exact arc ends** (`db280a9`). LVGL's software arc casts its angles to int, so solid arcs
  ended up to 3.6 px off. The middle is LVGL's, unrounded; each end is a quad from the exact
  angle, and a round cap a disc there. LVGL takes triangle corners and disc boxes in whole pixels
  only, so ends land within about 0.5 px, not exactly. Golden pass counts did not change; missing
  plus extra pixels fell in every style with solid arcs.
- **Shaping built into the fonts** (`ecc20b5`). HarfBuzz at generation time found five of 19
  faces that shape the strings a value can show: Barlow Condensed's and Manrope's joined `--`,
  JetBrains Mono's joined `---`, and both Inters' raised sign before a digit. A sign maps to its
  raised glyph; each face has a no-data form at private-use code points, which the painter
  draws in place of `---`. The bitmap option carries the same forms. +1,104 B of image.
  needle_dial's ligature expected failure is gone. `tools/fonts` now needs uharfbuzz, which the
  system Python lacks, so `make ci` skips that half of the check as it already did for fontTools.
- **The size rule and four style changes** (`6611fff` to `9c59387`). Counts are now
  `round(length / pitch)` with ties up, the same function in all three renderers; Python's
  half-to-even and the firmware's float had split a 13.5-segment tie. Full-face counts:
  tick_scale's dial 97 ticks, its vertical bar 24; led_segments' dial 54, its column 13 (columns
  now use the bar's 12 px pitch, so "bars and columns use the same blocks" stays true).
  needle_dial's numerals are a new set of TrueType sizes (40, 32, 24, 18 px) in the value face,
  moved inward to clear the longer ticks; its label sits above the pivot. The g-force plot grew
  7.6 % in radius, not 10 %: past 0.24 the dot's halo and the over-range chevron leave the safe
  circle or the ring meets the reading. gen.py now asserts the badge zone too. fine_line follows
  the size steps gen.py draws, and its golden count rose from 58 to 76 (Console 64 to 84).
- **What surprised.** Two sessions appended a D-106 within minutes; the later one became D-107.
  The owner's choice to keep needle_dial's numerals in `blocked` was not in D-106, so docs/18's
  `blocked` row now counts the printed scale as static chrome.
- **What it does not prove.** Nobody has looked at any of it on the glass. The new tick and
  segment sizes are a judgement about the panel made from arithmetic; the GV7 board run should
  check them, and the arc ends' nine LVGL draws per arc have not been timed on the Gauge.

Gates for the batch: make ci, host ctest 82 of 82 and the same under ASan and UBSan,
tools/run_tests.py 451 (5 font checks skipped under ESP-IDF's Python; gen_gauge_fonts.py --check
and test_gauge_fonts passed with uharfbuzz), vitest 2,354, every firmware target (fw_gauge
1,542,256 B), no key material.

## GV8's four leftovers, and GV10 deferred — 2026-12-29

Three were small changes and one was already built.

- **`test_support.ts`** is kept out of `dist` by `tsconfig.json`'s exclude (`48dabf6`). The
  name stays, so no test import changed; the typecheck config still includes it.
- **`gen_gauge_styles.py --console-styles`** writes the Console's copy of `gauge_styles.ts`
  (`996de02`), the pattern `gen_schema.py` already used for the Console's signals. The schema
  copy stays. The generator's tests now always pass the flag: without it, a test that edits a
  style and regenerates would have rewritten the Console's real copy.
- **"To fix" rows select their gauge** (`3064173`). `other_validation_errors()` resolves a
  validator error's path to its view and widget, as `check_design` did for the mapped codes.
  The panel used to find those errors by comparing message text; it now goes by code.
- **The physical-size toggle** was already built by the restructure (`8ed7cc8`), to
  `EDITOR_NOTES.md`'s rule: 1.43 inch at 1.43/1.75 of the panel, each held to the room there is.
  Only the box was open.
- **What it does not prove.** Nobody has looked at the Issues panel's new select buttons in
  the running Console; the change is held by types and the new host test.

**GV10 deferred** (owner, 2026-12-29). Same resolution means the layouts carry over, but not
that this firmware drives the board: the profile names a board and controller, and
`board_pins.hpp` is the 1.43 inch SKU's. The 1.75 inch board stays a target (D-100) and is no
longer a blocker of GV11.

## The ctl transport's design review, and D-107 to D-109 — 2026-12-29

An agent wrote `reviews/ctl-transport-design.md` for an outside expert: the transport, its link
and security, dispatch, bounds, verification and 21 questions. Writing it found two errors in our
own records, fixed by D-108 (the V1 Bridge also forwards bootstrap frames) and a corrected
handover (single-frame `ctl` had run on boards since 2026-12-26). A second agent then fixed the
review's eight findings (`8dd242d` to `715de40`), under D-109.

- **What surprised.**
  - The budget allowed 240 `ctl` frames a second, about 80 % of the channel at 1 Mbps; docs/14
    called it "well below ESP-NOW's capacity". The cap is now one frame per RT frame while RT runs.
  - Learning a restart from the boot nonce changes one guarantee: the answer from a rebooted
    responder now completes the stream, so a request may have run twice across that reboot.
    Commands are idempotent and the boot nonce check bounds it.
  - The open-rate limit (about 4 a second) is now tighter than echo's 10-a-second bucket.
- **Chosen in the code, with no decision entry yet:** RT counts as running for 250 ms after its
  last frame; a lost send report is released after 50 ms; the responder counts its closes over
  1.5 s. A slow-RT Hub (5 Hz) gets about 5 `ctl` frames a second; a floor may be wanted.
- **Not proven, on the board:** airtime and RT inter-arrival at the cap, every send report inside
  50 ms, and the extra runner wake per send report.

## The image batch, and D-105: format 2 frozen and format 1 retired — 2026-12-29

Two agents. One regenerated the golden images for the gen.py fixes the owner approved
(`fde8071` to `9af5e4a`); the other froze format 2 and removed format 1 (`998e442` to
`4053d36`). The Identify fix (`22f0c99`) rides in the same batch.

- **What surprised.**
  - Unrounded dash lengths alone left about a pixel of drift: each dashed arc's ends and radius,
    rounded to 0.1 px, also moved its pattern's start. Writing arc ends and radii unrounded
    cleared that, and also the "SVG cannot place a 180° arc" failures, which were the same
    rounding, not an SVG limit.
  - Playwright 1.63.0's Chromium is 153, not the 159 gauge_gen's README named.
  - glow_arc's glow could not narrow without changing its look, so its ring moved in instead,
    by 4 % of the dial: the same ring and halo, 9 % smaller.
  - The handoff was stale about format 1: no format 1 decode path was left in the firmware or
    `display_studio`, and `gauge_layout_validation_test.cpp` no longer read the format 1 IR.
  - `check_preview_golden.cjs`'s scale and colour switches never took effect, because Electron
    reads them before the script runs; it now relaunches itself with them.
- **What it chose.** Class 17's `format_1_bundle` case stays, written field by field since
  protoc no longer knows format 1, because the firmware and Console tests use it to prove a
  format 1 bundle is refused. The Console still migrates saved format 1 documents. The V2 names
  stay (D-105).
- **Held:** fine_line's size steps and needle_dial's blocked numerals, on branch
  `gaugev2-held-for-design-review`.
- **Not done:** the root's `GAUGE-UX-plan.md` and `GAUGE-UX-progress.md` still name format 1;
  they are work logs, not current-state documents.

## D-101 in the Console, and D-104's settings mode — 2026-12-29

Two agents, in parallel. The Console now holds the project's Gauge brightness and sends it with
every install (`7fe19ff`). The Gauge has its settings mode (`a4c1ee2`, `a843625`, `92776eb`).

- **What it chose.**
  - A Gauge outside the open project gets the level unset, because D-101's "every bundle it
    compiles from that project" covers the project's own Gauges; otherwise another car's Gauge,
    installed while this project is open, would take this car's level. docs/14's producer rule
    and docs/10 say so.
  - The field is added inside project format 2, not a format 3: a missing field has one
    meaning, and a format change would stop an older Console opening the project once a newer
    one saved it.
  - Settings pages use the layout's palette, not the system screens' greys: the accent makes the
    button readable at a glance. rounded_ring's first palette makes the Exit button red.
- **What surprised.** LVGL 9.6 sends a short click when a finger lifts after a swipe, and can
  send a swipe after a long press, so one press could page and tap at once. `PressInputs` makes
  one press one input.
- **Not proven, on the board:** the long-press and swipe thresholds, vertical swipes and taps on
  the FT3168, and the touch routing, which has no host test. The IdentifyGauge pattern takes no
  touches, so a long press can still open settings mode under it, as before.

## D-103 and larger neighbouring screens in the designer — 2026-12-29

The owner asked for two designer changes, and an agent built them: the screen strip, then
D-103.

- **Neighbouring screens** are a share of the selected screen's full size: two each side only at
  half size, one each side from half down to a third (never under 80 px), and none below that,
  where the counts stand for them. The selected screen keeps its full size and stays centred. At
  1440 px a neighbour is 147 px, against 72 px before. At 1280 px and narrower with the 1.43 inch
  target, no neighbour fits beside a 381 px screen, so only the counts show; one neighbour there
  would cost the editable screen about 20 %.
- **One style and one palette per layout (D-103).** The Look column restyles every gauge on every
  screen in one undo step, and every new gauge takes the layout's record. A document with more
  than one is brought to its first gauge's look when opened, with a 9 s notice naming each gauge
  that changed. Removed: the per-screen restyle, "apply to this gauge only", the styles counter,
  and the BORROWED_PALETTE issue, since the Look column already notes a borrowed palette where it
  is chosen.
- **What surprised.** `schema/gauge_catalogue/EDITOR_NOTES.md` is written from
  `tools/gauge_gen/EDITOR_NOTES.md` by `catalogue.py`, and no check compares them. The agent
  edited the schema copy only; the main session copied it back, so a regeneration keeps it.

Gates after the merge: Console build, tsc, eslint, vitest 2,343 in 80 files;
`tools/run_tests.py` 452.

## D-102: the value fonts in TrueType — 2026-12-28

The owner chose TrueType after the spike's figures were read again, and an agent built it
(`6bb2282` to `f2ba324`). Every palette now draws its own face: needle_dial went from 31 to 89
of 104, glow_arc 28 to 80 of 86, flat_block 25 to 80 of 95, led_segments 29 to 83 of 102,
tick_scale 27 to 78 of 86 and fine_line 28 to 56 of 86. rounded_ring stays at 103 of 107 in
both font builds. `fw_gauge` lost 170 KB, to 1,531,952 B.

- **What surprised.**
  - Tiny TTF's glyph box is one row taller than stb_truetype's, so every glyph sat one row high.
    TrueType glyphs are drawn one row lower; each digit's ink is then within 1 px of
    lv_font_conv's.
  - The font generator took a kerning pair's first record across all lookups, even a zero one.
    Inter keeps a zero for (0, .) in one lookup and −52 units in another, so its "0.85" came out
    7 px wide. The subsets read kerning as Chromium does. The bitmaps keep the old reading, so
    the bitmap build's bytes stay the same, and Montserrat's labels still lose 534 pairs to it.
  - LVGL's allocator takes a block from any pool. The 3 MB of PSRAM pools guarantee room for the
    caches, not that they land in PSRAM rather than the 40 KB internal pool.
  - The firmware does no shaping, so Barlow Condensed's `--` ligature and Inter's raised minus
    are not drawn; five golden cases fail on it.
- **What it chose.** Text is placed and repainted by the union of the glyph set's ink, computed
  once per font; for a bitmap, lv_font_conv already trims the line to it, which a test asserts.
  A font per face and step is made on first use and warmed, so nothing allocates after a face's
  first frame. One host configure builds both font builds, each with its unit, budget and golden
  tests (80 ctests).
- **Not proven, on the board:** the first-draw cost of a face (about 21 ms at 140 px on the
  spike), the 10 KB main stack while glyphs are rasterised, the PSRAM pools coming up, and LVGL's
  assert if they ever run out.

## GV9: the other six styles' indicator modes — 2026-12-28

Two agents drew the six styles in parallel, one with the needle, segments and tick fan, the other
with the glow, square caps, fine_line's pointer and the strip's plots. The second finished first;
the first merged its work before reporting, and the main session fast-forwarded to `cb53d06`.

- **What surprised.**
  - The harness had judged every style in `rounded_ring`'s tables, so no other style could pass
    whatever it drew (`477b3b1`). The real starting point was about 25 cases a style.
  - Two stale-pixel bugs, each found by the new test that every style's change ends as a whole
    repaint: a square arc end's anti-aliasing reaches past its angle, and LVGL draws an arc to
    whole degrees, so a short repaint could leave its end a degree behind.
  - A tick is 0.9°, finer than LVGL's arcs, so each dash is a short LVGL line, drawn only inside
    the area being refreshed.
  - gen.py rounds dash lengths to 0.1 px, and the patterns drift apart along a sweep. The firmware
    copies it, as the Console already did, so the images match; whether to keep it is a question.
- **What it chose.** A segment or tick fan is one dashed primitive, because a fan of 270 ticks
  would overflow the fixed list of 112. A needle is a new four-point shape, drawn as three
  overlapping triangles to avoid a seam, and repainted as slices. A dashed style's repaint may
  differ from a whole redraw by one anti-aliasing step at a dash corner.
- **Where it stands.** All seven styles are ctests. Most failures are the value text in a font
  the image lacks; the rest are listed with their causes. `fw_gauge` is 1.70 MB, 54 %.
- **Not proven:** the draw cost of a 270-tick fan and of a needle sweep on the board.

## D-101's bundle field, end to end — 2026-12-28

An agent carried `brightness_percent` through the schema, class 17, the three validators and the
firmware (`31b42d7`, `6cb1dd4`). The Gauge takes the active layout's level at boot; since a
commit restarts the Gauge, that is every activation.

- **What surprised.**
  - nanopb counts a `uint32` at its widest, so the bundle's size bound grew 6 bytes, to 31,308.
    The partitions do not move: a slot's 8 sectors and the staging bitmap's 2 still hold it.
    The bound's other copies moved with it, `usb_object_exchanges_v1.json` included.
  - `docs/14`'s order within a step named only styles and views. It now says styles, then the
    bundle's own fields, then views, which is where all three validators already judged
    `default_view_index`. Three refused cases pin it.
- **Beyond the brief:** a refused case at 276, which a validator that narrowed to a byte before
  checking would read as 20. `gauge_ui`'s model check refuses an out-of-range level too, and an
  invalid or unset level gives the built-in `0xA0`.
- **Not built:** the Console's project field, its control, and the install compile passing the
  project's level, so today's Console installs leave the level unset.

Gates in this checkout after the merge: four generators' `--check`; `tools/run_tests.py` 443;
`schema_validate.sh`; host ctest 71 of 71; `fw_gauge` with no warnings, 1.68 MB; Console tsc,
eslint and vitest 2,337 in 80 files.

## D-101: one brightness for a car's Gauges, and the light-face cap applied — 2026-12-28

The owner accepted the brightness recommendation and chose its details: the project holds the
level, the floor is 20 %, an out-of-range value is refused, and unset keeps the built-in 63 %.
D-101 records it, and `docs/14`, `docs/18` and `docs/10` say it.

The firmware half is built. `capped_panel_level()` gives a light-face view 60 % of the Gauge's
level, and `lvgl_build_view()` sends the panel the capped level after each build, when it
changed. A host test covers every level, and fails when the cap is ignored. `fw_gauge` builds
with no warnings. The level stays at the built-in `0xA0` until the bundle carries one.

- **Not built:** `brightness_percent` in `display.proto`, its class 17 cases and validators, the
  firmware taking the level from the active bundle, and the Console's project field, control and
  compile option. The last three wait in part for the Console restructure.
- **Not proven:** how 60 % of 63 % looks on a light face on the panel.

## GV1's leftover: the catalogue screens pinned as class 17 cases — 2026-12-28

An agent added the six `rounded_ring` catalogue screens to class 17 as encode cases, after the
owner chose to grow the fixture dictionary by the four signals they read. The generator turns a
screen into its model from `docs/14` alone, and its verdicts are written by hand. The Console's
`document_from_screen` and compiler reach the same bytes on every screen, and so does the
firmware's decoder: encode 25 of 25. A one-byte change to one case failed the firmware, Python
and Console runners. Where `docs/14` says nothing, the screens being silent on `light_face`,
`follow_group` and the default view, the generator reads the palette's `face` from `style.json`
and uses false and view 0. The agent also brought `docs/14`'s list of class 17's contents up to
date.

Gates in this checkout after the merge: both generators' `--check`; `tools/run_tests.py` 443;
`schema_validate.sh`; host ctest 71 of 71; vitest 861 in the compiler, catalogue, install and
object-message suites.

## GV7: the indicator easing, on the host — 2026-12-28

An arc end or a bar end now moves to a new value over the style's 120 ms; the text, colours,
warnings and states change at once. Each channel's scene has an eased `indicator` beside its
`value`, and the renderer draws a still-moving widget again on the next frame the cap allows.

- **What surprised.** The obvious version froze the indicator under live data. Starting each new
  easing from where the indicator was last drawn, at zero elapsed time, means a value that
  changes every frame restarts the easing at its first instant every time. A new easing now
  starts from where the last one has the indicator at that moment. Injecting the old line back
  fails `an_eased_indicator_follows_a_value_that_changes_every_tick_and_rests_where_it_stops`.
- **What it chose.** An ease-out quadratic; docs/18 gives only the time. From rest, the frame
  that first draws a new value changes its text, and the indicator moves from the next frame.
  Values are held to the scale before easing, so an indicator past the end does not spend its
  easing out of sight. A burn-in shift or a view build snaps every indicator.
- **What it costs.** The eight-widget scripted run sends 361k px/s with the easing, against 360k
  without, at the 30 Hz cap. The golden harness is unchanged at 103 of 107, because a fresh
  build draws every indicator at rest.
- **Not proven:** how it looks at 30 Hz on the panel.

## A review of the Gauge v2 handoff, against the code — 2026-12-28

A review compared `execution/04-gauge-v2-handoff.md` and `04-gauge-v2.md` with the code at
`46d2995`. Its corrections are in both files. Three findings change the work:

- **The light-face brightness cap never reaches the panel.** `GaugeRenderer` computes 60 % at
  each view build, and `lvgl_brightness_cap_percent()` returns it, but nothing calls
  `panel_set_brightness()` with it. The panel stays at `DEFAULT_BRIGHTNESS`, `0xA0`, which is
  already 63 % of the maximum, so a 60 % cap of the maximum would barely change a light face.
  The board run cannot judge the cap until it is applied.
- **There is no long-press menu.** `OPEN_MENU` only logs. "Reset peaks" first needs the menu
  that `10-display-ui.md` describes.
- **GV1's catalogue encode cases are blocked by the fixture dictionary.** The six `rounded_ring`
  screens read eight signals. The class 17 fixture dictionary has four, so four channels would
  boot `UNAVAILABLE`. Growing the dictionary changes its hash and every case's bytes.

The GV8 item "a validator error carries no widget ID" is narrower than it reads. The codes in
`design_check.ts`'s `BLOCKED_VALIDATION_CODES` already become issues with their widget. Only the
rest are bare messages.

## The Console restructure, steps 1 and 2 — 2026-12-28

One agent built steps 1 and 2 of `execution/console-ux-redesign.md`. It was stopped before step 3
because the owner was waiting; one agent doing three steps, with screenshots at three widths
each, had run for nearly two hours. Vitest grew to 2,279 tests.

- **The app bar:** the three tabs with Lucide icons, icon-only below 760 px, and the theme switch.
- **The status bar:** a badge per OBDuck device, the project and its revision, and the save state.
  Clicking a badge opens its expanded row on Project & provisioning.
- **Device rows:** collapsible. Other vendors' ports sit behind "Show all serial ports".
- **The toolbar:** Layout ▾ (New, Open sample screen, Import, Export, Save draft), the layout's
  name, undo and redo, the issue count, and Install.
- **Screens side by side,** in swipe order, with + after the last; PageUp and PageDown step
  through them.
- **Properties with nothing selected:** the screen's name, a 1.43 | 1.75 size toggle, snap, and
  the counters. The display-profile select is gone, because installing retargets to the Gauge's
  panel.
- **Lesson:** split UI work into pieces that each land within about 30 minutes.

## The Console's Install dialog — 2026-12-28

An agent replaced the right column's Install tab with a dialog opened from the top bar, in about
35 minutes (`fc72b62`, `cb78151`). Vitest grew to 2,268 tests.

- **What it does.** It polls for Gauges every 2 s with the existing discovery and lists only
  Gauges, by Hello. It reads each Gauge's dictionary hash from `GetStatus`, and installs **with no
  project open** when that hash equals the SHA-256 of `sigdict_canonical_v1.txt`. It compiles
  for the Gauge's own device ID, hardware string and panel. Bundles for a Gauge that is in no
  project go in the Console's own `layouts/` folder, so "Restore the previous layout" works there
  too. The state-strip gate is gone.
- **To check on the board.** While the dialog is open, every Espressif port is opened and sent a
  Hello every 2 s, as Scan already did. Watch that it does not disturb the Gauge.
- **Not proved.** Nothing ran on hardware. The screenshots use the simulated Gauge.

## The designer's editing model: one gauge type per screen — 2026-12-28

The owner's second session found the screen still filling with pieces of gauges after loading
an example and picking a type. The lead traced it: `document_from_screen` kept `type_ref` but
not `type_group`, so every sample widget was "customised" and a type click replaced one widget.
A sample's warnings were also noise: SIZE_STEP on every recipe cell, a false BADGE_ZONE on
full-face dials, and the lamp's size conflict.

An agent made a type click replace the whole screen by default, with "+ Add" for a second gauge.
It rebuilt `type_group` for samples from the catalogue's recipes. In the generator, dials gained
a `keep_clear` for their open bottom, checked by rasterising every state from 120 to 466 px, and
the lamp's default became 100 × 48 so it keeps its label. Every sample now loads with no warning
in all seven styles.

After the merge, `gen.py` and `catalogue.py` reproduced every changed file byte for byte. Gates:
vitest 2,259, `schema_validate.sh`, and the host golden harness at 103/107.

## The designer's first real use: six fixes — 2026-12-28

The owner used the designer for the first time and found that picking a type added a full-face
gauge each time, so gauges stacked. The left style and palette applied only to the next gauge,
so they looked dead, and the warnings could not be copied. An agent fixed six things
(`36bea3f`, `2ab623e`, `0a43bfc`), and vitest grew to 2,232 tests:

- picking a type replaces the selected gauge, keeping the measurements it can;
- with nothing selected, a type goes into the largest free area;
- the left style and palette restyle the selection, or the whole view;
- the issues can be copied and name their gauge;
- a predefined gauge's fixed fields are read-only;
- Lucide undo and redo icons, and plain section titles.

Esc now deselects; before, nothing could. `EDITOR_NOTES.md` records the new behaviour. Still
open: a validator error carries no widget ID, so it cannot be clicked.

## GV8's styled preview, and the owner's four reports — 2026-12-28

An agent ported the firmware painter to the Console for all seven styles, in about 85 minutes.
The preview now matches the golden images by the firmware harness's rule: 101 of 104 for
`rounded_ring`.

- **What surprised.**
  - Blends must round half to even, as Python does: JavaScript's rounding gave `#3F0414` where
    the tables have `#3E0414`.
  - The merge needed `npm ci`, for the new `@fontsource` packages.
  - The first screenshot of a session showed no text, because `font-display: block` hid it
    while the local fonts loaded. `0a43bfc` switched to `swap`, and the capture waits for
    `document.fonts.ready`.
- **For the designer agent:** `fine_line`'s size steps disagree between the tables and `gen.py`.
  `needle_dial` keeps its numerals in `blocked`.

## The panel link was waiting a tick per chunk — 2026-12-28

On the board, the spike's new `measure_link()` showed the panel link carries 18.6 MB/s. But every
chunk sent and waited for took about 10 ms, one FreeRTOS tick. esp_lcd's SPI IO ignores the
transfer-done callback's return value, so `flush_wait()` woke only at the tick. `fw_gauge` now
yields from the callback (`e2979a9`). A full-screen frame fell from about 100 ms to 29 ms on the
spike. The renderer agent's budget figures assume 5 MB/s, so on the board they are about 3.5
times pessimistic: the capped eight-widget scene needs about 40 ms of link time a second, not
144 ms.

## GV7: fewer pixels a frame, on the host — 2026-12-28

An agent cut what the renderer invalidates in its own worktree, with no board attached.
`gauge_render_budget` measures it: eight widgets changing every 20 ms for 2 s sent 1.46 Mpx a
second before, and 0.36 Mpx after, at a 30 Hz refresh cap.

- **What it chose.**
  - Glyph cells, not fixed-advance digits. Only Nunito's digits are tabular. Fixed advance would
    move Outfit's narrow 1 by up to 18 px and fail 17 golden cases.
  - The refresh cap is in the renderer, not in LVGL's refresh period, because coalescing needs
    to know what changed. An apply also waits until LVGL has refreshed the last one, so two
    applies' areas never overflow LVGL's 32-area buffer.
- **What the board must measure.** What one area costs. `AREA_COST_PX` (384 px) is an estimate,
  and it decides how finely a ring is sliced. A ring costs about 2.5 times its own pixels at 24
  areas; a 64-area LVGL buffer would save about 8k px on the edge band.

## GV5 and GV7's host half: rounded_ring drawn by LVGL on the host — 2026-12-28

One agent built the style tables generator, the bitmap fonts, the `gauge_render` component and a
golden-image harness in about 80 minutes. After the merge: host ctest 70/70, the golden harness
103/107 with 4 listed failures, `run_tests.py` 442, `schema_validate.sh`, and Console vitest
2,149.

- **What surprised.**
  - lv_font_conv dropped Montserrat's kerning, so labels were wider than the golden images.
    Flattening it into a kern table fixed it.
  - `index.json` does not carry the channels and histories a golden case was drawn with, so the
    harness records `gen.py`'s own calls to recover them.
  - Two golden g-force images use `gen.py`'s fixed envelope, while the firmware's envelope is a
    real record that grows to the reading. The firmware is right; the images are listed.
- **A gap left open.** The Gauge reports all 7 styles and 19 fonts, but draws one style and
  four fonts. It is GV9's exit criterion.
- **Not proved.** Frame time, stack, pool and RLE speed on the panel. Before this change, CI did
  not fetch LFS, so it compared no golden image. It now fetches `rounded_ring`'s.

## GV8, the designer without its styled preview — 2026-12-28

An agent rebuilt Display Studio into the gauge designer of `EDITOR_NOTES.md` in about 45 minutes:
4 commits, and vitest grew from 2,067 to 2,149 tests. The screenshots show it working in dark
and light themes.

- **Readings it chose:**
  - a recipe widget's minimum size is its slot's share of the type's;
  - `tick_scale` counts as single-hue because its style exception says so, though its palette
    flags do not;
  - "between size steps" warns below a kind's largest step;
  - the longest rising stretch for a reference run is measured by time.
- **New fields in the document:** `type_group`, on a widget, and `reference_source`, on an `xy`
  widget. Neither reaches the bundle.
- **For the designer agent:** the lamp's toolbox size (100 × 44) is below its own minimum
  (48 × 48).

## GV3: every channel, warnings, peaks and histories — 2026-12-28

An agent built GV3 on the host in about 40 minutes.

- **Readings it chose where the docs are silent:**
  - a `gforce` trail point is added when the dot moves by its channels' `dirty_epsilon`;
  - envelope direction 0 is +y, clockwise, as the generator draws it;
  - one channel `UNAVAILABLE` and the other `NO_DATA` makes the widget `UNAVAILABLE`;
  - a warning clears during `NO_DATA` and starts again with a new time;
  - peaks and histories are hidden while `UNAVAILABLE` or `BLOCKED`.
- **Costs to watch.** The interpreter is about 57 KB, in PSRAM. A render plan on the 10 KB main
  stack grew by about 700 B, against about 5 KB of measured headroom. Nothing ran on a board.

## GV6, host half: the fonts cost a fifth of the estimate — 2026-12-28

An agent measured every value font with lv_font_conv and the ESP-IDF compiler, and built a spike
app that has not been flashed. No Gauge was attached.

- **What surprised.** The spec estimated about 1.5 MB for 19 faces at three sizes. Measured, it is
  279 KB with LVGL's RLE compression and 999 KB raw. Flash no longer argues for fewer faces or
  smaller digits. A 200 px step for the gear digit costs 244 KB.
- **What LVGL does that D-092 must know.** LVGL 9.6's label code allocates and frees a glyph
  buffer from LVGL's own pool on every draw, for bitmap fonts too. That never reaches the system
  heap D-092 watches. The spike counts it.
- **Not proved.** Draw times and Tiny TTF's cache behaviour: they need the board run. The spike is
  not in CI, because it needs Node and generated fonts.

## GV2: the Gauge decodes format 2 — 2026-12-28

An agent built GV2 in its own worktree in about 100 minutes. Its three commits were
cherry-picked after GV4. Joining the two needed one conflict resolved and two type errors
fixed: each branch built without the other's new field.

- **What surprised.** Object staging needs 2 metadata sectors, not the 1 the plan assumed. Its
  progress bitmap is one bit per byte after a 208-byte record, so one sector covers 30,720
  bytes, under the 31,302 a format 2 bundle can be. A layout model is now about 25 KB, so the
  interpreter lives in PSRAM.
- **A repeated field in `DisplayObjectStatus` broke the Console's encoder.** The three lists of
  styles, fonts and units are therefore nested in a `DisplaySupport` message.
- **Readings it chose.**
  - Empty names use the wire length, so a single NUL fails the grammar, not "required".
  - `printf` writes −0.0 as +0.0.
  - `COLUMNS_MISMATCH` compares floats by value.
  - A nonzero `decimals` on a lamp counts as set.
- **Not proved.** Nothing ran on a board. The ESP-IDF build passed in the agent's worktree.
  Gates after the join: host ctest 66/66, `run_tests.py` 418, `schema_validate.sh`, and Console
  vitest 2,066.

## GV4: the Console authors format 2 — 2026-12-27

An agent built GV4 in its own worktree in about 90 minutes, and it was fast-forwarded after the
gates passed again here: build, `tsc`, `eslint`, and vitest with 63 files and 2,066 tests (was
1,854).

- **What it settled by reading the text literally.**
  - Within step 6: the default view, then each widget's kind, flags, style index and bounds,
    then that widget's channels.
  - A channel reports only its first step 8 rule.
  - Styles sort by wire value. The class 17 `maximal` case uses another order, so it is the one
    encode case not compiled from a document.
  - Profile 5 has no name yet, so its panel lives in `bundle_rules.ts`.
- **Kept.** `display_layout_ir_v1.json` still has two readers: the firmware's
  `gauge_layout_validation_test.cpp` and `gen_display_vectors.py`. It retires with format 1.
- **Not done.** The style and font lists from `GetObjectStatus` (GV2) are a null hook. The
  firmware parity test no longer compares decimals.

## GV1, second half: format 2's rule order and vector class 17 — 2026-12-27

`docs/14` states format 2's eleven-step rule order. An agent wrote class 17 from that text alone:
134 cases, and a replay test with its own decoder.

- **What it found.** Fifteen places where the text allowed two readings. Some examples:
  - lamp channels would fail `CONVERSION_INVALID` on their required zero gain;
  - a threshold on a lamp can never be its first rule;
  - `HARDWARE_INVALID` is unreachable after step 3, in format 1 too;
  - which widget owns a channel before the counts are checked;
  - whether "within the scale" includes its ends.

  `docs/14` now states each reading, so the vectors and the text agree. The coverage test reads
  the rule list from the doc. Mentioning a rule name in backticks inside the list makes it a
  rule, which is why the "no `HARDWARE_INVALID`" sentence had to lose its backticks.
- **Not proved.** A value wider than 32 bits (`DECODE_FAILED`) cannot be written in protoc text,
  the same gap as class 14. No endpoint runs class 17 yet: GV2 and GV4 do.

## GV1, first half: format 2 in display.proto — 2026-12-27

Format 2's messages sit beside format 1's in `schema/display.proto`, named `...V2`, `Channel` and
`Point`, so nothing that runs format 1 changes until GV11 removes it.

- **What surprised.** With channels nested in widgets, nanopb refused to build:
  `DisplayBundleV2` was 108,358 bytes, and messages over 64 KB need `PB_FIELD_32BIT` for every
  message. nanopb cannot express "16 channels per view", so it reserved 8 channels and a full
  reference run for each of 64 widgets. The owner chose per-view lists: a view owns its
  channels and reference points, and each widget takes the next `channel_count` of them. The
  worst case fell to 31,302 bytes, and the 16-per-view limit became a bound.
- **Guards that fired as meant.** `display_store.cpp` asserts `WidgetKind`'s maximum, so adding
  kinds 5 to 9 stopped the build until someone looked at format 1's mapping; format 1 still maps
  1 to 4 only. Two parity tests counted every line of `display.options`, and now count format
  1's lines alone.
- **Not yet.** The validator's rule order, the format 2 vector class and the partition sizes.

## GV0: the gauge style package imported — 2026-12-27

`feat/gaugev2` now holds the design agent's seven styles under `schema/gauge_styles/`, the
catalogue under `schema/gauge_catalogue/`, the generator under `tools/gauge_gen/`, and the spec
as `docs/18-gauge-styles.md`. The 666 golden PNGs (22 MB) are in Git LFS, and a clone needs
`git lfs install`. `git lfs ls-files` lists 640, because it shows identical content once.

- **What the review found.** Every palette, RGB565 value, blend and image list is right, and
  `style.json` matches the generator. The content shapes are not: they are the same in every
  style and smaller than what is drawn. `glow_arc`'s glow reaches r 242, past the panel edge,
  and the zero and target markers reach r 227. The generator's own assertion only checked the
  published shape against the circle, so it could not see this. It went back to the designer.
- **Reproducible in part.** `gen.py` and `catalogue.py` rebuild every JSON and SVG file byte
  for byte. The PNGs need Playwright's Chromium and were not rebuilt.

## Gauge styles and D-100, display bundle format 2 — 2026-12-27

No code. A design agent turned the owner's approved gauge renderings into a style spec and a
gauge catalogue in three rounds. The developer's replies are in `research_notes/` (untracked).
The result is D-100 and a format 2 candidate section in docs/14.

- **What the review caught.** The first spec showed a stale value dimmed under a `STALE` label
  after a fixed 2 s. That breaks invariant 2, and it ignores per-group `max_age_ms`. It reset
  peaks on a long press, which is the menu. It recorded the `xy` reference run on the Gauge.
  Its first unit model would have applied a gain to whatever unit the dictionary carried. The
  required `source_unit` closes that. The designer's own catch was that the safe-circle check
  must use each kind's drawn shape, not its bounds, because a full-face dial's bounds never fit
  inside the circle.
- **What it does not prove.** Nothing is drawn on a board. The font budget (about 1.5 MB of
  bitmaps) and LVGL's TrueType renderer are estimates until a spike runs. The largest format 2
  encoding, and so the display partition sizes, is not computed. The 1.75 inch board is not in
  hand, so its controller, touch chip and pins are unknown.

## The Console on the boards: layouts, the device strip, D-099 — 2026-12-27

- **The Console with the bench project.** Opening it migrated its keys into the OS store
  (`project_migrate`, owner's choice); the headless copy is `~/.obduck/bench.backup-2026-12-26-rev3`.
  The owner provisioned a unit from the Console's wizard, which worked. Typing `~/...` in the folder
  field failed with the app's directory prepended, and the Mac's Bluetooth serial ports showed as
  "Unidentified USB device" cards; `ae17c9d` expands `~`, refuses other relative paths, and folds
  ports with no USB identity into one "Other serial ports" line. The same commit adds the header's
  device strip (Lucide `router`, `radio-receiver`, `gauge`, a status dot each), which the owner
  approved on the boards, and `c74adcf` makes notices dismiss themselves by severity, with a
  "Recent messages" history. `4fe8f48` ships the icons' ISC notice in the bundle.
- **Step 7b on the board.** A six-widget layout compiled and installed on gauge-1, and the Gauge
  boots it. LVGL's pool peaked at 17.0 KB (15.6 KB with the built-in four), so `cdbda9a` sets it to
  40 KB and warns above 75 %. Frames: 14.6 ms average, 18 to 20 ms worst, against 20 ms.
- **D-099 and two Console edges** (`f75b181`, `7e44a73`, `f5c721b`): staging is dropped only when
  its bytes were judged, so a read failure after the hash matched (K12) and a provisioning commit
  with no digest (K7) keep it; a serial port's close is bounded at 2 s; an interrupted lock
  takeover has its own wording naming the two files to remove.

## The Hub and the Gauge flashed with `ec64e6d` — 2026-12-26

`tools/flash_board.py` flashed `build/fw_hub` and `build/fw_gauge` by MAC, with no buttons, and
every image verified. It is the tool's first live run since its fix. Use ESP-IDF's own Python
(`~/.espressif/python_env/idf5.5_py3.12_env/bin/python` with `IDF_PATH` set) when `export.sh`
does not take: a bare `python` has no esptool, and fails after the Hub has already rebooted into
its bootloader.

Both boards then booted **faulted**. Their revision-2 bundles were written on 2026-12-22, before
D-084's logical addresses; `443ab6b`'s boot check refuses a Gauge bundle without its own address
and a roster entry without one. Hello and GetStatus carry only the flag, not the reason. The
current `provision_cli` upgraded `~/.obduck/bench` to format 2 (gauge-1 at 0x20, revision 3;
the old file is in `~/.obduck/bench.backup-2026-12-26-pre-d084`), and provisioning the Gauge and
then the Hub confirmed revision 3 on both. The Hub then streamed simulated RT over USB with its
ages, under dictionary `cd494d90…`. bridge-1 is still at revision 2 and needs the same.

Then the Gauge showed UPDATING four times and, in its notice, RADIO OFF. The diagnostics build
(`fw_gauge/sdkconfig.diagnostics`, the log on USB) rendered values, so the product build was the
difference. Its boot record gave the internal DMA budget: 179 KB at boot, 165 KB after the
product stack, 85 KB after the display's two 37 KB buffers, and **875 B after the radio**.
`CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP` moves only Wi-Fi's dynamic buffers to PSRAM; the 16
static RX buffers stay internal, and ESP-IDF forbids dynamic TX buffers with that option. The
product build's USB driver (4 KB TX and 1 KB RX ring buffers, a 3 KB task) took the rest, so its
radio could not start. `b746470` keeps 6 static RX buffers and turns AMPDU off: 17.7 KB left
after the radio in the diagnostics build, 25 KB running, and the product build's radio binds and
renders. The same commit hides the widgets behind one 40 px centred status label, which names
why nothing renders (RADIO OFF, OUT OF SYNC, NOT PROVISIONED, DICTIONARY REFUSED), and wraps the
notice inside the round panel. The owner saw live values on the product build.

Where the rest goes (the linker map and boot record, product build): of about 342 KB of
internal RAM, 243 KB is fixed at link time (94 KB code that must run from RAM, LVGL's 64 KB pool,
about 45 KB of our own statics, 33 KB other data), and at boot the display takes 75 KB, Wi-Fi and
the radio about 67 KB, the main stack 16 KB, the product stack 14 KB and USB about 8.5 KB.
`070e75c` cut the main stack to 10 KB (about 5 KB of headroom measured) and adds the stack's
headroom and LVGL's pool use (15.6 KB peak with the built-in layout) to the status line. Moving
LVGL's pool to PSRAM was set aside: it would slow every frame's object and style reads, and
shrinking the pool after measuring an 8-widget layout gains the same without that cost.

**The Bridge, and step 4b on the boards.** `fw_bridge` flashed by MAC; `bridge-1`'s revision-2
bundle passes the current boot check, since a Bridge's address is 0 and an old bundle reads as 0,
so it needed no provisioning and relays the revision-3 Hub. With `provision_cli watch` at 20 Hz
the owner unplugged the Hub twice: the passive groups went STALE after about 200 ms and every
group by about 500 ms, values never shown while stale, and the Gauge showed one NO DATA label.
The BUILT-IN LAYOUT notice now has its own line; wrapped, it broke at the hyphen.

Not yet observed: a layout install, Console recording.

## The external review's three findings — 2026-12-25

An external review of `a681c74..7732fa8` found three medium issues, all confirmed against the
code. One agent fixed them; each new test failed on the old code.

- **A hung port could outlive the silence limit** (`ec64e6d`). `#step` raced only the cancel, and
  `SerialLink.write` waits on `drain()`, which blocks while a hung USB device stops reading.
  Every open and write now races the remaining silence budget too. `SerialLink` counts
  generations, so an open that completes after a `close()` or cancel closes its own port
  instead of publishing it.
- **Uncertainty after the commit was reported as a refusal** (`ec64e6d`). Once the commit is
  sent, any failure before the same Gauge's GetObjectStatus (another device answering, a version
  refusal) is `committed_unconfirmed` with that reason; a same-device status without the layout
  stays `NOT_CONFIRMED`. The pane says the Gauge "has not confirmed" the commit.
- **A staging read fault at commit was reported as corrupt bytes and dropped staging**
  (`6010318`), in both the object and the provisioning commit. The digest check returns match,
  mismatch or read failed; a read failure answers `INTERNAL_ERROR / NONE / STAGING_READ_FAILED`
  and keeps staging (D-085: nothing examined the bytes). docs/17 gains that row (K8 since D-099,
  which renumbered the K rows again) and the object table's `DIGEST_UNAVAILABLE` row.
  The shared corpora cannot inject a staging read fault, so host tests pin it.
- Gates at `ec64e6d`: `make ci`, 66 host programs plain and sanitized, 394 schema tests, 1820
  Console tests, six firmware builds, the key search; nothing skipped.

Left open then, and closed by D-099 and `7e44a73`: a read failure after the hash matched (now K12)
dropped staging, provisioning without a digest object dropped it, and closing a hung port was
not bounded.

## The batch review's fix round, D-098, and its review — 2026-12-25

The owner chose to align the object family with D-090, to settle the V1 envelope answers as
recommended (D-098), and to fix every medium and low finding except the join-proof gaps, which
wait for V1-B6 in the handover. Three Opus agents in worktrees, then a short extra-high review,
then one more agent and document fixes for what that review found.

- **Firmware and vectors** (`0c9d097` to `2ab7f90`): the object codes follow D-090 (nothing
  staged `NOT_FOUND`, size 0 `MALFORMED_PAYLOAD`, a wrong commit size `DECLARED_SIZE_MISMATCH`,
  a short ID `INVALID_IDENTIFIER`); `ObjectActivationResult.bytes_examined` decides whether
  staging is kept, defaulting to true; D-090 part 5's cache rules are tested, and the corpus
  retries a dropped commit; the identify deadline clears on first expiry; FACTORY and FAULTED
  answer GetObjectStatus NONE, and the FAULTED rule is host-tested in `GaugeDisplay::boot`;
  D-091's guard covers `display.proto`, and `bundle.cpp`'s unreachable wide-enum scan is gone.
- **Console** (`543cd55` to `c9c4e9e`, then `7ec8052` to `2ef92ad`): the recorder counts every
  device drop, skips and counts a corrupt mid-file line, and stops when another unit answers;
  the lock falls back to `O_EXCL` on exFAT and SMB, records a machine ID, and serialises reclaim
  under `console.lock.reclaim`; LayoutStore updates are serialised; the install session gives up
  after one silence limit on a monotonic clock, reports a lost commit answer as unconfirmed, and
  honours an early cancel without leaving a pending record; identify works by discovery handle;
  the simulated Gauge matches the firmware. macOS durability holds to the drive: libuv's fsync
  issues `F_FULLFSYNC`.
- **V1 and documents** (`4a0d2fa`, `57266f6`, `fe8e6cf`, `feb57d4`): D-098; `control.proto`
  types 9 and 10; detail codes 28-39 in docs/17, the V1 vectors, `DetailCode` and the authority
  registry, checked both ways; D-096's and D-097's rewrites, including `rollout/V1.md`,
  `rollout/README.md` and docs/12's expiry sentence; docs/17's chunk rows in the code's order;
  `make ci` installs the Console's packages first, and the hosted schema job gains Node and
  protoc (unproven on a hosted runner).
- **The review** found no high-severity issue. It ran 37 mutations; the 7 that survived now each
  have a test that catches them (`e3dac19`, `0f930c7`, `260e3f6`, and the registry test).
- Gates at `260e3f6`: `make ci`, 66 host programs plain and sanitized, 394 schema tests, 1805
  Console tests, six firmware builds, the key search; nothing skipped.

Open from this round: D-098's management resend needs the Gauge to keep its last applied
transaction across a restart (V1-B6); the reclaim guard's manual recovery and the renderer's
wording for it.

## Layouts, Console recording, the outcome rules and V1-B0 — 2026-12-24

The owner chose four pieces of work: the single-Console rule with layout install, the open
decisions, Console logging, and V1-B0 started before MVP acceptance. Four design agents wrote
proposals (P1 layouts, P2 Hub logging, P3 outcome codes, P4 V1-B0), which changed no repository
files. The owner approved P1, P3 and P4 whole. He replaced P2: the Hub has no SD card, so the
Console records the log (D-095).
- **D-088:** single instance, an exclusive `console.lock` with stale reclaim, and an unknown
  pending transaction aborted and replaced without asking.
- **D-090 to D-093:**
  - a refusal-code table, and eight small firmware changes;
  - the cache's real rules, the Hello gate, and enums read as unsigned;
  - nanopb already refuses a wide enum for this schema, so a guard test pins that instead of a
    walk;
  - the log commands `UNSUPPORTED` until the Hub has storage, and the 32-character hardware
    string;
  - `tools/vectors/reencode.py`, which rebuilds every corpus byte from its `protoc_text`, so lost
    generators no longer block edits.
- **D-094, layouts.**
  - The foundation: the decision, `display.proto`, the object family `0x0060`–`0x0065`, class 14
    with 60 cases, and an object-transfer corpus (20 scenarios after the foreign-slot fix), with generators in `tools/vectors/`.
  - Then slices:
    - S2, the C++ decoder, validator and two-slot store. It always commits to the slot not on
      screen, fixing a path P1 found where a rollback could erase the layout in use;
    - S3 and S4, the dispatcher's handlers and flash staging;
    - S5, the Gauge's partitions, boot, identify screen and built-in-layout notice. S5 also found
      the dispatcher's digest buffer sized for provisioning, which would have failed every layout
      over 8,883 bytes;
    - S6 and S7, the Console's encoder with the `Math.fround` checks and its install session.
      Their fuzz found the wire guard counting a repeated field wrong;
    - S8, Display Studio's install, with kept bundles and "reinstall previous".
  - An intermittent test exposed the test's own fixed sleep. The fix also added a real cancel
    hook: a cancelled install now stops before cancel answers.
- **D-095:** the Console recorder, in newline-delimited JSON with the dictionary embedded,
  flushed each second, with list and CSV export.
- **D-096 and D-097, V1-B0.**
  - The spike showed protocomm security 2's session dies on one lost frame. ESP-IDF's SRP6a is
    vendored byte for byte and wrapped in OBDuck's class-12 frame.
  - No npm SRP library interoperates, so the Console's client will be transcribed from Espressif's
    reference.
  - Classes 10, 11, 12 and 16 are frozen with generators and independent Python recomputation, and
    a CI check proves the passphrase logging is compiled out.
  - The class-16 join proof was designed by the agent (see the handover).
- **Merging.** Several pairs of agents appended to the decision log and docs/14 at the same place;
  those conflicts were resolved by keeping both sides. Two agents rebased the same registry commit,
  and the copies were identical. One merge kept a stale `usb.pb.h`, which was regenerated
  (`cde4834`). The object corpus disagreed with docs/17 on a slot holding another Gauge's bundle,
  which docs/17 says is ignored; the corpus was corrected.

## The fix-round review, D-087 and the cleanup round — 2026-12-24

An extra-high review of `ec0f1db..4b435e3` found two of the three highs fixed and one partly fixed,
every listed medium fixed, 27 of 28 injected mutations caught, and no new high-severity bug. A
from-scratch `make ci` matched every count. Its residual findings, and the owner's two choices
(D-087), were cleared by one medium-effort agent (`9ae57c7` to `212b036`):
- **`FAULTED`.** Hello and GetStatus report `PROVISIONING_STATE_FAULTED` for a configuration that
  failed validation at boot, keeping its identities. A pending transaction takes precedence, so it
  can be resumed. The fault means the boot-time one only. A faulted Hub refuses every
  state-changing command `WRONG_STATE`, while GetStatus and GetLogStatus still answer.
  `usb_messages_v1.json` gains `hello_response_faulted`. The Console shows "Configuration fault:
  provision again". A unit that kept no IDs is matched like a factory unit.
- **The leftover sdkconfig.** Each build's `build/<app>/sdkconfig` is deleted before it
  configures, for the products, the compile check and both bench roles, and the product READMEs
  do the same.
- **The live view.**
  - The silence limit is `max(500, 2500 / granted_hz)` ms.
  - Each event is stamped when offered, and its hold time is added to every age at flush.
  - A group with a null age or a null maximum age shows no data.
  - Stopping during `check_device` sends no subscribe; that test was the review's one survivor.
- **Recovery wording.** Every "factory-reset gesture" text now says to erase the provisioning
  partitions, never all of flash.

The repository was renamed to `OBDuck` before this round. Every CMake build directory recorded the
old path and was deleted, so the batch's `make ci` built everything from scratch. It passed: 56
host programs, plain and under sanitizers; 312 schema tests; 913 Console tests; six firmware
builds with the Hub's 9 encrypted peers and the Gauge's Wi-Fi in PSRAM in the generated headers;
the key search; only D-084's intended warning.

## The final review and its fix round, D-086 — 2026-12-24

An extra-high-effort review of `02b8132..ec0f1db`, with five read-only sub-reviewers and about
70 injected defects, confirmed every claimed gate count. It found three high-severity problems:
- a dictionary binding outliving a Hub restart, so RT rendered under the old dictionary;
- the Console's live view showing old readings as current after a reconnect;
- leftover source-directory `sdkconfig` files beating `sdkconfig.defaults`, so the built Hub
  allowed 7 encrypted peers and the Gauge kept Wi-Fi out of PSRAM.

It also found about ten medium ones, eleven tests that could not fail, and status claims that
overreached. The owner decided seven open questions, recorded as D-086. Three high-effort agents
fixed them in parallel.
- **Firmware:**
  - the binding is scoped to the Hub's epoch;
  - every product builds from its own `build/<app>/sdkconfig`, with a `static_assert` and an
    `#error` guarding the two values;
  - re-homing is refused on the device, keeping a faulted device's identities, through the new
    internal error `WRONG_PROJECT`, reported as `WRONG_TARGET`;
  - `MAC_CONFLICT`;
  - the Hub's TelemetryEvent blanks a stale group whole;
  - the Gauge reads its clock inside the radio lock;
  - the display allocates before Wi-Fi, logging the largest DMA block and both stacks' high
    water;
  - `gauge_link`'s missing tests, with `FakeNative`'s peer limit.

  A faulted device's Hello then reported PROVISIONED, which Hello cannot qualify with a fault,
  so D-087 added a `FAULTED` state. One whose bundle does not decode keeps no project.
- **Console:**
  - the live view ages each group from its last event against its smallest `max_age_ms`, shows
    nothing after 500 ms of silence, and forgets values on reconnect. The first version used the
    dictionary's largest age, 5 s, and was sent back;
  - events and subscribe answers are checked against the project's dictionary;
  - replace rotates the key;
  - a recorded MAC bumps the revision, and the Hub's fingerprint comes from the roster actually
    built;
  - "confirmed by Hello" only when the revision advanced;
  - `MAC_CONFLICT`, limited to Gauges because the host simulator gives every role one MAC;
  - no key text in parse errors, and temp files unlinked;
  - no resend or resubscribe after close or stop;
  - the resubscribe is now tested.
- **Tests and vectors:**
  - class 9 pins D-083's radio order with double faults, the step-6 recorded refusal, real
    eviction, and the nonce rule through each answer's `decided_at`;
  - its radio reports come from production `RadioStatus`;
  - the exchange model knows D-084 and D-086;
  - new content-refusal and D-085 edge scenarios, with R1 retired;
  - `roster_naming_one_mac_twice`.

  It exposed one more defect: in the boot that committed, a repeat commit was taken as already
  active on its transaction ID alone. It is now known by the active bundle's SHA-256 and size in
  every boot.
- **At merge:** the response fuzz read `response_hex` from steps that now list `one_of`, and was
  fixed. The full `make ci` then passed: 56 host programs, plain and under sanitizers; 312 schema
  tests; 904 Console tests; six firmware builds; the key search. Only D-084's intended warning
  was printed.

## Phases 2 and 3: the renderer, the command surface, the sanitizer pass — 2026-12-24

- **The renderer** (high, `a8a09e2`). Vanilla TypeScript with no new dependency, in three tabs.
  - The wizard enforces Gauges, then Bridges, then the Hub, in the controller as well as the
    buttons.
  - A device handle from an earlier scan is refused before any IPC call.
  - Live events that arrive before `live_start` answers are held until it does.
  - Every IPC error code has words, which a `Record` type enforces.
  - It ran offscreen on macOS against the real main process, once `ELECTRON_RUN_AS_NODE` was
    unset.
- **The command surface** (high, `4b09ad3`, `6c1a5db`).
  - The IPC gains `hub_get_status` and `hub_execute_command`, over one connection per port that
    the live view shares.
  - A retry resends the recorded bytes under the same request ID; three unanswered sends are
    `COMMAND_UNANSWERED`.
  - `SimulatedHub` follows docs/17's check order with a nonce and a result cache. One test: a
    dropped answer is resent byte for byte, answered from the cache, and run only once.
  - A protocol fix: the boot-nonce tracker forgot the nonce on every `WRONG_STATE`, including the
    log commands' "no storage" answer, which had passed the nonce check. It now forgets only on
    detail `NONE`, which D-083 gives docs/17's steps 3 to 5. Class 9's driver follows the same
    rule, and the corpus is unchanged.
- **The sanitizer pass** (medium, `0303beb`). `make host-sanitize` builds every host target with
  ASan and UBSan, with UB fatal, and runs all 56 programs in about 2 minutes. `make ci` and the
  hosted workflow both run it. It found nothing.
- **`EspNowLink`'s delivery-task stack** now exists only when the task runs, which gives the Gauge
  6480 bytes more internal RAM (`cc73289`).
- **The linker note** was a library named directly and also reached through `hub_runtime`, so
  CMake repeated it. The direct mention is gone (`c8b528c`). The host build prints no warning.

## Phase 1 of the orchestrated run: WP4's host half and step 6's main process — 2026-12-24

The owner asked for parallel Opus agents at medium to extra-high effort, chosen by need, with an
extra-high review at the end. Phase 0 appended a Gauge's logical address to the bundle
(`85fb228`). Phase 1 ran three agents with disjoint files, the address rules stated identically
in each brief.
- **Tools, vector, display** (medium, `8d0ee08`):
  - the dictionary checker warns once on `polled_obd`'s mixed ages, which are five, not three;
  - the bundle vector carries addresses and five refusal cases. A pre-D-084 Gauge bundle is now
    byte for byte the `gauge_without_a_logical_address` refusal;
  - the Console's `format_event` blanks a stale group whole.

  No document named the address errors, so `ADDRESS_INVALID` and `ADDRESS_CONFLICT` were chosen
  and handed to the other two agents.
- **Step 6, project and main process** (high, `e7df6d0` to `ac4ce62`):
  - keys behind a named adapter, Electron's `safeStorage` or a 0600 file for the CLI alone;
    fsync-and-rename writes, keys before the file that names them;
  - project format 2 with the Console ID, addresses from `0x20`, and revision bookkeeping;
  - a migration, tried on a copy of the bench project;
  - `provision_cli` and the main process share one provisioning flow. A refused commit clears
    the pending transaction (D-085);
  - the typed IPC contract `src/ipc/console_ipc.ts`.

  `ProvisionSession` now raises `VersionMismatchError` where it used to time out.
- **WP4 firmware** (high, `48b7668` to `e256cfa`):
  - the receive path moved from `bridge_rx` to `rt_receiver`, with D-084's group rule in
    `gauge_ui`;
  - the Gauge's join (`gauge_link`): beacon, peer install, then proof by a pairwise GetStatus
    naming the provisioned project and Hub;
  - the Hub's roster as peers at their own addresses, both radios on the runner, nine encrypted
    peers, the address rules in `bundle.cpp`;
  - Gauge B in the tests uses `0x2A`, so only an address taken from the bundle passes.

  The Gauge's RAM is the board risk: about 86 KB left after the static image, 74.5 KB of it for
  display DMA, so Wi-Fi and lwIP may allocate in PSRAM. Images: Hub `0xda110`, Gauge `0x13b960`,
  Bridge `0xc3ae0`.
- **The exchange corpus** had no roster addresses, so the Hub refused its own configuration
  under the new rule. The corpus was regenerated with `0x20` and `0x21` (`54dd577`).
- **Merging.** The vector would break the firmware's tests until the firmware's validator landed,
  so the Console half was stacked on an integration branch, and the renderer can start from it.
  Each agent saw its new tests fail on injected defects, four at most each.

## The Console runs G2's exchange corpus; G2 met on the host — 2026-12-23

Two suites run `usb_exchanges_v1.json` in the Console. `protocol/usb_exchanges.test.ts` sends
every step through `UsbClient`. `provisioning/usb_exchanges_session.test.ts` plays the device's
answers to `ProvisionSession` through a fake link. Shared support is in
`protocol/exchange_corpus.ts`, which has its own protobuf walker so the Console's codec does not
check itself. That is 66 tests:
- 125 requests built byte for byte under forced request IDs;
- 2 retries that come back as identical bytes;
- every placeholder answer decoded again under every other status.

Three injected defects were each caught: a duplicate-chunk acceptance treated as an error,
success reported without the reconnecting Hello, `REQUEST_ID_CONFLICT` read as success. The
suites ran unchanged against the corpus regenerated for D-085.

**Two Console behaviours docs/17 forbids, fixed.**
- **The target check.** The session sent `BeginProvision` without checking the target or
  capacity that Hello reports. It now refuses before sending a byte when Hello's device ID is not
  the bundle's target, or the bundle is larger than `max_bundle_bytes`.
- **The resume.** On resuming its own transaction, the session began again and read the status
  afterwards. Step 4 resumes "only if these match". It now reads the status first and goes on
  from the device's `next_offset`.

With both fixes undone, exactly the four steps that pin them fail. The fixes were written before
the suite, so this is a rerun against the old behaviour rather than a failure seen first.

**Gaps it found and left,** listed in the handover:
- another Console's pending transaction, where the session waits for the operator;
- no resubscribe after a reconnect;
- a smaller advertised chunk size ignored;
- a session stuck after a live-view timeout;
- a version mismatch shown as a timeout;
- `format_event` printing a value inside a stale group;
- `provision_cli` reusing a transaction ID after a refused commit.

The corpus's played Hello names hardware `rev-b` while its bundle says `esp32s3-hub-rev-b`, so the
runner builds the manifest from the bundle's own field.

With this, every case of docs/17's G2 list runs in both endpoints. G2 is met on the host.

## The firmware runs G2's exchange corpus, and D-085 — 2026-12-23

`provisioning/test/usb_exchange_vector_test.cpp` runs all 15 firmware scenarios of
`usb_exchanges_v1.json`, which is 150 steps. It lives in `provisioning` because it needs the real
activator, and `usb_protocol` never depends on `provisioning`. It builds the target as
`product_stack::start()` does: the real dispatcher, flash staging over simulated flash, real
SHA-256, the real activator and validator, and the config store. A reboot rebuilds every per-boot
object over the same flash. It checks every field a step fixes and reports any it does not know.
Three injected defects were each caught: a chunk past the next offset, no staged-digest check, and
staging forgotten at boot.

**Two firmware behaviours failed first.**
- **A repeat commit after the restart.** After the restart docs/17's step 6 allows, a repeat
  commit of the active transaction answered `NO_TRANSACTION`, because the committed transaction
  was remembered only in memory. docs/17 makes that commit idempotent. `DeviceState` now keeps the
  active bundle's SHA-256 and size, filled from the active slot at boot and by a commit. A commit
  naming them with nothing staged answers `already_active`. One consequence: after a reboot, a
  commit naming another transaction ID with the active bundle's digest and size is also
  `already_active`. The documents do not fix that case.
- **A commit refused on a staged-digest mismatch dropped staging.** The agent read docs/17's list
  of what ends staging as complete, and changed the firmware to keep staging. The owner chose the
  opposite, recorded as D-085. That change was reverted at merge, with the dispatcher test that
  pins the drop. The corpus was regenerated to follow D-085:
  - `bad_sha256` refuses a commit naming the wrong digest, which keeps staging, then a commit
    naming the manifest's digest, which drops it;
  - commit refusals no longer rest on reading R1, which now covers refused chunks only.

  The self-check model follows D-085, and failed when its drop was removed.

## G2's exchange corpus for items 4 to 6 — 2026-12-23

`schema/testvectors/usb_exchanges_v1.json` is the shared request-and-response corpus for G2's items
4 to 6. Until now the two endpoints shared only payload bytes. An agent wrote it from docs/17 and
the schema alone and read no endpoint code. One grep line of these notes showed it how the firmware
answers an overlap; it left that status open.
- **Size:** 18 scenarios and 155 steps against one Hub. Revision 7 is active at the start of each.
  - Item 4: 6 scenarios, 21 steps: Hello supported, newer minor and unsupported major; GetStatus;
    an identical and a conflicting duplicate on the per-connection cache, which is gone after a
    reconnect.
  - Item 5: 10 scenarios, 110 steps: the transaction, resume, duplicate chunk, overlap, wrong
    target, rollback, bad SHA-256, size above the limit, power loss before commit, duplicate
    commit, abort.
  - Item 6: 2 scenarios, 24 steps: subscribe and unsubscribe, and TelemetryEvent bounds,
    including a ninth age.
- **Real data.** The bundles are real `ProvisioningBundle`s with the committed dictionary, encoded
  by protoc. The revision-8 bundle is 2070 bytes, three chunks. Digests are computed with hashlib.
- **Console roles.** Each step gives the Console a role: sends, may send, retries, must not send,
  built by the runner, or setup. With each role it gives what docs/17 asks of the Console.
- **Answers either way.** Where docs/17 says the device MAY answer a retry from its cache, a step
  accepts the recorded answer or a fresh one.
- **Two readings,** marked `rests_on` on the steps that use them:
  - R1: a refused chunk or commit leaves staging as it was.
  - R2: a subscription ends with its connection.
- **Self-check.** `tools/tests/test_exchange_vector.py` re-encodes every payload, answer and bundle,
  recomputes the digests, and replays each scenario through a device model written from docs/17.
  The model refuses to answer wherever the documents leave an outcome open, so no step can rest on
  one. Six injected edits each failed it.

**What docs/17 leaves open,** so the corpus leaves out:
- the status of almost every provisioning refusal (wrong target, rollback, unknown format, size
  above the limit, busy, overlap, non-contiguous chunk, short or mismatched commit) and of
  subscribing with another dictionary;
- most detail codes. The registry exists only in `usb_authority_v1.json`; the documents fix only
  `WRONG_TARGET`, `ROLLBACK_REVISION` and `UNSUPPORTED_BUNDLE_FORMAT`;
- which fields a refusal fills;
- the per-connection cache's size, whether it records refusals, and whether an ID reused under
  another type conflicts;
- Abort and GetProvisionStatus for a transaction not staged;
- the device's Hello-first rule beyond `ExecuteCommand`, and a second Hello;
- resume after a lost chunk answer;
- what `decoded_size_limit` means;
- subscribing while subscribed, and a rate of 0;
- a different transaction committed at the active revision;
- whether the Console checks for a rollback itself.

**Contradictions it found:**
- `usb_authority_v1.json` marks the telemetry messages `hub_only`, while D-069's Bridge serves them.
- docs/17 says the per-connection cache is keyed by payload. That would make a conflicting payload
  undetectable. The code keys on request ID and type and compares a fingerprint.
- docs/17 § Version behavior names what stays stable across majors but not HelloResponse's
  `status` and `supported`, which the unsupported-major answer needs. `usb.proto` says so.

## G2's audit round: the radio boundary, every payload fuzzed — 2026-12-23

Two agents, one per endpoint, under the reduced testing rules. Both fixed a real bug of the same
kind.
- **Item 7 on `ctl_dispatch`.** The radio dispatcher production uses is now tested directly:
  - ctl types 65 and 66, the USB `SetCanMode` and `SetDiagnosticPoller` numbers, critical and
    not, with five kinds of body. A Hub and a Gauge close every one, and nothing acts on any;
  - commands 17 to 20, carrying a CAN mode or a poller under any nonce: `UNKNOWN_MESSAGE_TYPE`;
  - `CommandRequest` pinned, from the descriptor the radio decodes with, to fields 1 to 4 and
    commands 10 to 16. Adding `set_can_mode = 17` to `control.proto` and regenerating failed it.
- **Every G2 payload fuzzed on both sides.** All twenty payloads, seeded from
  `usb_messages_v1.json` and mutated by protobuf structure up to the 2048-byte cap. The firmware
  runs 60 000 iterations in about 0.5 s, and the Console 40 000 in about 0.7 s. The Console's old
  random-bytes fuzz was replaced, because the new one includes its noise.
- **A dispatcher fuzz that can fail.** Its rig has a staging slot that records any access past its
  capacity, real SHA-256 and a counting activator. It feeds mutated request payloads, re-framed
  with a valid CRC, among replays of a real transaction. 253 commits reach the digest check. With
  the digest comparison removed, it failed with 253 activations. Feeding records through COBS and
  the byte receiver cost about 1 s, so records go straight to `validate_record`; the
  record-parser fuzz covers that layer.
- **The enum bug.** protobuf enums arrive as any 32-bit number:
  - ts-proto reads them as signed, so on the Console every G2 decoder read a status of 2³¹ or more
    as negative. Logic only compares for equality, so no branch went wrong, but re-encoding a
    decoded message threw. `wire_uint32()` in `messages.ts` now returns the wire value.
  - nanopb stores whatever number arrived in a C enum, and reading an out-of-range value through
    that type is undefined behaviour in C++. The new fuzz hit it under UBSan with a `HelloResponse`
    `device_kind` of 8. `enum_number()` now reads the storage as an integer, at all seven decode
    sites in `usb_protocol` and the three role reads in `provisioning/src/bundle.cpp`.
  - No CI test fails without the firmware fix. Only a sanitizer build shows it, and CI has none.
  - Which number such a value means is not stated anywhere: an open decision in the handover.
- **Checks that could not fail,** each now real. Each of the Console's caught an injected defect
  the old version missed:
  - the Console's `string_field_over_bound`, now nested as the firmware runner nests it;
  - the Console's authority corpus check, which asserted the vector's own field;
  - the Console's provisioning tap, which decoded an empty stream;
  - the firmware's framing case name, compared with itself;
  - the firmware's telemetry loop count, incremented unconditionally.

Left from the audit: shared exchange vectors for items 4 to 6, which both endpoints run.

## Class 9 in both endpoints, the commands fuzzed, and the G2 audit — 2026-12-23

Three agents built in parallel, each in its own worktree. Midway the owner asked for less
testing time. Agents then ran their own test files while iterating, each full suite once, and at
most four injected defects each. The full `make ci` ran once, on the merged tree.

- **The Hub's runner** is `hub_runtime/test/command_authority_vector_test.cpp`. It sends every USB
  step byte by byte through the real dispatcher, `HubCommands` and RT publisher, and every radio
  step through the real `CtlDispatcher`.
  - It failed first on exactly the expected step: the Hub recorded a step-5 refusal and answered
    the corrected retry `REQUEST_ID_CONFLICT`.
  - `handle_execute_command` now answers a project-revision refusal without recording it.
    `usb_command_test`'s revision test also checks that.
  - Injected defects were caught: a step-5 refusal recorded, the fingerprint comparison dropped,
    radio mutations refused `GAUGE_MAY_NOT_MUTATE`.
  - A cache lookup before the nonce check passed class 9. No step reused a recorded request ID
    under another nonce within one boot. The scenario `the_nonce_is_checked_before_the_cache` was
    added, and the Python model accepted it. With the defect injected again, the runner failed on both
    new steps, answering `REQUEST_ID_CONFLICT` where `WRONG_STATE` is due.
- **The Hub's command fuzz** is `hub_runtime/test/hub_command_fuzz_test.cpp`. It runs 5000 seeded
  mutations of all seven commands, plus 1500 against a Hub with no boot identity, through the
  Console and a Gauge over USB and a Gauge over the radio, in under a second. It asserts:
  - nothing allocates;
  - only a request that reaches step 6 is OK or changes anything;
  - a Gauge changes nothing;
  - a request refused at steps 1 to 5 leaves no record, which a probe under the same sender and
    request ID shows by running.

  The step-5 defect drew 85 failures. Both new programs pass under ASan and UBSan in a manual build.
  CI has no sanitizer target.
- **The Console's client** is `app_console/src/protocol/commands.ts`, plus `usb_client.ts`'s
  `begin_execute_command`.
  - The builder refuses everything a Console may not send: a short ID, a zero request ID, a request
    ID that is not the header's, no command, the wildcard on a mutation, another sender's ID.
  - `begin_request` refuses a hand-built `ExecuteCommand`, so one operation has one request ID.
  - The nonce is learned from a successful GetStatus report and forgotten on `WRONG_STATE` for a
    command that carried it. D-083 gives a stale revision and a stale nonce the same answer, so
    the Console forgets on either.
  - `authority.ts` gained "implemented in this build", meaning G2 plus `ExecuteCommand`, without
    touching the vector's `implemented_in_g2`.
  - 193 new tests failed against stubs first, and each of four injected defects was caught.
  - The response fuzz found a real bug: ts-proto reads enums as signed 32-bit. `commands.ts`
    returns the value as it was on the wire, but the G2 decoders in `messages.ts` still have the
    bug. That is G2 work.
- **The intermittent `provision_e2e` test** was a race in the harness, not a product bug. The
  simulator writes the commit's reply and closes the pseudo-terminal a few microseconds later.
  When it was descheduled in between, the tool read the reply and confirmed the ordinary way. The
  test now builds the tool with a link that withholds everything after a commit request. Before:
  7 failures in 97 runs. After: 0 in 30.
- **The G2 audit** was read-only. Framing (items 1 to 3) is shared and passes in both endpoints,
  and backpressure is proven on both sides. Missing:
  - item 7 on `ctl_dispatch`, the radio dispatcher production uses. It is safe today only because
    `control.proto` has no such command;
  - exchange vectors for items 4 to 6. The Console lacks most of item 5's failures, the conflict
    and unsubscribe;
  - fuzzing of 9 of the 20 G2 payloads;
  - a firmware dispatcher fuzz that can fail. Its rig makes a commit impossible.

  It also found checks that cannot fail. One is the Console's `string_field_over_bound`, which
  decodes a `ResponseStatus` as a preamble, so the bound is never reached. The G2 entry of
  2026-09-20, further down, called G2's exit met on the host; this audit supersedes that.

## D-060's search for key material — 2026-12-23

Step 7's exit asks for "a search of the source tree and build outputs for key material" that finds
none. D-060 removed the development keys, so there is nothing known to grep for. What does exist
is searched instead, by `tools/check_key_material.py` at the end of `make firmware-build`:
- **The real project keys,** from every Console `*.secrets.json` under `~/.obduck`. On this laptop
  that is the bench project's broadcast key and Gauge pair root. They are searched for in every
  tracked file (raw, hex in both cases, base64 padded and not, URL-safe), in every commit's
  changes as text (`git log --all -S`), and in all 54 firmware images, bench included.
- **The test vectors' keys,** in the 36 product images. These are the Hub, Gauge, Bridge and the
  compile check, which links every shippable component.
- **PEM private keys** in any tracked file.

Nothing was found. It prints no key: a finding names the secrets file and label, or the vector
file and field.

**The first run found 76 matches, none of them a key.**
- Every product image held the all-`0xFF` AEAD vector key, as erased flash and padding do. Every
  image also held `00 01 … 1f`, the KDF vector's pair root.
- Vector keys whose bytes step by a constant are now skipped. That covers all `0xFF`, `00 01 02 …`,
  and ASCII `@AB…_`, which character tables hold. Seven of the vectors' keys are still searched for.
- The protocol bench held every vector key, because it runs classes 1 to 8 and 13 on the board.
  It is exempt from that one search and still searched for project keys.

`tools/tests/test_key_material.py` plants each kind of material in a throwaway repository and
build directory: the project key raw, in four text spellings, in an image, in the bench image and
in history after deletion; a vector key in a product image; a PEM key. It also checks that a
public 16-byte identifier is not taken for a key, and that the tool's output never contains a key.
Each of six injected defects failed at least one test:
- no base64 spellings;
- no history search;
- the bench searched for vector keys;
- no filter for stepped keys;
- no PEM check;
- a label that prints the key.

The batch's full run then found the search flagging its own test file. The test planted a PEM
marker literally, and the file had become tracked when it was committed. The test now joins the
marker from two pieces.

What it cannot prove: a key it does not know. On a clean clone without `~/.obduck`, it checks only
for PEM keys and the vectors' keys.

## Wire-format class 9 written from the documents, and D-083 — 2026-12-23

`schema/testvectors/command_authority_v1.json` is class 9: command authority and boot identity,
with docs/17's step-7 retry and authority corpus. It has 17 scenarios and 121 steps, of which 84
are requests: 69 over USB and 15 over the radio. Every expectation was written from docs/14
item 9, docs/17, D-045, D-064, D-077 and D-082 before the code was read. Payloads and responses
come from `protoc --encode`. Four malformed payloads were built by hand, and each carries a note
saying how. The scenarios cover:
- the zero-nonce bootstrap, including that GetStatus is never recorded;
- a Gauge's mutations, refused even with the current nonce;
- a Console's zero-nonce and stale-nonce mutations;
- a retry answered from the cache, including across a reconnect;
- `REQUEST_ID_CONFLICT`, and that it never overwrites the record it collided with;
- the clear at boot, made observable by forcing the second boot to draw the first one's nonce;
- a cache miss after sixteen fillers, which changes nothing;
- the project revision;
- one-fault malformed payloads;
- a Hub with no boot identity;
- D-077 rule 12 on the radio.

`tools/tests/test_command_vector.py` re-encodes every case with protoc. It also replays every
scenario through a small model of the Hub written from the same text. It failed on each of four
injected edits:
- a step-5 refusal claimed recorded;
- a stale nonce accepted after a reboot;
- one payload byte flipped;
- a radio refusal's detail changed.

**Reading the code afterwards found three things.**
- **Two answers no document stated.** Which fields a refused `ExecuteCommand` fills, and the
  detail codes of a radio `CommandResult`. The owner chose both as built, recorded as D-083.
  docs/17's check order now states the codes of steps 1 and 3 to 5 and the response shape, and
  docs/14 § CTL plane has the radio's table.
- **One divergence.** The Hub records a refusal on the project revision. docs/17 records only a
  command that ran, so a corrected retry under the same request ID drew `REQUEST_ID_CONFLICT`.
  The scenario `a_stale_project_revision_is_refused_and_not_recorded` pins the documented
  behaviour. The C++ runner is expected to fail on it until the Hub is corrected.
- **One gap left for WP9.** D-064 says step 7 defines `AddLogMarker`'s marker identity and the
  session identity `StartLog` returns, but `control.proto` has neither. Nothing depends on them
  while every log command answers `WRONG_STATE`.

Both endpoints now run it; see the next section up.

## The Hub's USB half: live telemetry (D-081) and ExecuteCommand (D-082) — 2026-12-23

Built by an agent in its own worktree, in parallel with WP1, and merged after it.

- **Live telemetry.** A new component, `hub_runtime`, turns the Hub's own RT into
  `TelemetryEvent`s, with the Hub's clock and ages from acquisition. `HubPublisher` gained an
  observer called on every tick. Events go to the product stack's single-slot, lock-free
  publisher, so the radio never waits for USB. The widest event is 292 bytes.
- **ExecuteCommand.** It goes through `CommandTarget`: the nonce first, then the cache keyed by
  sender, nonce and request ID. A recorded result carries a fingerprint of its request, so a
  reused ID with another payload is `REQUEST_ID_CONFLICT` and never overwrites the record.
  `HubPublisher` gained `set_streaming()` and a truthful streaming flag and state revision in the
  StatusBeacon; until now `rt_publisher.cpp` always set the flag. Stopped RT sends no frames,
  while acquisition, beacons and the Console's live view continue. The product stack holds one
  `CommandTarget` per boot and exposes it for the radio's dispatcher to share; only GetStatus is
  safe to share without serialising.
- **Codes.** docs/17 now states the six-step check order and its codes. `ctl_dispatch` answers
  the radio the same way.
- **Tests.** Written against stubs first: 35 of 41 failed, and the other six cover behaviour that
  already existed. Each then failed under at least one of 32 injected defects.
- **Found missing.** Wire-format class 9, the `ExecuteCommand` corpus step 7 names, does not exist
  in `schema/testvectors`.
- **The flaky Console test,** `provision_e2e`'s restart race, failed once in the agent's runs and
  once on the merged tree, and passed on every rerun.

Choices the agent made that docs/17 under D-082 now states:
- `ExecuteCommand` carries all seven step-7 commands, GetStatus included.
- A command whose `project_revision` is not the active one is `WRONG_STATE`.
- The Hub's one telemetry plan uses the dictionary's `topic.id` as its `plan_id`.

Choices no document states yet, listed in the handover:
- `StopLog` is refused with the other log commands.
- `SetStreaming{true}` on a Hub whose radio never started answers OK while GetStatus reports
  streaming off.
- No new detail codes, so a stale nonce and a revision mismatch look alike by detail.

## The bench's ctl roles — 2026-12-23

Built by an agent in its own worktree; WP1 is code-complete with it, short of the board run.

- **MAC discovery.** Neither board knew the other's MAC before ctl. Role B gets A's from A's
  ProjectBeacon. A has no way to hear B before it holds B as a peer, so B now broadcasts a hello
  once a second, an empty RT frame on topic `0xF1`. The first MAC heard installs the peer; a
  different one later replaces it.
- **Role B's receiver.** It passes each ctl frame to the validator before the transport, so the
  validator's counter-gap tracking does not count A's ctl frames as lost RT.
- **The record contract** is pinned by committed transcripts (`bench_core/test/ctl_records_a.txt`,
  `_b.txt`). The C++ test must print them exactly, and the Python tests feed the same files
  through `bench.py`, where all six ctl gates pass. A change to the transport's timing fails the
  C++ test until the transcripts are regenerated; its message says how.
- **Costs.** The bench images are 834 and 838 KB, under the 1 MB partition. Static internal RAM is
  73 % (role A) and 74 % (role B), about 90 KB left, an estimated 32 and 38 KB more than before.
  Whether Wi-Fi's heap still fits shows only on a board, in the boot record's `heap_free`.
- **Not proven without a board:**
  - the runner's wakeups;
  - `take()` standing in for the delivery task;
  - what ESP-NOW does with a wrong LMK, no native peer or another PMK; the host models only CCMP;
  - `set_pmk()`;
  - whether a window of 4 suits the driver;
  - the runner's stack high-water mark.

## The ctl dispatcher — 2026-12-23

`ctl_dispatch`, built by an agent in its own worktree and merged after §1.4, which it predated.

- **Permission first.** Permission is decided before the request ID and nonce. Every radio
  mutation therefore answers exactly `PERMISSION_DENIED`, whatever else it carries, and never
  reaches `CommandTarget`. Only the two reads are named, so a command added to `control.proto`
  later is refused by default.
- **The boot nonce.** The dispatcher overwrites `StatusReport.boot_nonce` with `CommandTarget`'s
  own value, so a status provider cannot report another boot than the one the request was
  checked against.
- **A decoded body that is wrong closes the stream.** A `MALFORMED` close is used rather than an
  answer, because nothing in such a body can be trusted, not even a request ID.
- **Sizes.** The dispatcher is 3,344 bytes and the client 2,076, measured on the host.
- **Tests.** 40 tests were written against stubs first, and 38 failed. Injecting 24 defects one at
  a time caught each. One injection showed a gap: a 15-byte `sender_id` decodes zero-filled and
  matched a peer whose ID ends in `0x00`, a case now tested.
- **Not yet decided.** Three StatusCodes, for a stale nonce, a zero request ID and an unset
  command, are the code's choice and stated nowhere else; the handover lists them.

## The bench's ctl gates, before its ctl roles — 2026-12-23

The host side of §1.6 is built before the firmware roles, which need §1.5's dispatcher.

- **Commands.** `bench_core` parses `ctl status`, `echo`, `mutate`, `lmk`, `pmk`, `unpeer` and
  `drop`.
- **Records.** The board that opens a stream will print `ctl_open` and `ctl_end`. They carry
  peer, stream ID, kind, size, the receive loss in force and the key case. `ctl_end` adds the
  close code, the latency, the retransmissions, the application status, and a content check.
- **Six gates.** GetStatus on a clean link must complete, matched and within 500 ms; an explicit
  failure is not a pass there, the review's point. Echo must be identical at every size from
  both roles. A mutation must be refused exactly, with nothing changed. Every opened stream must
  end exactly once. Under loss, every stream must end explicitly in bound. A wrong LMK or no
  encrypted peer must deliver nothing, while a different PMK is only reported (D-079).
- **Class 13** runs in the boards' vector corpus, through `ctl_transport`'s codec, and the vectors
  gate requires it.

The eight gate tests and the class 13 corpus test failed before the code; the parser's refusal
test failed on an injected defect.

## The radio runner, D-080's lanes, and peers installed in one step — 2026-12-23

- **Lanes without plane knowledge.** D-080 files received frames by plane in the ESP-NOW receive
  callback, but `link.hpp` says a link reads no payload. Both hold: `link::LaneQueues` is
  generic (lane depths, a full-lane policy, a classifier passed in), and `radio_session`, which
  already parses headers, owns the lane table and `lane_for()`. The images hand both to
  `link_espnow` in their config. Without them a link keeps one FIFO of 16, as before.
- **One order, one task.** `RadioRunner::run_once()` takes received frames, then sends RT when
  due and refills the ctl budget, then polls the transport. Host tests on recording links show
  RT leaving first even when a reply to a frame received in the same cycle is owed. At most 8
  received frames are taken per cycle; the rest wait in their lanes.
- **Peers.** `install_peer()` derives the keys, installs the native peer, then commits the
  session's peer, and removes the native one again if the session refuses at the end. A test
  makes another installer get there first between the two steps, to reach that rollback.

Each new suite was shown failing on an injected defect: a lane policy inverted (3 failures),
ctl polled before RT and the rollback removed (3 failures). Not proven: the task-notification
wakeups and the critical sections, which are device-only; and the runner on any board, since no
firmware uses it yet.

## The ctl stream state machine — 2026-12-23

`CtlTransport` runs streams over caller-owned slots, to D-079 and the review's fixes. 44 host
tests run two real sessions over `link_loopback`, with time in the test's hand and a filter that
drops chosen frames after authentication. Before the fixes, 13 of them failed, among them the
review's P0 case: a lost single-fragment response to a multi-fragment request. They now pass,
under ASan and UBSan too.

- **Every response acknowledged.** The responder resends until the initiator's `CLOSE COMPLETE`
  arrives. An `ACK` never acknowledges a response's last fragment, so that fragment keeps being
  resent, and keeps drawing the `CLOSE`, until it is answered.
- **Closed streams answer again.** A stream closed with a bare `CLOSE` sends it again on a
  repeated data frame. A responder resending three fragments at once drew three `CLOSE`s, so
  pending `CLOSE`s for one stream coalesce. Nothing runs twice: a lost refusal draws the same
  refusal, and the responder ran once.
- **Only `poll()` sends.** That moved one test's premise. A peer's restart shows only to a side
  that heard its old epoch, and the Hub's first `ACK` now leaves on the next poll rather than
  inside the receive call.
- **At 10 % loss, with reordering and duplication,** all 44 exchanges completed under each of five
  seeds, and every responder stream ended once the deadlines passed.

Not proven: anything on a board, the RT-first order (that is the runner's, §1.4), and costs. A
slot is about 2.2 KB: a 1051-byte outgoing buffer and a 1055-byte incoming one.

## The ctl fragment codec — 2026-12-23

`lib_firmware/components/ctl_transport/fragment.*` parses and encodes the 11-byte header, the
flags and the three records, and refuses every frame docs/14 calls `MALFORMED` that can be judged
from the frame alone. Its test is the firmware runner for vector class 13: each valid frame parses
to its stated fields and re-encodes to its canonical bytes, with reserved bits zero and nothing
after a record, and each refusal is refused. Injecting two defects failed it three ways: allowing
a short middle fragment, and misnaming `RATE_LIMITED`. D-078's short fragment and D-079's
`DATA|CLOSE` rule each failed the runner before the codec learned them. The codec is committed on
its own. The streams above it wait for the review's fixes.

## A review of the first ctl transport, and D-079 — 2026-12-23

A reviewer read the plan and the uncommitted transport
([`execution/01-ctl-transport-review.md`](execution/01-ctl-transport-review.md)). They compiled the
stream tests by hand, since they were not yet registered: 27 of 27 passed, under ASan and UBSan
too. That proves the cases that existed, and the review showed what they missed.

**A real hole.** A lost single-fragment response to a multi-fragment request could not be
recovered. The initiator resends the request's last plain `DATA`, not its `OPEN`. The responder
had closed the stream, and D-077 rule 7 re-ran only a repeated `OPEN`. The lost-response test
used a single-fragment request, where the last fragment is the `OPEN`, so it passed. D-079
answers it: every response is acknowledged by a bare `CLOSE`, the responder resends until that
arrives, and a stream closed by a `CLOSE` sends it again on any repeated data frame. The
transport no longer runs a request twice.

**Accepted, with severities changed.** The review counted three findings as blocking; one of
them is. The other two:

- **RT before ctl.** The 4-frame budget already caps how long RT can wait, and the driver's queue
  decides order on the air. Still, only one place should send, so that the order can be
  tested. That is plan work, not a decision.
- **D-076's PMK claim.** ESP-IDF's documentation says the PMK encrypts the stored LMK and the
  LMK encrypts the frame; it does not say different PMKs prevent delivery. D-079 turns that
  board check into an observation, and a later decision will rest on what the boards do.

The smaller findings are taken into the plan: NACKs bypassing the per-fragment limit, a
malformed `CLOSE` being answered, `CLOSE COMPLETE` taken as an empty response, the weak GetStatus
gate, non-transactional peer installation, and the receive-queue design pulled forward from
step 5.

## The bench report tool's three faults — 2026-12-23

Fixed by an agent in its own worktree, every new test seen failing first (*Fix the bench report tool: stale records, cut keys, split lines*).

- **Stale records.** ESP-IDF 5.5.5's USB-Serial-JTAG path keeps the oldest ~4 KB a board printed
  while nobody read the port, then drops bytes. The capture now drains until the port is quiet,
  sends `mark <token>`, and writes nothing until the board echoes it. The report drops records
  before a log's first marker and starts a new stretch at each one. The 43-second case fails the
  gate before the fix and passes after.
- **Cut keys.** Only the numeric adds capped a key at 19 characters. Keys may now be 32; a longer
  one is refused whole and the line is marked cut. The refusal counters come from
  `add_reject_counts()`.
- **Lost fields.** `LineBuilder` dropped a piece that did not fit, then kept appending. Each pair
  now goes in whole or not at all, and a cut line ends `truncated=1`. If role B's last stat line
  is cut, the fail-closed gate is NOT MEASURED, not a pass on missing zeros. On the host, a
  `LineReader` joins partial reads.

Not covered: if the board's 4 KB buffer stays full for 50 ms, ESP-IDF drops bytes, perhaps a
newline, which would glue two records into one line, and the report does not detect that yet.
`ring_drop` still counts since boot, not since the marker. Nothing here has run on a board.

## A sniffing session recorder and a tester classifier — 2026-12-24

The owner's Accessport brief (an ECU emulator the real Accessport can drive) raised one
question that decides everything after it: does the Accessport read the 2008–2014 STI's ECU
with OBD-II mode 01 or with Subaru's SSM? A web research pass found no public capture of an
Accessport, but strong convergent evidence for SSM: COBB's monitors are ECU-RAM quantities
with no mode 01 PID, HP Tuners states the stock ECU refuses memory reads over CAN, and COBB's
"Logging Type: K-Line / CAN (v1)" map flag is a transport choice (SSM2 on pin 7 at 4800 baud,
or a COBB ECU patch that lifts the CAN restriction). SSM over CAN is bare command bytes in
ISO-TP on `0x7E0`/`0x7E8`: `AA`→`EA` init carrying a 5-byte ECU ID, `A8 00` plus 3-byte
addresses → `E8` values, `B8` writes, `7F` negatives. The 2014 USDM STI calibrations are
AE5Q100V / AE5Q200V (ECU IDs 8F12783007 / 8F12787007), SH7058, EcuFlash `subarucan`. The
report and its notes are on the laptop under `reports/` and `research_notes/`, uncommitted.

**The owner's Accessport reports Logging Type: CAN** (2026-12-24, read from Tune → Show
Custom Features). So the installed map is a COBB Custom Features map, the ECU's ROM is the
patched CCF ROM, and the Accessport's logging is on the CAN diagnostic pair, where a
listen-only Hub sees all of it; no K-line tap is needed. It also means every capture from
this car describes the CCF ROM under that map, not a stock 2014 STI, and must be labelled so.

Since OBD, SSM and UDS share the CAN IDs, the question is settled by the first payload byte
after the ISO-TP PCI, and the Hub as built can see it: listen-only, SLCAN, tapped on the bus
beside the Accessport. Two host tools were added so the car visit produces an answer rather
than a hex file:

- `tools/sniff_session.py` walks 13 scripted phases (car alone, Accessport powering up,
  menu idle, one gauge, many gauges, a rev clip, datalog, read codes, reset, unplug, a
  second power-up), one `candump -l` file each with host wall-clock timestamps, and records
  start, end, frame count and a note per phase in `session.json` and `notes.md`. It reads the
  Hub's SLCAN port directly with pyserial through `can_monitor`'s line splitter and frame
  parser, opens with `C V S6 O` and closes with `C`, resumes an existing session, and refuses
  an output directory inside a git work tree.
- `tools/obduck_schema/isotp.py` reassembles ISO 15765-2 from captured frames, one state
  machine per CAN ID, recording flow controls and every anomaly (bad sequence, orphan
  consecutive frame, unfinished message) instead of guessing.
- `tools/obduck_schema/tester.py` and `tools/classify_tester.py` name every request and
  response on the diagnostic IDs from RomRaider's SSM-over-CAN command set, J1979 and ISO
  14229, pair them into exchanges, and report per phase: IDs new relative to phase 00, the
  SSM ECU ID, the `A8` address sets, request rate, longest gap, first-response latency,
  flow-control parameters, writes, and a verdict (SSM over CAN, OBD-II, UDS, mixed,
  unrecognised, or no tester traffic, which with gauges running means K-line). A mode 09
  VIN reply is marked sensitive and printed as `VIN (redacted)`; the CAL ID is printed.

34 tests across `test_isotp.py`, `test_tester_classify.py` and `test_sniff_session.py`, on
synthetic byte shapes only. Each suite was shown failing on an injected defect: the
reassembler without its sequence check, the classifier printing the VIN, the recorder not
closing the channel. Nothing here has seen the Hub or the car; the recorder ran against a
fake serial port replaying an SLCAN stream with a garbage line, a remote frame, a BELL and a
timestamped frame.

**What this does not prove.** The classification key is built from the open
implementations, not from an Accessport. SLCAN timestamps are host arrival times at
millisecond resolution, enough to classify and to measure rates, not to time the ECU's
ISO-TP responses. If the Accessport is in K-Line mode, this setup sees only the ECU's
broadcasts, and the next tool is a K-line tap.

**What it changes for the plan.** An emulator built from an OBD-II recording cannot serve an
SSM client; the brief's emulator needs an SSM responder seeded from a real `EA` init. And a
listen-only Hub can decode the Accessport's `A8`/`E8` pairs without transmitting, which is a
Hub feature that needs no TX gate. Adding `ssm_address` beside `obd_pid` as a request kind
in the diagnostic companion, and tightening mode 1 from an ID allowlist to a service
allowlist (`01`/`09`/`AA`/`A8` and flow control; no `B8`/`B0`), is proposed as a `D-nnn`,
not yet written.

## Cross-cutting issues and things needing attention

### nanopb generator — resolved, but not the way `versions.json` says — 2026-09-20

**Closed by the D-059 pass.** The runtime is vendored in `lib_firmware/components/nanopb`,
`control.pb.*` and `usb.pb.*` are generated and committed, and `tools/gen_nanopb.py --check`
is the staleness gate. `tools/vendor_nanopb.py --fetch` obtains the generator.

Two of the fixes suggested here turned out to be unavailable, which is worth recording:
**nanopb is not on the Espressif component registry** (D-059 corrects `07-libraries.md` on
that), and **`pip install nanopb` cannot reach the pinned version** — PyPI stops at 0.4.9.1,
and `pip install git+...@nanopb-0.4.9.2` fails because the repository root has no Python
packaging metadata at that tag. `versions.json`'s `generator_pip_spec` therefore does not
work as written; see the D-061/D-059/D-056 entry above.

### Fixed during integration — 2026-09-20

Two defects found when the work packages met each other. Both are repaired and verified; they
are recorded because the second one was invisible.

**The schema suite was red while CI was green.** `tools/tests/test_generator.py` asserted that
*every* file in `schema/testvectors/` changes when `signals.yaml` changes, with a hard-coded
two-file exception list. Nine hand-authored radio and USB vectors landed afterwards and the
test began failing on each of them.

The premise was wrong, not the data: `gen_schema.py` writes exactly two vector files, and the
rest are authored from specifications. The rule is now stated as what the generator *owns*
(`GENERATED_VECTORS`) rather than as files to skip, because hand-authored vectors arrive
whenever a new part of the protocol is specified and a skip-list silently turns each new one
into a failure. Adding a generated vector is rare and deliberate, so that is the side that
should require an edit. Proved non-vacuous in both directions: misclassifying a generated file
as hand-authored fails, and the original stale-regeneration check still fires.

**`tools/run_tests.py` ran nowhere.** The 109-test schema suite was invoked by no make target
and no CI job, which is why the failure above could persist while `make ci` exited 0. A test
suite outside CI is a suite that silently stops being true. Added `make schema-test`, wired
into `make ci` and into the workflow's `schema` job before `schema-validate`.

### The RT body cannot say which acquisition group a group is — verified 2026-09-20

Found while implementing step 3, and confirmed against the normative document. **This must be
closed before step 5**, because the Hub and the Gauge will otherwise each pick a reading and
the disagreement will not announce itself.

An RT acquisition group carries exactly three things:

| Off | Size | Field |
|---|---|---|
| 0 | u16 | `age_ms` |
| 2 | u16 | `present` |
| 4 | — | `f32[popcount(present)]` |

There is **no group identifier**, and `14-wire-format.md` contains no mention of one. So a
receiver holding a frame with three groups cannot say which declared acquisition group each
one is. Two readings are equally consistent with the document as written:

1. **By membership** — derive the group from which dictionary groups the present slots belong
   to. This is what the step-3 implementation does, and it refuses a wire group whose slots
   span two declared groups.
2. **By position** — wire group *k* is declared group *k*.

The consequence if the two ends disagree is precise and bad: freshness is attributed to the
wrong signals. A stale group would be read as fresh and a fresh one as stale, which is
**invariant 2 failing silently** — the exact failure the per-group design exists to prevent,
and the one step 3 was written to prove. It would present as a gauge that occasionally shows
no-data for no reason, or worse, one that keeps showing a number it should have blanked.

Either state the rule normatively in `14-wire-format.md`, or add a group identifier field.
Membership costs no bytes but forbids a group spanning two declared groups; a `u8` identifier
costs one byte per group and removes the ambiguity outright. This needs a `D-nnn` either way.

### Two gaps in the normative wire format — verified 2026-09-20

`docs/14-wire-format.md` is normative and says its frozen fields are frozen forever. Two of
them are underspecified in ways that break interoperability rather than merely reading
awkwardly. Both were found during G1 implementation and confirmed against the document.

**1. The protocol `major` and `minor` values are never stated.** The document freezes their
byte offsets and their comparison semantics — `major` differs means incompatible, refuse,
parse nothing further — but never says what the current value *is*. The only number anywhere
is `protocol_major = 1` inside `rollout/MVP.md`'s *candidate* RT message, which is not
normative and may not survive step 4.

The consequence is specific: two independent implementations of this "frozen" document can
choose different majors and then correctly refuse to talk to each other, each behaving exactly
as specified. The bootstrap prefix exists precisely so version mismatch is detectable without
a handshake; it cannot do that job while the value is undefined. G1 implemented 1.0.
**`14-wire-format.md` must state it.**

**2. The replay rule never says what a higher epoch does.** It specifies only:

> Lower epoch → reject. Same epoch, counter already seen or below the window → reject.

Accept-and-restart-the-window is the only sensible reading, and it is the case that lets a
rebooted Hub be heard again at all — but it is inference, not specification. A conservative
implementer could reject a higher epoch as "unexpected" and the system would silently stop
recovering after a Hub reboot, which is the exact scenario `epoch` exists to handle. The
failure would appear as an intermittent field fault, not a spec violation.

Seven further ambiguities are in the G1 section below, including an off-by-one in the counter
exhaustion threshold and unspecified handling of `GetStatus` carrying a wrong *non-zero* boot
nonce.

### The two RT candidates disagree on topic width — verified 2026-09-20

The most consequential defect found so far, because it changes what a *dictionary* may legally
contain depending on an encoding decision that has not been made yet.

| Source | Topic width |
|---|---|
| `docs/14-wire-format.md:224` — fixed-layout candidate | `u32 present` bitmap → **32 slots** |
| `rollout/MVP.md:210, 232` — nanopb candidate | "deliberately caps a topic at 16 slots", `max_count: 16` |

A 17-signal topic is legal under one candidate and impossible under the other. Step 4 chooses
between them, so today the bench's outcome silently decides whether a whole class of
dictionaries is valid — and anyone authoring `signals.yaml` before that decision cannot know
whether they are within budget.

This is not only a documentation inconsistency. Under invariant 7 slots are append-only and
never reused, so a dictionary that grows past 16 slots while the nanopb candidate is selected
cannot be fixed by renumbering. The generator currently warns above 16 and hard-fails above
32, which is the right conservative behaviour, but it is a workaround for an undecided spec
rather than a resolution.

Either state a single topic width that both candidates must satisfy, or state explicitly that
topic width is a bench output and that no dictionary may exceed 16 slots until step 4 closes.

### Plan and doc corrections needed — raised 2026-09-20

These came out of implementation and need a human decision or a doc edit. None was changed
unilaterally.

| Item | Where | What is wrong |
|---|---|---|
| W0 exit criterion is unreachable here | `MVP-PLAN.md` W0 | "Both MVP firmware applications compile" needs ESP-IDF, which is not installed. Either name the install as an explicit W0 task, or state that this criterion closes in CI rather than locally |
| nanopb is not an ESP registry package | `docs/07-libraries.md` | The table calls nanopb an "ESP component registry package", and that is the stated reason it is cheap to adopt. **Two agents independently found it is not published** under `nanopb/nanopb` or `espressif/nanopb`, and the pinned 0.4.9.2 tag ships no `idf_component.yml`. Integration method (submodule, `idf_component.yml` git ref, or vendored) is therefore still open and the "cheap to adopt" reasoning needs restating |
| Step 5's CI safety claim has no implementation | `MVP-PLAN.md` step 5 | The mitigation for running before provisioning is "CI refuses to tag or release that flavour" — described as a build-system guarantee rather than a convention. **No release workflow exists.** The claim is currently unbacked and must be written before step 5 begins, or the mitigation is not real |
| ESP-IDF major version not deliberated | `versions.json` | 5.5.5 was pinned by repo convention (`docs/07-libraries.md` says 5.x). ESP-IDF 6.0/6.1 exist. Decide deliberately **before** the bench locks measured numbers, since changing it afterwards invalidates them |
| Host CMake runs under Rosetta | development host | The installed CMake is an x86_64 binary on an arm64 Mac, so host tests pass under translation. CI's `macos-latest` leg covers native arm64, so this is a local-only artifact — but a native-only failure would not reproduce locally |

### Environment setup is now a skill

`.claude/skills/obduck-dev-env/` documents and verifies the four toolchains this repository
needs. Run `bash .claude/skills/obduck-dev-env/scripts/check_env.sh` before concluding that a
build failure is a code defect; it reports each component grouped by what it actually blocks
and exits non-zero when a required one is absent.

The recurring trap it exists to stop: **`export.sh` puts `idf.py` on `PATH` for the current
shell only.** `idf.py: command not found` nearly always means the shell has not sourced it,
not that the install failed. Every new terminal, agent session, and CI job needs its own
source step.

When setup needs a step the skill does not describe, add it there rather than leaving it in
one person's shell history.

<!-- END:open-issues -->
