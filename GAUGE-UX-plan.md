# Gauge UX implementation plan

Date started: 2026-09-20

This plan turns the Gauge UX research into a sequential implementation track. No parallel work
is assumed. Progress and handoff details live in [`GAUGE-UX-progress.md`](GAUGE-UX-progress.md).

## Outcome

The Console lets a user build a reusable library of gauge styles, place one or more gauges on
either supported AMOLED display, preview the result with simulated or live values, assign the
configuration to a physical Gauge, and install it without replacing firmware. A Gauge stages,
validates, and atomically activates the resulting declarative display bundle.

The first supported display families are:

1. Waveshare ESP32-S3 Touch AMOLED 1.43, 466 x 466, round.
2. Waveshare ESP32-S3 Touch AMOLED 1.64, 280 x 456, portrait.

The 1.64 V1 and V2 hardware revisions need distinct firmware board profiles even though they
share one editor canvas shape. The 1.43 profile must also identify its actual panel controller
rather than assuming every board sold under the product name is identical.

## Existing foundation to keep

- `app_console` remains the Electron application. Its isolated renderer and preload boundary stay
  intact.
- `schema/generated/signals.ts` remains the generated Console view of the signal dictionary.
  Layouts bind to signal names and expected units, never wire slot numbers.
- `lib_firmware/components/gauge_ui` remains the host-tested, allocation-bounded layout and
  rendering policy layer.
- `fw_gauge/main/display` remains the device display/touch/LVGL adapter.
- Existing USB and `ctl` object transfer carries display bundles. Gauge UX does not introduce an
  image-specific or editor-specific transport.
- A display bundle contains bounded declarative data and assets only. It cannot contain scripts,
  bytecode, native modules, callbacks, expressions, or shaders.

## Constraints and gates

- The current C++ layout supports at most eight widgets per view, with `DIAL`, `NUMBER`, `BAR`,
  and `LAMP` kinds. Console validation must enforce the same limit until a recorded decision
  changes both sides.
- Firmware string arrays include their terminating NUL. Console validation therefore permits at
  most 39 UTF-8 bytes for a signal name, 11 for an expected unit, 15 for a label, and 23 for a
  view name.
- Unknown dictionaries, unresolved signals, unit mismatches, stale groups, and absent data never
  render a believable numeric value.
- Display work must preserve partial rendering, small dirty regions, true-black OLED backgrounds,
  pixel shift, and explicit no-data states.
- The display source compiles, and no display behavior has been proved on hardware.
  Documentation and progress reports must keep that distinction visible.
- `DisplayBundle` format 1 is frozen (D-094): `schema/display.proto`, bounded by
  `display.options`, which is now the single source of the limits above; its largest encoding is
  9,414 bytes. It has no assets and no renderer ABI, and its labels and view names are printable
  ASCII. The rules are in `docs/14-wire-format.md` § *Display bundle format 1 — frozen*, and its
  USB install in `docs/17-mvp-usb-protocol.md` § *Object transfer and layout install*. Asset
  encodings wait for a later format and its own decision.
- UI implementation starts only after the project has explicit design context for audience,
  personality, theme, and accessibility. Store that context in `.impeccable.md`.

## Sequential implementation

### Phase 1 — Console domain model and validation

Build the editor's framework-independent core under `app_console/src/display_studio/`.

Deliverables:

- Versioned in-memory document types for display configurations, views, gauge instances, styles,
  signal bindings, scale behavior, and pixel bounds.
- A display-profile registry for the round 466 x 466 target and the portrait 280 x 456 targets.
- Pure validation with stable issue codes and precise paths.
- Validation of identifiers, references, UTF-8 byte limits, widget count, panel bounds, numeric
  ranges, signal existence/type/unit compatibility, and unsupported profile capabilities.
- Factories for a minimal valid document and built-in starter styles.
- Unit tests that prove valid multi-gauge layouts pass and unsafe or unrenderable layouts fail.

Exit:

- `npm run typecheck`, `npm run lint`, and focused tests pass.
- No Electron, DOM, serial port, or hardware dependency is required to exercise the model.
- No wire serialization has been claimed or introduced.

### Phase 2 — Deterministic bundle intermediate representation

