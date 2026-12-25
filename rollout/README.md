# Rollout plans

This directory turns the long-term architecture into deliberately small delivery stages.
The numbered design documents describe possibilities and constraints; the files here define
what is actually built in each release.

MVP/V1/V2 are delivery stages, not synonyms for `PROJECT.md`'s capability phases. “Deferred”
here means absent from that release. CAN-FD hardware, a public trust profile, on-demand
Wi-Fi/IP, a wired fallback, a TPMS service tool, or a standalone B remain conditional end-system options
unless an architectural decision explicitly rejects them.

## Agreed direction

- The first and primary reference vehicle is a **2014 Subaru WRX STI** on classic CAN. CAN FD
  is not required. Its DBC, diagnostic requests, fingerprints, and polling constraints are a
  versioned `VehicleProfile` input—not conditions compiled into the common firmware.
- **MVP has three device types:** A (the Hub), C (the Gauge), and a receive-only B (the
  Bridge) that serves the Hub's telemetry to the Console over USB (D-069).
- Every display receives telemetry directly over **ESP-NOW**. There is no display CAN bus,
  head display, relay, or POS wire.
- The only gauge wiring is power and ground. Prototype power distribution is allowed to be
  inelegant; the automotive harness is a V1 deliverable.
- The laptop connects directly to device A over **USB** in MVP, or receives the Hub's
  telemetry through the receive-only Bridge. There is no Wi-Fi network,
  SoftAP, or IP path; ESP-NOW still uses the 2.4 GHz Wi-Fi radio.
- Device B uses the same ESP32-S3-MINI Nano S3-N16R8 development board as the MVP A
  prototype. It is not an authority and has no CAN hardware. In MVP it only receives; V1
  makes it the courier for commands, logs, layouts and wireless provisioning.
- Logging is **explicitly started and stopped by the Console** in MVP/V1. A Gauge and ordinary
  Bridge cannot control it. There is no automatic or always-on log. MVP records selected
  decoded signals; raw CAN remains a development capture path through the USB CAN interface.
- A provisioned Hub **starts RT automatically on a normal boot**, so Gauges do not need the
  Console or Bridge at runtime. Console `SetStreaming` is a current-boot override; logging
  and CAN transmit mode never auto-enable with RT.
- The Console project is the provisioning source of truth. The initial Console is an
  Electron desktop app. MVP devices are connected over
  USB. In V1, C may omit exposed USB and join wirelessly through B with a displayed one-time
  code and an end-to-end PAKE; A retains USB-C.
- Provisioning is symmetric for MVP/V1: independent pair roots (for application keys and
  native ESP-NOW LMKs), one application-level broadcast key, an Electron-to-A project
  administration key, and a unique Electron-to-C management root for secret repair/config
  patches. B sees only end-to-end encrypted administrator envelopes and cannot inspect or
  authorize a roster change. Certificates, CRLs, Noise, and address leases are deferred
  until a real multi-owner or third-party-device requirement exists.
- RT uses the **fixed layout** and commands use **nanopb** (D-066). The standalone two-node
  protocol bench in [`PROTOCOL-BENCH.md`](PROTOCOL-BENCH.md) measures that stack; its
  second board is test equipment during the bench and runs the receive-only Bridge afterwards.
- The radio link uses ESP-IDF's `esp_now` API directly. The `espressif/esp-now` component was
  evaluated and not adopted (D-073).
  V1 wireless provisioning uses ESP-NOW as a custom transport, with ESP-IDF's SRP6a inside an
  OBDuck bootstrap frame (D-096); it does not introduce SoftAP, Bluetooth, or an IP network.
- The TPMS service tool is out of scope until explicitly reintroduced.

## Releases

| Stage | Outcome | Plans |
|---|---|---|
| **Protocol bench** | Measure and validate the ESP-NOW/crypto transport with the selected RT layout on two S3-N16R8 boards before product features depend on it | [`PROTOCOL-BENCH.md`](PROTOCOL-BENCH.md) |
| **MVP** | One complete loop on the 2014 STI: the Electron Console creates and provisions the project, displays live data, controls Hub runtime/logging over USB, and retrieves an explicitly requested log while multiple Gauges render the Hub's ESP-NOW telemetry | [`MVP.md`](MVP.md) — scope and acceptance<br/>[`MVP-PLAN.md`](MVP-PLAN.md) — ordered execution<br/>[`MVP_diagrams.md`](MVP_diagrams.md) — topology and interaction diagrams |
| **V1** | Durable in-car classic-CAN product: automotive device-A hardware, device B as the full courier, reliable display-asset delivery, update/recovery, polished provisioning and display UX | [`V1.md`](V1.md) |
| **V2** | Optional expansion: physically armed ECU read/write and CAN-FD hardware, only after an exact target requires them | [`V2.md`](V2.md) |

## Scope rule

A feature moves into an earlier stage only when it is required to prove that stage's outcome.
“Useful later,” “cheap to add,” and “the abstraction can support it” are not enough.

## Decisions still needed

This list states the questions. [`MVP-PLAN.md`](MVP-PLAN.md) § *Open decisions and who closes
them* owns the schedule: which work package closes each one, and what evidence closes it.

1. Which initial signals are available passively on the 2014 STI, and which require active
   OBD/SSM/UDS requests?
2. Where the MVP log is stored: an SD breakout on A is the working assumption; confirm after
   the device-A pin and power prototype.
3. Which fixed ESP-NOW channel performs best in the installed car.
4. Whether the selected RT stack meets the bench's timing, memory and RF gates (the encoding
   itself is closed by D-066).
5. How the prototype displays are powered. V1 will use a fused two-wire vehicle-power harness
   with conversion local to each gauge.
