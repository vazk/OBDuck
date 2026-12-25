# MVP — 2014 STI telemetry and gauges

Visual topology and interaction flows are in [`MVP_diagrams.md`](MVP_diagrams.md).

## Outcome

With the car stationary or on a supervised drive, device A reads the 2014 Subaru WRX STI's
classic CAN bus, publishes a configured set of signals over ESP-NOW, and at least three type-C
displays render live gauges. The Hub starts RT automatically; only the Console can override
streaming state or start, stop, and mark a log.
No laptop is required for the gauges to operate after provisioning. A receive-only Bridge on
the laptop shows the same live telemetry in the Console without a cable to the car.

This is a learning and validation build, not production automotive hardware.

## Topology

```text
                                      ESP-NOW broadcast
2014 STI CAN  <->  device A  -------------------------------->  display C1
                       |                                      ->  display C2
                       |                                      ->  display C3..N
                       |                                      ->  Bridge B -- USB -- Console
                       |
                       +-- USB -- Console (Electron)
                       +-- local commanded log (SD assumption)

Each display: power + ground only. No display data cable.
```

## Explicit non-goals

- No Bridge beyond receiving telemetry: no command, log, configuration or object relay through
  device B, and no wireless provisioning.
- No Wi-Fi network association, SoftAP, TCP, phone app, or cloud service. ESP-NOW's radio is
  still used.
- No display CAN bus, head display, POS enumeration, or wired fallback.
- No CAN FD, MCP2518FD, second CAN channel, TPMS, OTA, ECU flashing, or ROM editor.
- No wireless distribution of background images or other large display assets; USB
  provisioning may install the initial display bundle.
- No automatic logging and no product-grade long-term log analysis.
- No certificates, CRL, address leasing, Noise session, or public third-party join protocol.
- No custom PCB is required to declare MVP complete.

## Hardware

### Device A prototype

- **ESP32-S3-MINI Nano development board, S3-N16R8** (16 MB flash, 8 MB PSRAM).
- Internal TWAI controller, classic CAN only.
- SN65HVD230 transceiver for the prototype.
- No 120-ohm termination when attached to the already-terminated vehicle bus.
- Electrical TX-disable gate that forces TXD recessive, plus controller listen-only mode at
  boot.
- USB-C for provisioning, diagnostics, configuration, and the development CAN adapter.
- SDMMC SD breakout is the working local-log target; confirm it after the pin-budget spike.
- Power from a supervised prototype supply or USB. The SN65HVD230 prototype is not accepted
  as a permanently installed, always-powered OBD product.

The SN65HVD230 supports a low-current listen-only standby mode through its `R_S` pin, but it
does not provide the V1 automotive wake/power architecture. TCAN and qualified battery-front-
end work belong to V1.

### Display C prototype

- Waveshare ESP32-S3-Touch-AMOLED-1.43 prototype module with an **SH8601** or **CO5300** panel
  controller, identified at boot (D-071),
  and **FT3168** touch controller.
- Every display runs ESP-NOW directly.
- Every display has a stable project device ID and an individual pairwise CTL key for
  authenticated status, peer verification, and link maintenance.
- Layout is assigned by stable device ID. The app provides an `Identify display` action.
- No transceiver or chain connector.

### Device B prototype

- **ESP32-S3-MINI Nano development board, S3-N16R8**, the same board as the device A
  prototype and the protocol bench's second board, with no CAN transceiver or gate wiring.
- USB-C to the laptop: the Console product protocol and a development log.
- Receives the Hub's RT broadcast and serves the decoded telemetry to the Console. It
  transmits nothing on the radio and has no authority (D-069).
- Provisioned over USB with the project identity, channel, broadcast key and dictionary only.

## Vehicle scope

The sole target is the **2014 Subaru WRX STI**. Before generalising:

1. Capture the OBD CAN bus passively with a known-good adapter.
2. Identify bus rate, relevant frame IDs, signal cadence, and what is available without
   active requests.
3. Create the first `VehicleProfile` from a DBC plus a small diagnostic companion file.
4. Select a small initial signal set, suggested: RPM, vehicle speed, throttle, coolant,
   intake temperature, manifold pressure/boost, control module voltage, and one visible
   status bit.
5. Measure the diagnostic polling budget instead of assuming 20–60 Hz for every signal.

