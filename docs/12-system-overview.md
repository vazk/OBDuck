# System overview

The consolidating document: what exists, how it's wired, how it talks, how devices join,
and how bytes are encoded. Detail lives in the numbered docs this one links to.

---

## 1. Component inventory

### Device A — Bridge *(in the car, under the dash)*

The only device with a vehicle CAN connection, and the network manager.

| Hardware | Software |
|---|---|
| ESP32-S3 (WROOM-1, 8 MB PSRAM) | `obd/` — MCP2518FD driver, ISO-TP, OBD-II PIDs, UDS |
| **MCP2518FD** CAN-FD controller (SPI2) | `sigdict/` — signal dictionary + RT frame encoder |
| **TCAN1043-Q1** transceiver (INH, WAKE) | `transport/` — publisher, `ctl` server |
| Buck 12 V→5 V→3V3, **EN gated by INH** | `secure/` — cert verification, group key, roster |
| TVS + reverse-polarity FET on 12 V | `link_espnow/`, `link_usb/` |
| Internal TWAI + 2nd transceiver *(spare bus)* | `manager/` — address assignment, time base, CRL |
| USB-C — commissioning, bench SLCAN/GVRET, **USB-MSC** | `logger/` — run index, ring buffer, SDMMC writer |
| **Write-enable jumper** (gates all CAN TX) | |
| **microSD (SDMMC 4-bit)** — run logs, decoded signals | |
| **PCF85063 RTC** + coin cell | |
| **Holdup caps + brown-out sense** on 12 V | |

### Device B — Host link *(at the laptop)*

**No CAN hardware.** It is a radio-to-USB tether and a certificate issuer, nothing more.

| Hardware | Software |
|---|---|
| ESP32-S3 (bare module + USB-C) | `link_espnow/` — subscriber + `ctl` client |
| USB-C to laptop | `link_usb/` — TinyUSB CDC |
| *(phase 3: display, SD, battery)* | `hostproto/` — framing to the Electron app |
| | `secure/` — cert issuance on behalf of the owner key |

### Device C — Display *(2–8, around the dash)*

| Hardware | Software |
|---|---|
| Waveshare ESP32-S3-Touch-AMOLED-1.43 | `ui/` — LVGL 9 gauges, view set, asset cache |
| 466×466 AMOLED, **SH8601**, QSPI | `sigdict/` — dictionary + RT frame decoder |
| **FT3168** touch (I2C) | `link_wire/` — display CAN bus |
| **TCAN1044V** on internal TWAI | `link_espnow/` — head node only |
| Buck 12 V→5 V (local, per node) | `chain/` — POS enumeration, roster position |
| QMI8658 IMU, PCF85063 RTC, SD slot | |

### Device D — TPMS *(phase 2)*

**Reports to device A over pairwise `ctl`; A republishes.** Device A remains the sole `rt`
publisher (D-019) — every additional `rt` publisher is another device whose compromise
produces believable forged telemetry.

| Hardware | Software |
|---|---|
| ESP32-S3 | `tpms/` — decoders ported from `rtl_433` |
| CC1101 (315/433 MHz, SPI) | `link_espnow/` — reports readings to A over `ctl` |
| *(later: 125 kHz LF activation coil)* | `link_espnow/` |

### Laptop

| | |
|---|---|
| Electron app | Live telemetry, layout editor, device inventory, commissioning UI |
| SavvyCAN / `can-utils` / python-can | Third-party tools, via SLCAN/GVRET on device A's USB |
| Owner signing key | Issues membership certificates. Back it up offline. |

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
        MCP["MCP2518FD<br/>CAN FD controller"]
        ESPA["ESP32-S3<br/>internal TWAI spare"]
        WEN["Write-enable jumper<br/>gates all CAN TX"]
        USBA["USB-C"]
    end

    subgraph DEVB["DEVICE B — Host link"]
        ESPB["ESP32-S3<br/>no CAN hardware"]
        USBB["USB-C"]
    end

    LAP["LAPTOP<br/>Electron app<br/>owner signing key"]

    subgraph DEVC["DEVICE C — Displays, 2 to 8"]
        C1["Head display<br/>ESP32-S3 + SH8601 AMOLED<br/>TCAN1044V - radio ON"]
        C2["Display 2<br/>radio OFF"]
        CN["Display N<br/>radio OFF"]
    end

    subgraph DEVD["DEVICE D — TPMS, phase 2"]
        ESPD["ESP32-S3 + CC1101<br/>315 / 433 MHz"]
    end

    OBD -->|"+12V"| PWRA
    OBD <-->|"CAN H/L"| TCAN
    TCAN <--> MCP
    MCP <-->|"SPI2"| ESPA
    WEN --> ESPA
    TCAN -.->|"INH gates buck EN<br/>wake on CAN activity"| PWRA
    ESPA --- USBA

    ESPB --- USBB
    USBB <-->|"USB CDC"| LAP
    USBA -.->|"USB CDC<br/>bench + commissioning only"| LAP

    ESPA <===>|"ESP-NOW<br/>2.4 GHz"| ESPB
    ESPA ===>|"ESP-NOW"| C1
    ESPD ===>|"ESP-NOW"| ESPA

    C1 <-->|"CAN bus + POS wire<br/>+12V distributed"| C2
    C2 <-->|"CAN bus + POS wire"| CN
