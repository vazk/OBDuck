# Gauge UX progress

Last updated: 2026-11-08

This is the resumable handoff log for [`GAUGE-UX-plan.md`](GAUGE-UX-plan.md). Update it whenever a
meaningful slice starts or finishes. Do not use it to make architecture decisions; those belong in
`docs/00-decisions.md` with the corresponding current-state document update.

## Current status

- Completed phases: Phase 1 — Console domain model and validation; Phase 2 — deterministic
  bundle intermediate representation and mock service boundary; Phase 3 — editor and preview;
  Phase 4 — firmware layout parity at the pre-hardware gate.
- In progress: Phase 5 — board profiles and physical bring-up. The software half is done for the
  1.43 board. No board has run it, and the 1.64 board profiles are not started.
- Starting commit: `f7cf2e1` on `main`.
- Worktree state at start: clean.
- Parallel work: Phase 2 used three non-overlapping Terra agent slices, followed by root-agent
  integration and verification. The separate R4/R5 work was merged by `b6604ff`. No agent work
  remains active.
- Hardware evidence: the demo renders on one 1.43 board, a CO5300, at about 40 to 45 fps
  (2026-12-22), with the owner's requested orange styling. Step 3's exit criteria are met there.
  The 1.64 boards have not been run.

## Completed in this workstream

- Read `rollout/FINAL-REVIEW-2026-09-20.md`, the current handover, decisions, display/UI docs,
  Console scaffold, Gauge layout model, and R2/Step 3 exit criteria.
- Confirmed the review's R1 correctness package is already complete in the current tree.
- Defined the sequential implementation and test gates in `GAUGE-UX-plan.md`.
- Added the framework-independent display authoring model in
  `app_console/src/display_studio/domain/model.ts`.
- Added built-in profiles for 466 x 466 round SH8601 and CO5300 targets and 280 x 456
  portrait CO5300 V1/V2 targets. The two 1.64 revisions share geometry but retain distinct
  hardware target IDs.
- Added independent-document factories and one starter style for each currently supported Gauge
  widget kind.
- Added pure validation with stable issue codes, JSON-like paths, error/warning severity, firmware
  UTF-8/count limits, reference checks, dictionary type/unit checks, numeric checks, and native
  panel bounds.
- Added eight tests covering both geometries, multi-gauge views, exact panel edges, aggregated
  errors, future-signal warnings, UTF-8 byte limits, duplicate references, and widget limits.
- Extended `tools/gen_schema.py` so the Console-local signal catalog is generated from
  `schema/signals.yaml` and checked for staleness. `schema/generated/signals.ts` remains for its
  existing consumers; both artifacts are required to be identical.
- Added a narrow catalog adapter that exposes the generated entries and their canonical SHA-256
  identity without copying signal definitions by hand.
- Added a deterministic non-wire compiler IR. It removes editor-only IDs, includes only referenced
  styles, canonicalizes equivalent styles, retains signal names, and reports resolved/unresolved
  signal dependencies.
- Preserved authored view order as swipe/navigation order and widget order as layer order. An
  integration review caught and corrected an earlier implementation that sorted both.
- Added non-wire geometry budgets for panel pixels and overlap-counted widget rectangle areas. No
  encoded-byte, decoded-memory, or asset-storage claim is made before the bundle format is frozen.
- Added an async `DisplayService` capability boundary and in-memory implementation with isolated
  document persistence, optimistic revisions, validation, compilation, and simulated
  install/activate/status behavior.
- Kept mock compilation IDs explicitly service-local. They are not hashes, object IDs, bundle IDs,
  or protocol values, and the mock performs no transfer or physical-device operation.
- Added 12 Phase 2 tests across catalog integration, deterministic compilation, issue propagation,
  persistence isolation, revisions, and the mock compile/install/activate lifecycle.
- Checkpointed phases 1 and 2 in `9bd3a22`, then merged the completed R4/R5 branch into `main`
  with `b6604ff`.
