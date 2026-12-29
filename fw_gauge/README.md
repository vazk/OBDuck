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
partitions.csv          the factory app, the three provisioning partitions and the three display ones
sdkconfig.defaults      applied on first configure; sdkconfig itself is generated and ignored
main/
  gauge_main.cpp        app_main: wires the pipeline, and nothing else
  gauge_usb.cpp         TinyUSB descriptors and the two CDC interfaces (product protocol, log)
  idf_component.yml     LVGL, the panel and touch drivers and esp_tinyusb, pinned exactly (see ../versions.json)
  display/
    board_pins.hpp      the pin map and the owner's sign-off
    panel.cpp           panel identification and QSPI bring-up
    touch_ft3168.cpp    the FT3168 touch controller
    gauge_lvgl.cpp      LVGL 9 rendering of a RenderPlan
```

`set(COMPONENTS main crypto)` in `CMakeLists.txt` limits the build to `main` and its
dependency closure. `main` requires `gauge_ui`, so `gauge_ui`, `wire` and `crypto` are all
compiled and linked into the image.

## Where the host/device split falls

Everything that decides **what** to draw is in
[`../lib_firmware/components/gauge_ui`](../lib_firmware/components/gauge_ui), host-tested: the
runtime dictionary, the layout interpreter, per-acquisition-group freshness, the burn-in policy
and the simulated signal source. How a plan is **drawn** is
[`../lib_firmware/components/gauge_render`](../lib_firmware/components/gauge_render), also
host-built: the compiled styles in LVGL, run against the golden images on the host. This directory
holds only the parts that need a board: the panel, the flush, touch and IdentifyGauge's pattern.

`main/gauge_main.cpp` is the wiring, and `main/gauge_radio.cpp` the radio's device glue.
The dictionary is **the provisioned one, parsed at boot from the active bundle** — never the
generated C structs (invariant 8), and since step 5 never an embedded copy either. What counts on
the radio and when a group is stale is
[`rt_receiver`](../lib_firmware/components/rt_receiver), shared with the Bridge; the
configuration and the join are [`gauge_link`](../lib_firmware/components/gauge_link).

## The radio (step 5)

| Step | What happens |
|---|---|
| Boot | `product_stack` hands the active bundle to `gauge_radio`, which copies the channel, the project, the Gauge's own ID and logical address (D-084), the broadcast key, the Hub's ID, the pair root, and parses the dictionary. Not bound |
| Not provisioned | Wi-Fi never starts, nothing is shown, and the foot of the screen says `WAITING FOR PROVISIONING`. There is no demo dictionary to fall back to |
| Radio | `link_espnow` with no delivery task of its own; one task owns the radio (`radio_runner`), woken by each received frame and every 10 ms. The epoch is persisted in NVS, namespace `obduck_gauge`, before the first ctl frame (D-045) |
| Beacon | The Hub's `ProjectBeacon` is judged by `evaluate_project_beacon`: project, Hub ID, a revision not lower than the Gauge's own (D-084), dictionary, channel. A candidate binds the dictionary, so RT renders |
| Join | The candidate's MAC is installed as the session's peer at 0x01 and ESP-NOW's native peer with its LMK (`install_peer`), then a pairwise `GetStatus` must name the provisioned Hub before the binding is committed |
| Render | The 50 Hz loop evaluates the layout against the receiver's snapshot under the radio's lock, at a time read after taking it. A stale group blanks every member (D-084); 500 ms without RT blanks everything; a Hub restart blanks everything until its new boot's beacon (D-086) |
| Foot of the screen | `DICT` and the first 8 bytes of the provisioned dictionary's SHA-256; `OUT OF SYNC` when the Hub's beacon names another. The status line logs the full hash |

Wi-Fi and lwIP allocate from PSRAM first (`sdkconfig.defaults`): with the radio linked about
86 KB of internal RAM is left after the static image, and the display's partial buffers take
74.5 KB of it, as two contiguous internal DMA blocks. So the display is set up before Wi-Fi
starts, and the boot log gives the largest free internal DMA block before and after each step.
`gauge_radio.cpp` refuses to compile without `CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP`, and
`tools/ci/build_firmware.sh` keeps each build's `sdkconfig` in its build directory and deletes it
before configuring, so a stale one no longer overrides `sdkconfig.defaults`. The radio's status line gives its
task's free stack.

## Installed layouts (step 7b, D-094)

A layout made in Display Studio is installed over the product port by the typed object transfer
of [`docs/17-mvp-usb-protocol.md`](../docs/17-mvp-usb-protocol.md) § *Object transfer and layout
install*. `product_stack` serves it (`Config::display_bundles`) and assembles it in
`gauge_display.hpp`, which is host-tested; this directory only hands it the panel and draws.

| Step | What happens |
|---|---|
| Partitions | `disp_a`, `disp_b` and `disp_stage`, 104 KB for display bundle format 2, appended after `prov_stage`: a reflash with this table keeps a provisioned Gauge's configuration |
| Boot | Inside `product_stack::start()`, before the product task: the display slots are read, newest first, and the layout chosen is handed to `on_display`. A FACTORY or FAULTED Gauge considers none |
| Shown | The installed layout from its default view; with none acceptable on a provisioned Gauge, the built-in bring-up layout and `BUILT-IN LAYOUT` at the foot of the screen (Q8). A FACTORY Gauge shows the built-in layout and `WAITING FOR PROVISIONING`, as before |
| Panel | `set_display_profile()` once `lvgl_init()` succeeds. Until then, and on a Gauge whose display never starts or whose pins are not signed off, every bundle and `IdentifyGauge` are refused `DISPLAY_UNAVAILABLE` |
| Commit | Persisted to the display slot not on screen; the Gauge restarts once the answer is queued, and the next boot shows the new layout |
| `IdentifyGauge` | For up to 30 s a full-screen black pattern on LVGL's top layer: a ring, `IDENTIFY`, and the stable ID's first 8 hex digits (the factory MAC's last 6 when unprovisioned). No value shows meanwhile |

The workspace, the parsed dictionary, the chosen layout and the built-in one are in PSRAM. The
image no longer holds a static `DisplayLayout`, so internal RAM gained 6.8 KB.

## What the demo shows

The view was built for step 3's exit criteria. Since step 5 it shows the Hub's RT, so its
simulated values, and the stale group the Hub's simulated source holds, come from the Hub
(`fw_hub/README.md`, *Radio*); the table below is step 3's record.

| On the panel | Why it is there |
|---|---|
| RPM dial sweeping on a 7 s sine | Smooth rendering from two partial buffers in internal SRAM |
| `OIL` reading `N/A` | `oil_pressure_kpa` is not in the embedded dictionary: that widget degrades, the rest of the view does not (`docs/09-versioning.md`) |
| `COOLANT` reading `NO DATA` for about 8 s of every 30 s, while RPM and speed keep moving | Its acquisition group alone is held stale; the frames keep flowing. Invariant 2's hard case |
| The whole picture stepping by a pixel or two every 30 s | Burn-in pixel shift. Shipping cadence is three minutes (`gauge_ui`); the demo runs it faster so it can be seen |

A horizontal swipe changes view locally. A long press opens settings mode (D-104): swipe up or down
through Reset peaks, Device info and Exit, tap the round button to act; a long press, Exit or 10 s
without a touch closes it.

The positive half of the dictionary proof, a layout rendering a signal added after the firmware
was built, is `gauge_layout_test`, because it has to be testable without a board.

## The display stack

- **Two partial buffers of 466 × 40 px (37,280 B each, 74,560 B total) in internal SRAM**,
  `LV_DISPLAY_RENDER_MODE_PARTIAL`, DMA to the panel — not one 434 KB framebuffer in PSRAM.
  `docs/03-hardware.md`: PSRAM bandwidth is the constraint, not memory size.
- **Small dirty regions.** Each widget is its own LVGL object and only the ones the `RenderPlan`
  marks dirty are touched; styles are set only when they change, because setting one
  invalidates the whole object. A layout declares a `dirty_epsilon` per widget — 25 rpm on a
  tachometer — so noise below display resolution repaints nothing.
- **Two panel controllers.** The product ships with SH8601 or CO5300 and the firmware reads the
  panel ID at boot. See [`../docs/10-display-ui.md`](../docs/10-display-ui.md). An ID it does
  not recognise is refused, and nothing is sent to the panel.
- **Partial areas are rounded to even boundaries.** Both controllers need it.
- **Pixel-shift burn-in mitigation** moves one root container, so a shift costs one repaint.
- **Value fonts are TrueType** (D-102): 19 subsets, 43 KB, rasterised by LVGL's Tiny TTF the
  first time a face is drawn at a value step, into caches kept for the life of the image. Those
  caches are LVGL allocations, so `lvgl_init()` adds `CONFIG_OBDUCK_GAUGE_LVGL_PSRAM_KB` (3 MB)
  of PSRAM to LVGL's 40 KB internal pool, in 64 KB pools: LVGL's TLSF refuses a larger one. The
  status line counts the fonts made. Choosing "Compiled 4 bpp raw bitmaps" under *OBDuck
  gauge_render* in menuconfig builds the fallback instead: `rounded_ring`'s four faces, no PSRAM
  pool, and only those four faces reported as supported.
- **Gestures** come from LVGL 9's `LV_EVENT_GESTURE`; no recogniser is written. A view change is
  local and instant and never round-trips through device A.

`esp-bsp` was checked first, as `docs/07-libraries.md` requires, and has no BSP for this board.

## Build

```
make firmware-build
```

from the repository root, with ESP-IDF sourced. Builds this application, `fw_hub` and the
compile check with the version pinned in [`../versions.json`](../versions.json). The first
configure fetches LVGL and the drivers from the Espressif component registry, so it needs the
network once. To build only this application:

```
. ~/esp/esp-idf-v5.5.5/export.sh && rm -f build/fw_gauge/sdkconfig && idf.py -C fw_gauge -B build/fw_gauge -DSDKCONFIG=$PWD/build/fw_gauge/sdkconfig -DIDF_TARGET=esp32s3 build
```

Use the `esp-idf-v5.5.5` checkout. `~/esp/esp-idf` is 6.0.1, where this does not build.

The command deletes `build/fw_gauge/sdkconfig` first, because an `sdkconfig` left by an earlier
configure silently wins over every later change to `sdkconfig.defaults`; `make firmware-build`
does the same, and so does every build command below.

## Bring-up

Everything below has been seen on one board, a Waveshare 1.43 with a CO5300 panel
(2026-12-22), except where a row says otherwise.

### 1. Sign off the pins

The display stays off until you say the pins are right. Without the sign-off the firmware
boots, logs a banner saying so every 30 seconds, reports what it would have drawn, and
configures no panel or touch GPIO.

1. Confirm the board is a Waveshare **ESP32-S3-Touch-AMOLED-1.43**.
2. Compare [`main/display/board_pins.hpp`](main/display/board_pins.hpp) with the
   [vendor schematic](https://files.waveshare.com/wiki/ESP32-S3-Touch-AMOLED-1.43/ESP32-S3-Touch-AMOLED-1.43-Schematic.pdf).
   The file gives each pin's source.
3. Where you can reach a signal with a meter, check it. I2C is the easiest: header J3 pin 3 is
   SCL (GPIO48) and pin 5 is SDA (GPIO47). The panel's FPC connector is fine pitch, so the QSPI
   lines may not be practical to probe; the panel ID read at first boot is then the evidence
   that they are right.
4. Uncomment `#define OBDUCK_GAUGE_PINS_VERIFIED` in that file and rebuild. That line is you
   saying you checked. Nothing else may set it.