Add a compiler boundary between editable documents and device data. This phase produces a
deterministic intermediate representation (IR), not yet the frozen wire bytes.

Deliverables:

- Compile an editor document against a selected signal dictionary and display profile.
- Strip editor-only metadata; order views, widgets, styles, and assets deterministically.
- Resolve and report dependencies while retaining name-based signal bindings.
- Calculate worst-case decoded memory, asset storage, and dirty-region budgets.
- Produce stable golden fixtures consumed by TypeScript tests and, where applicable, C++ host
  tests.
- Define a `DisplayService` interface with in-memory/mock implementations for list, validate,
  compile, install, activate, and status operations.

Exit:

- Semantically identical documents compile to identical IR.
- Every rejected document reports actionable issues before transport starts.
- The editor can be developed against the mock service without USB or a Gauge.

### Phase 3 — Editor and preview

Implement the Console UI after `.impeccable.md` records the design context.

Deliverables:

- Display selector with exact round/portrait canvas and safe-area overlays.
- Gauge library, view list, layer selection, property inspector, undo/redo, copy/paste, snapping,
  keyboard movement, and common multi-gauge layout commands.
- Style selection and editing for dial, numeric, bar, and lamp gauges.
- Simulated signal controls and deterministic demo scenarios for normal, stale, missing,
  warning, and limit values.
- Accessible keyboard operation, visible focus, reduced-motion behavior, and non-color-only
  status communication.
- Autosaved drafts plus explicit export/import of an editable project file.

Implementation notes:

- Keep the renderer sandboxed and expose only narrow typed capabilities through preload.
- Use Canvas/SVG only for desktop preview. The compiled device representation targets LVGL and
  pre-rasterized bounded assets; browser code never runs on a Gauge.
- Evaluate Konva for canvas transforms after the interaction spike. Record its license before
  adding it. Do not add React solely for the editor.

Exit:

- A user can create, edit, save, reopen, and preview a two-or-more-gauge layout for each target
  geometry with no connected hardware.

### Phase 4 — Firmware layout parity

Status: complete at the pre-hardware gate. The host-tested model, semantic validation, lifecycle
states, style-bearing render plans, navigation policy, LVGL adapter changes, and cross-language
golden are implemented. Compiling and observing the excluded display sources remains Phase 5.

#### Phase 4 quality gate — review findings

Completed in this order so new work did not build on known-bad behavior:

1. Fix dirty-epsilon accumulation against the last painted value and make legacy `set_view()`
   reject an oversized public `widget_count` without replacing the active view.
2. Prevent import data loss, generate collision-free widget IDs after draft reload, restore rejected
   inspector values, validate local drafts before opening them, and make cancelled drags harmless.
3. Bind mock compilation to the selected dictionary identity and clone all constructor-owned
   validation inputs.
4. Add the missing validator/editor/service branch coverage identified by the review.
5. Record the selected non-wire layout limits and add a cross-language drift check instead of
   relying on copied-number comments.
6. Remove `GAUGE-UX-BUGS.md` only after every item is fixed, tested, or re-filed as an explicit
   future task.

Evolve the host-tested C++ model and renderer to consume everything emitted by Phase 2.

Deliverables:

- C++ structures and validation matching the selected IR limits.
- Style lookup and all four widget renderers in `gauge_ui`/LVGL.
- Multiple views, default view, independent/follow-group behavior, local swipe navigation, and
  long-press menu policy.
- Normal, stale, unavailable, dictionary-updating, incompatible, and waiting-for-vehicle states.
- Golden parity tests between TypeScript compilation and C++ interpretation.

Exit:

- Host tests cover every widget/state combination and deliberately fail on unit, bound, reference,
  and limit errors.

### Phase 5 — Board profiles and physical bring-up

Complete review package R2 before claiming device rendering works.

Deliverables:

- Record compatible LVGL, panel-driver, and touch-driver versions.
- Verify the schematics and physical boards, then create explicit board profiles for the 1.43
  board and both 1.64 revisions.
- Keep editor display geometry separate from GPIO/panel/touch configuration.
- Enable and compile the display sources; flash each board revision available.
- Validate initialization, color/rotation, tearing, touch coordinates, brightness, partial
  refresh, pixel shift, and stale/no-data behavior.
