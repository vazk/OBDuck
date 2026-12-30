# Gauge v2: display bundle format 2 and the Gauge styles

The work breakdown for D-100: display bundle format 2, the compiled Gauge styles, the Console's
gauge designer, and the 1.75 inch board (deferred). It is built on the branch `feat/gaugev2`. This file
decides nothing. The design is D-100 and `14-wire-format.md` § *Display bundle format 2 —
candidate*. Where the work falls in the rollout is an open row in
[`../MVP-PLAN.md`](../MVP-PLAN.md). Each **Decide** task is a question for the owner, with a
recommendation.

The design source is the design agent's package: the style spec, seven style directories, the
catalogue, and the generator that wrote them. Its last review is in
`research_notes/gauge-rounded-ring-response.md`, which is untracked.

## Order

```mermaid
flowchart TD
    GV0["GV0 import the design package"] --> GV5["GV5 style tables generator"]
    GV1["GV1 format 2 schema and vectors"] --> GV2["GV2 firmware decoder and store"]
    GV1 --> GV4["GV4 Console data model"]
    GV2 --> GV3["GV3 firmware channel logic"]
    GV5 --> GV7["GV7 firmware renderer: rounded_ring"]
    GV3 --> GV7
    GV6["GV6 font spike on the board"] --> GV7
    GV4 --> GV8["GV8 Console preview and designer: rounded_ring"]
    GV5 --> GV8
    GV7 --> GV9["GV9 the other six styles"]
    GV8 --> GV9
    GV9 --> GV11["GV11 freeze format 2 and merge"]
    GV10["GV10 the 1.75 inch board, deferred"]
```

What blocks each package:

| Package | Blocked by |
|---|---|
| GV0 | The review of the design package of 2026-12-27, 19:06 |
| GV1, GV6 | Nothing |
| GV2, GV4 | GV1 |
| GV3 | GV2 |
| GV5 | GV0 |
| GV7 | GV3, GV5, GV6, and a Gauge on USB |
| GV8 | GV4, GV5 |
| GV9 | GV7, GV8 |
| GV10 | Deferred by the owner (2026-12-29). The 1.75 inch board in hand |
| GV11 | GV0 to GV9, and the owner's rollout placement |

## How work lands

- One commit per finished piece on `feat/gaugev2`, never on `main` until GV11.
- Each commit runs the gates its change touches. Run one full `make ci` per batch.
- The same commit ticks this file's boxes and updates `HANDOVER.md` and
  `MVP-PLAN-implementation-notes.md`.
- Each new test is seen failing before the code passes it.
- Gauges run format 1 until GV11. A Gauge built from this branch runs format 2 only, so the
  boards are reflashed from `main` when other work needs them.

---

## GV0: import the design package

- [x] Finish the review of the package: the developer's list of fixes, the catalogue against
  the format 2 rules, the seven styles' colours and image sets, and the generator. Two fixes
  are only partly done. The content shapes are the same in every style, and smaller than what
  is drawn: `glow_arc`'s glow reaches r 242, past the panel's edge. A dial's empty bottom still
  counts against the badge zone. Both went back to the designer
  (`research_notes/gauge-package3-response.md`). Neither affects GV1 to GV7.
- [x] **Decided: the golden images live in Git LFS** (owner, 2026-12-27). There are 666 PNGs,
  22 MB. `.gitattributes` routes `schema/gauge_styles/**/*.png` to LFS. A clone needs
  `git lfs install`, and the LFS hooks are set up only in this checkout (`--local`).
- [x] Copy `schema/gauge_styles/`, `schema/gauge_catalogue/` and `tools/gauge_gen/` in by
  explicit path. The spec becomes `docs/18-gauge-styles.md`, a current analysis kept accurate.
  The designer's replies stay out of the tree.
- [x] Rebuild once from the pinned generator on this machine. `gen.py` and `catalogue.py`
  reproduce every JSON and SVG file byte for byte.
- [x] Rebuilt with Playwright 1.63.0's Chromium (`774a6d2`), in the image batch. 606 PNGs
  differ by about 2,200 px each, 99.6 % within 1 px of text: small Montserrat labels render
  heavier on macOS, and nothing moves. Playwright 1.63.0 installs Chromium 153.0.8010.12, not
  159 as gauge_gen's README said; the README is corrected.
- [x] Add `schema/gauge_styles/` and `schema/gauge_catalogue/` to `CLAUDE.md`'s repo shape and
  to `schema/README.md`.

## GV1: the format 2 schema and vectors

