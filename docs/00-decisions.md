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