```

**Three things the diagram is meant to make obvious:**

1. **All vehicle CAN is on device A.** Device B never touches a car bus.
2. **INH is a control line, not data** — the transceiver holds the buck off while the
   vehicle sleeps and restarts it on bus activity. That's the parasitic-drain fix (R-04).
3. **Only the head display runs its radio.** The rest are fed over the wire, which is
   what makes 8 displays cost nothing on the air.

---

## 3. Communication topology

```mermaid
flowchart LR
    A["DEVICE A<br/>manager + sole publisher<br/>addr 0x01"]
    B["DEVICE B<br/>addr 0x10"]
    C1["DISPLAY head<br/>addr 0x20"]
    C2["DISPLAY 2<br/>0x21"]
    C3["DISPLAY n<br/>0x2n"]
    D["DEVICE D<br/>addr 0x40"]
    L["LAPTOP<br/>Electron"]

    A -->|"rt - broadcast, lossy, 20-60 Hz<br/>AEAD with group key"| B
    A -->|"rt - broadcast"| C1
    A <-->|"ctl - unicast, reliable ARQ<br/>per-session key"| B
    A <-->|"ctl - unicast"| C1
    D -->|"ctl - TPMS readings; A republishes"| A
    A <-->|"ctl"| D

    C1 -->|"rt - CAN broadcast, fire and forget"| C2
    C2 -->|"rt"| C3
    C1 <-->|"ctl - end-to-end ARQ by addr"| C2
    C1 <-->|"ctl"| C3

    B <-->|"USB CDC + COBS"| L
    A -.->|"USB CDC - SLCAN / GVRET<br/>bench and commissioning"| L
```

### Two planes, opposite requirements

| | **`rt` — real-time** | **`ctl` — control** |
|---|---|---|
| Carries | Vehicle signals, TPMS readings | Dictionary, layouts, images, provisioning, firmware |
| Rate | 20–60 Hz, continuous | Rare, bursty |
| Delivery | **Lossy by design** — latest wins, never retransmit | **Reliable** — ARQ, fragmentation, resume |
| Addressing | Broadcast, `dst = 0x00` | Unicast by logical address |
| Queue | **Depth-1, overwrite on full.** Never block | Windowed, backpressured |
| Priority | High task priority; wins CAN arbitration | Low; must never stutter a gauge |
| Crypto | App-layer AEAD, group key | App-layer AEAD, per-session key |

A late value is worse than no value, so `rt` never retransmits. An ECU image that arrives
99% intact is worthless, so `ctl` never gives up. Keeping them physically separate —
different frame types, different queues, different task priorities — is what stops a
400 KB image transfer from stuttering the tachometer.

### Link implementations behind one interface

```
        transport (rt + ctl)
                 |
            secure (AEAD)
                 |
    +------------+------------+-------------+
    |            |            |             |
link_espnow  link_wire    link_usb    link_loopback
 (radio)   (display CAN)  (CDC/COBS)  (host tests)
