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

> **Historical note:** D-025 supersedes the first bullet's device assignment, and D-038
> selects SLCAN alone for the current implementation. SLCAN runs on device A, which has the
> CAN interface; device B has no vehicle-bus hardware.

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

## D-011 — SH8601 + FT3168 is fine; keep the board

Short answer: **not worse, and arguably better supported.** No reason to change.

For a gauge application the four things that matter are QSPI, partial-window addressing
(MIPI DCS `CASET`/`RASET`), a tearing-effect signal, and software brightness control.
**Both ICs have all four.** CO5300 does TE via `0x35` and brightness via `0x51`; SH8601A has
*two* TE mechanisms (a UCS-command one and a better MCS-command one) plus `TEM (0x35)` /
`TESCAN (0x44)`. Nothing in your use case distinguishes them.

Where SH8601 is actually ahead:

- Espressif hosts the SH8601A datasheet themselves under `esp-iot-solution`.
- `waveshare/esp_lcd_sh8601` is a first-party ESP Component Registry package, with
  `maucke/esp_lcd_sh8601` as an alternative fork and a `Waveshare-ESP32-components` GitHub
  repo behind it.
- LilyGO's AMOLED boards use SH8601 too, so the community bug-fixing pool is larger.
- ESPHome, LVGL-forum and Rust (`sh8601-rs`) implementations all exist to cross-reference
  when something misbehaves.

One small practical note: **chip ID on register `0xDA` reads `0x86` for SH8601 and `0xFF`
for CO5300.** `0xFF` is also what you read from a bus that isn't responding, so SH8601's ID
is the more useful one for a bringup self-test — a genuine (if minor) advantage.

**FT3168 vs CST820**: FT3168 is FocalTech, whose touch parts are among the best-documented
in this class. CST820 (Hynitron) does hardware gesture recognition, but that's not an
advantage here — LVGL 9 detects gestures itself via `LV_EVENT_GESTURE`, so the controller
only needs to report coordinates. Either is fine; FT3168 is not a downgrade.

**Keep the board.** The only real risk is buying a differently-revved unit under the same
name, which is why `10-display-ui.md` says to read the panel ID at bringup rather than trust
any document.

## D-012 — Licensing deferred

