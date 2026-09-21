# OBDuck

A family of ESP32-S3 devices for reading (and, later, writing) a vehicle's diagnostic bus,
streaming telemetry over a secure ESP-NOW network, and rendering it on AMOLED gauge
displays and the desktop **Console** application.

> **Status:** implementation, mid-MVP. Both firmware applications build for esp32s3 and
> everything below runs in CI. **Nothing has run on hardware yet.**
> [`rollout/HANDOVER.md`](rollout/HANDOVER.md) says what is built and what no test proves.
> **New here? Read [PROJECT.md](PROJECT.md)** — what we're building, why, and the three phases.

`PROJECT.md` describes the target capability architecture. [`rollout/`](rollout/README.md)
defines the narrower MVP/V1/V2 delivery scope. A feature deferred from a release is not
automatically removed from the eventual system.

## Devices

| Type | Name | Role |
|---|---|---|
| **A** | **Hub** (`fw_hub`) | The only vehicle-bus endpoint and legitimate telemetry publisher; classic-CAN first, with named CAN-FD or legacy-diagnostic variants later |
| **B** | **Bridge** (`fw_bridge`) | V1 USB/radio courier; may later become a standalone controller through explicit administrator provisioning; no CAN hardware |
| **C** | **Gauge** (`fw_gauge`) | AMOLED display — 2–8 independently powered direct ESP-NOW listeners; may query status but has no Hub runtime/logging command authority; wired fallback only if RF measurements require it |
| **D** | TPMS Service Tool (`fw_tpms_tool`) | Optional future service-tool class; the first candidate reads TPMS sensor IDs for Console-approved ECU registration and is absent from the current rollout |

## Software targets

The repository name is the namespace. Target directories use a kind prefix plus a role:

```text
obduck/fw_hub
obduck/fw_bridge
obduck/fw_gauge
obduck/fw_tpms_tool       # conditional future target
obduck/app_console
obduck/lib_firmware      # shared ESP-IDF components
```

Inside the `obduck` repository these are root directories (`fw_hub/`, `app_console/`, and so
on); there is no redundant nested `obduck/obduck/` directory.

## Documents

| | |
|---|---|
| **[PROJECT.md](PROJECT.md)** | **What we're building and why** — motivation, phases 1–3, vocabulary, non-goals, invariants |
| **[12 — System overview](docs/12-system-overview.md)** | **Start here** — components, diagrams, provisioning, protocol, serialization, build order |
| [00 — Decision log](docs/00-decisions.md) | **What's been decided and why** — read with 01 |
| [01 — Feasibility & risk register](docs/01-feasibility.md) | Verdict, and the eleven things that can hurt you |
| [03 — Hardware](docs/03-hardware.md) | Peripheral budget, per-device BOM notes |
| [05 — Security](docs/05-security.md) | Threat model, identity, provisioning ceremony, phase-2 authorisation |
| [07 — Libraries](docs/07-libraries.md) | What to reuse, what to write |
| [08 — Open questions](docs/08-open-questions.md) | Remaining unknowns |
| [09 — Versioning & compatibility](docs/09-versioning.md) | Three version numbers, mismatch tiers, OTA ordering |
| [10 — Display UI & touch](docs/10-display-ui.md) | Board notes, graphics budget, views, interaction model |
| [11 — Addressing & roles](docs/11-addressing-and-roles.md) | Logical addressing, the manager role, granted vs advertised capabilities |
| [13 — Run logging](docs/13-logging.md) | SD on device A, power-loss survival, retrieval paths |
| **[14 — Wire format](docs/14-wire-format.md)** | Frozen byte-level rules, candidate RT fallback, trust-profile gates, and test vectors |
| [15 — CAN modes](docs/15-can-modes.md) | Device A's four modes and the TX gate |
| [16 — V1 wireless provisioning](docs/16-v1-wireless-provisioning.md) | Displayed-code PAKE through B, staged roster commit, repair and recovery |
| [17 — MVP USB product protocol](docs/17-mvp-usb-protocol.md) | Direct-USB framing, provisioning transactions, live data, logs, and local safety controls |
| **[rollout/](rollout/README.md)** | **What is actually built in MVP, V1, and V2** |
| [rollout/MVP-PLAN.md](rollout/MVP-PLAN.md) | Ordered MVP work packages, blocking spec gates, and who closes each open decision |
| [rollout/MVP_diagrams.md](rollout/MVP_diagrams.md) | MVP topology, direct USB split, provisioning, discovery, telemetry, and command flows |
| [archive/](docs/archive/) | Superseded analysis, kept for its reasoning |

## The short version

Phase 1 is feasible and not close to the limits of the hardware — your telemetry rates are
roughly 1% of what the links carry. The genuinely hard parts are the provisioning ceremony,
key lifecycle, and managing several firmware targets against one evolving protocol.

Three current-rollout decisions are worth making before any code. They do not prohibit the
conditional end-system extensions listed in `PROJECT.md`:

1. **Build for the 2014 STI first.** MVP uses the ESP32 TWAI controller plus SN65HVD230;
   V1 adds an automotive classic-CAN transceiver and qualified power design. A separate
   CAN-FD-capable A variant remains available for a later named vehicle.
2. **Split the protocol into two semantics**—lossy broadcast RT and reliable unicast CTL.
   CTL uses nanopb. The MVP spike tries nanopb for RT first and adopts the generated
   fixed-layout codec only if measured size/latency/allocation gates fail.
3. **Keep MVP provisioning on USB; make V1 display provisioning deliberate and wireless.**
   A hidden button opens a short window, C shows a one-time code, and Electron performs an
   end-to-end PAKE through B. Device A retains USB-C. A certificate/Noise profile is a
   conditional later extension for public, third-party, or multi-owner enrollment.

Phase 2 targets a stock OEM ECU, so its difficulty is almost entirely about obtaining the
`SecurityAccess` seed/key algorithm and checksum routines for your platform — not about the
ESP32, whose part is comparatively trivial. Split it into **2a: read and archive** (ship
this first) and **2b: write**. A bench ECU is a hard prerequisite. See D-003.
