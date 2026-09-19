# Feasibility assessment and risk register

## Verdict

**Phase 1 is clearly feasible** on ESP32-S3, with one caveat that may force a hardware
change (CAN-FD, see R-01). Nothing in phase 1 is close to the limits of the silicon —
the telemetry rates you describe are ~1% of what the links can carry. The hard parts
are not throughput; they are **role/provisioning ceremony design**, **key management**,
and **build/release management across four firmware targets**.

**Phase 2 (ECU flashing) is feasible as an engineering exercise but is the highest-risk
part of the project** for reasons that are mostly *not* about the ESP32 (see R-02, R-03).
The transport is easy. Getting a modern ECU to accept a write is the actual problem, and
it is car-specific.

### Rough effort shape

| Area | Difficulty | Notes |
|---|---|---|
| CAN read + OBD-II PIDs (device A) | Low | Well-trodden; ESP-IDF TWAI driver + ISO-TP |
| USB bridge to laptop (device B) | Low | S3 native USB-CDC, driverless on win/mac/linux |
| AMOLED gauges (device C) | Medium | LVGL 9 + QSPI panel; framerate needs care, see R-08 |
| ESP-NOW telemetry fan-out | Low-Medium | Broadcast + app-layer AEAD; 20-peer ceiling |
| Reliable bulk transfer over ESP-NOW | Medium | You write a mini-transport; ~800 LOC |
| Daisy-chain + role autodiscovery | Medium | Design problem more than a code problem |
| Secure provisioning | Medium-High | Easy to get *nearly* right and be insecure |
| ECU flashing (phase 2) | High / car-specific | Security access, checksums, SGW, recovery |
| TPMS 433/315 MHz (phase 2, device D) | Medium-High | Per-manufacturer protocols, mostly undocumented |

---

> **Decisions since this was written are in [`00-decisions.md`](00-decisions.md).**
> D-001/D-002 close out R-01; D-002 substantially mitigates R-04; D-003 raises the stakes
> on R-02/R-03; D-004 resolves R-09 in favour of a multi-drop bus.

## Risk register

### R-01 — ESP32-S3 has no CAN-FD. This may be a blocker depending on the car. **HIGH**

The ESP32-S3 has exactly **one TWAI controller**, it is classic CAN 2.0A/B only, and
Espressif is explicit that it *"will interpret [FD frames] as errors"*. On a bus carrying
CAN-FD traffic, a classic controller does not merely ignore FD frames — it can generate
error frames and disturb the bus. That is not acceptable in a car.

Many 2020+ vehicles run CAN-FD on at least some segments, and diagnostics increasingly
moved to CAN-FD or DoIP (UDS over Ethernet). Options:

- **Stay classic CAN.** Fine for most pre-2020 vehicles and for the 500 kbit/s ISO 15765-4
  diagnostic CAN that the OBD-II port exposes on many cars.
- **Add MCP2518FD over SPI** (~$3). Classic + FD in one part, mature Arduino/IDF drivers
  exist. This is the low-regret option: it costs one SPI bus and three GPIOs and removes
  the risk entirely. It also frees the internal TWAI for a *second* bus if you ever want
  to sniff a non-diagnostic segment.
- **Move device A to ESP32-P4** if you also need DoIP — the P4 has an Ethernet MAC and
  TWAI with FD. But the P4 has no radio (needs a companion ESP32-C6 over SDIO for
  Wi-Fi/ESP-NOW), which materially complicates device A.

**Recommendation: design device A with MCP2518FD from the start**, and treat the internal
TWAI as a spare/second channel. Cheap insurance.

> **RESOLVED (D-001/D-002).** Target vehicles are pre-2015 and 2015–2020, possibly newer.
> Device A ships with MCP2518FD + TCAN1043-Q1 from revision 1. Risk closed.

### R-02 — Writing to a live vehicle bus is genuinely hazardous. **HIGH**

This is a legitimate hobbyist/tuning domain and plenty of open-source prior art exists
(VW_Flash, SavvyCAN, OpenVehicleDiag). But be clear-eyed:

- A botched ECU flash bricks a unit that may be immobilizer-paired to the car. Recovery
  can mean bench-flashing via boot mode, or a dealer.
- Bus flooding or a stuck-dominant transceiver can take down modules while driving.
- Emissions-related ECU modification is regulated in most jurisdictions (US EPA/CARB,
  EU type approval). That is your call to make, but it should be a deliberate one.

