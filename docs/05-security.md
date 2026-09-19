# Security and provisioning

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

## Device identity

Each device gets a **per-device keypair generated on first boot**, never leaving the chip.

- X25519 for key agreement, Ed25519 for signatures (libsodium is available as an ESP-IDF
  component; mbedTLS also ships with IDF and ESP32-S3 has hardware AES/SHA acceleration).
- Private key in NVS **with flash encryption enabled**. Without flash encryption this is
  theatre — anyone with a SOIC clip reads it out.
- **Enable Secure Boot v2 and flash encryption on production units.** This is the single
  highest-leverage security step and it is a one-way eFuse burn, so decide *before* you
  build twenty boards. Keep a separate "development" build config with them off.
- Optional upgrade: ESP32-S3's **HMAC peripheral** can use an eFuse key that software can
  never read, only invoke. Deriving device secrets through it means even a full firmware
  compromise doesn't leak the root secret.

> **SUPERSEDED IN PART (D-013).** This document describes device B as the network owner.
> The refined model splits that role: the **owner** is an offline signing key held by the
> desktop tooling, and the **manager** is **device A**. USB commissioning below is unchanged
> and remains the mechanism. See [`11-addressing-and-roles.md`](11-addressing-and-roles.md)
> for the join flow, the roster, and the advertised-vs-granted capability distinction.

## Provisioning — the join ceremony

The security of the whole system reduces to: *how does a device prove it is allowed in?*

**Recommendation: physical possession over USB.** Device B (the laptop bridge) is the
network owner. To enrol any device, you plug it into the laptop with a USB-C cable and the
Electron app writes the network credentials over USB.

Why this is the right answer here:
- **Zero RF attack surface during enrolment.** There is no over-the-air window for a
  nearby attacker to race or MITM. Most provisioning vulnerabilities live in that window.
- The authorisation gesture — plugging in a cable — is unambiguous, requires physical
  access, and needs no UI on the device being enrolled (important for device A, which has
  no screen or buttons).
- It's less code than any over-the-air scheme.
- Device A is provisioned on the bench before it goes in the car; a type-C display is
  provisioned when you first set it up. Neither needs field re-enrolment often.

The flow:

```
1. New device boots unprovisioned, enumerates as USB CDC.
2. Electron app reads device_id + public key, shows the user: "Enrol <device_id>, type C?"
3. User confirms in the app.
4. App writes: network_id, group_key (for rt AEAD), owner_pubkey, role, and a
   membership certificate = Sign(owner_privkey, device_pubkey || role || network_id || not_after).
5. Device stores these in encrypted NVS and reboots provisioned.
```

**If you later want over-the-air enrolment** (you probably will, for convenience), the
fallback should be: a physical button held on the joining device puts it in a 60-second
pairing window; ECDH over ESP-NOW; and the resulting short authentication string (6 digits
derived from the shared secret) must be **compared and confirmed on both the Electron app
and the device** — on a type-C display you can show the digits, and for device A you'd need
a button-press confirm. This is the SAS/numeric-comparison pattern from Bluetooth pairing,
and it is what actually defeats an active MITM. Espressif's `espressif/esp-now` component
implements ECDH + AES128-CCM provisioning and is worth reading as a starting point — but
note its default flow trusts whoever is in the pairing window, which is exactly the gap the
numeric comparison closes.

## Cryptography on the wire

### The group key's insider limitation — stated, not papered over

**Any device holding the `rt` group key can forge a valid broadcast.** AEAD gives integrity
against *outsiders*; it says nothing about which insider sent a packet. So a compromised
display can fabricate believable gauge data and send it directly to another display, and
signed grants enforced by device A cannot prevent it — A is not in the path.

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
- Key: the **group key**, distributed at provisioning, rotated on membership change.
- **Nonce = `src (1 B) || epoch (2 B) || counter (4 B) || zeros (5 B)`**, with epoch and
  counter **transmitted** in the NetHeader and authenticated as AAD. Never random, never
  reused. See [`14-wire-format.md`](14-wire-format.md), which is normative — an implicit
  counter cannot be reconstructed on a lossy broadcast link.
- Receivers keep a **replay window** (a sliding 64-bit bitmap of recent seqs per sender)
  and drop anything old or already-seen.
- 16 B tag on a 144 B frame is 11% overhead. Acceptable.

### Control unicast (`ctl`)

- Per-peer session key from ECDH between the two devices' long-term keys, plus ephemerals,
  established on first contact and cached. Forward secrecy is cheap here.
- Same AEAD, per-session nonce counters.
- Optionally *also* enable ESP-NOW's native LMK encryption for this traffic. Belt and
  braces, and it's a config flag.

### Membership and revocation

Every device presents its membership certificate on first contact; peers verify it against
the owner's public key. A short `not_after` (say 1 year) plus a revocation list pushed over
`ctl` gives you a way to kick out a lost device. Without this, "revocation" means
re-provisioning every device by hand.

## Phase 2: authorising an ECU flash

This is the one place where a security failure has physical consequences, so it gets its
own rules:

1. **The ECU image must be signed by the owner key**, end to end, laptop → device A.
   Device A verifies the signature itself. It does not trust "device B told me to".
2. **A physical write-enable on device A** (jumper/button) that firmware cannot override.
   Read-only is the power-on default, always.
3. **Interlocks**: refuse a programming session unless vehicle speed is 0 and battery
   voltage is above a threshold (a flash that browns out mid-write is how ECUs die).
4. **Archive before write**: device A reads back and uploads the existing image, and the
   laptop confirms it stored it, *before* the first erase command goes out.
5. **Explicit confirmation on the laptop** naming the target ECU and image hash. No
   one-click flashing.
6. **Replay protection on the command itself** — a signed flash authorisation includes a
   nonce from device A and an expiry, so a captured one cannot be replayed later.

## Checklist

- [ ] Secure Boot v2 + flash encryption enabled on production units
- [ ] Per-device keypair, generated on device, never transmitted
- [ ] No shared secret compiled into firmware
- [ ] Group key rotated on membership change
- [ ] AEAD nonces are counters, persisted across reboot, never reused
- [ ] Replay window on every receiver
- [ ] Membership certificates with expiry + a revocation path
- [ ] Physical write-enable gates all CAN TX
- [ ] ECU images verified by signature on device A, not on the host
- [ ] Threat model documented and reviewed once real hardware exists