- [x] **Decided: the enum values** (owner accepted the recommendation, 2026-12-27).
  - `GaugeStyle`: 7 values, in `schema/gauge_styles/index.json`'s order.
  - `ValueFont`: 19 values, in the order of those styles' palettes.
  - `DisplayUnit`: 14 values, in `types.json`'s order.
  - `WidgetFlag`: four bits.

  The values are appended and permanent. `tools/check_gauge_enums.py`, run by
  `schema_validate.sh`, fails when the enums and the sources drift. Its six tests break a copy
  of the sources one way at a time.
- [x] Format 2 in `schema/display.proto` and `display.options`, beside format 1. Its messages
  have their own names (`DisplayBundleV2`, `ViewV2`, `WidgetV2`, `StyleV2`, `ColorsV2`,
  `Channel`, `Point`), so format 1's generated code is unchanged until GV11 removes it. Kinds 5
  to 9 join the shared `WidgetKind`. Format 1 maps 1 to 4 explicitly, and `display_store.cpp`'s
  guard now says so.
- [x] **Decided: per-view lists** (owner, 2026-12-27). With channels nested in widgets, nanopb
  reserved 8 channels and a reference run for each of 64 widgets: 108,358 bytes, past its
  64 KB message limit without `PB_FIELD_32BIT`. Now a view owns up to 16 channels and 102
  reference points, and each widget takes the next `channel_count` and
  `reference_point_count` of them. The largest encoding is 31,308 bytes, 6 more since D-101's
  `brightness_percent`, which nanopb counts at its widest.
- [x] State the validator's rule order in `14-wire-format.md`, in format 1's style: eleven
  steps, the first rule broken, named, with view, widget, channel and style indices. Writing
  the vectors found fifteen ambiguities. `docs/14` now states each reading: channels owned by a
  running count before step 7, lamp channels skipping the numeric rules, inclusive scales,
  `printf` widths, and no `HARDWARE_INVALID`, which step 3 always reached first.
- [x] Vector class 17, `display_bundle_v2.json`, from `tools/vectors/gen_display_v2_vectors.py`
  and `display_v2_fixture.py`. It has 134 cases: 19 encode, 3 decode-only, 109 refused (every
  rule, in order, with install and boot verdicts) and 3 dictionary verdicts. The maximal case is
  27,674 bytes. `tools/tests/test_display_v2_vector.py` replays every case through its own
  decoder and validator, written from `docs/14`, and reads the rule list from the doc's text.
  Class 14 retires at GV11.
- [x] The catalogue's six `rounded_ring` screens are class 17 encode cases (`d77a3f3`), 25 in
  all. The owner chose to grow the fixture dictionary rather than add a second one: slots 005 to
  008 add `vehicle_speed`, `throttle_pct`, `intake_air_c` and `control_module_voltage_v`, which
  regenerated `display_bundle_v2.json` and `usb_object_exchanges_v1.json`. The generator turns a
  screen into its model itself, from `docs/14`, and the Console's `document_from_screen` plus its
  compiler produce the same bytes for all six. The generator now reads the screens and
  `style.json`, so a catalogue edit makes its `--check` stale. The screens carry no
  `light_face`, `follow_group` or `default_view_index`: the generator takes the palette's `face`
  from `style.json`, and false and view 0 for the other two.

## GV2: the firmware decoder and store

Done by an agent in its own worktree and cherry-picked (`f6d9100`, `18a0e20`, `5c2e00b`), then
joined to GV4 (`d4d1d7e`).

- [x] Partitions sized for 31,302 bytes, and still enough for D-101's 31,308:
  - `disp_a` and `disp_b` are 0x8000 each, and `disp_stage` is 0xA000;
  - they are still last in the table.

  Object staging needs **2** metadata sectors, not 1: its progress bitmap is one bit per byte
  after a 208-byte record, so one sector covers only 30,720 bytes.
  `OBJECT_STAGING_FORMAT` is 2, so an old record is cleared at boot.
- [x] `gauge_ui/layout.hpp`: the format 2 model, statically allocated. A layout is about 25 KB,
  so `fw_gauge` puts the interpreter in PSRAM.
- [x] `display_bundle/bundle.cpp` judges steps 1 to 11 on nanopb's full-width struct, then
  narrows. Format 1 is refused `FORMAT_UNSUPPORTED`, and its decode path is gone. Class 17
  passes all 134 cases, and the fuzz test runs it. Class 14's firmware runner is retired.
