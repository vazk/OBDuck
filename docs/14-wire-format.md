# Canonical wire format

**This document is normative.** Where it disagrees with any other document, this one wins. Nothing in
the transport should be implemented before this is agreed, and every field below must be
covered by a committed test vector.

It exists because the earlier sketches were internally inconsistent in ways that would have
shipped: a header labelled 16 bytes whose fields summed to 14, a nonce specified as
`src (2 B) || counter (10 B)` when `src` is one byte and no counter was ever transmitted,
and a 16-bit schema identifier presented as sufficient when it isn't.

## Conventions

- **All integers are little-endian.** ESP32, x86 and ARM are all LE; no byte swapping anywhere.
- **Floats are IEEE-754 `binary32`, little-endian.** NaN is the "no value" sentinel for a
  present slot whose acquisition failed. Implementations must not assume `-ffast-math`.
- Offsets are byte offsets from the start of the named structure.
- Reserved fields are zero on transmit and **ignored** on receive.
- `u8`/`u16`/`u32`/`u48` denote unsigned integers of that width.

## Frame anatomy

```
+---------------------+------------------------------+-----------+
| NetHeader  11 B     | ciphertext                   | tag 16 B  |
| cleartext, = AAD    | plane header + payload       | Poly1305  |
+---------------------+------------------------------+-----------+
```

The NetHeader travels in the clear because receivers filter on it before doing any crypto.
It is **fully covered as AEAD associated data**, so it is authenticated but not encrypted.
Everything after it is encrypted.

### NetHeader (12 bytes, cleartext, authenticated)

| Off | Size | Field | Notes |
|---|---|---|---|
| 0 | u8 | `magic` | `0xA7` — **frozen forever** |
| 1 | u8 | `major` | protocol major — **frozen forever** |
| 2 | u8 | `minor` | protocol minor |
| 3 | u8 | `dst` | logical address; `0x00` = broadcast |
| 4 | u8 | `src` | logical address of sender |
| 5 | u8 | `plane` | `0x01` = RT, `0x02` = CTL |
| 6 | u16 | `epoch` | sender's boot/key epoch |
| 8 | u32 | `counter` | monotonic per `(src, epoch)` |

### Bytes 0–2 are a permanently stable bootstrap prefix

An earlier draft put only the *minor* version in the clear header and said the major was
"negotiated at join". **That is circular**: two devices whose majors are incompatible would
have to parse a join exchange whose format may be exactly what differs between them.

So `magic`, `major` and `minor` occupy fixed offsets and **their meaning never changes across
any protocol version, ever.** A receiver reads three bytes, and:

- `magic` wrong → not ours, drop silently.
- `major` differs → **incompatible.** Report which versions, refuse, parse nothing further.
  No handshake is attempted, because no handshake format can be assumed.
- `major` matches → the rest of this specification applies for that major.

Everything else in the frame, including the handshake, may change freely between majors.

### Nonce construction

```
nonce[12] = src (1 B) || epoch (2 B) || counter (4 B) || 0x00 × 5
```

ChaCha20-Poly1305 with a 12-byte nonce. Uniqueness — which is the only property that
matters — holds because `(src, epoch, counter)` never repeats:

- **`counter`** increments on every frame sent by this device in this epoch. Never resets
  within an epoch.
- **`epoch`** is persisted in NVS and incremented **before** the first transmission after
  every boot, and again whenever `counter` would exceed `0xFFFF0000`. Persisting it *before*
  first transmit is what makes a crash-and-reboot safe.
- When `epoch` itself would wrap, the device **must not wrap**. It stops and demands a
  re-key. At ~1000 vehicle starts per year, 65536 epochs is ~65 years; counter exhaustion at
  60 Hz is ~2.3 years. Neither is a practical limit, but the failure must be explicit.

**The counter is transmitted, not implied.** The earlier design would have required
receivers to reconstruct an implicit counter, which cannot be done on a lossy broadcast link
— a receiver that misses frames loses sync and every subsequent frame fails authentication.

**Replay protection:** receivers keep, per `src`, the highest `(epoch, counter)` seen plus a
64-bit sliding bitmap below it. Lower epoch → reject. Same epoch, counter already seen or
below the window → reject.

