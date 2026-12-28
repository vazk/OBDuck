# OBDuck — what we're building and why

*This document is the front door. It describes the accepted **target architecture and
capability direction**, not the exact feature list of the next hardware release. It is
rewritten in place whenever that direction changes; history lives in
[`docs/00-decisions.md`](docs/00-decisions.md), and concrete release scope lives in
[`rollout/`](rollout/README.md).*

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

The **2014 Subaru WRX STI is the primary reference profile, not hardcoded product logic**.
Firmware and the console consume a `VehicleProfile` as an input artifact. Supporting another
vehicle should normally mean adding a reviewed profile to a growing database. A new firmware
driver—and possibly a different A hardware variant—is needed when the vehicle introduces an
electrical interface, protocol, checksum, or acquisition behavior the existing engines do
not implement. A profile cannot turn CAN hardware into a K-line or J1850 interface.

## The system

### Two roadmaps, different jobs

The names in this repository are deliberately not interchangeable:

| Axis | Names | Meaning |
|---|---|---|
| Capability roadmap | **Phase 1 / 2 / 3** | What the system eventually learns to do: observe, write, then tune. |
| Delivery roadmap | **MVP / V1 / optional V2** | The smallest concrete releases used to build and validate it, beginning with one 2014 STI. |

An MVP/V1/V2 omission is not automatically an end-system rejection. For example, V1 is
classic CAN and has no TPMS or Wi-Fi/IP path; the architecture still permits an FD-capable A
variant, a future TPMS service tool, and a measured-need bulk transport. Conversely, the safety
invariants below apply regardless of release.

Four device types. One is special; the rest are consumers.

| | | |
|---|---|---|
| **A** | **Hub** | Plugs into the vehicle diagnostic connector. The **only** device with a vehicle-bus connection, the sole legitimate publisher of telemetry, the run logger, and the network manager. The first variants use classic CAN; named future targets may require CAN FD, K-line, J1850, or an OEM interface. Lives in the car permanently. |
| **B** | **Bridge** | In MVP it only receives the Hub's telemetry and serves it to the Console over USB. V1's B is a radio-to-USB courier with no CAN hardware or inherent authority. A later B may gain a display, storage, and the explicitly provisioned project-administrator service; authority comes from credentials and permissions, never from being type B. |
| **C** | **Gauge** | Round AMOLED display, 2–8 around the dash; the current board is 466×466. **Each normally runs ESP-NOW and subscribes directly.** It may query authenticated status but never controls Hub streaming, logging, plans, or CAN behavior. There is no wired display bus in MVP/V1; a wired fallback is conditional on measured RF failure. Touch, multiple views. |
| **D** | **Optional service tool** | The first candidate discovers TPMS sensor IDs and sends typed observations to the Console through B or to A for staging. The Console confirms the wheel mapping and asks A to perform the vehicle-specific ECU registration. D has no vehicle-bus or ECU-write authority. It is not in the current rollout. |

Plus the **Console**, initially a desktop application built with Electron. In the private
MVP/V1 trust profile, the Console and device A share a project-administration key that
encrypts and authorizes roster changes end
to end; V1 B never receives it. A future standalone B may host that administrator function
only through an explicit ownership transfer/provisioning flow.

Topology, provisioning and protocol diagrams are in
[`docs/12-system-overview.md`](docs/12-system-overview.md). Frozen byte-level rules and
candidate/profile gates are in [`docs/14-wire-format.md`](docs/14-wire-format.md); candidate
sections become normative only after their stated spike or trigger is accepted.

## Vocabulary

Terms used precisely throughout the repo. If you're an agent working here, use these words
the way they're defined:

| Term | Meaning |
|---|---|
| **`rt` plane** | Real-time telemetry. Broadcast, **lossy by design**, 20–60 Hz, latest-value-wins, **never retransmitted**. Advisory only. |
| **`ctl` plane** | Control. Unicast, **reliable**, fragmented with bounded ARQ. Commands and typed objects such as dictionaries, display bundles, logs and firmware. |
| **Vehicle profile** | A DBC plus a diagnostic companion file: how to get bytes off *this* car's bus. Upstream of the signal dictionary. |
| **Signal dictionary** | The declarative map from wire bytes to named, scaled, engineering-unit signals. Identified by the SHA-256 of its canonical serialization. |
| **Dictionary binding** | Every RT value is bound to the full content identity of its signal dictionary. If the fixed-layout RT fallback is selected, `dict_id` is its 1-byte session-bound representation; nanopb RT may use a different measured encoding. |
| **Slot** | A signal's fixed index within a topic. **Append-only, never renumbered, never reused.** |
| **Topic** | A group of signals published together. |
| **Acquisition group** | Signals sampled at the same instant, carrying their own age. Freshness is per group, never per frame. |
| **Manager** | Device A. Runs the live network: roster, logical addresses, group key, schema, time base. Acts continuously; **has no UI**. |
| **Project administrator** | The explicitly trusted service/UI that authorizes membership and permissions. Electron holds this role in MVP/V1; a future standalone B may be provisioned to hold it. |
| **`capabilities`** | What a device *says* it can do. Self-declared. For feature negotiation. **Not trustworthy.** |
| **`permissions`** | What a provisioned device is allowed to do. Stored in A's authenticated roster and **enforced by device A**. |
| **ROM definition** | Phase 3. A *sibling* of the signal dictionary, not the same artifact. |
| **Gauge style** | A compiled way of drawing a Gauge widget, generated from `schema/gauge_styles/`. A display bundle names one; it never carries a style's geometry. |
| **Palette** | A style's colour set and value font, carried inline in the display bundle. A style has several. |
| **Widget kind** vs **gauge type** | A kind (`dial`, `number`, `columns`, …) is what the firmware draws. A gauge type is a Console preset: one kind with settings, or a recipe of several widgets. |
| **Display profile** | A panel's identity and geometry, such as the 1.43 inch board with a CO5300. Not the vehicle profile. |

---

## Phase 1 — Read, stream, display

**Goal: understand what the car is saying, everywhere you want to see it.**

- Device A reads the target vehicle bus, performs the diagnostic exchanges required by its
  `VehicleProfile` (including ISO-TP where needed), and timestamps every acquisition at the
  moment it happens. The first rollout target is the 2014 Subaru WRX STI on classic CAN; a
  later A hardware variant may add CAN FD for a named vehicle that requires it.
- It publishes telemetry as an encrypted ESP-NOW broadcast that any number of subscribers
  consume simultaneously. Losing a frame is fine — another arrives 16 ms later.
- **Type-C displays each subscribe over ESP-NOW directly in the planned topology.** MVP/V1
  has no wired bus, head node, or position discovery; a wired fallback is activated only by
  failed installed-car RF targets. Layouts bind to a display's stable device ID regardless
  of link.
- **The Console is the sole Hub runtime-command authority in MVP/V1.** Gauges may verify the
  Hub and query status but cannot mutate streaming, logging, telemetry plans, CAN modes, or
  poller state. V1 B carries Console commands without gaining authority. A later standalone
  Controller derived from B requires an explicit controller credential and permission grant.
- **A provisioned Hub starts RT automatically on each normal boot** after validating its
  active profile, dictionary, and stored telemetry plan. Console `SetStreaming` is a
  current-boot override, not a persisted setting. CAN transmit mode remains independent and
  logging never auto-starts. This is what lets the Gauges operate without a laptop.
- Device B can relay telemetry to the Console over USB. It can also deliver typed
  display bundles—layouts, backgrounds and gauge styles—directly to C over reliable `ctl`.
  Receivers stage, hash and atomically activate complete objects; B is a courier, not an
  authority.
- Device A also speaks **SLCAN over its own USB port**, so `can-utils`, python-can, and
  compatible SavvyCAN setups work against the car from day one. This standard raw-CAN
  interface is separate from the Console's COBS-framed product protocol.
- **Device A records runs only when logging is explicitly started** — the selected
  metrics, in engineering units, regardless of whether any remote consumer is connected. The
  logger is a local subscriber in the sampling planner only while the command is active. Raw
  CAN capture remains available to development tools through A's USB CAN interface.
- The current private-fleet rollout commissions MVP devices over USB and adds displayed-code
  PAKE through B for V1 C devices; see the
  [MVP USB protocol](docs/17-mvp-usb-protocol.md) and
  [V1 wireless provisioning](docs/16-v1-wireless-provisioning.md). The target
  architecture keeps enrollment and authorization behind a replaceable trust profile so a
  later public/multi-owner deployment can add certificates and a public-key join without
  changing RT/CTL semantics.

**Phase 1 is done when** you can drive the car with three gauges live on the dash, a datalog
recording, and add a new signal to the system without reflashing a single display.

That last clause is the real acceptance test. It's what the dictionary indirection buys, and
it's what makes phases 2 and 3 tractable.

## Phase 2 — Write

**Goal: put bytes into the car, safely.**

- The Console sends an end-to-end authenticated critical maintenance-transfer request to A;
  an ordinary B may relay it but cannot create it. A later explicitly credentialed Controller
  derived from B may become the requester. A stops `rt` and logging cleanly, keeps
  authenticated `ctl` and status alive, and receives exactly one declared ECU package into
  inactive staging.
- The package carries a whole-object hash and an **ECU-image-key signature** verified on
  device A itself—not on B or the host. Receiving and staging it does not enable CAN
  transmission.