- [x] Install refuses `SOURCE_UNIT_MISMATCH`, and at boot the channel is `UNAVAILABLE`.
- [x] `GetObjectStatus` reports `DisplayObjectStatus.supported`: the styles, fonts and units
  the image draws. `usb.proto`, `usb_messages_v1.json` and `docs/17` were changed to match.
- [x] A Gauge holding a format 1 bundle boots its built-in layout with the notice, proved on the
  host. The USB object exchanges were regenerated with format 2 bundles.

## GV3: the firmware channel logic, on the host

Done by an agent in its own worktree and cherry-picked (`fe87fe1`, `350e13a`). Gates: host ctest
68/68, sanitizers 68/68, and the ESP-IDF build.

- [x] Every channel of every widget gets:
  - resolution by name;
  - the `source_unit` check;
  - conversion by its own gain and offset;
  - its own group's staleness;
  - `dirty_epsilon` in the display unit.
- [x] Per-channel state on `dual` and `columns`. On `gforce` and `xy`, either channel short of
  `VALUE` gives both channels the widget's state, the most severe one.
- [x] Warning with 2 % hysteresis and its start time, so GV7 can blink for 3 s. `columns` uses
  channel 0's thresholds. `lamp` and `gforce` ignore thresholds. Over-range is flagged, and the
  true value is kept.
- [x] Peak hold on `dial`, `number` and `strip`. It survives a swipe and a dictionary change,
  stays during `NO_DATA`, and resets on `reset_peaks()`, a new layout, or power-on.
- [x] History for every widget of every view, updated whichever view is shown:
  - `strip`'s 60 samples, with gaps for stale samples;
  - `gforce`'s trail and 12-direction envelope;
  - `xy`'s 51 bins, each cleared after 10 s.
- [x] `gauge_records_test` and `gauge_channels_test`, 32 cases, including sweeps over all nine
  kinds for invariants 1 and 2.
- [ ] The long-press menu calls `reset_peaks()` (GV7). No menu exists yet: `OPEN_MENU` only
  logs (`fw_gauge/main/gauge_main.cpp`).
- [ ] **Watch the main stack.** A render plan is now about 1.2 KB, about 700 B more, on the
  Gauge's 10 KB main stack, which had about 5 KB of measured headroom. Measure it on the board
  in GV7. `LayoutInterpreter` is about 57 KB and lives in PSRAM.

## GV4: the Console data model

Done by an agent in its own worktree and fast-forwarded (`0e1404c`, `e98d0ee`, `ff55f0b`,
`9490c73`).

- [x] `obduck/display-document/v2`, with channels, unit, `source_unit`, gain, offset and the
  optional fields. `domain/migrate.ts` migrates v1 on draft load and file import:
  - one channel with gain 1 and offset 0;
  - `source_unit` from the expected unit, else from the dictionary's unit;
  - styles become `rounded_ring` with palette `custom`.

  A unit it cannot fill is left for validation to report.
- [x] Validation that mirrors `14-wire-format.md`'s eleven steps and reports every issue. The
  parity test reads `display.options`' format 2 lines, `display.proto`'s enums (as text and as
  generated code), `types.json` and the style index.
- [x] `obduck/display-bundle-ir/v2` and the format 2 encoder. Class 17 runs in TypeScript, 277
  tests. All 19 encode cases match their hex. Every refused case gets the firmware's first rule
  and indices, and 74 of them are also checked through the document validator. The class 14
  runner and the format 1 encoder are deleted.
- [x] `display_studio/catalogue/`: typed `types.json` and `design_rules.json`, presets by unit,
  and gauge types as widgets. All six `rounded_ring` screens become valid documents and encode.
- [x] Install refuses a Gauge whose `GetObjectStatus` does not list format 2.
  `gauge_image_of()` in `install_plan.ts` is the hook for GV2's style and font lists.
  `simulated_gauge.ts` decodes format 2.
- [x] Wire `gauge_image_of()` to `GetObjectStatus`'s `display.supported`. The reader maps it, and the
  three vector tests compare it instead of stripping it.
- [x] The firmware parity test compares decimals, value width, and channels and reference points
  per view and per widget against `layout.hpp`.

## GV5: the style tables generator

Done with GV7's host half, by one agent in its own worktree, and cherry-picked (`065d610`,
`1b9ea65`).

