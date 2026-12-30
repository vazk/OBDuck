# `fw_bridge` — Bridge firmware (device B)

Thin ESP-IDF application for the **Bridge**. See D-042 and D-043 for the naming.

**MVP target: the receive-only Bridge, step 4b of
[`../rollout/MVP-PLAN.md`](../rollout/MVP-PLAN.md) (D-069).** It receives the Hub's
group-authenticated RT broadcast, decodes it against its provisioned dictionary, and serves it
to the Console over USB as `SubscribeTelemetry` and `TelemetryEvent`, the messages the Hub
serves over direct USB. It transmits nothing on the radio. It relays no command, log,
configuration or object, provisions no other device, and holds no pair root, roster or
`project_admin_key`.

The V1 Bridge — command, log and object relay, and wireless provisioning — is deferred, not
rejected, and extends this one ([`../rollout/V1.md`](../rollout/V1.md)). In V1 this target may
relay an end-to-end authenticated Console command, but its ordinary Bridge credential cannot
originate one. A later standalone Controller is a separate role with an explicit credential
and permission grant.

---

## What this build does

- **Provisioned over USB like a Gauge**, through the transaction in
  [`../docs/17-mvp-usb-protocol.md`](../docs/17-mvp-usb-protocol.md). Its bundle carries only
  the common fields: format, project ID and revision, its own stable ID, role and hardware,
  the channel, the broadcast key and the canonical dictionary. The Hub's roster does not list
  it. Its hardware string is `obduck-bridge-mvp`.
- **Receives on the bundle's channel** with `link_espnow`'s `EspNowReceiveLink`: Wi-Fi station
  mode, never associated and never scanning, power save off. `radio_session` authenticates
  every frame under the provisioned broadcast key, refuses replays and decodes the body.
- **Binds its dictionary to the Hub's.** Nothing is shown until the Hub's
  group-authenticated `ProjectBeacon` names the SHA-256 of the Bridge's own dictionary. A
  beacon naming another dictionary shows nothing and reports a configuration fault
  (invariant 1). See *The dictionary binding* below.
- **Tracks freshness per acquisition group**, with the same `SignalSnapshot` a Gauge renders
  by. A signal is sent with a value only while its group's age is within that signal's
  `max_age_ms`; otherwise it is sent invalid, with no value. If no RT frame arrives for
  500 ms, everything is stale at once (step 4b's exit: a switched-off Hub shows no data
  within 500 ms).
- **Carries the Hub's clock unchanged.** `TelemetryEvent.monotonic_us` is the newest frame's
  `t_us`, the Hub's time since its boot. Each group's `age_ms` is the Hub's: the age it
  reported, plus the time between the frame that carried it and the newest frame, both on the
  Hub's clock. The Bridge's own clock decides staleness only. A frame older than the newest
  from the same Hub boot is dropped; a Hub restart (a new epoch) forgets everything it said.
- **Serves** `Hello`, `GetStatus` for its own state, the provisioning transaction and the
  telemetry subscription on the S3's built-in USB-Serial-JTAG port (D-070). `GetStatus`
  reports `streaming` while the Hub's RT is arriving under the bound dictionary and
  `configuration_fault` when the Hub's beacon names another dictionary.
- **Refuses `ExecuteCommand`** (`UNSUPPORTED`, detail `HUB_ONLY`), as it refuses every other
  Hub-only type but the telemetry subscription. Nothing reaches the Hub.

### No radio send path

The link is `EspNowReceiveLink`, which has no transmit path: its `send()` refuses and counts,
and its translation unit never calls `esp_now_send`. The radio session's nonce sequencer is
never started, so a send that reached it would be refused before a nonce was spent. The Bridge
has no epoch, because it protects nothing. `make firmware-build` checks the linked image and
fails if `esp_now_send`, `esp_wifi_80211_tx`, `esp_now_add_peer`, `esp_wifi_scan_start` or
`esp_wifi_connect` is in it.

### The dictionary binding

