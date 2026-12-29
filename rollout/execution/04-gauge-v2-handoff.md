# Gauge v2: handoff

What a new session needs to finish the Gauge v2 work: where the branch stands, how to build and
run it, and the remaining steps in order. Written 2026-12-28. The work breakdown, with a
checkbox per task, is [`04-gauge-v2.md`](04-gauge-v2.md). The design is D-100,
[`../../docs/14-wire-format.md`](../../docs/14-wire-format.md) § *Display bundle format 2 —
candidate*, and [`../../docs/18-gauge-styles.md`](../../docs/18-gauge-styles.md). What each
step found is in [`../MVP-PLAN-implementation-notes.md`](../MVP-PLAN-implementation-notes.md),
in the entries dated 2026-12-27 and 2026-12-28. This file decides nothing.

## Where it stands

Everything is on the branch **`feat/gaugev2`**, at `bb94064` or later (this file was written there). Nothing is pushed, and
`main` is untouched. Gauges built from this branch run format 2 only.

| Package | State |
|---|---|
| GV0: import the design package | Done. The golden PNGs are in Git LFS |
| GV1: format 2 schema and vector class 17 | Done |
| GV2: firmware decoder and store | Done |
| GV3: firmware channel logic | Done |
| GV4: Console data model | Done |
| GV5: style tables generator | Done |
| GV6: font spike | Done on the board. The firmware already draws raw 4 bpp (`0a81269`), but **the decision is not recorded** (step 2) |
| GV7: firmware renderer, `rounded_ring` | Host half done. Link fix and pixel budget done. **The board half is open** (step 1). Easing and D-101's brightness done, except the Console's project field; the menu remains (step 3) |
| GV8: Console designer and styled preview | Done, through two rounds of the owner's fixes. **A UI restructure is in flight** (below) |
| GV9: the other six styles | Indicator modes done and every style a ctest. **Fonts open** (step 2's font decision), then the design agent's questions (step 4) |
| GV10: the 1.75 inch board | Not started. Needs the board |
| GV11: freeze format 2 and merge | Not started |

**In flight on 2026-12-28:** two agents restructure the Console, to the design the owner approved
in [`console-ux-redesign.md`](console-ux-redesign.md). One builds the Install dialog:
- automatic Gauge detection;
- installing without a project when the dictionaries match;
- the six states to be sent;
- "Restore the previous layout".

The other builds:
- an app bar with tabs only;
- a status bar with OBDuck device badges;
- collapsible device rows;
- a Display Studio toolbar with a Layout menu;
- the screens side by side, in swipe order;
- Look, then Gauge types or Custom, mutually exclusive per screen;
- the States strip as the state control;
- an Issues panel;
- Properties without the look.

`HANDOVER.md` § *In flight* says how each merges.

**Gates at `bb94064`:**
- host ctest: 71 of 71;
- the golden harness: 103 of 107, with 4 listed failures;
- `tools/run_tests.py`: about 442;
- `schema_validate.sh`: clean;
- the Console: build, `tsc` and `eslint` clean, vitest 2,259;
- the Console's golden script: `rounded_ring` 101 of 104;
- the `fw_gauge` image: about 1.6 MB, 53 % of the app partition.

**The Gauge on the bench** (`gauge-1`, 1.43 inch, CO5300, MAC `288485b08ae4`):
- it runs this branch's product build and is provisioned;
- it still holds a format 1 layout from step 7b, which it now refuses, so it shows its built-in
  layout with the notice.

## How to build, run and flash

Run each command from the repository root, on one line.

| What | Command |
|---|---|
| Host tests | `cmake -S lib_firmware -B build/host -DCMAKE_BUILD_TYPE=Debug && cmake --build build/host --parallel && ctest --test-dir build/host` |
| Golden harness only | `ctest --test-dir build/host -R golden -V` |
| Schema checks | `python3 tools/run_tests.py` and `bash tools/ci/schema_validate.sh` |
| Console | `cd app_console && npm ci && npm run build && npx tsc -p tsconfig.typecheck.json --noEmit && npx eslint . && npx vitest run` |
| Console app | `cd app_console && npm start` |
| Console golden check (local only) | `cd app_console && node scripts/check_preview_golden.cjs`. Read its header first |
| Product firmware | `. ~/esp/esp-idf-v5.5.5/export.sh && idf.py -C fw_gauge -B build/fw_gauge build && python3 tools/flash_board.py build/fw_gauge` |
| Diagnostics firmware (log on USB, no product protocol) | `. ~/esp/esp-idf-v5.5.5/export.sh && rm -f build/fw_gauge_log/sdkconfig && idf.py -C fw_gauge -B build/fw_gauge_log -DSDKCONFIG=$PWD/build/fw_gauge_log/sdkconfig "-DSDKCONFIG_DEFAULTS=$PWD/fw_gauge/sdkconfig.defaults;$PWD/fw_gauge/sdkconfig.diagnostics" -DIDF_TARGET=esp32s3 build && python3 tools/flash_board.py build/fw_gauge_log` |
| Read the diagnostics log | `python -m serial.tools.miniterm /dev/cu.usbmodemXXXX 115200`. Status lines, frame times included, come every 5 s |
| Gauge status over USB | `cd app_console && node dist/provisioning/provision_cli.js status --port /dev/cu.usbmodemXXXX` |
| Font spike (test equipment) | See [`gv6-font-spike.md`](gv6-font-spike.md) § *Commands* |

**Things that bite:**
- **Git LFS.** A fresh clone needs `git lfs install` and `git lfs pull`, or the golden PNGs are
  pointer files and the harnesses skip, loudly. CI fetches only `rounded_ring`'s renders and the
  system screens.
- **`npm ci` after a merge.** The Console's font packages change with GV8 work. A build that
  fails with ENOENT on a `.woff2` file needs `npm ci`.
- **ESP-IDF's Python has no fontTools.** Font generation (`tools/fonts/*.py`) needs the
  system Python (`/Users/vazkus/.pyenv/versions/3.12.8/bin/python3`), with ESP-IDF's compiler
  still on the path.
- **The product build has no USB log,** because USB carries the product protocol (D-070). Use
  the diagnostics build for logs. The diagnostics build cannot be provisioned or take a layout,
  so install the layout first, with the product build.
- **`flash_board.py` ends with a `termios` error.** That is the watchdog reset, and the line
  after it says so. "every image verified" means the flash succeeded.
- **Agents in worktrees can start behind `feat/gaugev2`.** Every agent prompt so far told the
  agent to fast-forward first. Merge an agent's work by cherry-picking its commits, then rerun
  the gates in this checkout, as `../HANDOVER.md` § *In flight* says.
- **Staging.** Stage by explicit paths only. Several sessions share this checkout.
- **Commit messages.** Every commit uses vazkus@yahoo.com. The owner's global instructions say
  no Claude attribution line.

## The remaining steps, in order

### 1. The board half of GV7 (needs the owner)

1. **Owner:** in the Console, load *Sample screens → Two up* (or pick one Rounded ring type),
   then *Install on Gauge* to gauge-1. Use only Rounded ring until GV9. These are the names
   before the Console restructure; once it merges, Sample screens is in the Layout menu and
   installing is the Install dialog (`console-ux-redesign.md`). Check that the dialog still
   refuses a Gauge whose `GetObjectStatus` does not list format 2.
2. Flash the diagnostics build, which keeps the installed layout, and read the status lines for
   at least a minute. Record:
   - frame time, average and worst, against the 20 ms budget, with the most widgets you can
     install;
   - the main stack headroom. A render plan grew by about 700 B, against about 5 KB of headroom
     measured before GV3;
   - the LVGL pool peak (15.5 KB on the host, against a 40 KB pool);
   - internal RAM after the radio;
   - what one invalidated area costs, against `AREA_COST_PX`'s estimate of 384 px. Step 3's
     `LV_INV_BUF_SIZE` choice depends on it;
   - the cost of the draw callbacks' PSRAM reads (the renderer's state is in PSRAM).
