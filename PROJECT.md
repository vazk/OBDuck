# esp-obd2-ecosystem — what we're building and why

*This document is the front door, and it describes the **current** system. It is rewritten
in place whenever a decision changes the design; it never accumulates superseded content.
History lives in [`docs/00-decisions.md`](docs/00-decisions.md).*

---

## In one paragraph

A family of ESP32-S3 devices that read a car's CAN bus, stream the data over a secure
private radio network, and render it on AMOLED gauge displays around the dash and in a
desktop application — and which, over three phases, grows from a read-only telemetry system
into an open-source ECU tuning platform. One device talks to the car. Everything else
subscribes. All of it is open, car-agnostic where it can be, and does not require a laptop
tethered to the dashboard to be useful.

## Why build it

The existing landscape has a hole in the middle of it.

**Commercial tuning tools** (Cobb Accessport, HP Tuners, Autel) are closed, expensive, and
licensed per-vehicle, often with credit systems that charge you again to touch a second car.
You cannot extend them, script them, or see what they're doing.

**Open tuning tools** are excellent but narrow and dated in shape. RomRaider and EcuFlash
cover Subaru and Mitsubishi well; TunerPro is generic but manual; VW_Flash is a VAG-specific
command-line tool; SavvyCAN is for reverse engineering, not tuning. All of them assume a
laptop wired to the OBD port, and none of them know anything about a gauge on your dash.

**Aftermarket gauges** are closed boxes. They show what the vendor decided to show, in the
style the vendor chose, and they cannot display a signal you discovered yourself last
weekend.

So there is no open system that is simultaneously **car-agnostic**, **permanently installed**
rather than laptop-tethered, **multi-display**, and built on a declarative data model that
serves live gauges, log analysis and ROM tables from one foundation.

> **A signal dictionary and a ROM definition are the same *kind* of artifact** — a
> declarative description that turns raw bytes into named values with units and scaling. One
> describes bytes arriving in a CAN frame; the other describes bytes sitting in a flash
> image. Build the *units, expressions and type system* once and properly, and the live
> gauge, the datalog viewer and the 3D fuel map editor share a foundation.

They are not one artifact. There are three, and conflating them would serve none of them:

| | Contents |
|---|---|
| **`VehicleProfile`** | Frame IDs, bit offsets, byte order, signedness, multiplexing, invalid values, timeouts, diagnostic addresses, PID/UDS requests, polling constraints. **Use DBC** — don't invent a format. |
| **`SignalDictionary`** | The wire contract: slots, units, log rates, max age, acquisition grouping. Derived from a profile plus a selection. |
| **`RomDefinition`** | Address spaces, axes, table dimensions, expressions, checksums, variants, patches, inter-table dependencies. RomRaider XML / TunerPro XDF. |

What carries across is the shared units/expression layer and the discipline of keeping every
description declarative, versioned and content-addressed. That is why the schema work in
phase 1 matters more than it appears to at the time.

## The system

Four device types. One is special; the rest are consumers.

| | | |
|---|---|---|
| **A** | **Bridge** | Plugs into the OBD-II port. The **only** device with a vehicle CAN connection, the sole publisher of telemetry, the run logger, and the network manager. Lives in the car permanently. |
| **B** | **Host link** | A radio-to-USB tether to the desktop app. **No CAN hardware.** Issues membership certificates on behalf of the owner key. Grows into a standalone controller in phase 3. |
| **C** | **Display** | 466×466 round AMOLED gauge, 2–8 of them around the dash. **Each runs ESP-NOW and subscribes directly** — there is no wired bus and no head node. Touch, multiple views. |
| **D** | **TPMS** | 315/433 MHz receiver. **Reports to device A over pairwise `ctl`; A republishes.** Phase 2. |

Plus a **desktop application** (Electron) and an **owner signing key** that decides which
devices are allowed to exist.