**Mitigations to build into the design, not bolt on later:**
- A hardware **write-enable**: device A refuses to transmit anything until a physical
  jumper/button is asserted. Read-only is the default power-on state.
- **Vehicle-speed and engine-state interlock**: no UDS programming session unless the
  vehicle reports stationary/ignition-on-engine-off.
- Develop against a **bench ECU** (junkyard unit + bench harness) before ever touching
  your own car. Budget for one.
- Every flash preceded by a **full read-back and archive** of the original image.

> **ELEVATED (D-003).** The phase-2 target is a **stock OEM ECU**, which is the worst case
> on this axis. The bench ECU is now a hard prerequisite, and the real blocker is obtaining
> the `SecurityAccess` seed/key algorithm and checksum routines — not the ESP32 side, which
> is comparatively trivial. Split phase 2 into **2a: read and archive** (safe, useful,
> exercises the whole transport) and **2b: write**. Ship 2a first.

### R-03 — Security gateways will block writes on many modern cars. **MEDIUM-HIGH**

FCA (Chrysler/Dodge/Jeep/RAM) has had an SGW between the OBD connector and the vehicle
buses since ~2017; VAG has SFD; BMW gates via certificate-based authentication. On these
cars the OBD port gives you read-only DTCs and nothing else without manufacturer-side
authentication. No amount of firmware cleverness gets around that legitimately.

This is a **which car?** question, not a technology question — see
[`08-open-questions.md`](08-open-questions.md) Q1, which D-021 elevates to the top blocking
question for the whole project.

### R-04 — Parasitic battery drain from a permanently-plugged OBD dongle. **MEDIUM**

The OBD-II connector is powered on pin 16 whether or not the ignition is on. A device
that idles at 30 mA will flatten a car battery over a long weekend. Real-world reference:
RejsaCAN-ESP32 measures ~3 mA in sleep at 14 V *plus* transceiver and buck idle draw.

Design implications:
- Pick a buck with low quiescent current and no always-on power LED. Avoid LDO-based
  reference designs (an AMS1117 alone burns ~5 mA doing nothing).
- Put the CAN transceiver in standby and wake on bus activity (transceivers with a
  wake-capable standby mode, or route RX to an RTC-capable GPIO for ext1 wakeup —
  ordinary UART/TWAI pins cannot wake from deep sleep).
- Add a low-voltage cutoff: below ~11.8 V for N minutes, latch off.
- Target: **< 1 mA** total in sleep. Measure it, don't estimate it.

> **MITIGATED (D-002).** TCAN1043-Q1's INH output gates the buck's enable pin, so the buck
> and the ESP32 are genuinely unpowered while the vehicle sleeps and a CAN wake-up pattern
> restarts them. Sleep draw becomes the transceiver's own, not the system's. Still measure it.

### R-05 — ESP-NOW ceilings you will hit. **MEDIUM**

Hard numbers from the ESP-IDF docs:
- Payload **250 B** (v1.0) / **1470 B** (v2.0, `ESP_NOW_MAX_DATA_LEN_V2`). v2 is newer
  and mixing v1/v2 peers needs care; design the wire format to fit in 250 B and treat
  larger frames as an optimisation.
- **20 total peers**, of which **at most 17 encrypted** (default 7, `CONFIG_ESP_WIFI_ESPNOW_MAX_ENCRYPT_NUM`).
- **Multicast/broadcast frames cannot be link-layer encrypted.** This is the big one: your
  "one publisher, many subscribers" telemetry model *requires* broadcast, so the built-in
  ESP-NOW crypto cannot protect it. You must do application-layer AEAD. See `05-security.md`.
- All devices must sit on the **same Wi-Fi channel**. If any device also associates to an
  AP, that AP dictates the channel and everyone must follow.

> **PEER CEILING RESOLVED (D-014).** The 20-peer / 17-encrypted limits apply only to the
> *send* path; broadcast needs one peer entry regardless of listener count, and receiving
> needs no peer entry at all. Addressed broadcast (a `dst` byte + receiver-side filtering)
> therefore removes the fleet-size ceiling. The payload and broadcast-encryption limits
> above still stand.

### R-06 — The transport you actually need doesn't exist off the shelf (quite). **MEDIUM**

Espressif's `espressif/esp-now` component gets you a long way — ECDH + AES128-CCM security,
group provisioning, and multi-device OTA over ESP-NOW. It is the right thing to read and
probably the right thing to start from. But it is built around *its* device model
(initiator/responder, Wi-Fi provisioning), not around *your* pub/sub telemetry + reliable
control channel. Expect to either extend it or lift its crypto and write your own session
layer. Budget for that honestly rather than assuming a drop-in.

