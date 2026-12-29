# Display UI, touch and views

Current MVP/V1 reference board: **Waveshare ESP32-S3-Touch-AMOLED-1.43**—466×466 round
AMOLED, QSPI, 16 MB flash, 8 MB PSRAM, touch, IMU, RTC, and SD slot. The UI/data contract is
the end-system concern; this exact vendor module is a release implementation and may be
replaced by a compatible later C revision.

A second board with a **1.75 inch round 466 × 466** panel joins as a separate Gauge hardware
variant (D-100), display profile 5, which is named for its panel controller once the board is
identified (D-105). Its geometry matches, so a layout carries over unchanged. Its pixels are
larger, about 10.5 px per mm against 12.7, so the 1.43 inch panel sets the legibility floor.
Its board notes and pin table are added once the board is identified. Neither Gauge board is
portrait.

## Board notes

| | |
|---|---|
| Panel driver | **SH8601 or CO5300.** The vendor lists both for this product, and its demo selects between them at boot by panel ID |
| Touch | **FT3168**, I2C at `0x38`. The vendor's product table also lists FT6146 for this product |
| Driver component | `espressif/esp_lcd_sh8601` drives either panel, and `espressif/esp_lcd_touch_ft5x06` the touch (pinned in [`../versions.json`](../versions.json)) |
| PSRAM | 8 MB octal, in package (ESP32-S3R8) — enough for framebuffers, but see the buffer strategy below |
| Flash | 16 MB, W25Q128JVSI |
| USB-C | **Native USB**: GPIO19/GPIO20 through 22 Ω. No USB-UART bridge. UART0 (GPIO43 TXD, GPIO44 RXD) is on the 4-pin header J10 |
| SD slot | Present. Use it to cache background images by content hash |
| IMU | QMI8658 — free lateral/longitudinal g-force gauge, no extra hardware |
| RTC | PCF85063 — timestamps survive power loss, useful for logs |

### Pin table

From the vendor schematic (`ESP32-S3-Touch-AMOLED-1.43-Schematic.pdf`, dated 2025-11-28, and the
earlier 2025-01-14 revision, whose Display sections are identical). The panel and touch pins
were cross-checked against the vendor's demo for this board, and the two sources agree on all
of them; the other rows are from the schematic alone. The schematic's MCU sheet and Display
sheet use different net names joined by a GPIO table printed on the schematic, so for the
panel and touch signals the schematic evidence is that table rather than a drawn wire.

| Signal | GPIO | Notes |
|---|---|---|
| QSPI CS | 9 | |
| QSPI CLK | 10 | |
| QSPI D0–D3 | 11, 12, 13, 14 | |
| Panel RESET | 21 | |
| Panel TE | — | Not wired on this board |
| Touch SDA | 47 | Shared with IMU and RTC; 10 kΩ pull-ups |
| Touch SCL | 48 | Shared with IMU and RTC |
| Touch INT, RST | — | Not wired on this board; the touch controller is polled |
| USB D−, D+ | 19, 20 | Native USB through 22 Ω |
| UART0 TXD, RXD | 43, 44 | Header J10; TXD through 499 Ω |
| SD CS, MOSI, MISO, SCLK | 38, 39, 40, 41 | |
| IMU INT | 8 | |
| RTC INT | 15 | |
| Battery ADC | 4 | |
| BOOT, RESET | 0, EN | Buttons on the board |

GPIO42 is labelled `OLED_EN` on the schematic but reaches the panel only through R9, which is
marked not fitted; R2 holds the panel enable high instead. The firmware leaves it alone.

**Trust the schematic, not a published pinout table.** The vendor's table has listed `GPIO49`
(which does not exist on ESP32-S3; the chip has GPIO0–21 and GPIO26–48) and assigned GPIO9 to
both display CS and IMU INT, and GPIO38 to both display RST and SD CS. The table read on
2026-11-08 agrees with the schematic for the display and touch rows, and it may be wrong
again. Verify every pin with a meter before committing a custom layout. The firmware drives
none of these lines until the owner has signed off in
[`board_pins.hpp`](../fw_gauge/main/display/board_pins.hpp).

Free GPIOs on the headers are **GPIO1–3, GPIO5–7, GPIO16–18, GPIO45–46**, with GPIO38–41 also
free when the SD slot is unused. You need none for networking — displays subscribe over
ESP-NOW and need no bus pins (D-022). A wired fallback, if ever revisited, would want three
(`TWAI_TX`, `TWAI_RX`, `POS`), which fits comfortably — but avoid the strapping pins (GPIO0,
GPIO3, GPIO45, GPIO46) for anything that's driven at boot.

