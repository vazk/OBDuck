# `app_console` — the Console

The user-facing desktop application. Electron is its initial implementation technology, not its
permanent platform identity (D-041). Do not call it Workbench.

The Console is the project source of truth: it owns the project document and the encrypted
project-secret store, and in the MVP/V1 private-fleet trust profile it holds the project
administrator role. Device A is the runtime *manager*; those are different things — see the
vocabulary table in [`../PROJECT.md`](../PROJECT.md).

It is also the only MVP/V1 principal that may request Hub streaming, telemetry-plan, logging,
CAN-mode, or poller changes. MVP sends those operations directly over product USB; V1 may
relay end-to-end Console/A command envelopes through B.

**MVP scope** is a focused project, provisioning and live-view tool delivered first in step 6
of [`../rollout/MVP-PLAN.md`](../rollout/MVP-PLAN.md). Step 7 adds Hub command/status UX and
step 8 adds log control and retrieval. Use SavvyCAN and python-can for generic reverse
engineering; do not clone them.

TypeScript implements the Console side of the direct product USB protocol and must pass G2's
shared firmware/Console vectors. It does not implement ESP-NOW radio framing, radio replay
windows, or the RT broadcast codec in MVP.

---

## What exists now

The package builds and starts as an Electron desktop application. In addition to the W0 host
adapters, it includes Display Studio: exact round and portrait AMOLED canvases, gauge/style/view
editing, simulated states, local draft persistence, and editable JSON import/export. Installing a
compiled display bundle on physical hardware remains a later phase; Save draft is local only.

| Path | What it is |
|---|---|
| `src/main/` | Electron main process, window creation, and the IPC surface |
| `src/renderer/` | The window. Renders what the adapters report; nothing more |
| `src/serial/` | Serial discovery adapter — enumerate and group attached devices |
| `src/secret_store/` | OS protected-secret store adapter and the `SecretValue` redaction wrapper |
| `src/verify/` | `verify:host` — the checks that only a real Electron run can make |
| `src/protocol/` | **Reserved and empty.** Gate G2 work; see its README |

## Commands

Run from this directory, or from the repository root with `npm --prefix app_console run <script>`.

For a normal local launch on the currently supported Node line:

```bash
cd app_console
source "$HOME/.nvm/nvm.sh"
nvm use 22.23.2
npm ci
npm start
```

After the first install, `npm start` is normally enough. Run `npm ci` again when
`package-lock.json` changes.

| Command | What it does |
|---|---|
| `npm ci` | Install exactly the pinned dependency tree. Use this in CI, not `npm install` |
| `npm run build` | Clean `dist/`, compile TypeScript, bundle the sandboxed renderer, copy renderer assets |
| `npm test` | Vitest unit tests. No Electron, no hardware, no network |
| `npm run lint` | ESLint, including the repository naming conventions |
| `npm run typecheck` | Type-check sources *and* tests without emitting |
| `npm start` | Build, then launch the Console |
| `npm run verify:host` | Build, then run the host checks inside Electron. Exits non-zero on failure |

`build`, `test` and `lint` are the three the root-level repository commands and CI call.
`verify:host` needs a real desktop session and is not a substitute for `npm test`.

## Testing, in two tiers

`npm test` covers everything that does not need Electron: port normalization and grouping,
secret-store persistence and refusal behaviour, and redaction. The encryption backend is
injected, so the store's logic is tested against a fake and the real `safeStorage` never
enters a unit test.

`npm run verify:host` covers what only a real run can prove, and is the evidence behind the
recorded decisions below: serial enumeration on the actual machine, `safeStorage` round-trip
through a reopened store, and a window startup check that loads the real window offscreen and
confirms the preload bridge crosses the context-isolation boundary and IPC completes.

## Recorded decisions

These are implementation choices made under W0. None of them changes the architecture in
[`../PROJECT.md`](../PROJECT.md); if one ever needs to, it becomes a `D-nnn` in
[`../docs/00-decisions.md`](../docs/00-decisions.md) first.

### Primary MVP host OS: macOS on Apple silicon

Verified on macOS 14.3, darwin 23.3.0, arm64. This is the developer's machine and the only
platform where the Console has been run. Linux and Windows are best-effort until V1, and
cross-platform packaging is explicitly not allowed to block the first working Console
(`../rollout/MVP-PLAN.md` § W0). Nothing in the source is macOS-only: the one place the
platform matters is `resolve_open_path`, which takes the platform as a parameter and is
tested for all three.

### Protected secret store: Electron `safeStorage`, not `keytar`

| | |
|---|---|
| **`safeStorage`** | Ships inside Electron. No native module, so nothing to rebuild against each Electron ABI, which is what `../docs/07-libraries.md` warns about. Maintained as long as Electron is. On macOS the key lives in the login Keychain |
| **`keytar`** | Archived by its maintainers in 2023. A native module needing a rebuild per Electron ABI, plus a libsecret dependency on Linux. Adding an unmaintained native dependency to store keys is the wrong trade |