Deferred until the software shape and the dependency set are clearer. The analysis in D-007
stands for when you come back to it (the GPLv3/secure-boot conflict and the closed Wi-Fi
blobs don't go away).

**One thing to start now, though, because deferring the decision does not defer the
constraint: keep a dependency licence inventory from the first commit.** If you lift GPL
code — and some of the CAN and seed/key prior art you'll want *is* GPL — the licence choice
gets made for you retroactively. A `THIRD_PARTY.md` listing each dependency, its licence and
where it's linked costs ten minutes now and avoids an unpickable mess later.

Practical rule until the decision is made: **prefer permissively-licensed dependencies
(Apache-2.0 / MIT / BSD / zlib) in firmware**, and if you want to use something GPL, note it
explicitly as a decision point rather than letting it in quietly.

## D-013 — Device A is the network manager; owner and manager are split

**Confirmed: device A creates and runs the network.** It's connected to the car, always
present, the data source and the natural time base. Correct call.

**Refinement: split "owner" from "manager."** Full design in
[`11-addressing-and-roles.md`](11-addressing-and-roles.md).

- **Owner** = an offline signing key held by the desktop tooling. Decides which devices may
  exist. Acts rarely, needs a UI.
- **Manager** = device A. Runs the network: roster, address assignment, group key and
  rotation, schema, time base. Acts continuously, **needs no UI**.

The split exists because device A has no display and no buttons and lives under the dash, so
it cannot run any join ceremony requiring human confirmation. It doesn't need to: a joining
device presents a **certificate signed by the owner key**, A verifies the signature, done.
No pairing window means no window to attack. This supersedes `05-security.md`'s description
of device B as network owner; USB commissioning is unchanged and remains the mechanism.

**And the capability point, which is the important half:** split what a device *advertises*
from what it is *granted*.

- `capabilities` in `DeviceInfo` — "what I can do". Self-declared. For feature negotiation.
  **Not trustworthy.**
- `grants` in the certificate — "what I'm allowed to do". Signed by the owner, **enforced by
  device A.**

A display advertising `CAP_CAN_WRITE` proves nothing; its certificate never granted it, so A
refuses. That gives least privilege for free, and makes phase-2 flashing authority something
you *issue* to a specific device rather than an inherent property of being device B.

## D-014 — Addressing: 1-byte logical addresses over addressed broadcast

**ESP-NOW has no IP layer** — it's 802.11 vendor action frames addressed by MAC. So the
`1.1.1.1 / 1.1.1.2 / …` idea becomes a **1-byte logical address in our own header**,
assigned by device A at provisioning:

```
0x00  broadcast     0x01  device A (manager)     0x10–0x1F  device B class
0x20–0x3F  device C displays                     0x40–0x4F  device D accessories
```

**Not** encoded in the MAC via `esp_wifi_set_mac`: address assignment belongs to
provisioning rather than to the firmware image (otherwise replacing a failed display is a
reflash), it would discard the factory MAC as a debugging handle, and it invites treating a
spoofable MAC as identity when identity is the keypair and certificate.

**The part that matters most: send everything as addressed broadcast.** ESP-NOW's 20-peer /
17-encrypted limits apply only to the *send* path, broadcast needs exactly one peer entry
regardless of listener count, and receiving does not require the sender to be in your peer
list. So a `dst` byte plus receiver-side filtering addresses any number of devices with zero
peer management — **which removes the fleet-size ceiling in R-05 entirely.** Real unicast
peers get added only around `ctl` bulk transfers where the link-layer ACK earns its keep.

## D-015 — Device A logs runs to SD; bulk retrieval is not over ESP-NOW

Reverses the earlier "no" to open question Q5. Full design in
[`13-logging.md`](13-logging.md).

**Log on device A**, because it is the only device that sees raw CAN losslessly —
everything downstream is either lossy by design (`rt` broadcast) or already decoded to the
subscribed signal set. Two streams: **raw CAN** (~40 kB/s, ~150 MB/hour on a busy classic
bus) for reverse engineering and SavvyCAN replay, and **decoded signals** (~9 kB/s,
~32 MB/hour) for phase-3 log analysis.

**Yes, device A needs an SD slot.** Internal flash is not close — 16 MB minus two OTA slots
and NVS leaves ~11 MB, which is about **four and a half minutes** of raw CAN. Use **SDMMC
4-bit**: on ESP32-S3 it routes through the GPIO matrix so any GPIO works, and SPI2 is
already committed to the MCP2518FD. **Also add a PCF85063 RTC + coin cell** — without a
clock, logs are labelled "run #47" instead of a date.

**The risk that actually matters is power-loss corruption.** A car cuts power abruptly and
often, and a card that loses power mid-write can corrupt the file, the FAT, or its own
internal mapping tables. Mitigations, in order of value: **holdup capacitance plus early
brown-out detection** (the real fix — a few hundred ms to close cleanly), pre-allocated
contiguous log segments that never touch FAT metadata per write, segment-level sync, and
industrial/pSLC cards.

**New ordering constraint on the sleep design (D-002):** INH cutting the buck must not race
the log close. `bus quiet → notice → close, flush, sync → only then permit sleep`. Backwards,
and every ignition-off corrupts the log tail.

**Retrieval via device B is the wrong path for raw logs.** ESP-NOW tops out around
400 kbit/s, so a 150 MB run takes ~50 minutes. Build two better paths instead:

- **USB Mass Storage from device A** — expose the SD card over the USB-C port it already
  has; the laptop mounts it as a drive and there is no protocol to write. ESP-IDF ships
  `examples/peripherals/usb/device/tusb_msc` doing exactly this over SDMMC. ~2–3 minutes.
  Gate it on vehicle-stationary and logging-stopped.
- **On-demand Wi-Fi from device A** — SoftAP + TCP, ~30–75 s for a full run.

Device B keeps the parts it's good at: browsing the run index, pulling short decoded-signal
logs, live logging status, and dropping markers remotely.

**This decides open question Q7 in favour of on-demand Wi-Fi.** Bulk log retrieval and
phase-2 ECU image push are the same problem, and one `link_wifi_tcp` implementation behind
the existing link abstraction serves both.

**Runs are a first-class concept**, with a session index carrying start time, duration, and
— critically — the **`schema_hash`**. A log recorded under one dictionary and replayed under
another decodes to silently wrong values, which is the exact failure the versioning
invariants exist to prevent. Store it; refuse to decode a log whose dictionary is gone.

## D-016 — Log decoded signals only; no always-on raw CAN

Revises D-015. Full design in [`13-logging.md`](13-logging.md).

**Log selected metrics, not raw frames.** This is roughly a 10x reduction and flips two
earlier conclusions.

| | Rate | Per hour |
|---|---|---|
| Raw CAN (was the plan) | ~40 kB/s | ~150 MB |
| Decoded, naive | ~8.8 kB/s | ~32 MB |
| **Decoded, per-signal rates** | **~4 kB/s** | **~12–15 MB** |

**Per-signal log rates are most of the win and nearly free** — logging coolant temperature
at 50 Hz is absurd. `signals.yaml` gains a `log_hz` field; 50 Hz for RPM/TPS/MAP/lambda,
1–5 Hz for temperatures and voltages.

**Retrieval via device B now works — my earlier pushback no longer applies.** A 1-hour run
is ~12 MB ≈ **4 minutes** over ESP-NOW, which is fine when you're sitting in the car with
the laptop on the passenger seat. Device B becomes the everyday path. USB-MSC from device A
stays as the fast path and for recovery.

**Open question Q7 reverts to undecided by this.** I had justified on-demand Wi-Fi partly on
bulk log retrieval; that justification is gone. Its remaining case is **phase 2 alone**,
where a 2–8 MB ECU image is 40–160 s over ESP-NOW versus seconds over TCP. Still probably
worth building, but decide it on phase 2's merits.

**SD is no longer arithmetically forced, but still recommended.** Internal flash now holds
~55 minutes, and flash wear is not a constraint. Fit the card anyway for **history** (phase 3
tuning is comparative — before/after, accumulated lambda error, a run from last month; a
track day is 4–6 sessions), for removability, and because raw-capture dumps need somewhere
to land. Flash-only is a defensible v1; keep the storage abstraction so it stays reversible.

**The trade-off to be explicit about: you can only log what you're sampling.** A signal not
in the dictionary cannot be recovered from a past run. That bites hardest in phase 1, when
you're still discovering what the car puts on the bus.

**Mitigation — raw capture on demand.** Keep a rolling raw-CAN ring buffer in PSRAM (~60 s ≈
2.4 MB of device A's 8 MB), never written to storage unless a marker or command dumps the
window. Black-box style: something odd happens, you long-press a display, and the preceding
minute of raw bus traffic is saved for SavvyCAN. All the reverse-engineering value, zero
steady-state cost. Plus a bounded "capture raw for the next N minutes" mode for deliberate
sessions.

**The `schema_hash` in the run header matters more now, not less** — with decoded-only
logging the dictionary is the *only* key to the data.

---

# Review round: D-017 — D-026

External design review. Most points accepted; two reasonings corrected.

## D-017 — Device A gets four CAN modes with an electrical TX gate

**Accepted in full.** "Boots read-only, all TX gated by a physical jumper" was
unimplementable: phase 1 polls OBD-II PIDs, which requires transmitting, so the jumper would
have to be permanently fitted and would protect nothing.

Four modes — listen-only (power-on default), diagnostic (phase-1 normal), unrestricted
(SLCAN/reverse engineering), programming (phase 2b). Full design in
[`15-can-modes.md`](15-can-modes.md).

The reviewer's stronger point is also right: **"firmware cannot override it" is only true if
the gate is electrical.** A jumper read through a GPIO is a software check in a hardware
costume. So `TX_ENABLE` becomes an **OR gate on the transceiver's TXD line** with an inverted
enable, holding TXD recessive when deasserted.

**Polarity is safety-critical here.** CAN TXD is active-low: HIGH is recessive. Gating with
an **AND** gate would force TXD low — a permanent dominant that jams the entire vehicle bus.
One inverted gate between correct and taking modules offline while driving.

And one honest limit worth stating rather than implying otherwise: **a hardware gate gives
exactly one bit.** It cannot distinguish diagnostic IDs from arbitrary ones. The mode 1 / 2
boundary is firmware policy and is documented as such. Invariant 5 is rewritten accordingly.

## D-018 — One canonical wire specification; the old sketch had real defects

**Accepted in full.** The reviewer found three genuine bugs, not stylistic issues:

1. A header labelled 16 bytes whose fields sum to 14 (`12-system-overview.md`).
2. **The AEAD nonce was specified as `src (2 B) || counter (10 B)` when `src` is one byte
   and no counter was ever transmitted.** Reconstructing an implicit counter on a *lossy
   broadcast* link is impossible — a receiver that drops frames loses sync and every
   subsequent frame fails authentication. This would have shipped as a mysterious
   intermittent decrypt failure.
3. `uint32_t t_us` **wraps after 71.6 minutes.** A track day or a road trip exceeds that
   routinely.

[`14-wire-format.md`](14-wire-format.md) is now normative; `04-protocol.md` and
`12-system-overview.md` become narrative. Key resolutions:

- **Nonce = `src(1) || epoch(2) || counter(4) || zeros(5)`**, with `epoch` and `counter`
  transmitted in the NetHeader and authenticated as AAD. `epoch` persists in NVS and
  increments *before* first transmit after boot, which is what makes crash-and-reboot safe.
- **`t_us` becomes 48-bit** monotonic microseconds since boot — 8.9 years. Wall-clock
  mapping moves to `ctl` and the run header, out of the hot path.
- **Per-fragment CRC32 dropped.** The Poly1305 tag already authenticates every byte; a CRC
  adds nothing an attacker can't recompute. Whole-object SHA-256 stays — different purpose.
- **"`ctl` never gives up" is replaced by "a `ctl` stream either completes and verifies, or
  fails explicitly with a reason."** Accepted without reservation: unbounded retry during an
  ECU programming session is a hazard, not a virtue.
- **Test vectors are part of the spec**, and the C and TypeScript implementations must both
  pass the same ones. That catches drift more reliably than shared codegen, which guarantees
  identical structure but not identical interpretation.

### On "is there a standard we should use instead?"

**Yes, for the layer most likely to be got wrong: adopt the [Noise Protocol
Framework](https://noiseprotocol.org/)** (`Noise_XX`/`Noise_IK`; `noise-c` is MIT) for the
join handshake and all pairwise `ctl` sessions. Every handshake defect raised in the review
— missing proof of possession, no transcript binding, conflated signing and key-agreement
keys, hand-rolled nonce management — is something Noise solves by construction. WireGuard
uses `Noise_IK`.

Keep nanopb, keep COBS, consider `espressif/esp-now`'s OTA transport instead of writing ARQ.
Reject CoAP block-wise and QUIC — impedance mismatch costs more than it saves. The RT
telemetry frame has no standard that fits; it stays hand-rolled and fully specified.

## D-019 — Publisher authentication: accepting the action, correcting the reasoning

**The core finding is correct and is the sharpest point in the review:** with a shared group
key, AEAD gives integrity against *outsiders* only. Any key holder can forge. A compromised
display can fabricate believable gauge data and send it directly to another display, and
signed grants enforced by device A cannot prevent that — A is not in the path.

**Where I disagree: the recommended option 4 does not fix this.** Making A the sole
publisher and having D report privately to A is right, and should be done — but for
*architectural coherence*, not authentication. Displays still hold the group key, so a
compromised display can still forge. Adopting option 4 and considering the problem solved
would be worse than not adopting it, because it would leave a known hole behind a fix that
doesn't cover it.

### What actually addresses it

**Per-packet signatures are not viable.** Ed25519 verification is roughly 8–16 ms in
software on an ESP32-S3; at 60 Hz that is 50–100% of a core spent verifying, on the device
that also has to render gauges. Ruled out on measurement, not taste.

**TESLA** (delayed key disclosure) is the textbook answer for authenticated broadcast on
constrained devices and remains the upgrade path — one MAC per packet plus a disclosure
delay, loss-tolerant by design, and the loose time sync it needs already exists.

**The proportionate answer for phase 1 is a new invariant rather than new cryptography:**

> **`rt` is advisory only. Nothing delivered on `rt` may trigger an action.** Anything that
> causes something to happen travels on authenticated pairwise `ctl`.

That confines the forgery consequence to "a gauge shows a wrong number" on a system whose
non-goals already state it is not safety-critical, and the attacker must first physically
compromise a device protected by secure boot and flash encryption. The insider limitation is
documented explicitly in `05-security.md` rather than left implicit.

### Accepted without reservation

- **Device A is the sole `rt` publisher.** Device D reports TPMS to A over pairwise `ctl`;
  A republishes. Resolves the contradiction with "A is the sole publisher" and reduces the
  set of devices that ever transmit `rt`.
- **Join needs proof of possession** of the certified private key (challenge–response over a
  fresh nonce), **signed transcript binding**, and **distinct certified signing (Ed25519) and
  key-agreement (X25519) keys.** Adopting Noise (D-018) delivers all three.
- **Separate the membership-signing key from the ECU-image authorization key.** The
  membership key is used whenever a device is commissioned; the ECU key should be offline,
  ideally on a hardware token, used rarely. Compromising the commissioning key must not
  confer the ability to flash an ECU.

## D-020 — Logical addresses are leased, not certified

**Accepted in full.** The documents contradicted themselves — A assigns addresses in one
place, the owner signs `addr` into the certificate in another. If the address is signed, A
cannot resolve a collision or reassign without reissuing a certificate.

- **Certificate:** stable device ID, role, grants, network ID, public keys. **No address.**
- **`JoinAccept`:** a logical address *leased* for this session, with an expiry that must be
  renewed. A device that vanishes frees its address.
- **Layout assignment:** by stable device ID, never by leased address.

## D-021 — Three separate schemas, and adopt DBC

**Accepted — my "one schema for CAN and ROMs" thesis was oversold.** The conceptual
similarity is real and worth exploiting *at the level of a shared units/expression/type
library*, but they are not one artifact and pretending otherwise would have produced
something that served neither well.

Three:

| | Contents |
|---|---|
| **`VehicleProfile`** | Frame IDs, bit offsets, Motorola/Intel byte order, signedness, multiplexing, invalid-value handling, timeouts, diagnostic addresses, PID/UDS requests, polling constraints |
| **`SignalDictionary`** | The wire contract: slots, units, log rates, `max_age_ms`, acquisition grouping. Derived from a `VehicleProfile` plus a selection |
| **`RomDefinition`** | Address spaces, axes, table dimensions, expressions, checksums, variants, patches, inter-table dependencies |

**And use DBC for `VehicleProfile` rather than inventing a format.** It already covers frame
IDs, bit offsets, byte order, signedness, multiplexing, scaling and value tables; `cantools`,
SavvyCAN and python-can all read it; and it is what any CAN work you find online will be
expressed in. A small companion file covers what DBC does not: PID/UDS request definitions
and polling constraints.

The reviewer is also right that the current `signals.yaml` example is too thin — it has
names, units, ranges and slots but no *acquisition source*. Every signal needs to say where
it comes from: a DBC message+signal, an OBD PID, or a UDS DID.

**The most actionable criticism in the review: pick one exact vehicle, diagnostic bus, ECU
part number and protocol before generalising.** "Pre-2015 and 2015–2020 mixed, possibly
newer" does not close Q1 — it defers it, and everything downstream (CAN-FD or not, gateway
or not, which UDS dialect, which ROM definitions exist) hangs on the answer. **This is now
the top blocking question.**

## D-022 — Defer the wired display bus; ESP-NOW on every display for v1

**Accepted.** Once addressed broadcast removed the peer ceiling (D-014), eight displays no
longer force a wired bus, and the reviewer names a cost I had under-weighted: **a 170-byte RT
frame fragments into ~22 classic CAN frames**, about 1,100 CAN frames/s at 50 Hz, with a
reassembly state machine in the hot path — which `04-protocol.md` explicitly says to avoid
for `rt`. CAN-FD would fix it, but the S3's internal TWAI is classic-only, so that means an
external controller per display. Not worth it.

Deferring removes: head election, POS wiring and enumeration, non-head bootstrap relaying,
radio-vs-wire fallback logic, and the fragmentation above.

**The POS failure mode they identify is also a real bug:** an unpowered intermediate device
doesn't drive its `POS_OUT`, so the next device downstream sees `POS_IN` low and elects
itself head. Multiple heads, contending radios. Whatever revisits this must handle it.

**Layouts assign by stable device ID.** That loses the property where swapping displays
physically swaps their layouts — a genuine UX win. Mitigations, if wanted later: an
identify-this-display flash from the app (what every multi-monitor setup does), or **a
resistor divider per socket read by one ADC pin**, which gives socket identity with no
chain, no propagation, and none of the POS failure mode.

`06-daisy-chain.md` becomes historical analysis, retained for when RF testing justifies
revisiting.

## D-023 — Hardware needs a qualification phase; TPS62840 was wrong

**Accepted, including the specific error.** **TPS62840 accepts 1.8–6.5 V** and cannot sit
directly on an automotive battery rail. Listing it among 12 V candidates was a mistake.
Correct candidates for wide-Vin + low-Iq: **LM5164** (100 V, ~10.5 µA Iq), TPS62933
(3.8–30 V), LMR33630. TPS62840 is a *downstream* part at most.

Also accepted:

- **Name the standards instead of hand-waving parts.** ISO 7637-2 (transients), ISO 16750-2
  (load dump, cold crank, jump start, reverse battery), CISPR 25 (EMI), ISO 10605 (ESD),
  plus fusing and wake-storm behaviour. TI's [TIDA-00699](https://www.ti.com/tool/TIDA-00699)
  shows the scope. "SMBJ26CA-ish" is not a design.
- **Produce an exact GPIO/peripheral budget before PCB design.** First pass is ~28 pins
  against ~31 usable on a WROOM-1 with octal PSRAM — feasible but tight. The second CAN
  channel is the first thing to cut.
- **The Waveshare board is a prototype module**, not a production decision, until
  temperature, brightness, vibration, connector and burn-in testing say otherwise. D-006 is
  softened accordingly.
- **Secure boot breaks USB recovery, and this is worse than assumed.** Espressif: *"enabling
  Secure Boot or flash encryption disables the USB-OTG USB stack in the ROM, disallowing
  updates via the serial emulation or Device Firmware Update (DFU) on that port."* UART ROM
  download mode goes to secure mode or disabled. So **"USB-C for firmware recovery" is not
  available on a secured production unit** — you need an application-level signed updater,
  and exposed UART production pads as the last resort. This must be designed in, not
  discovered after fusing a batch.

## D-024 — The logger is a permanent local subscriber

**Accepted.** "A records every run even when nobody is listening" contradicted "A stops
polling when the last subscriber expires". The logger is modelled as a **local subscriber**
whose configured signals and rates participate in the sampling planner like any other.

Clarified per the project owner: **runs are recorded only when logging is enabled, and it is
enabled from a device B.** So the logger-subscriber exists while logging is enabled,
regardless of whether any *remote* consumer is connected. `PROJECT.md` is corrected.

**Raw ring buffer recalculated.** The 60 s / 2.4 MB figure assumed a busy classic bus. On
CAN-FD (500 k arbitration, 2 M data, 64-byte payloads) a busy bus is roughly **385 kB/s**, so
60 s is ~23 MB — **more than device A's 8 MB PSRAM**. The buffer is therefore specified in
*bytes* with the window length derived from measured bus load, and reported to the operator.
Dual-bus or CAN-FD capture wants 16 MB PSRAM or a window of ~20 s.

## D-025 — Documentation consolidation

**Accepted; every specific instance verified and fixed.** The decision log claimed the other
documents represent current state; several did not.

- Device B described as network owner in `02-architecture.md` and `03-hardware.md`.
- SLCAN/GVRET still assigned to device B in `07-libraries.md` and `03-hardware.md`, though
  device B has no CAN hardware.
- `02-architecture.md` and `04-protocol.md` still described the UART display chain.
- `01-feasibility.md` linked to a nonexistent `07-open-questions.md`.
- `CLAUDE.md` said ten invariants; `PROJECT.md` had eleven.

Going forward: `12-system-overview.md` plus `14-wire-format.md` are the current technical
state. Superseded analyses carry an explicit historical banner rather than being silently
left to rot.

## D-026 — ESP-NOW stays; Wi-Fi is a transient bulk channel only

**ESP-NOW is the right primary choice, and for stronger reasons than privacy preference:**

- **Availability from cold boot.** ESP-NOW transmits within ~100 ms of power-up. Wi-Fi
  association takes seconds, and every device A reboot would black out every gauge while
  everyone re-associates. In a car, you turn the key and want gauges *now*.
- **True one-packet-to-N broadcast.** Adding a display costs device A nothing. Wi-Fi
  multicast is sent at basic rate and is unreliable; the alternative is N unicast streams.
- **No association state to lose**, no AP client limit, no DHCP.
- **No AP attack surface.** There is no SSID, no association, no beacon to attack. A hidden
  SoftAP is trivially discoverable; ESP-NOW simply has no network to join.

Alternatives considered: **BLE** — connection-oriented, worse broadcast, higher latency;
useful later for a phone app. **802.15.4/Thread** — standard mesh security, but the ESP32-S3
has no 802.15.4 radio, which rules it out.

**Wi-Fi's role is a transient on-demand bulk channel** — raised for a phase-2 ECU image or a
fast log pull, torn down after — as `link_wifi_tcp` behind the existing link abstraction.
Never the always-on telemetry path.

---

# Review round 2: D-027 — D-031

## D-027 — The documentation rule was backwards

**Accepted, and this was a process defect, not a content one.** `CLAUDE.md` said to record
decisions here and "add a superseding note" to the other documents rather than rewriting
them. That is right for an ADR log and **wrong for current-state documents**, and it was
manufacturing exactly the archaeological layering the reviewer describes: `PROJECT.md` and
the system overview still specified wired displays, a head node, addresses signed into
certificates, `ctl` CRC32, "`ctl` never gives up", and a build step for a deferred bus —
while D-025 claimed everything was fixed.

New rule, now in `CLAUDE.md`:

| | Rule |
|---|---|
| `00-decisions.md` | **Append-only history.** Never rewrite an entry. |
| `PROJECT.md`, `12-system-overview.md`, `14-wire-format.md`, `15-can-modes.md` | **Always current, rewritten in place.** No superseded content, **no "this changed" banners.** |
| Other numbered docs | Kept accurate; when fully superseded they **move to `docs/archive/`** rather than lingering with a banner. |

A decision that changes the design requires **both** a new `D-nnn` **and** a rewrite of the
current-state documents.

Actions taken: `PROJECT.md` and `12-system-overview.md` rewritten from scratch; `02`, `04`
and `06` moved to `docs/archive/` with a README explaining what superseded each; every stale
instance the reviewer listed fixed; cross-references and the README index repaired.

## D-028 — Protocol major moves into a frozen bootstrap prefix

**Accepted — the negotiation was circular.** The clear header carried only the minor version
because the major was "negotiated at join", but two devices with incompatible majors would
have to parse a join exchange whose format may be precisely what differs between them.

The NetHeader becomes **12 bytes**, and **bytes 0–2 (`magic`, `major`, `minor`) are frozen
forever** — their meaning never changes across any protocol version. A receiver reads three
bytes and decides: wrong magic → drop; different major → report both versions and refuse,
attempting no handshake; same major → this specification applies. Everything after those
three bytes, the handshake included, may change freely between majors.

Frame sizes: 171 B single-group, 183 B three-group. Still inside the 250 B budget.

## D-029 — Noise handshake only; one transport construction

**Accepted, and the overlap was incoherent as written.** The previous text claimed Noise
"solves nonce management" while separately specifying our own session nonces, counters, AEAD
and replay handling for the same sessions. Two AEAD layers managing the same nonces.

**Chosen: Noise handshake only.** `Noise_XX`/`Noise_IK` runs the handshake; `Split()` exports
session keys; those keys then feed **the same transport construction the `rt` plane uses** —
ChaCha20-Poly1305 with explicit `epoch` and `counter` in the NetHeader. One nonce rule, one
replay window, one set of test vectors.

**Not Noise transport mode**, because its implicit per-message counter assumes in-order
delivery; over a lossy datagram link a dropped `ctl` fragment desynchronises it — the
identical failure that made our own implicit counter wrong. **WireGuard, built on
`Noise_IK`, does exactly this**: Noise handshake, then an explicit 64-bit counter in every
data packet. Established pattern, not a deviation.

What Noise still provides, and it is the part most likely to be got wrong by hand: proof of
possession, transcript binding, forward secrecy, directional key separation, and a formally
analysed handshake.

## D-030 — State the RT forgery limitation plainly; stop understating it

**Accepted.** "Can do no more than paint a wrong pixel" was glib in two ways.

**The consequence is not trivial.** A false coolant, oil-pressure, boost or RPM reading can
change what a driver does — keep driving an overheating engine, lean on boost they believe is
safe. Invariant 12 reduces the consequence from *triggered action* to *misleading
information*. That is a meaningful reduction, not an elimination.

**And physical compromise is not the only route.** Secure boot and flash encryption protect
the boot chain; they do not protect a running application from its own bugs, a compromised
dependency, or a malicious update. An enrolled device can turn hostile without anyone
touching it.

The wording adopted in `PROJECT.md` and `05-security.md`:

> **Phase 1 protects against outsiders, but not against malicious or compromised enrolled
> devices.**

TESLA remains the upgrade path. Deferred, not dismissed.

## D-031 — `PROGRAM_ENABLE` is operator consent, not a hardware boundary

**Accepted.** `TX_ENABLE` is genuinely electrical: deasserted, TXD is physically held
recessive and no firmware can assert a dominant bit. `PROGRAM_ENABLE` cannot work that way,
because **no gate can electrically distinguish a UDS erase service from any other CAN
frame** — by the time `TX_ENABLE` is on, which mode 1 requires, the hardware cannot tell
diagnostics from programming.

So it is described as a **physical operator-consent input, enforced by firmware.** It
prevents *accidental* programming and makes intent explicit and physical. It does not stop
compromised or buggy firmware from issuing UDS writes in mode 2.

What actually defends against a compromised host is cryptographic: the flash authorisation
signed by the separate **ECU-image key** and verified on device A itself. `PROGRAM_ENABLE` is
defence in depth on top of that, not the thing doing the work. Invariant 5 reworded to say
which boundary is hardware and which is not.

## D-032 — Device B sends typed display assets directly to device C in V1

Device B is a transport peer, not an authority. In V1, Electron may use B to send layouts,
background images, palettes, gauge-style parameters, and other bounded display assets
directly to a target C over encrypted pairwise `ctl`; the transfer does not route through A.

All large objects use one bounded object-transfer service: typed manifest, explicit target
and compatibility, declared encoded/decoded sizes, whole-object SHA-256, resumable chunks,
inactive staging, and atomic activation. A failed or interrupted transfer leaves the old
object active. Display bundles contain data only — no scripts, bytecode, native modules, or
downloadable shaders — and format decoders enforce size limits before allocation.

Bulk transfer is rate-capped so it does not starve `rt`. Device A does not stop telemetry for
a display-asset update; C continues rendering the previous verified bundle until commit.
Batch delivery is sequential. Each C has distinct A↔C and B↔C secure relationships; when
native ESP-NOW LMKs are enabled, each edge uses a different LMK. B is configured and tested
for nine encrypted peers (eight C devices plus A).

## D-033 — ECU packages use an explicit maintenance-transfer state and a guarded switch

For ECU work, B may send A a critical `BeginMaintenanceTransfer` request. On acceptance, A
stops telemetry and logging cleanly, enters `MAINTENANCE_RX`, keeps authenticated `ctl` and
status alive, and receives exactly the declared ECU package through the same bounded object
transfer used in V1. It stages and verifies the package before any vehicle write is possible.

This is not a fifth CAN mode and does not enable CAN transmission. Programming additionally
requires the existing D-031 controls: signed ECU authorization verified on A, archive first,
vehicle stationary, acceptable battery voltage, explicit host confirmation, and physical
operator consent.

`PROGRAM_ENABLE` becomes a guarded physical switch on A. Firmware requires a fresh OFF-to-ON
transition for the current package and refuses to program if A booted with the switch already
on. This makes leaving the switch on incapable of pre-authorizing a later operation. D-031's
security distinction remains: the switch is firmware-sensed operator consent; `TX_ENABLE`
is the electrical transmit boundary, and the ECU-image signature defends against a
compromised B or host.

## D-034 — V1 displays use displayed-code PAKE provisioning through device B

For MVP/V1, this supersedes D-010/D-018/D-029's certificate, USB-only, and Noise join
choices. Those designs remain possible for a later public/multi-owner ecosystem; they are
not part of the private V1 fleet.

V1 device C may omit its user-accessible USB-C connector. A recessed physical button opens
a two-minute provisioning window on a fixed commissioning channel; C displays a fresh
random eight-digit code and permits at most three failed attempts. Electron discovers the
candidate through B and uses the entered code in an end-to-end password-authenticated key
exchange (PAKE) with C. B relays opaque frames and does not learn the code or PAKE session
keys. RSSI is candidate-sorting information, never authentication.

The first implementation spike evaluates ESP-IDF `protocomm_security2` (SRP6a + AES-GCM)
over a custom ESP-NOW transport. If it cannot be used cleanly, choose another maintained,
reviewed PAKE implementation; do not invent a PIN/HMAC or PIN/ECDH handshake.

Provisioning is a staged transaction. Electron encrypts and authenticates a pending roster
delta to A with a `project_admin_key` held only by Electron and A, bound to a fresh one-use A
challenge. It stages B's own peer record and sends C its project configuration through the
PAKE channel. C atomically activates an inactive configuration slot and then proves
possession of a join key derived from its A-to-C root. A promotes the pending roster member
only after that proof and supplies the telemetry broadcast key in `JoinAccepted`. The
displayed code is never sent to A and is erased with the PAKE state after the session.

Device A retains USB-C in V1 and is normally provisioned directly. The wizard may provision
C devices first; they receive a partial project and a unique Electron/C management root, then
remain visibly waiting until A receives the full initial roster. After A's real identity is
known, Electron sends each C its A peer record as nested end-to-end ciphertext that B cannot
read. An optional wireless A flow needs a physical button plus a trusted per-unit code/QR
because A has no display.

A provisioned C can open repair mode for its current project. Re-homing requires a separate
deliberate factory-reset gesture. Removing a member rotates the application broadcast key.
Although C may lose exposed USB, it retains concealed UART, EN/BOOT, power, ground, and
preferably JTAG fixture pads for manufacturing and last-resort recovery. The full protocol,
failure semantics, and acceptance tests are in `16-v1-wireless-provisioning.md`.

## D-035 — Release choices do not redefine the end-system architecture

The project has two independent planning axes that previous edits mixed together:

- **Capability phases** in `PROJECT.md`: phase 1 observes, phase 2 reads/writes ECUs, and
  phase 3 tunes. These describe the intended system as it grows.
- **Delivery stages** in `rollout/`: MVP, V1, and optional V2. These choose the smallest
  implementation needed for a particular release and vehicle.

A release omission means **not built in that release**, not **rejected from the end system**.
Current-state documents must label statements as one of: durable system invariant,
stage-specific implementation, or conditional extension. Only an explicit architectural
decision or non-goal removes a capability permanently.

This corrects the scope of several earlier decisions without rewriting their history:

- D-001/D-002 describe the CAN-FD-capable A variant and automotive power intent. They no
  longer require the 2014 STI MVP/V1 board to carry MCP2518FD. MVP uses TWAI+SN65HVD230;
  V1 uses classic CAN with automotive power/transceiver parts; an FD-capable A variant is
  added when a named vehicle requires it.
- D-006 selects the Waveshare display as the current MVP/V1 reference. It does not require
  every later C product to keep that exact module, connector set, or PCB; compatible custom
  hardware may replace it after the display and recovery requirements are preserved.
- D-004's wired display bus is not the default topology after D-022. Direct ESP-NOW on every
  C is the planned system topology; multi-drop CAN remains a conditional fallback if
  installed-car RF measurements justify it.
- V1 B is an unprivileged USB/radio courier. D-010's later standalone-controller direction
  remains valid: a future B may host the project-administrator service and UI if explicitly
  provisioned for that authority. Authority is never inherent in the device-B role. D-034's
  statement that it superseded D-010 was a mistaken reference; it does not.
- D-034's symmetric PAKE/roster scheme is the V1 private-fleet trust profile. Certificates,
  CRLs, address leases, and a Noise-based join remain a conditional public/multi-owner trust
  profile. They are not V1 requirements and are not deleted from the extensibility model.
- D-024's “permanent local subscriber” describes where logging executes, not an instruction
  to log continuously. The logger joins the sampling plan only for an explicitly requested
  run; raw capture is also explicit and conditional.
- The MVP tries nanopb for RT as well as CTL. The packed RT layout in D-018/D-028/D-029 and
  `14-wire-format.md` is the optimized fallback, not a reason to skip that measurement. The
  stable bootstrap/version requirement survives either body encoding.
- No Wi-Fi/IP path is built in MVP or V1. An on-demand bulk link remains a conditional later
  transport if measured object-transfer time requires it; it is never the always-on
  telemetry path.
- TPMS/device D is absent from the current MVP/V1/V2 rollout. It remains an optional future
  accessory, not a requirement of phase 2 and not a permanently rejected device type.

The following are durable unless another decision explicitly changes them: A is the only
vehicle-bus endpoint and legitimate `rt` publisher; C devices receive `rt` directly over
ESP-NOW in the planned topology; consequential actions use authenticated `ctl`; logging is
explicitly commanded; received objects are bounded, verified, staged, and atomically
activated; and ECU writes retain the physical, cryptographic, and vehicle-state interlocks.

## D-036 — Fix the selected MVP board identities

The MVP device-A controller is the **ESP32-S3-MINI Nano development board, S3-N16R8**
(16 MB flash, 8 MB PSRAM). Its exact vendor/revision and pinout must be captured before the
MVP CAN gate and SD wiring are frozen; similarly named Nano boards are not assumed compatible.

The selected Waveshare ESP32-S3-Touch-AMOLED-1.43 display uses the **SH8601** panel controller
and **FT3168** touch controller. Current-state documents must not present CO5300/CST variants
as alternative identities for this selected board. MVP/V1 supports one display BSP; a later
module is a separate C hardware variant, not a controller autodetection requirement.

## D-037 — Vehicle profiles are inputs; reuse the Nano board for B; isolate the protocol bench

The **2014 Subaru WRX STI is the primary reference vehicle**, but its CAN and diagnostic
knowledge is supplied as a versioned `VehicleProfile`, not compiled throughout the common
firmware. The project starts a growing database with this profile. A new vehicle should be a
data addition unless it needs a transport, checksum, bus generation, or acquisition behavior
the existing engines do not implement.

The V1 device-B prototype uses the same **ESP32-S3-MINI Nano S3-N16R8** development board as
the MVP device-A prototype. It omits A's CAN and vehicle-power peripherals. This is a
development/BOM convenience, not a requirement that later production A and B PCBs be equal.

Nanopb/ESP-NOW evaluation is a separate two-node software milestone before the product
vertical slice. One Nano runs the device-A-side candidate and the second runs a bidirectional
test peer using the future device-B hardware. The bench covers protected broadcast RT, pairwise
unicast CTL, commands and results in both directions, stream start/stop, data echo, replay and
foreign-project rejection, reset/counter behavior, timing, allocation, and packet-size gates.
The second node is test equipment and does not add B to the MVP product topology. Two nodes
are sufficient for the protocol decision; the later three-to-eight-Gauge RF test remains a
separate MVP acceptance test.

## D-038 — Implement SLCAN; keep raw-CAN and Console USB protocols separate

Device A implements **LAWICEL SLCAN** as the first and only currently selected generic
USB-to-CAN protocol. It runs on its own logical USB-CDC interface. The Console uses the
separate COBS-framed product protocol for provisioning, configuration, decoded telemetry,
logs, and object transfer; neither protocol is tunneled or multiplexed inside the other.

Device B has no CAN hardware and does not implement SLCAN. GVRET is deferred rather than
implemented in parallel. Add it only if SLCAN fails a measured SavvyCAN host-platform or
throughput requirement. SLCAN receive works in the appropriate passive mode; arbitrary raw
transmit additionally requires device A's unrestricted CAN mode and physical TX gate.

## D-039 — Device D is a service-tool class; the first tool discovers TPMS IDs

Rename the optional D role from **accessory** to **service tool**. Its first concrete form is
a TPMS tool used temporarily near the wheels, not a permanently installed telemetry source.
It decodes sensor IDs and sends bounded typed observations to the Console through B, or to A
for staging. It never publishes `rt`, sends raw CAN, or registers an ID in the ECU itself.

The Console presents the observations, lets the operator confirm the wheel mapping, and asks
A to perform the vehicle-specific ECU registration under A's normal CAN-mode and physical
interlock rules. Passive RF capture is the smallest scope. A 125 kHz LF circuit may later be
added to trigger a nearby sensor for reliable per-wheel capture; triggering a sensor is not
the same as programming the sensor. The whole tool remains outside the current rollout.

## D-040 — The product family may support older non-CAN diagnostic buses through A variants

The 2014 STI remains the classic-CAN reference and does not inherit speculative legacy
hardware. The end-system vehicle model is nevertheless broader than CAN: a named older
target may receive an A variant for K-line, J1850, or an OEM diagnostic interface.

Vehicle knowledge remains declarative where possible, but the boundary is explicit. A
`VehicleProfile` can select a supported transport and provide addresses, timing, requests,
and decoding rules. It cannot supply a missing electrical transceiver or protocol engine.
SLCAN is therefore the generic tooling interface for CAN-capable A variants only; the
Console product protocol remains available across vehicle-interface variants.

## D-041 — Name the user application Console

The user-facing PC/laptop application is the **Console**. Electron is its initial desktop
implementation technology, not its product role or permanent platform identity. Documentation
may say “Console (Electron)” where the implementation detail matters. Do not call it
Workbench or `main_console`.

## D-042 — Use the repository as namespace and prefix targets by software kind

The working project/repository name is **OBDuck**, written `obduck` in paths. Components use
`obduck/<kind>_<target>` rather than repeating the project name in a hyphenated artifact:

```text
obduck/fw_hub
obduck/fw_bridge
obduck/fw_gauge
obduck/fw_tpms_tool
obduck/app_console
obduck/lib_firmware
```

`fw_`, `app_`, and `lib_` identify the intended software/platform kind; the suffix identifies
the role. Within the monorepo these are root directories such as `fw_hub/`—there is no nested
`obduck/obduck/` directory. Shared schemas remain in `schema/`, and hardware, tools, docs,
and rollout plans keep their descriptive top-level directories.

## D-043 — Device type names: Hub, Bridge, Gauge

D-042 named the firmware targets `fw_hub`, `fw_bridge`, and `fw_gauge` but never stated which
device type each one serves. The repository then drifted: `README.md` called device A the Hub
while `PROJECT.md`, `03-hardware.md`, `12-system-overview.md`, and `rollout/README.md` called
device A the Bridge. `fw_bridge/` therefore read as device A in four documents and device B in
two, which is exactly the ambiguity a kind-plus-role naming scheme exists to prevent.

The mapping is:

| Type | Name | Firmware target |
|---|---|---|
| **A** | **Hub** | `fw_hub/` |
| **B** | **Bridge** | `fw_bridge/` |
| **C** | **Gauge** | `fw_gauge/` |
| **D** | TPMS Service Tool *(conditional)* | `fw_tpms_tool/` |

"Hub" fits device A because it is the single point every other device depends on — the sole
vehicle-bus endpoint, the sole legitimate `rt` publisher, and the network manager. "Bridge"
fits device B because bridging one transport to another is its entire job: ESP-NOW to USB,
with no CAN hardware and no inherent authority. Reserving "Bridge" for B also stops the word
from describing both the device that talks to the car and the device that talks to the laptop.

Use the type letter and the name interchangeably (device A, the Hub). Do not call device A a
bridge in running prose. `docs/archive/` keeps its original wording.

## D-044 — Freeze the MVP/V1 pair-root KDF before transport implementation

Pair roots use RFC 5869 HKDF-SHA-256 exactly as specified in `14-wire-format.md`. Project and
stable device IDs are 16 raw random bytes; the pair root is 32 bytes. The canonical peer IDs
are sorted by unsigned lexicographic byte order. A SHA-256 salt binds the exact OBDuck v1
label, project ID, and both canonical peer IDs. Independent HKDF-Expand labels derive 32-byte
directional CTL keys, the 16-byte native ESP-NOW LMK, and 32-byte directional join-proof
keys. Do not slice one combined output or use textual UUID forms.

The byte-exact known-answer vector is committed at
`schema/testvectors/pair_root_kdf_v1.json`. Protocol-bench transport code may not precede
this contract and must pass the vector in C; the Console must pass it in TypeScript.

## D-045 — Transport epoch and command boot nonce remain independent

The persisted `u16 epoch` prevents AEAD nonce reuse by the **sender** and participates in the
wire nonce with source and counter. The non-persisted 16-byte random `boot_nonce` identifies
the current boot of a **command target** and prevents commands captured before a Hub reboot
from being applied afterwards. Neither value is derived from the other.

State-changing commands must match the target's current `boot_nonce` before request-ID cache
lookup or mutation. `GetStatus` is the sole bootstrap exception: it is harmless, may use an
all-zero unknown nonce, and returns the current nonce over pairwise authenticated CTL. The
duplicate-result cache is scoped by sender, boot nonce, and request ID and is cleared at boot.

## D-046 — Add a group-authenticated beacon plane with two fixed MVP bodies

Runtime framing adds `plane = 0x03` for lossy project beacons and status beacons. Both use the
normal authenticated `NetHeader`, the Hub's single cross-plane epoch/counter sequence, and
ChaCha20-Poly1305 under the project broadcast key. Both continue at 1 Hz while RT streaming
is stopped.

`ProjectBeacon` carries the 16-byte project and Hub IDs, project revision, full dictionary
hash, and channel. A Gauge obtains the candidate Hub MAC from ESP-NOW receive metadata, then
commits that peer only after pairwise `GetStatus` proves the A/C key. `StatusBeacon` carries
CAN mode, bounded state flags, project/state revisions, Hub boot nonce, and last error. A
beacon is advisory and group-authenticated, not sender-authenticated against another enrolled
device; it cannot itself trigger an action.

## D-047 — Freeze a separate MVP Console USB product protocol

The MVP product USB interface is specified in `17-mvp-usb-protocol.md`. It uses a fixed
16-byte header, bounded protobuf payloads, CRC-16/CCITT-FALSE, COBS, and a zero delimiter.
The decoded record is capped at 2066 bytes and provisioning chunks at 1024 data bytes.
Provisioning uses an inactive resumable transaction and atomic commit; power loss before
commit leaves the old configuration active.

The Hub exposes this product protocol and LAWICEL SLCAN as separate logical CDC interfaces.
CAN mode and diagnostic-poller controls are direct-USB-only and have no radio forwarding
surface. The Console is a focused project/provisioning/live-view/log tool; SavvyCAN,
`can-utils`, and python-can remain the generic raw-CAN workbench.

## D-048 — Gauges do not control Hub runtime state

Device C is a Gauge, not a controller. In MVP and V1 it has no permission to start or stop
streaming or logging, select a telemetry plan, add a log marker, change a CAN mode, enable a
poller, or perform any other Hub state mutation. Hub firmware rejects such a request from a
Gauge even when its pairwise transport authentication is valid.

The Console is the sole runtime-command authority in MVP/V1. MVP reaches A directly over the
Console product USB interface. In V1, B may relay a Console command, but the command remains
authenticated end to end between Console and A; the ordinary Bridge credential cannot create
one. A future standalone Controller derived from B may receive an explicit controller
credential and runtime permissions. Being device B or implementing the Bridge transport
never grants that authority by itself.

The A/C pairwise channel remains useful for non-mutating `GetStatus`, Hub-key possession and
peer-binding proof, status reconciliation, acknowledgements, and explicitly display-scoped
events. None of those operations grants C control over Hub runtime state. This supersedes the
command-authority portion of D-037's protocol-bench description; the bench must prove that an
authenticated Gauge/test peer is still refused a Hub mutation.

## D-049 — Provisioned Hubs start RT automatically; streaming overrides are boot-scoped

Standalone Gauges must work when no Console or Bridge is present. After a normal boot with a
valid active project, vehicle profile, dictionary, and telemetry plan, the Hub therefore
starts the RT publisher automatically once its safe acquisition path is ready. This is local
Hub startup policy, not a command issued by a Gauge.

Console `SetStreaming` changes the desired streaming state for the current Hub boot only. It
is deliberately not persisted: after a reboot the Hub returns to the safe automatic-start
policy instead of leaving every Gauge dark because a laptop stopped a previous session.
Configuration or safety faults may keep RT stopped and must be reported in status. The Hub's
CAN transmit mode remains independently governed by D-036; automatic RT startup never
enables vehicle-bus transmission. Logging never starts automatically and remains an explicit
Console operation in MVP/V1.

## D-050 — An ordinary Bridge cannot originate a maintenance transition

The Bridge transport role never authorizes a Hub state change. In the optional ECU-package
flow, the Console creates the end-to-end authenticated `BeginMaintenanceTransfer` request and
an ordinary B only relays it. After A accepts the manifest and enters `MAINTENANCE_RX`, B may
deliver the matching declared object under its bounded staging permission; that permission
cannot enter maintenance mode, select a different object, or authorize vehicle transmission.

A later standalone Controller derived from B may originate the request only after receiving
a distinct controller credential and permission. This supersedes D-032's statement that B
may send the critical maintenance request; D-032's direct B-to-C display-asset path remains
current.

## D-051 — The Console is an MVP application; protocol gates follow actual endpoints

The Electron Console is one of the three MVP applications, alongside Hub and Gauge firmware.
Its first complete slice includes project creation, protected secret storage, direct-USB
device discovery and provisioning, and decoded live telemetry. Later MVP steps add Hub
commands and log management to that same application.

Cross-language testing is required where firmware and Console are both endpoints. G2
therefore requires the firmware C/C++ and Console TypeScript implementations of the product
USB protocol to pass the same framing, message, transaction, and command-semantic corpus.
G1 covers the ESP-NOW radio protocol whose MVP endpoints are Hub and Gauge firmware; it uses
committed known-answer vectors, host-built firmware tests, and the two-board bench. It does
not require production Console TypeScript to implement radio packet protection, replay
windows, beacons, or the RT codec merely to act as a second test implementation.

## D-052 — Stage MVP USB conformance by the feature that consumes it

D-047 freezes one MVP product USB protocol, but its entire registry does not become a
waterfall prerequisite for the first Console screen. G2, before step 6, covers the stable
record envelope, version/request rules, device discovery/status, provisioning transactions,
and decoded live-telemetry messages. Firmware C/C++ and Console TypeScript pass that shared
subset plus parser fuzzing.

Step 7 adds and verifies `ExecuteCommand`, command-authority/boot-identity vector class 9,
idempotent retry, and Gauge denial. Step 8 adds and verifies the log index/open/read/close
family and resume/hash behavior. The complete protocol remains specified up front; executable
feature behavior closes when its implementation exists. This refines D-051's scheduling of
the cross-language command corpus without changing its endpoint rule.

## D-053 — Protocol major is 1 and minor is 0

`14-wire-format.md` froze the byte offsets of `magic`, `major` and `minor`, and froze the
comparison rule — a differing major means incompatible, refuse, parse nothing further — but
never stated what `major` is. The only number in the repository was `protocol_major = 1`
inside `rollout/MVP.md`'s candidate RT message, which is not normative.

That gap defeats the mechanism it belongs to. Two independent implementations of a document
that calls itself frozen could each choose a different major and then correctly refuse to
speak to each other, both behaving exactly as specified. The bootstrap prefix exists so a
version mismatch is detectable without a handshake; it cannot do that while the value is
undefined.

**Protocol major is `1`. Protocol minor is `0`.** Both are stated normatively in
`14-wire-format.md`.

`minor` also gains the semantics it lacked: it increments for backward-compatible additions
within a major, and a receiver that sees a higher minor than it knows **accepts the frame**
and ignores fields it does not understand. A minor difference is never a reason to refuse.

Nothing is deployed, so if step 4's RT selection changes the frame body before the first
release, major becomes 2 at no cost. That is cheap now and expensive after a fleet exists.

## D-054 — A higher epoch is accepted and resets the replay window

The replay rule specified only two cases: lower epoch rejects, and same epoch with a counter
already seen or below the window rejects. It never said what a **higher** epoch does.

Since `epoch` is the sender's persisted boot counter, a higher epoch means the peer rebooted.
Leaving it unspecified invites an implementer to reject it as unexpected, which would produce
a system where a Hub is never heard again after a power cycle — the exact scenario the epoch
mechanism exists to handle. The failure would present as an intermittent field fault rather
than a specification violation.

**A frame whose epoch is higher than any seen from that sender is accepted if it
authenticates, and the receiver resets its replay window to that epoch with the counter
bitmap cleared.** No bound is placed on how far the epoch may advance, and no re-proof is
required first.

Accepting the higher epoch *is* the mechanism working, not an edge case in it. The epoch
costs a flash write per boot and two bytes per frame specifically to make "new boot"
distinguishable from "replayed recording"; rejecting the advance would keep the cost and
discard the benefit.

The residual risk is an enrolled device deliberately advancing the epoch to deafen a peer. A
bound was considered and rejected: the threshold would be chosen without field data, and it
creates a certain failure — a Gauge left unpowered while the Hub boots daily returns more
epochs ahead than any sensible bound and goes permanently deaf. On `rt` the risk is already
inside the insider limitation `PROJECT.md` documents plainly, where an enrolled device can
forge telemetry outright, which is strictly worse. On `ctl` the pair key is held only by the
two endpoints.

## D-055 — RT topics carry at most 16 slots under either candidate

The two RT candidates disagreed on topic width. The fixed-layout candidate used a `u32`
`present` bitmap, giving 32 slots. The nanopb candidate set `max_count: 16`. A 17-signal topic
was therefore legal under one and impossible under the other, and nobody authoring
`signals.yaml` could know their budget.

This was never a real conflict. The 16 is a static-allocation bound — the compile-time array
size nanopb needs to keep the RT path free of `malloc` — not an encoding limit. Either
candidate could carry either width. Two documents simply chose different numbers and nothing
reconciled them.

**A topic carries at most 16 slots. `present` narrows from `u32` to `u16`.**

The size arithmetic decides it. Using `MVP.md`'s own figures, a 16-slot nanopb message is
roughly 132 bytes of protobuf body and about 160 bytes on the wire — comfortable. A 32-slot
message is roughly 221 bytes of body, which **fails the protocol bench's own ≤ 180-byte
gate**, and about 249 bytes complete against a 250-byte ESP-NOW ceiling. At 32 slots the
nanopb candidate would be disqualified before the bench ran, turning step 4 from a measurement
into a formality.

At 16 slots the fixed-layout frame is 12 + 9 + 4 + 64 + 16 = **105 bytes** for a single
acquisition group, and both candidates are measured on the same payload shape.

A topic is a grouping, not a limit on how many signals the system carries; a dictionary may
hold several topics. This also closes an invariant-7 trap: slots are append-only and never
reused, so a dictionary grown past 16 while nanopb was later selected could not have been
repaired by renumbering.

## D-056 — Freeze `obduck/sigdict-canonical/v1` as the dictionary's canonical serialization

`14-wire-format.md` identifies a signal dictionary by "the full SHA-256 of its canonical
serialization" and `13-logging.md` stores that artifact, but **no document defined what the
canonical serialization is.** Since the hash is the dictionary's identity, two implementations
that serialize differently compute different hashes for the same dictionary, conclude they
hold different dictionaries, and refuse to interoperate under invariant 1.

**The canonical form is `obduck/sigdict-canonical/v1`:** sorted `key=value` lines, LF endings,
ASCII, with the format name as the first line. The canonical text is itself the stored
artifact.

Canonical YAML was rejected. YAML has no canonical form by design — quoting style, key order,
block versus flow, number formatting and anchors are all legal variations that change the
bytes — so adopting it would mean specifying a YAML subset and writing a conforming serializer
per language, then proving byte-equality between them. Standard libraries do not agree by
default. RFC 8785 JSON canonicalization was also considered and rejected as adding a second
format to reason about, with ECMAScript number-formatting edge cases, for no gain at this
scale.

Storing the canonical text directly is what makes invariant 11 hold without ambiguity: the
bytes stored are exactly the bytes hashed, so there is no question of whether a stored file
round-trips to the same identity. `13-logging.md` is corrected from `dicts/<sha256>.yaml` to
the canonical text artifact.

## D-057 — mbedTLS is the crypto backend on both host and device

The transport needs SHA-256, HMAC-SHA256, HKDF-SHA256 and ChaCha20-Poly1305. The
implementation places these behind a thin interface with a selectable backend, so this
decision is a backend choice rather than a rewrite.

**mbedTLS is the backend on the host build and on the device build.** One implementation, so
host tests exercise the code that ships.

The usual argument for mbedTLS here — that the ESP32-S3 accelerates SHA-256 — turns out to be
nearly irrelevant. The operation running continuously is ChaCha20-Poly1305 at up to 60 Hz, and
the S3 has no ChaCha engine, so the hot path is software under any choice. The accelerated
SHA-256 serves HMAC and HKDF, which run at provisioning and join, not per frame.

That leaves correctness assurance, where a split backend is the weak option: the code tested
on the laptop would not be the code in the car, and known-answer vectors catch functional
divergence but not timing behaviour, stack usage, or a compiler-specific defect on the other
side. mbedTLS additionally ships with ESP-IDF, so the firmware gains no new dependency and no
registry assumption to be wrong about — a live concern, since `07-libraries.md`'s claim that
nanopb was available on the Espressif component registry proved false.

The cost is stated plainly: the host build gains a dependency, so W0's property that host
tests build offline from a clean checkout must be preserved by vendoring mbedTLS or by a
documented install step. libsodium was considered — `07-libraries.md` previously preferred it
for its misuse-resistant API — but it adds a dependency on the device as well, obtained the
same way the nanopb assumption failed.

## D-058 — The Console baseline is Node 22.12 and Electron 41

Node 20 caps Electron at 39.x, which carries two high-severity advisories in `extract-zip`, a
transitive dependency of `@electron/get`. The exposure is narrow — install-time only, used to
unpack the Electron release archive, absent from the shipped application and unreachable at
runtime — but `npm audit --audit-level=high` fails on it and no `overrides` remedy exists.

**The baseline is Node ≥ 22.12 and Electron ≥ 41.7.2**, recorded in `versions.json`,
`app_console/package.json` engines, and the CI setup step.

The deciding factor is timing rather than severity. `app_console` is scaffolding with no UI,
so a two-major Electron jump costs almost nothing today and steadily more with every week of
interface work. V1's packaging and notarisation work pushes toward a current Electron anyway.
Taking the jump now clears the finding outright rather than carrying an exception with a
review date that will be forgotten.

Developers must install Node 22 locally; the environment skill records this.

## D-059 — Vendor the nanopb runtime; pin the generator with pip

`07-libraries.md` stated that nanopb is available as an Espressif component-registry package,
and that claim was the stated reason it was cheap to adopt. It is not published under
`nanopb/nanopb` or `espressif/nanopb`, and the pinned `0.4.9.2` tag ships no
`idf_component.yml`. That document is corrected.

**The nanopb runtime is vendored into `lib_firmware` at the pinned version, and the Python
generator is installed with pip at that same version.** Generated `.pb.c`/`.pb.h` are
committed, and CI re-runs generation with a check step, exactly as `gen_schema.py` outputs
already work.

The runtime is three `.c` files and their headers and is designed to be dropped into a
project, so vendoring is proportionate rather than heavy-handed. It keeps host and device
compiling byte-identical code, needs no network at build time, and preserves offline
clean-checkout builds. nanopb is firmware-only; the Console uses `ts-proto`.

An `idf_component.yml` git reference was rejected because it feeds only the ESP-IDF build,
leaving host tests needing a second mechanism for the same library — and `CLAUDE.md` requires
protocol code to build and run on the host. A git submodule was rejected as disproportionate
friction on every clone and CI checkout for three C files.

## D-060 — Step 5 provisions real keys; there is no development-key build flavour

`MVP.md`'s delivery order puts the radio fan-out at step 5 and the provisioning wizard at step
6, so step 5 needs encryption keys before the thing that creates them exists. `MVP-PLAN.md`
answered this with a development-key build flavour, mitigated by a claim that CI would refuse
to release it — a claim no release workflow implemented.

**There is no development-key build flavour. Step 5 obtains real randomly generated keys
through the USB provisioning transaction already implemented in both endpoints, driven by a
command-line tool rather than the Console wizard.**

This removes the hazard instead of containing it. No key material enters the source tree, so
there is nothing to grep for, no flavour to block, and no exception to remember. The firmware
reads keys from storage exactly as it will in production, so step 5 stops exercising a code
path that ships to nobody. The tool is early step-6 work rather than scaffolding to discard.

What made the original approach dangerous was not the hardcoded keys themselves but the
silence of the failure: a board still running the step-5 build would keep working perfectly on
keys published in the repository history, with nothing to indicate it. That is what
`12-system-overview.md` § 7 means by retrofitting identity onto a working network.

Step 5's mitigation paragraph in `MVP-PLAN.md` is deleted rather than weakened, and step 7's
exit criterion about development key material is replaced by the absence of any such material.

## D-061 — The MVP voltage signal is control module voltage, PID `0x42`

`MVP.md` suggested "battery voltage" in the initial signal set. Standard OBD-II defines no
battery-voltage PID. The nearest is PID `0x42`, control module voltage — the ECU's own supply
rail, which tracks battery voltage loosely but sits downstream of wiring and load and diverges
under cranking and charging.

**The slot is `control_module_voltage_v`, sourced from OBD-II PID `0x42`.** `MVP.md`'s prose
is corrected to match.

Naming matters more than sourcing here because invariant 7 makes it permanent: slots are
append-only and never reused, and changing a signal's unit or meaning is a rename rather than
an edit. A placeholder named `battery_voltage_v` that later proves to measure the ECU rail
cannot be quietly corrected — repairing it means tombstoning the slot forever. An accurate
name costs nothing today.

If the vehicle capture in step 2 finds a true battery voltage among the Subaru SSM parameters,
it is added as a **new** appended slot. That is cheap and requires no tombstone.

The signal also earns its place for a reason unrelated to gauges: it changes slowly, so
pairing a roughly 1 Hz signal with 50 Hz engine speed is what exercises the per-acquisition-
group freshness machinery invariant 2 depends on.

## D-062 — A tombstone is four lines, and the canonical grammar is stated

`obduck/sigdict-canonical/v1` was frozen by D-056 as sorted `key=value` lines, but
`14-wire-format.md` never listed the keys. The generator's output became the de facto
specification, and its tombstone branch emitted a key nobody else knew: a retired slot carried
`slot.NNN.retired_in`, a free-text value read straight through from `signals.yaml`. The Gauge
parser had no case for it and refused the whole dictionary as unknown. The only firmware
tombstone test fabricated a tombstone by flipping `status` on an active slot, a shape the
generator never produces, so nothing caught it. The first real retirement, the exact action
invariant 7 prescribes, would have left every Gauge unable to render until its firmware was
updated.

**A retired slot serializes as exactly four lines, `status=retired`, `name`, `unit` and
`type`, all four required and no other slot key permitted. `retired_in` leaves the canonical
form. The complete grammar of `obduck/sigdict-canonical/v1` is stated normatively in
`14-wire-format.md`, including the v1 bounds every consumer enforces.**

`retired_in` was the only free-form value in a byte-exact form, and free-form values are where
independent implementations diverge first. It is provenance, not any party's contract: no
Gauge, Hub, logger or Console behaves differently depending on when a slot was retired. That
is a narrower claim than "the identity covers only what a consumer interprets", which the form
does not satisfy anyway, since it already hashes `source`, `log_hz` and the vehicle profile
id that a display never reads. The retirement point stays in `signals.yaml` as an unsigned
integer revision, is refused on an active signal and required on a retired one, and is copied
into `slots.lock.json`, the append-only history record, where the lock check freezes it.

The four retained lines are the fields the registry already compares for a retired entry.
`name` is required because name reservation is part of the contract: the parser's duplicate-name
check and its refusal to resolve a retired name both depend on it. `unit` and `type` are
immutable once written and let a reader of a log's embedded dictionary see what the dead slot
was. A tombstone that also carried `group`, `max_age_ms`, `log_hz` or `source` would be a
second spelling of one dictionary, so the parser rejects it.

This completes v1 rather than redefining it. The document never enumerated the keys, no
committed artifact contains a tombstone, and no committed identity changes. It is also the last
free change: once a dictionary containing a tombstone has been provisioned to any device, a
change to the key set is a new form name, never a redefinition of this one.

The parser requires all four keys on a tombstone and rejects the active-only keys there. The
generator drops `retired_in`. A tombstone vector is generated from a fixture and checked by the
same path as the two existing generated vectors, and the C++ and Python parsers both consume it;
the Console joins when it parses an embedded dictionary out of a log.

## D-063 — Acquisition groups are identified by membership, and an emitted group is complete

An RT acquisition group carries `age_ms`, a `present` bitmap and the present values, and no
group identifier. `14-wire-format.md` did not say how a receiver decides which declared
acquisition group a wire group is. Two readings were equally consistent with it: derive the
group from which declared group the present slots belong to, or take wire group *k* as declared
group *k*. If the Hub and a Gauge chose differently, freshness would attach to the wrong
signals and nothing would report it, which is invariant 2 failing silently.

A second gap sat beside it. The Gauge refreshed a group's age whenever any known member was
present and rewrote only the present slots, so a member the Hub stopped sending kept its last
value under a fresh age, indefinitely.

**A wire group is identified by membership: the declared acquisition group that its present
slots belong to. An emitted group is complete: the Hub includes every active member of that
declared group, and a member whose acquisition failed is present with NaN, never omitted. On
applying a group, a receiver first clears the value of every active slot of the identified
group that is absent from `present`, then applies the present slots, then refreshes the
group's age.**

Membership costs no bytes and uses a binding the dictionary already carries. Positional
identity is rejected because the Hub emits only the groups due in a given frame, so position
carries no stable meaning. A group whose present slots span two declared groups is refused
whole, because no single age applies to it. A group whose present bits name only slots the
dictionary does not carry, or only retired slots, is ignored with no state change. A group
absent from a frame is untouched and keeps ageing under its last reported age, which is what
makes a stopped poller visible. A group in which every member failed still carries its
membership bits with NaN values, so the receiver can identify it.

The clearing rule is invariant 2 at the receiver. Freshness is tracked per group and values per
slot, and without it a sender that drops a member leaves a value under an age it did not earn.
It costs nothing on the wire and is a few lines in the snapshot. A test holds one member out
of a group while a sibling in the same group keeps updating, and requires the held member to
render no-data.

## D-064 — Request IDs are random, and every command is idempotent by domain state

The Hub records the result of a state-changing command under the sender ID, its boot nonce and
the request ID, so a retry returns the recorded result instead of applying the command again.
Two things were wrong with the promise attached to that. The store has sixteen entries, and a
retry of an evicted entry executed again, which the test named "without ever double applying"
asserted. And the Console numbered requests from one each time it started while the Hub kept
its boot nonce for as long as the car stayed on, so a Console restarted mid-drive could send a
new command under an old ID and receive another command's recorded result, because the store
compares no payload.

Persisted counters, a Hub-reported high-water mark and a new operation-identity field were all
considered. Each is a general mechanism for a problem the commands do not have. The Hub's
runtime functions are singletons that are on or off: streaming, the telemetry plan, one
logging session. Setting one of them twice changes nothing. The only command that was not
naturally idempotent was `AddLogMarker`, and it needs an identity at the marker, not at the
transport.

**The Console draws every USB request ID at random from a cryptographically secure source,
nonzero, 32 bits, and keeps no counter. Every state-changing command is idempotent by domain
state: `SetStreaming` and `SelectTelemetryPlan` set a desired state, `StartLog` ensures a
logging session exists and returns that session's identity, `StopLog` ensures none exists,
and `AddLogMarker` carries a Console-chosen marker identity that the Hub does not add twice.
The Hub's result cache is a bounded best-effort optimisation: a retry answered from it receives
the recorded response, and a retry that misses executes again, which changes nothing. No
implementation may rely on the cache to prevent a double apply.**

The request-ID field is a frozen 32-bit header field, so a 128-bit identifier would need a
schema change; a random 32-bit value fits as is, and the chance of two colliding within one
Hub boot is about n² in 2³³, negligible for the commands a boot sees. Randomness needs no state
on either side, which matters because the Console is not always present and keeps no continuity
across its own restarts; every scheme that needed such continuity was a hazard waiting for the
first restart. Provisioning and any future maintenance session already follow the same shape,
a random transaction identity and idempotent steps.

The boot-nonce rules of D-045 are unchanged: a command from a previous Hub boot is still
rejected on its stale nonce, and `GetStatus` is still the zero-nonce bootstrap. The per-connection
`REQUEST_ID_CONFLICT` rule for a reused ID with a different payload is unchanged. Step 7 defines
the marker identity and the session identity `StartLog` returns when it adds the command
payloads. The misleading test name and the header comment that claimed the cache never double
applies are corrected to say what the cache actually guarantees.

## D-065 — The nanopb generator runs from a fetched checkout of the pinned tag

D-059 vendored the nanopb runtime and said the Python generator is installed with pip at the
same version. That half proved impossible. PyPI's `nanopb` package stops at 0.4.9.1, and the
`nanopb-0.4.9.2` tag carries no Python packaging metadata at its root, so
`pip install git+https://github.com/nanopb/nanopb@nanopb-0.4.9.2` fails with "does not appear
to be a Python project". `versions.json` nevertheless recorded that git specification as the
install route, and a fresh machine following it could not regenerate anything.

**The generator is the `generator/` directory of a checkout of the pinned tag, obtained by
`tools/vendor_nanopb.py --fetch` and run under an interpreter that carries the protobuf and
grpcio-tools pins in `versions.json`. There is no pip route to the pinned version, and
`versions.json` no longer claims one.**

`tools/gen_nanopb.py` prefers that checkout because it is provably the same tag the vendored
runtime came from, and `tools/vendor_nanopb.py --check` verifies the runtime's hashes offline.
This changes how the generator is obtained, not what it produces: the committed `.pb.c` and
`.pb.h` are unchanged and `gen_nanopb.py --check` still verifies them. Regeneration needs the
network once, to fetch the tag; every check runs offline, which keeps W0's clean-checkout
property for everything CI runs.

## D-066 — The RT body is the fixed layout; the bench measures the selected stack

The plan preferred nanopb for RT unless a two-board bench failed its gates, and kept a fixed
layout as the fallback. Two things changed after that was written. The fixed layout was
implemented, vector-pinned and tested during G1 and step 3, and no nanopb RT message was ever
written. The candidate sketched in `MVP.md` carries one age per value, while the frozen body
carries one age per acquisition group, so the bench as written would have compared two data
models rather than two encodings of one.

**The RT body is the fixed layout in `14-wire-format.md`. It is no longer a candidate or a
fallback. Nanopb remains the codec for the `ctl` plane. The protocol bench no longer selects an
encoding: it measures the selected stack on two boards, for encode and decode time, stack and
memory use, protected-packet behaviour, simultaneous RT and CTL load, and radio range. Vector
classes 3 to 5 are authored from the frozen layout before the bench runs, not produced by it.**

On the merits the two were close, and that is why the hedge was not worth carrying. Protobuf
packs floats at four bytes too, so the size difference is tags and length prefixes, about ten
bytes on a 115-byte frame. Both encode and decode in tens of microseconds against a 16 ms
budget. Protobuf's real strength, adding a field a later firmware understands and an older
Gauge skips, buys little on this plane: the body's meaning comes from the content-addressed
dictionary pushed over `ctl`, and the body's structure has no reason to grow. Against that,
the fixed layout keeps the hot path free of a codec dependency, parses in a trivially bounded
walk, is marginally smaller, and is the one that exists. Uniformity across planes was the one
argument for nanopb, and it does not outweigh the rest.

Nothing is deployed, so this costs nothing now. If a different body is ever needed, D-053's
protocol major is the mechanism, and a change before the first release is a number.

## D-067 — Gauge layouts have a bounded semantic model before they have a wire format

The Display Studio needs one deterministic model that the Console can validate and the Gauge can
interpret, but the encoded `DisplayBundle`, renderer ABI, asset formats and activation compatibility
identifier are intentionally not frozen yet. Leaving the semantic model unbounded until that later
decision would move ordinary array and geometry failures into a decoder and make the editor promise
configurations the firmware cannot hold.

**The pre-wire Gauge layout is bounded data: at most eight views, sixteen compiled styles, and eight
widgets per view. A numeric scale permits zero through six decimal places. Signal names carry at
most 39 UTF-8 bytes, expected units 11, labels 15, and view names 23; the C++ arrays include one
additional terminating NUL. Colors are 24-bit RGB integers. Bounds are positive integer rectangles
inside the selected 466 × 466 or 280 × 456 panel. The four widget kinds are dial, number, bar and
lamp. Only used, semantically distinct styles consume the compiled-style bound.**

These are static-allocation and authoring limits, not field widths or a serialized schema. A later
DisplayBundle decision may choose any bounded encoding but must decode into this model or explicitly
replace it. Hardware revisions remain separate profile identities even where geometry matches.
Unknown future signal names remain valid layout data and degrade only that widget; a known signal
with the wrong type or asserted unit is incompatible.

`layout.hpp` and `dictionary.hpp` carry the firmware constants. The Console mirrors them for early
feedback, and a test reads those headers and fails if the copies or panel geometries drift. This is
deliberately a drift check rather than code generation while the wire model remains open; once the
DisplayBundle schema is frozen, its generator becomes the natural single source.

`dirty_epsilon` is measured against the last value actually marked for repaint, not the last value
evaluated. Otherwise a long sequence of individually small changes can leave the visible gauge
arbitrarily far behind the current value.

## D-068 — The MVP provisioning bundle carries identity, keys, roster, channel and dictionary

`17-mvp-usb-protocol.md` specified the provisioning transaction but not what the bundle it
transfers contains, beyond "only the records and secrets that device needs". `CommitProvision`
could therefore verify bytes and activate nothing, and R3 could not write a validator. Step 5
provisions real keys through this path (D-060), so the gap sat on the critical path to the
first radio test.

**The bundle is one bounded protobuf message, `ProvisioningBundle` in
`schema/provisioning.proto`, encoded by nanopb on the firmware and ts-proto on the Console
exactly as `usb.proto` is. Format 1 carries, for every device: the bundle format, the project ID
and revision, the target's stable ID, role and hardware string, the ESP-NOW channel, the
broadcast application key, and the canonical signal dictionary. A Gauge's bundle adds the Hub's
stable ID and exactly one pair root, the one it shares with the Hub. A Hub's bundle adds the
roster: one entry per Gauge carrying its stable ID, factory MAC, role and pair root.**

The dictionary travels as its canonical `obduck/sigdict-canonical/v1` text, and the receiving
device computes its identity from the bytes rather than trusting a declared hash. A Gauge whose
dictionary disagrees with its Hub's finds out at join, when the authenticated `JoinAccept` binds
`dict_id` to the Hub's hash (`14-wire-format.md`), and refuses to render: invariant 1, enforced
where it always was. A dictionary change therefore means re-provisioning each Gauge over USB.
Pushing the dictionary from the Hub over `ctl` would avoid that, but needs a control message
that is not specified, and would have put a second decision and a new protocol surface on the
critical path. It is deferred, not rejected.

A Gauge's bundle does not carry the Hub's radio MAC. `MVP.md` has Gauges learn it from receive
metadata on the group-authenticated `ProjectBeacon`, and a MAC written at provisioning would be
a second source for one fact. It does carry the Hub's stable ID, because the pair-root KDF
(D-044, `pair_root_kdf_v1.json`) takes both device IDs.

**Least privilege is structural, not a check.** A Gauge's bundle has no field that can hold a
roster or another device's pair root, and no bundle carries a secret its device does not use.
MVP's Console authority is physical USB possession, so no bundle carries `project_admin_key`.

**Format 1 deliberately omits four things, each deferred rather than rejected:**

- **The vehicle profile and the telemetry plan.** Neither has a runtime format; step 2's vehicle
  half defines them, and they join this message as new fields then. Until it does, the Hub
  publishes from a simulated source, as the Gauge already does.
- **The display layout.** A layout is its own object type (`OBJECT_TYPE_DISPLAY_BUNDLE`),
  installed by its own staged transfer, and its format is not frozen. `MVP.md`'s project model
  lists a layout *reference* per device for this reason.
- **Permissions.** In MVP they are a function of role: `MVP.md` grants a display no
  state-changing command at all. Storing a derived value would create a second copy that could
  disagree with its source. A field is added when a permission exists that can be granted.

**`CommitProvision` refuses a bundle unless all of these hold**, which is what
`17-mvp-usb-protocol.md` transaction step 5 means by "all nested fields validate":

- it decodes within the bounds in `provisioning.options`, and its format is one this build
  supports;
- its target stable ID, role and hardware match the device, its project ID and revision match
  the manifest, and the revision is not below the active one;
- it carries exactly its role's sections: a Gauge bundle has a Hub ID and one pair root and no
  roster, a Hub bundle has a roster and neither of the Gauge fields;
- every key is 32 bytes and not all zero, every stable ID is 16 bytes and not all zero, roster
  IDs are unique and none is the Hub's own, and every MAC is six bytes, unicast and not all zero;
- the channel is 1 to 11, the set `16-v1-wireless-provisioning.md` treats as usable in every
  deployment region;
- the dictionary parses as canonical v1.

The dictionary parser lives in `gauge_ui` today, and the Hub needs it too. The validator
therefore takes it as an injected interface, like the digest and staging store in
`dispatcher.hpp`, rather than making the provisioning component depend on a display component.

**A refusal is reported coarsely to the machine and precisely to the operator.** The detail
registry keeps its existing codes where they fit: a bundle that does not decode is
`MALFORMED_PAYLOAD`, the wrong device or role is `WRONG_TARGET`, an unknown format is
`UNSUPPORTED_BUNDLE_FORMAT`, and a rollback is `ROLLBACK_REVISION`. Two codes are appended:
`BUNDLE_CONTENT_INVALID` (23) for every other content rule, and `CONFIGURATION_STORE_FAILED`
(24) for an acceptable bundle that could not be persisted. The response's `human_detail` names
the exact rule, such as `CHANNEL_INVALID`, so a Console can say what to fix without the
registry growing a code per rule. A store failure is reported as a failure even though the next
boot may run the new configuration, and the Console trusts the revision a reconnecting `Hello`
reports over the commit's reply, as transaction step 6 already requires.

The commit path in `usb_protocol` does not know what a configuration is. It hands the staged,
digest-verified bytes to an injected activator, which the provisioning component implements, and
a build with no activator refuses every commit rather than reporting an activation that
persists nothing. A first provisioning also adopts the stable ID the manifest assigns, so
`Hello` reports it for the rest of that boot and not only after the next one.

## D-069 — MVP gains a receive-only Bridge, built after the protocol bench

`MVP.md` excluded device B, and `rollout/README.md` gave MVP two device types. The owner wants
the Console to see live telemetry over the radio, with no cable to the car, before the vehicle
work in step 2 and before logging. That is an exception to the rollout scope rule, under which a
feature moves earlier only when it is needed to prove the stage's outcome. It is recorded as the
owner's choice of delivery order, not as a change to what the MVP must prove.

**MVP includes a receive-only Bridge: the ESP32-S3-MINI Nano S3-N16R8 of D-037 on the laptop's
USB. It receives the Hub's group-authenticated RT broadcast, decodes it against its provisioned
dictionary, and serves it to the Console over the MVP USB product protocol as
`SubscribeTelemetry` and `TelemetryEvent`, the messages the Hub serves over direct USB. It
transmits nothing on the radio. It relays no command, log, configuration or object, provisions no
other device, and holds no pair root, roster or `project_admin_key`.**

- **Provisioning.** Over USB, through the transaction in `17-mvp-usb-protocol.md`. Bundle format 1
  gains a Bridge role whose bundle carries only the common fields: format, project ID and
  revision, its own stable ID, role and hardware, the channel, the broadcast key and the canonical
  dictionary. "Exactly its role's sections" (D-068) then means no Hub ID, pair root or roster. The
  Hub's roster does not list the Bridge: they have no pairwise relationship, and receiving a
  broadcast needs none.
- **Its product interface** answers `Hello`, `GetStatus` for its own state, the provisioning
  transaction and the telemetry subscription. It refuses `ExecuteCommand`, which exists in MVP
  only on the Hub's direct USB dispatcher (D-047).
- **The telemetry is the Hub's, unchanged.** Acquisition times and per-group ages are the Hub's,
  stamped at acquisition. A group the Bridge has not heard within its declared maximum age is
  reported stale, never as its last value (invariant 2). A dictionary whose identity differs from
  the Hub's binding yields no values (invariant 1).
- **Order.** A new MVP step 4b follows the protocol bench, whose second board is this hardware.
  The Hub publishes RT from a simulated source under its provisioned broadcast key, as D-068
  anticipated, until step 2 defines the runtime telemetry plan. Step 5 may start on that source
  after step 4b; its exit still needs step 2's real signals. Step 2's vehicle half is scheduled
  after step 4b, and stays an MVP step.

**Why receive-only.** Relaying commands needs the Console/A runtime-control envelope that `V1.md`
requires to be frozen and vector-tested first (wire-format classes 10 and 11), and pairwise A/B
links. Delivering objects needs V1's object-transfer service. A receiver needs neither, gains no
authority, and cannot affect the Hub or the vehicle, because it does not transmit. On the RT plane
it is trusted exactly as a Gauge is: like every holder of the broadcast key it could forge RT,
which is why RT is advisory (invariant 12).

What does not change: the Console remains the only Hub runtime-command authority in MVP, over
direct USB, and Gauges still need neither Console nor Bridge at runtime. The V1 Bridge — command,
log and object relay, and wireless provisioning — is deferred, not rejected, and extends this one
rather than replacing it.

## D-070 — The Gauge serves the product protocol on the S3's built-in USB-Serial-JTAG port

R3's Gauge firmware used TinyUSB for two CDC interfaces, the product protocol and the log.
TinyUSB takes the S3's USB PHY from the chip's built-in USB-Serial-JTAG controller, so every
flash after the first needed the board's BOOT and RESET buttons, and the boot log was lost
because it went out before any host could open the TinyUSB port. The owner asked to keep the
built-in port.

**The Gauge carries the Console product protocol on the ESP32-S3's built-in USB-Serial-JTAG port
and does not use TinyUSB. A build-time choice, the diagnostics build, gives that port to the
ESP-IDF log instead, and the product protocol is then unreachable. UART0, on header J10, carries
the log in the default build, and boot messages and panics in both.**

- The chip fixes that port's USB descriptors: it is Espressif's "USB JTAG/serial debug unit",
  303A:1001. So `17-mvp-usb-protocol.md`'s rule that interface descriptors name their function
  cannot hold for it. The rule exists so the Console never chooses between ports by their
  order; a Gauge exposes exactly one port, and `Hello` says what is on it.
- Flashing needs no buttons: the host resets the chip into download mode through the port,
  whatever the application is doing. On the bench board the RTS reset after writing brings the
  chip back up in the bootloader, so the after-write reset is the watchdog
  (`esptool --after watchdog_reset`).
- Opening the port resets the chip into its application. Provisioning has to tolerate that:
  staging and the active configuration live in flash, and a session resynchronises on a record
  delimiter. Whether the provisioning tool works through it is not yet tested on a board.
- The ROM prints a few lines on the port at every reset, before the application starts. The
  record framing discards them as a malformed record.
- The Hub keeps TinyUSB. It needs SLCAN and the product protocol on separate interfaces (D-038),
  which one built-in port cannot provide, so its flashing still needs the buttons.
- The receive-only Bridge (D-069) needs one product port, and can use the same arrangement.

## D-071 — The 1.43 Gauge board ships with either panel controller, and the firmware drives both

D-006 said the board is SH8601 with FT3168 touch, and D-036 fixed that identity: current-state
documents were not to present CO5300 as an alternative, and MVP/V1 was to have no controller
detection. Waveshare's product page now lists the panel as "SH8601/C05300" and touch as
"FT3168/FT6146", and the vendor's own demo for this board reads the panel ID at boot and picks an
init sequence from it. The owner's first unit is a CO5300 (2026-12-22): its ID read returns 0xFF,
and driven as a CO5300, with that controller's 6-column offset, its picture sits where it should.
An SH8601-only build would refuse it.

**The Waveshare ESP32-S3-Touch-AMOLED-1.43 is one board with two possible panel controllers,
SH8601 and CO5300. The Gauge firmware reads the panel ID at boot and drives either, as the
vendor's demo does: `0x86` is SH8601, `0x33` is CO5300, and `0xFF` is treated as CO5300 with a
logged warning, because an undriven line also reads 0xFF. Any other ID is refused and the panel
is sent nothing. This supersedes D-036's single-controller rule for this board. D-036's choice
of the board, and of FT3168 touch, stands.**

- Both controllers go through `espressif/esp_lcd_sh8601` with per-controller init sequences, as
  the vendor's demo does. No second driver component is added.
- 0xFF is the weak case: a CO5300 and a dead line read the same. It is acceptable because the
  picture shows the difference at once, and anything unexpected is refused rather than guessed.
- This is not general autodetection. Any other module is still a separate C hardware variant
  with its own qualification, as D-036 says. The two 1.64 boards in the Gauge UX plan are
  separate board profiles and are unaffected.
- The display-profile IDs already distinguish `WAVESHARE_143_SH8601` and `WAVESHARE_143_CO5300`,
  so a layout can target either.

## D-072 — The Hub reboots into its ROM bootloader on a 1200-baud open of its second interface

The Hub's TinyUSB device takes the S3's built-in USB-Serial-JTAG port, because the Hub needs two
interfaces, SLCAN and the product protocol (D-038, D-070), and the built-in port is one. With
that port gone, the host cannot reset the chip into download mode, and every flash needed the
board's BOOT and RESET buttons. The owner asked for flashing without them.

**When the host sets the Hub's second interface to 1200 baud, the Hub drops off the USB bus,
hands its internal USB PHY back to the USB-Serial-JTAG controller, and restarts into the ROM's
download mode. `tools/flash_board.py` sends that request, finds the bootloader's port by the
chip's MAC, which the Hub's own ports carry as their serial number, and flashes. The behaviour is
on by default and a Kconfig option turns it off.**

- It is the convention Arduino uses for native-USB boards, and no tool here sets that rate
  otherwise. Only the directly attached host can ask, which is the same authority MVP already
  grants it (D-047).
- The Hub stops capturing and stops RT while it waits in the bootloader, as for any reset, and
  starts again on the watchdog reset after flashing or on a power cycle. Its CAN TX pin is not
  driven by the ROM, so CTX depends on the pull-up the bench procedure checks, as at any reset.
- The disconnect comes first because without it the host never saw the Hub leave: it kept the
  TinyUSB device it had enumerated and never enumerated the bootloader behind it (2026-12-22).
- The bootloader's port is matched by MAC, not by name: two boards plugged into the same socket
  get the same port name, and the Gauge's port was once mistaken for the Hub's that way.
- A build that must never be rebooted over USB turns it off; that decision belongs with V1's
  production configuration.

## D-073 — The radio link uses ESP-IDF's `esp_now` API directly; the `espressif/esp-now` component is not adopted

`rollout/README.md` and `07-libraries.md` asked for Espressif's higher-level `espressif/esp-now`
component to be evaluated before transport code was written. It is a framework on top of the
IDF's `esp_now` API: its own packet header with retransmission, acknowledgement and multi-hop
forwarding; an ECDH key exchange with AES-CCM payload encryption; initiator/responder
provisioning; OTA over ESP-NOW; remote debug logging and console; and device-binding control.

**The `link_espnow` component wraps ESP-IDF's `esp_now` API directly. `espressif/esp-now` is not
a dependency.** The owner chose this on 2026-12-22.

Most of what the component offers duplicates designs this project has already frozen or
scheduled: authenticated encryption, nonces and replay (D-044 to D-046), USB provisioning and
V1's displayed-code PAKE (D-034), V1's signed update path, and direct subscription with no relay.
Adopting it would mean either two security layers or reopening frozen formats. Its header would
also take bytes from the 250-byte frame that `14-wire-format.md` budgets, and it would be one more
dependency to pin and audit. The raw API is small, and `link` already isolates it (invariant 9).

Deferred, not rejected: the component's remote debug module is the one piece that could earn a
place, for reading a Gauge's log in the car with no USB cable. Adopting it would be a new
decision, with its version pinned in `versions.json` first.

## D-074 — The ctl fragment transport: flags, acknowledgement, retry and deadline

`14-wire-format.md` gave the `ctl` fragment header — `stream_id` u16, `frag_index` u32,
`frag_total` u32, `flags` u8, then payload — and the rule that a stream completes and verifies
or fails explicitly, with bounded retransmissions, bounded attempts and a wall-clock deadline.
It named six flags and gave none of them a value, said nothing of what an ACK or NACK carries,
gave no retry count, timeout or deadline, had no registry of CLOSE failure codes, and did not
say how a request that fits in one fragment, and its response, map onto a stream.
`12-system-overview.md` added "cumulative ACK plus selective NACK". The protocol bench's
pairwise tests — `GetStatus`, echo, refused mutations, timeout, retry exhaustion, explicit
failure, and the 500 ms query gate under 60 Hz RT — could not be written until these existed,
and choosing them quietly in bench code would have frozen them by accident. The owner approved
this on 2026-12-22.

**The `ctl` fragment header keeps its frozen fields and offsets. `flags` is a bitfield:**

| Bit | Value | Name | Meaning |
|---:|---:|---|---|
| 0 | `0x01` | `OPEN` | The initiator's first frame of a stream. Fragment 0 of the opening message |
| 1 | `0x02` | `DATA` | Carries fragment `frag_index` of `frag_total` of this direction's message |
| 2 | `0x04` | `ACK` | Payload is an acknowledgement record. No message data |
| 3 | `0x08` | `NACK` | Payload is a list of missing fragments, asking for them now |
| 4 | `0x10` | `CLOSE` | The sender's last frame of the stream. Payload begins with a close record |
| 5 | `0x20` | `CRITICAL` | On `OPEN` only: a receiver that does not understand the opening message must refuse the stream with `UNSUPPORTED_CRITICAL`, never ignore it |
| 6-7 | | reserved | Zero on transmit, ignored on receive (the D-053 minor rule) |

Valid combinations are `OPEN|DATA`, `OPEN|DATA|CRITICAL`, `DATA`, `DATA|CLOSE`, `ACK`, `NACK`
and `CLOSE`. Any other combination, `frag_index >= frag_total`, `frag_total == 0`, or a
`frag_total` that differs between fragments of one message is `MALFORMED` and closes the
stream. `ACK` and `NACK` frames carry `frag_index = 0` and `frag_total = 0`.

**Records**, little-endian, after the 11-byte fragment header:

| Record | Layout | Notes |
|---|---|---|
| ACK | `u32 contiguous` then `u32 selective` | Every fragment below `contiguous` has arrived (cumulative); bit k of `selective` means fragment `contiguous + 1 + k` has too |
| NACK | `u8 count` then `count` × `u32 frag_index` | At most 16 entries. Sent when a gap is seen, so the sender need not wait out a timeout |
| Close | `u16 code` then `u16 detail` | `detail` is code-specific and diagnostic; logic never branches on it. When `DATA` is also set the fragment's bytes follow the 4-byte record |

**The close-code registry** (`u16`, values permanent, appended only). These are transport
outcomes. An application's own answer — `PERMISSION_DENIED`, `WRONG_STATE` and the rest — is
the `StatusCode` inside the response message, so one operation keeps one result vocabulary
across USB and radio.

| Code | Name | Meaning |
|---:|---|---|
| 0 | `COMPLETE` | Delivered, and for an object verified by length and SHA-256 |
| 1 | `TIMEOUT` | The stream's deadline passed |
| 2 | `RETRY_EXHAUSTED` | A fragment's retransmissions ran out |
| 3 | `CANCELLED` | The initiator abandoned the stream: operator, shutdown, or a newer request |
| 4 | `MALFORMED` | A header, a flag combination or a record did not decode, or fragments disagreed |
| 5 | `UNSUPPORTED` | The opening message is of a type the receiver does not handle, and was not critical |
| 6 | `UNSUPPORTED_CRITICAL` | The same, and it was critical |
| 7 | `TOO_LARGE` | Over the receiver's declared limit, refused before any data |
| 8 | `INTEGRITY_FAILED` | Reassembled length or SHA-256 did not match the manifest |
| 9 | `BUSY` | No free stream slot for this peer |
| 10 | `PEER_RESTARTED` | The peer's epoch advanced mid-stream, so its state is gone |
| 11 | `INTERNAL_ERROR` | |

**A request that fits in one fragment, and its response, are one stream of two frames.**

1. The initiator picks a `stream_id`: random, nonzero, and not in use for this peer. It sends
   one frame, `OPEN|DATA` (plus `CRITICAL` for a critical message), `frag_index 0`,
   `frag_total 1`, payload a `CtlEnvelope`.
2. The responder answers on the same `stream_id` with one frame, `DATA|CLOSE`, `frag_index 0`,
   `frag_total 1`: the close record (`COMPLETE`) followed by the response `CtlEnvelope`. A
   refusal at the transport level is a bare `CLOSE` with its code.
3. The response is the acknowledgement. Nothing acknowledges the response: if it is lost, the
   initiator times out and sends the request again under a new counter, and the responder
   answers again. That is safe because `GetStatus` and echo are harmless and every
   state-changing command is idempotent by domain state with a request-ID cache (D-064).

A message longer than one fragment uses `DATA` frames with a sliding window, `ACK` and `NACK`
as above, and ends with `DATA|CLOSE` on its last fragment from the sender of that message; the
receiver of the final message answers with a bare `CLOSE COMPLETE` (or a failure). An object
transfer is the same with the `ObjectManifest` as the opening message.

**Bounds** (MVP and V1; a later decision may tune them from bench and car data):

| | Value | Why |
|---|---|---|
| Per-fragment retransmit timeout | 60 ms, doubling, capped at 240 ms | Above ESP-NOW's own MAC retries and one 60 Hz RT period, so a fragment is not resent while the link is still trying |
| Retransmissions per fragment | 4 (five transmissions) | At 10 % loss, 1 in 100,000 fragments exhausts |
| Deadline, single-fragment request | 500 ms from `OPEN` | The bench's gate: succeed or fail explicitly within 500 ms under 60 Hz RT |
| Deadline, multi-fragment stream | 2 s + 100 ms per fragment, never more than 60 s unless the opening message states a longer one | Explicit and bounded; an ECU package states its own |
| Total attempts per stream | 2 × `frag_total` + 8 | Bounds a lossy link that keeps losing different fragments |
| Window | 4 fragments in flight per stream | |
| Streams | 2 open per peer per direction | One command and one object, so a status query is not queued behind a bundle |

**`ctl` never starves `rt` (invariant 4).** The transmitter sends RT first. Between two RT
frames at most 4 `ctl` frames are sent; at 60 Hz that is 240 frames a second, far above what an
MVP object needs and well below ESP-NOW's capacity. A `ctl` frame waiting for that budget
waits; an RT frame never waits for `ctl`.

`14-wire-format.md` § *CTL plane* is rewritten to carry the flag table, the three records, the
close-code registry, the single-fragment mapping and the bounds, and loses "candidate" for this
section; vector class 13 is added for `ctl` fragment framing (headers, flag combinations,
records, refusals). `12-system-overview.md` § *`ctl` plane* points to it. `control.proto` is
unchanged by this decision.

## D-076 — The ESP-NOW primary master key is a fixed, public protocol constant

D-044 derives a 16-byte native ESP-NOW LMK for each peer edge. ESP-NOW also takes one
device-wide primary master key, set by `esp_now_set_pmk()`, with which it protects each LMK;
both ends of an encrypted peer must hold the same PMK and the same LMK. Nothing in the project
specified the PMK. Left unset, ESP-IDF's built-in default applies, which is a value a future
ESP-IDF could change, and two devices built against different ESP-IDF versions would then fail
to talk with no error but silence.

Three choices were weighed:

| Option | For | Against |
|---|---|---|
| A. A fixed public constant, stated in `14-wire-format.md` | No provisioning change; every build agrees regardless of ESP-IDF version; nothing pretends to be secret | Native encryption's secrecy rests on the per-edge LMK alone, which is already the case for every secret here |
| B. HKDF from the project broadcast key, label `OBDuck/espnow-pmk/v1` | Project-bound | Every enrolled device holds the broadcast key, so it is no more secret than A; and it uses a key that is also used directly as an AEAD key as KDF input |
| C. A random PMK in the provisioning bundle | Secret from outsiders | A new bundle field, validator rule and vector, for defence in depth below a layer that already authenticates every frame |

**Option A. The PMK is the 16 bytes of ASCII `OBDuck-PMK-v1` followed by three `0x00` bytes,
set explicitly by `link_espnow` at start on every device.** The owner approved this on
2026-12-22. Any fixed value would do; this one says what it is. Native ESP-NOW encryption
remains what `14-wire-format.md` already calls it: defence in depth and link delivery, never a
replacement for application authentication. The secret that matters for it is the per-edge LMK
from D-044.

The verification is on the two bench boards: encrypted unicast between LMK peers with matching
PMK and LMK delivers; a mismatched LMK, and separately a mismatched PMK, deliver nothing; and
broadcast RT and beacons from the same MAC keep arriving, unencrypted at link level, while the
encrypted peer exists. Until that run, the decision stands on ESP-IDF's documented behaviour.

Each Gauge is one encrypted peer of the Hub, so a Hub image with an eight-Gauge roster must
raise `CONFIG_ESP_WIFI_ESPNOW_MAX_ENCRYPT_NUM` above ESP-IDF's default before that roster is
installed.

`14-wire-format.md` § *MVP/V1 private-fleet pairwise key separation* gains the paragraph that
states the PMK and the rule that native encryption is never relied on for authentication;
`link_espnow` sets that constant by default.

## D-075 — `EchoRequest` and `EchoResponse`

`PROTOCOL-BENCH.md` asks for "bounded `EchoRequest`/`EchoResponse` payloads at several sizes"
in both directions, and no schema defined them. Echo is the only way to measure the `ctl` path
by payload size without a state change: `GetStatus` has a fixed-size answer, and every other
command mutates. The owner approved this on 2026-12-22.

**`control.proto` gains two messages and two registry values:**

```proto
// A diagnostic round trip. Harmless: it reads nothing and changes nothing. Any peer holding a
// pair key with this device may send it; permissions are not involved because nothing is
// authorised. Bounded in control.options.
message EchoRequest {
    uint32 sequence = 1;
    bytes payload = 2;          // max_size 1024: up to five fragments
}

message EchoResponse {
    uint32 sequence = 1;        // the request's
    bytes payload = 2;          // the request's payload, byte for byte
}

// CtlMessageType additions
CTL_MESSAGE_TYPE_ECHO_REQUEST = 7;
CTL_MESSAGE_TYPE_ECHO_RESPONSE = 8;
```

- Never critical: a receiver that does not implement echo closes the stream `UNSUPPORTED`,
  which is itself an explicit, measurable answer.
- 1024 bytes makes a multi-fragment echo possible (five fragments of about 200 bytes), so the
  bench measures fragmentation, the window and NACK, not only single frames.
- A responder answers at most 10 echoes a second per peer and refuses the rest `BUSY`, so echo
  cannot be turned into a load generator against `rt`'s transmit budget.
- Echo is product protocol, not bench-only: a Bridge or Console diagnosing a weak link in the
  car needs the same round trip. It can be compiled out later by a production decision.

`control.proto` and `control.options` change and are regenerated; `14-wire-format.md` lists
echo in the `ctl` message registry. `PROTOCOL-BENCH.md` needs no change.

## D-077 — The ctl transport's open points: how streams end, acknowledgement, stream IDs, unknown streams and GetStatus over the radio

D-074 specified the `ctl` fragment transport and left points open, which
`14-wire-format.md` § *Not yet specified* listed and vector class 13 marked as provisional.
Starting to implement it showed four more:

- D-074's index rule, read literally, refuses its own `ACK` and `NACK` frames, which carry
  `0/0`.
- Critical is marked twice, by the `CRITICAL` flag and by `CtlEnvelope.critical`.
- `control.proto` says an unknown non-critical message is ignored, where D-074 closes its
  stream `UNSUPPORTED`.
- Echo's rate limit (D-075) reused `BUSY`, which the registry defines as no free stream slot.

Two implementations cannot interoperate while these stay open. The owner approved these
answers on 2026-12-23.

**Frames.**

1. `frag_index < frag_total` and `frag_total != 0` apply to frames that carry `DATA`. `ACK`,
   `NACK` and a bare `CLOSE` carry `frag_index = 0` and `frag_total = 0`. Any other value is
   `MALFORMED`.
2. Every fragment but a message's last carries exactly 211 bytes of message data, so fragment
   *k* starts at byte 211 × *k* of its message. A shorter fragment before the last is
   `MALFORMED`.
3. A message that expects an answer ends with plain `DATA`. The stream's final message, which
   nothing answers with data, ends with `DATA|CLOSE`, and only on its last fragment. When the
   final message spans more than one fragment, its receiver answers with a bare `CLOSE`:
   `COMPLETE`, or a failure. A single-fragment response is not acknowledged, as D-074 says.
   For an object, the `ObjectManifest` opens the stream and the object's data is the final
   message.
4. The receiver of a multi-fragment message sends one `ACK` (cumulative plus selective) for
   each `DATA` frame it receives on the stream, new or repeated, so a lost `ACK` costs one
   retransmission and not a stall. It sends a `NACK` as soon as it sees a gap. There are two
   exceptions. The response acknowledges a request's last fragment. The bare `CLOSE`
   acknowledges a final message's last fragment.

Two consequences of rules already in force are also stated, because class 13 tests them:

- A `NACK` names at least one fragment, because it is sent when a gap is seen. An empty one is
  `MALFORMED`.
- Bytes after an `ACK` record, after a `NACK`'s entries, or after a bare `CLOSE`'s record are
  ignored, because a later minor may extend a record (D-053).

**Streams.**

5. The high bit of `stream_id` is 0 when the initiator has the lower logical address of the
   two peers, and 1 otherwise; the rest is random and nonzero overall. Two peers opening
   streams at the same moment can never pick the same ID. Each side keeps one ID space per
   peer. A frame's direction is then known from its ID, with no flag spent on it.
6. A frame for a stream the receiver has no record of is answered with a bare `CLOSE` carrying
   new code 12, `UNKNOWN_STREAM`. A `CLOSE` is never answered, so two confused peers cannot
   start a loop. A receiver remembers the 8 most recently closed stream IDs of each peer for
   2 s, with the code each closed with, and ignores frames for them with two exceptions. The
   first is a repeated `OPEN`, as rule 7 says. The second is a repeated last fragment of a
   final message, which is answered with the same bare `CLOSE` again: that `CLOSE` was its
   acknowledgement (rule 4), and it may have been lost. The memory covers a late `ACK` and a
   repeated response, which would otherwise draw `UNKNOWN_STREAM`. Because a fragment that
   overtakes its stream's `OPEN` would draw `UNKNOWN_STREAM` too, an initiator sends only its
   `OPEN` until that fragment is acknowledged, and opens its window after.
7. A repeated `OPEN` of a stream already answered and remembered as closed is run again and
   answered again. Every `ctl` operation is safe to repeat: `GetStatus` and echo read nothing
   and change nothing, and every command is idempotent by domain state (D-064). This is how a
   lost response is recovered, and the responder stores no response to replay.
8. When the first fragment of a multi-fragment response arrives, the initiator's deadline
   becomes that moment plus 2 s plus 100 ms × the response's `frag_total`. It is never more
   than 60 s from `OPEN`, whatever a peer claims. A responder sending a multi-fragment response
   bounds it the same way from its first fragment.
9. When a stream's total-attempt bound runs out, the stream closes `RETRY_EXHAUSTED`. A
   single-fragment request cannot reach that code. Its sends fall at 0, 60, 180 and 420 ms, and
   its 500 ms deadline comes first, so it closes `TIMEOUT`.
10. The `ctl` transmit budget is a bucket of 4 frames. It is refilled to 4 on every RT send,
    and every 1/60 s while no RT is sent, so a device that publishes no RT still sends `ctl`
    at the rate D-074 sized. A frame waiting for budget waits; RT never waits for `ctl`
    (invariant 4).

**Messages.**

11. `GetStatus` over the radio is a `CommandRequest` with `get_status` set (registry value 3).
    It is answered by a `StatusReport` (value 5) on success, the message `GetStatusResponse`
    carries over USB. A refusal is a `CommandResult` (value 4) whose `status` says why. One
    operation keeps one answer on both transports.
12. Over the radio, `CommandRequest.sender_id` must equal the device ID of the peer the frame
    authenticated as, or the request is refused `PERMISSION_DENIED`. A field the sender
    writes never names a principal other than the one the pair key proves (invariant 6).
    V1's relayed Console commands travel in their own end-to-end envelope, and that
    envelope's specification states its own rule.
13. The `CRITICAL` flag on `OPEN` must equal `CtlEnvelope.critical`, or the stream closes
    `MALFORMED`: the transport reads the flag and the dispatcher reads the field, and they must
    not disagree. An opening message of an unknown type closes `UNSUPPORTED` when it is not
    critical, and `UNSUPPORTED_CRITICAL` when it is. The receiver does not act on it either
    way. On a `ctl` stream, that `UNSUPPORTED` close is what `control.proto`'s "ignore and
    carry on" means, and the comment is corrected to say so.
14. An echo over the responder's rate closes with new code 13, `RATE_LIMITED`. `BUSY` keeps its
    one meaning, no free stream slot, because logic that retries on `BUSY` would retry a rate
    limit at once.

`14-wire-format.md` § *CTL plane* is rewritten to carry these rules and loses § *Not yet
specified*. The close-code registry gains 12 `UNKNOWN_STREAM` and 13 `RATE_LIMITED`. The
`CtlEnvelope` comment in `control.proto` is corrected, which changes no field. Vector class 13
loses its provisional marks and gains frames for codes 12 and 13.

## D-078 — A final message whose last fragment would carry 208 to 210 bytes ends with an empty `DATA|CLOSE`

D-077 rule 2 makes every fragment but a message's last carry exactly 211 bytes. D-077 rule 3
ends a stream's final message with `DATA|CLOSE`, whose 4-byte close record leaves room for at
most 207 bytes. Together they cannot encode a final message whose length leaves 208 to 210
bytes for its last fragment. One fragment holds at most 207 bytes, and two need at least 211
in the first. The same is true of every length *L* with *L* mod 211 in 208 to 210. This is no
corner case: an `EchoResponse` carrying a 200-byte payload encodes to a 210-byte
`CtlEnvelope`. Writing the transport's fragmenter found it. The owner chose this fix on
2026-12-23, over fixed 207-byte fragments for final messages and over a separate bare `CLOSE`
after a plain `DATA`.

**When the last fragment of a final message would carry 208 to 210 bytes, those bytes travel
in a plain `DATA` fragment, and the message ends with one more fragment: an empty
`DATA|CLOSE` carrying the close record.** A fragment before a message's last may then carry
fewer than 211 bytes in exactly one place: at `frag_index = frag_total − 2`, carrying 208 to
210 bytes, followed by an empty `DATA|CLOSE`. Everywhere else D-077 rule 2 stands.

- Offsets do not change. Fragment *k* still starts at byte 211 × *k*, and the empty last
  fragment adds nothing.
- The encoding stays unique. A sender uses the extra fragment only for those remainders. A
  fragment at `frag_total − 2` may carry 208 to 210 bytes or 211. Fewer than 208 would have
  fitted after the close record, so it is `MALFORMED`, as is any short fragment elsewhere.
- One check moves from the frame to the stream. The parser cannot see a fragment's
  successor. So a short fragment at `frag_total − 2` passes the frame check, and the stream
  refuses it `MALFORMED` unless the message's last fragment is an empty `DATA|CLOSE`. A request
  never needs this form, because it ends with plain `DATA` and no record.
- It costs one extra frame for about 1.4 % of final-message lengths, and nothing for the rest.

`14-wire-format.md` § *CTL plane* states the exception where it states D-077 rule 2. Vector
class 13 gains a valid frame for the short fragment and refusals for a short fragment
elsewhere.

## D-079 — Every response is acknowledged, a closed stream's CLOSE is sent again, and the PMK check becomes an observation

A review of the ctl transport's first implementation on 2026-12-23 found a gap in D-074 and
D-077, some wording the implementation could not honour exactly, and a claim in D-076 that the
pinned ESP-IDF documentation does not support.

- **The gap.** A single-fragment response is not acknowledged (D-074). A lost one is recovered
  by the initiator's repeated `OPEN` running again (D-077 rule 7). That works only when the
  request was a single fragment. After a multi-fragment request, the initiator resends the
  request's last plain `DATA`, not its `OPEN`. The responder has already closed the stream and
  ignores that frame. So the stream fails `RETRY_EXHAUSTED`, though the responder may have acted.
- **The wording.** D-077 rule 4 promises one `ACK` per `DATA` frame. An implementation under
  its transmit budget sends the newest cumulative state instead.
- **D-076.** It says both ends of an encrypted peer must hold the same PMK. ESP-IDF 5.5.5's
  documentation (`esp_now.rst`, § *Security*) says the PMK encrypts each stored LMK and the LMK
  encrypts the frame. It does not say whether different PMKs prevent delivery.

The owner approved these answers on 2026-12-23.

1. **Every response is acknowledged.** When an initiator holds a whole response, single-fragment
   or not, it answers with a bare `CLOSE COMPLETE`. The responder keeps the response and resends
   it on the retransmit schedule until that `CLOSE` arrives. A single-fragment response closes
   `TIMEOUT` 500 ms after its first send; a multi-fragment one keeps its own deadline. This
   replaces D-074's "nothing acknowledges the response" and the exception D-077 rule 3 made for
   a single-fragment response. A single-fragment exchange is three frames. The initiator
   completes when the response arrives, so its latency does not change.
2. **A closed stream's CLOSE is sent again.** A receiver ignores frames for a stream it
   remembers as closed, with one exception. If it closed that stream by sending a bare `CLOSE`,
   each repeated data-carrying frame (`OPEN|DATA`, `DATA` or `DATA|CLOSE`) draws that same
   `CLOSE` again, because the `CLOSE` was its answer and may have been lost. This one rule
   covers a lost acknowledgement, a lost refusal and a lost `TIMEOUT`. It replaces the
   exceptions in D-077 rule 6, and it replaces D-077 rule 7. A repeated `OPEN` is no longer run
   again: the response's own retransmission recovers a lost response, so the transport never
   runs one request twice. A caller that retries opens a new stream, which D-064's request-ID
   cache makes safe.
3. **`DATA|CLOSE` carries `COMPLETE` and nothing else.** A transport failure is a bare `CLOSE`.
   A `DATA|CLOSE` with any other code is `MALFORMED`, judged from the frame alone. A bare
   `CLOSE COMPLETE` acknowledges a final message and is never an answer to a request. An
   initiator that receives one while it waits for a response closes the stream `MALFORMED`, and
   does not answer it.
4. **Acknowledgements may coalesce.** Each `DATA` frame a receiver accepts, new or repeated,
   schedules a cumulative `ACK`. The exceptions are a request's last fragment, which the
   response acknowledges, and a final message's last fragment, which the bare `CLOSE`
   acknowledges. Each frame that shows a gap, new or repeated, schedules a `NACK`. Pending ACKs
   go as one frame carrying the newest state, and pending NACKs likewise. This replaces D-077
   rule 4's "one `ACK` for each".
5. **Two bounds, stated exactly.** The limit of 4 retransmissions per fragment counts every
   resend, whether a timer or a `NACK` prompted it. A responder's response deadline runs from
   the first send of the response's first fragment.
6. **Echo's rate is a token bucket.** Each peer has a bucket of 10 tokens, refilled at one per
   100 ms. Each echo takes one, and an echo that finds none closes `RATE_LIMITED`. Sustained,
   that is 10 a second, with bursts of up to 10, so a rolling second can see 20. MVP adopts no
   global limit across peers: only test equipment sends echo, and the transmit budget already
   protects RT.
7. **The PMK check becomes an observation.** The fixed public PMK of D-076 stands, for the
   reason D-076 gave: every build sets the same value, whatever ESP-IDF's default is. Its board
   check changes. It no longer expects that "a mismatched PMK delivers nothing". The bench
   records whether encrypted unicast delivers when only the PMKs differ, and a later decision
   states the PMK's role from that evidence. The LMK checks stand: matching LMKs deliver, a
   mismatched LMK delivers nothing, and broadcast keeps arriving throughout.

`14-wire-format.md` § *CTL plane* is rewritten for rules 1 to 6, and its PMK paragraph for
rule 7, as is the `link_espnow` comment that names the PMK check. Vector class 13 gains a
refusal: a `DATA|CLOSE` that carries a failure code.

## D-080 — Received radio frames queue by plane

`link_espnow` copies each received frame into one 16-deep queue shared by every plane, and a
full queue drops the newest frame. Two things go wrong. A burst of RT can push out a ctl frame,
which the ctl transport then recovers only by retransmission. And the RT frame lost is the
freshest one, when an older one is the one worth losing. The handover listed this as an open
decision for step 5. The ctl transport's radio runner (`rollout/execution/01-ctl-transport.md`
§1.4) needs it now. The owner chose this on 2026-12-23, over a single queue that drops its oldest
frame and over one queue shared by RT and beacons.

**The ESP-NOW receive callback files each frame by plane, into one queue per plane.**

- **Filing.** The callback reads byte 0, the magic, and byte 5, the plane, of the cleartext
  `NetHeader`, and nothing else. A frame too short to carry them, with another magic, or of an
  unknown plane is dropped and counted.
- **RT: a queue of 4, latest wins.** A full queue drops its oldest frame. RT is lossy by design,
  and a newer frame carries every group's age afresh (invariant 3).
- **Beacons: a queue of 4, latest wins,** for the same reason.
- **ctl: a FIFO of 16.** A full queue refuses the arriving frame and counts it. RT never takes
  its room, and a ctl frame lost there is recovered by the transport's retransmission.
- **Arrival times.** Each queued frame keeps its arrival time on the device's monotonic clock,
  so latency is measured from arrival, not from when a task got to the frame. The ctl
  transport's timers keep the task's own clock, which only moves forward.
- **Draining.** The task that owns the radio takes every queue's frames. Within a plane they
  come in arrival order; across planes no order is promised, because nothing depends on one.
- **What the callback does not do.** It never blocks and authenticates nothing. Authentication
  stays in `radio_session`, after the queue. A flood that claims the ctl plane can fill the ctl
  queue before anything checks it. That is a radio denial of service, which no queue prevents,
  and the overflow counter shows it.

`12-system-overview.md`'s plane table says this in its *Queue* row. The handover's open
decision on the receive queue is closed by this entry.

## D-081 — `TelemetryEvent.signals` is bounded by one topic: 16

`schema/usb.options` caps `TelemetryEvent.signals` at 32. It justifies the number as "the
widest topic any dictionary may legally contain (`tools/gen_schema.py` hard-fails above 32)".
That stopped being true at D-055: a topic carries at most 16 slots, `present` is a `u16`, and
the generator refuses a seventeenth slot. 32 is the `u32` bitmap D-055 replaced.
`17-mvp-usb-protocol.md` says only that the event carries "bounded signal identifiers/values".
So the product protocol's widest message was sized by a dead number, and a reader of the
normative document could not know the budget. The handover listed this as an open decision
for step 6, and the Hub's first `TelemetryEvent` needs it. The owner approved this on
2026-12-23.

**A `TelemetryEvent` carries the values of one topic. `signals` holds at most 16 entries, the
topic bound of D-055, and `ages` at most 8, the groups a dictionary may declare. A device
advertises 16 in `SizeLimits.max_telemetry_signals` and
`SubscribeTelemetryResponse.max_signals_per_event`. An event with more is refused, not
truncated.**

- **One topic is all an event can name.** An event names its dictionary by SHA-256, and an
  `obduck/sigdict-canonical/v1` dictionary holds exactly one topic. Both producers fill one entry
  per active slot of that topic: the Bridge from the Hub's broadcast, and the Hub from its own
  RT.
- **32 described nothing.** No device could build an event wider than 16. A bound wider than
  anything that can exist is a budget nobody can check, and a receiver sized for 32 accepts
  what no sender produces.
- **Size does not decide it.** The widest event, 16 signals and 8 groups, encodes to 292 bytes
  in the committed vector, and nanopb's own bound is 521. Both are far inside the 2048-byte
  payload cap.
- **A second topic is a later question.** D-055 lets a dictionary hold several topics; the v1
  canonical form does not. A dictionary form with more than one topic is a new format, and the
  event's bound is decided again with it. Nothing in MVP has a second topic.

`17-mvp-usb-protocol.md` § *Live telemetry and commands* states the bound. `schema/usb.options`
sets `max_count:16`, and both endpoints' generated code, typed bounds and tests follow it. The
vector corpus's widest event carries 16 signals, and its over-bound case 17.

## D-082 — One command cache: `ExecuteCommand` goes through `CommandTarget` only

Two caches could answer a retried `ExecuteCommand`. `usb_protocol`'s dispatcher keeps, for one
USB connection, the last four responses to state-changing requests, keyed by request ID,
message type and a fingerprint of the payload. `boot_identity::CommandTarget` keeps sixteen
results for one Hub boot, keyed by `(sender_id, boot_nonce, request_id)`, as D-045, D-064 and
`17-mvp-usb-protocol.md` require. With both in the path, a retry was answered by whichever
cache still held it. The connection's cache forgets at a cable bump, and the boot's does not.
And the dispatcher looked its cache up before anything read the boot nonce, which
`14-wire-format.md` forbids: a command captured before a reboot could be answered from a cache
instead of refused. Step 7 needs `ExecuteCommand`, so it needs one answer. The owner approved
this on 2026-12-23.

**`ExecuteCommand` goes through `CommandTarget` only: the boot nonce is checked first, then the
result cache keyed by `(sender_id, boot_nonce, request_id)`. The dispatcher's per-connection
cache stays for every other state-changing request, the provisioning family and the telemetry
subscription, and never sees `ExecuteCommand`.**

- **One answer.** A retry is answered from one place, whether or not the cable moved.
- **The order is the wire format's.** A stale nonce is refused before any request-ID lookup,
  and only `CommandTarget` applies that order.
- **The boot is the scope step 7 asks for.** Its exit wants a retry answered "including after a
  USB reconnect during the same Hub boot". A per-connection cache cannot give that.
- **Provisioning keeps its cache.** Its requests carry no sender and no boot nonce. Their
  persistence across a reconnect is the transaction ID, and the per-connection cache suits
  them.

What going through `CommandTarget` means in detail:

- **A reused request ID is still `REQUEST_ID_CONFLICT`.** `CommandTarget` keys on no payload, so
  the recorded result carries a fingerprint of the request, and a different payload under the
  same key is a conflict, not a replay. Like the cache itself, this holds while the entry is
  held (D-064). A conflict never overwrites the record it collided with.
- **A replay is the recorded response, byte for byte.** A recorded result is 32 bytes. It
  holds the status, the detail code, the state revision and up to 16 characters of
  `human_detail`, from which the response is rebuilt.
- **`GetStatus` keeps its bootstrap exception inside `ExecuteCommand`.** It is
  `CommandTarget`'s zero-nonce class, never recorded, and answered with the `StatusReport` that
  product-protocol `GetStatus` and the radio give (D-077 rule 11). `ExecuteCommand` carries all
  seven commands of step 7's operation set. Every one but `GetStatus` names the current nonce,
  `GetLogStatus` included, which is a query and is not recorded.
- **The same refusals as the radio.** A zero or stale nonce is `WRONG_STATE` and a target with
  no boot identity is `INTERNAL_ERROR`, as `ctl_dispatch` answers them. A refusal reports
  state revision 0.

`17-mvp-usb-protocol.md` § *Request, response, and event rules* and § *Live telemetry and
commands* are rewritten to say which cache each request uses, what `ExecuteCommand` carries and
in what order it is checked. `schema/usb.proto` gains `ExecuteCommandResponse`: the response
preamble, the shared `CommandResult`, and the `StatusReport` for `GetStatus`.

## D-083 — What a command's answer carries, on USB and over the radio

Writing wire-format class 9 from the documents found two things the code decides and the documents
do not. `17-mvp-usb-protocol.md` says an `ExecuteCommandResponse` holds the response preamble, a
`CommandResult` and, for `GetStatus`, a `StatusReport`, but not which of them a refusal fills, and
the Console's decoder needs to know. `14-wire-format.md` gives the status code of a radio refusal
in two cases and no detail code at all, while `ctl_dispatch` already answers with the USB
protocol's registries. The handover listed the second as built without a decision. The owner chose
both as built on 2026-12-23.

**An `ExecuteCommand` refused at docs/17's step 1, on authority or the Hello gate, is answered by
the preamble alone, as every type's dispatcher refusal is. From step 2 on, the preamble and the
`CommandResult` carry the same status and detail code, and the result adds the header's request ID
and the state revision, 0 for a refusal. The refusals of steps 3 to 5 (no boot identity, a zero or
stale nonce, a conflicting request ID, another project revision) carry detail `NONE`. A
`GetStatus` that succeeds adds the `StatusReport`.**

**A radio `CommandResult` uses docs/17's status and detail registries. `ctl_dispatch` checks, in
this order: the sender, then the command, then the request ID, then the boot nonce.**

| Request over the radio | Status | Detail |
|---|---|---|
| `sender_id` not 16 bytes, or not the authenticated peer's device ID | `PERMISSION_DENIED` | `INVALID_IDENTIFIER` |
| No command set | `UNSUPPORTED` | `UNKNOWN_MESSAGE_TYPE` |
| `GetLogStatus`, in MVP | `UNSUPPORTED` | `NOT_IMPLEMENTED_IN_THIS_BUILD` |
| Any other command but `GetStatus` | `PERMISSION_DENIED` | `LOCAL_USB_ONLY` |
| A zero request ID | `INVALID_ARGUMENT` | `MALFORMED_PAYLOAD` |
| A `boot_nonce` not 16 bytes | `INVALID_ARGUMENT` | `INVALID_IDENTIFIER` |
| A target with no boot identity | `INTERNAL_ERROR` | `NONE` |
| A nonce neither zero nor the current one | `WRONG_STATE` | `NONE` |

- **One answer per operation.** The Console reads the preamble for every type. A refusal made
  before the payload is read has no request ID of its own to report, and the generic refusal
  already says everything. Once the payload is read, the `CommandResult` is the same answer the
  radio gives, so it carries the same codes.
- **Local-only before role.** A Gauge's radio mutation is refused `LOCAL_USB_ONLY`, not
  `GAUGE_MAY_NOT_MUTATE`. `usb_authority_v1.json` already orders the two checks this way for
  `SetCanMode` on the radio, and in MVP no radio peer may mutate whatever its role. Over USB, a
  Gauge peer is still refused `GAUGE_MAY_NOT_MUTATE`, because there the transport is the local one.
- **Permission before the request ID and the nonce.** A mutation from a radio peer is refused
  for what it is before anything it carries is weighed, so a malformed nonce cannot change why a
  mutation was refused.

One sentence of docs/17 is also made explicit rather than changed. "A refusal at any step changes
nothing" and "6. The command runs and its result is recorded" already meant that only a command
that ran is recorded. The Hub recorded a refusal on the project revision, at step 5, so a retry
with the corrected revision under the same request ID drew `REQUEST_ID_CONFLICT`. Class 9 pins
the documented behaviour and the Hub is corrected to it.

`17-mvp-usb-protocol.md` § *Live telemetry and commands* and `14-wire-format.md` § *CTL plane* are
rewritten to say so. `schema/testvectors/command_authority_v1.json`, class 9, pins both.

## D-084 — Step 5's four open points: a Gauge's address, a stale group, the revision at join, the Console's ID

Step 5 puts the Hub's RT on the Gauges, and four questions blocked it. The owner chose each on
2026-12-23, all as recommended.

**1. A Gauge's logical address is assigned by the Console, from `0x20` upward, and travels in the
bundle.** `RosterEntry` in `schema/provisioning.proto` gains `logical_address`, and a Gauge's own
bundle gains its own address, both appended fields of bundle format 1, never renumbered. The Hub
keeps `0x01`. The address is the one-byte `src` and `dst` of every project frame, and the radio
session keys its replay windows by peer address, so `RadioSession::add_peer()` needs it. It is
routing, not identity: durable data names the stable device ID (`11-addressing-and-roles.md`).
Deriving it from the 16-byte device ID was rejected: with 32 Gauge addresses, three Gauges clash
about one time in eleven and eight Gauges more often than not.

**2. A stale acquisition group blanks every member together.** A group is stale once its age
exceeds the smallest `max_age_ms` its members declare, and then every member shows no data, never
some members a value and others none. The dictionary checker warns when one group's members
declare different maximum ages. The dictionary lets each signal declare its own age while
invariant 2 judges freshness per group, and `bridge_rx` followed both: the group's badge went
STALE at the strictest member's age while members with longer ages still showed values. In the
placeholder dictionary, `polled_obd` showed coolant and intake air beside a blank MAP for half a
second after its poll stopped. A group is one acquisition event, so its members are all as old as
each other. Enforcing one age per group in the checker was the alternative. It was not chosen,
because a warning is enough to make the stricter rule visible, and the dictionary need not change.

**3. A Gauge joins a Hub of its own project whose revision is not lower than its own.** Adding a
Gauge bumps the project revision, and the Gauges already provisioned keep the older one.
`14-wire-format.md` made a higher revision mark the Gauge out of sync and ask to be reprovisioned,
so adding one Gauge stranded every other. A higher revision now joins when the dictionary hash
matches. A lower one is still stale and dropped, and a different dictionary hash still marks the
Gauge out of sync. The Hub accepts any roster member, whatever revision that member holds. The
higher revision is safe to accept: the beacon authenticates with the broadcast key, which removing
a member rotates, and the peer is bound only after pairwise proof. Class 8's case
`a_higher_revision_means_this_gauge_is_out_of_sync` and `beacon.cpp` change with it.

**4. The Console's `sender_id` is a random 16-byte Console ID, made when a project is created and
kept in the project file.** `17-mvp-usb-protocol.md` called it the "provisioned manager ID", but
nothing provisions one, and `PROJECT.md` uses "manager" for the Hub. In MVP the Hub does not check
it, because physical USB possession is the Console's authority. It names the sender in the result
cache's key, so two Consoles on one Hub never answer each other's retries. Provisioning it to the
Hub, so the Hub refuses other senders, was not chosen for MVP.

`14-wire-format.md` § `ProjectBeacon` and § *Why acquisition groups*, `11-addressing-and-roles.md`,
and `17-mvp-usb-protocol.md` § *Bundle contents* and § *Live telemetry and commands* are rewritten
to match. The schema fields, the beacon rule, `bridge_rx`'s group rule, the checker's warning and
the Console's ID are built in WP4.

## D-085 — A commit whose staged bytes fail verification drops staging

`17-mvp-usb-protocol.md` listed what ends a staged provisioning transaction: a commit,
`AbortProvision`, or a confirmed `BeginProvision` that replaces it. It did not say what a refused
commit does. The firmware dropped staging when the staged bytes failed their SHA-256 check or the
bundle was refused, and kept it otherwise. The agent that ran G2's exchange vectors read the
list as complete, and changed the firmware to keep staging on every refusal. The owner chose to
drop it on 2026-12-23.

**A commit whose staged bytes fail verification drops staging: their SHA-256 is not the
manifest's, the bundle breaks a content rule, or it cannot be stored. A commit refused before the
staged bytes are examined leaves staging as it was: the transfer is incomplete, or the request
names a size or digest the manifest does not declare. A refused chunk leaves staging as it was.**

- **Bytes that fail verification are worth nothing.** No retry of that commit can succeed, and
  resuming cannot repair bytes already written. Keeping them only holds the one staging slot
  until the Console aborts. Dropping them lets the Console begin again at once.
- **A wrong request is not a wrong transfer.** An early commit, or one naming another digest or
  size, says nothing about the staged bytes, so a transfer that is fine can still finish.
- **The previous configuration stays active either way,** so nothing about the device's running
  state depends on the choice.

`17-mvp-usb-protocol.md` § *Transaction sequence* is rewritten to say so. In
`schema/testvectors/usb_exchanges_v1.json`, `bad_sha256` refuses a commit naming the wrong digest,
which keeps staging, and then a commit naming the manifest's digest, which drops it. Reading R1
now covers refused chunks only.

## D-086 — Seven answers to the final review of the step 5 to 7 work

An extra-high-effort review of `02b8132..ec0f1db` found seven questions the documents left open or
answered in a way the code could not keep. The owner chose each as recommended on 2026-12-24.

1. **Replacing a Gauge rotates the broadcast key, as removing one does.** D-084's case for letting
   a higher revision join rests on rotation shutting out a unit that left the project. A replaced
   unit keeps the old key otherwise, and could join the new revision and forge group-authenticated
   beacons and RT. Every remaining device then needs provisioning, as after a removal.
2. **A dictionary binding is scoped to the Hub's epoch.** `14-wire-format.md` makes `dict_id`
   unique within `(src, epoch)`. When RT arrives under another epoch, the receiver forgets its
   values, shows no data, and binds again only from a ProjectBeacon of the new epoch. Before that,
   a Hub restarted with another dictionary had its first second of RT rendered under the old one.
3. **A format-1 bundle without the addresses D-084 appended is refused, at commit and at boot.**
   D-084 called them appended fields, but a Gauge or roster entry without one is invalid. A device
   whose stored configuration predates D-084 therefore boots faulted, with its radio off, until it
   is provisioned again. Every bench device needs reprovisioning after its first D-084 image.
4. **The Hub's USB `TelemetryEvent` blanks a stale group whole,** as the Bridge does under D-084:
   a member is valid only while its group is fresh. One message served by two devices follows
   one rule.
5. **A provisioned device refuses another project's bundle, `WRONG_TARGET`,** at
   `BeginProvision` and again at commit, so re-homing needs the physical recovery gesture
   `17-mvp-usb-protocol.md` requires on the device too, not only in the Console. A device whose
   active configuration fails validation at boot keeps its stored identities for this check.
6. **Recording a Gauge's factory MAC bumps the project revision,** because it changes what the
   Hub's bundle holds. A Hub reprovisioned for that change is then always at a higher revision, and
   the Console accepts "confirmed by the reconnecting Hello" only when the revision advanced. That
   closes a lost commit answer being taken for success when nothing activated.
7. **Two roster entries with one factory MAC are refused, `MAC_CONFLICT`,** at the second entry,
   by the firmware and by the Console. Otherwise the Hub's peer table silently replaces the first
   Gauge's LMK with the second's.

`14-wire-format.md` § `ProjectBeacon` and § *Why acquisition groups*, and
`17-mvp-usb-protocol.md` § *Bundle contents*, § *Transaction sequence* and § *Live telemetry and
commands*, are rewritten to match. D-085's rule that a refused chunk leaves staging as it was is
also written into § *Transaction sequence*, where it had not been carried.

## D-087 — A faulted device says so in Hello, and the live view's silence limit follows its rate

The extra-high review of D-086's fix round found two choices the fixes had made without a
decision. The owner chose both as recommended on 2026-12-24.

1. **`Hello` reports a new provisioning state, `PROVISIONING_STATE_FAULTED`,** appended to
   `ProvisioningState` in `schema/usb.proto`, for a device whose stored configuration fails
   validation at boot. D-086 had such a device keep its identities so it still refuses another
   project, and that made it report `PROVISIONED`, which `usb.proto` defines as an active
   project. Hello carries no fault field, so the Console showed a faulted unit as healthy.
   `FAULTED` keeps the identities and the re-homing protection, and lets discovery and the wizard
   ask for provisioning again. Reporting `FACTORY` again was rejected because it would drop that
   protection. While faulted, a Hub refuses every state-changing command `WRONG_STATE`;
   GetStatus still answers.
2. **The Console live view's silence limit scales with the granted rate:** no value is shown
   once `max(500, 2.5 × 1000 / granted_hz)` ms pass without an event. Each group still ages
   from its last event against its own maximum age (D-084, D-086). A flat 500 ms blanked
   everything between events below 2 Hz, a rate the window offers. The firmware's 500 ms rule
   is about RT silence at the Hub's fixed rate, not an event rate the operator picks. Raising the
   lowest rate to 5 Hz was the alternative.

`17-mvp-usb-protocol.md` § *Version behavior* and § *Bundle contents* are rewritten to match.
MVP firmware has no factory-reset gesture: a unit held by another project or record is
recovered by erasing its provisioning partitions, never all of flash, because NVS holds the
radio epoch (D-045). The handover says how.

## D-088 — One Console at a time

A fleet is managed by one Console at a time. In MVP that rests on physical possession, not on
cryptography. Provisioning is direct USB, and a device's product port talks to one host process
at a time. D-086 already has a provisioned device refuse another project's bundle. What is left is
a second Console process on the same machine, and that is closed by the Console itself. The owner
chose this on 2026-12-24.

**The Console runs as a single instance and holds an exclusive lock on the project it has open,
and `provision_cli` takes the same lock. A pending provisioning transaction the Console does not
know is its own, left by a crash or a lost record: it is aborted and replaced without asking
the operator.**

- **What it removes.** The operator-confirmed replace of "another Console's" pending transaction,
  its `PENDING_TRANSACTION` error and `replace_pending` request, and the case of two writers
  pruning each other's keys.
- **What it does not guarantee.** A second laptop holding a copy of the project files is outside
  anything MVP can detect. Physical USB possession is the only MVP authority. V1's administrator
  key and PAKE are what make a Console's authority cryptographic.
- **The Console ID (D-084) stays.** It names the sender in the Hub's result cache, which stays
  correct whatever the number of Consoles.

## D-089 — Installing a layout is step 7b, over USB

MVP acceptance needs a Gauge to show a layout made in the Console, and no step scheduled it. The
owner chose on 2026-12-24 to make it **step 7b, after step 7: a layout bundle is installed on a
directly attached Gauge over its product USB port, from Display Studio, with staging,
verification, atomic activation and rollback.** Radio delivery stays V1 (V1-B5, D-032). The
bundle's wire format is frozen by its own decision before it is implemented (D-067).

## D-095 — In MVP the Console records the log; the Hub's own log waits for its storage

The MVP Hub has no SD card or other log storage, and the owner chose on 2026-12-24 not to add
one for MVP. Step 8 assumed the Hub logged to microSD and served the log over USB.

**In MVP the Console records the log.** The operator starts and stops a recording in the
Console, and may add markers. The Console's main process writes every `TelemetryEvent` it
receives from the Hub, or from a Bridge, to a file on the laptop, as it arrives and before the
window's coalescing. **The Hub's own log, on storage it holds, is deferred until the Hub has
that storage,** as V1's production Hub plans (`rollout/V1.md`). It is not rejected.

- **Invariant 11 holds:** the recording begins with a header naming the project, its revision,
  the Hub's stable ID, the Console ID, the Console's wall clock at the start, the granted rate,
  and the full canonical dictionary text with its SHA-256. A record carries the Hub's acquisition
  times, every signal's value and validity, every group's age, and the device's and the
  Console's counts of events they dropped. Markers and the stop reason are records too.
- **What it is.** A record of what the Console received, at the rate it subscribed. A dropped
  event is counted, never invented. It is not a lossless capture, and raw CAN stays the separate
  development path.
- **Durability.** The file is appended and flushed to disk at least once a second, so a power
  cut on the laptop loses at most the last second. A reader ignores a torn last record.
- **Nothing starts a recording but the operator.** A Gauge cannot start, stop or mark one.
- **The Hub's log commands.** `StartLog`, `StopLog`, `AddLogMarker` and `GetLogStatus` stay
  unsupported on the Hub until it has storage (D-093). P2's proposal for the Hub's log format
  and its USB retrieval is kept as analysis for that step.

`rollout/MVP.md` § *Logging* and `rollout/MVP-PLAN.md` step 8 are rewritten to match.

## D-094 — The display bundle is a bounded protobuf object, installed over USB by a typed object transfer

D-067 bounded the Gauge's layout model and left its encoding open. D-089 made installing a
layout over USB step 7b, and its exit needs a frozen format with vectors in both endpoints.
Nothing defined the bytes, the USB messages that carry them, where a Gauge keeps them, or what it
does with them at boot. The owner approved proposal P1 in full on 2026-12-24, all twelve answers
as recommended.

**A display bundle is one protobuf message, `obduck.display.DisplayBundle` in
`schema/display.proto`, bounded by `display.options` and generated for both endpoints like the
rest of the schema. Format 1 carries exactly D-067's model: the target's stable device ID and
hardware string, its exact display profile, the SHA-256 of the dictionary it was compiled
against, and up to 8 views, 16 styles and 8 widgets per view of 4 kinds. Signals are named, never
numbered. It carries no images or fonts. Its largest encoding is 9,414 bytes.**

**It is installed by a typed object transfer on the USB product protocol, types `0x0060` to
`0x0065`, whose manifest is `obduck.ctl.ObjectManifest`. The transaction is provisioning's:
contiguous resumable chunks into staging of its own, D-085's staging rules, and a commit that
persists the bundle to the display slot not in use, switches atomically, and restarts.
`IdentifyGauge` (`0x0023`) gains its payload.**

- **Protobuf, not a fixed layout or canonical text.** The toolchain, the bound checker and the
  `protoc --encode` vector discipline exist, V1's radio transfer opens with a protobuf manifest
  anyway, and binary32 floats travel as exact bits. The SHA-256 covers the bytes transferred,
  never a canonical form, so the Gauge needs no canonical encoder; the Console's encoding is
  deterministic anyway.
- **The bundle binds to its target, not to a project.** A Gauge installs a bundle only for its
  own stable ID, hardware string and the display profile its panel identified as. No project is
  carried or checked: the stable ID is per project and the dictionary hash covers meaning, so a
  project check adds nothing under physical possession.
- **The dictionary hash binds the install, not the life of the layout.** At commit a Gauge
  refuses a bundle compiled against a dictionary other than its provisioned one, and a known
  signal of the wrong type or unit, checked against the parsed dictionary because the beacon
  may not have bound it yet. After a later dictionary change it keeps the layout, degrades each
  widget that does not resolve, and reports `dictionary_current = false`. Refusing it then would
  make every new signal cost a layout reinstall on every Gauge.
- **The display profile must match exactly at install** (D-067, D-071). The Console retargets a
  document between profiles of identical width, height and clip shape, so one document serves
  both 1.43 controllers. At boot the profile is not checked again.
- **An unknown enum value is refused and an unknown field is ignored,** so a new widget kind or
  profile may join format 1, and any field that changes what is drawn starts a new format. Raising
  a bound is a new format.
- **The validator reports the first rule broken, in a stated order,** which the vectors pin, and
  the decoder reads every value as unsigned into a zero-initialised model, range-checking before
  narrowing. Labels and view names are printable ASCII in format 1 (Q7): it has no fonts.
- **A new generic family, not reused provisioning types.** Reusing them would reinterpret frozen
  types, and the two transactions would evict each other from one staging slot. V1 needs the same
  transfer for dictionaries, logs and firmware. The protocol minor stays 0; the Console discovers
  the family with `GetObjectStatus`, which an older image answers `UNSUPPORTED`.
- **Activation is a restart,** as for provisioning. A live swap is deferred, not rejected.
- **Two slots and a fallback.** A Gauge keeps the previous bundle, falls back to it at boot when
  the newest is refused, and commits next into the slot not in use, never the one on screen.
  With no acceptable bundle it shows its built-in layout with a notice (Q8), which step 5's board
  runs rely on; revisit at MVP acceptance. An operator rolls back by reinstalling the previous
  bundle, which the Console keeps by its hash. There is no on-device revert message.
- **Only a provisioned Gauge takes a layout,** and the wizard order becomes: provision the Gauge,
  install its layout, provision the Hub last. A Hub or Bridge answers the family
  `NOT_IMPLEMENTED_IN_THIS_BUILD` in MVP.
- **MVP's supported geometry is the 466 × 466 round panel** (Q12), run on the CO5300 unit. The
  portrait 1.64 profiles are valid data that no MVP firmware reports; a 1.64 board needs its own
  board profile first.
- **Deferred, not rejected:** images and fonts (a later format, with an asset table and larger
  partitions), activation without a restart, an on-device revert, a read-back of the installed
  bundle, radio delivery (V1-B5, which reuses the manifest, the format, the activator and the
  stores).

Detail codes 25 `OBJECT_TYPE_UNSUPPORTED`, 26 `NOT_PROVISIONED` and 27 `DISPLAY_UNAVAILABLE` are
appended. A chunk is refused with provisioning's codes, which `17-mvp-usb-protocol.md` now
states for this family. Vector class 14, `display_bundle_v1.json`, and
`usb_object_exchanges_v1.json` are written by generators under `tools/vectors/`, with Python
self-checks, and are run by the Gauge firmware and the Console. `14-wire-format.md`,
`17-mvp-usb-protocol.md`, `10-display-ui.md` and `12-system-overview.md` are rewritten to match.

## D-096 — V1 provisioning uses ESP-IDF's SRP6a inside an OBDuck bootstrap frame; protocomm's session is not adopted

D-034 required a spike of ESP-IDF `protocomm_security2` before the V1 PAKE was chosen, and
`14-wire-format.md` kept the bootstrap envelope's bytes open until then. The spike ran on the
host on 2026-12-24, against the pinned ESP-IDF v5.5.5, and the owner approved this on the same
day.

- Protocomm, security 2, `esp_srp.c`, protobuf-c and mbedTLS 3.6.6 built unmodified for the
  host, with six stub headers, and protocomm separates from its transports at
  `protocomm_req_handle()`. A handshake ran between two processes over a byte pipe with a
  TypeScript client.
- **Its session layer does not fit the link.** It keeps one implicit AES-GCM counter for both
  directions and authenticates no header. One lost response ended the session on both kinds of
  retry: the implicit-counter failure D-029 rejected.
- **`esp_srp_gen_salt_verifier()` returns a 15-byte salt about one time in 256** while 16 are
  announced. That over-reads the heap and makes a correct code fail as a wrong one. At debug
  log level `esp_srp.c` also prints the setup code and key material.
- None of three npm SRP libraries interoperates with ESP-IDF's SRP6a variant. A TypeScript
  client transcribed from IDF's own reference client, `esp_prov/security/srp6a.py`, passed 800
  handshakes out of 800.

**The V1 PAKE is SRP6a from ESP-IDF's `esp_srp.c`, unmodified, vendored byte for byte and
compiled on the host and the device: RFC 5054's 3072-bit group, SHA-512. It runs inside the
class-12 bootstrap frame of `14-wire-format.md`. A transcript-bound HKDF-SHA-256 key schedule
derives two directional keys. Configuration travels in ChaCha20-Poly1305 records with an
explicit nonce from direction and sequence, one outstanding request, and cached answers.**

- **Protocomm, security2.c's AES-GCM session and protobuf-c are not used.** The SRP6a math is
  the reviewed, maintained part and is kept. The record layer is the construction
  `14-wire-format.md` already freezes, and docs/07's ChaCha20 choice holds.
- **C computes its own salt and verifier** and never calls `esp_srp_gen_salt_verifier()` or
  `esp_srp_srv_pubkey()`. The defect is reported upstream.
- **`esp_srp.c` is compiled with its debug logging removed,** on the device by forcing
  `LOG_LOCAL_LEVEL` to INFO and on the host by a logging stand-in. `check_secret_logging.py`
  fails a build whose compiled `esp_srp.c` still carries the format strings.
- **`esp_srp.c`'s encodings are normative.** M1 hashes B without leading zero bytes, and K
  hashes S without them. Vector class 12 pins both, including the 1-in-256 cases, and anchors x
  and v on the salt and verifier ESP-IDF's own `test_srp.c` publishes.
- **The Console's SRP6a client** is a TypeScript transcription of `srp6a.py`, with the salt
  used as bytes, pinned by the same vectors: the host test runs them through the vendored
  `esp_srp.c`.
- **The configuration transaction** is `17-mvp-usb-protocol.md`'s provisioning records inside
  sealed class-12 records, so the radio and USB share one staging and activation path.
  `READY_TO_COMMIT` is a complete `GetProvisionStatus`, and `COMMIT` is `CommitProvision`.
- **Vendoring.** `lib_firmware/third_party/esp_srp` holds `esp_srp.c`, `esp_srp_mpi.c`, their
  two headers and ESP-IDF's Apache-2.0 LICENSE, with a manifest, and `tools/vendor_esp_srp.py`
  checks it against `$IDF_PATH` where present. The host mbedTLS copy grows by eight upstream
  files for bignum and SHA-512. The `srp6a` component compiles the copy on both builds,
  without the protocomm component and the Bluetooth, HTTP and console dependencies it declares.

A balanced PAKE (CPace, SPAKE2 or SPAKE2+) would fit a code both ends know better, and would
send smaller messages. It was not chosen because no maintained implementation exists for both
ESP-IDF and TypeScript. It stays the candidate if SRP's cost on the S3 proves unacceptable:
the S3's time and heap for the verifier and for B and S are measured at the bench before V1-B6.
The radio half of the two-board spike, unencrypted ESP-NOW on the commissioning channel and B's
channel switching, moves to V1-B6.

`14-wire-format.md` § *Pre-project provisioning boundary* points to the new frozen § *V1
provisioning bootstrap — frozen*; its vector class 12 is
`schema/testvectors/provisioning_bootstrap_v1.json`, generated by
`tools/vectors/gen_bootstrap_v1.py`. `16-v1-wireless-provisioning.md` § *Ephemeral material*,
§ *Radio discovery*, § *Cryptographic session*, § *4. Stage and commit C*, § *Wire-format
boundary* and § *Implementation references* are rewritten. The protocomm sentences in
`12-system-overview.md`, `05-security.md`, `07-libraries.md`, `rollout/README.md` and
`rollout/V1.md` are rewritten to the same substance.

## D-097 — The V1 end-to-end envelopes and the join proof: one envelope, purpose-separated keys, challenges, and deadlines on the target's clock

`14-wire-format.md` and `16-v1-wireless-provisioning.md` named what the Console's end-to-end
envelopes bind, and what C's join proof binds, and left their bytes, keys and replay rules to a
gate before implementation. Neither had a vector class for the join proof, `JoinAccepted` or
B's confirmation. The owner approved this on 2026-12-24.

**Every end-to-end message B relays is one envelope: a 52-byte cleartext header that is the
AAD, then a ChaCha20-Poly1305 protobuf body with a random 12-byte nonce.** Its keys come from
D-044-style HKDF: roster and runtime keys in each direction from `project_admin_key` (vector
class 10), and management keys from a Gauge's `device_management_root` (class 11). Roster and
management requests bind a one-use challenge the target issued and the target's
`boot_nonce`. Runtime commands carry the existing `CommandRequest`, a deadline on the Hub's
uptime clock and an expected state revision. **Deadlines and expiries run on the target's
monotonic clock, within the boot its `boot_nonce` names**: no clock is shared, and C has none.

- **The state revision is a precondition, checked after the result cache.** A deadline alone
  lets B replay an older command whose cache entry was evicted, and undo a newer one within the
  window.
- **Class 11 is challenge-bound, and a Gauge gains a `boot_nonce` as a management target.**
  docs/16 bound an expiry that C had no clock to enforce.
- **A pending roster record holds only within the boot that staged it,** and A deletes it at
  boot. The Console re-stages it under the same transaction. A persisted expiry could not be
  judged after a reboot without a trusted clock.
- **A new roster transaction replaces an unknown pending one,** as D-088 does on USB.
- **The key is the authority.** `sender_id` names the Console in the result cache and is not
  compared with the relaying peer, as D-077 rule 12 anticipated. A accepts an envelope from any
  roster peer, rate-limited.
- **A refusal before the envelope opens is a plain `CommandResult`;** every later answer is
  sealed. "Configuration hash" means the SHA-256 the provisioning manifest declares for the exact
  bundle bytes.
- **`StageMember` carries `RosterEntry`'s fields under the same numbers,** plus the
  configuration hash. Permissions follow the role, as in the bundle (D-068), so it carries no
  permissions field. `RemoveMember` and `RotateBroadcastKey` keep oneof numbers 12 and 13 and
  are specified with vectors before they are built.

**The join proof is a fixed 120-byte body, `JOIN_PROOF`, from C to A and to B over their
pairwise `ctl` session, tagged with HMAC-SHA256 under the frozen `join_proof(C, verifier)` key
and bound to the project, both IDs, the transaction, the revision and the verifier's boot
nonce. A answers with a 188-byte `JOIN_ACCEPTED` carrying the broadcast key, its dictionary hash
and its active revision under `join_proof(A, C)`; B answers `PEER_CONFIRMED`.** No field is
random, so a repeated proof gets the same answer byte for byte, and a lost answer is recovered by
proving again. Vector class 16 pins it, numbered after the display bundle's class 14 and the
reserved 15.

- Envelopes travel as `CtlMessageType 9 E2E_ENVELOPE`, critical, and JOIN bodies as
  `CtlMessageType 10 JOIN`, critical. `control.proto` and § *Message registry* gain both, and
  `CommandRequest.sender_id`'s comment says Console ID.
- Twelve detail names are appended to `17-mvp-usb-protocol.md`'s registry, which numbers them:
  `ENVELOPE_AUTH_FAILED`, `CHALLENGE_UNKNOWN`, `CHALLENGE_EXPIRED`, `DEADLINE_EXPIRED`,
  `DEADLINE_TOO_FAR`, `STATE_REVISION_MISMATCH`, `REVISION_CONFLICT`, `TRANSACTION_CONFLICT`,
  `MEMBER_CONFLICT`, `BASE_CONFIGURATION_MISMATCH`, `ALREADY_APPLIED` and `JOIN_PROOF_INVALID`.
  The vectors name them, and none of their byte-exact bodies carries a nonzero detail code, so
  the numbers can follow whatever else that registry gains first.

`14-wire-format.md` § *V1 administrator and per-device management envelopes* becomes § *V1
end-to-end envelopes — frozen*, with the layout, keys, field tables, check orders and vector
classes 10 and 11, and gains § *V1 join proof — frozen* and vector class 16. The vectors are
`admin_envelope_v1.json`, `management_envelope_v1.json` and `join_proof_v1.json`, generated by
`tools/vectors/gen_envelopes_v1.py` and `gen_join_v1.py`. § *epoch and boot_nonce are
independent* names a Gauge as a management-command target. `16-v1-wireless-provisioning.md`
§ *3. Stage A and B*, § *5. Prove join and promote*, § *Initial project and "A connected last"*
step 5, § *Failure and recovery rules* and § *Remove, replace, and repair* are rewritten.

## D-090 — What every USB protocol outcome is

`17-mvp-usb-protocol.md` named the status and detail registries and mapped almost none of the
protocol's outcomes to them. `dispatcher.cpp` and `usb_activator.cpp` already answered with one
consistent vocabulary, the Console simulated a different one, and the exchange corpus left more
than thirty answers as placeholders. Proposal P3 wrote the firmware's rule down, changed it in
the few places where it disagreed with itself, and settled the per-connection cache, the Hello
gate and the other open points the corpus listed. The owner approved it on 2026-12-24.

**1. Refusal codes.** A device answers every refusal with the status and detail in
`17-mvp-usb-protocol.md` § *Refusal codes*. Where several rules fail, it answers with the first
in the order that table lists. The detail registry is the one in `usb_authority_v1.json`. It is
append-only, and docs/17 now carries it too. Logic branches on a detail only together with its
status. A detail a receiver does not know leaves that status's general handling in place.

**2. After a refused commit, the Console reads `GetProvisionStatus`.** It does not work out from
the code whether staging survived. It resumes if its transaction is still staged, and otherwise
begins again (D-085).

**3. Every OK answer carries detail `NONE`.** What kind of success it was (duplicate, resumed,
already active, nothing to clear, not subscribed) is said by a field of the response, never by
the detail code.

**4. A refusal carries the preamble alone,** except for two kinds of answer: an `ExecuteCommand`
refused from step 2 on, which follows D-083, and a `Hello` answered `UNSUPPORTED_MAJOR`. That
answer carries the supported range, `device_kind`, `hardware_revision` and `firmware_version`,
and nothing else: no identity, project, limits or pending transaction, because it processed no
payload. A receiver ignores any other field in a refusal. `human_detail` is free text of at most
96 characters, and nothing compares it.

**5. The per-connection cache** holds the answers to state-changing requests other than
`ExecuteCommand`. An entry is found by request ID and holds the message type and a fingerprint
of at least 64 bits over the type and payload. A request whose type and fingerprint match an
entry gets that entry's answer, byte for byte; one whose type or fingerprint differs is
`REQUEST_ID_CONFLICT` (`NONE`) and leaves the entry in place. It records every answer a
request's handler gave, refusals included, and no dispatcher refusal and no conflict. It holds
at least the last such answer, and MVP firmware keeps four. It is cleared when the connection
ends. A device MAY answer a retry from it; nothing relies on it (D-064).

**6. Hello opens a connection's gate.** Until a `Hello` on this connection succeeds, a device
refuses every state-changing type `WRONG_STATE` (`HELLO_REQUIRED`), and answers queries,
including `GetStatus` and `GetProvisionStatus`. A refusal for authority, an unserved type or an
unimplemented type comes first. A second `Hello` is a query: it is answered from current state
and changes nothing, so the gate, the subscription and the cache stay as they were. The header's
version fields decide negotiation, and the payload's are informational.

**7. `AbortProvision` naming a transaction that is not staged answers `OK` with
`staging_cleared` false,** and leaves any other staged transaction alone. `GetProvisionStatus`
reports the staged transaction, whatever transaction the request names: `transaction_active`
true and its identity, or `transaction_active` false and empty fields when nothing is staged.
The Console compares the identity with its own.

**8.** The sizes, the chunk limit, the subscription, the equal revision, already active, the
Console's pre-check and re-homing are as `17-mvp-usb-protocol.md` now states them: one encoded
size under three names; `max_chunk_bytes` equal to `max_provision_chunk`, and no chunk larger
than either; a subscription replaced by a second one and ended with its connection; a revision
equal to the active one accepted; already active known by the active bytes' SHA-256 and size,
whatever transaction ID a commit names; the Console beginning nothing Hello already shows the
device would refuse; and, in MVP, re-homing by erasing the provisioning partitions (D-087).

The firmware's answers are adopted, except for these:

- an identifier of the wrong length is `INVALID_IDENTIFIER` wherever it appears: the target and
  project IDs at `BeginProvision` on any device, a factory one included, and the transaction ID
  of a chunk, a commit or an abort;
- the target hardware is checked at `BeginProvision`, against the hardware string `Hello`
  reports;
- a manifest declaring zero bytes is `MALFORMED_PAYLOAD`, not `BUNDLE_TOO_LARGE`;
- a chunk with nothing staged is `NOT_FOUND`, as a commit answers it;
- a commit naming another size than the manifest's is `DECLARED_SIZE_MISMATCH`, checked before
  the transfer's completeness, because `INCOMPLETE_BUNDLE` would send the Console to resume a
  transfer that may be complete;
- a device with no valid configuration, factory or `FAULTED`, refuses a subscription
  `WRONG_STATE` (`NONE`): there is nothing to decode values against (invariant 1). It is checked
  before the dictionary, because such a device holds no dictionary to mismatch, and
  `DICTIONARY_MISMATCH` tells the Console the two dictionaries differ.

- **Why one table.** A Console that branches on an outcome needs one answer per outcome, and a
  corpus that pins the firmware needs the documents to say it. The firmware's rule was already
  consistent: `INVALID_ARGUMENT` for a request wrong whatever the device holds, `WRONG_STATE`
  for one the device's state forbids now, `NOT_FOUND` for a transaction it does not stage.
- **Why the status read after a refused commit.** Several commit refusals share a detail code
  (`MALFORMED_PAYLOAD` for the request and for the staged bundle, `DIGEST_MISMATCH` for the
  request's digest and the staged bytes'), and a retried commit may be answered from the cache.
  Reading the device's state is the one answer that does not depend on either.
- **Why the cache records refusals.** A commit refusal that drops staging changes state. If its
  retry ran again it would answer `NO_TRANSACTION` and lose the reason. A dispatcher refusal
  changes nothing, and recording it would let a pre-Hello refusal answer a post-Hello retry.
  docs/17 had said the cache was keyed by the payload too, which would make a conflict
  undetectable; D-082 already described the firmware correctly.

`17-mvp-usb-protocol.md` § *Version behavior*, § *Request, response, and event rules*,
§ *Message registry*, § *Bundle contents*, § *Transaction sequence* and § *Live telemetry and
commands* are rewritten to match, with a new § *Refusal codes*. `usb_authority_v1.json` gains
`served_by`, which pins the Bridge's telemetry exception that was firmware-only.
`usb_exchanges_v1.json` fixes every refusal it had left a placeholder, and adds the steps this
pins.

## D-091 — An enum field is read as an unsigned 32-bit number, and an unknown one is never taken for a known one

P3 found that the documents said nothing about an enum value outside 32 bits or without a name,
and expected the endpoints to disagree on a ten-byte enum varint. They do not: nanopb generates
an enum with no negative value as `UENUM`, and decodes that through its unsigned path, which
refuses a varint wider than the field. Every enum in `schema/` is such an enum. An enum with a
negative value would be generated as `ENUM`, whose decoder casts to `int32_t` first and keeps the
low bits of the ten-byte form, so the property needs keeping. The owner approved the rule on
2026-12-24.

**On both planes, every protobuf enum field is the unsigned value of its varint. A value above
2^32 − 1 is malformed and refuses its message (`MALFORMED_PAYLOAD` for a request), as on a
`uint32` field, including the ten-byte form protobuf uses for a negative number. A value with no
name in the receiver's schema is unknown. It is never mapped to a known value, never to the zero
value, and never treated as success. Each field then follows its own row in
`17-mvp-usb-protocol.md` § *Enum fields*.**

- **Unknown is a state, not a refusal of the frame.** A newer minor may add enum values (D-053),
  so a receiver handles an unknown one by its field's rule rather than refusing the message.
- **`detail_code` is a `uint32`, not an enum** (D-090 part 1).
- **How the firmware keeps it.** No enum in `schema/` declares a negative value, and no field is
  a signed integer, so nanopb's own range check applies to every enum field.
  `tools/tests/test_proto.py` fails if either changes. The Console's wire guard already refuses
  an enum value above `0xffffffff`, and `wire_uint32()` reads the rest as unsigned.
- **The Console begins nothing on a provisioning state it has no name for.** It used to begin
  unless the state was `PENDING_TRANSACTION`, so an unknown state was treated as healthy.

`14-wire-format.md` § *Bytes 0–2 are a permanently stable bootstrap prefix* gains the rule, and
`17-mvp-usb-protocol.md` gains § *Enum fields*. `usb_messages_v1.json` pins both forms: a
ten-byte and a 2^32 + 1 enum varint are rejected, and a status of 2^31 decodes as 2147483648, a
refusal.

## D-092 — "No allocation in our code in steady state, and no fall in free heap"

Step 4's gate read "Zero dynamic allocation after startup", which the boards cannot meet as
written and the bench showed is not what matters: every traced allocation was ESP-IDF's
`wifi_malloc`, eight bytes per send and one frame buffer per receive, each freed at once, and
free heap was identical at the start and end of 38 minutes. The handover proposed the wording
below. The owner approved it, measurable, on 2026-12-24.

**Steady state starts 10 s after the first RT frame is sent (A) or received (C). The gate holds
when both of these are true:**

- **(a) A heap trace of at least 60 s in steady state finds no allocation made by OBDuck code,
  nanopb, mbedTLS or the display stack on our behalf. Every traced allocation is made inside
  ESP-IDF's Wi-Fi or ESP-NOW driver.**
- **(b) Over the one-hour run, free heap at the end is not below free heap at the start of
  steady state, and the minimum-free-heap mark taken one minute into steady state does not
  fall.**

- **The host rule is unchanged:** the parser, the codecs and the fuzz paths allocate nothing at
  all.
- **The driver's per-frame allocations are outside our control.** They are freed at once, and
  (b) is what would catch them growing.
- **Scope:** a durable invariant for our code; the step 4 gate's measurement for the boards.

`rollout/MVP.md`, `rollout/PROTOCOL-BENCH.md` and `rollout/MVP-PLAN.md` step 4 state the gate this
way.

## D-093 — The step 4b to 7 choices made without a decision

The handover listed the choices steps 4b to 7 built without a D-nnn. P3 recommended recording
each, and changing two. The owner approved it on 2026-12-24.

1. **The Hub's log commands answer `UNSUPPORTED` (`NOT_IMPLEMENTED_IN_THIS_BUILD`) until the Hub
   has log storage (D-095).** `StartLog`, `StopLog`, `AddLogMarker` and `GetLogStatus` answer it
   on USB, as `GetLogStatus` already does on the radio (D-083). The Hub answered `WRONG_STATE`
   with that detail, which misused the status: D-064 makes `StopLog` "ensure none exists", so no
   state can make it wrong. Once the Hub has storage, `StopLog` with no log answers `OK` (D-064).
   Each command still runs at step 6 of docs/17's order and is recorded, except the query
   `GetLogStatus`.
2. **`SetStreaming` sets the desired state and answers `OK` when it is set.**
   `StatusReport.streaming` reports whether RT is actually flowing. A difference between the two,
   such as a Hub whose radio never started, is a fault that `GetStatus` shows, not a refusal.
3. **A stale nonce and a revision mismatch share detail `NONE`,** as D-083 fixes. The Console's
   one response, re-reading `GetStatus`, suits both and the `FAULTED` refusal.
4. **D-064's marker identity and session identity are defined with the Hub's log storage,** as
   fields appended to `control.proto`. Until then the log commands are unsupported (item 1), so
   nothing relies on their idempotency.
5. **A receive-only Bridge never joins, so it binds `dict_id` from an authenticated
   `ProjectBeacon` of the Hub's current epoch** (D-086 part 2).
6. **A receiver that hears no RT frame from its Hub for 500 ms marks every group stale,** whatever
   its declared maximum age. This is RT silence at the Hub's fixed rate, distinct from the
   Console's rate-scaled silence limit (D-087).
7. **A Gauge renders RT once the beacon binds the dictionary, before the pairwise proof.** RT is
   group-authenticated by design (D-046), and the pairwise proof does not authenticate it. The
   proof gates ctl only.
8. **A Gauge keeps the Hub it verified for the rest of its boot.** A beacon is
   group-authenticated and anyone enrolled can forge it, so a later candidate cannot displace a
   verified Hub. A replaced Hub is found at the Gauge's next power-up.
9. **`HelloResponse.hardware_revision` is the device's hardware string, the bundle's
   `hardware`.** Its budget rises from 24 to 32 characters (`max_size` 25 to 33), matching
   `BundleManifest.target_hardware` and `ProvisioningBundle.hardware`: `usb.options` says one
   value has one size, and `BeginProvision` now compares them (D-090). Nothing is deployed, so
   the change costs nothing.
10. **A device that activated a configuration restarts once the commit reply is queued or the
    link drops, whichever comes first.** The next `Hello` reports what runs (docs/17 step 6).
11. **`provision_cli`'s headless bench project keeps its secrets in a file with mode 0600,**
    because plain Node has no OS store. Only bench and development projects do this. The Console
    application uses the OS store (docs/17 § *Scope*).
12. **In MVP builds, which function a USB interface carries is chosen at build time.** A product
    image puts the Console product protocol on the interface docs/17 names. SLCAN takes the
    Hub's second interface when it is built.

`17-mvp-usb-protocol.md` § *Scope*, § *Transaction sequence* and § *Live telemetry and commands*,
`14-wire-format.md` § `ProjectBeacon` and § *Why acquisition groups*, and `schema/usb.options`
are rewritten to match. `hub_runtime/src/commands.cpp` answers item 1, and
`command_authority_v1.json` pins it at the current nonce.

## D-098 — An already-applied V1 answer is `OK` with a field, and an unsealed refusal is not an outcome

A review of D-097's envelopes found two rules that disagreed with the rest of the protocol. The
owner chose both recommendations on 2026-12-24.

**1. An already-applied answer is `OK` with detail `NONE` and `already_applied` true.** D-090
part 3 says every `OK` carries detail `NONE` and a field of the response says what kind of
success it was. Class 11 answered a repeated `InstallManagerPeer` `OK / ALREADY_APPLIED`, and
its vector named a detail its body did not carry. `ManagementResult` gains `already_applied`,
field 6, and `RosterResult` gains it as field 7: a re-stage of the same transaction and content,
and an `AbortTransaction` that finds no pending record of its transaction, answer `OK / NONE`
with it set. Detail code 38 `ALREADY_APPLIED` stays registered, since the registry is
append-only, and is never sent.

**2. The Console treats a plain refusal made before an envelope opens as an unknown outcome
until a sealed answer settles it.** D-097 made those refusals a plain `CommandResult`, because
the target has not authenticated the request when it refuses. B relays every answer, so B can
drop a sealed `OK` and forge a plain refusal in its place. The Console therefore treats a plain
refusal like a missing answer:

- a runtime command is settled by a sealed `GetStatus`, read once the command's deadline has
  passed, or earlier by a resend, which the result cache or the state-revision check answers
  sealed;
- a roster or management request is settled by resending it under a fresh challenge, which a
  target that applied it answers `OK` with `already_applied` (part 1);
- until then it reports neither success nor failure, shows the plain refusal as an unverified
  report from the path, and an outcome that no sealed answer settles stays unknown.

The target's rules do not change: a plain refusal is still what it sends before the envelope
opens, and it still consumes nothing.

- **Why not seal the early refusals.** A refusal of a request whose tag does not verify cannot
  be bound to that request, and a sealed answer to an unauthenticated request would give anyone
  on the path a way to make the target seal answers. The Console's rule closes the forgery
  without one.
- **The numbers.** D-097's twelve detail names are codes 28 to 39 in docs/17's registry, in the
  order D-097 lists them. The V1 vectors carry the numbers in their bodies and list them.

**Corrections to D-096.** Two statements in D-096 were not true when it was written, and remain
untrue now. The short-salt defect in `esp_srp_gen_salt_verifier()` has **not** been reported
upstream; reporting it is an open action. **No TypeScript SRP6a client is in the repository:**
the spike's client was not committed, and the Console's client is still to be written,
transcribed from `srp6a.py` and pinned by vector class 12. The rest of D-096 stands.

`14-wire-format.md` § *V1 end-to-end envelopes — frozen* (§ *Envelope*, the roster and
management field tables and check orders, and § *Carriage and sizes*' detail codes) and
`16-v1-wireless-provisioning.md` § *3. Stage A and B*, § *Initial project and "A connected
last"* step 5, § *Failure and recovery rules* and § *Implementation references* are rewritten
to match. `17-mvp-usb-protocol.md` § *Refusal codes* numbers codes 25 to 39. The generators
`tools/vectors/gen_envelopes_v1.py` and `gen_join_v1.py` and their vectors change with them.
The D-097 and D-096 current-state rewrites that had not landed are made with this entry:
`CtlMessageType` 9 and 10 in `control.proto` and § *Message registry*, the `sender_id`
comment, § *`epoch` and `boot_nonce` are independent*, and the protocomm sentences in
`12-system-overview.md`, `05-security.md` and `07-libraries.md`.

## D-099 — Staging is dropped only when its bytes were judged

D-085 drops staging when the staged bytes fail verification and keeps it when a commit is
refused before they are examined. The code broke that rule in two cases. A staging read that
failed after the staged SHA-256 matched dropped staging, in provisioning's activator and in the
display-bundle activator, although a read that failed during the hash kept it. A provisioning
commit on a build with no digest object or no staging store was taken for a digest mismatch and
dropped staging, although the object commit refuses the same case `DIGEST_UNAVAILABLE` and keeps
it. The owner chose on 2026-12-26 to apply D-085 to both.

**A commit drops staging only when something examined the staged bytes and found them wanting,
or examined them and could not keep them. A staging read that fails, before or after the SHA-256
matched, examined nothing. A build that cannot hash the bytes examined nothing.**

- **A staging read that fails after the SHA-256 matched keeps staging,** as one during the hash
  already did. The answer is unchanged: `INTERNAL_ERROR` / `NONE`, `STAGING_READ_FAILED` in
  `human_detail`. The activator says it did not examine the bytes. For provisioning,
  `ActivationResult` gains `bytes_examined`, as `ObjectActivationResult` already has, and the
  dispatcher drops staging only when the activator activated or examined the bytes.
- **A provisioning commit with no digest object or no staging store keeps staging,** and answers
  as the object commit does: `INTERNAL_ERROR` / `NONE`, `DIGEST_UNAVAILABLE` in `human_detail`.
  It is checked after the request's SHA-256 and before the hash. Production builds always have
  both, so this changes no board's behaviour.
- **Why.** A read fault says nothing about the bytes. The same commit can succeed once the read
  works, and dropping the transfer makes the Console send every chunk again for no reason. The
  Console needs no change: after a refused commit it reads the status and resumes a transaction
  that is still staged (D-090).

`17-mvp-usb-protocol.md` § *Refusal codes* lists the commit rows in the order the code checks
them, so they are renumbered K1 to K18: the new row is K7, and the read after the SHA-256 matched
is K12, kept. § *Transaction sequence* step 5 and § *`CommitObjectTransfer` outcomes*, which
gains the read-after-match row, are rewritten to match.

## D-100 — Display bundle format 2: compiled Gauge styles, nine widget kinds, and channels with a unit conversion

Format 1 (D-067, D-094) gives a style one widget kind and five colours, offers four kinds, and
binds one signal to a widget. The owner approved a Gauge visual design that format 1 cannot
carry. It was worked out with a design agent on 2026-12-27. It has seven drawing styles, each
with several palettes, and fourteen gauge types. Five of those types read two or more signals,
or keep a history. The owner settled four points: format 2 replaces format 1; a style's source
is a `style.json` that a generator turns into the firmware's tables and the Console's; the
Gauge displays are two round panels; and the user chooses the unit a gauge shows.

**A Gauge style is a compiled drawing rule. Its source is
`schema/gauge_styles/<style_id>/style.json`, and a generator turns it into tables for the
firmware and for the Console. A display bundle names a style and carries its palette: seven
colour roles, a value font and whether the face is light. Format 2 has nine widget kinds:
`dial`, `number`, `bar`, `lamp`, `dual`, `columns`, `gforce`, `strip` and `xy`. A widget has 1
to 8 channels. Each channel binds a signal by name and asserts the dictionary unit it expects.
It converts the value to a display unit by one gain and one offset, and carries its own scale
and thresholds. Format 2 replaces format 1, and a Gauge decodes one format only. Until format 2
is frozen and built, Gauges run format 1. The Gauge displays are two round 466 × 466 panels,
1.43 inch and 1.75 inch. The portrait 1.64 inch panels are no longer a target.**

- **Styles are compiled, not carried.** If a style's geometry travelled in the bundle, every
  geometry parameter would become a wire field that can never change. The value fonts must be
  compiled into the firmware anyway. One generator keeps the firmware and the Console in step.
  The cost is that a new style needs a firmware release. A new layout still does not
  (`MVP.md`). Any style draws any kind in any of its palettes. The firmware implements nine
  kinds and a few indicator modes (fill arc, segments, tick fan, needle), not one routine per
  style.
- **The bundle carries what the user chooses, and nothing else.** That is the kind, style,
  palette, bounds and channels, and four optional widget fields: `variant`, `flags`, `param`
  and an `xy` reference run. Each channel also has four optional fields: `warn_lo`, `warn_hi`,
  `target` and `origin`. They sit on the channel because they differ per signal: `dual` sets a
  boost limit on one arc and a lean limit on the other. A palette
  is carried inline, as format 1's colours are. Palette, style and type names are authoring
  metadata and never reach a Gauge. A widget may be drawn in another style only by adding a
  style record. There is no per-widget colour.
- **The unit conversion is bound to the unit it converts from.** The Gauge computes
  `display = gain × value + offset` for each channel, then applies the scale, thresholds,
  target and origin, all in the display unit. Every channel carries `source_unit`, the
  dictionary unit it expects, and it is required. At install, a known signal in another unit
  refuses the bundle, as format 1's `expected_unit` does. After a later dictionary change, that
  channel is `UNAVAILABLE`. The gain is never applied to a unit it was not written for. Without
  this check, a dictionary that moved a signal to another unit would turn a gauge into a
  confident wrong number, which invariant 1 forbids. The Console owns the unit table and writes
  the two numbers. The display unit selects its text from a compiled table.
- **The Gauge never combines two signals.** Boost in bar is `0.01 × map_kpa − 1.013`, which
  assumes a fixed 101.3 kPa atmosphere and reads about 0.16 bar low at 1,500 m. It is accepted
  as a preset. A true gauge-pressure signal is calculated on the Hub from a barometric signal
  added to the dictionary. The Gauge does not do that subtraction.
- **States are the Gauge's own.** Invariant 2 is unchanged: no widget shows a last value once
  its group is stale, in any colour. The styles draw the four existing states, `VALUE`,
  `NO_DATA`, `UNAVAILABLE` and `BLOCKED`, and each must be recognisable without reading its
  text. `columns` and `dual` keep a state for each channel. `gforce` and `xy` are `NO_DATA` if
  either channel is. A record stays during `NO_DATA`: the peak marker, the `gforce` peak
  envelope and the `xy` reference run. Anything that shows a current reading is removed: an
  indicator, a dot, a trail, a live trace. `strip` keeps the samples it plotted, stops the line
  where data stopped, and samples taken while the channel is stale are gaps.
- **Warning is per channel.** A channel warns when its value passes `warn_lo` or `warn_hi`,
  and clears when the value is back inside by 2 % of the scale span. `lamp` and `gforce` have no
  thresholds. On entering warning, a
  band at the widget's edge blinks for 3 s. That repaint may cover the whole widget, because a
  state change is rare and must be seen in peripheral vision. A value change still repaints
  only the parts that move.
- **Peak hold is local.** It survives a view change. It resets from the long-press menu and at
  power-on, and it is never stored. A long press stays the menu (`10-display-ui.md`).
- **Nothing configuration-shaped happens on the Gauge.** The `xy` reference run, up to 51
  points, is built by the Console from a session it recorded, and it travels in the bundle.
- **Light faces are allowed.** Each style's first palette is dark. The firmware caps the
  brightness of a light-face palette. There is no light sensor, so there is no automatic night
  palette.
- **Bounds:** 8 channels per widget and 16 per view, counting a signal bound twice as two. A
  bundle holds 16 style records, each one a style with one palette, plus 8 widgets per view and
  8 views. Labels are 15 bytes of printable ASCII. Values take decimals from 0 to 3 and are
  formatted in at most 5 characters, sign included. The largest encoding, and therefore the
  sizes of the display partitions, is computed when the format is frozen. Those partitions are
  the last in the Gauge's table, so they can grow without moving provisioning.
- **Profiles.** Values 1 and 2, the 1.43 inch board's two controllers (D-071), carry over.
  Values 3 and 4, the portrait profiles, are reserved and refused in format 2. Format 1 is
  frozen, so it still decodes them. Value 5 is the 1.75 inch board. It is named for its panel
  controller once the board is identified, as D-071 named the first two. Because its geometry
  matches the 1.43 inch board's, it may join either format, and a layout carries over between
  the two unchanged. The 1.75 inch board is a second Gauge hardware variant with its own board
  profile, as D-036 requires of any other module.
- **A Gauge reports which styles and fonts it has.** A bundle that names a style or font the
  image lacks is refused as an unknown enum value. So that the Console finds out before a
  transfer, `GetObjectStatus` reports the style and font values the image supports. The field
  is defined when the format freezes.

**Candidate until frozen.** `14-wire-format.md` § *Display bundle format 2 — candidate* states
the model, a sketch of the message and the rules. It freezes when four things exist:
`display.proto` and `display.options` for format 2; the validator's rule order; a vector class
written by a generator with a Python self-check; and the style generator in `tools/` producing
`rounded_ring`'s tables and golden images. Format 1 stays frozen and built until then. Where
format 2 falls in the rollout is `MVP-PLAN.md`'s to schedule.

- **Rejected:** the Hub broadcasting each measurement once per unit, which would multiply the
  dictionary for no gain; a Gauge deriving one signal from two; and a Gauge loading both
  formats, since nothing is deployed and the Console recompiles every layout from its saved
  document.
- **Deferred, not rejected:** images and backgrounds in the bundle, styles carried as bundle
  data, per-widget colours, an automatic night palette, and run-time font scaling, which a
  spike on the board decides (`10-display-ui.md`).

`14-wire-format.md` (the object-manifest table and the new candidate section),
`10-display-ui.md`, `12-system-overview.md` and `PROJECT.md`'s vocabulary are rewritten to
match. The catalogue of gauge types and the editor's rules live in `schema/gauge_catalogue/`.

## D-101 — Gauge brightness: one project setting carried in display bundle format 2

Until now a Gauge had no brightness setting. It used a compiled level, `0xA0` (63 % of the panel's
maximum), and docs/18 said only that the firmware caps a light-face palette "at a compiled level".
That cap was computed but never sent to the panel. The owner wants one setting for every Gauge in
a car, and accepted the recommendation on 2026-12-28, choosing the floor, the default and the
refusal.

**A project holds one display brightness: unset, or 20 to 100 %. The Console writes it into
every format 2 bundle it compiles from that project, as `DisplayBundleV2.brightness_percent`, so
every Gauge installed from the project shows the same level. Unset is 0 on the wire, and the Gauge
then uses its built-in level, 63 %. A bundle with 1 to 19, or above 100, is refused at step 6 as
`BRIGHTNESS_INVALID`. The Gauge sends the panel `round(percent × 255 / 100)`. A view with a
light-face palette gets 60 % of that level, not 60 % of the panel's maximum.**

- **The display bundle carries it because format 2 is still a candidate.** A field added now
  costs nothing on the wire. After the freeze it would need a new format. The provisioning
  bundle is the more natural home for a device setting, but it is frozen.
- **The project holds it, not each layout and not the Console.** A level per layout lets two
  Gauges in one car differ, which is what the owner wants to avoid. A Console-wide preference is
  not tied to the car, so two cars would share it. An install with no project open, which the
  Install dialog allows when the dictionaries match, compiles the bundle with the level unset, so
  the Gauge keeps its built-in level.
- **The floor is 20 %, so no setting makes a Gauge too dark to read.** The owner chose it over
  10 % and 5 %.
- **Refused, not clamped,** as every other out-of-range field is. The Console's validator catches
  it before a transfer.
- **The light-face cap is a share of the level,** so a light face stays dimmer than a dark one at
  every level, including a low night level. As a share of the maximum, it would stop dimming
  anything once the level fell below 60 %.
- **When it applies.** A Gauge applies the active bundle's level when the bundle activates, at
  boot and after an install. The built-in layout uses the built-in level. The panel is sent a
  command only when the level changes.

- **Cost:** in MVP, changing the level means reinstalling each Gauge's layout over USB. That
  suits a level set once. V1's Bridge courier carries an install over the air.
- **Rejected:** a level per layout, a Console-wide preference, and clamping an out-of-range
  value.
- **Deferred, not rejected:** changing the level from a Gauge's long-press menu and sending the
  change to the car's other Gauges, over the authenticated Gauge-to-Gauge `ctl` path that
  `10-display-ui.md` describes for ganged views, which is not built; following the car's
  instrument dimmer, if the STI capture (step 2) finds it on the bus; and a separate night level.

`14-wire-format.md` § *Display bundle format 2 — candidate* (the message, step 6 and the producer
rules), `18-gauge-styles.md` and `10-display-ui.md` are rewritten to match.

## D-102 — Gauge value fonts: TrueType drawn on the Gauge, with compiled bitmaps kept as a build option

D-100 left the font format to a spike on the board (`rollout/execution/gv6-font-spike.md`). The
spike measured both. 4 bpp RLE bitmaps missed the frame budget, so the firmware went to raw
4 bpp bitmaps, which needed about 0.8 MB more flash for the 15 faces still missing and fix every
value at three sizes. Once the panel link's tick wait was fixed (`2b0abb9`), Tiny TTF drew a
cached 140 px value in 6.4 ms against raw bitmaps' 7.1 ms. Its whole frame was slower only
because the renderer repainted a box as tall as the font's line, 190 px against the trimmed
bitmap's 102 px. The owner chose TrueType on 2026-12-28, keeping the bitmaps as a fallback, and
chose how to treat the five faces whose licence reserves their name.

**A palette's value font is a TrueType subset, digits and `.-+:` only, rasterised on the Gauge by
LVGL's Tiny TTF into a glyph cache in PSRAM. The sizes stay the three value steps, 140, 84 and
44 px. A build option compiles raw 4 bpp bitmaps instead, for the faces the bitmap generator
carries. Labels stay Montserrat bitmaps. A changed digit is repainted, and text is placed, by
the glyphs' ink, not by the font's line height. The five faces with a Reserved Font Name are
kept, and no converted face is presented under its reserved name.**

- **Why TrueType.** Cached, it draws as fast as the bitmaps. All 19 subsets take about 50 KB of
  flash, plus 17.5 KB of code, against about 0.8 MB for the missing bitmaps, which would have
  left the app partition 78 % full. Any size is possible later, the 200 px gear digit included,
  without flash cost per size.
- **What it costs.** Each size's glyphs are rasterised the first time they are drawn: about
  21 ms at 140 px, 11 ms at 84 px and 6 ms at 44 px, once per glyph. The first frame of a new
  view can be slow. The caches take about 137 KB of PSRAM per face at three sizes, allocated by
  LVGL from PSRAM added in 64 KB pools, since LVGL's TLSF refuses a larger pool. A cache must
  hold every value glyph of its size, so steady state allocates nothing (D-092).
- **Ink, not line height.** A TrueType font's line height is the whole face's. Measured from it,
  a digit's repaint box nearly doubles and vertical placement moves. Bitmaps hid this, because
  the converter trims the line to the subset. The rule holds for both formats.
- **The bitmaps stay as a fallback** until a board run with a full layout proves TrueType. They
  keep `rounded_ring`'s four faces and their own golden run.
- **Reserved Font Names.** Russo One, Orbitron, Audiowide, Saira Condensed and Share Tech Mono
  declare one under the OFL. A subset or a bitmap made from them is a Modified Version, which may
  not use that name. The firmware's subset files carry a neutral family name, and nothing the
  firmware or the Console shows calls a converted face by its reserved name. The Console's
  preview uses the faces as published, so it may name them.

- **Rejected:** raw bitmaps for all 19 faces, for their flash; RLE bitmaps, which missed the frame
  budget; and replacing the five reserved-name faces, which would change their palettes' look.
- **Deferred, not rejected:** sizes other than the three steps, such as a 200 px gear digit; and
  TrueType labels.

`18-gauge-styles.md` § *Fonts* and `10-display-ui.md` are rewritten to match.

## D-103 — The designer gives a layout one style and one palette

D-100 lets every widget name its own style record, up to 16 a bundle, and the designer let each
gauge carry its own style and palette. The owner found that this makes layouts inconsistent and
asked, on 2026-12-29, that choosing a style or palette apply to every gauge.

**In the Console's designer, a layout has one style and one palette. Every gauge on every screen
uses them, and changing either restyles the whole layout. A document that holds more than one is
brought to its first gauge's style and palette when it is opened, with a notice naming what
changed. The bundle format is unchanged: the Console writes one style record, and a Gauge still
accepts any number.**

- **Why.** One look across a car's screens, which is what the owner wants. It also costs the
  Gauge less: one palette is one value font, so one TrueType glyph cache (about 137 KB of PSRAM)
  and one first-draw delay instead of one for each face (D-102), and the light-face brightness
  cap (D-101) applies to every view or none.
- **Per layout, not per screen,** because a swipe between screens of different styles is the
  inconsistency the owner wants gone.
- **The format keeps per-widget style records,** so the rule lives in the designer alone and can
  be loosened without a format change.

- **Cost:** a face can no longer mix styles, such as a needle dial beside a segment bar.
- **Deferred, not rejected:** mixed styles on one layout, as an explicit choice.

`schema/gauge_catalogue/EDITOR_NOTES.md` is rewritten to match.

## D-104 — The Gauge's settings mode: one option a page, entered by a long press

`10-display-ui.md` gave a long press the menu and asked for no nested menus and targets of about
15 mm, but said nothing of how the menu works. The firmware only logged the long press, so "Reset
peaks" (D-100) had nowhere to live. The owner chose the shape on 2026-12-29.

**A long press opens settings mode. It shows one option a page, full screen, with one large round
button. A vertical swipe moves to the next page (up) or the previous one (down), and the pages wrap
around. A tap on the button acts. The pages are Reset peaks, Device info and Exit. Settings mode
closes on a long press, on Exit, or after 10 s without a touch. Reset peaks acts on one tap,
confirmed by "Peaks reset" for about a second, with no second question.**

- **Taps act only inside settings mode,** which a long press opened on purpose. On the gauges a tap
  still does nothing, because a hand brushing the screen over a bump must not change anything.
- **Vertical inside, horizontal outside.** A vertical swipe pages through settings; a horizontal
  swipe still changes views and does nothing in settings mode.
- **Each page is one flat choice,** so "no nested menus" holds, and its button is far larger than
  15 mm on the 1.43 inch panel.
- **The 10 s timeout is a safety rule.** Settings mode covers the gauges and their warnings, so it
  never stays open on its own.
- **Device info** shows the Gauge's name, firmware, dictionary and brightness level. It changes
  nothing.
- **Nothing here leaves the Gauge.** Reset peaks is local (D-100), and no settings action becomes a
  Hub or Console action (invariant 12).

- **Deferred, not rejected:** a brightness page, which waits for the Gauge-to-Gauge path (D-101) so
  that one Gauge's change reaches the others; and view selection.

`10-display-ui.md` § *Interaction model* is rewritten to match.

## D-105 — Display bundle format 2 is frozen, and format 1 is retired

D-100 made format 2 a candidate until four things existed: `display.proto` and `display.options`
for it, the validator's rule order, a vector class written by a generator with a Python
self-check, and the style generator producing `rounded_ring`'s tables and golden images. All four
exist (class 17 with the catalogue's screens, `tools/gen_gauge_styles.py`, and every style drawn
by the firmware). D-101 added `brightness_percent` while it was still a candidate. The owner chose
on 2026-12-29 to freeze it now rather than after a board run with a Hub, knowing that a later
change would need a decision of its own.

**Display bundle format 2 is frozen. Its fields, numbers, enum values, bounds and rules are
final, and change only by addition: a new optional field, a new enum value that an older Gauge
refuses as unknown, or a new rule for a new field. Format 1 is retired: its section of
`14-wire-format.md`, its messages in `display.proto`, vector class 14 and every code path that
reads or writes it are removed, and a Gauge refuses a format 1 bundle at its format check.
Format 2's messages keep their `V2` names.**

- **Why now.** No format 2 Gauge is in a car, and nothing open needs a wire change. Freezing lets
  format 1 go, which removes a second decoder, a second vector class and a format that every
  document still had to describe.
- **What a later change costs.** An addition is cheap: it is format 2 still. Changing an existing
  field's meaning needs a new decision and a new format number. Until Gauges are in cars that is
  cheap too, because the Console recompiles every layout from its saved document (D-100), but it
  is no longer a quiet edit.
- **The `V2` names stay.** Renaming `DisplayBundleV2` and its family once format 1 is gone would
  change no byte on the wire, and would touch the generated C and TypeScript, the vectors and
  every document that names them. The name is the cost of having had a format 1.
- **Display profile 5,** the 1.75 inch board, stays reserved in format 2, and is named for its
  panel controller when the board is identified (GV10). Naming a value changes no byte.
- **Sizes.** The largest encoding, 31,308 bytes, is final for format 2, and the display
  partitions are sized for it.

- **Rejected:** freezing after the board run, which the owner judged not worth the wait; and
  keeping format 1 decodable, which D-100 had already rejected.

`14-wire-format.md`'s format 2 section becomes frozen and absorbs what it took from format 1's,
which is removed. `10-display-ui.md` and `17-mvp-usb-protocol.md` are rewritten to the built
state.

## D-106 — OBDuck owns the Gauge styles, sized for the panel it draws on

The designer's package (D-100, imported in GV0) and their reference renders of 2026-12-29 were
compared with the firmware's output, all 1,540 images of every style, palette, kind and state. The
owner reviewed every difference on 2026-12-29 and chose, for each, to match the designer, keep
ours, or change both. They chose not to send the changes back to the designer.

**The Gauge styles are OBDuck's. `tools/gauge_gen/gen.py` in this repository is their source:
every design change is made there and regenerates `style.json`, the golden images, the catalogue
and the firmware and Console tables. The designer's package and renders are where the styles came
from, not a reference they must keep matching. Every style follows one rule for small features,
because the panels are small: at any widget size, a tick or segment is at least 4 px wide and the
gap between two is at least 3 px, and the count of ticks or segments is derived from the length
available, not fixed.**

- **Why the size rule.** The 1.43 inch panel has 466 px across, 0.078 mm a pixel; the 1.75 inch
  has 0.095 mm. From a dashboard about 60 cm away the eye resolves about 1 arcminute, 0.17 mm, so
  about 2 px on the smaller panel. Below that, gaps close and ticks read as a grey wash.
  `tick_scale` drew 3 px ticks with 3.5 to 4 px gaps on a full face, and its vertical bar drew 0.2
  px gaps. The designs were drawn at 466 px on a monitor, where they look three times larger than
  on the glass. A fixed count also closes the gaps whenever a widget is smaller than a full face.
- **Starting values,** set in `gen.py` and final in each `style.json`: `tick_scale`'s ticks 5 px at
  a 10 px pitch along an arc's centre line, and 5 px with 3 px gaps along a bar or column;
  `led_segments`' gaps 4 px, at the same segment and block pitch as before; `needle_dial`'s minor
  ticks 4 px and major ticks 8 px wide, each about 2 px longer. Scale divisions (`needle_dial`'s
  major and minor counts) are not texture and keep their counts.
- **Changed with it:**
  - `needle_dial`'s numerals are drawn in the palette's value face, by the same TrueType path as
    the value (D-102), about 15 % larger (from 34 px to about 40 px at full size). The labels'
    bitmap font has no step above 34 px, and the value face gives each palette's scale its own
    character.
  - `needle_dial`'s label moves from the face's bottom line to above the pivot, so the built-in
    layout's notice no longer prints over it.
  - `gforce`'s plot grows about 10 %, and its reading moves down, within the safe circle and clear
    of the degraded badge.
  - `fine_line`'s size steps agree with what `gen.py` draws, so a full-face dial or dual keeps its
    label, unit and peak line. A heavier `fine_line` value face is deferred.
  - Arc ends are drawn at their exact angle, not cut to a whole degree by LVGL's software arc.
  - The value fonts' ligatures and contextual forms that a value can show (Barlow Condensed's and
    Manrope's joined dashes, JetBrains Mono's joined `---`, Inter's raised minus) are built into
    each subset when `tools/fonts` generates it. The Gauge still does no text shaping.
- **Kept as built:** `glow_arc`'s ring 0.04 of the size further in (`fb1285e`), so its glow stays
  inside the safe circle; the strip's 60 samples; the g-force envelope as a record of the
  readings; line widths rounded to whole pixels.
- **No wire change.** Geometry is compiled into the firmware's tables, and the value faces are the
  ones D-105 froze. A Gauge built before this draws the old geometry from the same bundle.

- **Rejected:** matching the designer's renders pixel for pixel, which would keep features below
  what the panel can show; and sending each change back to the designer, which the owner judged
  slower than owning the generator.

`18-gauge-styles.md` is rewritten to match as the changes land, and the GV9 plan carries them.

## D-107 — The V1 Bridge transmits on pairwise `ctl`

D-069 made MVP's Bridge receive-only: it transmits nothing, relays nothing and holds no pair
root, and `make firmware-build` fails a Bridge image that links a send function. It deferred the
V1 Bridge, which relays commands, logs and objects and provisions displays, without rejecting it.
The owner chose on 2026-12-29 to let V1 work start before MVP acceptance, and to let the Bridge
transmit.

**From V1-B1, the Bridge transmits, on pairwise `ctl` only: to the Hub and to each Gauge, over
their directional pair keys, as a relay and a courier. It never sends RT and never sends on the
broadcast key. It still holds no `project_admin_key` and no `device_management_root`, so it
cannot originate a Hub runtime command, a roster change or a management request: it carries
the Console's end-to-end envelopes unchanged (D-097), and a target answers only what the key
authorises.**

- **Why.** Every V1 Bridge duty needs a transmit path: relaying the Console's commands, short
  logs, display bundles over the radio, and wireless provisioning. D-069's reasons for
  receive-only were that classes 10 and 11 and pairwise links did not exist; they are now
  frozen, with vectors, and WP1's transport is built.
- **The authority is the key, not the path,** as D-097 states. A Bridge that misbehaves can drop,
  delay or replay what it carries, and every one of those is bounded already: challenges and
  boot nonces stop replay, deadlines and state revisions stop late or reordered commands, and
  D-098 makes the Console treat an unsealed refusal as an unknown outcome.
- **RT stays first** (invariant 4): the Bridge's `ctl` sends take the same transmit budget as
  every device's.
- **The build check changes with V1-B1:** instead of no send function at all, a Bridge image
  must not send on the broadcast plane, and its pairwise sends go through `ctl_transport`
  alone. Until V1-B1 lands, the receive-only check stays.

- **Unchanged:** MVP's direct-USB paths. The Console remains the only Hub runtime-command
  authority, and Gauges need neither Console nor Bridge at runtime.

`03-v1-bridge-courier.md`'s V1-B0 decision box is closed by this entry. The current-state
documents already scope "receive-only" to MVP; `14-wire-format.md` and `12-system-overview.md`
gain the Bridge's transmit path when V1-B1 builds it.

## D-108 — The V1 Bridge also forwards provisioning bootstrap frames

D-107 says the V1 Bridge transmits "on pairwise `ctl` only". That contradicts the frozen
`14-wire-format.md` § *V1 provisioning bootstrap* (D-096): during wireless provisioning the
Bridge forwards class-12 bootstrap frames, unchanged, between the Console's USB and a Gauge that
has no project keys yet, on the commissioning channel. Those frames carry no `NetHeader` and no
pair key. A review of the `ctl` design found the conflict on 2026-12-29.

**The V1 Bridge transmits on two paths: pairwise `ctl` to the Hub and to each Gauge, and, during
wireless provisioning only, class-12 bootstrap frames forwarded unchanged to the candidate's MAC
on the commissioning channel. It never sends RT, never sends on the broadcast key, and never
originates, alters or reassembles a bootstrap frame. Everything else in D-107 stands.** The
build check that replaces the receive-only one at V1-B1 allows exactly these two paths.

## D-109 — `ctl` stays small while RT runs: a sustained cap, deadlines from the request, restarts by boot nonce, one frame in flight

A design review of the `ctl` transport for an outside expert (`reviews/ctl-transport-design.md`,
2026-12-29) found that `ctl`'s budget, 4 frames refilled on every RT send and every 1/60 s,
allows 240 frames a second: about 80 % of the channel at ESP-NOW's 1 Mbps, not "well below its
capacity" as docs/14 and D-074 said. It also found three behaviours where the code and docs/14
disagree or misfire. The owner's principle is that `ctl` is small and occasional, and chose the
recommendations on 2026-12-29.

**1. While a device sends RT, `ctl`'s sustained rate is one frame per RT frame, with a burst of
4. While it sends no RT, the bucket refills to 4 every 1/60 s, as before.** At 60 Hz that is
about 60 `ctl` frames a second, roughly 20 % of the channel at 1 Mbps, while driving; a bulk
transfer runs at the full rate when RT is stopped. The radio stays at 1 Mbps for range.

**2. An initiator's deadline runs from the request, when it is queued, not from the first
frame sent.** MVP acceptance asks for success or explicit failure within 500 ms of the
operator's request, and a request that waits for budget must not get more time than that.

**3. A peer restart is recognised from its authenticated boot nonce, not from any change of its
epoch.** The epoch also advances within one boot when the frame counter nears its limit, and a
replayed old frame after a reboot can carry another epoch. On an epoch change alone, streams run
on and end by their own deadlines.

**4. The transport keeps one frame in flight per link,** sending the next after ESP-NOW's send
callback for the last, as ESP-IDF advises. With the cap in 1, this costs almost nothing.

- **Also:** a peer's transport state is freed when the peer leaves the roster, and a peer may
  open new streams no faster than its closed-stream memory (8 a peer) can cover.
- **Measured on the board, later:** the airtime figures are estimates at 1 Mbps; WP1's board run
  measures them.

`14-wire-format.md` § *`ctl` never starves `rt`* and its deadline and peer-restart rules, and
`12-system-overview.md`'s budget rule, are rewritten to match.

## D-110 — Display bundle format 2 and the Gauge styles ship in MVP, and `feat/gaugev2` merges

D-100 designed display bundle format 2 and the compiled Gauge styles and left their place in the
rollout to the owner, as an open row in `MVP-PLAN.md`; D-105 froze the format. Every piece is
built on the host on `feat/gaugev2`: the format, its vectors, the firmware's seven styles, the
Console's designer and preview, and D-106's review. A board run of the styled Gauge on 2026-12-29
showed it binding to the Hub and drawing in an average frame of about 16 ms.

**Format 2 and the Gauge styles are MVP scope: step 7b installs a format 2 bundle, and MVP's
Gauges draw the compiled styles. `feat/gaugev2` merges into `main` by fast-forward, and `main`
carries format 2 only.**

- **Why MVP.** D-105 retired format 1, so a Gauge built from either branch would otherwise run a
  different format; holding format 2 back would mean keeping format 1 alive on `main` for nothing.
  Nothing in MVP depends on format 1.
- **What the merge carries.** Everything committed to `feat/gaugev2` since 2026-12-26, including
  the work on `ctl` and the V1 Bridge decided in D-107 to D-109, which was built on the same
  branch.
- **After it.** Every Gauge is reflashed from `main` and each layout reinstalled from its saved
  document (D-100), as GV11 planned. Step 7b's exit still needs its run on the board.

- **Rejected:** placing format 2 in V1, which would keep two formats alive through MVP.

`MVP-PLAN.md`'s open row is closed and step 7b's status names format 2.

## D-111 — The Console's ChaCha20-Poly1305 is `@noble/ciphers`

The Console's V1 code for classes 10, 11 and 12 (2026-12-29) sealed and opened with Node's
`createCipheriv("chacha20-poly1305")`, and passed every vector under Node. Electron's main
process is built on BoringSSL, which has no such cipher: Electron 41.10.7 answers
`Unknown cipher`. So the Console app could not run any V1 envelope, though every test passed.
The owner chose the recommendation on 2026-12-29.

**The Console's ChaCha20-Poly1305 is `@noble/ciphers` 2.5.0, pinned exactly, a runtime
dependency behind `app_console/src/protocol/aead.ts` alone.** Nothing else in the Console calls
an AEAD.

- **Why this library.** It is pure JavaScript with no dependencies, so it runs the same under
  Node, Electron and the tests. It was audited by Cure53 in 2024, and it is a small, single-purpose
  package from the noble family. The vectors of classes 10, 11 and 12 pin it byte for byte, as
  they pinned the OpenSSL path.
- **Proved inside Electron.** `npm run verify:host` runs RFC 8439 § 2.8.2's known answer in
  Electron itself, as `aead.test.ts` runs it under Node. Before the change, that check failed in
  Electron with `Unknown cipher`.
- **What it does not give.** A JavaScript AEAD makes no constant-time promise, as its own README
  says. The Console is a laptop the owner operates, reached over USB, while the targets that
  the radio reaches seal and open with mbedTLS.
- **Rejected:**
  - writing RFC 8439 in TypeScript here, which is more code to own for the same result;
  - Web Crypto, which has no ChaCha20-Poly1305;
  - a native module, which must be rebuilt for each Electron;
  - moving the classes to AES-GCM, which docs/05 rejected on timing grounds and which would
    change three frozen formats.

`07-libraries.md` lists it beside mbedTLS, and `versions.json` pins it.

## D-112 — `GetLogStatus` is answered at runtime step 4, beside `GetStatus`

docs/14's `RuntimeCommand` table gave `GetLogStatus` deadline 0. But A's check order exempted
only `GetStatus` from the deadline check, so a `GetLogStatus` envelope was always refused
`DEADLINE_EXPIRED`. Both endpoints followed the check order, and the Console refused to build one.
Found by the V1 Phase A runners. The owner chose the recommendation on 2026-12-29.

**A answers `GetLogStatus` at step 4, as it does `GetStatus`: neither deadline-checked nor
recorded, and before the state and project revisions. Unlike `GetStatus`, it needs A's current
boot nonce: the zero wildcard stays `GetStatus`'s alone. Its `CommandResult` comes from the
command executor and changes nothing. A Hub with no log storage answers
`UNSUPPORTED / NOT_IMPLEMENTED_IN_THIS_BUILD`, sealed (D-095).**

- **Why not the wildcard too.** `GetStatus` needs it, because it is how the Console learns A's
  boot nonce. A Console that reads log status has already read `GetStatus`.
- **Still open.** Nothing in `RuntimeResult` or `ExecuteCommandResponse` carries a `LogStatus`.
  That body is V1-B4's, beside the log commands.
- **Vectors.** Class 10 gains the scenario `get_log_status_is_a_read`, by addition: every
  earlier byte is unchanged. The shared detail table gains `NOT_IMPLEMENTED_IN_THIS_BUILD` (4),
  docs/17's existing code, which adds one line to classes 11 and 16's constants.

`14-wire-format.md` § *Class 10, runtime* is rewritten to match.

## D-113 — A sealed answer settles only the request it echoes

D-098 says only a sealed answer settles an outcome. It did not say which request a sealed
answer settles. A Bridge that kept an earlier sealed answer could hand it back for a later
request of the same purpose, and it would open. The Console's V1 code already refused this.
Found by the V1 Phase A runners. The owner chose the recommendation on 2026-12-29.

**A sealed answer settles a request only when it echoes that request: the `challenge_id` and
`transaction_id` of a roster or management request, or the `request_id` of a runtime command,
in its `CommandResult`. Any other sealed answer, though it opens, is a replay and settles
nothing; the Console reads the request's outcome as unknown, as for a missing answer.**

- A challenge is one-use, so no earlier answer echoes a later roster or management request.
  A runtime command's resend keeps its request ID and draws the recorded result, which is the
  same outcome.
- Targets are unchanged: they already echo these fields.

`14-wire-format.md` § *Envelope* states the rule.