### 2. Flash and read the log

The USB-C connector goes straight to the S3's native USB pins, and this firmware leaves them to
the chip's built-in USB-Serial-JTAG port (D-070). The host can reset the chip into download mode
through that port whatever the firmware is doing, so **flashing needs no buttons**. The port
appears as Espressif's `USB JTAG/serial debug unit`, for example `/dev/cu.usbmodem2101`.

The default build carries the Console product protocol on the port. For bring-up you want the
log there instead, so build the **diagnostics** variant, from the repository root:

```
. ~/esp/esp-idf-v5.5.5/export.sh && rm -f build/fw_gauge_log/sdkconfig && idf.py -C fw_gauge -B build/fw_gauge_log -DSDKCONFIG=$PWD/build/fw_gauge_log/sdkconfig "-DSDKCONFIG_DEFAULTS=$PWD/fw_gauge/sdkconfig.defaults;$PWD/fw_gauge/sdkconfig.diagnostics" -DIDF_TARGET=esp32s3 build
```

Flash it with `python tools/flash_board.py build/fw_gauge_log`, from the repository root, or
with esptool directly, because the reset matters:

```
cd build/fw_gauge_log && python -m esptool --chip esp32s3 -p /dev/cu.usbmodemXXXX -b 460800 --before default_reset --after watchdog_reset write_flash @flash_args
```

