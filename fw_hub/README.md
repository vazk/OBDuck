# `fw_hub` — Hub firmware (device A)

Thin ESP-IDF application for the **Hub**: the only device with a vehicle-bus connection, the
sole legitimate `rt` publisher, the run logger, and the network manager. See D-042 and D-043
for the naming, and [`../docs/12-system-overview.md`](../docs/12-system-overview.md) § 1 for
the component inventory.

**MVP target.** Built across steps 1, 2, 4b, 5, 7 and 8 of
[`../rollout/MVP-PLAN.md`](../rollout/MVP-PLAN.md).

This application stays thin. Acquisition, dictionary, transport, manager, security and logger
logic lives in [`../lib_firmware`](../lib_firmware) so it builds and unit-tests on the host
against `link_loopback`.

With a valid provisioned project, the Hub starts RT automatically on each normal boot.
`SetStreaming` is a Console-only, current-boot override; it never grants a Gauge control and
never starts logging or changes CAN transmit mode.

---

## What this build does today

Step 1's receive half: passive CAN capture over SLCAN. R3's provisioning: the Console
product protocol on the second USB interface, the active configuration and an in-flash staging
slot on their own partitions, and a restart into a newly committed configuration. Step
4b's radio: RT from a simulated source and the two beacons, under the provisioned broadcast
key, for the receive-only Bridge (see *Radio* below). Gate G2's live telemetry: a Console on
the product interface subscribes and receives the Hub's own RT as `TelemetryEvent` (see *Live
telemetry* below). And step 7's USB half: `ExecuteCommand` (see *Commands* below).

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

Not yet: the `TX_ENABLE` gate and modes 1 and 2, and any decoding (step 2). The radio
publishes simulated values, not the bus: the runtime telemetry plan is step 2's.

## Layout

```
CMakeLists.txt        ESP-IDF project; points EXTRA_COMPONENT_DIRS at ../lib_firmware/components
partitions.csv        the partition table: the factory app plus prov_a, prov_b and prov_stage
sdkconfig.defaults    applied on first configure; sdkconfig itself is generated and ignored
sdkconfig.diagnostics overlay for the diagnostics build (below)
main/
  hub_main.cpp        wiring: TWAI -> SLCAN session -> USB, and the product stack onto its port
  hub_radio.cpp       step 4b: NVS epoch, ESP-NOW, the RT publisher task, GetStatus's live half
  hub_console.cpp     G2 and step 7: the Console's view of the Hub's own RT, hung on the
                      publisher, and the commands handed to the product stack
  hub_usb.cpp         TinyUSB descriptors and the two CDC interfaces
  board_pins.hpp      the pin map, the hardware string and whether the TX gate is fitted
  Kconfig.projbuild   which protocol the second USB interface carries; the simulated hold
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
rm -f build/fw_hub_debug/sdkconfig && idf.py -C fw_hub -B build/fw_hub_debug -DSDKCONFIG=$PWD/build/fw_hub_debug/sdkconfig "-DSDKCONFIG_DEFAULTS=$PWD/fw_hub/sdkconfig.defaults;$PWD/fw_hub/sdkconfig.product_debug" -DIDF_TARGET=esp32s3 build
```

No CAN tool can reach the Hub in this build.

### Diagnostics build

When you need the status lines and `ESP_LOG` output on a port, build the diagnostics variant.
The second interface becomes the log and the product protocol is not reachable, so a Hub
running this image cannot be provisioned; flash the default image for that. It still loads
the active configuration, so a provisioned Hub publishes RT and its radio status line shows.

