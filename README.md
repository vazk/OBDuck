# esp-obd2-ecosystem

A family of ESP32-S3 devices for reading (and, later, writing) a vehicle's CAN bus,
streaming telemetry over a secure ESP-NOW network, and rendering it on AMOLED gauge
displays and a desktop application.

> **Status:** design phase. No firmware yet. Read `docs/` and answer `docs/08-open-questions.md`.

## Devices

| Type | Role |
|---|---|
| **A** | OBD-II bridge — CAN interface, the only publisher of vehicle telemetry |
| **B** | USB host link — bridges to the Electron app; owns the network's keys |
| **C** | AMOLED display head — subscribes to telemetry; daisy-chainable |
| **D** | TPMS receiver (phase 2) — 315/433 MHz |

## Documents

| | |
|---|---|
| [01 — Feasibility & risk register](docs/01-feasibility.md) | Verdict, and the eleven things that can hurt you |
| [02 — Architecture](docs/02-architecture.md) | Layers, the two planes, pub/sub, repo layout |
| [03 — Hardware](docs/03-hardware.md) | Peripheral budget, per-device BOM notes |
| [04 — Protocol](docs/04-protocol.md) | Framing, serialization, the RT frame, reliable transport |
| [05 — Security](docs/05-security.md) | Threat model, identity, provisioning ceremony, phase-2 authorisation |
| [06 — Daisy chain](docs/06-daisy-chain.md) | Chain transport options, role autodiscovery |
| [07 — Libraries](docs/07-libraries.md) | What to reuse, what to write |
| [08 — Open questions](docs/08-open-questions.md) | **Answer these first** |

## The short version

Phase 1 is feasible and not close to the limits of the hardware — your telemetry rates are
roughly 1% of what the links carry. The genuinely hard parts are the provisioning ceremony,
key lifecycle, and managing four firmware targets against one evolving protocol.

Three decisions are worth making before any code:

1. **Put an MCP2518FD on device A** so CAN-FD can never block you (ESP32-S3's internal TWAI
   is classic CAN only, and will emit error frames on an FD bus).
2. **Split the protocol into two planes** — a lossy broadcast real-time plane with a packed
   fixed-layout frame, and a reliable unicast control plane using nanopb — both generated
   from one schema shared with the Electron app.
3. **Provision over USB, not over the air.** Plugging a device into the laptop *is* the
   authorisation gesture; it removes the RF window where provisioning attacks live.

Phase 2's difficulty is almost entirely about your specific car, not about the ESP32.
See Q1 and Q2 in the open questions.
