# Security and provisioning

## Scope

The threat model and safety rules in this document are system-wide. The concrete identity
and join mechanisms are **trust profiles**:

- **Private fleet (MVP/V1):** symmetric pair roots, an Electron/A project-administration
  key, USB or displayed-code PAKE provisioning, and a revisioned roster.
- **Public/multi-owner extension:** per-device public-key identity, certificates/revocation,
  and a Noise-based join. This is not implemented in MVP/V1, but remains the intended
  expansion when third-party devices, ownership transfer, or remote enrollment require it.

The profile may change without weakening the invariants: B's transport role is not authority,
A enforces permissions, `rt` is advisory, and ECU-image authorization remains separate.

## Threat model (state it, or you'll build the wrong thing)

What we are actually defending against, in priority order:

1. **A stranger's ESP32 joining your network** and injecting telemetry, or worse, sending
   a flash command to device A. This is the one you named, and it's the right one.
2. **Passive eavesdropping** on vehicle telemetry in a car park. Low harm, but free to fix.
3. **Replay** of a captured "flash this image" or "write this CAN frame" message.
4. **A cloned/stolen display** being fed data it shouldn't see. Low priority.

Explicitly **out of scope** (say so, so nobody wastes time): physical extraction of keys
from a device you hand to an attacker, and RF jamming/denial of service. ESP-NOW is
trivially jammable and there is nothing to be done about it.

## What does *not* work

- **MAC address allowlists.** ESP-NOW peer MACs are trivially spoofed. Useful as a filter,
  worthless as a control.
- **A single shared key compiled into all firmware.** One extracted device compromises
  the fleet forever, and you cannot revoke.
- **ESP-NOW's built-in encryption alone.** Two hard limits from the IDF docs:
  *"Encrypting multicast vendor-specific action frame is not supported"* — so your
  broadcast telemetry cannot use it at all — and the encrypted-peer ceiling (17 max,
  default 7) caps your fleet. Use it for unicast as defence in depth; do not rely on it.

## Private-fleet device identity (MVP/V1)

V1 is a private symmetric-key fleet. Electron assigns a stable random device ID; MAC
addresses and user-visible labels are attributes, not identity or authorization. Each pair
of peers gets an independent random key, and A holds the active roster.

The V1 project has a `project_admin_key` held only by Electron and device A. Electron derives
separate purpose keys from it for roster operations and runtime-control envelopes, keeping
both authenticated end to end even when B carries the bytes. A roster mutation binds a fresh
one-use A challenge, boot identity, project revision, transaction ID, and expiry. A runtime
command binds Console identity, A boot nonce, project/state revision, request ID, desired
state, and deadline. B cannot read newly assigned A/device roots, authorize a member, create a
runtime command, or replay an old mutation; it receives only the pairwise roots needed for its
own links.
Each C also has a unique `device_management_root` shared only with Electron. It protects
secret-bearing configuration and repair patches carried through B, including the A/C root
when A is connected after C.

- Store persistent keys in protected NVS with flash encryption enabled.
- Enable Secure Boot v2 and flash encryption on production units. These are one-way eFuse
  decisions, so keep distinct development and production configurations.
- A production design may use the ESP32-S3 HMAC peripheral/eFuse-backed derivation so root
  material is not directly readable by application software.
- Public-key device certificates, CRLs, and multi-owner delegation are deferred until a
  public or third-party device ecosystem makes them necessary.

A future standalone B may take custody of the project-administrator service only through an
explicit credential-transfer ceremony. Being type B or holding the A/B transport root does
not grant that authority.

## Private-fleet provisioning — the join ceremony

The security of the whole system reduces to: *how does a device prove it is allowed in?*

MVP uses direct USB provisioning. V1 device C may omit exposed USB and uses the wireless
ceremony in [`16-v1-wireless-provisioning.md`](16-v1-wireless-provisioning.md):

1. A five-second press on C opens a two-minute window on a fixed commissioning channel.
2. C shows a fresh random eight-digit code and allows at most three failed attempts.
3. B reports the nearby candidate to Electron and forwards opaque frames.
4. Electron and C use the entered code in an end-to-end PAKE. The code is neither sent in
   plaintext nor used as a project key.
5. Electron stages pending records on A and B, commits C atomically, and A activates the
   member only after C proves possession of its A-to-C key.