What `safeStorage` actually is matters: an encrypt/decrypt oracle keyed by an OS-protected
key, not a per-item credential vault. Ciphertext lives in the Console's own store file and
anything running as the signed-in user with access to the Console's Keychain entry can
decrypt it. That matches MVP's stated trust model, where
[`../docs/17-mvp-usb-protocol.md`](../docs/17-mvp-usb-protocol.md) already says the USB
stream is unencrypted and an MVP device's flash is not extraction-resistant.

One trap is handled in `safe_storage_backend.ts`: on Linux with no keyring, `safeStorage`
falls back to a hardcoded password (`basic_text`) and still reports encryption as available.
That is obfuscation, not OS protection, so the backend rejects it rather than accepting it
quietly. Revisit the whole choice for V1, where flash encryption and Secure Boot arrive and
the threat model changes.

A second trap is macOS-specific and surfaces on **every Electron upgrade during development**.
The prebuilt Electron binary is ad-hoc (linker) signed with no stable designated requirement,
so the login-Keychain item holding the `safeStorage` key — `Electron Safe Storage`, created by
whichever Electron first ran the app — grants access to that exact binary and no other. After
an upgrade the lookup returns `userCanceledErr (-128)`, `isEncryptionAvailable()` reports
false, and `verify:host` fails its secret-store check. Nothing is corrupted and no other check
is affected; clearing the stale `Electron Safe Storage` item from the login keychain lets the
new binary create one it owns. This is a consequence of running an unsigned development
Electron, and V1 packaging should end it — a Developer ID signed application keeps a stable
code requirement across versions, which is why a released app does not re-prompt on update.

### Serial library: `node-serialport`

As recommended in `../docs/07-libraries.md`. Its native bindings are N-API, so the published
prebuild loads in Electron with no rebuild step — confirmed by `verify:host` running
enumeration inside Electron 41 on this machine.

The Electron 39 → 41 bump (D-058) is what actually tested that claim, and it held: `npm ci`
ran no `node-gyp` step and left no `build/` directory, and the same
`prebuilds/darwin-x64+arm64/` binary enumerated ports inside both Electron majors even though
Electron's in-process Node went from 22 to 24. That is the whole reason the library was chosen
over an ABI-bound native module.

## Two things about serial ports that the Console must not get wrong

**macOS never enumerates the path you open.** `@serialport/bindings-cpp` reads
`kIODialinDeviceKey`, so every macOS port comes back as `/dev/tty.*`, and the `/dev/cu.*`
callout twin the kernel also publishes is never listed. `SerialPortDescriptor` therefore
carries both `path` (as reported) and `open_path` (what to open). Filtering dial-in paths out
would discard every macOS port, including the Hub's.

**Identity comes from probing, not from position.** Step 6 must identify a Hub or Gauge
"without guessing serial-port order". A Hub exposes two CDC interfaces — the Console product
interface and SLCAN — and on macOS there is no interface number to tell them apart, because
macOS supplies no `pnpId`. The foundation this package provides is grouping: ports are
collected into the physical device they belong to, keyed on the USB serial number where there
is one, and `select_probe_candidates` returns that device's interfaces in a defined probe
order. Which interface is the product interface is then settled by a `Hello` request, per
[`../docs/17-mvp-usb-protocol.md`](../docs/17-mvp-usb-protocol.md), in `src/protocol/`.

A device with no USB serial number is flagged `has_stable_key: false`: it cannot be
recognised after a replug and two identical units are indistinguishable until probed. Surface
that to the operator rather than hiding it.

## Pinned versions

Every dependency is pinned to an exact version, per `../rollout/MVP-PLAN.md` § W0 — no `^`,
no `*`, no moving branch. **`package.json` is the source of truth for these**;
`package-lock.json` is committed and CI must use `npm ci`. The notes below are the reasoning
behind the choices, not a second place to read the numbers from.

- **Electron** targets 41.7.2 or newer, and **Node 22.12 or newer** is the baseline (D-058).
  Electron 39 carried two high-severity `extract-zip` advisories with no `overrides` remedy —
  install-time and dev-only, but unfixable while Node 20 capped the Electron line. Taking the
  jump while the Console is still scaffolding costs almost nothing; every week of interface
  work would have made it cost more. The bump is applied: `engines.node` is the 22.12 floor,
  `electron` is the pinned 41.x, and `npm audit` reports no vulnerabilities at any level
  because Electron 41 replaced `extract-zip` with a vendored fork.
- **Vitest** is on 5.x, which requires Node 22.12 or newer. It was held on 4.x only by the
  Node 20 cap, so it moved with the same bump; the 193 tests pass unchanged and neither the
  config nor any test needed an edit.
- **TypeScript** stays on 5.x. TypeScript 7's native port is not yet worth the ecosystem
  churn, particularly against typescript-eslint.
- **ESLint** stays on 9.x, which is the major typescript-eslint 8 supports.
- **esbuild** is a build-time-only MIT dependency. It bundles the renderer with the display
  authoring core so Chromium receives one local script; no bundler or UI framework ships at
  runtime.