```

The single most important structural rule: **nothing above `link` knows which link it is
running over.** That is what lets a display work identically on radio or wire, and what
lets the whole stack be unit-tested on a laptop against `link_loopback`.

---

## 4. Provisioning

**Owner ≠ manager.** The *owner* is an offline signing key (desktop tooling) that decides
which devices may exist. The *manager* is device A, which runs the network. Device A has no
screen and no buttons and lives under the dash, so it can never run a ceremony that needs a
human — and it doesn't have to.

### Commissioning: once per device, over USB, on the bench

Physical possession is the authorisation gesture. There is no over-the-air window, so there
is no window to attack.

```mermaid
sequenceDiagram
    participant U as You
    participant L as Laptop (owner key)
    participant DEV as New device (USB)

    Note over DEV: First boot, unprovisioned
    DEV->>DEV: Generate X25519 + Ed25519 keypair<br/>private key stays in encrypted NVS
    DEV->>L: device_pubkey, hw_rev, factory MAC
    L->>U: "Enrol 3C:84:27:…  as role C, addr 0x22?"
    U->>L: Confirm
    L->>L: Cert = Sign(owner_key, device_pubkey +<br/>role + addr + grants + network_id + not_after)
    L->>DEV: cert, owner_pubkey, network_id, channel hint
    DEV->>DEV: Store in encrypted NVS, reboot provisioned
```

### Join: every power-on, in the car, no human present

```mermaid
sequenceDiagram
    participant C as Device (e.g. display)
    participant A as Device A (manager)

    C->>A: JoinRequest { cert, nonce }   [broadcast]
    A->>A: Verify signature vs owner_pubkey<br/>check not_after, check CRL
    A->>C: JoinAccept { addr, group_key (ECDH-wrapped),<br/>schema_hash, roster_version, time_base }
    A-->>C: RosterUpdate   [broadcast]
    Note over C,A: Device now decrypts rt broadcasts<br/>and can open ctl sessions
```

### What the certificate carries — and why `grants` is the important field

```
Cert {
    device_pubkey      identity — this is what a device actually is
    role               A | B | C | D
    addr               0x01, 0x10-0x1F, 0x20-0x3F, 0x40-0x4F
    grants             what it is ALLOWED to do
    network_id
    not_after
}  signed by the owner key
```

| | `capabilities` in `DeviceInfo` | `grants` in the cert |
|---|---|---|
| Means | "what I *can* do" | "what I'm *allowed* to do" |
| Source | the device says so | the owner signed it |
| Used for | feature negotiation | **authorization** |
| Trustworthy | **no** | yes |

A display advertising `CAP_CAN_WRITE` proves nothing — anyone can claim anything. **Device A
enforces `grants`**, so a display asking A to transmit a CAN frame is refused because its
certificate never permitted it. That gives least privilege for free, and makes phase-2
flashing authority something you *issue* to one device rather than an inherent property of
being device B.

```
display  grants:  SUBSCRIBE_RT
device B grants:  SUBSCRIBE_RT | PUBLISH_CTL | CAN_WRITE_RAW | ECU_FLASH
device D grants:  SUBSCRIBE_RT | PUBLISH_TPMS
```

**Revocation**: the owner signs a CRL; device A distributes and enforces it. Without this,
revoking a lost display means re-provisioning every device by hand.

Full detail: [`05-security.md`](05-security.md), [`11-addressing-and-roles.md`](11-addressing-and-roles.md).

---

## 5. Communication protocol

### Addressing

ESP-NOW has **no IP layer** — it is 802.11 vendor action frames addressed by MAC. Logical
addressing is ours, one byte, assigned by device A at commissioning:

```
0x00  broadcast          0x01  device A (manager)      0x10-0x1F  device B class
0x20-0x3F  displays      0x40-0x4F  accessories        0xFF  reserved
```

**Everything is sent as addressed broadcast**, with receivers filtering on `dst`. ESP-NOW's
20-peer / 17-encrypted limits apply only to the *send* path; broadcast needs one peer entry
regardless of listener count, and receiving needs none. So there is no fleet-size ceiling.
Real unicast peers are added only around `ctl` bulk transfers, where the link-layer ACK
earns its keep.

### Frame layout

> **[`14-wire-format.md`](14-wire-format.md) is normative.** The summary here is for
> orientation; it deliberately omits offsets so there is only one place to get them wrong.

```
+---------------------+------------------------------+-----------+
| NetHeader  11 B     | ciphertext                   | tag 16 B  |
| cleartext, = AAD    | plane header + payload       | Poly1305  |
+---------------------+------------------------------+-----------+
  magic, version, dst, src, plane, epoch, counter