[`../docs/14-wire-format.md`](../docs/14-wire-format.md) binds the 1-byte `dict_id` an RT frame
carries to the full dictionary hash in the authenticated `JoinAccept`. MVP has no join yet,
and a receive-only Bridge never joins: it has no pairwise relationship. So the Hub uses one
fixed `dict_id` (1), and the Bridge binds it to the hash in the Hub's `ProjectBeacon`, which is
group-authenticated exactly as RT is. That is the protocol bench's arrangement. It gives the
Bridge nothing a broadcast-key holder could not forge anyway, which is why RT is advisory
(invariant 12). The Bridge compares the beacon's dictionary hash, and not its project revision:
whether revisions must match between devices is an open question, and nothing here depends on
it.

## Layout

```
CMakeLists.txt          ESP-IDF project; points EXTRA_COMPONENT_DIRS at ../lib_firmware/components
partitions.csv          the Hub's table, offset for offset: the factory app and prov_a, prov_b, prov_stage
sdkconfig.defaults      applied on first configure; sdkconfig itself is generated and ignored
sdkconfig.diagnostics   overlay for the diagnostics build (below)
main/
  bridge_main.cpp       app_main: product stack, radio, telemetry and status tasks, and nothing else
  bridge_usb.cpp        the built-in USB-Serial-JTAG port for the product protocol
  Kconfig.projbuild     which the built-in port carries: the product protocol or the log
```

`set(COMPONENTS main crypto)` limits the build to `main` and its dependency closure. No
send-side component is in it: not `rt_publisher`, not `epoch_store`.

## Where the host/device split falls

Every rule is in a host-tested component:
[`bridge_rx`](../lib_firmware/components/bridge_rx) (binding, freshness, the
`TelemetryEvent`), `radio_session`, `gauge_ui`'s dictionary and snapshot, and `usb_protocol`'s
dispatcher. `bridge_rx`'s tests drive the Hub's real publisher into it over `link_loopback`,
with loss, duplication, corruption, reordering, a held group, a switched-off Hub, a restarted
Hub, a foreign key and a mismatched dictionary. `provision_device_sim --role bridge` runs the
same receiver behind a pseudo-terminal, hearing a simulated Hub in-process, and
`app_console/src/provisioning/provision_e2e.test.ts` provisions it and runs `watch` against it.
What is here is the device glue: the radio, the USB port, two tasks and a lock.

## Build

```
make firmware-build
```

from the repository root, with ESP-IDF sourced. To build only this application:

```
. ~/esp/esp-idf-v5.5.5/export.sh && rm -f build/fw_bridge/sdkconfig && idf.py -C fw_bridge -B build/fw_bridge -DSDKCONFIG=$PWD/build/fw_bridge/sdkconfig -DIDF_TARGET=esp32s3 build
```

Use the `esp-idf-v5.5.5` checkout. The command deletes `build/fw_bridge/sdkconfig` first,
because an `sdkconfig` left by an earlier configure silently wins over every later change to
`sdkconfig.defaults`; `make firmware-build` does the same. The image is about 800 kB of the 1 MB
factory partition.

`sdkconfig.defaults` sets `CONFIG_ESP_WIFI_ESPNOW_MAX_ENCRYPT_NUM` to 9, for the V1 Bridge's
pairwise links to the Hub and eight Gauges (V1-B1). ESP-IDF 5.5.5's default is 7. This build
installs no peer yet, and `bridge_main.cpp` refuses to compile with fewer encrypted peers than
`radio_session`'s peer table holds.

## Bring-up

