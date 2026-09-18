# Decision log

Decisions are recorded here when made. Each entry says what changed and why, so the
other documents can be read as "current state" rather than "history".

---

## D-001 — Target vehicles: pre-2015 and 2015–2020, possibly newer

**Consequence: device A is built CAN-FD-capable from revision 1.** The internal TWAI is
classic-only and emits error frames on an FD bus, which is not acceptable in a car
(R-01). Device A therefore gets an **MCP2518FD on SPI2** as its primary CAN channel.
The internal TWAI stays wired to a second transceiver as a spare/second-bus channel.

Supersedes: the "decide later" option in R-01.

## D-002 — Transceivers: TCAN1043-Q1 on device A, TCAN1044V on displays

Yes — the MCP2518FD is a *controller*; it still needs a *transceiver*. And the common
ESP32 CAN choice, **SN65HVD230, is classic-only (~1 Mbit/s) and must not be used on an
FD-capable design**. So a TCAN10xx-class part is the right call.

Two different parts, for two different reasons:

| | Device A (OBD dongle) | Device C (display chain) |
|---|---|---|
| Part | **TCAN1043-Q1** | **TCAN1044V** |
| Pins | 14 (SOIC/VSON) | 8 (SOT-23-THN) |
| VIO | 2.8–5.5 V | 1.7–5.5 V |
| Rate | 2 Mbit/s (5 Mbit/s on the `-G` variant) | 8 Mbit/s |
| Bus fault | ±58 V (±70 V on `H` variants) | ±58 V |
| **INH output** | **yes** | no |
| Wake | local + remote (WUP), standby *and* sleep modes | remote (WUP), standby only |

**Why TCAN1043-Q1 on device A specifically: the INH pin is the answer to R-04.** It lets
the transceiver hold the buck converter *off entirely* while the vehicle sleeps, so the
dongle's whole parasitic draw collapses to the transceiver's own sleep current. A CAN
wake-up pattern on the bus asserts INH, the buck starts, and the ESP32 boots. That is a
far better power architecture than "ESP32 in deep sleep with everything else still
powered", and it is worth the 14-pin package and the extra GPIOs.

If you want a 5 Mbit/s FD data phase, specify the `-G` variant. For the 500 kbit/s
ISO 15765-4 diagnostic bus and a 2 Mbit/s FD data phase, the base part is fine.

**Why TCAN1044V on the displays:** tiny, cheap, 8 Mbit/s, and its VIO pin drives 3.3 V
logic directly. No INH needed — displays are not parasitically powered.

## D-003 — Phase 2 target is a stock OEM ECU

This is the high-risk path (R-02). It changes three things:

1. **A bench ECU is now a hard prerequisite, not a nice-to-have.** Buy a junkyard unit of
   the same part number and build a bench harness (12 V, ignition switch, CAN, the
   handful of sensor loads it needs to not fault out). Do not develop flashing against a
   car you drive.
2. **The actual blocker is the seed/key algorithm, not the transport.** UDS
   `SecurityAccess` ($27) is a challenge/response: the ECU returns a seed, you must
   transform it with a manufacturer secret. Getting that algorithm — plus per-block
   checksum routines, and on newer units RSA-signed images — is the real project. The
   ISO-TP/UDS plumbing on the ESP32 is comparatively trivial.
3. **`bri3d/VW_Flash` and `bri3d/Simos18_SBOOT` become required reading**, whatever your
   platform. They document the complete shape of the problem on one real ECU family:
   seed/key bypass, supplier bootloader, compression, checksum correction, and boot
   password recovery. Expect your platform to have an equivalent body of work — find it
   before writing code.

**Recommended scope discipline:** phase 2 splits into 2a (read/archive the existing image
over UDS — safe, useful, and exercises the whole transport) and 2b (write). Ship 2a
first. See also the interlocks in `05-security.md`.

## D-004 — 2–8 displays, distributed around the dash

**This reverses the chain transport recommendation.** At 2–3 co-located displays a UART
chain is the obvious choice. At up to 8 spread around a dash it is the wrong one:

- An 8-deep point-to-point chain is an **8-deep single point of failure** — one relay
  reboots and everything downstream goes dark.
- Runs "around the dash" mean cable lengths and routing next to ignition noise, where
  single-ended UART is at its weakest.
- Eight hops of forwarding logic is eight times the code path that can wedge.

**New recommendation: a multi-drop CAN bus between type-C devices** (TCAN1044V per node,
using each display's otherwise-idle internal TWAI). Any display taps the bus anywhere, a
dead node doesn't break its neighbours, and differential signalling handles the electrical
environment properly. RS-485 is an equivalent alternative if you prefer a raw byte bus.

Position discovery survives this change — see the revised `06-daisy-chain.md`.

**Power also changes.** Eight AMOLED displays at ~250 mA each is ~2 A at 5 V, which is
too much to push down a chained 5 V cable. **Distribute 12 V and buck locally at each
display** (~1 A total at 12 V, and voltage drop stops mattering).

## D-005 — Desktop app: dev tool first, product later, open source

- **Build SLCAN (LAWICEL) and GVRET on device B before anything bespoke.** That buys
  SavvyCAN, `can-utils` via `slcand`, and python-can immediately — which is what you'll
  actually use to learn what your car puts on the bus.
- **The wire protocol is now a public interface.** Document it in `docs/` as a spec,
  version it properly, and treat breaking changes as breaking changes.
- **Pick a licence now** (see open questions). This matters more than usual here: some
  automotive prior art you'll want to borrow from is GPL, which constrains what you can
  link into firmware.
- **Never commit real keys, VINs, or vehicle logs.** `.gitignore` already excludes
  `secrets/` and key material; add a pre-commit check before the repo goes public.
