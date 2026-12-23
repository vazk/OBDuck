# `fw_hub` — Hub firmware (device A)

Thin ESP-IDF application for the **Hub**: the only device with a vehicle-bus connection, the
sole legitimate `rt` publisher, the run logger, and the network manager. See D-042 and D-043
for the naming, and [`../docs/12-system-overview.md`](../docs/12-system-overview.md) § 1 for
the component inventory.

**MVP target.** Built across steps 1, 2, 5, 7 and 8 of
[`../rollout/MVP-PLAN.md`](../rollout/MVP-PLAN.md).

This application stays thin. Acquisition, dictionary, transport, manager, security and logger
logic lives in [`../lib_firmware`](../lib_firmware) so it builds and unit-tests on the host
against `link_loopback`.

With a valid provisioned project, the Hub starts RT automatically on each normal boot.
`SetStreaming` is a Console-only, current-boot override; it never grants a Gauge control and
never starts logging or changes CAN transmit mode.

---

## What this build does today

Step 1's receive half: passive CAN capture over SLCAN. And R3's provisioning: the Console
product protocol on the second USB interface, the active configuration and an in-flash staging
slot on their own partitions, and a restart into a newly committed configuration.

- The TWAI controller on GPIO4 (TX) and GPIO5 (RX) feeds an SN65HVD230. The record is
  [`../hardware/mvp-hub/pin-budget.md`](../hardware/mvp-hub/pin-budget.md).
- The Hub powers on in **CAN mode 0, listen-only**. No `TX_ENABLE` gate is fitted, so modes 1
  and 2 are refused and nothing on this build can make the Hub transmit. In listen-only the
  TWAI peripheral is not even connected to GPIO4; the pin is held HIGH (recessive) as a plain
  GPIO.
- LAWICEL SLCAN on its own USB interface: python-can, SavvyCAN, and `slcand` on Linux.
  Transmit commands answer BELL.
- A status line every 10 seconds reports the CAN mode, the TX gate, the channel state and the
  frame counts. It goes to the log, which reaches a port only in the diagnostics build; the
  default build reports failures through the product protocol's `human_detail` instead, see
  below.
- The Console product protocol (`docs/17-mvp-usb-protocol.md`) on the second USB interface,
  answering `Hello` before and after provisioning. A provisioned Hub restarts after a
  successful `CommitProvision`, once the commit response has entered the USB transmit queue.
  It does not change CAN state: the dispatcher answers `SetCanMode` and `SetDiagnosticPoller`
  `UNSUPPORTED` in this build, and nothing in the product path reaches `can`.

Not yet: the `TX_ENABLE` gate and modes 1 and 2, and any decoding (step 2). The configuration
is stored and identified but not yet used: the radio and the telemetry plan are step 5.

## Layout

```
CMakeLists.txt        ESP-IDF project; points EXTRA_COMPONENT_DIRS at ../lib_firmware/components
partitions.csv        the partition table: the factory app plus prov_a, prov_b and prov_stage
sdkconfig.defaults    applied on first configure; sdkconfig itself is generated and ignored
sdkconfig.diagnostics overlay for the diagnostics build (below)
main/
  hub_main.cpp        wiring: TWAI -> SLCAN session -> USB, and the product stack onto its port
  hub_usb.cpp         TinyUSB descriptors and the two CDC interfaces
  board_pins.hpp      the pin map, the hardware string and whether the TX gate is fitted
  Kconfig.projbuild   which protocol the second USB interface carries
  idf_component.yml   esp_tinyusb and tinyusb, pinned exactly (see ../versions.json)
```

The CAN logic is in [`lib_firmware/components/can`](../lib_firmware/components/can) and
[`slcan`](../lib_firmware/components/slcan), host-tested;
[`can_twai`](../lib_firmware/components/can_twai) is the device-only TWAI driver. The product
protocol and provisioning are in
[`product_stack`](../lib_firmware/components/product_stack) (device wiring),
[`usb_transport`](../lib_firmware/components/usb_transport),
[`usb_protocol`](../lib_firmware/components/usb_protocol) and
[`provisioning`](../lib_firmware/components/provisioning) (host-tested).