- Ran the integrated host, schema, Console, and firmware gates. The restricted macOS sandbox
  blocked ESP-IDF's process-information probe, so the unchanged firmware gate was rerun outside
  that sandbox and passed for `fw_hub`, `fw_gauge`, and `tools/ci/idf_compile_check`.
- Added a framework-independent `EditorSession` for Phase 3. It supports view and multi-widget
  selection, grid-snapped and panel-clamped movement, copy/paste with unique IDs, deletion,
  authored layer order, and bounded undo/redo history without introducing a visual dependency.
- Added six editor-session tests covering round and portrait profiles, relative multi-selection
  movement, paste order and IDs, deletion, and undo/redo.
- Recorded the confirmed audience, quiet/precise/crafted tone, Tatch-inspired warm neutral design
  language, limited UX palette, dual themes, and accessibility constraints in `.impeccable.md`.
- Added pinned, MIT-licensed `esbuild@0.27.0` as a build-only dependency so the sandboxed renderer
  can import the real display model and editor core without adding React, Konva, or a UI kit.
- Replaced the W0 placeholder with a responsive three-region Display Studio in light and dark
  modes: gauge library and layers, exact AMOLED workbench, and focused property inspector.
- Added exact 466 x 466 circular and 280 x 456 portrait previews with visible safe areas, true-black
  panel surfaces, profile/controller selection, and two starter views for each geometry.
- Wired add, selection, shift multi-selection, pointer movement, 1/8 px keyboard movement, grid
  snapping, panel clamping, copy/paste, delete-with-undo, front/back layer movement, alignment,
  distribution, and bounded undo/redo to `EditorSession`.
- Added signal and style selection, geometry and scale editing, and shared gauge-style color editing.
- Added deterministic normal, limit, stale, and no-data preview scenarios whose state is always
  labeled in text rather than communicated by color alone.
- Added per-profile local autosave, explicit in-session mock-service saves, and editable JSON
  export/import. No device transfer or bundle bytes are implied by the Save draft action.
- Preserved host diagnostics behind a compact status drawer and retained the context-isolated
  preload/IPC boundary.
- Captured and visually reviewed a light round editor and dark portrait editor in real Electron.
  The review caught and corrected starter rectangles that fit the square bounds but crossed the
  round panel's visible chord.
- Expanded editor-session coverage to 11 tests, including inspector updates, document naming,
  layer ordering, alignment/distribution, and shared style palette edits.
- Started Phase 4 with an allocation-bounded C++ `DisplayLayout` matching the compiler IR's
  profiles, style palettes, style references, multiple views, default view, and `follow_group`.
- Selected and enforced matching non-wire static limits on both sides: eight views, sixteen
  compiled styles, eight widgets per view, and six decimal places. Unused editor-library styles
  do not count against the compiled-style limit.
- Added semantic C++ validation for profile, counts, default/style references, kind compatibility,
  fixed-string termination, finite scale values, decimal/dirty thresholds, and native panel
  bounds. Optional dictionary compatibility validation also checks the value type and expected unit
  of known signals while retaining the intended per-widget degraded behavior for unknown/future
  signals.
- Extended `LayoutInterpreter` with atomic full-layout installation, default-view selection,
  local next/previous/select navigation, follow-group policy exposure, and style lookup while
  preserving its existing single-view API.
- Hardened runtime signal resolution so a lamp cannot consume an `f32` signal and a numeric gauge
  cannot consume a boolean even if activation validation is bypassed.
- Added a dedicated host suite covering both display geometries, all four widget kinds, invalid
  references/bounds/scales/strings/counts, dictionary mismatches, navigation wrapping, and
  rejection without replacing the active layout.
- Updated `app_console/README.md` with the current Display Studio scope and exact launch commands.
- Closed every item from the temporary Gauge UX review report. Dirty thresholds now accumulate
  against the last painted value; malformed legacy views are refused atomically; import, reload,
  ID allocation, rejected inspector edits, cancelled drags, double saves, dictionary identity, and
  service input ownership all have focused regressions.
- Added missing editor-operation and every-validator-code coverage, plus a mechanical test that
  compares Console limits and panel extents with the C++ sources.
