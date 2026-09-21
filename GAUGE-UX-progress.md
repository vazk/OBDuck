# Gauge UX progress

Last updated: 2026-09-20

This is the resumable handoff log for [`GAUGE-UX-plan.md`](GAUGE-UX-plan.md). Update it whenever a
meaningful slice starts or finishes. Do not use it to make architecture decisions; those belong in
`docs/00-decisions.md` with the corresponding current-state document update.

## Current status

- Completed phases: Phase 1 — Console domain model and validation; Phase 2 — deterministic
  bundle intermediate representation and mock service boundary.
- Current phase: Phase 3 — editor and preview. The framework-independent editor-session core is
  implemented; the visual shell and canvas preview remain.
- Starting commit: `f7cf2e1` on `main`.
- Worktree state at start: clean.
- Parallel work: Phase 2 used three non-overlapping Terra agent slices, followed by root-agent
  integration and verification. The separate R4/R5 work was merged by `b6604ff`. No agent work
  remains active.
- Hardware evidence: none. Existing display sources remain unproved on a physical board.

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

## In progress

Phase 3 is in progress. The editor-session core is complete and verified. The application shell,
widget palette, property inspector, exact round/portrait canvas previews, and interactive canvas
bindings have not started because they require the pending design context below.

## Pending user design context

The UI implementation phase is intentionally gated on explicit design context. Record the answers
in `.impeccable.md` before changing the editor interface:

- Primary user and their working context.
- Three brand/personality words and the intended emotional response.
- Light, dark, or both; any required or forbidden colors.
- Reference and anti-reference applications, if any.
- Accessibility target beyond keyboard use, visible focus, reduced motion, and non-color-only
  states.

This does not block domain, compiler, protocol, firmware, or hardware-foundation work.

## Known boundaries and blockers

- The display bundle wire schema and renderer ABI are not frozen. Do not add a decoder or protocol
  messages until a `D-nnn` records the format and the current-state docs are updated.
- `schema/generated/signals.ts` is generated for the Console but is outside `app_console/src` and
  is not in the current TypeScript compilation. The Console-local generated artifact now solves
  this without introducing a second hand-maintained dictionary.
- The 1.43 product name may cover panel-controller variants. Verify the actual board before choosing
  the firmware target profile.
- The 1.64 V1 and V2 boards have different pin assignments and incompatible vendor examples. They
  share editor geometry but not a firmware board profile.
- The current `fw_gauge/main/display` implementation is fixed to 466 x 466 and SH8601, excluded
  from the build, and has an intentionally blank pin map.
- FT3168 compatibility with the selected ESP-IDF touch component is an assumption until tested.

## Resume checklist

1. Run `git status --short` and read the latest entries in this file.
2. Confirm the pending design context and write `.impeccable.md` before changing the editor UI.
3. Run from `app_console`: `npm run typecheck`, `npm run lint`, and `npm test`.
4. Update the completed/in-progress sections, test results, changed paths, and next exact action.
5. Do not claim a physical display result until it is observed and recorded on the named board
   revision.

## Test log

- `npm run typecheck`: passed.
- `npm run lint`: passed.
- Focused Gauge UX tests: 5 files, 26 tests passed.
- Full Console suite after the Phase 3 editor core: 17 files, 249 tests passed.
- `npm run build`: passed.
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
- `tools/gen_schema.py`
- `tools/tests/test_generated_builds.py`
- `tools/tests/test_generator.py`
- `rollout/HANDOVER.md`
- `rollout/MVP-PLAN.md`
- `rollout/MVP-PLAN-implementation-notes.md`

## Next exact action

Obtain the pending design-context answers, write `.impeccable.md`, and continue Phase 3 with the
editor application shell and exact round/portrait canvas previews backed by
`InMemoryDisplayService` and `EditorSession`. Do not add device transport, bundle bytes, or a visual
dependency before the interaction spike and license check.