3. With a Hub broadcasting, watch values change, warnings, `NO_DATA` when the Hub stops, and
   swiping.
4. Look at the panel with the owner:
   - Is the warning edge band, 2 to 9 px from the edge, visible on the glass?
   - Do the gauges match the golden images?
   - Is the light-face brightness cap (60 % of the level) right? Is the built-in 63 % right?
5. Reflash the product build. Record it in the notes, and tick GV7's board boxes.
6. **Watch for:**
   - the yield fix in `on_color_trans_done` (`e2979a9`), the most likely place for a surprise
     on the product build;
   - the 30 Hz refresh cap, which lives in `GaugeRenderer::apply()`, timed by `plan.now_ms`.

### 2. Decisions for the owner

Each becomes a `D-nnn` (the next is **D-102**; D-101 settled brightness), with the current-state rewrites it implies.

| Question | Recommendation | Where it is argued |
|---|---|---|
| Value fonts | Bitmaps, option A, **4 bpp raw**: 19 faces at 140, 84 and 44 px, about 2.44 MB of firmware, 78 % of the app. RLE missed the frame budget (22.6 ms per 140 px value). Tiny TTF is viable since the link fix (15 ms), and is the route to a 200 px gear digit if one is wanted | `gv6-font-spike.md` §4 and §5 |
| Five fonts whose OFL reserves their name (Russo One, Orbitron, Audiowide, Saira Condensed, Share Tech Mono) | Keep them, and never present a converted face under its reserved name in the firmware or the Console. Otherwise, replace them | `04-gauge-v2.md` GV6 |
| Where format 2 sits in the rollout | Owner's call. It is an open row in `MVP-PLAN.md` | `MVP-PLAN.md` § *Open decisions* |

