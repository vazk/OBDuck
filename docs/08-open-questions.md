# Open questions

Ordered by how much the answer changes the design. The top five actually block decisions.

## Blocking

### Q1. Which vehicle(s)? Year, make, model. — **TOP BLOCKING QUESTION**

> **STILL OPEN, and D-021 escalates it.** "Pre-2015 and 2015–2020 mixed, possibly newer"
> defers this rather than answering it. **Pick one exact vehicle, one diagnostic bus, one ECU
> part number and one protocol** before generalising. Everything downstream hangs on it:
> CAN-FD or not, gateway or not, which UDS dialect, which `VehicleProfile` DBC to start
> from, and whether any `RomDefinition` exists for phase 3.

This is the single highest-leverage question in the project and it determines:
- **CAN-FD or not** (R-01) — whether device A needs an MCP2518FD.
- **Security gateway** (R-03) — whether phase 2 writes are possible at all through the
  OBD port. FCA since ~2017, VAG SFD, BMW cert-based auth all block active functions.
- **DoIP** — if diagnostics moved to Ethernet, ESP32-S3 cannot do it at all (no MAC).
- Whether you get rich data from standard OBD-II PIDs or need manufacturer-specific
  addressing (which changes how much of `obd/` is generic vs car-specific).

If it's a pre-2015 car with a 500 kbit/s classic-CAN diagnostic bus, everything gets easier.

### Q2. Phase 2: whose ECU, and is it a stock ECU or a standalone/aftermarket one?
"Flash the ECU" means completely different things for:
- **Stock OEM ECU** — UDS security access with a seed/key algorithm you must obtain,
  per-block checksums, possibly RSA-signed images, real bricking risk.
- **Aftermarket/standalone** (MegaSquirt, Haltech, Link, Speeduino, ECUMaster) — usually a
  documented or reverse-engineerable serial protocol, far lower risk, often *not* UDS at
  all. Speeduino in particular is open source.
- **Piggyback/fuel-map only** — a much smaller problem than a full firmware flash.

If it's the third or an open standalone, phase 2 drops from "high risk" to "medium".

### Q3. How many type-C displays, realistically? And are they co-located?
- ≤4, all in one dash pod → the chain is a nice-to-have; ESP-NOW broadcast alone is enough,
  and the chain mainly saves you cabling power separately.
- 6+, or spread around the cabin → the chain and its power budget become a real design
  constraint, and you need to think about USB-C current limits per hop.

### Q4. Is the laptop link always present, or is device A expected to run standalone?
Device B is the natural **network owner** (it has a UI and a keyboard, so it can run the
provisioning ceremony). But if the normal driving configuration is "device A + displays,
no laptop", then:
- Provisioning is a bench/garage activity, done once — fine, and it makes the USB-cable
  ceremony (`05-security.md`) even more clearly right.
- Device A must own the time base, the schema, and the chain layout policy independently,
  with the laptop only as a configuration tool. That's a small but real change to who
  holds what state.

### Q5. Logging: does device A need to record to SD/flash when no consumer is connected?

> **ANSWERED — yes (D-015, revised by D-016).** Device A logs **decoded signals only**, with
> raw CAN captured on demand from a rolling PSRAM buffer. SD recommended (not forced), plus
> an RTC and holdup capacitance. Retrieval via device B over ESP-NOW works at these rates.

This changes device A's hardware (SD slot or a bigger flash), its power profile (can't sleep
while logging), and adds a whole "download the log" flow on the control plane. Cheap to
include now, annoying to add later.

## Design decisions I'd like your call on

### Q6. The "we need" sentence in your phase-1 list was cut off.
Your outline ends with "phase #1: we need" — what was that going to be?

### Q7. ESP-NOW only, or ESP-NOW + on-demand Wi-Fi for bulk?

> **REOPENED (D-016).** I had justified this partly on bulk log retrieval; decoded-only
> logging removed that justification. The remaining case is **phase 2 alone** — a 2–8 MB ECU
> image is 40–160 s over ESP-NOW versus seconds over TCP. Probably still worth building;
> decide it on phase 2's merits.

Pushing a multi-megabyte ECU image through ESP-NOW takes minutes (see the table in
[`14-wire-format.md`](14-wire-format.md)); over a temporary SoftAP+TCP link it takes seconds and you get TCP's
reliability for free. Adding `link_wifi_tcp` as a fourth link implementation is cheap
*if the link abstraction exists from day one*, expensive to retrofit. My recommendation is
to build the abstraction now and implement Wi-Fi in phase 2.

### Q8. Touch input on the displays — in scope?
Most of the 466×466 AMOLED boards have capacitive touch. If displays can change their own
layout or acknowledge alerts, the chain needs a working upstream path and the control plane
needs input events. If they're pure displays, a lot of that disappears. Decide before you
design the chain protocol.

### Q9. Is the Electron app a dev tool or a product?
A CAN reverse-engineering workbench (plots, raw frame view, DBC editing) and a polished
end-user dashboard are different applications. If it's a dev tool, lean hard on SavvyCAN
compatibility and build much less. If it's a product, the gauge-layout editor becomes a
major workstream in its own right.

### Q10. Secure Boot v2 and flash encryption — production or not?
These are **one-way eFuse burns**. Decide before you build a batch of boards. My
recommendation: leave them off for dev units, define a production build config that enables
them, and never mix the two batches.

### Q11. Do the displays need to work without device A present?
A demo/attract mode, a "waiting for vehicle" state, a self-test — these are worth defining
early because they're the states you'll spend all your bench time looking at.

## Things I'd like to confirm before writing code

- **Which AMOLED board are you actually buying?** (Waveshare CO5300 vs LilyGO SH8601.)
  Panel bringup is the most board-specific work in the project and I'd rather target one.
- **Do you have a bench ECU / CAN simulator**, or will early development be against a real
  car? This strongly affects how cautious the phase-1 firmware needs to be.
- **Is anyone else working on this with you?** It changes how much the protocol needs to be
  documented and versioned up front versus evolved informally.
