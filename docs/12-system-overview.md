# System overview

**Current state.** This document is rewritten in place when decisions change the design; it
contains no superseded content. History is in [`00-decisions.md`](00-decisions.md), and
[`14-wire-format.md`](14-wire-format.md) is normative for anything byte-level.

---

## 1. Component inventory

### Device A — Bridge *(in the car, under the dash)*

The only device with a vehicle CAN connection, the sole `rt` publisher, and the network
manager.

| Hardware | Software |
|---|---|
| ESP32-S3 (WROOM-1, 8 MB PSRAM) | `obd/` — MCP2518FD driver, ISO-TP, OBD-II PIDs, UDS |
| **MCP2518FD** CAN-FD controller (SPI2) | `sigdict/` — signal dictionary + RT frame encoder |
| **TCAN1043-Q1** transceiver (INH, WAKE) | `transport/` — publisher, `ctl` server |
| **OR gate on TXD** — hardware TX enable | `manager/` — roster, address leases, time base, CRL |
| Buck 12 V→5 V→3V3, **EN gated by INH** | `secure/` — Noise handshake, cert verification, group key |
| TVS + reverse-polarity FET on 12 V | `logger/` — run index, ring buffer, SDMMC writer |
| Internal TWAI + 2nd transceiver *(spare)* | `link_espnow/`, `link_usb/`, `link_wifi_tcp/` |
| microSD (SDMMC 4-bit), PCF85063 RTC + cell | |
| Holdup caps + 12 V brown-out sense | |
| USB-C — commissioning, SLCAN/GVRET, USB-MSC | |
| `TX_ENABLE`, `PROGRAM_ENABLE` inputs | |

### Device B — Host link *(at the laptop)*

**No CAN hardware.** A radio-to-USB tether and a certificate issuer.

| Hardware | Software |
|---|---|
| ESP32-S3 (bare module + USB-C) | `link_espnow/` — subscriber + `ctl` client |
| USB-C to laptop | `link_usb/` — TinyUSB CDC |
| *(phase 3: display, SD, battery)* | `hostproto/` — framing to the Electron app |
| | `secure/` — cert issuance on behalf of the owner key |

### Device C — Display *(2–8, around the dash)*

**Each display subscribes over ESP-NOW independently.** No wired bus, no head node, no
position discovery (D-022).

| Hardware | Software |
|---|---|
| Waveshare ESP32-S3-Touch-AMOLED-1.43 *(prototype module)* | `ui/` — LVGL 9 gauges, view set, asset cache |
| 466×466 AMOLED, **SH8601**, QSPI | `sigdict/` — dictionary + RT frame decoder |
| **FT3168** touch (I2C) | `link_espnow/` — subscriber |
| QMI8658 IMU, PCF85063 RTC, SD slot | |

### Device D — TPMS *(phase 2)*

**Reports to device A over pairwise `ctl`; A republishes.** Every additional `rt` publisher
is another device whose compromise produces believable forged telemetry, so there is exactly
one.

| Hardware | Software |
|---|---|
| ESP32-S3 | `tpms/` — decoders ported from `rtl_433` |
| CC1101 (315/433 MHz, SPI) | `link_espnow/` — `ctl` client |
| *(later: 125 kHz LF activation coil)* | |

### Laptop

| | |
|---|---|
| Electron app | Live telemetry, layout editor, device inventory, commissioning UI |
| SavvyCAN / `can-utils` / python-can | Third-party tools, via SLCAN/GVRET on **device A's** USB |
| Owner signing key | Issues membership certificates. Back it up offline. |
| ECU-image key | **Separate, more tightly held.** Phase 2 only, ideally on a hardware token. |

---

## 2. Hardware topology