- [x] `tools/gen_gauge_styles.py` reads every `style.json` and writes
  `schema/generated/gauge_styles_generated.hpp` and `gauge_styles.ts`:
  - palettes as RGB565 and RGB888, with blends, light face, value font and `value_scale`;
  - per kind, geometry, draw order (parsed into rules; an unknown phrase fails the run), size
    steps and content shapes;
  - overlays, blink timing, hysteresis and easing;
  - the system screens, parsed from their SVGs;
  - the unit-text table.

  One C++ geometry type fits all seven styles: a missing field is NaN, and a block that only
  some styles have carries `present`.
- [x] `--check` in `schema_validate.sh`. `test_gen_gauge_styles.py` breaks a copy of a
  `style.json` 12 ways.

## GV6: the font spike, on the board

Done on the board on 2026-12-28 (`gv6-font-spike.md` §4 and §5). The decision is not yet
recorded, though the firmware already draws raw 4 bpp (`a4b4933`).

- [x] Measured flash, with `tools/fonts/measure_fonts.py` (lv_font_conv 1.5.3 and fontTools,
  pinned). Every font is compiled with the ESP-IDF xtensa gcc, and the link map agrees. The 19
  value faces at 140, 84 and 44 px:
  - option A: **279 KB** at 4 bpp RLE, or 999 KB raw;
  - option B (7 faces): 97 KB;
  - option C (A at 2 bpp): 184 KB.

  The spec estimated 1.5 MB. A 200 px size for every face adds 244 KB RLE. The labels add
  20 KB. With option A and the labels, `fw_gauge` is 1.69 MB, 54 % of the 3 MB app partition.
- [x] Subset TrueType files: 50 KB for all 19 faces. Tiny TTF's code adds 17.5 KB. Its cache
  needs about 119 KB of PSRAM per face for three sizes.
- [x] A spike app, `tools/fonts/spike/`, built into `build/fw_gauge_font_spike` (974 KB) and not
  flashed. It prints one block every 10 s, read by `tools/fonts/read_spike_log.py`. The block
  times digits at 140 and 200 px, cold and warm, for Tiny TTF and for RLE, raw and 2 bpp bitmaps.
  It also counts LVGL's own allocations over 300 frames, and the system heap.
- [x] The board run (2026-12-28). A 140 px value took 22.6 ms from 4 bpp RLE, over the 20 ms
  frame, and 7.1 ms raw. Tiny TTF took 15 ms once the panel link's tick wait was fixed
  (`2b0abb9`). `a4b4933` regenerated `rounded_ring`'s fonts raw.
- [x] **Decided: TrueType** (D-102, owner, 2026-12-28). Read again, the spike showed a cached
  Tiny TTF value drawing as fast as raw bitmaps (6.4 ms against 7.1 ms at 140 px); its frame was
  slower only because the renderer repainted a box as tall as the font's line. Raw bitmaps stay
  as a build option.
- [x] **Decided: the font licences** (D-102). The five Reserved Font Name faces are kept; the
  subsets carry a neutral family name (`OBDuck Value NN`), and nothing the firmware or the
  Console shows calls a converted face by its reserved name.

## GV7: the firmware renderer, `rounded_ring`

The host half is done (`0a5e283`, `578a22d`, `68c2289`, `dfd93f4`). The board half waits for a
Gauge on USB.

- [x] `lib_firmware/components/gauge_render`, built on the host with LVGL 9.6:
  - a painter ports `gen.py` kind by kind into primitives, in the table's draw order;
  - one LVGL object per widget;
  - each apply diffs the primitive lists, so only what moved is invalidated, in at most 24
    areas: the glyph cells of a value that changed, and an arc, a ring or a long line as thin
    slices of itself;
  - state, the edge band's blink, the overlays (badge last) and the system screens.

  Its 74 KB of state is reserved at construction, in PSRAM. `fw_gauge` draws with it, and the
  image is 1.50 MB, 47.5 % of the app partition.
- [x] Bitmap fonts, raw 4 bpp since `a4b4933` (RLE until then), from
  `tools/fonts/gen_gauge_fonts.py`: `rounded_ring`'s four
  value faces at 140, 84 and 44 px, and Montserrat at 34, 28, 24 and 14 px with the degree
  sign. The sources are committed, with a `--check`. Montserrat's kerning is flattened into a
  kern table, because lv_font_conv dropped it.
- [x] Light-face brightness capped through a hook, at 60 % (the level is unspecified).
- [x] Apply the cap to the panel, as D-101 decided: 60 % of the Gauge's level, not of the
  panel's maximum (`capped_panel_level()`, host-tested). `lvgl_build_view()` sends the capped
  level after each build, only when it changed. The level is the built-in `0xA0` until the
  bundle carries one.
