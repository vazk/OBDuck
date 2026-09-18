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

## D-006 — Display board: Waveshare ESP32-S3-Touch-AMOLED-1.43, prototype and production

Good choice: 16 MB flash, 8 MB PSRAM, touch, IMU, RTC, SD slot, and a maintained driver
(`waveshare/esp_lcd_sh8601` on the ESP Component Registry). Keeping the same module for
production with a custom carrier is the right shape — you keep the panel bringup and only
redo the parts you control.

**Correction to an earlier note in `03-hardware.md`:** the 1.43 board's driver is **SH8601
with FT3168 touch**, not CO5300/CST820 (that pairing belongs to other Waveshare AMOLED
variants). **Verify by reading the panel ID at bringup** rather than trusting any document,
including this one — Waveshare ships variants under similar names.

**The published pinout table has real errors.** It lists `GPIO49`, which does not exist on
ESP32-S3 (GPIO0–21 and GPIO26–48 only), and double-assigns GPIO9 and GPIO38. Trust the
schematic and a meter. Free GPIOs are approximately GPIO0–8, GPIO15–18, GPIO21, GPIO45–47;
you need three (`TWAI_TX`, `TWAI_RX`, `POS`), avoiding strapping pins GPIO0/3/45/46.

For the production carrier, the additions are small: TCAN1044V, a 12 V→5 V buck, the 5-pin
bus connector, and the `POS` chain. Details in `10-display-ui.md`.

## D-007 — Licensing: recommendation (your call, not yet decided)

*Not legal advice — but two specifics here have teeth and are worth knowing before you pick.*

**Recommendation: MPL-2.0 for firmware, GPLv3 for the desktop app, Apache-2.0 for the
protocol spec and generated bindings.** Reasoning:

**Why not GPLv3 on firmware — the secure boot conflict.** GPLv3 §6 requires "Installation
Information" for User Products: if you ship a consumer device, you must give users what
they need to install modified versions. You plan **Secure Boot v2 with fused keys**
(`05-security.md`), whose entire purpose is to prevent exactly that. The two are in direct
opposition. You'd have to abandon secure boot, ship signing keys, or accept a compliance
problem. GPLv2 lacks that clause and avoids this specific trap.

**Why copyleft on ESP32 firmware is awkward regardless — the Wi-Fi blobs.** ESP-IDF's
`esp_wifi` links **closed-source precompiled libraries** (`libnet80211.a`, `libpp.a`,
`libphy.a`). A strong copyleft licence requires distributing complete corresponding source
for the whole combined work, and you cannot — you don't have it. Projects in this situation
either add a linking exception or choose a licence that doesn't create the problem.

**Why MPL-2.0 fits.** File-level copyleft: anyone modifying *your* files must publish those
changes, which is probably the protection you actually want. But it explicitly permits
combining with proprietary or binary-only code, so the blobs are a non-issue, and it has no
anti-tivoization clause, so secure boot is a non-issue. It is also GPL-compatible, so
GPL-licensed projects can still use your code.

**Why Apache-2.0 for the protocol spec and generated bindings specifically.** An open
protocol that nobody can implement without adopting your licence isn't open. If you want
third-party displays or a Python client to exist, the spec and bindings must be permissive.
Apache-2.0 also carries an explicit patent grant, which matters in automotive.

**Why GPLv3 is fine for the Electron app.** No blobs, no fused keys, and it's the component
most likely to be forked into a commercial product — which is where copyleft earns its keep.

**If you want one licence for everything:** GPLv2-only avoids the secure boot conflict but
not the blob issue. Weigh that against the simplicity.

Caveat worth checking either way: some automotive prior art you'll want to borrow from
(decoders, seed/key work) is GPL. Borrowing GPL code into MPL firmware makes the combined
work GPL — check the licence of anything you lift *before* you lift it.

## D-008 — Protocol versioning is a first-class requirement

Answering the truncated phase-1 item. Full design in **[`09-versioning.md`](09-versioning.md)**.
The shape of it:

- **Three independent version numbers** — `proto_version` (wire), `schema_hash` (signal
  dictionary), `fw_version` (per device). Conflating them is the classic mistake.
- **Backward compatibility comes from the schema indirection**: layouts reference signals
  *by name*, resolved through a dictionary pushed over `ctl`. Adding a signal therefore
  needs **no display firmware update**. This is why hardcoding slot indices into display
  firmware would be a serious mistake.
- **Capability flags over version comparison** — `peer.capabilities & CAP_X`, not
  `peer.version >= N`. Version comparison ages badly and breaks third-party implementations
  of an open protocol.
- **Three mismatch tiers** — compatible / degraded / incompatible — each with a defined,
  *visible* behaviour. The governing rule is a safety rule: **never render data you cannot
  prove you understand.** A gauge showing wrong units is worse than one showing nothing.
- **Append-only slots with tombstones.** Changing a signal's unit or meaning is a rename,
  not an edit; `gen_schema.py` enforces this in CI.
- **OTA order: consumers before producers** — displays, then B, then A.

## D-009 — Touch in scope, with multiple views per display

Each display holds a *set* of views and switches locally; view changes never round-trip
through device A. Independent switching by default, ganged (`follow_group`) opt-in, with
ganging coordinated display-to-display on the CAN bus.

**The interaction model is constrained by the fact that people touch this while driving**,
more than by anything technical: horizontal swipe for view changes, long-press (not tap) for
a menu, no nested menus, ~15 mm minimum targets, and an optional lock-while-moving mode.
Configuration belongs in the desktop app, not on a 1.43" round screen at speed.

This also confirms the control plane is genuinely bidirectional — `InputEvent` travels
upstream. Details in [`10-display-ui.md`](10-display-ui.md).

## D-010 — Device B grows into a standalone controller (phase 3)

Device B is two separable concerns and should be built that way from day one:

- **`host_link`** — the USB bridge to the laptop.
- **`network_owner`** — provisioning, key custody, policy, device inventory, version
  reporting.

Today they live in one small device. In phase 3, B gains its own display, logging and
flashing capability, and `network_owner` stays with it while `host_link` becomes optional.

**One design consequence to honour now: the provisioning ceremony must not *require* a
laptop.** Today, USB-cable enrolment is the strongest and simplest option (`05-security.md`)
and should remain the default. But design the ceremony so a device with a display and a
button can run the numeric-comparison confirmation standalone — that's what B becomes. If
you bake "the Electron app is the only thing that can enrol a device" into the protocol,
phase 3 forces a redesign of the security model, which is the worst thing to redesign.

Similarly, the **device inventory and version-mismatch view** (D-008) is a `network_owner`
responsibility, not a desktop-app feature. Build it as a protocol capability that the
Electron app merely *renders*, so it moves to B's own screen later for free.

No hardware decision needed yet — but if phase-3 B wants a large display plus logging plus
flashing, revisit whether an S3 is still the right part, or whether it wants more flash and
a bigger panel interface.