`set(COMPONENTS main crypto)` in `CMakeLists.txt` limits the build to `main` and its
dependency closure, so host-test-only components such as `link_loopback` never reach the
image.

## USB interfaces

The board has one native USB-C port. TinyUSB takes it and presents two CDC-ACM interfaces:

| Interface | Name in the descriptor | Carries |
|---|---|---|
| 0 | `OBDuck Hub SLCAN` | LAWICEL SLCAN |
| 2 | `OBDuck Hub Console` (default build) | Console product protocol (`docs/17-mvp-usb-protocol.md`) |
| 2 | `OBDuck Hub log (development)` (diagnostics build) | ESP-IDF log output; input is ignored |

On macOS they appear as two `/dev/cu.usbmodem…` ports. The SLCAN port answers `V` with
`V0101`; the product port answers `Hello`. esp_tinyusb allows two CDC interfaces, so the
second is one thing or the other. SLCAN is never multiplexed with either.

**In the default build the log goes to UART0, which this board does not bring out.** Failures
are visible through the product protocol instead: a provisioning refusal names its rule in
`human_detail` (for example `CHANNEL_INVALID`), a storage problem names the operation
(`STAGING_WRITE_FAILED`, `STAGING_UNAVAILABLE`), and `GetStatus` reports `storage_fault` and
`configuration_fault`. Early boot messages, before USB starts, go to UART0 too.

### Product-debug build

The default build's log goes to UART0, which this board does not bring out, so a fault in the
product protocol is invisible. The product-debug variant keeps the product protocol on the
second interface and gives the first to the log instead of SLCAN:

```
idf.py -C fw_hub -B build/fw_hub_debug -DSDKCONFIG=$PWD/build/fw_hub_debug/sdkconfig "-DSDKCONFIG_DEFAULTS=$PWD/fw_hub/sdkconfig.defaults;$PWD/fw_hub/sdkconfig.product_debug" -DIDF_TARGET=esp32s3 build
```

No CAN tool can reach the Hub in this build.

### Diagnostics build

When you need the status lines and `ESP_LOG` output on a port, build the diagnostics variant.
The second interface becomes the log and the product protocol is not reachable, so a Hub
running this image cannot be provisioned; flash the default image for that.

```
idf.py -C fw_hub -B build/fw_hub_log -DSDKCONFIG=$PWD/build/fw_hub_log/sdkconfig "-DSDKCONFIG_DEFAULTS=$PWD/fw_hub/sdkconfig.defaults;$PWD/fw_hub/sdkconfig.diagnostics" -DIDF_TARGET=esp32s3 build
```

## Provisioning

`docs/17-mvp-usb-protocol.md` defines the transaction, and the bench tool drives it. The tool
is the Console's protocol code over a serial port, so it needs a built Console:

```
make console-build
```

Create the project once. Its secrets go in a `0600` file in a directory that must be outside
any git work tree; `init` refuses a path inside one:

```
node app_console/dist/provisioning/provision_cli.js init --project ~/.obduck/bench --channel 6
```

Then one command per device. Gauges first: the Hub's bundle carries the roster, so the Hub
goes last (`docs/17`). The tool identifies which device is on the port from its `Hello`.

```
node app_console/dist/provisioning/provision_cli.js provision --project ~/.obduck/bench --role gauge --name gauge-1 --port /dev/cu.usbmodemXXXX
node app_console/dist/provisioning/provision_cli.js provision --project ~/.obduck/bench --role hub --port /dev/cu.usbmodemYYYY
node app_console/dist/provisioning/provision_cli.js status --port /dev/cu.usbmodemYYYY
```

Use the product port. Given the Hub's SLCAN port, the tool stops with a message saying so
rather than sending it product bytes. If a run is interrupted, run the same command again: it
resumes the transaction from the offset the device reports, or, if the device holds a
different pending transaction, stops and tells you to add `--replace-pending`. Keys are real
and random, generated by `init` and per Gauge, and are never printed (D-060).

The whole transaction and resume are tested end to end on the host against a pseudo-terminal
running the real firmware stack:
`app_console/src/provisioning/provision_e2e.test.ts`. What that cannot prove is real USB and
real flash, which is what this bring-up is for.

### Partitions

