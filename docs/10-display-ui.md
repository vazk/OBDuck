# Display UI, touch and views

Current MVP/V1 reference board: **Waveshare ESP32-S3-Touch-AMOLED-1.43**—466×466 round
AMOLED, QSPI, 16 MB flash, 8 MB PSRAM, touch, IMU, RTC, and SD slot. The UI/data contract is
the end-system concern; this exact vendor module is a release implementation and may be
replaced by a compatible later C revision.

## Board notes

| | |
|---|---|
| Panel driver | **SH8601** |
| Touch | **FT3168**, I2C |
| Driver component | `waveshare/esp_lcd_sh8601` on the ESP Component Registry; also `waveshareteam/Waveshare-ESP32-components` on GitHub |
| PSRAM | 8 MB — enough for framebuffers, but see the buffer strategy below |
| SD slot | Present. Use it to cache background images by content hash |
| IMU | QMI8658 — free lateral/longitudinal g-force gauge, no extra hardware |
| RTC | PCF85063 — timestamps survive power loss, useful for logs |

**The published pinout table has errors** — it lists `GPIO49` (which does not exist on
ESP32-S3; the chip has GPIO0–21 and GPIO26–48), and it assigns GPIO9 to both display CS and
IMU INT, and GPIO38 to both display RST and SD CS. **Trust the schematic, not the wiki
table.** Verify every pin with a meter before committing a custom layout.

Per the wiki, free GPIOs are roughly **GPIO0–8, GPIO15–18, GPIO21, GPIO45–47**. You need
none for networking — displays subscribe over ESP-NOW and need no bus pins (D-022). A wired
fallback, if ever revisited, would want three (`TWAI_TX`, `TWAI_RX`, `POS`), which fits
comfortably — but avoid the strapping pins
(GPIO0, GPIO3, GPIO45, GPIO46) for anything that's driven at boot, and GPIO5 is the battery
ADC.

The controller identities are fixed for this rollout; bring-up reads the SH8601 ID as a
hardware self-test, not as a mechanism for selecting between multiple panel drivers.

## Graphics budget

466 × 466 × 2 B = **434 KB** per full frame. Buffer strategy, in preference order:

1. **Two partial buffers of ~1/10 screen in internal SRAM**, double-buffered, DMA to the
   panel. Beats a full framebuffer in PSRAM for a gauge UI, because PSRAM bandwidth — not
   memory size — is the constraint.
2. Full framebuffer in PSRAM only if you need whole-screen effects (a full-screen image
   transition, say).

Design gauges as **small dirty regions** from day one. A needle sweep dirties a few
thousand pixels; a naive full-screen redraw dirties 217,000. This is very hard to retrofit.

**Burn-in mitigation, before you accumulate 100 hours on a panel:** global pixel-shift of a
few pixels every few minutes, dimmed static chrome, true-black backgrounds (free on OLED,
and it costs no power), and an idle timeout.

## Views and touch

Each display holds a **set of views**, not a single layout:

```proto
message DisplayConfig {
    repeated View views       = 1;
    uint32        default_view = 2;
    bool          follow_group = 3;   // switch views in lockstep with other displays
}
```

Views are part of a typed display bundle pushed directly from B over encrypted `ctl` and
cached in a flash data partition or on SD, so a display comes up correct with no network.
Small scalar settings may remain in NVS. The bundle may also carry backgrounds, palettes,
fonts and gauge-style parameters. C stages it in an inactive slot, checks compatibility,
encoded/decoded size limits and SHA-256, then activates it atomically. It contains
declarative data only—no scripts or executable extensions.

### Implemented semantic layout bounds

The current host-tested in-memory model is deliberately defined before its bundle encoding. Per
D-067 it accepts up to eight views, sixteen used/distinct styles, and eight widgets per view. It
supports dial, number, bar and lamp widgets, zero through six decimal places, 24-bit RGB palettes,
and rectangles contained by either the 466 × 466 round-panel extent or the 280 × 456 portrait-panel
extent. Fixed C++ string storage permits 39 UTF-8 bytes for a signal name, 11 for an expected unit,
15 for a label and 23 for a view name, plus each terminating NUL.

These numbers describe validated decoded data and static allocation. They do not define protobuf
fields, byte widths, a renderer ABI, or an encoded DisplayBundle size. The Console's intermediate
representation remains non-wire until the later DisplayBundle decision.

Switching between already-installed views is local and instant—**never round-trip a local
view change through device A.**

### Interaction model

This is a device people touch **while driving**. That constrains the design more than any
technical limit:

- **Horizontal swipe = next/previous view.** That's the primary interaction, and it needs
  no aiming.
- **Long-press = menu** (brightness, view selection, device info). Long-press rather than
  tap, because a tap is what happens when you brush the screen over a bump.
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
queues next/previous actions until LVGL returns, changes the interpreter's active view locally, and
rebuilds one root object tree as a cut. It deliberately does not delete the event's object while the
callback is running and does not allocate one full-screen tree per installed view. Phase 5 must
profile that cut on hardware before adding animation: a full-screen slide is exactly the
whole-framebuffer redraw the partial-buffer strategy is trying to avoid.

## Degraded states

These are the screens you'll spend all your bench time looking at, so design them first:

| State | Display shows |
|---|---|
| No data for >500 ms | Explicit "no data" — **never a frozen last value** |
| Unknown schema | "Updating…" while fetching the dictionary over `ctl` |
| Unresolved signal in a view | That widget shows unavailable; the rest of the view still works |
| Incompatible protocol | Full-screen: which device, both versions, what to update |
| No device A at all | "Waiting for vehicle" + a self-test/attract mode |
