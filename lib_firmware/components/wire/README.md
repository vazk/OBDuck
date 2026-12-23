# `wire` — the frozen radio wire format

[`../../../docs/14-wire-format.md`](../../../docs/14-wire-format.md) in code. Every offset,
limit and rule here is normative there; this component implements them and proves it against
[`../../../schema/testvectors/`](../../../schema/testvectors).

```
+---------------------+------------------------------+-----------+
| NetHeader  12 B     | ciphertext                   | tag 16 B  |
| cleartext, = AAD    | plane header + payload       | Poly1305  |
+---------------------+------------------------------+-----------+
```

| Header | | |
|---|---|---|
| `net_header.hpp` | The 12-byte header and the version gate | Vector class 2's headers |
| `nonce.hpp` | `src \|\| epoch \|\| counter \|\| 0x00 × 5`, and the sender's epoch sequence | Vector class 1 |
| `replay.hpp` | Per-sender highest `(epoch, counter)` plus a 64-bit sliding bitmap | Vector class 6 |
| `frame.hpp` | Protect and open one frame | Vector class 2 |
| `rt.hpp` | The RT body — body header, acquisition groups, the 16-slot `present` bitmap | Vector classes 3 to 5; see *The RT body* below |

It depends on [`link`](../link) for `LINK_MAX_PAYLOAD_BYTES` and nothing else. The frame cap
belongs where the tightest link defines it (250 bytes, ESP-NOW v1), and `wire` still does not
know which link is underneath — invariant 9.

**What is not here:** `ctl` fragmentation and object transfer. `frame.hpp` carries an opaque
body; `rt.hpp` is the RT body D-066 selected.

## The RT body

`rt.hpp` is the fixed layout from `14-wire-format.md` (D-066): a 9-byte body header
(`dict_id`, `topic_id`, `t_us` as `u48`, `n_groups`) followed by `n_groups` acquisition
groups, each 4 bytes of header — `age_ms` then `present` — and then one `f32` per present
slot in ascending slot order.

**A topic carries at most 16 slots (D-055), which is why `present` is a `u16`.** The number
is a static-allocation bound, not an encoding limit: it is the compile-time array size that
keeps this path free of `malloc`. Because the field is exactly 16 bits wide there are no
reserved high bits to police and no way to express a slot the receiver cannot hold, so the
narrowing removes a failure mode rather than adding one. Every loop here is bounded by
`MAX_SLOTS_PER_TOPIC` rather than by the width of whatever type holds the bitmap — a bound
that tracked the holding type is exactly how a narrowing leaves a stale 32 behind, and the
consequence of getting it wrong is reading past a group rather than failing to decode.

The two sizes the document states are asserted in `wire_rt_test.cpp` against bytes the
encoder actually produced, through a real `protect_frame()`:

| | |
|---|---|
| One group, 16 signals | 12 + 9 + 4 + 64 + 16 = **105 bytes** |
| Three groups, same 16 signals | 12 + 9 + 3 × 4 + 64 + 16 = **113 bytes** |

`RtGroup::values` is indexed **by slot**, not packed: `values[k]` is slot k and only the
slots set in `present` reach the wire. A packed array would make "which value is this?"
depend on the bitmap, and the failure mode of getting that wrong is a gauge showing the
wrong signal rather than a decode error.

There is no decoded-frame struct. A body may declare up to 255 groups and a struct able to
hold all of them would be kilobytes of static state invented here rather than required by
the specification, so `encode_rt_body()` takes the caller's own array and `RtReader` parses
in place, handing back one group at a time. Nothing allocates.

`RtReader::parse()` validates every declared group before any accessor answers, so a body
that promises more than it carries is `TRUNCATED_GROUP` rather than a group that reads as
empty. Bytes **after** the last declared group are reported by `trailing_bytes()` and not
refused: D-053 says a receiver ignores what it does not understand, and a
backward-compatible addition within major 1 is exactly what lands there.

