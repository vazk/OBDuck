# Feasibility assessment and risk register

## Verdict

**Phase 1 is clearly feasible** on ESP32-S3. The current 2014 STI MVP/V1 uses classic CAN,
so CAN FD and legacy non-CAN interfaces are not blockers for those releases; a later target
may require a separate A hardware/driver variant (R-01). Nothing in phase 1 is close to the
limits of the silicon—
the telemetry rates you describe are ~1% of what the links can carry. The hard parts
are not throughput; they are **role/provisioning ceremony design**, **key management**,
and **build/release management across three current firmware targets plus optional future
service tools**.

**Phase 2 (ECU flashing) is feasible as an engineering exercise but is the highest-risk
part of the project** for reasons that are mostly *not* about the ESP32 (see R-02, R-03).
The transport is easy. Getting a modern ECU to accept a write is the actual problem, and
it is car-specific.

### Rough effort shape

| Area | Difficulty | Notes |
|---|---|---|
| CAN read + OBD-II PIDs (device A) | Low | Well-trodden; ESP-IDF TWAI driver + ISO-TP |
| Conditional legacy vehicle interface | High / vehicle-specific | K-line, J1850, or OEM electrical layer and protocol driver; a profile alone is insufficient |
| USB bridge to laptop (V1 device B) | Low | S3 native USB-CDC, driverless on win/mac/linux |
| AMOLED gauges (device C) | Medium | LVGL 9 + QSPI panel; framerate needs care, see R-08 |
| ESP-NOW telemetry fan-out | Low-Medium | Broadcast + app-layer AEAD; unicast peer budget affects `ctl`, not RT fan-out |
| Reliable bulk transfer over ESP-NOW | Medium | You write a mini-transport; ~800 LOC |
| Conditional wired display fallback | Medium | Build only if installed RF measurements justify it |
| Secure provisioning | Medium-High | Easy to get *nearly* right and be insecure |
| ECU flashing (phase 2) | High / car-specific | Security access, checksums, SGW, recovery |
| Optional TPMS service tool D | Medium-High | Per-sensor RF decoding plus vehicle-specific ECU registration; not in current rollout |

---

The risk register covers the hardware family. Release containment matters: a risk can be
absent from MVP/V1 while remaining open for a conditional end-system variant.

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

**Current disposition (D-035):** contain rather than universalize this risk. MVP/V1 uses
internal TWAI on the named classic-CAN STI. Add MCP2518FD (or a selected equivalent) and an
appropriate automotive transceiver in a separate A variant only when a named target needs
CAN FD or a second bus. CAN-FD compatibility remains a hardware-variant risk; it is not a
reason to burden the classic-CAN board from revision 1.

Older non-CAN vehicles are a separate variant of the same risk. ISO 9141/KWP over K-line,
SAE J1850, and OEM interfaces require their own physical transceiver and acquisition driver.
Once implemented, a `VehicleProfile` can select and configure that engine; it cannot make the
classic-CAN board electrically compatible. SLCAN also remains specific to CAN variants.

### R-02 — Writing to a live vehicle bus is genuinely hazardous. **HIGH**

This is a legitimate hobbyist/tuning domain and plenty of open-source prior art exists
(VW_Flash, SavvyCAN, OpenVehicleDiag). But be clear-eyed:

- A botched ECU flash bricks a unit that may be immobilizer-paired to the car. Recovery
  can mean bench-flashing via boot mode, or a dealer.
- Bus flooding or a stuck-dominant transceiver can take down modules while driving.
- Emissions-related ECU modification is regulated in most jurisdictions (US EPA/CARB,
  EU type approval). That is your call to make, but it should be a deliberate one.

**Mitigations to build into the design, not bolt on later:**
- A hardware **`TX_ENABLE`** gate makes device A electrically unable to transmit until
  enabled. ECU programming separately requires a fresh OFF-to-ON transition of the guarded
  `PROGRAM_ENABLE` switch; that switch is firmware-sensed operator consent, not a substitute
  for the ECU-image signature. Read-only is the default power-on state.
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

This is a **which car?** question, not a technology question. The 2014 STI closes it for the
current rollout. Every later vehicle/ECU must reopen this gate before its hardware or write
support enters scope.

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

> **V1 mitigation candidate:** use a wake-capable automotive transceiver/power design;
> TCAN1043-Q1's INH output can gate the buck so only the transceiver remains powered. This
> must be validated on the V1 classic-CAN board rather than assumed from a part number.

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