## RT plane

Encrypted body of an `rt` frame:

| Off | Size | Field | Notes |
|---|---|---|---|
| 0 | u8 | `dict_id` | session-bound dictionary identifier — see below |
| 1 | u8 | `topic_id` | |
| 2 | u48 | `t_us` | monotonic microseconds since sender boot |
| 8 | u8 | `n_groups` | number of acquisition groups that follow |

Then `n_groups` × acquisition group:

| Off | Size | Field | Notes |
|---|---|---|---|
| 0 | u16 | `age_ms` | age of this group's samples relative to `t_us`; `0xFFFF` = stale/unknown |
| 2 | u32 | `present` | bitmap of which of the topic's 32 slots are in this group |
| 6 | — | `f32[popcount(present)]` | values in ascending slot order |

A 32-signal, single-group frame: 12 + 9 + 6 + 128 + 16 = **171 bytes**. Three groups:
**183 bytes**. Both inside the 250-byte ESP-NOW v1 broadcast budget.

### Why acquisition groups

A single topic-level timestamp is wrong whenever signals in the frame were acquired at
different times — which is *always*, once polled OBD PIDs are involved. A 15-PID poll cycle
at 20 Hz means a given signal can be 750 ms older than the frame carrying it. Stamping them
all with `t_us` would silently misalign lambda against RPM in exactly the analysis phase 3
exists to do.

So signals are grouped by acquisition event, and each group carries its own age. Costs
6 bytes per group.

**This also fixes freshness.** "No frame in 500 ms → no data" is insufficient: frames can
keep flowing while one signal goes stale because its PID stopped responding. Freshness is
evaluated **per group**, and a widget renders stale when its own group's `age_ms` exceeds
the signal's declared `max_age_ms` — not when the frame stops.

### Why `dict_id` and not a 16-bit hash

A 16-bit hash collides. Over a project's lifetime of schema changes the probability is not
negligible, and the consequence is a dictionary change that fails to trigger a re-handshake
— producing exactly the silent misinterpretation invariant 1 forbids. "Tripwire, not proof"
does not rescue it: a tripwire that fails to trip is the whole problem.

Two fixes. The obvious one is a 64-bit identifier in every frame; 8 bytes is affordable.
**The better one, and what this spec adopts:**

- The dictionary's true identity is the **full SHA-256 of its canonical serialization.**
- At join, device A assigns a **1-byte `dict_id`**, unique within `(src, epoch)`, and binds
  it to that full hash in the authenticated `JoinAccept`.
- RT frames carry only `dict_id`. **There is no collision risk at all** — A assigns the
  values and guarantees uniqueness, rather than hoping a truncated hash doesn't clash.
- A receiver seeing an unknown `dict_id` refuses to render and re-handshakes.
- `dict_id` is never reused within an epoch. Exhausting 256 dictionary changes in one epoch
  forces an epoch bump, which is free.

One byte instead of eight, and the collision is eliminated rather than made improbable.

**The full hash travels everywhere it is cheap:** the join handshake, the `ctl` dictionary
push, and every run log header.

### Time

`t_us` is **monotonic microseconds since sender boot, 48 bits** — 8.9 years of uptime. The
earlier `u32` microsecond field wrapped after **71 minutes**, which a track day or a road
trip exceeds routinely.

Wall-clock mapping is not in the hot path. `(epoch, boot_utc)` is published on `ctl` and
stored in each run header; consumers convert. Device A's RTC supplies `boot_utc`.

## CTL plane

Encrypted body of a `ctl` frame:

| Off | Size | Field | Notes |
|---|---|---|---|
| 0 | u16 | `stream_id` | |
| 2 | u32 | `frag_index` | |
| 6 | u32 | `frag_total` | |
| 10 | u8 | `flags` | `OPEN`/`DATA`/`ACK`/`NACK`/`CLOSE`/`CRITICAL` |
| 11 | — | payload | |

**No per-fragment CRC32.** The earlier design carried one; the Poly1305 tag already
authenticates every byte of the fragment, and a CRC adds nothing an attacker can't
recompute. The whole-object **SHA-256** in the `OPEN` message stays — it serves a different
purpose, verifying reassembly and giving the object a content identity.

