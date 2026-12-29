# System overview

**Current architecture.** This document describes the target component boundaries plus the
currently selected rollout profiles. Capability phases (observe/write/tune) are different
from delivery stages (MVP/V1/optional V2); an omitted release feature is not automatically
removed from the architecture. History is in [`00-decisions.md`](00-decisions.md), concrete
release scope is in [`../rollout/`](../rollout/README.md), and frozen byte-level rules are in
[`14-wire-format.md`](14-wire-format.md).

---

## 1. Component inventory

### Device A — Hub *(in the car, under the dash)*

The only device with a vehicle-bus connection, the sole `rt` publisher, and the network
manager. MVP/V1 is classic CAN; later named targets may use a CAN-FD or legacy-diagnostic A
hardware/driver variant.

| Hardware | Software |
|---|---|
| ESP32-S3-MINI Nano S3-N16R8 *(MVP; 16 MB flash, 8 MB PSRAM)* | `obd/` — TWAI, ISO-TP, OBD-II/SSM/UDS requests |
| Internal TWAI + **SN65HVD230** *(MVP prototype)* | `sigdict/` — signal dictionary + RT frame encoder |
| Automotive transceiver + qualified power front end *(V1)* | `transport/` — publisher, `ctl` server |
| **OR gate on TXD** — hardware TX enable | `manager/` — roster, project revision, time base |
| Buck 12 V→5 V→3V3 | `secure/` — selected trust profile, transport keys, roster authorization |
| TVS + reverse-polarity FET on 12 V | `logger/` — run index, ring buffer, SDMMC writer |
| CAN FD controller/transceiver *(conditional A variant, only for a target that needs it)* | `link_espnow/`, `link_usb/` |
| K-line/J1850/OEM interface *(conditional legacy variant)* | Target-specific acquisition driver; profile-selected, but not implemented by profile data alone |
| microSD (SDMMC 4-bit), PCF85063 RTC + cell | |
| Holdup caps + 12 V brown-out sense | |
| USB-C — Console COBS/product protocol, separate SLCAN CDC, USB-MSC | |
| `TX_ENABLE`, `PROGRAM_ENABLE` inputs | |

### Device B — Bridge *(at the laptop)*

**B has no CAN hardware and no independent authority.** In MVP it only receives the Hub's
telemetry and serves it to the Console over USB (D-069). In V1 it is a radio-to-USB tether and
object-transfer courier for the Console. A later B may add display/storage and host an explicitly
transferred project-administrator service; authority is not inherent in its role.

| Hardware | Software |
|---|---|
| ESP32-S3-MINI Nano S3-N16R8 *(same development board as MVP A)* | `link_espnow/` — subscriber + pairwise `ctl` client |
| USB-C to laptop | `link_usb/` — TinyUSB CDC |
| *(phase 3: display, SD, battery)* | `hostproto/` — framing to the Console |
| | `object_xfer/` — commands, logs, display bundles and ECU packages |
| | `provision_relay/` — candidate scan + opaque Electron/C PAKE relay |

### Device C — Gauge *(2–8, around the dash)*

**Each display normally subscribes over ESP-NOW independently.** MVP/V1 has no wired bus,
head node, or position discovery (D-022). A wired link remains a conditional fallback after
measured RF failure, not a parallel implementation requirement.

| Hardware | Software |
|---|---|
| Waveshare ESP32-S3-Touch-AMOLED-1.43 *(prototype module)*; a 1.75 inch board as a second variant (D-100) | `ui/` — LVGL 9 gauges in compiled styles, view set, asset cache |
| 466×466 round AMOLED, **SH8601 or CO5300** on the 1.43, QSPI | `sigdict/` — dictionary + RT frame decoder |
| **FT3168** touch (I2C) | `link_espnow/` — subscriber |
| QMI8658 IMU, PCF85063 RTC, SD slot | |
| Recessed provision button + concealed recovery pads *(V1 product)* | `provision/` — displayed-code PAKE + atomic config slots |

### Optional device D — Service tool *(not in the current rollout)*

The first D is a TPMS service tool. It discovers sensor IDs and reports bounded typed
observations over authenticated `ctl`; it is not another `rt` publisher and has no raw-CAN
or ECU-write permission. The Console confirms wheel positions and the requested change, then
A alone performs the vehicle-specific ECU registration.

