# Display UI, touch and views

Target board (prototype and likely production): **Waveshare ESP32-S3-Touch-AMOLED-1.43**
— 466×466 round AMOLED, QSPI, 16 MB flash, 8 MB PSRAM, touch, IMU, RTC, SD slot.

## Board notes

| | |
|---|---|
| Panel driver | **SH8601** per the Waveshare wiki (some Waveshare AMOLED variants use CO5300 — **verify on your board by reading the panel ID at bringup**, don't trust the docs) |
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

Views are pushed over `ctl` and cached in NVS (or on SD), so a display comes up correct
with no network. Switching between them is local and instant — **never round-trip a view
change through device A.**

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

When ganged, the switch propagates on the display CAN bus as a broadcast, not via device A.
Displays coordinate among themselves; A doesn't need to know views exist.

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

Most events are handled locally and never leave the device. Send upstream only what the
rest of the system needs to know: view changes (for the app's live mirror), and any widget
that triggers an action (acknowledge an alert, zero a peak-hold, trigger a log marker).

### LVGL wiring

LVGL 9's input device abstraction takes the FT3168 directly; gestures
(`LV_EVENT_GESTURE`) give you swipe detection without writing a recogniser. Keep the view
set as LVGL screens and switch with `lv_screen_load_anim()` — but **profile the transition
animation**, since a full-screen slide is exactly the whole-framebuffer redraw the buffer
strategy above is trying to avoid. A cut, or a short cross-fade on a small region, may be
the honest choice.

## Degraded states

These are the screens you'll spend all your bench time looking at, so design them first:

| State | Display shows |
|---|---|
| No data for >500 ms | Explicit "no data" — **never a frozen last value** |
| Unknown schema | "Updating…" while fetching the dictionary over `ctl` |
| Unresolved signal in a view | That widget shows unavailable; the rest of the view still works |
| Incompatible protocol | Full-screen: which device, both versions, what to update |
| No device A at all | "Waiting for vehicle" + a self-test/attract mode |