- Measure frame time and memory for representative one-, two-, four-, and eight-widget views.

Exit:

- The relevant Step 3 and R2 criteria in `rollout/MVP-PLAN.md` are met and recorded with hardware
  evidence.

### Phase 6 — Freeze and implement `DisplayBundle`

Turn the proven IR into a protocol object only after recording the format decision.

Status: the decision is D-094, and its foundation is built: `schema/display.proto` and the
`usb.proto` object-transfer messages with their generated codecs, the shared interface header
`usb_protocol/object_service.hpp`, vector class 14 (`display_bundle_v1.json`) and
`usb_object_exchanges_v1.json`, each written by a generator under `tools/vectors/` and checked by
a Python model. The encoder, the decoder and validator, the display slots and the boot selection
are not built. Format 1 carries no palette, font or image assets; those deliverables move to a
later format.

Deliverables:

- Decision record and current-state specification for schema version, renderer ABI, hardware
  compatibility, maximum encoded/decoded sizes, asset formats, hashes, and activation behavior.
- Bounded TypeScript encoder and C++ decoder/semantic validator.
- Manifest, layouts, styles, palette/font/image assets, and signal-dictionary compatibility.
- Cross-language golden fixtures, malformed-input corpus, decoded-size checks, and fuzz coverage.
- Flash/SD inactive staging, whole-object SHA-256 verification, atomic activation, rollback, and
  boot recovery.

Exit:

- Corrupt, incompatible, incomplete, oversized, or interrupted bundles leave the prior bundle
  active.
- A newly activated bundle survives reboot and renders against the correct dictionary.

### Phase 7 — Direct USB installation

Connect `DisplayService` to the existing Console protocol and first install to a Gauge directly
over USB.

Status: the USB family is specified (types `0x0060` to `0x0065` and `IdentifyGauge`'s payload,
D-094) and not built. MVP's supported board geometry is the 466 × 466 round panel, run on the
CO5300 unit; the portrait profiles are valid data that no MVP firmware reports.

Deliverables:

- Typed preload/main-process operations; no serial capability exposed directly to the renderer.
- Device capability query, compatibility preflight, transfer progress, cancellation, resume,
  commit, activation result, and concrete failure reporting.
- Identify-display and assignment by stable device ID.

Exit:

- One Console edit can be compiled, transferred, atomically activated, rebooted, and rendered on
  each supported board geometry.

### Phase 8 — Bridge delivery and fleet UX

Reuse the V1 bounded `ctl` object-transfer path for Bridge-to-Gauge delivery.

Deliverables:

- Targeted installation, sequential batch updates, progress/resume, reconciliation, and replacement
  flows.
- Transfer rate limiting below `rt` traffic; the old bundle remains visible until activation.
- Per-Gauge capability and active-bundle status in the Console.

Exit:

- Two to eight Gauges can receive assigned bundles without routing them through the Hub or
  interrupting live telemetry.

### Phase 9 — Product hardening

Deliverables:

- Long-duration OLED burn-in, temperature, sunlight, power-loss, storage-wear, and RF/load tests.
- Electron packaging for macOS and Windows, signed/notarized when distribution begins.
- Migration tests for editable documents and display bundles.
- Dependency/license inventory and user documentation.

Exit:

- The display portion of V1 acceptance is met in the installed vehicle configuration.

## Test strategy

- Pure TypeScript unit tests for the editor model, validation, commands, compiler, and budgets.
- Golden cross-language fixtures for every frozen representation.
- Host C++ tests for bundle validation and gauge interpretation without hardware.
- Electron integration tests only at preload/IPC boundaries.
- Real-browser interaction tests for editor workflows once the UI exists.
- ESP-IDF compile checks for every panel/profile variant.
- Physical tests are recorded separately from simulated and host tests; one never substitutes for
  the other.

## Definition of done

Gauge UX is complete when an editable Console project can configure different multi-gauge views
for the 1.43 and 1.64 displays, preview all degraded states, compile deterministically, install
through the existing secure object-transfer infrastructure, atomically activate on the assigned
Gauge, survive reboot, and render live signals by dictionary name with correct units and freshness.