| Hardware | Software |
|---|---|
| ESP32-S3 | `tpms_tool/` — decoders ported from `rtl_433`, capture workflow |
| CC1101 (315/433 MHz, SPI) | `link_espnow/` — typed `ctl` observations to B/A |
| *(optional 125 kHz LF trigger)* | Wakes a nearby sensor for deliberate per-wheel capture; it does not grant ECU-write authority |

### Laptop

| | |
|---|---|
| Console *(Electron desktop implementation)* | Live telemetry, layout editor, device inventory, commissioning UI |
| SavvyCAN / `can-utils` / python-can | Third-party tools, via SLCAN on a dedicated logical CDC interface on **device A's** USB |
| V1 project administration key | Shared only with A; authenticates/encrypts roster transactions. Store in the OS protected credential store and back it up securely. A future standalone B may receive administrator custody only through an explicit transfer. |
| ECU-image key | **Separate, more tightly held.** Phase 2 only, ideally on a hardware token. |

---

## 2. V1 hardware topology, with optional D shown

```mermaid
flowchart TB
    subgraph VEH["VEHICLE"]
        OBD["OBD-II J1962<br/>pin 16 = +12V always live<br/>pins 6/14 = CAN H/L"]
    end

    subgraph DEVA["DEVICE A — Hub"]
        PWRA["TVS + reverse-polarity FET<br/>Buck 12V to 3V3"]
        TCAN["Classic-CAN transceiver<br/>SN65HVD230 prototype<br/>automotive part in V1"]
        GATE["OR gate on TXD<br/>TX_ENABLE"]
        ESPA["ESP32-S3<br/>internal TWAI"]
        SD["microSD + RTC<br/>run logs"]
        USBA["USB-C"]
    end

    subgraph DEVB["DEVICE B — Bridge"]
        ESPB["ESP32-S3<br/>no CAN hardware"]
        USBB["USB-C"]
    end

    LAP["LAPTOP<br/>Console (Electron)<br/>project admin key + ECU key"]

    subgraph DEVC["DEVICE C — Gauges, 2 to 8"]
        C1["Display 1<br/>ESP32-S3 + AMOLED"]
        C2["Display 2"]
        CN["Display N"]
    end

    subgraph DEVD["DEVICE D — TPMS service tool, deferred"]
        ESPD["ESP32-S3 + CC1101<br/>315 / 433 MHz"]
    end

    OBD -->|"+12V"| PWRA
    OBD <-->|"CAN H/L"| TCAN
    GATE -->|"holds TXD recessive<br/>when disabled"| TCAN
    TCAN <-->|"TWAI RX/TX"| ESPA
    ESPA --> GATE
    ESPA --- SD
    TCAN -.->|"INH gates buck EN<br/>wake on CAN activity"| PWRA
    ESPA --- USBA

    ESPB --- USBB
    USBB <-->|"USB CDC"| LAP
    USBA -.->|"USB - product CDC / SLCAN / MSC<br/>commissioning, CAN tools, bulk log pull"| LAP

    ESPA <===>|"ESP-NOW"| ESPB
    ESPA ===>|"ESP-NOW broadcast"| C1
    ESPA ===>|"ESP-NOW broadcast"| C2
    ESPA ===>|"ESP-NOW broadcast"| CN
    ESPB <-.->|"ESP-NOW ctl<br/>display bundles"| C1
    ESPB <-.->|"ESP-NOW ctl<br/>display bundles"| C2
    ESPB <-.->|"ESP-NOW ctl<br/>display bundles"| CN
    ESPD <===>|"ESP-NOW ctl"| ESPA
```

**Three things the diagram is meant to make obvious:**

1. **All vehicle CAN is on device A.** Device B never touches a car bus.
2. **INH and the TXD gate are control paths, not data.** On the V1 automotive candidate,
   INH holds the buck off while the vehicle sleeps. The OR gate holds TXD recessive so the
   node is electrically mute until `TX_ENABLE` is fitted.
3. **Displays are independent subscribers in the planned/default topology.** One broadcast
   reaches all of them; a wired fallback is activated only by measured need.

