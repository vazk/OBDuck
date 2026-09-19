# esp-obd2-ecosystem

A family of ESP32-S3 devices for reading (and, later, writing) a vehicle's CAN bus,
streaming telemetry over a secure ESP-NOW network, and rendering it on AMOLED gauge
displays and a desktop application.

> **Status:** design phase. No firmware yet.
> **New here? Read [PROJECT.md](PROJECT.md)** — what we're building, why, and the three phases.

## Devices

| Type | Role |
|---|---|
| **A** | OBD-II bridge — CAN interface, the only publisher of vehicle telemetry, and the network manager |
| **B** | USB host link — radio-to-USB tether for the Electron app (**no CAN hardware**); issues membership certificates; becomes a standalone controller in phase 3 |
| **C** | AMOLED display — subscribes to telemetry; 2–8 units on a shared CAN bus; touch, multiple views |
| **D** | TPMS receiver (phase 2) — 315/433 MHz |

## Documents

| | |
|---|---|
| **[PROJECT.md](PROJECT.md)** | **What we're building and why** — motivation, phases 1–3, vocabulary, non-goals, invariants |
| **[12 — System overview](docs/12-system-overview.md)** | **Start here** — components, diagrams, provisioning, protocol, serialization, build order |
| [00 — Decision log](docs/00-decisions.md) | **What's been decided and why** — read with 01 |
| [01 — Feasibility & risk register](docs/01-feasibility.md) | Verdict, and the eleven things that can hurt you |
| [02 — Architecture](docs/02-architecture.md) | Layers, the two planes, pub/sub, repo layout |
| [03 — Hardware](docs/03-hardware.md) | Peripheral budget, per-device BOM notes |
| [04 — Protocol](docs/04-protocol.md) | Framing, serialization, the RT frame, reliable transport |
| [05 — Security](docs/05-security.md) | Threat model, identity, provisioning ceremony, phase-2 authorisation |
| [06 — Display network](docs/06-daisy-chain.md) | Multi-drop bus, role autodiscovery by wiring |
| [07 — Libraries](docs/07-libraries.md) | What to reuse, what to write |
| [08 — Open questions](docs/08-open-questions.md) | Remaining unknowns |
| [09 — Versioning & compatibility](docs/09-versioning.md) | Three version numbers, mismatch tiers, OTA ordering |
| [10 — Display UI & touch](docs/10-display-ui.md) | Board notes, graphics budget, views, interaction model |
| [11 — Addressing & roles](docs/11-addressing-and-roles.md) | Logical addressing, the manager role, granted vs advertised capabilities |
| [13 — Run logging](docs/13-logging.md) | SD on device A, power-loss survival, retrieval paths |
| **[14 — Wire format](docs/14-wire-format.md)** | **Normative byte-level spec** — offsets, nonce construction, test vectors |
| [15 — CAN modes](docs/15-can-modes.md) | Device A's four modes and the electrical TX gate |

## The short version

Phase 1 is feasible and not close to the limits of the hardware — your telemetry rates are
roughly 1% of what the links carry. The genuinely hard parts are the provisioning ceremony,
key lifecycle, and managing four firmware targets against one evolving protocol.

Three decisions are worth making before any code:

1. **MCP2518FD + TCAN1043-Q1 on device A** — CAN-FD capability so newer cars can never
   block you, and the transceiver's INH pin gating the buck so the dongle doesn't drain
   the battery. (Decided: D-001, D-002.)
2. **Split the protocol into two planes** — a lossy broadcast real-time plane with a packed
   fixed-layout frame, and a reliable unicast control plane using nanopb — both generated
   from one schema shared with the Electron app.
3. **Provision over USB, not over the air.** Plugging a device into the laptop *is* the
   authorisation gesture; it removes the RF window where provisioning attacks live.

Phase 2 targets a stock OEM ECU, so its difficulty is almost entirely about obtaining the
`SecurityAccess` seed/key algorithm and checksum routines for your platform — not about the
ESP32, whose part is comparatively trivial. Split it into **2a: read and archive** (ship
this first) and **2b: write**. A bench ECU is a hard prerequisite. See D-003.