### 3. GV7's remaining code

None of this needs the board or touches the Console.

- **Brightness (D-101).** Built in the firmware and the wire: the light-face cap, and
  `brightness_percent` from the bundle to the panel. Still to do: the Console's project field,
  its control and the install compile option (`04-gauge-v2.md` GV7), after the Console
  restructure.
- **The 120 ms indicator easing: done on the host** (`04-gauge-v2.md` GV7). Step 1's board run
  should watch whether it reads as smooth at 30 Hz.
- **The long-press menu, with "Reset peaks".** No menu exists yet: `OPEN_MENU` only logs, in
  `gauge_main.cpp`'s `handle_display_action()`. `10-display-ui.md` lists brightness, view
  selection, reset peaks and device info, with no nested menus and targets of about 15 mm,
  which is about 190 px on the 1.43 inch panel, so four items at most. Questions for the owner
  before building it: which items GV7 needs (Reset peaks alone is enough for GV7); how the menu
  closes, and after how long, since it covers the gauges and their warnings; and whether Reset
  peaks asks to confirm.
- Consider `LV_INV_BUF_SIZE` 64, which takes the edge band from about 44k to about 36k pixels,
  and a shorter `CONFIG_LV_DEF_REFR_PERIOD`. Decide from step 1's measurements.

### 4. GV9: the other six styles

**Where it stands (2026-12-28):** the firmware draws every indicator mode, the harness judges
each style in its own tables, and all seven styles run as ctests with their expected failures
listed (`04-gauge-v2.md` GV9). What is left: the value fonts for every palette, which wait for
step 2's font decision, and the questions below. The list that follows is the original plan,
kept for its references.

**The image batch** (owner, 2026-12-28): the golden images are regenerated once, with the
design agent's agreement, for every fix that belongs in `tools/gauge_gen/gen.py`:
- strip plots at 60 samples, as `style.json`'s `samples: 60` and docs/18 say; gen.py draws 61
  points, so step and bar plots drift up to 6 px. The firmware follows the spec and stays at 60;
- dash lengths unrounded: gen.py rounds them to 0.1 px, so the track, band and indicator
  patterns drift apart along a sweep, up to 5 px on dual's outer ring. Then `svg_px()`, which
  copies that drift in the firmware and the Console, is removed from both;
- `glow_arc`'s glow and markers inside the safe circle, and `fine_line`'s size steps (below);
- GV0's leftover: the rebuild with Playwright 1.63.0's Chromium.

Still open with the design agent: `needle_dial`'s numerals in `blocked`.

CI fetches every style's images on Linux (21 MB) and `rounded_ring`'s on macOS (3.3 MB), cached
under their LFS object IDs, so a run downloads them only when an image changes. No hosted run
has proved it yet.


- **Exit criterion: the Gauge draws everything it reports.** `SUPPORTED_GAUGE_STYLES` and
  `SUPPORTED_VALUE_FONTS` in `display_bundle/bundle.hpp` list all 7 styles and 19 fonts. Today
  the renderer draws only `rounded_ring` and compiles its four faces; other styles draw as fill
  arcs, and other fonts fall back to `nunito_800`. The other way to meet it is to make the lists
  the image's real set, passed into the validator, with the vectors keeping their fixture's
  full set (`04-gauge-v2.md` GV9).
- **Firmware indicator modes:**
  - the needle, with its printed scale and numerals (the dial sweeps 240°);
  - segments (54) and the tick fan (135), with ends rounded to whole segments;
  - glow layers, drawn first, under the track;
  - square caps;
  - fine lines;
  - the strip's step and bar plots.

  The Console's `display_studio/preview/painter.ts` already draws all of these, and is the
  nearest reference besides `tools/gauge_gen/gen.py`.
- **Fonts:** add every palette's face to `tools/fonts/gen_gauge_fonts.py`'s `DRAWN_STYLES`, raw
  4 bpp, per the decision in step 2.
