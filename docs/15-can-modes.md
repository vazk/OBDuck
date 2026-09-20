# Device A CAN operating modes

## Scope

The ladder is the end-system safety model, not a requirement to ship ECU-write code in every
release. MVP/V1 implements the modes needed for passive capture, allowlisted diagnostics,
and local USB development. `MAINTENANCE_RX`, package staging, and mode 3 enter a rollout only
with the vehicle-specific ECU read/write track. Defining them early preserves the safety
boundary without adding dormant programming functionality to MVP/V1.

## The contradiction this resolves

Phase 1 requires device A to poll OBD-II PIDs, which means **transmitting** — request frames
to `0x7DF`/`0x7E0`, and ISO-TP flow-control frames. But the invariant said all CAN transmit
is gated by a physical write-enable that firmware cannot override.

Taken together, normal phase-1 operation would require the jumper permanently installed,
which means it protects nothing. The invariant was unimplementable as written.

There is a second problem. "Firmware cannot override it" is only true if the gate is
**electrical**. Feeding a jumper's state into a GPIO and checking it in software is a
software check wearing a hardware costume — any firmware bug or compromise bypasses it.

## Four modes

| Mode | Can transmit | Enforced by | Normal for |
|---|---|---|---|
| **0 — Listen-only** | Nothing, not even ACK bits | Controller listen-only **and** hardware TX gate | Sniffing an unknown bus; power-on default |
| **1 — Diagnostic** | Diagnostic IDs only (`0x7DF`, `0x7E0`–`0x7E7`, `0x18DB33F1`, `0x18DA`xx`F1`) + ISO-TP flow control | Firmware whitelist, hardware TX gate enabled | **Phase 1 normal operation** |
| **2 — Unrestricted** | Any ID | Firmware policy, hardware TX gate enabled | SLCAN transmit, reverse engineering, bench |
| **3 — Programming** | Mode 2 plus UDS erase/write services | **Second** physical enable + interlocks + signed authorization | Phase 2b only |

Mode 0 is the power-on default, always. The device comes up unable to disturb a bus it has
never seen before.

## What the hardware can and cannot enforce

Being precise about this matters more than the mechanism:

> **A hardware gate gives you exactly one bit: "can transmit" or "cannot".** It cannot
> distinguish diagnostic IDs from arbitrary ones. The mode 1 / mode 2 boundary is
> necessarily a firmware policy, and must be documented as such rather than implied to be a
> hardware guarantee.

So the hardware provides two switches, and firmware provides the rest:

- **`TX_ENABLE`** — an electrical gate on the transceiver's TXD line. Off means the device
  physically cannot assert a dominant bit, verifiable with a scope. Separates mode 0 from
  modes 1–3.
- **`PROGRAM_ENABLE`** — a second, guarded physical switch on device A, required *in
  addition* for mode 3. Firmware requires a fresh OFF-to-ON transition for the current
  staged package. If A boots with the switch on, programming remains refused until the
  operator cycles it off and on.

**`PROGRAM_ENABLE` is operator consent, not a security boundary — be precise about this.**
`TX_ENABLE` is genuinely electrical: when it is deasserted, TXD is physically held recessive
and no firmware can assert a dominant bit. `PROGRAM_ENABLE` cannot work that way, because
**no gate can electrically distinguish a UDS erase service from any other CAN frame** — by
the time `TX_ENABLE` is on (which mode 1 requires), the hardware has no way to tell
diagnostics from programming.

So `PROGRAM_ENABLE` is a **physical operator-consent input, enforced by firmware.** It
prevents *accidental* programming and makes intent explicit and physical. It does **not**
stop compromised or buggy firmware from issuing UDS write services while in mode 2.

What actually gates ECU writes against a compromised host is cryptographic, not physical:
the flash authorisation signed by the **ECU-image key** and verified on device A itself.
`PROGRAM_ENABLE` is defence in depth layered on top of that, not the thing doing the work.

## Maintenance receive state is not a CAN mode

Before programming, the Console sends A an end-to-end authenticated
`BeginMaintenanceTransfer` with a typed object manifest and A's current boot nonce. Ordinary
B may relay it but cannot create it; a later explicitly credentialed Controller derived from
B may become the requester. If the vehicle is stationary, A:

1. announces maintenance to subscribers;
2. stops `rt` and logging cleanly;
3. forces CAN mode 0 (listen-only);
4. keeps authenticated `ctl` and status alive; and
5. receives exactly the declared object into inactive staging.

This application state is named `MAINTENANCE_RX`. It does not sit between CAN modes 0 and 1
and does not enable transmission. After length, hash, target and ECU-image signature checks,
A moves to `PACKAGE_STAGED` while remaining in CAN mode 0. Only the complete programming
interlock below permits the later transition to mode 3.

Timeout or transfer failure returns an explicit result and leaves the previous verified
package intact. It never automatically resumes a partially executed vehicle write.

## Gate polarity — get this wrong and you jam the bus

CAN TXD is **active low**: logic HIGH is recessive (idle), logic LOW is dominant. To disable
transmission you must force TXD **HIGH**.

```
TXD_to_transceiver = TXD_from_controller  OR  (NOT TX_ENABLE)
```

A single 2-input OR gate (e.g. SN74LVC1G32) with an inverted enable. When `TX_ENABLE` is
deasserted, TXD is held recessive and the node is electrically mute.

**Do not use an AND gate.** Gating with AND forces TXD low when disabled — a permanent
dominant level that jams the entire vehicle bus and takes modules offline. This is the
single most destructive mistake available in this design, and it is one inverted gate away.

Belt and braces: mode 0 *also* puts the selected controller in listen-only mode (both the
MVP/V1 internal TWAI and the conditional MCP2518FD support it), so the node doesn't even
transmit ACK bits.

## Interlocks on mode 3

Mode 3 requires **all** of:

1. A fresh OFF-to-ON transition of `PROGRAM_ENABLE` after the current package was staged and
   named to the operator—physical consent, firmware-enforced. A switch left on across boot or
   across sessions grants nothing.
2. A flash authorization signed by the **ECU-image key** — which is a different, more
   tightly held key than any project-administration, provisioning, or membership key.
   Verified on device A itself, not on the host that sent it.
3. Vehicle stationary and battery voltage above threshold. A flash that browns out mid-write
   is how ECUs die.
4. A verified archive of the existing image already stored and acknowledged.

## Revised invariant

Replacing invariant 5, which was unimplementable:

> **5. Device A powers on in listen-only mode and cannot transmit until a hardware TX gate is
> physically enabled.** That gate is the only hardware-enforced boundary in the ladder.
> Diagnostic polling (mode 1) is the normal operating mode and is firmware-restricted to
> diagnostic IDs — a policy, not a hardware guarantee. ECU programming additionally requires
> `PROGRAM_ENABLE` (physical operator consent, firmware-enforced), an authorisation signed by
> the separate ECU-image key and verified on device A, and vehicle interlocks. The signature
> is what defends against a compromised host; the guarded switch is what defends against an
> accident.
