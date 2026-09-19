# Wire protocol and serialization

> ⚠️ **HISTORICAL for the wire format.** [`14-wire-format.md`](../14-wire-format.md) is
> normative and corrects real defects in the sketch below — a header whose fields did not
> sum to its stated size, a nonce that named a 2-byte `src` and an untransmitted counter,
> and a 32-bit microsecond timestamp that wraps after 71 minutes. The *serialization*
> reasoning here still holds; the byte layouts do not.


## The core decision: two encodings, one schema

You asked whether to reuse protobuf or write something lighter. The honest answer is
**both, split by plane** — and critically, **from one source file** so they can't drift.

```
schema/signals.yaml  ──> tools/gen_schema.py ──┬─> sigdict_generated.h   (C, device A/C)
                                               ├─> signals.ts            (TS, Electron)
                                               └─> signals.proto         (for ctl messages)
schema/control.proto ──> nanopb_generator     ──> control.pb.c/h         (C)
                     └─> ts-proto             ──> control.ts             (TS)
```

### Control plane → **nanopb (protobuf)**

Use it. This is exactly what protobuf is for: rare, structured, evolving messages where
size doesn't matter and forwards/backwards compatibility does. nanopb is static-allocation,
has no malloc dependency, is an ESP component registry package, and gives you a TypeScript
decoder in the Electron app for free from the same `.proto`.

Do not hand-roll this. You will spend your protocol-design budget in the wrong place.

### Real-time plane → **generated fixed-layout frame**

Protobuf would *work* here — 40 signals as `fixed32` costs ~6 B/signal vs 4 B packed, so
about 12 kB/s vs 8 kB/s at 50 Hz. The bandwidth difference is not the argument. The
arguments are:

1. **It fits in one ESP-NOW v1 packet.** 250 B is the hard budget for broadcast
   interoperability. A packed frame gets ~55 float32 signals into it; protobuf gets ~38.
   Going over means fragmenting your *lossy* stream, which means partial frames, which
   means reassembly state in the hot path. Avoid.
2. **Decode cost on the display.** The type-C device is redrawing gauges; you want signal
   extraction to be a memcpy and an index, not a tag-parsing loop, 60 times a second.
3. **"Latest wins" is a slot table, not a message.** The natural representation is a fixed
   array of slots with a presence bitmap — which protobuf cannot express, so you'd be
   rebuilding that structure after decoding anyway.

The frame, in full:

```c
// All little-endian. Total <= 250 bytes for ESP-NOW v1 broadcast compatibility.
typedef struct __attribute__((packed)) {
    uint8_t  magic;         // 0xA7
    uint8_t  version;       // protocol version
    uint16_t schema_hash;   // low 16 bits of the signal-dictionary hash
    uint8_t  topic_id;
    uint8_t  n_slots;       // number of value words that follow
    uint16_t seq;           // per-topic, wraps; gap = loss (diagnostic only)
    uint32_t t_us;          // device A timestamp, microseconds, wrapping
    uint32_t present;       // bitmap: which of the topic's 32 slots are valid
    // float32 values[n_slots];  // packed, in slot order, only present slots
} RtFrameHeader;            // 16 bytes of header
```

16 B header + 4 B/signal. A 32-signal topic is 144 B. Comfortable.

**The schema hash is the whole trick.** The names, units, scaling and slot order live in
the signal dictionary, which is sent once over `ctl` (or baked into firmware and merely
*verified* by hash). A display that sees an unknown `schema_hash` requests the dictionary
over `ctl`, or refuses to render — it never guesses. This is what lets you add signals
without a flag-day firmware update across four device types.

```yaml
# schema/signals.yaml  (excerpt)
topics:
  - id: 1
    name: ENGINE_FAST
    default_hz: 50
    signals:
      - {slot: 0, name: rpm,          unit: rpm,   type: f32, min: 0,    max: 9000}
      - {slot: 1, name: tps,          unit: "%",   type: f32, min: 0,    max: 100}
      - {slot: 2, name: map_kpa,      unit: kPa,   type: f32, min: 0,    max: 300}
      - {slot: 3, name: lambda,       unit: "",    type: f32, min: 0.6,  max: 1.4}
  - id: 2
    name: ENGINE_SLOW
    default_hz: 5
    signals:
      - {slot: 0, name: coolant_c,    unit: "°C",  type: f32, min: -40,  max: 150}
      - {slot: 1, name: intake_c,     unit: "°C",  type: f32, min: -40,  max: 150}
      - {slot: 2, name: batt_v,       unit: V,     type: f32, min: 0,    max: 18}
```