**Control module voltage, not battery voltage.** Standard OBD-II defines no battery-voltage
PID. The nearest is PID `0x42`, control module voltage — the ECU's own supply rail, which
tracks the battery loosely but sits downstream of wiring and load and diverges under cranking
and charging. The name is load-bearing rather than pedantic: invariant 7 makes slots
append-only and treats a change of meaning as a rename, so a hopeful `battery_voltage_v` that
later turns out to measure the ECU rail cannot be quietly corrected — repairing it means
tombstoning the slot permanently. An accurate name costs nothing today. If step 2's capture
finds a true battery voltage among the Subaru SSM parameters, it is added as a **new appended
slot**, which is cheap and needs no tombstone.

The resulting STI `VehicleProfile` is an input to the common acquisition pipeline, not a set
of STI constants spread through device-A firmware. Keep its DBC, diagnostic companion,
fingerprints, provenance, and replay captures together so later vehicle/ECU profiles can be
added to the same database and exercised by the same host tests.

Start passive-only. If the essential gauge signals are not broadcast by the car, add a small
allowlisted diagnostic poller as an explicit MVP substage. Do not expose a generic CAN transmit
command: enabling the poller remains a local USB operation and requires the physical TX-enable
gate.

SLCAN is useful for classic CAN development. If a later target needs CAN FD, choose an
FD-capable USB protocol then; classic LAWICEL SLCAN is not the CAN-FD transport plan.

## Electron project and USB provisioning

The Console owns one project document and an encrypted project-secret store.

```text
Project
  project_id
  vehicle_profile_id + content hash
  espnow_channel
  broadcast_app_key
  project_revision
  telemetry_plans[]
  devices[]
    stable_device_id
    factory_wifi_mac
    role
    pair_root_secret_ref
    permissions
    layout/config reference
```

### Wizard

1. Create a project and choose `2014 Subaru WRX STI`.
2. Generate the project identity, a reserved stable Hub ID, broadcast application key,
   ESP-NOW channel, and telemetry plan. The Hub ID exists before the physical Hub is
   connected so A/C directional keys can be derived while provisioning a Gauge.
3. Connect each display over USB:
   - read its factory MAC and assign a random stable device ID;
   - generate a unique 32-byte A-to-C pair root and derive separate directional application
     CTL keys plus the 16-byte native ESP-NOW LMK;
   - write project identity, broadcast key, its pair root, permissions, and layout;
   - add it to the project roster.
4. Connect the Hub last, bind the reserved Hub ID to its factory MAC, and write the complete
   roster and project configuration.
5. On later add/replace/remove operations, increment `project_revision` and update A plus the
   affected devices. “A last” is the normal wizard flow, not a protocol limitation.

The MVP keeps project secrets in the app's local protected store. Removing or replacing a
Gauge rotates the broadcast key, so every remaining device is provisioned again (D-086).
Portable encrypted backup, restore, and full revocation are V1 lifecycle features.

Gauges learn the Hub's candidate radio MAC from ESP-NOW receive metadata on the fixed
group-authenticated `ProjectBeacon`, then temporarily add it as an encrypted unicast peer
using the derived native LMK. They commit the binding only after pairwise `GetStatus` proves
possession of the A/C key. The Hub receives every Gauge MAC and pair root in its roster and
derives the same purpose-separated keys. Group authentication proves project membership,
not which enrolled device originated a packet; the pairwise proof closes that binding gap.

## ESP-NOW communication model

Keep two behaviours but use one protobuf toolchain:

| Traffic | ESP-NOW mode | Semantics |
|---|---|---|
| Telemetry | Broadcast plus application ChaCha20-Poly1305 under the project group key | Lossy, latest value wins, never retransmitted by the application |
| Gauge link/status | Pairwise application ChaCha20-Poly1305 plus native LMK-encrypted unicast | Non-mutating `GetStatus`, peer proof, reconciliation, bounded retry |
| Project/status beacons | Broadcast plus application ChaCha20-Poly1305 under the project group key | Fixed 1 Hz discovery/UI frames; advisory, no retry, continue while telemetry is stopped |

Native ESP-NOW does not encrypt multicast/broadcast frames, so the broadcast protection is an
application envelope, not an LMK feature. The broadcast key protects RT data from outsiders
but does not authenticate A against an enrolled malicious device. MVP accepts that limitation;
RT data is never an action command.

ESP-IDF allows 20 total peers and up to 17 encrypted peers, but the encrypted-peer default is
seven. Configure and test at least nine encrypted peers on A for eight displays plus future B;
do not assume the SDK default is sufficient.

### Commands