### R-07 — Four firmware images multiply your release surface. **MEDIUM**

You said each device type gets its own firmware. That is fine, but it means four
independent OTA streams, four sdkconfigs, and a combinatorial compatibility matrix once
the protocol evolves. Strong recommendations:
- **One repo, one component tree, thin per-role app directories.** Everything shared
  (link layer, crypto, codecs, signal dictionary) lives in `firmware/components/`.
- **Protocol version negotiation from day one**, with a hard rule that device A tells
  everyone the schema hash and no device renders data from an unknown schema.
- A **single source-of-truth schema file** (see [`12-system-overview.md`](12-system-overview.md) §6) that generates C headers
  *and* TypeScript for the Electron app. Hand-maintained parallel definitions will drift.

### R-08 — AMOLED framerate, and burn-in. **MEDIUM**

466×466 at RGB565 is a **434 KB** framebuffer. That does not fit in internal SRAM, so
it lives in PSRAM and LVGL must run with DMA and (ideally) partial refresh. Full-screen
60 fps redraw is not realistic; 60 Hz *gauge needle* updates with partial refresh are.
Design the UI around small dirty regions from the start — it is very hard to retrofit.

Second, less obvious: **OLED burn-in is a real risk for a gauge cluster.** Static tick
marks, labels and a fixed background shown for hundreds of hours will ghost permanently.
Mitigations: global pixel-shift of a few pixels every few minutes, dimming of static
chrome, true-black backgrounds, and an idle/screensaver mode.

Also confirm the panel's temperature rating. A dash-mounted display in direct sun can
exceed a typical AMOLED's 70 °C spec, and cold-start at −20 °C is a different failure mode.

### R-09 — "Daisy chain" and "all on ESP-NOW" are competing designs. **LOW-MEDIUM**

You can wire the type-C devices, or you can just let every type-C device listen to the
same ESP-NOW broadcast. For ≤4 displays the radio-only design is strictly simpler and has
no cabling. The chain earns its keep only if you need >17 devices, deterministic latency,
or RF-quiet operation. See [`archive/06-daisy-chain.md`](archive/06-daisy-chain.md) — but note the
chain is still worth building because it gives you a wired fallback and a clean way to
auto-assign roles by position.

> **RESOLVED (D-004).** 2–8 displays distributed around the dash. That is past the point
> where a point-to-point UART chain is sensible (8-deep single point of failure, long
> single-ended runs next to ignition noise), so the wired path becomes a **multi-drop CAN
> bus**. The radio path stays as the fallback, behind the same link abstraction.

### R-10 — CAN termination on off-the-shelf breakout boards. **LOW (but bites everyone)**

Almost every cheap ESP32 CAN breakout ships a fixed 120 Ω termination resistor. A vehicle
bus is already terminated at both ends; adding a third resistor loads the bus and can
cause intermittent, maddening errors. **Remove or jumper the resistor on any dongle that
plugs into a car.** Keep it switchable for bench work.

### R-11 — TPMS (phase 2, device D) is a per-manufacturer reverse-engineering project. **MEDIUM**

Reading TPMS is achievable — 315 MHz (North America) / 433 MHz (Europe), FSK/ASK, and
rtl_433 has decoders for many sensor families you can port. *Programming* sensors is a
different animal: it usually needs a 125 kHz LF activation coil to wake the sensor, plus
proprietary per-brand programming protocols. Treat "read" and "program" as two separate
projects with very different risk.

---

## What is *not* a risk

For calibration, these are the things that sound hard and aren't:

- **Telemetry bandwidth.** 40 signals × 4 B × 60 Hz = 9.6 kB/s ≈ 77 kbit/s. ESP-NOW does
  several hundred kbit/s comfortably; a 2 Mbit/s UART chain link carries this with 95%
  idle time. You have two orders of magnitude of headroom.
- **Chain latency.** A 160-byte frame at 2 Mbit/s is 0.8 ms on the wire. Even with naive
  store-and-forward, a 5-device chain adds single-digit milliseconds.
- **USB to the laptop.** ESP32-S3 native USB CDC-ACM is driverless on Windows 10+, macOS
  and Linux, and comfortably carries a full 500 kbit/s CAN bus at 100% load.
- **CPU.** Even decoding every frame on a busy bus, you will be idle most of the time on
  a 240 MHz dual-core.