`--after watchdog_reset` is the important part. On this board the usual reset after writing,
the RTS line, brings the chip back up in the bootloader, so `idf.py flash` leaves it waiting
there. If that happens, tap **RESET**. The default build flashes the same way from
`build/fw_gauge`.

Read the log with `python -m serial.tools.miniterm /dev/cu.usbmodemXXXX 115200`. Opening the
port resets the chip into its application, so you see the boot from the first line: the ROM
banner, the partition table, the dictionary, then three status lines every 5 seconds. UART0 on
header J10 (GPIO43 TX, GPIO44 RX) carries the log in the default build, and panics in both.

To provision a board on the bench, flash the default build and follow
[`fw_hub/README.md`](../fw_hub/README.md#provisioning): one command per device, Gauges before the
Hub, on the Gauge's one port. The Gauge's hardware string is `waveshare-amoled-143` and it
reports its factory Wi-Fi MAC in `Hello`. Provisioning persists the bundle and survives a
reboot, and the renderer draws from that dictionary once the Hub's beacon names it. A
diagnostics image cannot be provisioned.

### 3. What you should see

On the log port, three lines every 5 seconds, and they are the measurements step 3 asks for:

```
status: internal RAM free ... B (lowest ... B, largest DMA block ... B), stack free ... B
panel: SH8601 RDID 0x86 0x.. 0x..; frames ..., average ... ms, worst ... ms, flush timeouts 0
touch: responding, reg A3=0x.. A6=0x.. A8=0x.., presses ..., last (x, y), read errors 0
```

| Check | You should see | If you do not |
|---|---|---|
| Panel identified | `panel ID: RDID1=0x.. -> SH8601` or `CO5300`. The first board reads `RDID1=0xff` and is a CO5300 | `PANEL REFUSED` gives the three ID bytes. Record them: this is a variant nobody has qualified. `RDID1 read 0xFF` means it assumed CO5300 and the line may simply be undriven |
| Picture appears | Black background, a thick orange dial on a dark track, orange values and slightly dimmer orange labels | Dark screen with an identified panel: check the `display init failed` line. Colours swapped: `rgb_ele_order` in `panel.cpp`. Picture shifted sideways by about 6 px: the controller was misidentified, see the ID line |
| Smooth rendering | RPM dial moves without tearing or stutter; `panel:` average well under 20 ms (the first board: about 7.5 ms, worst about 14 ms, about 6,500 px per frame); log says `2 x 37280 B partial buffers in internal SRAM` | Note the average and worst times. Frame times near 20 ms or more mean the pixel path is too slow; `flush timeouts` above 0 means transfers are being lost |
| A signal the dictionary lacks | `OIL` shows `N/A` and everything else keeps working | Something has broken the per-widget degrade. Log the plan and stop |
| One group held stale | Every 30 s the log says `holding coolant_c's acquisition group`; about 2 s later `COOLANT` shows `NO DATA` in red while RPM and speed keep moving; it recovers when the log says `releasing` | If RPM and speed stop too, the whole feed stopped and the check proves nothing. If `COOLANT` keeps a number, that is an invariant 2 failure: stop and report it |
| Pixel shift | Log `burn-in shift to (x, y)` every 30 s and the picture moves by up to 2 px. The first board logs the shifts; nobody has watched the picture move | No log line: the policy is not running. Log line but no movement: the root container is not being moved |
| Touch | `touch: responding`. Swiping left or right changes view (the demo has two, so both directions reach the other one), and a long press opens settings mode (`settings: reset peaks`); a swipe up or down pages it, a tap on the button acts, and it closes after 10 s untouched (`settings closed: 10 s without a touch`). The first board also logs an I2C read error about every 4 s; touch works through them | `NOT RESPONDING` or `no touch controller answered at 0x38`: check I2C. Responding but gestures do nothing: watch `presses` and `last (x, y)`. Present but insensitive: see `touch_ft3168.hpp`, which names the likely cause |
| Stable over time | `lowest` free RAM steady, `stack free` above 1 KB, no reset | A reset loop is a crash: the panic is on UART0 (header J10). Save it |

Rotation is not settled by any of this. The vendor's demo rotates its picture 90° in software
and this firmware does not, so the picture may come up sideways relative to how the module is
mounted. Record how it comes up.

## What this does not prove

Compiling proves the code compiles. **No board has run this.** Everything in the table above is
unobserved: the panel ID values, the init sequences, whether the partial buffers are smooth
enough, the FT3168 register-map assumption, and the touch coordinates. Step 3's exit criteria
are met only when they are seen on the panel and recorded.