The **Console is the only MVP principal authorized to mutate Hub state**. It sends these
commands over the direct product USB protocol. A Gauge may use pairwise `GetStatus` to prove
the Hub peer and reconcile visible status, but its roster permissions contain no runtime or
logging control. The Hub radio dispatcher rejects every state-changing request from C even
when its pairwise key, project revision, and boot nonce are otherwise valid.

Every state-changing command carries `sender_id`, `request_id`, `project_revision`, the Hub's
current random 16-byte `boot_nonce`, and an explicit desired state. Commands are idempotent:
use `SetStreaming{enabled:true}`, never `ToggleStreaming`. The Hub rejects a stale boot nonce
before request-ID lookup and keeps a bounded result cache keyed by sender, boot nonce, and
request ID. This makes captured commands harmless after reboot and repeated delivery harmless
during a boot. `GetStatus` is the harmless bootstrap exception: it may use an all-zero unknown
nonce and returns the current value over pairwise authenticated CTL.

MVP Console command set:

- `GetStatus`
- `SetStreaming { enabled }`
- `SelectTelemetryPlan { plan_id }`
- `StartLog { plan_id, label }`
- `StopLog`
- `AddLogMarker { kind }`
- `GetLogStatus`

Device A returns `CommandResult { request_id, status, state_revision, detail }`. The Console
may retry the same `request_id`; A returns the recorded result without applying it twice.
`GetStatus` and the fixed low-rate `StatusBeacon` expose the current boot nonce. The transport
`epoch` is independent: it prevents sender AEAD nonce reuse, while `boot_nonce` identifies the
current command-target boot.

Displays are **not granted any Hub state-changing command**, including streaming, logging,
telemetry-plan, CAN-mode, or poller changes. CAN-mode changes remain local USB operations plus
the physical TX enable. ECU programming does not exist in MVP.

When telemetry is stopped, the Console USB command receiver, pairwise Gauge status responder,
and low-rate status beacon remain active.

After provisioning, a normal Hub boot validates the active profile, dictionary, and stored
telemetry plan, then starts RT automatically. `SetStreaming` is a current-boot override only;
it is not persisted. A restart returns to automatic RT startup, does not change the Hub's
separate CAN transmit mode, and never starts logging.

## RT encoding and the protocol bench

D-066 selects the fixed-layout RT body in
[`../docs/14-wire-format.md`](../docs/14-wire-format.md) and keeps nanopb for `ctl`. The
earlier plan to measure a nanopb RT candidate against a fixed fallback is closed: the fixed
layout was implemented and vector-pinned first, no nanopb RT message was ever written, and the
candidate sketched here carried one age per value where the frozen body carries one per
acquisition group, so the two were never comparable encodings of one model.

**A topic carries at most 16 slots (D-055).** The `present` bitmap is 16 bits, so a 16-signal
single-group frame is 105 bytes on the wire and three groups carrying the same signals are
113 bytes, both well inside the 250-byte ESP-NOW v1 ceiling.

The bench in [`PROTOCOL-BENCH.md`](PROTOCOL-BENCH.md) therefore measures the stack that
exists rather than choosing one. Its gates are:

- Full 16-slot RT body ≤ **180 bytes**, and the complete protected `esp_now_send()` payload
  ≤ **250 bytes**. The fixed layout meets both by construction; the gate stays as the ceiling
  any later change must respect.
- Encode and protect on A, and authenticate and decode on C, each ≤ **1 ms** at production
  clock settings, reported as p50, p95, p99 and maximum.
- No heap allocation in our code in steady state, and no fall in free heap over the run (D-092).
- The firmware codec passes the committed vectors and the two-board interoperability tests.
  The Console does not implement the ESP-NOW RT packet format.
- A protocol-major mismatch is refused before decoding; a higher minor is accepted (D-053).
- A 60 Hz stream plus pairwise status/echo traffic meets the RF acceptance tests below.

## Separate protocol bench

Run the nanopb and ESP-NOW decision as the standalone two-board step in
[`PROTOCOL-BENCH.md`](PROTOCOL-BENCH.md). One S3-N16R8 runs the device-A-side candidate; the
second, physically identical board is the future device-B hardware running test-peer firmware.
It is test equipment during the bench; afterwards the same board runs the receive-only Bridge.

## Official `espressif/esp-now` component spike

There are two official layers: ESP-IDF's small `esp_now` API and Espressif's higher-level
`espressif/esp-now` component. Pin and test an ESP-IDF/component pair; do not follow `*` or a
moving branch. Start with the IDF API and adopt higher-level modules only when they remove code
we would otherwise have to own. The evaluation below was made, and the component was not adopted
(D-073):