### Controller identity

Vendor material does not support treating this board as one fixed panel. The product page
lists the driver as SH8601/CO5300 and its table lists touch as FT3168/FT6146. Waveshare's demo
for this board reads `RDID1` (`0xDA`) over the single-wire command path before starting the
display, then picks an init sequence and a column offset from it, using one `esp_lcd_sh8601`
driver for both.

The firmware does the same. `0x86` is SH8601 (the vendor's value; the SH8601 datasheet makes
this byte a module-maker OTP value). `0x33` is CO5300 (the CO5300 datasheet default), which
also needs a 6-column X offset. `0xFF` is what the vendor's demo calls CO5300, but it is also
what an undriven line reads through its pull-up, so the firmware proceeds as CO5300 and warns
that it has assumed so. Anything else is refused: the firmware logs the three ID bytes and
sends the panel nothing. Touch is identified by its answer at `0x38`, with `0xA3`/`0xA6`/`0xA8`
logged raw, since the FT3168 datasheet publishes no register map.

The first unit observed (2026-12-22) reads `RDID1 = 0xFF` and is a CO5300: driven with the
CO5300 init sequence and its 6-column offset, the picture sits where it should, which an SH8601
would not. Whether the ID read itself is right, and what an SH8601 unit reads, has not been
observed.

## Graphics budget

466 × 466 × 2 B = **434 KB** per full frame. Buffer strategy, in preference order:

1. **Two partial buffers of ~1/10 screen in internal SRAM**, double-buffered, DMA to the
   panel. Beats a full framebuffer in PSRAM for a gauge UI, because PSRAM bandwidth — not
   memory size — is the constraint.
2. Full framebuffer in PSRAM only if you need whole-screen effects (a full-screen image
   transition, say).

Design gauges as **small dirty regions** from day one. A needle sweep dirties a few
thousand pixels; a naive full-screen redraw dirties 217,000. This is very hard to retrofit.
On the 1.43 inch Gauge the panel link moves about 5 MB/s, so a full frame takes about 100 ms.
The pixels a frame sends are its budget. The renderer repaints only the glyph cells of a value
that changed. It cuts a ring into thin slices of itself, and it draws at most 30 frames a second.

**Burn-in mitigation, before you accumulate 100 hours on a panel:** global pixel-shift of a
few pixels every few minutes, dimmed static chrome, true-black backgrounds (free on OLED,
and it costs no power), and an idle timeout.

## Views and touch

Each display holds a **set of views**, not a single layout: a typed display bundle,
`obduck.display.DisplayBundleV2`, display bundle format 2. It is frozen in
[`14-wire-format.md`](14-wire-format.md) § *Display bundle format 2 — frozen* (D-094, D-100,
D-105), and it is the one format a Gauge decodes. A format 1 bundle, which older firmware
installed, is refused at the format check, so a Gauge reflashed over one shows its built-in
layout until its layout is installed again. A bundle carries its style records, the views, a
default view, `follow_group` (switch views in lockstep with other displays) and the Gauge's
brightness, and it targets one Gauge's stable ID, hardware and exact display profile.

In MVP the bundle is installed over the Gauge's own USB port by the typed object transfer of
[`17-mvp-usb-protocol.md`](17-mvp-usb-protocol.md) § *Object transfer and layout install*; V1
also pushes it from B over encrypted `ctl`, with the same manifest and format. It is kept in two
flash slots, `disp_a` and `disp_b`, staged in `disp_stage`, so a display comes up correct with no
network and falls back to the previous layout if the newest is refused. Small scalar settings may
remain in NVS. A later format may also carry backgrounds and other assets, which SD may hold.
Format 2 carries a layout only, with each style's palette inline. Styles and fonts are compiled
into the firmware, never carried. C stages a bundle in an inactive slot, checks compatibility,
encoded/decoded size limits and SHA-256, then activates it atomically, by a restart in MVP. It
contains declarative data only—no scripts or executable extensions.

### Implemented semantic layout bounds