- Device A performs the UDS sequence: programming session, `SecurityAccess` seed/key,
  `RequestDownload`, `TransferData`, `RequestTransferExit`, checksum routine, reset.
- **Read and archive first.** Phase 2 splits into **2a (read the existing image and store
  it)** and **2b (write)**. 2a is safe, immediately useful, and exercises the entire
  transport. Ship it first.
- Optional service tools such as a future TPMS-ID reader send typed findings over
  authenticated `ctl`; they do not publish `rt` or write the vehicle. The Console confirms
  the requested change and A alone performs any vehicle-specific ECU registration. The TPMS
  tool is not required for this phase and is not in the current rollout.

**The honest framing:** the ESP32 side is the easy part. The real work is obtaining the
`SecurityAccess` algorithm and checksum routines for your specific ECU, and on newer units
getting past signed images. That is car-specific reverse engineering, and prior art like
`bri3d/VW_Flash` and `Simos18_SBOOT` shows its true shape.

**Prerequisites that are not optional:** a bench ECU on a harness (never develop flashing
against a car you drive), the CAN mode ladder in
[`docs/15-can-modes.md`](docs/15-can-modes.md), a fresh OFF-to-ON transition of A's guarded
`PROGRAM_ENABLE` switch, a vehicle-stationary interlock, and a verified archive of the
original image before the first erase command.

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
  log and flash with no laptop present. If it takes over project administration, that happens
  through explicit credential transfer; the type-B role itself grants no authority.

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

Stated plainly, because it is a deliberate private-fleet/V1 trade and not an oversight:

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
4. **`ctl` never accidentally starves `rt`.** A display-asset or firmware upload must not
   stutter a tachometer. ECU maintenance is the explicit exception: A announces maintenance,
   stops `rt` deliberately, and keeps status alive over `ctl`.
5. **Device A powers on in listen-only mode** and cannot transmit until a **hardware** TX
   gate is physically enabled — an OR gate on the transceiver's TXD line, not a GPIO a
   firmware bug can ignore. Diagnostic polling is the normal mode and is *firmware*-limited
   to diagnostic IDs: a policy, not a hardware guarantee. See
   [`docs/15-can-modes.md`](docs/15-can-modes.md). ECU programming additionally requires a
   fresh transition of the guarded `PROGRAM_ENABLE` switch, but that firmware-sensed switch
   is operator consent—not the electrical security boundary.
6. **Authority is granted, never claimed.** A device's permissions come from an
   authenticated enrollment policy and A enforces them. In MVP/V1 that policy is the
   Electron-authorized symmetric roster; a later trust profile may use signed certificates.
   Capability fields, roles, MAC addresses and logical addresses are not authorization.
7. **Slots are append-only.** Never renumbered, never reused. Changing a signal's unit or
   meaning is a rename, not an edit.
8. **Layouts reference signals by name, never by slot index**, and bind to a device's stable
   ID, never to its logical address.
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
14. **Received objects are staged before use.** A display bundle, firmware image or ECU
    package becomes active only after type, bounds, compatibility and whole-object hash
    checks pass; interrupted transfer leaves the previous object intact.

## Where to read next

| | |
|---|---|
| [`docs/12-system-overview.md`](docs/12-system-overview.md) | **Technical front door** — components, diagrams, provisioning, protocol, build order. Current state. |
| [`docs/14-wire-format.md`](docs/14-wire-format.md) | Frozen byte-level rules plus explicitly labelled candidate/profile gates |
| [`docs/15-can-modes.md`](docs/15-can-modes.md) | Device A's four CAN modes and the TX gate |
| [`docs/16-v1-wireless-provisioning.md`](docs/16-v1-wireless-provisioning.md) | V1 displayed-code PAKE, staged roster transaction, repair and recovery |
| [`rollout/README.md`](rollout/README.md) | **What is actually built in MVP, V1, and V2** |
| [`docs/00-decisions.md`](docs/00-decisions.md) | Append-only decision history. Read before proposing a change |
| [`docs/01-feasibility.md`](docs/01-feasibility.md) | Risk register |
| [`README.md`](README.md) | Index of all documents |

**Status:** implementation, mid-MVP. The Hub, Gauge and receive-only Bridge firmware build for
esp32s3, and the host test suite, the schema toolchain and the Console run in `make ci`. The Hub
has received CAN on the car, and the Gauge, Bridge and the protocol bench have run on bench
boards; most of steps 5 to 7 is tested on the host only.
[`rollout/HANDOVER.md`](rollout/HANDOVER.md) is the status record and says what is built, what
no test proves, and what blocks the next step. Build order is in
[`docs/12-system-overview.md`](docs/12-system-overview.md) §7. The first vehicle is fixed as
the 2014 Subaru WRX STI; the next vehicle-specific task is documenting its exact diagnostic
bus, ECU part number, passive frames, and required requests.
