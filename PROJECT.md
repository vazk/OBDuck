# esp-obd2-ecosystem — what we're building and why

*This document is the front door. It's written to be read by a person picking up the repo
for the first time, and by an AI agent starting a session in it. If you read only one file,
read this one; [`docs/12-system-overview.md`](docs/12-system-overview.md) is the technical
companion.*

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

So there is no open system that is simultaneously: **car-agnostic**, **permanently
installed** rather than laptop-tethered, **multi-display**, and built on **one data model
that serves live gauges, log analysis and ROM tables alike**.

That last point is the actual thesis of this project, and it's worth stating plainly:

> **A signal dictionary and a ROM definition are the same *kind* of artifact** — a
> declarative description that turns raw bytes into named values with units and scaling. One
> describes bytes arriving in a CAN frame; the other describes bytes sitting in a flash
> image. Build the *units, expressions and type system* once and properly, and the live
> gauge, the datalog viewer and the 3D fuel map editor share a foundation.

**They are not one artifact, and an earlier draft of this document oversold that** (D-021).
There are three, and conflating them would serve none of them well:

| | Contents |
|---|---|
| **`VehicleProfile`** | Frame IDs, bit offsets, byte order, signedness, multiplexing, invalid values, timeouts, diagnostic addresses, PID/UDS requests, polling constraints. **Use DBC** — don't invent a format. |
| **`SignalDictionary`** | The wire contract: slots, units, log rates, max age, acquisition grouping. Derived from a profile plus a selection. |
| **`RomDefinition`** | Address spaces, axes, table dimensions, expressions, checksums, variants, patches, inter-table dependencies. RomRaider XML / TunerPro XDF. |

What genuinely carries across is the shared units/expression layer, and the discipline of
keeping the description declarative and versioned. That is why the schema work in phase 1
matters more than it appears to at the time.

## The system

Four device types. One is special; the rest are consumers.

| | | |
|---|---|---|
| **A** | **Bridge** | Plugs into the OBD-II port. The **only** device with a vehicle CAN connection, the sole publisher of telemetry, the run logger, and the network manager. Lives in the car permanently. |
| **B** | **Host link** | A radio-to-USB tether to the desktop app. **No CAN hardware.** Issues membership certificates. Grows into a standalone controller in phase 3. |
| **C** | **Display** | 466×466 round AMOLED gauge, 2–8 of them around the dash on a shared wire bus. Touch, multiple views. |
| **D** | **TPMS** | 315/433 MHz tyre-pressure sensor receiver. Phase 2. |

Plus a **desktop application** (Electron) and an **owner signing key** that decides which
devices are allowed to exist.

Topology, provisioning and protocol diagrams are in
[`docs/12-system-overview.md`](docs/12-system-overview.md).

## Vocabulary

Terms used precisely throughout the repo. If you're an agent working here, use these words
the way they're defined:

| Term | Meaning |
|---|---|
| **`rt` plane** | Real-time telemetry. Broadcast, **lossy by design**, 20–60 Hz, latest-value-wins, **never retransmitted**. |
| **`ctl` plane** | Control. Unicast, **reliable**, fragmented with ARQ and resume. Dictionary, layouts, images, provisioning, firmware. |
| **Signal dictionary** | The declarative map from wire bytes to named, scaled, engineering-unit signals. Source: `schema/signals.yaml`. Identified by `schema_hash`. |
| **Slot** | A signal's fixed index within a topic. **Append-only, never renumbered, never reused.** |
| **Topic** | A group of signals published together at one rate (e.g. `ENGINE_FAST`). |
| **Owner** | The offline signing key that decides which devices may exist. Acts rarely; needs a UI. |
| **Manager** | Device A. Runs the live network: roster, addressing, group key, schema, time base. Acts continuously; **has no UI**. |
| **`capabilities`** | What a device *says* it can do. Self-declared. For feature negotiation. **Not trustworthy.** |
| **`grants`** | What a device is *allowed* to do. Signed into its certificate by the owner, **enforced by device A**. |
| **Head display** | The one type-C device whose radio is active; it relays to the rest over the wire. Determined by wiring, not configuration. |
| **Vehicle profile** | A DBC plus a diagnostic companion file: how to get bytes off *this* car's bus. Upstream of the signal dictionary. |
| **ROM definition** | Phase 3. Addresses, axes, table dimensions, expressions, checksums, variants. RomRaider XML / TunerPro XDF. A *sibling* of the signal dictionary, not the same artifact. |
| **`dict_id`** | The 1-byte, session-bound dictionary identifier in every `rt` frame, assigned by device A and bound to the dictionary's full SHA-256 at join. |
| **Acquisition group** | Signals sampled at the same instant, carrying their own age. Freshness is per group, never per frame. |

---

## Phase 1 — Read, stream, display

**Goal: understand what the car is saying, everywhere you want to see it.**