The PAKE is SRP6a from ESP-IDF's `esp_srp.c` (RFC 5054's 3072-bit group, SHA-512), vendored
unmodified and compiled on the host and the device, inside OBDuck's bootstrap frame. A
transcript-bound HKDF key schedule derives two directional keys, and records use
ChaCha20-Poly1305 with an explicit nonce. Protocomm's `security2` session is not used: it
keeps one implicit AES-GCM counter for both directions, and one lost response ends the
session (D-096). C computes its own salt and verifier rather than call
`esp_srp_gen_salt_verifier()`, which sometimes returns a short salt, and `esp_srp.c`'s debug
logging, which prints the code and key material, is compiled out. The frame and its vectors
are in [`14-wire-format.md`](14-wire-format.md) § *V1 provisioning bootstrap — frozen*.
Do not substitute a custom PIN/HMAC or PIN/ECDH exchange:
a PAKE is specifically required to prevent a captured transcript from becoming an offline
code oracle.

The displayed code, PAKE keys, and `project_admin_key` are never B credentials. Proximity
and RSSI only improve candidate selection. A forged beacon may create UI noise but cannot
complete PAKE.

Device A retains USB-C and normally receives the initial project image directly. If C
devices are prepared before A, they remain in an explicit waiting state until A receives
the complete roster and confirms their join proofs. Wireless A provisioning is optional and
requires a physical button plus a trusted per-unit code/QR; a button alone is insufficient.

Provisioned C devices expose repair for their current project. Re-homing needs a distinct
factory-reset gesture. Removing a member deletes its pairwise keys and rotates the broadcast
group key. Hidden UART/boot/debug fixture pads remain available even when the consumer USB
connector is absent.

## Cryptography on the wire

### The group key's insider limitation — stated, not papered over

**Any device holding the `rt` group key can forge a valid broadcast.** AEAD gives integrity
against *outsiders*; it says nothing about which insider sent a packet. So a compromised
display can fabricate believable gauge data and send it directly to another display, and
roster permissions enforced by device A cannot prevent it — A is not in the path.

Making device A the sole publisher (D-019) is right and is done, but **it does not fix
this** — displays still hold the key.

What bounds the damage is an invariant, not more cryptography:

> **`rt` is advisory only. Nothing delivered on `rt` may trigger an action.**

Stated plainly, and without softening it:

> **Phase 1 protects against outsiders, but not against malicious or compromised enrolled
> devices.**

Invariant 12 reduces the consequence from *triggered action* to *misleading information*.
That is a meaningful reduction, not an elimination. **A false coolant, oil-pressure, boost or
RPM reading can change what a driver does** — keep driving an overheating engine, lean on
boost they believe is safe. "Paints a wrong pixel" understates it.

Nor is physical extraction the only way in. Secure boot and flash encryption protect the boot
chain; they do not protect a running application from its own bugs, a compromised dependency,
or a malicious update. An enrolled device can become hostile without anyone touching it.

**Why not per-packet signatures:** Ed25519 verification is ~8–16 ms in software on an
ESP32-S3. At 60 Hz that is 50–100% of a core, on the device that also renders gauges. Ruled
out on measurement, not taste.

**Upgrade path if `rt` ever carries something consequential:** TESLA (delayed key
disclosure) — one MAC per packet plus a disclosure delay, loss-tolerant by design, and the
loose time sync it needs already exists.

### Real-time broadcast (`rt`)

Link-layer encryption is unavailable for broadcast, so do it at the app layer:

- **ChaCha20-Poly1305** (or AES-128-GCM — the S3 has an AES accelerator, but ChaCha20 is
  fast enough at these rates and has no timing-attack footguns).
- Private-fleet key: the **group key**, delivered only after activation and rotated when a
  member is removed.
- **Nonce = `src (1 B) || epoch (2 B) || counter (4 B) || zeros (5 B)`**, with epoch and
  counter **transmitted** in the NetHeader and authenticated as AAD. Never random, never
  reused. See [`14-wire-format.md`](14-wire-format.md), which is normative — an implicit
  counter cannot be reconstructed on a lossy broadcast link.
- Receivers keep a **replay window** (a sliding 64-bit bitmap of recent seqs per sender)
  and drop anything old or already-seen.
- 16 B tag on a 144 B frame is 11% overhead. Acceptable.

### Private-fleet control unicast (`ctl`)

- MVP/V1 uses independent pair roots installed by provisioning. The frozen RFC 5869
  HKDF-SHA-256 construction in [`14-wire-format.md`](14-wire-format.md) binds project ID,
  canonical peer IDs, purpose, and direction and derives CTL, native LMK, and join-proof
  keys. Runtime freshness comes from transmitted epoch/counter state; the root derivation
  itself is stable for the life of that project edge.
- Use AEAD with transmitted replay state. Never treat delivery success or a peer MAC as
  authentication.