Topology, provisioning and protocol diagrams are in
[`docs/12-system-overview.md`](docs/12-system-overview.md). The byte-level wire format is
[`docs/14-wire-format.md`](docs/14-wire-format.md), which is normative.

## Vocabulary

Terms used precisely throughout the repo. If you're an agent working here, use these words
the way they're defined:

| Term | Meaning |
|---|---|
| **`rt` plane** | Real-time telemetry. Broadcast, **lossy by design**, 20–60 Hz, latest-value-wins, **never retransmitted**. Advisory only. |
| **`ctl` plane** | Control. Unicast, **reliable**, fragmented with bounded ARQ. Dictionary, layouts, images, provisioning, firmware. |
| **Vehicle profile** | A DBC plus a diagnostic companion file: how to get bytes off *this* car's bus. Upstream of the signal dictionary. |
| **Signal dictionary** | The declarative map from wire bytes to named, scaled, engineering-unit signals. Identified by the SHA-256 of its canonical serialization. |
| **`dict_id`** | The 1-byte, session-bound dictionary identifier in every `rt` frame, assigned by device A and bound to that full hash at join. |
| **Slot** | A signal's fixed index within a topic. **Append-only, never renumbered, never reused.** |
| **Topic** | A group of signals published together. |
| **Acquisition group** | Signals sampled at the same instant, carrying their own age. Freshness is per group, never per frame. |
| **Owner** | The offline signing key that decides which devices may exist. Acts rarely; needs a UI. |
| **Manager** | Device A. Runs the live network: roster, address leases, group key, schema, time base. Acts continuously; **has no UI**. |
| **`capabilities`** | What a device *says* it can do. Self-declared. For feature negotiation. **Not trustworthy.** |
| **`grants`** | What a device is *allowed* to do. Signed into its certificate by the owner, **enforced by device A**. |
| **ROM definition** | Phase 3. A *sibling* of the signal dictionary, not the same artifact. |

---

## Phase 1 — Read, stream, display

**Goal: understand what the car is saying, everywhere you want to see it.**

- Device A reads the vehicle CAN bus (classic CAN and CAN-FD), decodes OBD-II PIDs over
  ISO-TP, and timestamps every acquisition at the moment it happens.
- It publishes telemetry as an encrypted ESP-NOW broadcast that any number of subscribers
  consume simultaneously. Losing a frame is fine — another arrives 16 ms later.
- **Type-C displays each subscribe over ESP-NOW directly.** No wired bus, no head node, no
  position discovery. Layouts bind to a display's stable device ID.
- Device B relays telemetry to a desktop application over USB.
- Device A also speaks **SLCAN and GVRET over its own USB port**, so SavvyCAN, `can-utils`
  and python-can work against your car from day one — before any of the bespoke software is
  good.
- **Device A records runs when logging is enabled** (enabled from a device B) — the selected
  metrics, in engineering units, regardless of whether any remote consumer is connected. The
  logger is a permanent *local subscriber* in the sampling planner. Plus a rolling raw-CAN
  buffer that a marker can dump when something interesting happens.
- Devices are commissioned over USB with certificates, join the network without human
  involvement, and are authorised by signed grants rather than by what they claim to be.

**Phase 1 is done when** you can drive the car with three gauges live on the dash, a datalog
recording, and add a new signal to the system without reflashing a single display.

That last clause is the real acceptance test. It's what the dictionary indirection buys, and
it's what makes phases 2 and 3 tractable.

## Phase 2 — Write

**Goal: put bytes into the car, safely.**

- Send an ECU image or a fuel map from the desktop to device A over the reliable `ctl`
  plane, with a whole-object hash and an **ECU-image-key signature** verified on device A
  itself — not on the host that sent it.
- Device A performs the UDS sequence: programming session, `SecurityAccess` seed/key,
  `RequestDownload`, `TransferData`, `RequestTransferExit`, checksum routine, reset.