Nothing below has been seen on a board yet. The board is the second ESP32-S3-MINI Nano
S3-N16R8 of D-037 (MVP-PLAN.md's hardware list). Nothing in this firmware is specific to it -
it uses the built-in USB port and the radio, no other pin - so it also runs on the Waveshare
Gauge board.

### 1. Flash

The built-in USB-Serial-JTAG port stays in place (D-070), so flashing needs no buttons. The
Bridge is the same board as the Hub, so name it by MAC. `flash_board.py` lists the boards
present when the MAC is wrong, and `python -m esptool --port /dev/cu.usbmodemXXXX read_mac`
reads it:

```
. ~/esp/esp-idf-v5.5.5/export.sh && python tools/flash_board.py build/fw_bridge --mac <bridge-mac>
```

Whatever the board runs now - the bench, `fw_hub`, `fw_gauge` or this - the script finds its
way into the bootloader. The bench never writes the `prov_*` partitions, so a board that held
a configuration keeps it.

For bring-up with the log on the USB port, build the **diagnostics** variant. It receives,
decodes and logs exactly as the default build does, but the product protocol is unreachable,
so it can be neither provisioned nor watched:

```
. ~/esp/esp-idf-v5.5.5/export.sh && rm -f build/fw_bridge_log/sdkconfig && idf.py -C fw_bridge -B build/fw_bridge_log -DSDKCONFIG=$PWD/build/fw_bridge_log/sdkconfig "-DSDKCONFIG_DEFAULTS=$PWD/fw_bridge/sdkconfig.defaults;$PWD/fw_bridge/sdkconfig.diagnostics" -DIDF_TARGET=esp32s3 build
```

and flash `build/fw_bridge_log` the same way. Read it with
`python -m serial.tools.miniterm /dev/cu.usbmodemXXXX 115200`. In the default build the log
goes to UART0 (GPIO43 TX, GPIO44 RX).

### 2. Provision

With the default build flashed, one command, in the same bench project as the Hub (see
[`../fw_hub/README.md`](../fw_hub/README.md#provisioning) for `init` and the Console build):

```
node app_console/dist/provisioning/provision_cli.js provision --project ~/.obduck/bench --role bridge --name bridge-1 --port /dev/cu.usbmodemXXXX
```

A Bridge is not in the Hub's roster, so adding one does not bump the project revision and the
Hub needs no re-provisioning. The Bridge is provisioned at the project's current revision.

### 3. Watch

With the Hub provisioned in the same project and running, and no cable from the laptop to the
Hub:

```
node app_console/dist/provisioning/provision_cli.js watch --port /dev/cu.usbmodemXXXX
```

`watch` names the committed dictionary's SHA-256 in its subscription, so a Bridge holding
another dictionary refuses (pass the project's with `--dictionary`). `--hz` sets the rate,
5 by default, and `--seconds` stops it.

### 4. What you should see

| Check | You should see | If you do not |
|---|---|---|
| The Bridge hears the Hub | `watch` prints `status: streaming=yes configuration_fault=no`, then `dictionary obduck_mvp <sha256>` and one line per event: `hub t=... s  passive_engine age N ms: engine_rpm ... rpm, ...` | `streaming=no`: check the Hub is provisioned and publishing (its status line says `radio: publishing`), and that both are on the same project and channel. The diagnostics build's status line counts beacons, frames and refusals by reason |
| The Hub's clock | `hub t=` is the Hub's uptime, not the Bridge's; ages are a few milliseconds | `t` restarting near zero means the Hub restarted |
| A held group | Every 30 s the Hub's simulated source holds the last group for 10 s: `polled_obd STALE (age ... ms)` with `--` for its members, while `passive_engine` and `passive_vehicle` keep updating in the same line | A number under a stale group is an invariant 2 failure: stop and report it. All groups stopping proves nothing about per-group freshness |
| The Hub switched off | Within 500 ms every group is `STALE` and every signal `--`; `GetStatus` says `streaming=no` | Values persisting is an invariant 2 failure |
| Another dictionary | A Bridge provisioned with a dictionary other than the Hub's shows no values, and `GetStatus` says `configuration_fault=yes` | Values shown under a mismatched dictionary is an invariant 1 failure |
| `ExecuteCommand` refused | The dispatcher answers `UNSUPPORTED`, detail `HUB_ONLY`, and the Hub's state does not change. No tool sends it yet; the host test is `a_bridge_refuses_execute_command_and_changes_nothing` | |
| No transmission | The diagnostics status line's `sends refused` stays 0, and the build check finds no transmit symbol | |

## What this does not prove

Compiling proves the code compiles, and the host tests prove the rules on a laptop. **No board
has run this.** Not observed: ESP-NOW reception on the board, the Hub's frames arriving at the
Bridge, real loss and RSSI at bench distance, the USB-Serial-JTAG port carrying telemetry
events at the granted rate, provisioning through the board's port, and whether Wi-Fi in
station mode with no association and no scan sends anything of its own on this chip, which
only a sniffer can show.