- **Golden harness per style:** extend `gauge_render_golden` to every style. The Console's
  script already gives a per-style baseline: needle_dial 91/104, glow_arc 81/86, flat_block
  78/95, led_segments 91/102, tick_scale 84/86, fine_line 63/86.
- **Open with the design agent** (`research_notes/gauge-package3-response.md`, untracked, so
  on this laptop only):
  - `glow_arc`'s glow reaches radius 242, past the panel's edge at 233, and the zero and target
    markers reach 227. Pull them inside the safe circle in `tools/gauge_gen/gen.py`, which
    changes those styles' PNGs. That needs Playwright, Chromium and `tools/gauge_gen`'s
    pinned packages.
  - `fine_line`'s size steps disagree between the tables (×1.25) and `gen.py`'s hard-coded
    `S >= 380`.
  - `needle_dial` keeps its numerals in `blocked`, where the spec says "no text".
- **Known golden defects,** listed in `golden_expected_failures.txt`:
  - a 180° SVG arc;
  - the g-force envelope, which `gen.py` draws as a constant while the firmware keeps it as a
    record;
  - an anti-aliased edge equal to a role's colour.

### 5. GV8's small leftovers

Wait for the Console restructure to merge (`HANDOVER.md` § *In flight*). Each of these touches
the files it rebuilds.

- A physical-size toggle in the preview, 1.43 against 1.75 inch.
- `designer/test_support.ts` is compiled into `dist`. Rename it to `*.test_support.ts` or
  exclude it.
- `gen_gauge_styles.py` should write the Console's copy of the tables
  (`display_studio/preview/gauge_styles_generated.ts`). Today a test holds it equal to
  `schema/generated/gauge_styles.ts`.
- A validator error outside `design_check.ts`'s `BLOCKED_VALIDATION_CODES` carries no widget ID.
  Those codes already become design issues with their widget and a select button;
  `render_issues()` lists the rest as bare messages.

### 6. GV10: the 1.75 inch board (needs the board)

Identify the module: its panel controller, touch chip, pins and hardware string. Add a board
profile (D-036) and display profile value 5, named for its controller, and its board notes in
`docs/10-display-ui.md`. Install one layout on both boards. The geometry matches, so layouts
carry over unchanged.

### 7. GV11: freeze format 2 and merge

1. Freeze format 2 in a `D-nnn`. `docs/14`'s candidate section becomes frozen, and format 1's
   section is removed.
2. Retire format 1 everywhere:
   - format 1's messages in `display.proto` (those without the `V2` suffix), and decide whether
     to rename the V2 messages;
   - vector class 14 and `display_bundle_v1.json`;
   - `display_layout_ir_v1.json`, which `gauge_layout_validation_test.cpp` and
     `gen_display_vectors.py` still read.
3. GV1's leftover: done (`45ee14b`). The catalogue's six `rounded_ring` screens are class 17
   encode cases.
4. GV0's leftover: rebuild the PNGs once with Playwright 1.63.0's Chromium, and record how far
   they differ.
5. Rewrite `docs/10-display-ui.md` and `docs/17-mvp-usb-protocol.md` to the built state.
6. Once the owner has placed the work in the rollout, merge to `main`, push (LFS objects
   included), reflash every Gauge, and reinstall each layout from its saved document.

## Facts worth not rediscovering

- **LVGL's TLSF refuses a pool larger than its largest block,** which is
  `1 << ceil(log2(LV_MEM_SIZE))`: 64 KB with the 40 KB pool. LVGL 9.6's
  `LV_MEM_POOL_EXPAND_SIZE_KILOBYTES` no longer reaches it. Add PSRAM as 64 KB pools.
- **esp_lcd's SPI IO ignores the transfer-done callback's return value.** Without
  `portYIELD_FROM_ISR()` in the callback, a flush wait costs one tick (10 ms). With it, the link
  carries 18.6 MB/s at 40 MHz QSPI.
- **LVGL allocates per label draw from its own pool,** bitmap fonts included. That is not the
  system heap that D-092 watches.
- **Fixed-advance digits would move text** in the Outfit, Inter and Manrope palettes by up to
  18 px. Only Nunito is tabular, so only it gets single-cell digit repaints.
- **Blends round half to even,** as Python does. JavaScript's rounding gave `#3F0414` where the
  tables have `#3E0414`.
- **The designer is one gauge type per screen.** A type click replaces the view's gauges, and
  "+ Add" adds one. Samples carry `type_group`. If samples start behaving as customised widgets
  again, check `document_from_screen`.