The conditional CAN-FD controller variant and on-demand Wi-Fi/IP bulk link are omitted from
this V1 diagram. Optional D is shown only to make the sole-publisher rule clear.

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
    A <-->|"ctl - authenticated pairwise, bounded ARQ"| B
    A <-->|"ctl"| C1
    B <-->|"ctl - typed display objects"| C1
    B <-->|"ctl - typed display objects"| CN
    D -->|"ctl - typed TPMS ID observations"| B
    D -.->|"ctl - optional staged observations"| A

    B <-->|"USB CDC + COBS"| L
    A -.->|"USB - product CDC / SLCAN / MSC"| L
```

### Two application planes, plus a beacon plane

| | **`rt` — real-time** | **`ctl` — control** |
|---|---|---|
| Carries | Vehicle signals | Commands and typed objects: dictionaries, display bundles, logs, firmware and ECU packages |
| Rate | 20–60 Hz, continuous | Rare, bursty |
| Delivery | **Lossy by design** — latest wins, never retransmit | **Reliable, bounded** — completes and verifies, or fails explicitly |
| Addressing | Broadcast, `dst = 0x00` | Unicast by project-assigned logical address |
| Queue | **Latest wins, never block.** A receiver keeps the newest 4 frames and drops the oldest (D-080) | **FIFO of 16 on receive**, never displaced by RT (D-080); windowed, backpressured, rate-capped |
| Crypto | Group key AEAD — **authenticates the group, not the sender** | Purpose-separated keys derived from a provisioned pair root |
| Authority | **Advisory only. May never trigger an action.** | Where anything consequential happens |

The crypto/addressing row describes the MVP/V1 private-fleet profile. A conditional
public/multi-owner profile uses certificate-backed session establishment and may lease
logical addresses without changing the RT/CTL semantics.

`plane = 0x03` is a small supporting beacon plane, not a third application-delivery model.
The Hub sends fixed `ProjectBeacon` and `StatusBeacon` bodies at 1 Hz under the broadcast
group AEAD, including while RT is stopped. Their exact bodies, candidate-MAC binding, and
limitations are frozen in [`14-wire-format.md`](14-wire-format.md).

### Link implementations behind one interface

```
        transport (rt + ctl)
                 |
            secure (AEAD)
                 |
    +------------+-------------+----------------+
    |            |                              |
link_espnow  link_usb                    link_loopback
 (always on) (CDC/MSC)                    (host tests)
```

**Nothing above `link` knows which link it is running over.** That is what lets the whole
stack be unit-tested on a laptop against `link_loopback`.

`link_wifi_ip` is a reserved conditional bulk implementation: add it only if measured
transfer time through ESP-NOW/USB is unacceptable. It is absent from MVP/V1 and never carries
the always-on RT path.

---

## 4. Provisioning

MVP provisions A and C over the Console product USB protocol in
[`17-mvp-usb-protocol.md`](17-mvp-usb-protocol.md). V1 keeps USB-C on A but permits C to omit
an exposed data connector. The complete V1 ceremony, state machine, trust boundaries,
failures, and tests are in [`16-v1-wireless-provisioning.md`](16-v1-wireless-provisioning.md).

In the MVP/V1 private-fleet profile, Electron is the project source of truth and A is the
runtime manager. A and Electron alone hold `project_admin_key`, which encrypts and
authenticates revisioned roster operations end to end. V1 B can discover a candidate and
carry opaque provisioning frames but cannot admit a device.

### V1 C commissioning

```mermaid
sequenceDiagram
    participant U as User
    participant C as New display C
    participant B as Device B relay
    participant L as Electron
    participant A as Device A manager

    U->>C: Hold recessed button
    C->>C: Show fresh 8-digit code<br/>open 2-minute window
    C-->>B: Public provisioning beacon
    B->>L: Candidate + RSSI + capabilities
    U->>L: Select candidate and enter code
    L<<->>C: End-to-end PAKE through B
    L->>A: StageMember (admin AEAD, opaque to B)
    L->>B: Stage B/C peer record
    L<<->>C: Stage project config through PAKE
    L->>C: Commit
    C->>C: Atomically activate, reboot to runtime channel
    C->>A: JoinProof with A/C key
    A->>C: JoinAccepted; promote roster entry