```
rm -f build/fw_hub_log/sdkconfig && idf.py -C fw_hub -B build/fw_hub_log -DSDKCONFIG=$PWD/build/fw_hub_log/sdkconfig "-DSDKCONFIG_DEFAULTS=$PWD/fw_hub/sdkconfig.defaults;$PWD/fw_hub/sdkconfig.diagnostics" -DIDF_TARGET=esp32s3 build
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
goes last (`docs/17`). A receive-only Bridge can be added at any point, with `--role bridge
--name bridge-1`: it is not in the roster, so it changes nothing the Hub holds and bumps no
revision (D-069, `fw_bridge/README.md`). The tool identifies which device is on the port from
its `Hello`.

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

## Radio

MVP step 4b (D-069). With a valid active configuration, the Hub starts publishing as the last
step of `app_main`, after CAN is up listen-only (D-049):

- **RT**, one topic, from a simulated source: a sine for every active signal in the
  provisioned dictionary, across a range chosen by its unit (rpm 0..8000, V 11..15; 0..100 for
  other units), each acquisition group at its declared rate and
  carrying its own age, protected under the provisioned broadcast key. `rt_publisher` decides
  what is sent and when; `product_stack` reads the plan out of the dictionary with the parser
  provisioning already injects, so `fw_hub` itself never depends on `gauge_ui`.
- **`ProjectBeacon` and `StatusBeacon`** at once, then every second, including while a Console
  has stopped RT (see *Commands*). The `StatusBeacon` says whether RT is streaming, carries the
  state revision, and says CAN mode listen-only, always: starting RT never enables bus
  transmission.
- **One group held stale.** The simulated source stops publishing one acquisition group for
  10 s of every 30 s, the last group the dictionary declares by default, while the others
  carry on. That is step 4b's invariant 2 check on the receiving side. `idf.py menuconfig` →
  *OBDuck Hub* → *Simulated RT source* changes it; 0 seconds turns it off.

Everything comes from the bundle: the channel, the project and stable IDs, the key and the
dictionary. The bench's test keys are not in this image (D-060). The epoch is persisted in
NVS, namespace `obduck_hub`, before the first frame (D-045); the NVS partition is never erased
by the firmware, because a lost epoch would repeat nonces under the provisioned key.

**The roster (step 5).** Every Gauge in the bundle becomes a pairwise peer at the logical
address the Console assigned it (D-084): the session's peer, keyed from the pair root, and
ESP-NOW's native peer at its factory MAC with the derived LMK (`hub_runtime::Roster`,
`radio_runner::install_peer`). The boot log names each peer installed or refused. A Gauge's
pairwise `GetStatus` is answered through `ctl_dispatch` by `hub_runtime::RadioStatus`, with what
the USB `GetStatus` reports; every radio mutation is refused (D-048).
`CONFIG_ESP_WIFI_ESPNOW_MAX_ENCRYPT_NUM` is 9: eight Gauges and a future Bridge courier.
ESP-IDF 5.5.5's default is 7. `hub_radio.cpp` refuses to compile with fewer than
`radio_session`'s peer table holds (`MAX_CTL_PEERS`, nine), and `tools/ci/build_firmware.sh`
keeps each build's `sdkconfig` in its build directory and deletes it before configuring, so a
stale one no longer overrides `sdkconfig.defaults`. The radio's status line gives its task's
free stack.

**One task owns the radio** (`radio_runner`): received frames, then RT when due, then ctl, so
ctl never delays RT (invariant 4). It wakes on a received frame and on the 5 ms timer that was
the publisher's.

`dict_id` is fixed at 1. `docs/14-wire-format.md` binds it to the dictionary hash in the
`JoinAccept`, and MVP has no join yet; receivers bind it to the hash in the `ProjectBeacon`,
as the protocol bench does. The receive-only Bridge does exactly that (`fw_bridge/README.md`).

**A Hub with no valid configuration does not start Wi-Fi**, so it transmits nothing. `Hello`
and `GetStatus` report the factory state with `streaming` off, and the log says
`not provisioned: the radio stays off and nothing is transmitted`. A configuration whose
dictionary gives nothing to publish keeps the radio off and reports `configuration_fault`.

The status line every 10 seconds adds `radio: publishing, rt ... frames ... groups, beacons
.../..., send failures ...`, or why the radio is off. The diagnostics build now also loads the
configuration and runs the radio, so that line can be watched; its product protocol is still
unreachable. The image is about 875 kB of the 1 MB factory partition.

## Live telemetry

Gate G2 (D-081). A Console on the product interface sends `SubscribeTelemetry` and receives
`TelemetryEvent`s at the rate it was granted, at most 50 a second, from the Hub's own RT:

- **The values the radio carried.** `hub_console.cpp` hangs `hub_runtime`'s view on the RT
  publisher, which tells it after every tick what it acquired. Each event carries every active
  slot of the provisioned dictionary, at most 16 (one topic), and an age for every declared
  group, numbered as the dictionary numbers them.
- **The Hub's clock.** `monotonic_us` is the tick the event describes; each group's `age_ms`
  runs from its acquisition. The held group goes stale here as it does on a Gauge, and its
  values show no data rather than their last number.
- **A slow Console costs events, never RT.** The view runs on the publisher's task and never
  waits; the product stack keeps only the newest event and counts what it overwrote
  (`dropped_since_last`).

An unprovisioned Hub, or one whose dictionary gives no layout, serves no events. The
dictionary the view reads is the one the radio's plan is read from, through the same parser
(`product_stack/telemetry_layout.cpp`).

## Commands

Step 7's USB half (D-082). A Console on the product interface sends `ExecuteCommand` carrying the
shared `CommandRequest`, with its provisioned manager ID as `sender_id`, the request ID of the
record, the project revision and the Hub's current boot nonce, which `GetStatus` returns. Every
command is checked through the product stack's one `CommandTarget` before anything runs, and a
retry of the same request ID is answered from its record, across a cable reconnect, until the Hub
reboots. In this build:

- **`SetStreaming`** stops or resumes RT on the radio for the current boot only (D-049). The
  `StatusBeacon` continues while RT is stopped and its streaming flag says so, `GetStatus` reports
  `streaming` off, and the Console's live telemetry keeps coming, because acquisition is not RT. A
  reboot streams again.
- **`SelectTelemetryPlan`** knows one plan, the dictionary's topic; its `plan_id` is `topic.id`.
- **The log commands** answer `WRONG_STATE` (`NOT_IMPLEMENTED_IN_THIS_BUILD`, `NO_LOG_STORAGE`):
  there is no storage before step 8.
- **`GetStatus`** inside `ExecuteCommand` takes the zero nonce and answers as the product
  protocol's `GetStatus` does.

A Gauge is refused every mutation, and a command whose nonce is from a previous boot, or zero, is
refused before it is looked up. No command reaches CAN.

## Build and flash

```
make firmware-build
```

from the repository root builds this application, `fw_gauge`, `fw_bridge` and the compile
check with the ESP-IDF version pinned in [`../versions.json`](../versions.json). The first configure fetches
esp_tinyusb and tinyusb from the Espressif component registry, so it needs the network once.
It deletes each build's `sdkconfig` before configuring, because an `sdkconfig` left by an
earlier configure silently wins over every later change to `sdkconfig.defaults`; the variant
commands above do the same.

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

### Sniffing another tester

To learn what a tester such as the Accessport says to the ECU, tap CANH, CANL and ground
anywhere on the bus with the tester plugged in; the Hub stays listen-only and the two
others acknowledge each other. [`tools/sniff_session.py`](../tools/sniff_session.py) walks a
scripted session, one `candump -l` file per phase (the car alone, the tester powering up,
gauges, datalog, codes, reset), with notes and timings in `session.json`; it refuses a
directory inside a git work tree. [`tools/classify_tester.py`](../tools/classify_tester.py)
then reassembles ISO-TP on the diagnostic IDs and says per phase whether the tester spoke
SSM over CAN, OBD-II or UDS, the SSM ECU ID, the addresses read, the request rate and
latency, and the IDs new relative to the baseline. A VIN is never printed.

```
python3 tools/sniff_session.py --list
python3 tools/sniff_session.py --out ~/obduck-captures/ap-session-1
python3 tools/classify_tester.py ~/obduck-captures/ap-session-1
```

## What this does not satisfy

Step 1's exit asks for the `TX_ENABLE` gate verified on a scope before the board touches the
car. That gate is not fitted. This build never routes TWAI TX to the pin and holds it
recessive, which is firmware defence in depth, not invariant 5's hardware gate. Firmware a bug
has taken over could still drive the pin. The gate closes that, and it is still required
before mode 1 or 2 exists.

The cross-check against a reference USB-CAN adapter is also still open; none is on the bench.