- Enable ESP-NOW's native per-peer LMK encryption where peer limits allow it, as defence in
  depth rather than as the only application authorization check.
- A/B, A/C, and B/C edges never reuse one pair's key for another pair.

The persisted transport `epoch` and random per-target `boot_nonce` are independent. The
first prevents sender nonce reuse; the second rejects a command captured before its target
rebooted. `GetStatus` is the harmless bootstrap query that returns the current boot nonce;
every state-changing command must already carry it.

Command freshness is not command authority. In MVP/V1 the Console is the only principal
allowed to mutate Hub runtime/logging state. A valid A/C pairwise key allows a Gauge to prove
its peer and query status, but the Hub still rejects every Gauge-originated mutation. In V1,
B may relay an end-to-end authenticated Console command but cannot originate one with its
ordinary Bridge credential.

### Private-fleet membership and revocation

Device A's revisioned roster is the V1 membership authority. Electron authenticates roster
transactions with `project_admin_key`; B can transport but cannot create them. A new member
remains pending until it proves its assigned pairwise key. Removing it deletes pairwise
material from A and B and rotates the application broadcast key for remaining displays.

This intentionally optimizes for one private owner. Certificates, expiry, and signed CRLs
return only if multi-owner or third-party enrollment becomes a real requirement.

### Conditional public/multi-owner trust profile

When one device must move between owners, independently built devices must join without
pre-shared project roots, or enrollment must happen remotely, add a separate profile:

- a stable per-device signing/key-agreement identity generated on the device;
- an owner/project certificate carrying stable ID and permissions, but no logical address;
- certificate expiry and signed revocation;
- a reviewed Noise handshake for proof of possession, transcript binding, forward secrecy,
  and directional session keys;
- logical addresses assigned/leased by A at join rather than treated as identity.

That profile reuses the same RT/CTL application semantics, permissions, object staging, and
device IDs. It is a conditional extension—not a requirement to burden the V1 private fleet,
and not something V1's symmetric profile permanently rules out.

## Phase 2: authorising an ECU flash

This is the one place where a security failure has physical consequences, so it gets its
own rules:

1. **The ECU image must be signed by the separate ECU-image key**, end to end, laptop →
   device A. Device A verifies the signature itself. It does not trust "device B told me to".
2. **A guarded `PROGRAM_ENABLE` switch on device A.** Firmware requires a fresh OFF-to-ON
   transition after the current package is staged and refuses programming if A booted with
   the switch on. This is operator consent, not a hardware security boundary; `TX_ENABLE`
   remains the electrical transmit gate.
3. **Interlocks**: refuse a programming session unless vehicle speed is 0 and battery
   voltage is above a threshold (a flash that browns out mid-write is how ECUs die).
4. **Archive before write**: device A reads back and uploads the existing image, and the
   laptop confirms it stored it, *before* the first erase command goes out.
5. **Explicit confirmation on the laptop** naming the target ECU and image hash. No
   one-click flashing.
6. **Replay protection on the command itself** — a signed flash authorisation includes a
   nonce from device A and an expiry, so a captured one cannot be replayed later.
7. **Staging is not programming** — B may place A in `MAINTENANCE_RX` and deliver one typed
   package, but A stays listen-only until every signature, switch and vehicle interlock passes.

## Checklist

System-wide:

- [ ] Secure Boot v2 + flash encryption enabled on production units
- [ ] No shared secret compiled into firmware
- [ ] AEAD nonces are counters, persisted across reboot, never reused
- [ ] Replay window on every receiver
- [ ] `TX_ENABLE` physically gates CAN TX; `PROGRAM_ENABLE` requires a fresh physical action
- [ ] ECU images verified by signature on device A, not on the host
- [ ] Threat model documented and reviewed once real hardware exists

MVP/V1 private-fleet profile:

- [ ] Independent random key for every provisioned peer edge
- [ ] `project_admin_key` stored only by Electron and A; V1 B can relay but cannot authorize
      roster changes or originate runtime commands
- [ ] Every authenticated Gauge mutation is rejected; A/C keys authorize status/peer proof only
- [ ] Group key rotated when a member is removed
- [ ] PAKE provisioning has a physical window, fresh code, attempt limit, and no offline
      code oracle
- [ ] Roster changes use staged commit, join proof, revision checks, expiry, and recovery

Conditional public/multi-owner profile, when triggered:

- [ ] Per-device private keys generated and protected on-device
- [ ] Certificate expiry, revocation, ownership transfer, and recovery are specified
- [ ] Noise handshake and address-lease vectors interoperate across C and TypeScript
