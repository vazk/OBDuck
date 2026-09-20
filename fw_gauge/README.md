# `fw_gauge` — Gauge firmware (device C)

Thin ESP-IDF application for the **Gauge**: a 466×466 AMOLED display that subscribes to `rt`
over ESP-NOW directly. 2–8 around the dash, power and ground only. See D-042 and D-043 for the
naming, and [`../docs/10-display-ui.md`](../docs/10-display-ui.md) for the board notes,
graphics budget, and interaction model.

**MVP target.** Built at step 3 (bring-up with simulated values), step 5 (rendering live
`rt`) and step 7 (pairwise status reconciliation) of
[`../rollout/MVP-PLAN.md`](../rollout/MVP-PLAN.md).

Layouts are data pushed from the Console, never code compiled in here. A Gauge must be able to
render a signal that did not exist when its firmware was built.

The Gauge may use its pairwise Hub relationship for status, peer proof, and reconciliation.
It does not send Hub runtime/logging commands: no streaming, plan, logger, CAN-mode, or poller
mutation is part of this target.

---

## Layout

```
CMakeLists.txt          ESP-IDF project; points EXTRA_COMPONENT_DIRS at ../lib_firmware/components
sdkconfig.defaults      applied on first configure; sdkconfig itself is generated and ignored
main/gauge_main.cpp     app_main: wires the pipeline, and nothing else
main/display/           the device-only rendering layer. NOT BUILT BY DEFAULT - see below
```

`set(COMPONENTS main crypto)` in `CMakeLists.txt` limits the build to `main` and its
dependency closure. `main` requires `gauge_ui`, so `gauge_ui`, `wire` and `crypto` are all
compiled and linked into the image — this is the first product application for which that is
true of `wire`.

## Where the host/device split falls

Everything that decides **what** to draw is in
[`../lib_firmware/components/gauge_ui`](../lib_firmware/components/gauge_ui) with 79 host test
cases behind it: the runtime dictionary, the layout interpreter, per-acquisition-group
freshness, the burn-in policy and the simulated signal source. This directory holds only the
parts that need a board.

`main/gauge_main.cpp` is the wiring. It **embeds the canonical dictionary text as bytes and
parses it at boot** — it does not `#include` the generated C structs. That is invariant 8: a
Gauge that resolved layouts through compile-time structs could only ever render the signals
that existed when it was built. In step 5 the same bytes arrive over `ctl` and the only line
that changes is where the pointer comes from.

The demo view names one signal the embedded dictionary does not carry (`oil_pressure_kpa`).
On a board that widget shows unavailable while the rest of the screen keeps working, which is
`docs/09-versioning.md`'s "degrade per widget, not per screen". The positive half of the same
proof lives in `gauge_layout_test`, because it has to be testable without a board.

## Build

```
make firmware-build
```

from the repository root, with ESP-IDF sourced. Builds this application and `fw_hub` with the
version pinned in [`../versions.json`](../versions.json), and reports `SKIPPED` — building
nothing — when `idf.py` is not on PATH.

## The display stack is not built by default

`main/display/` holds the SH8601 panel bring-up, the FT3168 touch and the LVGL 9 gauge
rendering. **It is written but never compiled**, because it needs three ESP Component Registry
components and every dependency version in this repository is pinned in `versions.json`.
Writing those versions into a manifest here would create a second source of truth for them, so
the manifest is not written.

**`esp-bsp` was checked first**, as `docs/07-libraries.md` requires. It does not cover this
board: `espressif/esp-bsp` carries 26 BSPs and none is a Waveshare AMOLED, and the
`waveshareteam/Waveshare-ESP32-components` BSP set has 1.32″, 1.75″, 1.8″, 2.06″ and 2.16″
AMOLED boards but **no 1.43″**. There is likewise no FT3168 touch driver in the registry; the
FocalTech-family `esp_lcd_touch_ft5x06` is used on the assumption that the FT3168 shares the
FT5x06/FT6x36 touch-register layout, **which has not been verified on hardware**.

### Turning it on

1. Record these pins in `versions.json` (latest releases read from the registry on
   2026-09-20; none is installed or compiled here):

   | Component | Version |
   |---|---|
   | `lvgl/lvgl` | `9.6.0` |
   | `espressif/esp_lcd_sh8601` | `2.0.1` |
   | `espressif/esp_lcd_touch_ft5x06` | `1.1.1` |

   `docs/07-libraries.md` names `waveshare/esp_lcd_sh8601` (latest `2.0.0`) instead. Both
   expose `esp_lcd_new_panel_sh8601` and the same config macros, so the code builds against
   either — but the two should be made to agree.

2. Create `main/idf_component.yml`:

   ```yaml
   dependencies:
     lvgl/lvgl: "9.6.0"
     espressif/esp_lcd_sh8601: "2.0.1"
     espressif/esp_lcd_touch_ft5x06: "1.1.1"
   ```

3. Fill in `main/display/board_pins.hpp` from the board **schematic** and define
   `OBDUCK_GAUGE_PINS_VERIFIED`. Every pin constant in that file is `-1` and the build
   refuses to proceed until somebody has checked them, because
   `docs/10-display-ui.md` records that the published pinout table lists a GPIO that does not
   exist on ESP32-S3 and double-assigns two others. Driving a QSPI clock onto what is really
   the SD card's chip select is hardware damage, not a failed build.

4. Uncomment the three marked lines in `main/CMakeLists.txt`.

### What that code does, for review

- **Two partial buffers of 466 × 40 px (37,280 B each, 74,560 B total) in internal SRAM**,
  `LV_DISPLAY_RENDER_MODE_PARTIAL`, DMA to the panel — not one 434 KB framebuffer in PSRAM.
  `docs/03-hardware.md`: PSRAM bandwidth is the constraint, not memory size.
- **Small dirty regions from the start.** Each widget is its own LVGL object and only the ones
  the `RenderPlan` marks dirty are touched. A layout declares a `dirty_epsilon` per widget —
  25 rpm on a tachometer — so noise below display resolution repaints nothing.
- **Pixel-shift burn-in mitigation** is applied by moving one root container, so a shift costs
  one full repaint every few minutes and nothing in between. True-black background and dimmed
  static chrome are from the same list in `docs/10-display-ui.md`.
- **Gestures** come from LVGL 9's `LV_EVENT_GESTURE`; no recogniser is written. A view change
  is local and instant and never round-trips through device A.

## Status

- `make firmware-build` compiles and links this application for `esp32s3` with ESP-IDF
  v5.5.5, zero warnings, `obduck_gauge.bin` 0x2ee90 bytes.
- **No board has ever run it.** There is no ESP32-S3 attached to the machine this was written
  on. Everything under `main/display/` is additionally *uncompiled*, and the pin map is
  deliberately blank.