```mermaid
flowchart TB
    subgraph VEH["VEHICLE"]
        OBD["OBD-II J1962<br/>pin 16 = +12V always live<br/>pins 6/14 = CAN H/L"]
    end

    subgraph DEVA["DEVICE A — Bridge"]
        PWRA["TVS + reverse-polarity FET<br/>Buck 12V to 3V3"]
        TCAN["TCAN1043-Q1<br/>CAN FD transceiver"]
        GATE["OR gate on TXD<br/>TX_ENABLE"]
        MCP["MCP2518FD<br/>CAN FD controller"]
        ESPA["ESP32-S3<br/>internal TWAI spare"]
        SD["microSD + RTC<br/>run logs"]
        USBA["USB-C"]
    end

    subgraph DEVB["DEVICE B — Host link"]
        ESPB["ESP32-S3<br/>no CAN hardware"]
        USBB["USB-C"]
    end

    LAP["LAPTOP<br/>Electron app<br/>owner key + ECU key"]

    subgraph DEVC["DEVICE C — Displays, 2 to 8"]
        C1["Display 1<br/>ESP32-S3 + SH8601 AMOLED"]
        C2["Display 2"]
        CN["Display N"]
    end

    subgraph DEVD["DEVICE D — TPMS, phase 2"]
        ESPD["ESP32-S3 + CC1101<br/>315 / 433 MHz"]
    end

    OBD -->|"+12V"| PWRA
    OBD <-->|"CAN H/L"| TCAN
    TCAN <--> MCP
    GATE -->|"holds TXD recessive<br/>when disabled"| TCAN
    MCP <-->|"SPI2"| ESPA
    MCP --> GATE
    ESPA --- SD
    TCAN -.->|"INH gates buck EN<br/>wake on CAN activity"| PWRA
    ESPA --- USBA

    ESPB --- USBB
    USBB <-->|"USB CDC"| LAP
    USBA -.->|"USB CDC - SLCAN / MSC<br/>commissioning, bulk log pull"| LAP

    ESPA <===>|"ESP-NOW"| ESPB
    ESPA ===>|"ESP-NOW broadcast"| C1
    ESPA ===>|"ESP-NOW broadcast"| C2
    ESPA ===>|"ESP-NOW broadcast"| CN
    ESPD <===>|"ESP-NOW ctl"| ESPA
```

**Three things the diagram is meant to make obvious:**

1. **All vehicle CAN is on device A.** Device B never touches a car bus.
2. **INH and the TXD gate are control paths, not data.** INH holds the buck off while the
   vehicle sleeps (the parasitic-drain fix). The OR gate holds TXD recessive so the node is
   electrically mute until `TX_ENABLE` is fitted.
3. **Displays are independent subscribers.** One broadcast reaches all of them; adding a
   display costs device A nothing.

---

## 3. Communication topology

```mermaid
flowchart LR
    A["DEVICE A<br/>manager + sole rt publisher<br/>addr 0x01"]
    B["DEVICE B<br/>addr 0x10"]
    C1["DISPLAY 1<br/>0x20"]
    C2["DISPLAY 2<br/>0x21"]
    CN["DISPLAY n<br/>0x2n"]
    D["DEVICE D<br/>0x40"]
    L["LAPTOP<br/>Electron"]

    A -->|"rt - one broadcast, all subscribers<br/>lossy, 20-60 Hz, group key AEAD"| C1
    A --> C2
    A --> CN
    A --> B
    A <-->|"ctl - unicast, Noise session, bounded ARQ"| B
    A <-->|"ctl"| C1
    D -->|"ctl - TPMS readings; A republishes"| A

    B <-->|"USB CDC + COBS"| L
    A -.->|"USB - SLCAN / GVRET / MSC"| L
    A -.->|"Wi-Fi SoftAP + TCP - on demand bulk"| L
```

### Two planes, opposite requirements