- **Read and archive first.** Phase 2 splits into **2a (read the existing image and store
  it)** and **2b (write)**. 2a is safe, immediately useful, and exercises the entire
  transport. Ship it first.
- Device D arrives: TPMS reception at 315/433 MHz, reporting to device A over `ctl`.

**The honest framing:** the ESP32 side is the easy part. The real work is obtaining the
`SecurityAccess` algorithm and checksum routines for your specific ECU, and on newer units
getting past signed images. That is car-specific reverse engineering, and prior art like
`bri3d/VW_Flash` and `Simos18_SBOOT` shows its true shape.

**Prerequisites that are not optional:** a bench ECU on a harness (never develop flashing
against a car you drive), the CAN mode ladder in
[`docs/15-can-modes.md`](docs/15-can-modes.md), a vehicle-stationary interlock, and a
verified archive of the original image before the first erase command.

## Phase 3 — Tune

**Goal: close the loop — the same system that shows you the data helps you change it.**

An open alternative to EcuFlash, RomRaider and the commercial suites, built on the data
model phase 1 established.

### ROM definitions

Import existing community formats — **RomRaider/EcuFlash XML** and **TunerPro XDF** — which
between them cover a large body of community work (`sostisoft/ecu-definitions` alone carries
hundreds of each).

> ⚠️ **Licensing:** RomRaider is GPL. The *format* is fine to read and write, but lifting its
> parsing code would make the combined work GPL. Definition *files* have their own licensing.
> See [`docs/00-decisions.md`](docs/00-decisions.md) D-012 before borrowing anything.

### Map editing

- 2D and 3D table editing with surface visualisation — fuel, ignition, boost, cam timing.
- Table **diff and compare** between ROM versions.
- **Checksum correction on save**, per platform. A ROM with a stale checksum bricks or
  refuses to run, and this is the most common way an amateur tool damages something.
- Undo history and a revision log tied to the archived original from phase 2a.

### Log analysis — where the phase 1 investment pays off

Every datalog is already in engineering units with per-acquisition timestamps:

- **Hit-count heatmap over a table** — where the engine actually spent its time. Tuning cells
  you never visit is wasted effort.
- **Lambda error binned by RPM × load**, producing a suggested per-cell correction — the
  VE-analyse workflow MegaLogViewer and MaxxECU popularised.
- **Knock and ignition-retard events plotted onto the spark table**, so a timing problem has
  a location and not just a timestamp.
- **Before/after comparison** across sessions, and a virtual dyno from RPM, gear ratio and
  vehicle mass.

### Live tuning and untethered operation

- Where the platform supports it, adjust and observe without a full reflash cycle.
- **Device B becomes a standalone controller** — its own display, its own storage, able to
  log and flash with no laptop present. The provisioning ceremony was designed so a device
  with a screen and a button can run it, precisely so this doesn't force a security redesign.

---

## Non-goals and known limitations

### Non-goals

- **Not a dealer diagnostic tool.** No attempt at every ECU, every DTC database, every
  manufacturer-specific service.
- **Not a cloud product.** No accounts, no telemetry-to-a-server, no subscription.
- **Not an emissions-defeat tool.** Modifying emissions-related ECU function is regulated in
  most jurisdictions. The project won't ship features whose only purpose is defeating
  emissions controls.
- **Not a way around manufacturer security gateways.** FCA SGW, VAG SFD and BMW certificate
  auth block active functions by design. We don't circumvent them.
- **Not a safety-critical system.** Nothing here should be load-bearing for driving the car.

### Known limitation: `rt` is not protected against enrolled devices

Stated plainly, because it is a deliberate v1 trade and not an oversight:

> **Phase 1 protects against outsiders, but not against malicious or compromised enrolled
> devices.**

The `rt` plane uses a shared group key. AEAD authenticates that a packet came from *some*
key holder, not *which* one — so any enrolled device can forge telemetry that every other
device will accept. Device A being the sole legitimate publisher does not change this;
displays hold the key too.