- [x] **D-101's bundle field** (`5c764b6`, `17e877b`). `DisplayBundleV2.brightness_percent`,
  field 10, is in `display.proto` and the generated C and TypeScript. Class 17 accepts 20 and
  100. It refuses 1, 19, 101, 276 (which a validator that narrows to a byte first would read
  as 20) and 0xFFFFFFFF, and three cases pin the brightness rule's place within step 6:
  `docs/14` now orders a step as the styles, then the bundle's own fields, then the views. The
  firmware, Python and Console validators all judge it. `LayoutInterpreter::brightness_percent()`
  feeds `lvgl_set_brightness_level()` at boot, which is every activation, since a commit
  restarts the Gauge. The built-in layout keeps `0xA0`. The size bound grew 6 bytes, to 31,308.
- [x] **D-101 in the Console** (`d2d3035`). The project document holds
  `display_brightness_percent`, unset or 20 to 100, set on the Project & provisioning tab ("Gauge
  brightness": a level, Set, and Use built-in). Every layout installed on one of the project's
  Gauges carries it; a Gauge outside the open project, or an install with no project open, gets
  it unset, so one car's level never reaches another car's Gauge. The Install dialog says which
  level it sends. The field is added inside project format 2: a file without it reads as unset,
  and an older Console keeps it when it saves. Changing the level changes the bundle's hash, so
  the same layout installs again.
- [x] `gauge_render_golden`, a ctest of about 3 s:
  - it renders every `rounded_ring` golden case and the three system screens into an RGB565
    buffer;
  - it compares exact colour masks, after a 2 px dilation, for every listed role and blend;
  - it checks that every pair of a kind's states differs.

  **103 of 107 pass.** The 4 listed failures are a golden defect in a 180° SVG arc, two cases
  where the firmware's g-force envelope is a real record while `gen.py`'s is a constant, and an
  anti-aliased edge that equals a role's colour. CI now fetches `rounded_ring`'s and the system
  screens' PNGs from LFS, about 4 MB, so it compares them too.
- [x] Fewer pixels a frame, because the panel link (about 5 MB/s) is the budget. On the host,
  `gauge_render_budget` prints what each common case invalidates:

  | Case | Before | After |
  |---|---|---|
  | Dial value step | 33,996 px | 11,616 px |
  | Number 3456 to 3457, Nunito | 36,828 px | 9,116 px |
  | Bar step | 4,679 px | 2,320 px |
  | Strip sample | 87,174 px | 24,808 px |
  | G-force dot move | 42,200 px | 9,552 px |
  | Edge band toggle | 58,198 px | 43,796 px |
  | Full-face dial entering warning | 133,259 px | 105,852 px |

  - A value's glyphs are compared where LVGL places them, and only the cells that changed are
    repainted. Nunito's digits share one advance, so its value steps are one cell. Outfit, Inter
    and Manrope are proportional; a digit of another width moves the centred text, which is
    then repainted whole. Fixed-advance cells would move their glyphs up to 18 px and fail 17
    golden cases, so the layout stays as the images draw it.
  - An arc, a ring or a disc is invalidated as 4 px row and column slices of itself, a long
    slanted line as slices across it, and an outline as four strips. Areas are joined while a
    join costs fewer pixels than an area (`AREA_COST_PX`, 384, an estimate). At LVGL's 32-area
    buffer the edge band is 24 areas; at 64 it would be 35,456 px.
  - The renderer draws at most 30 frames a second (`DEFAULT_REFRESH_HZ`), by the plans' clock,
    and coalesces the plans in between. It also waits for LVGL to refresh the last apply's
    areas. Eight widgets changing every 20 ms for 2 s sent 1.46 Mpx a second at `a4b4933`,
    0.53 Mpx uncapped now, and 0.36 Mpx at 30 Hz: 144 ms of link a second.
- [ ] On the board:
  - frame time with eight widgets (a dial value change invalidates about 11.6k px, the edge
    band about 43.8k px);
  - what one invalidated area costs, against `AREA_COST_PX`'s 384 px, and whether a larger
    `LV_INV_BUF_SIZE` pays;
  - the main stack and the LVGL pool peak (15.5 KB on the host);
  - raw 4 bpp digits at 140 px in a full layout (7.1 ms alone on the spike);
  - PSRAM reads in the draw callbacks;
  - gestures on the new root, and the edge band at the panel's edge.
- [x] The 120 ms indicator easing, from the style's `indicator_easing_ms`, on the host. Each
  channel has an eased `indicator` beside the `value` its text shows. Dial, dual, bar, columns
  and number's level bar ease; lamp, strip, `gforce` and `xy` do not. Text, colours, warnings
  and states change at once, and a channel that stops showing a value blanks on the next frame.
  A widget still easing is drawn again by the next frame the cap allows, dirty or not. The curve
  is an ease-out quadratic, the firmware's choice. A new value starts from where the last easing
  has the indicator at that moment, so a value that changes every tick keeps it moving. From
  rest, the frame that draws a new value changes its text, and the indicator moves from the
  next frame, 33 ms later at the cap. Eight widgets changing every 20 ms send 0.3 % more pixels
  with it (`gauge_render_budget`). `set_indicator_easing(false)` turns it off, for the tests that
  measure one step. On the board: whether it reads as smooth at 30 Hz.
- [x] Settings mode (D-104; `584dbc8`, `ce51b32`, `8374fc5`). `gauge_ui`'s `SettingsMode` holds
  the rules: pages with wrap, the 10 s timeout found by any late input, taps acting only inside,
  and one input per press (LVGL 9.6 sends a click after a swipe and can send a swipe after a long
  press). `gauge_render` draws the pages in the layout's palette, on the system-screen object,
  with a 240 px button (about 19 mm) inside a 215 px safe circle; a page change repaints only
  what differs. Device info shows the Gauge's code, firmware, dictionary and brightness level.
  The plan is still applied under the page every tick, so a channel that went stale shows NO
  DATA the moment settings mode closes. On the board: LVGL's untuned thresholds (400 ms long
  press, 50 px swipe), vertical swipes on the FT3168, taps through its I2C read errors, and the
  touch routing, which has no host test.