- application-data send/receive;
- encrypted unicast peer handling;
- security-key import or adaptation to USB-provisioned keys;
- application ChaCha20-Poly1305 for authenticated broadcast and pairwise CTL;
- nonce uniqueness and replay behaviour across reset, packet loss, and sequence wrap;
- ACK/retry helpers for pairwise CTL status and object traffic;
- time synchronization;
- OTA only as a V1 candidate.

Do not adopt its Wi-Fi provisioning flow. Check its changelog and security fixes before
pinning; releases through 2.5.1 had a published replay issue. Application `boot_nonce` and
request-ID checks remain required even when component security is enabled.

## Logging

In MVP the Console records the log (D-095): the Hub has no log storage. A recording begins only
when the operator starts it in the Console and ends when the operator stops it, on a storage
error, or when the Console closes. It is never started because the bus or engine became active,
and a Gauge cannot start, stop or mark one. The Console writes every `TelemetryEvent` it receives
from the Hub, or a Bridge, as it arrives, and flushes at least once a second. The Hub's own log
waits until the Hub has storage.

MVP records the decoded signal samples the Console received, with:

- project and schema content hashes;
- an embedded copy of the exact telemetry plan/dictionary;
- monotonic start time and any available wall-clock mapping;
- firmware versions;
- explicit markers and stop reason.

Raw CAN is not an always-on product log. Developers can capture raw traffic through the USB
CAN interface when discovering signals.

## RF validation: wireless displays versus a CAN chain

Test in the installed vehicle, engine running, with the intended number and physical
placement of displays, plus nearby phone/hotspot/Bluetooth traffic.

Acceptance targets:

- At 50 Hz, 99th-percentile telemetry inter-arrival <= 100 ms per display.
- No unexplained telemetry gap >= 500 ms during a 60-minute test.
- Pairwise `GetStatus` success or explicit failure within 500 ms under normal RF conditions.
- A disconnected/jammed display shows `NO DATA`; it never freezes its last value.
- Cold-start to the first valid gauge value is measured and reported.

If this fails, investigate antenna placement and channel choice first. A wired display bus
returns only after measurements show it is needed.

## Delivery order

The expanded implementation schedule is [`MVP-PLAN.md`](MVP-PLAN.md). Its foundations package
precedes step 1; its G1 radio wire-format/vector gate blocks step 4; and its G2 USB
firmware/TypeScript interoperability gate blocks step 6. Step 2 explicitly owns
`tools/gen_schema.py`, generated firmware/Console artifacts, the firmware host-vector runner,
and the shared USB test-harness foundation. These are prerequisites, not floating work to fit
between product milestones. Step 2's toolchain half is complete; its vehicle half runs after
step 4b (D-069).

1. Passive CAN capture from the STI over USB.
2. Vehicle profile, schema/code generator, firmware host-vector runner, Console USB-test
   foundation, and a host-side CAN replay fixture.
3. Display bring-up with simulated values.
4. Complete the separate two-board protocol bench and record its measurements.

   **4b.** A receive-only Bridge on the laptop shows the Hub's telemetry, simulated until step
   2, with no cable to the car.

5. A broadcasts one topic to one display, then three displays.
6. MVP Console: project management, USB provisioning, and decoded live telemetry.
7. Console-only commands and encrypted Gauge status reconciliation.
8. Explicit start/stop log and retrieval over direct USB.
9. In-car RF, stale-data, power-cycle, and bus-safety tests.

## MVP acceptance

- Three displays operate with only power wiring and show the configured STI signals.
- Adding a new signal/layout requires project reprovisioning but no display firmware rebuild.
- Device A powers up unable to transmit CAN and exposes its current CAN mode.
- Console streaming commands are idempotent and visibly acknowledged, and a Console recording
  starts and stops only on the operator's action.
- Gauges receive RT after a normal Hub power cycle without a Console or Bridge present;
  a previous current-boot streaming stop is not persisted.
- The system passes the RT size/performance gates and RF validation above.
- A lost radio stream produces a clear no-data display within 500 ms.
- With the Bridge on the laptop and no cable to the Hub, the Console shows the Hub's live
  telemetry with its dictionary identity, and a group the Bridge stops hearing shows no data
  within 500 ms.
- No Wi-Fi networking, Bridge relay, display data wire, CAN FD, TPMS, or ECU-write code is
  present.