The layout's vectors are committed, authored from the frozen layout before the bench runs
(D-066): class 3 is [`radio_rt_body_v1.json`](../../../schema/testvectors/radio_rt_body_v1.json),
class 4 [`radio_rt_float_v1.json`](../../../schema/testvectors/radio_rt_float_v1.json) and
class 5 [`radio_rt_time_v1.json`](../../../schema/testvectors/radio_rt_time_v1.json).
`wire_rt_test.cpp` drives all three, and the protocol bench runs the same files on both boards
through tables generated from them at build time (`tools/protocol_bench/gen_vectors.py`).

## Bytes 0–2 are why `net_header.hpp` is a separate header

`magic`, `major` and `minor` sit at fixed offsets and their meaning **never changes across any
protocol version, ever**. An earlier draft negotiated the major at join, which is circular:
two devices whose majors differ would have to parse a join exchange whose format may be
exactly what differs between them.

So `check_version_prefix()` takes a raw pointer and a length, reads three bytes, and reads
nothing else for any outcome:

| | |
|---|---|
| `magic` wrong | `NOT_OURS` — drop silently |
| `major` differs | `INCOMPATIBLE_MAJOR` — report both versions, refuse, **parse nothing further** |
| both match | `OK` — the rest of the specification applies for that major |

`wire_header_test.cpp` passes it a buffer that is *exactly three bytes long*, so any read past
the prefix runs off the end.

**The values are frozen by D-053:** protocol major is **1** and minor is **0**, stated
normatively in `14-wire-format.md`. A differing major is incompatible and the frame is
refused without parsing further; a differing minor — in either direction — is **accepted**,
with unrecognised fields ignored. Refusing on an unknown minor would collapse the two numbers
into one and leave no way to add anything compatibly.

## The epoch rules, and what "must not wrap" means in code

`NonceSequencer` loads the persisted epoch, increments it, and **persists the new value before
it will issue a single nonce**. A crash between the store and the first transmission loses an
epoch, which is free; a crash the other way round reuses one, which is not.

Two failures are terminal, and a halted sequencer issues nothing ever again:

- `EPOCH_EXHAUSTED` — the epoch space is spent. The device stops and demands a re-key rather
  than wrapping, which would reuse `(src, epoch, counter)` triples that already encrypted
  traffic.
- `PERSIST_FAILED` — the epoch could not be made durable, so transmitting risks reusing it
  after a reboot.

`counter_ceiling` is a constructor parameter defaulting to the frozen `0xFFFF0000`. It exists
only because driving the exhaustion path through 4.29 billion nonces is not a test anybody
runs, and a rule with no executable proof is a rule nobody has checked. Product code uses the
default and `wire_nonce_test.cpp` asserts that the default is the frozen value.

## The replay window

Per `src`: the highest `(epoch, counter)` seen plus a 64-bit bitmap where bit *k* records
counter `highest − 1 − k`.

- Lower epoch → reject.
- **Higher epoch → accept** once the frame authenticates, resetting the window to that epoch
  with the bitmap **cleared** (D-054). No bound is placed on how far the epoch may advance
  and no separate re-proof is required first, so the first frame after a Hub power cycle
  carries data. A bound was considered and rejected: the threshold would be chosen without
  field data, and a Gauge left unpowered while the Hub boots daily returns more epochs ahead
  than any sensible bound and would go permanently deaf. Because the bitmap is cleared, a
  counter already seen under the previous epoch is accepted again under the new one.
- Same epoch: already seen, or more than 64 below the highest → reject.
- **A rejected frame never updates the window.** Otherwise a forged high counter pushes the
  window past every legitimate frame still in flight.
- `check()` evaluates without recording; `check_and_update()` records. A frame must not move
  the window until its tag verifies.

`ReplayTable` is indexed directly by the one-byte `src`, so there is no eviction policy, no
"table full" failure mode, and no lookup a flood of forged source addresses can slow down. It
costs a fixed 256 windows of state and allocates nothing.

## Fail closed

Malformed, oversized, replayed and foreign-project inputs all fail without reset, leak or
state corruption, and `wire_frame_test.cpp` tests each: a buffer beyond the link cap is
refused before any crypto; a truncated frame is `TOO_SHORT`; a foreign key is `AUTH_FAILED`
and indistinguishable from tampering, which is correct because a receiver must not act on
either. Flipping **any** of the 12 header bytes, any ciphertext byte, or any tag byte is
refused, and the plaintext buffer is left untouched in every failing case.