**The consequence is not trivial.** A false coolant, oil-pressure, boost or RPM reading can
influence what a driver does — keep driving an overheating engine, lean on boost they believe
is safe. Invariant 12 bounds it to *misleading information* rather than *triggered action*,
which is a meaningful reduction, not an elimination.

Nor is physical extraction the only route in. Secure boot and flash encryption protect the
boot chain; they do not protect a running application from its own bugs, a compromised
dependency, or a malicious update.

**Upgrade path:** TESLA (delayed key disclosure) gives authenticated broadcast at one MAC per
packet plus a disclosure delay, and the loose time sync it needs already exists. Deferred,
not dismissed. See [`docs/05-security.md`](docs/05-security.md).

## Invariants

Rules that hold across every phase. Breaking one is a bug regardless of what it enables.

1. **Never render or act on data you cannot prove you understand.** Unknown dictionary →
   fetch it or show nothing. A gauge showing the wrong units is worse than a blank one.
2. **Stale data is a failure state, not a value.** Freshness is evaluated **per acquisition
   group**, not per frame — frames keep flowing while one signal goes stale. A widget whose
   group exceeds its declared `max_age_ms` shows no-data, never a frozen last reading.
3. **`rt` is never retransmitted.** A late telemetry value is worse than none.
4. **`ctl` never starves `rt`.** A firmware upload must not stutter a tachometer.
5. **Device A powers on in listen-only mode** and cannot transmit until a **hardware** TX
   gate is physically enabled — an OR gate on the transceiver's TXD line, not a GPIO a
   firmware bug can ignore. Diagnostic polling is the normal mode and is *firmware*-limited
   to diagnostic IDs: a policy, not a hardware guarantee. See
   [`docs/15-can-modes.md`](docs/15-can-modes.md).
6. **Authority is granted, never claimed.** A device's certificate says what it may do;
   device A enforces it. Role fields, MAC addresses and leased addresses are not
   authorisation.
7. **Slots are append-only.** Never renumbered, never reused. Changing a signal's unit or
   meaning is a rename, not an edit.
8. **Layouts reference signals by name, never by slot index**, and bind to a device's stable
   ID, never to its leased address.
9. **Nothing above the `link` layer knows which link it's running on.** That's what makes the
   stack testable on a laptop.
10. **Read and archive before you write.** Every phase-2 flash is preceded by a verified,
    stored copy of what was there.
11. **Every log records the dictionary that decodes it** — the full hash, and the dictionary
    itself in content-addressed storage. A hash is not the data.
12. **`rt` is advisory only. Nothing delivered on `rt` may trigger an action.** Anything that
    causes something to happen travels on authenticated pairwise `ctl`. This bounds the
    consequence of the limitation above.
13. **A `ctl` stream either completes and verifies, or fails explicitly with a reason.**
    Never silent, never infinite retry — least of all during an ECU programming session.

## Where to read next

| | |
|---|---|
| [`docs/12-system-overview.md`](docs/12-system-overview.md) | **Technical front door** — components, diagrams, provisioning, protocol, build order. Current state. |
| [`docs/14-wire-format.md`](docs/14-wire-format.md) | **Normative byte-level specification.** Wins over every other document |
| [`docs/15-can-modes.md`](docs/15-can-modes.md) | Device A's four CAN modes and the TX gate |
| [`docs/00-decisions.md`](docs/00-decisions.md) | Append-only decision history. Read before proposing a change |
| [`docs/01-feasibility.md`](docs/01-feasibility.md) | Risk register |
| [`README.md`](README.md) | Index of all documents |

**Status:** design phase. No firmware yet. Build order is in
[`docs/12-system-overview.md`](docs/12-system-overview.md) §7. The top blocking question is
Q1 in [`docs/08-open-questions.md`](docs/08-open-questions.md): **pick one exact vehicle.**