| | **`rt` — real-time** | **`ctl` — control** |
|---|---|---|
| Carries | Vehicle signals, republished TPMS | Dictionary, layouts, images, provisioning, firmware |
| Rate | 20–60 Hz, continuous | Rare, bursty |
| Delivery | **Lossy by design** — latest wins, never retransmit | **Reliable, bounded** — completes and verifies, or fails explicitly |
| Addressing | Broadcast, `dst = 0x00` | Unicast by leased logical address |
| Queue | **Depth-1, overwrite on full.** Never block | Windowed, backpressured, rate-capped |
| Crypto | Group key AEAD — **authenticates the group, not the sender** | Per-session keys from a Noise handshake |
| Authority | **Advisory only. May never trigger an action.** | Where anything consequential happens |

### Link implementations behind one interface

```
        transport (rt + ctl)
                 |
            secure (AEAD)
                 |
    +------------+-------------+----------------+
    |            |             |                |
link_espnow  link_usb   link_wifi_tcp    link_loopback
 (always on) (CDC/MSC)  (on-demand bulk)  (host tests)
```

**Nothing above `link` knows which link it is running over.** That is what lets the whole
stack be unit-tested on a laptop against `link_loopback`.

---

## 4. Provisioning

**Owner ≠ manager.** The *owner* is an offline signing key (desktop tooling) that decides
which devices may exist. The *manager* is device A, which runs the network. Device A has no
screen and no buttons and lives under the dash, so it can never run a ceremony that needs a
human — and it doesn't have to.

**A third key exists and is deliberately separate:** the **ECU-image key**, used only to
authorise phase-2 flashes. Compromising the commissioning key must not confer the ability to
flash an ECU.

### Commissioning: once per device, over USB, on the bench

Physical possession is the authorisation gesture. No over-the-air window, so no window to
attack.

```mermaid
sequenceDiagram
    participant U as You
    participant L as Laptop (owner key)
    participant DEV as New device (USB)

    Note over DEV: First boot, unprovisioned
    DEV->>DEV: Generate X25519 (key agreement)<br/>and Ed25519 (signing) keypairs
    DEV->>L: both public keys, hw_rev, factory MAC
    L->>U: "Enrol as role C with grants SUBSCRIBE_RT?"
    U->>L: Confirm
    L->>L: Cert = Sign(owner_key, device_pubkeys +<br/>role + grants + network_id + not_after)
    L->>DEV: cert, owner_pubkey, network_id, channel hint
    DEV->>DEV: Store in encrypted NVS, reboot provisioned
```

**The certificate carries no address.** Addresses are leased at join, so device A can resolve
collisions and reassign without reissuing certificates.

### Join: every power-on, in the car, no human present

```mermaid
sequenceDiagram
    participant C as Device
    participant A as Device A (manager)

    C->>A: Noise handshake init + cert   [broadcast]
    A->>A: Verify cert vs owner_pubkey<br/>check not_after, check CRL
    A->>C: Noise handshake response
    Note over C,A: Handshake proves possession of the certified<br/>private key and binds the transcript
    A->>C: JoinAccept { leased addr + expiry, group_key,<br/>dict_id -> full dictionary hash, time_base }
    A-->>C: RosterUpdate   [broadcast]
```

The Noise handshake supplies proof of possession, transcript binding and forward secrecy.
The **address is a lease** with an expiry the device must renew; a device that vanishes frees
its address. **Layouts bind to the stable device ID, never to the leased address.**

### `grants` — what makes authority real

| | `capabilities` in `DeviceInfo` | `grants` in the cert |
|---|---|---|
| Means | "what I *can* do" | "what I'm *allowed* to do" |
| Source | the device says so | the owner signed it |
| Used for | feature negotiation | **authorization** |
| Trustworthy | **no** | yes |

```
display  grants:  SUBSCRIBE_RT
device B grants:  SUBSCRIBE_RT | PUBLISH_CTL | CAN_WRITE_RAW | ECU_FLASH
device D grants:  SUBSCRIBE_RT | REPORT_TPMS
```

Device A enforces `grants` — a display asking A to transmit a CAN frame is refused because
its certificate never permitted it, not because of the role it claims.

**Revocation:** the owner signs a CRL; device A distributes and enforces it.