```

The code is a short-lived PAKE password, not a project key. It never travels to A or becomes
a B credential. The PAKE is SRP6a from ESP-IDF's `esp_srp.c`, vendored unmodified, inside
OBDuck's own bootstrap frame; protocomm's session layer is not used, because its one implicit
counter cannot survive a lost frame (D-096). RSSI helps the user choose a candidate but
supplies no security.

The transaction stages A, B, and C before activation. A promotes the member only after C
proves possession of its assigned A/C key. An interrupted record stays pending, visible and
repairable, until it expires; expired records are deleted at boot (D-097) and never become
active.

### Initial project, repair, and removal

C devices may be prepared before A and show `Waiting for vehicle unit`. When A is connected
over USB, Electron writes the full initial roster and admin material; each C then proves its
join. Repair mode can reconcile the same device/current project. Moving C to another project
requires a distinct factory-reset gesture; MVP firmware has none, and erasing the provisioning
partitions stands in for it. Removing or replacing a member deletes its pairwise records and
rotates the broadcast key (D-086).

Device A remains USB provisioned by default. An optional wireless A flow needs both a
physical button and a trusted per-unit code/QR because A has no display. The ECU-image key
remains separate from provisioning and is required for future ECU writes.

Authenticated policy—not role claims, MAC addresses, RSSI, capabilities, or possession of an
ordinary pairwise transport key—authorizes commands. The policy names only the Console in
MVP/V1; C and ordinary B are denied. This cannot prevent a compromised enrolled device from
forging group-keyed `rt`; the advisory-only rule in [`05-security.md`](05-security.md) bounds
that risk.

### Conditional public/multi-owner provisioning

If third-party devices, ownership transfer, remote enrollment, or peer scale requires it,
add the certificate/Noise trust profile in [`05-security.md`](05-security.md). It replaces
V1 session establishment and roster authorization, not the device roles, RT/CTL split, object
staging, or safety interlocks. It is not a V1 dependency.

---

## 5. Communication protocol

> [`14-wire-format.md`](14-wire-format.md) is normative. This section is orientation and
> deliberately omits byte offsets so there is only one place to get them wrong.

### Addressing

ESP-NOW has **no IP layer**—it is 802.11 vendor action frames addressed by MAC. Logical
addressing is ours: one byte. MVP/V1 assigns it in the revisioned project roster; a later
public trust profile may lease it at join.

```
0x00  broadcast          0x01  device A (manager)      0x10-0x1F  device B class
0x20-0x3F  displays      0x40-0x4F  service tools      0xFF  reserved
```

`rt` is broadcast, with receivers filtering and authenticating it. Consequential `ctl` uses
authenticated pairwise traffic and native encrypted unicast where useful. ESP-NOW's peer
limits apply to unicast, so the maximum V1 topology is explicitly tested: B and A each need
no more than nine peers (the other infrastructure device plus eight displays).

### Candidate common frame shape

```
+---------------------+------------------------------+-----------+
| NetHeader  12 B     | ciphertext                   | tag 16 B  |
| cleartext, = AAD    | plane header + payload       | Poly1305  |
+---------------------+------------------------------+-----------+
  magic | major | minor | dst | src | plane | epoch | counter
  \_______________/
   frozen forever — parseable by any version, ever