The host-tested in-memory model is format 2's (D-100). It accepts up to eight views, sixteen
style records and eight widgets per view, and a view owns up to sixteen channels and 102
reference points, of which a widget takes one to eight channels and at most 51 points. It
supports the nine widget kinds below, zero to three decimal places with every value of a scale
formatted in at most five characters, seven 24-bit RGB colour roles a style record, and
rectangles contained by the panel extent, 466 × 466 round on both boards. Fixed C++ string
storage permits 39 bytes for a signal name, 11 for a source unit, 15 for a label and 23 for a
view name, plus each terminating NUL. Labels and view names are printable ASCII, which the
built-in label fonts cover.

Display bundle format 2 decodes into this model field by field from a zero start, and
[`../schema/display.options`](../schema/display.options) is the single source of these bounds;
the firmware constants and the Console's copies must equal it. The largest encoded bundle is
31,308 bytes, and the display partitions are sized for it. A bundle names a compiled style and
carries none of its geometry, so how a style draws may change without a format change. The
Console's intermediate representation is a compiler form, not the wire. The portrait profiles,
3 and 4, are refused (D-100).

Switching between already-installed views is local and instant—**never round-trip a local
view change through device A.**

### Interaction model

This is a device people touch **while driving**. That constrains the design more than any
technical limit:

- **Horizontal swipe = next/previous view.** That's the primary interaction, and it needs
  no aiming.
- **Long-press = settings mode** (D-104). Long-press rather than tap, because a tap is what
  happens when you brush the screen over a bump. Settings mode shows one option a page, full
  screen, with one large button: swipe up or down to page through Reset peaks, Device info and
  Exit, and tap the button to act. It closes on a long press, on Exit, or after 10 s without a
  touch, because it covers the gauges and their warnings. Brightness and view selection pages
  are deferred.
- **No nested menus. No small targets.** Minimum ~15 mm touch targets.
- Anything configuration-shaped belongs in the desktop app, not on a 1.43" round screen at
  70 mph.
- Consider an explicit **lock mode** that ignores touch entirely while the vehicle is
  moving, unlockable with a long-press. Worth offering as a setting.

### Ganged vs independent switching

`follow_group` decides whether swiping one display switches them all. Both are legitimate:
a 3-display pod showing "engine / drivetrain / temps" pages wants ganged; eight displays
each dedicated to one signal wants independent. **Default to independent** — it's the less
surprising behaviour — and make ganged opt-in per display.

When ganged, the initiating display sends an authenticated `ctl` event and the configured
peers apply the same view index. This is an action and therefore never travels on `rt`.

### Input events upstream

Touch means the wire is genuinely bidirectional — don't design a one-way path and then
discover you need a return channel:

```proto
message InputEvent {
    bytes  device_id  = 1;
    uint32 view_index = 2;
    Kind   kind       = 3;   // SWIPE_L / SWIPE_R / LONG_PRESS / TAP
    uint32 target_id  = 4;   // widget, when the view declares interactive regions
}
```

Most events are handled locally and never leave the device. A display event may leave C only
for display-scoped behavior such as an app live mirror or an explicitly configured peer-view
change. Acknowledge-display and peak-hold actions remain local. A Gauge never turns an input
event into a Hub stream/log/plan mutation or log marker; those controls belong to the Console.

### LVGL wiring