**Limitation:** `grants` govern what device A will do on a device's behalf. They cannot
govern what one enrolled device sends directly to another on the group-keyed `rt` plane —
see `PROJECT.md` → Known limitations, and [`05-security.md`](05-security.md).

---

## 5. Communication protocol

> [`14-wire-format.md`](14-wire-format.md) is normative. This section is orientation and
> deliberately omits byte offsets so there is only one place to get them wrong.

### Addressing

ESP-NOW has **no IP layer** — it is 802.11 vendor action frames addressed by MAC. Logical
addressing is ours: one byte, **leased** by device A at join.

```
0x00  broadcast          0x01  device A (manager)      0x10-0x1F  device B class
0x20-0x3F  displays      0x40-0x4F  accessories        0xFF  reserved
```

**Everything is sent as addressed broadcast**, with receivers filtering on `dst`. ESP-NOW's
20-peer / 17-encrypted limits apply only to the *send* path; broadcast needs one peer entry
regardless of listener count, and receiving needs none. There is no fleet-size ceiling. Real
unicast peers are added only around `ctl` bulk transfers.

### Frame shape

```
+---------------------+------------------------------+-----------+
| NetHeader  12 B     | ciphertext                   | tag 16 B  |
| cleartext, = AAD    | plane header + payload       | Poly1305  |
+---------------------+------------------------------+-----------+
  magic | major | minor | dst | src | plane | epoch | counter
  \_______________/
   frozen forever — parseable by any version, ever
```

The first three bytes are a **permanently stable bootstrap prefix**. A receiver checks magic
and major before interpreting anything else, so two devices with incompatible majors can
recognise that fact without first parsing a handshake whose format may differ between them.

**Nonce = `src ‖ epoch ‖ counter`.** Both epoch and counter are **transmitted**; an implicit
counter cannot be reconstructed on a lossy link. Receivers keep a replay window per sender.

### `rt` plane

Carries `dict_id`, `topic_id`, a 48-bit monotonic timestamp, and one **acquisition group**
per sampling event — each with its own `age_ms` and slot bitmap.

Acquisition groups exist because a frame-level timestamp is wrong once polled OBD PIDs are
involved: a 15-PID cycle at 20 Hz leaves a signal up to 750 ms older than the frame carrying
it. **Freshness is evaluated per group, not per frame.**

A 32-signal single-group frame is **170 B**; three groups, **182 B**. Both inside the 250 B
ESP-NOW broadcast budget.

**Timestamps are stamped at device A at acquisition**, not when the laptop sees the frame.

### `ctl` plane

Stream-oriented: an object opens with its total length and a whole-object SHA-256. Sliding
window, cumulative ACK plus selective NACK, resume from the highest contiguous offset.

**No per-fragment CRC** — the Poly1305 tag already authenticates every byte. The whole-object
SHA-256 stays; it verifies reassembly and gives the object a content identity.

**Bounded.** Retransmissions per fragment, total attempts, and a wall-clock deadline are all
capped. On exhaustion the stream closes with a failure code surfaced to the operator.

### Pub/sub

Device A is the sole publisher. Subscribers register interest over `ctl`; because `rt` is
broadcast, a subscription is a *sampling hint* that tells A what to poll and how fast, not a
delivery filter.

**The run logger is a permanent local subscriber** whose configured signals and rates
participate in the same planner. That is what reconciles "device A records runs" with "A
stops polling when the last subscriber lapses".

On a 500 kbit/s diagnostic bus, request/response PID polling — not radio bandwidth — is the
real limit on signals per second.

---

## 6. Serialization

**Three declarative artifacts, one shared units/expression layer.** They are siblings, not
the same thing.