- Device A reads the vehicle CAN bus (classic CAN and CAN-FD), decodes OBD-II PIDs over
  ISO-TP, and timestamps every frame at the moment of reception.
- It publishes telemetry as an encrypted ESP-NOW broadcast that any number of subscribers
  can consume simultaneously. Losing a frame is fine — another arrives 16 ms later.
- Type-C displays render gauges from that stream. 2–8 of them share a wire bus; they
  discover their own position from how they're cabled, and the app decides what each one
  shows.
- Device B relays telemetry to a desktop application over USB.
- Device A also speaks **SLCAN and GVRET over its own USB port**, so SavvyCAN, `can-utils`
  and python-can work against your car from day one — before any of the bespoke software
  is good.
- **Device A records runs when logging is enabled** (enabled from a device B) — the selected
  metrics, in engineering units, regardless of whether any remote consumer is connected. The
  logger is a permanent *local subscriber* in the sampling planner, which is what keeps it
  consistent with "A stops polling when the last subscriber lapses". Plus a rolling raw-CAN
  buffer that a marker can dump when something interesting happens. Those logs are what phase 3's tuning analysis consumes, so
  the recording format matters more than it looks: every run stores the `schema_hash` that
  decodes it.
- Devices are commissioned over USB with certificates, join the network without human
  involvement, and are authorised by signed grants rather than by what they claim to be.

**Phase 1 is done when** you can drive the car with three gauges live on the dash, a
datalog recording on the laptop, and add a new signal to the system without reflashing a
single display.

That last clause is the real acceptance test. It's what the schema indirection buys, and
it's what makes phases 2 and 3 tractable.

## Phase 2 — Write

**Goal: put bytes into the car, safely.**

- Send an ECU image or a fuel map from the desktop to device A over the reliable `ctl`
  plane, with a whole-object hash and an **owner signature** verified on device A itself —
  not on the host that sent it.
- Device A performs the UDS sequence: programming session, `SecurityAccess` seed/key,
  `RequestDownload`, `TransferData`, `RequestTransferExit`, checksum routine, reset.
- **Read and archive first.** Phase 2 splits into **2a (read the existing image and store
  it)** and **2b (write)**. 2a is safe, immediately useful, and exercises the entire
  transport. Ship it first.
- Device D arrives: TPMS reception at 315/433 MHz. It **reports to device A over pairwise
  `ctl`**, and A republishes — device A remains the sole `rt` publisher (D-019).

**The honest framing:** the ESP32 side of this is the easy part. The real work is obtaining
the `SecurityAccess` algorithm and checksum routines for your specific ECU, and on newer
units getting past signed images. That is car-specific reverse engineering, and prior art
like `bri3d/VW_Flash` and `Simos18_SBOOT` shows the true shape of it.

**Prerequisites that are not optional:** a bench ECU on a harness (never develop flashing
against a car you drive), a physical write-enable on device A, a vehicle-stationary
interlock, and a verified archive of the original image before the first erase command.

## Phase 3 — Tune

**Goal: close the loop — the same system that shows you the data helps you change it.**

This is where the project stops being a telemetry tool and becomes an open alternative to
EcuFlash, RomRaider and the commercial suites, built on a data model that phase 1 already
established.

### ROM definitions

Import and work with existing community definition formats — **RomRaider/EcuFlash XML** and
**TunerPro XDF** — which between them cover a large body of community work
(`sostisoft/ecu-definitions` alone carries hundreds of each). A definition gives you table
addresses, dimensions, axis definitions and scaling formulas: exactly the signal-dictionary
pattern, applied to flash instead of to a CAN frame.

> ⚠️ **Licensing note:** RomRaider is GPL. The *format* is fine to read and write, but
> lifting its parsing code into this project would make the combined work GPL. Definition
> *files* have their own licensing. See [`docs/00-decisions.md`](docs/00-decisions.md) D-012
> before borrowing anything.

### Map editing

- 2D and 3D table editing with surface visualisation — fuel, ignition, boost, cam timing,
  load axes, whatever the definition declares.
- Table **diff and compare** between ROM versions, so you can see exactly what a change did.
- **Checksum correction on save**, per platform. A ROM with a stale checksum bricks or
  refuses to run, and this is the single most common way an amateur tuning tool damages
  something.
- Undo history and a revision log tied to the archived original from phase 2a.

### Log analysis — where the phase 1 investment pays off

Every datalog recorded in phase 1 is already in the signal dictionary's engineering units,
with device-A timestamps. That makes the analysis that actually matters straightforward:

- **Hit-count heatmap over a table.** Overlay where the engine actually spent its time onto
  the fuel or spark map. Tuning cells you never visit is wasted effort; the map shows you
  where to look.
- **Lambda error binned by RPM × load**, producing a suggested correction per cell — the
  VE-analyse / autotune workflow that MegaLogViewer and MaxxECU popularised, applied to
  whatever table the definition names.