```

The first three bytes are a **permanently stable bootstrap prefix**, and their values are
stated rather than negotiated: `magic = 0xA7`, `major = 1`, `minor = 0`. A receiver checks
magic and major before interpreting anything else, so two devices with incompatible majors
can recognise that fact without first parsing a handshake whose format may differ between
them. **A higher minor is accepted**, not refused: minor increments only for
backward-compatible additions, and a receiver ignores what it does not understand.

**Nonce = `src ‖ epoch ‖ counter`.** Both epoch and counter are **transmitted**; an implicit
counter cannot be reconstructed on a lossy link. Receivers keep a replay window per sender. An
epoch higher than any seen from that sender means the sender rebooted: it is accepted and
resets that sender's window, which is the distinction the epoch exists to make.

### `rt` fixed layout

The RT body (D-066) carries `dict_id`, `topic_id`, a 48-bit monotonic timestamp, and one
**acquisition group** per sampling event — each with its own `age_ms` and slot bitmap.

Acquisition groups exist because a frame-level timestamp is wrong once polled OBD PIDs are
involved: a 15-PID cycle at 20 Hz leaves a signal up to 750 ms older than the frame carrying
it. **Freshness is evaluated per group, not per frame.**

A topic carries **at most 16 slots** (D-055) — a static-allocation bound, not
an encoding limit — so a 16-signal single-group frame is **105 B**, and three groups carrying
the same signals are **113 B**. Both are well inside the 250 B ESP-NOW broadcast budget. A
dictionary may hold several topics; 16 is not a ceiling on the signals the system carries.

**Timestamps are stamped at device A at acquisition**, not when the laptop sees the frame.

### `ctl` plane

Stream-oriented: a stream is one request and its response, each carried as 211-byte
fragments with a sliding window, a cumulative ACK with a selective bitmap, and a NACK that
names a gap. An object transfer opens with a manifest that declares its total length and a
whole-object SHA-256. The fragment flags, the ACK, NACK and close records, the close-code
registry, how a one-fragment request and its response map onto a stream, and the retry,
deadline, window, stream and transmit bounds are normative in
[`14-wire-format.md`](14-wire-format.md) § *CTL plane* (D-074, D-077, D-078, D-079, D-109).
Resuming an interrupted object transfer from an offset belongs to the target design and is not
yet specified on the wire.

**No per-fragment CRC** — the Poly1305 tag already authenticates every byte. The whole-object
SHA-256 stays; it verifies reassembly and gives the object a content identity.

**Bounded.** Retransmissions per fragment, total attempts, and a wall-clock deadline are all
capped. On exhaustion the stream closes with a failure code surfaced to the operator. The
transmitter sends RT first, and a transmit budget bounds how many `ctl` frames leave: while a
device sends RT, one `ctl` frame per RT frame after a burst of four, and four every 1/60 s
while it sends none (D-109). So `ctl` never starves `rt` (`14-wire-format.md` § *`ctl` never
starves `rt`*).

All large payloads share one object-transfer service. The opening manifest declares the
object type, target, compatibility, encoded and decoded size limits, and SHA-256. The target
writes into inactive staging and atomically activates only after every validation succeeds.
An interruption leaves the old object active. In MVP a display bundle is installed over the
Gauge's own USB port by the same typed object transfer, with the same manifest and format
(D-094); B → C delivery over the radio is V1.

B sends display bundles directly to C; A is not a relay for UI assets. Those transfers are
rate-capped below `rt`, and C continues rendering its current bundle until commit. Bundles
are declarative data only—never scripts, bytecode, native modules or downloadable shaders.

For an ECU package, the Console sends A an end-to-end authenticated critical
`BeginMaintenanceTransfer`; ordinary B may relay but cannot create it. A announces
maintenance, stops `rt` and logging cleanly, disables vehicle transmission, and receives one
declared package while authenticated `ctl` status stays alive. Successful staging still does
not authorize a vehicle write; [`15-can-modes.md`](15-can-modes.md) defines the additional
switch, signature and vehicle interlocks.

### Telemetry plan and runtime commands

Device A is the sole legitimate publisher. A stored telemetry plan defines the normal signal
set, acquisition groups, and rates. With a valid active configuration, A starts RT
automatically on each normal boot; this local startup policy is what permits laptop-free
Gauge operation. In MVP/V1 only the Console may select a stored plan or request bounded
stream/log changes: directly over USB in MVP, or through an end-to-end authenticated envelope
relayed opaquely by B in V1. `SetStreaming` changes only the current boot, and a reboot
returns to automatic RT startup. Gauges cannot mutate Hub state. A future standalone
Controller derived from B may gain that authority only through a distinct explicit credential
and permission grant.

**The run logger participates in the planner only while logging is explicitly active.** Its
requested rates are part of the selected plan. Starting telemetry or detecting bus activity
does not start a log. RT startup also does not change the independently enforced CAN transmit
mode.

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
    GEN --> SC["sigdict_canonical_v1.txt<br/>the hashed identity artifact"]
    GEN --> TV["testvectors/<br/>each actual endpoint must pass"]
    CP --> NP --> PB["control.pb.c/h"]
    CP --> TS --> CT["control.ts"]
```