`partitions.csv` adds three partitions after the factory app, sized from the bundle limit in
`schema/provisioning.options` (nanopb's 8883 bytes): two 3-sector configuration slots
(`prov_a`, `prov_b`, one of them always holding the last complete configuration) and a
4-sector staging partition (`prov_stage`: one metadata sector, three data sectors). A
`CommitProvision` and every staged chunk erase and write flash on the product task, so the
bus is stalled for a few tens of milliseconds at a time while they run; CAN frames can drop
during provisioning, which happens on the bench, not while driving.

## Build and flash

```
make firmware-build
```

from the repository root builds this application, `fw_gauge` and the compile check with the
ESP-IDF version pinned in [`../versions.json`](../versions.json). The first configure fetches
esp_tinyusb and tinyusb from the Espressif component registry, so it needs the network once.
After changing `sdkconfig.defaults` or `partitions.csv`, delete `fw_hub/sdkconfig`.

Flash it with the repository's script, from the repository root, with no buttons:

```
. ~/esp/esp-idf-v5.5.5/export.sh && python tools/flash_board.py build/fw_hub
```

TinyUSB owns the USB port, so the chip's built-in USB-Serial-JTAG port that esptool normally
resets through does not exist while the Hub runs. The script sets the Hub's second interface
to 1200 baud instead, and the firmware drops off the bus and reboots into its ROM bootloader
(D-072). The script finds the bootloader's port by the chip's MAC and flashes, then restarts
the chip with the watchdog, because on this board the RTS reset lands back in the bootloader.
The same command flashes `build/fw_hub_log` or `build/fw_hub_debug`.

An image older than D-072 cannot be asked. Hold **BOOT**, tap **RESET**, release **BOOT**,
and pass the bootloader's port: `python tools/flash_board.py build/fw_hub --port
/dev/cu.usbmodemXXXX`.

A crash shows up only in the status line's `last reset` field, and only in the diagnostics
build, because the panic message goes to UART0, which this board does not bring out.

## Bring-up

### On the bench, before the car

1. Flash the diagnostics build, open the log port
   (`python -m serial.tools.miniterm /dev/cu.usbmodemXXXX 115200`) and wait for a status line.
   It must say `can mode LISTEN_ONLY, tx gate disabled`.
2. Put a meter on the breakout's **CTX** pin. It must read 3.3 V while the Hub runs, with a
   SLCAN channel open and closed. Hold **RESET** down and read it again: that is the window
   before firmware holds the pin. If it is not HIGH during reset, fit a 10 kΩ pull-up from
   CTX to 3.3 V before the car.
3. Confirm the breakout has no 120 Ω resistor between CANH and CANL (recorded as none fitted).

### On the car, listen-only

Supervised, engine off or idling, and with the laptop on battery rather than its charger.

| OBD-II pin | Breakout |
|---|---|
| 6 | CANH |
| 14 | CANL |
| 4 or 5 | GND |

The Hub is powered from the laptop's USB, not from the car. `slcand` and `candump` are Linux
only; on macOS use python-can (`pip install "python-can[serial]"`, which also brings the
`miniterm` used above):

For a browser view with connection state, frame counts, per-ID byte changes and candidate
decodes, run [`tools/can_monitor`](../tools/can_monitor) instead:
`python3 tools/can_monitor/monitor.py`, which opens <http://127.0.0.1:8765/> in your browser.
Either way:

```
python -m can.viewer -i slcan -c /dev/cu.usbmodemXXXX -b 500000
python -m can.logger -i slcan -c /dev/cu.usbmodemXXXX -b 500000 -f sti-capture.asc
```

500 kbit/s is the expected rate, not a measured one; step 2 records the real one. With a
wrong rate the viewer stays empty and the status line shows bus errors. Do not commit a
capture: CLAUDE.md forbids committing vehicle logs.

## What this does not satisfy

Step 1's exit asks for the `TX_ENABLE` gate verified on a scope before the board touches the
car. That gate is not fitted. This build never routes TWAI TX to the pin and holds it
recessive, which is firmware defence in depth, not invariant 5's hardware gate. Firmware a bug
has taken over could still drive the pin. The gate closes that, and it is still required
before mode 1 or 2 exists.

The cross-check against a reference USB-CAN adapter is also still open; none is on the bench.