```

The NetHeader is cleartext because receivers filter on it before doing crypto, and is fully
authenticated as AEAD associated data.

**Nonce = `src(1) ‖ epoch(2) ‖ counter(4) ‖ zeros(5)`.** Both `epoch` and `counter` are
**transmitted**; an implicit counter cannot be reconstructed on a lossy broadcast link. The
epoch is persisted in NVS and bumped *before* first transmit after boot. Receivers keep a
64-bit replay window per sender.

### `rt` plane

Encrypted body: `dict_id` (1 B), `topic_id` (1 B), `t_us` (**48-bit** monotonic µs since
boot — the old 32-bit field wrapped after 71 minutes), `n_groups`, then one **acquisition
group** per sampling event, each carrying its own `age_ms` and slot bitmap.

Acquisition groups exist because a single frame-level timestamp is wrong once polled OBD
PIDs are involved: a 15-PID cycle at 20 Hz leaves a signal up to 750 ms older than the frame
carrying it. **Freshness is evaluated per group, not per frame** — frames can keep flowing
while one signal goes stale.

A 32-signal single-group frame is **170 B**; three groups, **182 B**. Both inside the 250 B
ESP-NOW v1 broadcast budget.

**Timestamps are stamped at device A on CAN receive**, not when the laptop sees the frame —
otherwise tens of milliseconds of radio jitter get baked into your logs forever. A simple
minimum-RTT offset sync over `ctl` gets everyone within ±1 ms.

### `ctl` plane

```
[ stream_id | frag_index | frag_total | flags | crc32 | payload ]
```

Stream-oriented: an object (image, firmware) opens with its total length and a whole-object
SHA-256. Sliding window of 8 unacked fragments, cumulative ACK plus selective NACK bitmap,
**resume from the highest contiguous offset** — a 400 KB transfer *will* get interrupted and
restarting from zero every time is infuriating. Reassembled objects are verified against the
SHA-256 before use; phase-2 ECU images additionally require a signature.

`ctl` is rate-capped so it can never starve `rt`.

### Pub/sub

Device A is the sole publisher of vehicle telemetry. Subscribers register interest over
`ctl`; because `rt` is broadcast, a subscription is a *sampling hint*, not a delivery
filter — it tells A what to poll and how fast. Subscribers filter locally.

This matters practically: on a 500 kbit/s diagnostic bus, **request/response PID polling is
the real bottleneck** on how many signals per second you can sample. Rate per topic is the
max across subscribers; when the last subscriber lapses, A stops polling that PID.

### Display bus

Same two planes on the wire. CAN IDs are chosen so arbitration priority falls out for free:

```
0x100-0x1FF   rt broadcast by topic          (highest priority)
0x200-0x2FF   enumeration / heartbeat / status
0x600-0x6FF   ctl by device address          (lowest priority)
```

---

## 6. Serialization

**Two encodings, split by plane, generated from one source.** Both halves matter: the split
is what keeps the hot path cheap, and the single source is what stops firmware and the
Electron app from drifting.

```mermaid
flowchart LR
    SY["schema/signals.yaml<br/>the signal dictionary"]
    CP["schema/control.proto<br/>ctl messages"]
    GEN["tools/gen_schema.py"]
    NP["nanopb_generator"]
    TS["ts-proto"]

    SY --> GEN
    GEN --> H["sigdict_generated.h<br/>C — devices A, C, D"]
    GEN --> T["signals.ts<br/>Electron"]
    GEN --> P["signals.proto"]
    P --> NP
    CP --> NP
    CP --> TS
    NP --> PB["control.pb.c/h<br/>C — all devices"]
    TS --> CT["control.ts<br/>Electron"]
```

### `ctl` → nanopb (protobuf)

Exactly what protobuf is for: rare, structured, evolving messages where size doesn't matter
and compatibility does. Static allocation, no malloc, an ESP Component Registry package, and
a TypeScript decoder from the same `.proto` for free. **Don't hand-roll this** — you'd spend
your protocol budget in the wrong place.

Each message is wrapped so unknown-but-dangerous operations fail closed:

```proto
message CtlEnvelope {
    uint32 msg_type = 1;
    bool   critical = 2;   // unknown + critical -> reject the exchange and report
    bytes  body     = 3;
}
```

Unknown and not critical → ignore and carry on. Unknown and critical → refuse loudly. That
is what lets the protocol grow without a flag day while keeping `BeginFlash` fail-safe.

### `rt` → generated fixed-layout frame

Protobuf would *work* here. The bandwidth difference (~6 B/signal vs 4) is not the argument.
These are:

1. **It has to fit in one 250 B broadcast.** Packed gets ~55 float32 signals in; protobuf
   gets ~38. Overflowing means fragmenting a *lossy* stream — partial frames, reassembly
   state in the hot path. Avoid entirely.
2. **Decode cost on the display.** A display redrawing gauges wants signal extraction to be
   an index and a memcpy, not a tag-parsing loop, 60 times a second.
3. **"Latest wins" is a slot table, not a message.** Protobuf can't express it, so you'd
   rebuild that structure after decoding anyway.

The codec is ~150 generated lines. Source of truth:

```yaml
topics:
  - id: 1
    name: ENGINE_FAST
    default_hz: 50
    signals:
      - {slot: 0, name: rpm,     unit: rpm, type: f32, min: 0,   max: 9000}
      - {slot: 1, name: tps,     unit: "%", type: f32, min: 0,   max: 100}
      - {slot: 2, name: map_kpa, unit: kPa, type: f32, min: 0,   max: 300}
      - {slot: 7, name: map_kpa_gauge, status: retired,
         note: "superseded by slot 2, which is absolute not gauge pressure"}