**A dictionary's identity is the SHA-256 of `obduck/sigdict-canonical/v1`**, the canonical
text the generator emits. `signals.yaml` is the source, not the identity — YAML has no
canonical form, so two serializers would hash the same dictionary differently. The canonical
text is itself the stored artifact, so the bytes stored are the bytes hashed.
[`14-wire-format.md`](14-wire-format.md) is normative for the form.

The repository begins with `schema/vehicle/subaru-wrx-sti-2014/` as its primary reference,
but the generator accepts any valid `VehicleProfile` directory. Vehicle identity and
acquisition behavior are data inputs; common firmware must not depend on an STI-specific
compile-time branch when the profile can express the difference.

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

### `rt` → the fixed layout; nanopb for `ctl`

D-066 selects the fixed layout in [`14-wire-format.md`](14-wire-format.md) for RT and keeps
nanopb for the control plane. The reasons the layout was designed as it is still hold:

1. **It must fit one 250 B broadcast.** A 16-slot topic is 105 B on the wire for one
   acquisition group. Overflowing would mean fragmenting a *lossy* stream — reassembly state
   in the hot path.
2. **Decode cost on the display**, which is rendering gauges 60 times a second, is a
   bounded walk with no codec dependency.
3. **"Latest wins" is a slot table, not a message.** The body's meaning comes from the
   content-addressed dictionary, so the body's structure has no reason to grow.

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
| Console product USB-CDC | **COBS** + CRC-16 | The product byte stream needs delimiting |
| Raw-CAN USB-CDC | **LAWICEL SLCAN** | Compatibility with existing PC CAN tools; never wrapped in COBS |

---

## 7. Build order

The smallest genuinely useful slice is **device A plugged straight into the laptop over its
own USB port**, speaking SLCAN on its raw-CAN CDC interface. No radio, device B, or Console
protocol is needed for that slice, and it points `can-utils`, python-can, and compatible
SavvyCAN setups at the car immediately.

**Device A keeps a permanent USB-C port** — commissioning, bulk log pull, SLCAN, and bench
debugging. Note that it is *not* a firmware recovery path on a secured unit: secure boot
disables the ROM USB stack, so recovery means an application-level signed updater plus
exposed UART pads.

The authoritative detailed schedule is [`../rollout/MVP-PLAN.md`](../rollout/MVP-PLAN.md).
Its current order is summarized here so architecture and rollout do not present competing
numbering:

| Package | What | Proves |
|---|---|---|
| **W0** | Firmware, Electron/TypeScript, host-test, and CI skeletons with pinned tools | Every executable target has a repeatable build/test entry point |
| **1** | Hub TWAI + SN65HVD230 prototype, TX gate, modes 0–2, SLCAN | PC CAN tools safely see the STI |
| **2** | STI profile, schema generator, host replay, firmware vector runner, generated Console types | Vehicle data and contracts are reproducible |
| **3** | SH8601 or CO5300 panel, FT3168 touch and LVGL Gauge with simulated values | Display and stale-state behavior work without radio dependencies |
| **G1** | Firmware radio known-answer tests | KDF, AEAD, replay, and beacon rules are executable before transport code |
| **4** | Two-board ESP-NOW protocol bench | Measures the selected RT encoding and radio stack |
| **4b** | Receive-only Bridge; the Hub publishes simulated RT | The Console sees live telemetry over the radio with no cable to the car |
| **5** | Hub broadcasts real decoded STI signals to the Gauges | End-to-end in-car telemetry path works |
| **G2** | Firmware C/C++ ↔ Console TypeScript USB corpus and fuzz tests | The two product-USB endpoints agree before UI workflow code depends on them |
| **6** | MVP Console: project management, protected secrets, USB provisioning, live telemetry | Electron is a working MVP application, not an implicit helper script |
| **7** | Console-only Hub commands plus Gauge status reconciliation | Authority, freshness, retry, and denial rules work |
| **8** | Explicitly commanded logging and direct-USB retrieval | Recoverable product logs work |
| **9** | Installed-car RF, power-cycle, stale-data, and bus-safety acceptance | The complete MVP meets its measured targets |

Step 2's vehicle half runs after 4b; its toolchain half is complete.

V1 work—the Bridge's command, log and object relay, wireless PAKE provisioning, display-asset transfer, secure
boot/OTA, and automotive production hardware—starts only after this MVP sequence.