- **Knock and ignition-retard events plotted onto the spark table**, so a timing problem
  has a location rather than just a timestamp.
- **Before/after comparison** across log sessions, and a virtual dyno from RPM, gear ratio
  and vehicle mass.

### Live tuning and untethered operation

- Where the platform supports it, adjust and observe without a full reflash cycle.
- **Device B becomes a standalone controller** — its own display, its own storage, able to
  log and flash in the car with no laptop present. The provisioning ceremony was designed
  from the start so that a device with a screen and a button can run it, precisely so this
  step doesn't force a redesign of the security model.

---

## Non-goals

Stated explicitly, because knowing what *not* to build is half of keeping a project this
size tractable.

- **Not a dealer diagnostic tool.** No attempt to cover every ECU, every DTC database, or
  every manufacturer-specific service.
- **Not a cloud product.** No accounts, no telemetry-to-a-server, no subscription. Your car
  data stays on your hardware.
- **Not an emissions-defeat tool.** Modifying emissions-related ECU function is regulated in
  most jurisdictions. What you do with an open tool is your responsibility; the project
  won't ship features whose only purpose is defeating emissions controls.
- **Not a way around manufacturer security gateways.** FCA SGW, VAG SFD and BMW's
  certificate auth block active functions by design. We don't circumvent them.
- **Not a safety-critical system.** Nothing here should ever be load-bearing for driving the
  car. It reads, it displays, and in phases 2–3 it writes *with the engine off*.

## Invariants

Rules that hold across every phase. Breaking one is a bug regardless of what it enables.

1. **Never render or act on data you cannot prove you understand.** Unknown schema → fetch
   the dictionary or show nothing. A gauge showing the wrong units is worse than a blank one.
2. **Stale data is a failure state, not a value.** No `rt` frame for 500 ms → show "no data",
   never a frozen last reading.
3. **`rt` is never retransmitted. `ctl` never gives up.** A late telemetry value is worse
   than none; a 99%-delivered ECU image is worthless.
4. **`ctl` never starves `rt`.** A firmware upload must not stutter a tachometer.
5. **Device A powers on in listen-only mode** and cannot transmit until a **hardware** TX
   gate is physically enabled — an OR gate on the transceiver's TXD line, not a GPIO a
   firmware bug can ignore. Diagnostic polling is the normal mode and is *firmware*-limited
   to diagnostic IDs: a policy, not a hardware guarantee, and stated as such. ECU
   programming needs a second physical enable, a separately-keyed signed authorization, and
   vehicle interlocks. See [`docs/15-can-modes.md`](docs/15-can-modes.md).
6. **Authority is granted, never claimed.** A device's certificate says what it may do;
   device A enforces it. Role fields and MAC addresses are not authorisation.
7. **Slots are append-only.** Never renumbered, never reused. Changing a signal's unit or
   meaning is a rename, not an edit.
8. **Layouts reference signals by name, never by slot index.** This is what lets displays
   render signals that didn't exist when their firmware was built.
9. **Nothing above the `link` layer knows which link it's running on.** That's what makes
   the stack testable on a laptop and lets displays work on radio or wire identically.
10. **Read and archive before you write.** Every phase-2 flash is preceded by a verified,
    stored copy of what was there.
11. **Every log records the dictionary that decodes it** — the full hash, and the dictionary
    itself in content-addressed storage. A log replayed under the wrong dictionary produces
    silently wrong values: invariant 1, deferred by months. A hash is not the data.
12. **`rt` is advisory only. Nothing delivered on `rt` may trigger an action.** Anything
    that causes something to happen travels on authenticated pairwise `ctl`. This is what
    bounds the consequence of the group key's insider limitation — any key holder can forge
    a broadcast, so a forged broadcast must never be able to do more than paint a wrong
    pixel. See [`docs/05-security.md`](docs/05-security.md).
13. **A `ctl` stream either completes and verifies, or fails explicitly with a reason.**
    Never silent, never infinite retry — least of all during an ECU programming session.

## Where to read next

| | |
|---|---|
| [`docs/12-system-overview.md`](docs/12-system-overview.md) | **Technical front door** — components, diagrams, provisioning, protocol, serialization, build order |
| [`docs/14-wire-format.md`](docs/14-wire-format.md) | **Normative byte-level specification.** Wins over every other document |
| [`docs/15-can-modes.md`](docs/15-can-modes.md) | Device A's four CAN modes and the electrical TX gate |
| [`docs/00-decisions.md`](docs/00-decisions.md) | Every decision made so far, and why. Read before proposing a change |
| [`docs/01-feasibility.md`](docs/01-feasibility.md) | Risk register — the eleven things that can hurt this project |
| [`README.md`](README.md) | Index of all documents |

**Status:** design phase. No firmware yet. The build order is in
[`docs/12-system-overview.md`](docs/12-system-overview.md) §7.