## GV8: the Console preview and gauge designer, `rounded_ring`

The designer is done, by an agent in its own worktree, and cherry-picked (`d4c6d34`, `582ae7b`,
`6c0ebd8`, `161ec56`). Gates: Console build, `tsc`, `eslint`, and vitest with 2,149 tests. The
screenshots are in `build/gv8-screens/`, which is not committed.

- [x] The preview draws from GV5's generated tables, never from the PNGs (`c767c71`,
  `3c48800`, `c6b6f4d`, `75ec734`). `display_studio/preview/painter.ts` ports the firmware's
  painter, and also draws what the firmware does not yet: segments, the tick fan, the needle
  with its scale, glow layers and square caps. It draws all seven styles in every state, as SVG,
  one per widget. The state strip and the toolbox thumbnails use the same drawers. The Console
  ships the 19 value faces and Montserrat, with their licences.

  Compared with the golden images by the firmware harness's rule, in `scripts/
  check_preview_golden.cjs`, which runs locally only because it needs Electron and LFS:
  - `rounded_ring` passes 101 of 104;
  - the other styles pass 63 to 91 cases each;
  - the failures are the g-force envelope record, anti-aliasing that equals a role's colour,
    strip resampling, and about 20 `fine_line` cases where the tables and the golden images
    disagree on size steps.
- [x] The owner's four reports:
  - the off-centre preview is fixed;
  - New layout, and Load example (the six catalogue screens), are in the top bar;
  - Install is a tab, with an "Install on Gauge" button in the top bar;
  - the toolbox draws each type.
- [x] The designer's three steps: style, type and palette; then the measurement; then the unit.
  Predefined and custom modes. A predefined gauge is tied together by a widget's `type_group`.
  Customise removes it and keeps `type_ref`.
- [x] The preview-state control (value slider, `no_data`, `unavailable`, `blocked`, badge and
  notice) and the before-install state strip. Install waits until the strip has been shown for
  each view. The counters show against the limits.
- [x] The block and warn rules, from each style's content shapes, size steps and palettes.
  `EditorSession` refuses an edit that adds a block.
- [x] The `xy` reference run from a recorded session, through a new `recording_series` IPC.
  `reference_source` is stored, so a unit or scale change rebuilds it.
- [x] The owner's first-use fixes (`36bea3f`, `2ab623e`, `0a43bfc`): a type replaces the
  selected gauge, or goes into free space; the left style and palette restyle the selection or
  the view; copyable issues naming their gauge; read-only fixed fields; undo and redo icons.
- [x] The editing model, after the owner's second use (`8c6ae26`, `1e91cf1`, `c254333`,
  `2b17782`). Loading an example, then picking a type, filled the screen with pieces of
  gauges: samples loaded every widget as customised, so a type replaced one piece. Now:
  - **one gauge type per screen:** a click replaces the view's gauges, "+ Add" or Shift+click
    adds one alongside, and with one gauge selected on a screen of several, a click replaces
    that gauge;
  - **"Sample screens"** load as predefined gauges, each with its `type_group`;
  - **every sample loads with no warning,** in all seven styles. Predefined widgets never raise
    SIZE_STEP, dials publish a `keep_clear` for their open bottom, and the lamp defaults to
    100 × 48;
  - **issues are plain selectable text,** with a select button per row.
- [x] A validator error outside `BLOCKED_VALIDATION_CODES` gets the view and widget its path
  names (`3064173`): `design_check.ts`'s `other_validation_errors()`, so its "To fix" row in the
  Issues panel selects its gauge.
- [x] The 1.43 and 1.75 inch physical-size toggle in the preview: "Target size" in Properties
  with nothing selected, built by the Console restructure (`545e66e`).
- [x] `designer/test_support.ts` is no longer compiled into `dist` (`7209034`): `tsconfig.json`
  excludes it, and the typecheck still covers it.
- [x] `gen_gauge_styles.py` writes the Console's copy of the tables
  (`display_studio/preview/gauge_styles_generated.ts`) itself, as `gen_schema.py` writes the
  Console's signals, and `--check` fails when it is stale (`1a109f2`).
- [x] **Design questions, settled by the owner instead (D-106):**
  - `fine_line`'s size steps now agree with what `gen.py` draws, so a full-face dial keeps its
    unit and peak line (`9d512da`).
  - `needle_dial`'s numerals stay in `blocked`: they belong to the printed face, and docs/18's
    `blocked` row now says so. The held commit `e353d76` (branch
    `gaugev2-held-for-design-review`), which dropped them, is superseded.
- [x] **Lamp size, settled by the owner (2026-12-29).** The lamp's minimum stays 48 × 48, which
  fine_line raises to 60 by its 1.25 factor, so 60 px is the height every style allows. The
  toolbox's default, `status_lamp` in `design_rules.json`, is now 100 × 60, matching screen 02
  and the Console's custom lamp. A 60 px minimum was tried and refused by the catalogue's own
  check: fine_line would need 75 px, past screen 02's lamp.

## GV9: the other six styles

**Exit criterion: the image draws everything it reports.** `SUPPORTED_GAUGE_STYLES` and
`SUPPORTED_VALUE_FONTS` in `display_bundle/bundle.hpp` still list all 7 styles and 19 fonts,
because step 6 and `GetObjectStatus` read them. Today the renderer draws `rounded_ring` only and
compiles its four fonts: another style draws as fill arcs, and another font falls back to
`nunito_800`. Either GV9 fills the gap, or the lists become the image's real set, passed into
the validator, with the vectors passing their fixture's full set.

- [x] Firmware indicator modes (`15cba41` to `1005dc1`, two agents): the needle with its tick
  scale and numerals, segments and the tick fan as one dashed arc or line each (a fan is up to
  270 ticks, past the 112-primitive list), the glow layers in the palette's blends, square caps
  by the style's rule, fine_line's bar pointer, and the strip's stepped and bar plots. A needle
  is a four-point shape drawn as three triangles and repainted as slices across its old and new
  place: 7.2k px against 26.9k px for its box. A value step costs 12,464 px on needle_dial,
  21,940 px on led_segments and 12,092 px on tick_scale. Two stale-pixel bugs were found and
  fixed: a square arc end's anti-aliasing, and LVGL drawing an arc to whole degrees.
- [ ] Each style passes the host render harness against its golden images. The harness is now
  style-aware (`410af4e`), and every style is a ctest with its own expected-failures file. Pass
  counts after the image batch (`774a6d2` to `16deb70`): rounded_ring 104/107 in both font
  builds, needle_dial 96/104, glow_arc 84/86, flat_block 77/95, led_segments 85/102,
  tick_scale 84/86, fine_line 58/86 (its size-step cases wait for the design agent). The batch
  drew strips at 60 samples, wrote dashes, arc ends and radii unrounded (so `svg_px()` is gone
  and the "180° arc" failures with it), pulled glow_arc's ring in by 4 % of its size so its
  glow ends at r 223, and kerned the Montserrat labels as Chromium does. Held for the design
  agent, on branch `gaugev2-held-for-design-review`: fine_line drawn by its tables' size steps,
  which drops its full-face dial's unit and peak readout, and needle_dial's numerals dropped in
  `blocked`. The firmware does no text shaping, so
  a face's ligatures and contextual forms are not drawn: Barlow Condensed's `--` and Inter's
  raised minus fail five cases. The rest are listed with their causes: gen.py's 180° arc and
  fixed g-force envelope, its dash lengths rounded to 0.1 px (`svg_px()` copies that drift in
  the firmware and the Console), 60 strip samples against gen.py's 61, fine_line's size steps,
  glow_arc's glow past the panel's edge, and golden edges that equal a palette colour. A dashed
  style's repaint may differ from a whole redraw by one anti-aliasing step at a dash corner (at
  most 8 px); every other style is held to exact equality.
- [ ] The Console preview draws all seven.
- [x] The value fonts for every palette (`282b76b` to `df15a77`): 19 TrueType subsets, 43,436 B,
  plus 16,864 B of Tiny TTF; `fw_gauge` fell to 1,531,952 B. A font per face and step is made on
  first use into a fixed table and warmed, all 14 glyphs and 196 kerning pairs, so nothing
  allocates after a face's first frame. Text is placed and repainted by its glyphs' ink: a
  140 px step is 9,116 px in both font builds. Tiny TTF's glyph box sits one row higher than
  stb_truetype's, so TrueType glyphs are drawn one row lower. The bitmap build reports only
  its four faces in `SUPPORTED_VALUE_FONTS`, and a test holds every build to drawing exactly
  what it reports. `fw_gauge` adds 3 MB of PSRAM to LVGL in 64 KB pools, but LVGL's allocator
  may still place a font cache in the 40 KB internal pool: the PSRAM guarantees room, not
  placement. Found on the way: the generator took a kerning pair's first record across all
  lookups, even a zero; the subsets read kerning as Chromium applies it, and Montserrat's
  labels still lose 534 pairs to it, a separate change that will move the golden figures.

### GV9b: D-106, the owner's review of the designer's renders

The owner reviewed every difference between the firmware and the designer's 1,540 reference
renders on 2026-12-29 (the review page is an artifact; its findings are in D-106). Each change is
made in `tools/gauge_gen/gen.py` and in both renderers, the firmware's and the Console preview's.

- [x] Arc ends at their exact angle in the firmware, not cut to a whole degree (`6074e1e`).
- [x] Ligatures and Inter's raised minus built into the value-font subsets (`tools/fonts`,
  `47e476f`).
- [x] The size rule: ticks and segments at least 4 px, gaps at least 3 px, counts derived from the
  length available, in `tick_scale`, `led_segments` and `needle_dial` (`1e83a6d`).
- [x] `needle_dial`'s numerals in the palette's value face, about 40 px at full size (`fb2bf48`).
- [x] `needle_dial`'s label above the pivot (`5fa623a`).
- [x] `gforce`'s plot larger (radius +7.6 %, the most that fits), its reading lower (`8e4a054`).
- [x] `fine_line`'s size steps agree with what is drawn: a full-face dial and dual keep label,
  unit and peak (`9d512da`).
- [x] Golden images, tables and catalogue regenerated with each change; `18-gauge-styles.md`
  rewritten to match.

## GV10: the 1.75 inch board

**Deferred** (owner, 2026-12-29). It is no longer a blocker of GV11. The 1.75 inch board stays a
target (D-100). Its panel is 466 × 466 like the 1.43 inch one, so layouts carry over unchanged,
but its controller, touch chip and pins are not yet known, so this firmware cannot drive it. The
work is done when a board is in hand.

- [ ] Identify the module: its panel controller, touch chip, pins and hardware string.
- [ ] A board profile for it, as D-036 requires, and display profile value 5, named for its
  controller.
- [ ] Its board notes and pin table in `10-display-ui.md`.
- [ ] One layout installs and runs on both boards.

## GV11: freeze format 2 and merge

- [x] **Decided: freeze format 2** (D-105, owner, 2026-12-29). `14-wire-format.md`'s format 2
  section is frozen and states every rule itself; format 1's section, messages, vector class 14
  (its number not reused), `display_layout_ir_v1.json` and their generators are removed
  (`537f343` to `9ac0b5e`). The V2 names stay. The Console plans installs for format 2 only;
  it still migrates saved format 1 documents, so every layout can be reinstalled from them.
- [x] `10-display-ui.md`, `17-mvp-usb-protocol.md` and `18-gauge-styles.md` rewritten to the
  built state, D-101 to D-104 included (`b713519`).
- [x] Merged to `main` by fast-forward once the owner placed the work in MVP (D-110). Still to
  do at the bench: reflash every Gauge from `main` and reinstall each layout from its saved
  document.