### `ctl` terminates. It does not retry forever.

The earlier phrasing — *"`ctl` never gives up"* — was wrong, and dangerously so during an
ECU programming session. The correct rule:

> **A `ctl` stream either completes and verifies, or fails explicitly with a reason.**

- Bounded retransmissions per fragment, bounded total attempts, bounded wall-clock deadline.
- On exhaustion: `CLOSE` with a failure code, surfaced to the operator. Never silent, never
  infinite.
- Resume-from-offset remains, but resuming is an operator-visible decision for anything that
  writes to a vehicle, not an automatic reflex.

## Is there a standard we should use instead?

Partly yes, and the part that matters most is the part I was most likely to get wrong.

| Layer | Verdict |
|---|---|
| **Handshake + pairwise secure channel** | **Adopt [Noise Protocol Framework](https://noiseprotocol.org/) (`Noise_XX` or `Noise_IK`).** `noise-c` is a portable MIT-licensed implementation. |
| Control messages | Keep nanopb. Already standard. |
| Byte-stream framing | Keep COBS. Already standard. |
| Bulk transfer / OTA | Consider `espressif/esp-now`'s OTA transport before writing ARQ. |
| RT telemetry frame | No standard fits. Hand-rolled, specified above. |
| Vehicle signal definitions | **Adopt DBC** — see `06`/D-021. |
| CoAP block-wise, QUIC | Rejected. Impedance mismatch costs more than it saves. |

### Exactly how much of Noise we use

**Noise handshake only. We do not use Noise transport messages.** An earlier draft said both,
which would have meant two AEAD layers managing the same nonces — incoherent, and it would
have made the claim "Noise solves nonce management" false while we continued to manage those
nonces ourselves.

```
Noise_XX / Noise_IK handshake   ->  authenticated, forward-secret key agreement
                                ->  Split() exports two session keys
                                        |
                                        v
        those keys feed THE SAME transport construction specified above
        (ChaCha20-Poly1305, explicit epoch + counter in the NetHeader)
```

So there is **one** transport construction in the system. `rt` uses it with the group key;
`ctl` uses it with Noise-derived per-session keys. One nonce rule, one replay window, one set
of test vectors.

**Why not Noise transport mode:** its nonce is an implicit per-message counter that assumes
in-order delivery. Over a lossy datagram link a dropped `ctl` fragment desynchronises it —
the identical failure that made our own implicit counter wrong. **WireGuard, which is built
on `Noise_IK`, does exactly what we are doing here**: it uses the Noise handshake and then
carries an explicit 64-bit counter in every data packet. This is the established pattern for
Noise over datagrams, not a deviation from it.

**What Noise still buys us**, and it is the part most likely to be got wrong by hand: proof
of possession of the certified private key, transcript binding, forward secrecy, correct
key separation between directions, and a formally analysed handshake instead of one
assembled from primitives.

The group-keyed `rt` broadcast sits outside Noise's model entirely — Noise is pairwise. Its
insider limitation is documented rather than papered over; see
[`05-security.md`](05-security.md).

## Test vectors are part of the specification

`schema/testvectors/` ships, and CI enforces, at minimum:

1. **Nonce construction** — `(src, epoch, counter)` → 12-byte nonce, including epoch
   rollover and counter-exhaustion cases.
2. **AEAD** — fixed key, nonce, AAD and plaintext → exact expected ciphertext and tag.
3. **RT encode/decode** — a multi-group frame with sparse `present` bitmaps, byte-exact.
4. **Endianness and float** — a frame containing `+0.0`, `-0.0`, NaN, ±Inf, denormals, and
   values near `f32` precision boundaries.
5. **48-bit time** — values across the 32-bit boundary, proving the old wrap is gone.
6. **Replay window** — ordered, reordered, duplicate, and stale-epoch sequences with
   expected accept/reject verdicts.

**The C and TypeScript implementations must both pass the same vectors.** That is the only
thing that reliably keeps firmware and the Electron app from drifting apart — more reliable
than shared codegen, which guarantees the same *structure* but not the same *interpretation*.