LVGL 9's input device abstraction takes the FT3168 directly; gestures
(`LV_EVENT_GESTURE`) give you swipe detection without writing a recogniser. The current adapter
queues one input a press (a swipe, a long press, or a short click that neither swiped nor moved,
because LVGL also reports a click on a swipe's release) until LVGL returns. gauge_ui's settings
mode says what it means; a view change changes the interpreter's active view locally and
rebuilds one root object tree as a cut. Settings mode's page is drawn over that tree in the
layout's palette, and a tap acts only on the page's button. It deliberately does not delete the
event's object while the callback is running and does not allocate one full-screen tree per
installed view. Phase 5 must
profile that cut on hardware before adding animation: a full-screen slide is exactly the
whole-framebuffer redraw the partial-buffer strategy is trying to avoid.

## Gauge styles and widget kinds

This section describes display bundle format 2, which Gauges run (D-100, D-105).

**A style is a compiled drawing rule.** Its source is
`schema/gauge_styles/<style_id>/style.json`. A generator turns
it into the firmware's tables and the Console's, together with an SVG per kind and golden images
for every state. A bundle names a style and carries its palette: seven colour roles
(`background`, `foreground`, `accent`, `muted`, `warning`, `track`, `accent2`), a value font, and
whether the face is light. Any style draws any kind in any of its palettes. The Console's
designer gives a layout one style and one palette, so every gauge on every screen shares them
and a Gauge holds one value font (D-103). The format still takes up to sixteen style records.
The firmware implements the kinds and a few indicator modes: fill arc, segments, tick fan,
needle. It has no code for any one style. Geometry is given as ratios of the widget's bounds.
Radial kinds use `min(width, height)`, centred. Each kind's `size_steps` say which parts are
dropped as the widget shrinks.

**The nine kinds:**

| Kind | Channels | State the firmware keeps |
|---|---|---|
| `dial` | 1 | Peak hold |
| `number` | 1 | Peak hold |
| `bar` | 1 | None |
| `lamp` | 1, boolean | None |
| `dual` | 2, on concentric arcs | None |
| `columns` | 2 to 8, one per cylinder, sharing a scale | None |
| `gforce` | 2, lateral and longitudinal | A short trail and a peak envelope |
| `strip` | 1 | A history over the window that `param` sets |
| `xy` | 2 | A live trace binned along x, and the reference run from the bundle |

The catalogue of gauge types (for example "boost, centre-zero arc" or "quad split") and the
editor's rules are in `schema/gauge_catalogue/`. A gauge type
is a preset of one kind, or a recipe of several widgets. It has no firmware code of its own.

**History is reserved at boot** for every widget in the bundle, so it survives a swipe and the
firmware never allocates for it later. **Peak hold** also survives a swipe. It resets from
settings mode's Reset peaks page (D-104) and at power-on, and it is never stored.

**Warning.** A channel warns when its value passes its `warn_lo` or `warn_hi`, and it clears
once the value is back inside by 2 % of the scale span. On entering warning, a band at the
widget's edge blinks for 3 s and then stays lit. That repaint may cover the whole widget, because
a state change is rare. A value change still repaints only the parts that move.

**Degraded states without text.** In `NO_DATA` the track stays, the indicator goes and the value
shows `---`. In `UNAVAILABLE` the track goes too, and one diagonal line in `muted` crosses the
widget. In `BLOCKED` only the static chrome remains. A peak marker, a peak envelope and a
reference run stay during `NO_DATA`, because they are records, not readings.

**Brightness.** A car's Gauges share one level: the project's brightness, 20 to 100 %, which
the Console writes into every display bundle it compiles for that project's Gauges. Unset, a
Gauge uses its built-in 63 % (D-101). A Gauge the open project does not hold, and any install with
no project open, gets it unset. Changing it means reinstalling the layouts. Settings mode's
Device info page shows the level in use. A brightness page in settings mode, which would send
the change to the other Gauges, is deferred (D-104).

**Light faces.** Some palettes have a light face. Every style's first palette is dark. A view
with a light-face palette is shown at 60 % of the Gauge's level. There is no light sensor and no
automatic night palette.

**Fonts.** Each palette has a value font: a TrueType subset with digits and `.-+:` only, drawn
by LVGL's Tiny TTF at 140, 84 and 44 px (D-102), and for `needle_dial`'s printed scale, whose
numerals are in the same face, at 40, 32, 24 and 18 px (D-106). Each size's glyphs are rasterised once, into a
cache in PSRAM that holds them all, so nothing allocates in steady state (D-092); the first frame
that draws a size is slower. A build option draws compiled bitmaps instead, at the value sizes
only, so it draws the numerals in the label font. A changed digit is repainted, and text is placed,
by the glyphs' ink, not the font's line height. The Gauge does no text shaping: a face's ligatures
and contextual forms that a value can show, such as Inter's raised minus and Barlow Condensed's
joined dashes in the no-data `---`, are built into its subset when it is generated (D-106).
Labels and units use Montserrat bitmaps in printable ASCII, plus the degree sign for unit text.

## Degraded states

These are the screens you'll spend all your bench time looking at, so design them first:

| State | Display shows |
|---|---|
| No data for >500 ms | Explicit "no data" — **never a frozen last value** |
| Unknown schema | "Updating…" while fetching the dictionary over `ctl` |
| Unresolved signal in a view, or one in a unit other than its channel's source unit | That channel shows unavailable; the rest of the view still works |
| No installed layout, or none acceptable, a format 1 layout included | The built-in layout, with a "built-in layout" notice (D-094) |
| Layout compiled for another dictionary | Kept and resolved by name; each channel that does not resolve shows unavailable, and the screen shows the degraded badge |
| Incompatible protocol | Full-screen: which device, both versions, what to update |
| No device A at all | "Waiting for vehicle" + a self-test/attract mode |