```mermaid
flowchart LR
    DBC["schema/vehicle/*.dbc<br/>+ diagnostics.yaml<br/>VehicleProfile"]
    SY["schema/signals.yaml<br/>SignalDictionary"]
    CP["schema/control.proto"]
    GEN["tools/gen_schema.py"]
    NP["nanopb_generator"]
    TS["ts-proto"]

    DBC --> SY
    SY --> GEN
    GEN --> H["sigdict_generated.h<br/>C — devices A, C"]
    GEN --> T["signals.ts<br/>Electron"]
    GEN --> TV["testvectors/<br/>C and TS both must pass"]
    CP --> NP --> PB["control.pb.c/h"]
    CP --> TS --> CT["control.ts"]
```

`RomDefinition` (phase 3) imports RomRaider XML / TunerPro XDF and shares only the units and
expression library.

### `ctl` → nanopb (protobuf)

Rare, structured, evolving messages where size doesn't matter and compatibility does. Static
allocation, no malloc, a TypeScript decoder from the same `.proto` for free.

Each message is wrapped so unknown-but-dangerous operations fail closed:

```proto
message CtlEnvelope {
    uint32 msg_type = 1;
    bool   critical = 2;   // unknown + critical -> reject the exchange and report
    bytes  body     = 3;
}
```

### `rt` → generated fixed-layout frame

Protobuf would work; the arguments against it here are not bandwidth:

1. **It must fit one 250 B broadcast.** Packed gets ~55 float32 signals in; protobuf ~38.
   Overflowing means fragmenting a *lossy* stream — reassembly state in the hot path.
2. **Decode cost on the display**, which is rendering gauges 60 times a second.
3. **"Latest wins" is a slot table, not a message.** You'd rebuild that structure anyway.

### The indirection that makes backward compatibility work

**Layouts reference signals by name, resolved through the dictionary at load time — never by
hardcoded slot index.** A display can render a signal that did not exist when its firmware
was built: A publishes a new dictionary, the display fetches it, any layout naming the new
signal resolves.

Enforced in CI: slots are **append-only**, never renumbered, never reused; a retired slot
stays tombstoned. Changing a signal's unit or meaning is a **rename**.

### Framing per link

| Link | Framing | Why |
|---|---|---|
| ESP-NOW | none | Already packetised and CRC'd by 802.11 |
| USB CDC | **COBS** + CRC-16 | A byte stream needs delimiting |

---

## 7. Build order

The smallest genuinely useful slice is **device A plugged straight into the laptop over its
own USB port**, speaking SLCAN/GVRET. No radio, no device B, no bespoke protocol — and it
points SavvyCAN and `can-utils` at your car immediately.

**Device A keeps a permanent USB-C port** — commissioning, bulk log pull, SLCAN, and bench
debugging. Note that it is *not* a firmware recovery path on a secured unit: secure boot
disables the ROM USB stack, so recovery means an application-level signed updater plus
exposed UART pads.

| Step | What | Proves |
|---|---|---|
| **0** | **Pick one exact vehicle, bus, ECU part number, protocol** | Unblocks everything below |
| **1** | Device A: MCP2518FD bringup, TX gate, mode ladder, SLCAN/GVRET over USB | Hardware works; SavvyCAN sees your car |
| **2** | `gen_schema.py`, `rt` codec, `link_loopback`, **wire-format test vectors** | Protocol is right before hardware can hide bugs |
| **3** | Device A publishes `rt` over ESP-NOW; device B relays to the laptop | The radio path and device B's actual job |
| **4** | Run logging: logger-as-subscriber, SD writer, run index, markers | Data for phase 3 starts accumulating now |
| **5** | Device C: SH8601 bringup, LVGL gauge, `rt` decode, per-group freshness | The UI path end to end |
| **6** | `ctl` ARQ, dictionary push, layout push | No more reflashing for new signals |
| **7** | Noise handshake, commissioning, certs, grants, address leases, roster | Security, before the fleet exists |
| **8** | Displays 2..N; `link_wifi_tcp` for bulk | Fan-out and fast retrieval |
| **9** | Sleep/wake via INH; **measure** sleep current | R-04 closed with a number |

Steps 1 and 2 are independent and parallelisable. Step 7 before step 8 is deliberate —
retrofitting identity onto a working network is how security models get compromised.