```

### The indirection that makes backward compatibility work

**Layouts reference signals by name, resolved through the dictionary at load time — never
by hardcoded slot index.**

```
layout "boost" -> gauge { signal: "map_kpa", … }
                            |
                            v  resolved via the dictionary the display fetched over ctl
                      slot 2 in schema 0x7B10
```

So a display can render a signal that **did not exist when its firmware was built**: A
publishes a new dictionary, the display fetches it, any layout naming the new signal
resolves. **Adding signals needs no display firmware update.** That is the entire point of
the schema-hash indirection, and it's why hardcoding slot indices into display firmware
would be a serious mistake.

Enforced in CI by `gen_schema.py`: slots are **append-only**, never renumbered, never
reused; a retired slot stays tombstoned forever. Changing a signal's unit or meaning is a
**rename**, not an edit — because a display rendering slot 2 as kPa when A now means psi is
exactly the silent-wrong-data failure everything here is built to prevent.

### Framing per link

| Link | Framing | Why |
|---|---|---|
| ESP-NOW | none | Already packetised and CRC'd by 802.11 |
| Display CAN | CAN's own | Multi-frame `rt` spans consecutive IDs |
| USB CDC | **COBS** + CRC-16 | A byte stream needs delimiting |

COBS over SLIP or length-prefixing: a `0x00` appears only as the delimiter, overhead is
≤1 byte per 254, and recovery after a glitch is "scan to the next zero" — which is what you
want when a connector wiggles mid-drive.

---

## 7. Build order

**Correction to an earlier suggestion: device B has no CAN hardware and never touches a
vehicle bus.** It is a radio-to-USB tether. So "device B with SLCAN" was wrong — SLCAN is a
*CAN* protocol, and the CAN is all on device A.

The smallest genuinely useful slice is **device A, plugged straight into the laptop over its
own USB port**, speaking SLCAN/GVRET. No radio, no device B, no bespoke protocol — and it
immediately points SavvyCAN, `can-utils` via `slcand`, and python-can at your actual car,
which is how you'll learn what's really on its bus.

That also surfaces a design requirement worth stating: **device A keeps a permanent USB-C
port** — for commissioning (§4), for firmware recovery, for bench debugging, and for
SLCAN/GVRET mode. It is not a development-only convenience.

| Step | What | Proves |
|---|---|---|
| **1** | Device A: MCP2518FD bringup + SLCAN/GVRET over its own USB | Hardware works; SavvyCAN sees your car |
| **2** | `gen_schema.py` + `rt` codec + `link_loopback`, **host-side unit tests** | Protocol is right before hardware can hide bugs |
| **3** | Device A publishes `rt` over ESP-NOW; device B relays to the laptop over USB | The radio path and device B's actual job |
| **4** | Device C single display: SH8601 bringup, LVGL gauge, `rt` decode | The UI path end to end |
| **5** | `ctl` ARQ + dictionary push + layout push | Schema indirection; no more reflashing for new signals |
| **6** | Commissioning, certs, grants, roster | Security, before the fleet exists rather than after |
| **7** | Display CAN bus, POS enumeration, displays 2..N | The wired fan-out |
| **8** | Device A sleep/wake via INH; measure sleep current | R-04 closed with a number, not an estimate |

Run logging (D-015) slots in after step 3 and before step 5, since the run index is a `ctl`
service. `link_wifi_tcp` for bulk retrieval follows it.

Steps 1 and 2 are independent and can run in parallel. Step 6 before step 7 is deliberate —
retrofitting identity onto a working network is how security models get compromised.