> **Contained for V1:** broadcast telemetry needs one broadcast peer, while A and B are each
> tested for the maximum nine encrypted unicast peers in the planned eight-display fleet.
> The ceiling is not “removed” for every future topology: a larger fleet or public trust
> profile must revisit peer churn, addressed broadcast, or another link strategy.

### R-06 — The transport you actually need doesn't exist off the shelf (quite). **MEDIUM**

Espressif's `espressif/esp-now` component gets you a long way — ECDH + AES128-CCM security,
group provisioning, and multi-device OTA over ESP-NOW. It is the right thing to read and
probably the right thing to start from. But it is built around *its* device model
(initiator/responder, Wi-Fi provisioning), not around *your* pub/sub telemetry + reliable
control channel. Expect to either extend it or lift its crypto and write your own session
layer. Budget for that honestly rather than assuming a drop-in.

### R-07 — Multiple firmware images multiply your release surface. **MEDIUM**

The current rollout has A, B, and C firmware; optional service tools such as D add more later.
Each adds an OTA stream, sdkconfig, and compatibility combinations once the protocol
evolves. Strong recommendations:
- **One repo, one component tree, thin per-role firmware directories.** Everything shared
  (link layer, crypto, codecs, signal dictionary) lives in `lib_firmware/`; the apps are
  `fw_hub/`, `fw_bridge/`, `fw_gauge/`, and the conditional `fw_tpms_tool/`.
- **Protocol version negotiation from day one**, with a hard rule that device A tells
  everyone the schema hash and no device renders data from an unknown schema.
- A **single source-of-truth schema file** (see [`12-system-overview.md`](12-system-overview.md) §6) that generates C headers
  *and* TypeScript for the Console. Hand-maintained parallel definitions will drift.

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

### R-09 — Direct ESP-NOW may still need a measured wired fallback. **LOW-MEDIUM**

Every C directly receives the same ESP-NOW broadcast in MVP/V1 and the planned topology.
This removes the data harness and avoids a head-node failure. The risk is installed-car RF,
not throughput, so measure with all 2–8 displays in their real positions.

If antenna/channel work cannot meet the stale-data target, a **multi-drop CAN display bus**
is the conditional fallback behind the same link abstraction. It is not scheduled merely as
insurance. See [`archive/06-daisy-chain.md`](archive/06-daisy-chain.md).

### R-10 — CAN termination on off-the-shelf breakout boards. **LOW (but bites everyone)**

Almost every cheap ESP32 CAN breakout ships a fixed 120 Ω termination resistor. A vehicle
bus is already terminated at both ends; adding a third resistor loads the bus and can
cause intermittent, maddening errors. **Remove or jumper the resistor on any dongle that
plugs into a car.** Keep it switchable for bench work.

### R-11 — Optional TPMS service tool D spans RF decoding and ECU registration. **MEDIUM**

Reading TPMS IDs is achievable—315 MHz (North America) / 433 MHz (Europe), FSK/ASK, and
`rtl_433` has decoders for many sensor families you can port. Passive capture depends on the
sensor transmitting; reliable per-wheel identification may need a 125 kHz LF trigger. The
separate vehicle-specific risk is registering confirmed IDs in the ECU through A's guarded
diagnostic path. D reports observations but receives no raw-CAN or ECU-write permission.
This does not block any current rollout or ECU phase; reassess only if the tool is proposed.

---

## What is *not* a risk

For calibration, these are the things that sound hard and aren't:

- **Telemetry bandwidth.** 40 signals × 4 B × 60 Hz = 9.6 kB/s ≈ 77 kbit/s. ESP-NOW does
  several hundred kbit/s comfortably; a 2 Mbit/s UART chain link carries this with 95%
  idle time. You have two orders of magnitude of headroom.
- **Conditional wired-link latency.** A 160-byte frame at 2 Mbit/s is 0.8 ms on the wire;
  latency is not the reason to build the fallback.
- **USB to the laptop.** ESP32-S3 native USB CDC-ACM is driverless on Windows 10+, macOS
  and Linux, and comfortably carries a full 500 kbit/s CAN bus at 100% load.
- **CPU.** Even decoding every frame on a busy bus, you will be idle most of the time on
  a 240 MHz dual-core.