Everything else — gauge layout, colours, which signal drives which needle, image
assets — is control-plane protobuf.

## Framing

| Link | Framing | Rationale |
|---|---|---|
| ESP-NOW | none needed | Already packetised, already CRC'd by 802.11 |
| USB CDC | **COBS** + CRC-16 | Byte-stuffing gives unambiguous resync after noise |
| USB CDC | COBS + CRC-16 | CDC is a byte stream, not a packet stream |

COBS (Consistent Overhead Byte Stuffing) rather than SLIP or length-prefixing: it
guarantees a 0x00 byte appears only as the frame delimiter, costs ≤ 1 byte per 254, and
recovery after a glitch is "scan to the next zero". For a chain that might get a
connector wiggle mid-drive, that property is worth more than the few bytes.

## Reliable transport (`ctl`)

You need a small ARQ layer because ESP-NOW gives you a link-layer ACK ("did the peer's
radio hear it") but no retransmission, no ordering, and no fragmentation.

Minimum viable design:

```
ctl frame:  [ stream_id | frag_index | frag_total | flags | crc32 | payload ]
```

- **Stream-oriented**, not message-oriented: an object (image, firmware) is a stream with
  an id, a total length and a whole-object SHA-256 sent in the opening message.
- **Sliding window** of N unacked fragments (N=8 is plenty; ESP-NOW round-trips in
  single-digit ms). Cumulative ACK + selective NACK bitmap.
- **Resume from offset**: the receiver reports the highest contiguous offset it has; the
  sender restarts there. Essential — a 400 KB image over a flaky link *will* be
  interrupted, and restarting from zero every time is infuriating.
- **Backpressure**: `ctl` never starves `rt`. Give `rt` a higher task priority and cap
  `ctl` to a fixed fragments-per-second budget. A firmware upload must not make the
  tachometer stutter.
- **Whole-object verification**: SHA-256 over the reassembled object, checked before it is
  used for anything. For phase 2 ECU images, a signature, not just a hash (see `05-security.md`).

Reference to read before writing this: Espressif's `espressif/esp-now` component already
implements multi-device OTA over ESP-NOW with fragmentation and retry. Even if you don't
adopt it wholesale, its framing and windowing are a sound model.

## Sizing reality check

| Payload | Size | Over ESP-NOW (~400 kbit/s effective) | Over on-demand Wi-Fi |
|---|---|---|---|
| One RT frame, 32 signals | 144 B | 3 ms | 0.7 ms |
| RT stream at 50 Hz | 7.2 kB/s | 14% duty | 3% duty |
| Signal dictionary | ~2 KB | 40 ms | 8 ms |
| Gauge layout + theme | ~20 KB | 0.4 s | 80 ms |
| Background image, JPEG | ~60 KB | 1.2 s | 0.25 s |
| Background image, raw RGB565 | 434 KB | 9 s | 1.8 s |
| ECU image (phase 2) | 2–8 MB | 40–160 s | — |

Conclusions: **send images compressed** (LVGL 9 decodes JPEG/PNG; a 466×466 photographic
background is ~40–80 KB as JPEG vs 434 KB raw) and **cache them in the display's flash by
content hash** so a reboot doesn't re-download. And for multi-megabyte ECU images in phase
2, seriously consider having device A and device B raise a temporary **Wi-Fi link
(SoftAP + TCP)** instead of pushing it through ESP-NOW — you'd go from minutes to seconds,
and the reliability story is one you don't have to write yourself.

That is a real architectural fork worth deciding now: *is ESP-NOW the only radio path, or
is it the always-on path with an on-demand Wi-Fi path for bulk?* Designing `link_wifi_tcp`
as a fourth link implementation costs little if the abstraction is right from day one.