- Recorded D-067 and updated `docs/10-display-ui.md` with the bounded non-wire semantic model. The
  temporary `GAUGE-UX-BUGS.md` was removed after all findings were closed.
- Added `GaugeColors` by value to every widget render plan and applied background, foreground,
  accent, muted, warning, and label styling in the LVGL adapter for dial, number, bar, and lamp.
- Added explicit dictionary-updating, incompatible, waiting-for-vehicle, no-signal, degraded, and
  normal screen states with safe blanking and LVGL status overlays.
- Replaced logging-only gestures with queued next/previous/menu actions. The application consumes
  them after LVGL returns, switches the interpreter locally, and rebuilds the active root as a cut;
  follow-group notification remains an explicit later `ctl` integration point.
- Converted the Gauge bring-up configuration to a validated two-view `DisplayLayout` exercising all
  four widget kinds and default/local navigation.
- Added `schema/testvectors/display_layout_ir_v1.json`, asserted exact TypeScript compiler output,
  and consumed the same fixture in the C++ host suite to validate and interpret its default view.

## In progress

Phase 5, software half, done 2026-11-08 for the 1.43 board: LVGL, panel and touch dependencies are
pinned, the pin map is filled from the vendor schematic and demo code, the display sources compile
in every firmware build with no warnings, and `fw_gauge/README.md` § *Bring-up* gives the procedure.
No claim is made that any of it works on a physical board. Details are in
`rollout/MVP-PLAN-implementation-notes.md`.

## Design context

The user confirmed a visually simple, aesthetically pleasing interface with a limited UX palette,
light and dark themes, and colors, typography, and interaction character inspired by Tatch. The
durable interpretation is in `.impeccable.md`; it is inspiration, not copied layout or branding.

## Known boundaries and blockers

- The display bundle wire schema and renderer ABI are not frozen. Do not add a decoder or protocol
  messages until a `D-nnn` records the format and the current-state docs are updated.
- `schema/generated/signals.ts` is generated for the Console but is outside `app_console/src` and
  is not in the current TypeScript compilation. The Console-local generated artifact now solves
  this without introducing a second hand-maintained dictionary.
- The vendor lists SH8601 and CO5300 for the 1.43 product. The firmware identifies the panel at boot
  and drives either, which conflicts with D-036 and `docs/03-hardware.md`. The owner has that
  decision open; see `rollout/HANDOVER.md`.
- The 1.64 V1 and V2 boards have different pin assignments and incompatible vendor examples. They
  share editor geometry but not a firmware board profile.
- The current `fw_gauge/main/display` implementation is fixed to 466 x 466. Its pins are filled in
  and await the owner's sign-off, `OBDUCK_GAUGE_PINS_VERIFIED`; until then it touches no display GPIO.
- FT3168 compatibility with the selected ESP-IDF touch component is an assumption until tested.

## Resume checklist

1. Run `git status --short` and read the latest entries in this file.
2. Read `.impeccable.md` before changing the editor UI.
3. Run from `app_console`: `npm run typecheck`, `npm run lint`, and `npm test`.
4. Update the completed/in-progress sections, test results, changed paths, and next exact action.
5. Do not claim a physical display result until it is observed and recorded on the named board
   revision.

## Test log

- 2026-11-08, `make ci` on pinned ESP-IDF 5.5.5: 33 host programs, 166 schema tests, 23 Console files
  and 313 tests, lint clean, `fw_hub`, `fw_gauge` and `tools/ci/idf_compile_check` built, no compiler
  warnings. Nothing was run on a board.
- `npm run typecheck`: passed.
- `npm run lint`: passed.
- Focused review regressions passed before the full suite, including editor workflow, service,
  compiler-golden, firmware-limit parity, and C++ layout/interpreter coverage.
- Full Console suite after the Phase 4 review fixes: 19 files, 282 tests passed.
- Phase 4 focused Console validation/compiler suite: 2 files, 12 tests passed.
- Firmware host suite after the Phase 4 layout/interpreter slice: 24 tests passed, including the
  new `gauge_layout_validation_test`.
- Pinned ESP-IDF 5.5.5 firmware gate: `fw_hub`, `fw_gauge`, and
  `tools/ci/idf_compile_check` all compiled. The first sandboxed attempt hit the known macOS
  `psutil` process-query restriction; the approved rerun outside that restriction passed.
- `npm run build`: passed.
- `npm run verify:host`: passed in real Electron 41.10.7, including the preload bridge, renderer,
  protected store, and serial enumeration.
- Schema toolchain: 149 tests passed.
- `make schema-validate`: passed, including generated-artifact, nanopb, and vendored-runtime checks.
- `git diff --check`: passed.
- The shell printed pre-existing locale and non-writable `pyenv` rehash warnings; neither affected
  the commands or their exit status.

## Changed paths

- `GAUGE-UX-plan.md`
- `GAUGE-UX-progress.md`
- `app_console/src/display_studio/domain/model.ts`
- `app_console/src/display_studio/domain/profiles.ts`
- `app_console/src/display_studio/domain/defaults.ts`
- `app_console/src/display_studio/domain/validation.ts`
- `app_console/src/display_studio/domain/validation.test.ts`
- `app_console/src/display_studio/domain/firmware_parity.test.ts`
- `app_console/src/display_studio/compiler/ir.ts`
- `app_console/src/display_studio/compiler/compile.ts`
- `app_console/src/display_studio/compiler/compile.test.ts`
- `app_console/src/display_studio/services/display_service.ts`
- `app_console/src/display_studio/services/in_memory_display_service.ts`
- `app_console/src/display_studio/services/in_memory_display_service.test.ts`
- `app_console/src/display_studio/signals/generated.ts`
- `app_console/src/display_studio/signals/catalog.ts`
- `app_console/src/display_studio/signals/catalog.test.ts`
- `app_console/src/display_studio/editor/editor_session.ts`
- `app_console/src/display_studio/editor/editor_session.test.ts`
- `app_console/src/renderer/index.html`
- `app_console/src/renderer/renderer.css`
- `app_console/src/renderer/renderer.ts`
- `app_console/src/renderer/editor_workflow.ts`
- `app_console/src/renderer/editor_workflow.test.ts`
- `app_console/src/main/console_window.ts`
- `app_console/scripts/bundle_renderer.mjs`
- `app_console/scripts/capture_renderer.cjs`
- `app_console/package.json`
- `app_console/package-lock.json`
- `app_console/README.md`
- `.impeccable.md`
- `versions.json`
- `docs/07-libraries.md`
- `docs/00-decisions.md`
- `docs/10-display-ui.md`
- `tools/gen_schema.py`
- `tools/tests/test_generated_builds.py`
- `tools/tests/test_generator.py`
- `rollout/HANDOVER.md`
- `rollout/MVP-PLAN.md`
- `rollout/MVP-PLAN-implementation-notes.md`
- `lib_firmware/components/gauge_ui/include/obduck/gauge_ui/layout.hpp`
- `lib_firmware/components/gauge_ui/include/obduck/gauge_ui/interpreter.hpp`
- `lib_firmware/components/gauge_ui/src/layout.cpp`
- `lib_firmware/components/gauge_ui/src/interpreter.cpp`
- `lib_firmware/components/gauge_ui/test/gauge_layout_validation_test.cpp`
- `lib_firmware/components/gauge_ui/test/gauge_layout_test.cpp`
- `lib_firmware/components/gauge_ui/CMakeLists.txt`
- `fw_gauge/main/display/gauge_lvgl.hpp`
- `fw_gauge/main/display/gauge_lvgl.cpp`
- `fw_gauge/main/gauge_main.cpp`
- `schema/testvectors/display_layout_ir_v1.json`
- `tools/ci/idf_compile_check/main/compile_check_main.cpp`

## Next exact action

Finish Phase 5 on the 1.43 board: follow `fw_gauge/README.md` § *Bring-up*, record the panel ID,
touch behaviour, rotation, frame times and memory, then settle the D-036 question. Bring up one named
board at a time and record physical evidence. Keep DisplayBundle bytes and installation out of scope
until the later format decision.
