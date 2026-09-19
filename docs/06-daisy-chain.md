# Type-C display network: transport and role autodiscovery

> ⚠️ **HISTORICAL — deferred by D-022.** For v1, **every display runs ESP-NOW** and layouts
> are assigned by stable device ID. A 170-byte RT frame fragments into ~22 classic CAN
> frames, which puts a reassembly state machine in the `rt` hot path for no gain now that
> addressed broadcast has removed the peer ceiling. The POS scheme below also has a real
> bug: **an unpowered intermediate device breaks POS propagation, and everything downstream
> elects itself head.** Retained for when RF testing justifies revisiting a wired fallback.


> **Revised by D-004.** With 2–8 displays distributed around the dash, the wired path is a
> **multi-drop CAN bus**, not a point-to-point UART chain. The original UART analysis is
> kept below because it remains the right answer for a 2–3 display, single-pod build.

## First, the question worth asking

You asked how to wire the chain. The prior question is **whether to wire it at all.**

Since `rt` telemetry is an ESP-NOW **broadcast**, every type-C display can simply listen.
Adding a sixth display costs device A literally nothing — no extra peer, no extra packet,
no extra CPU. The wireless-only design has no connectors and no cables behind a dash.

At **8 displays** the calculus shifts, though, and the wire earns its place:

- You're near the ESP-NOW ceilings (20 peers total, 17 encrypted max, default 7).
- Eight radios all waking for every broadcast, in a metal box, is a lot of RF for data
  that's travelling 40 cm.
- The displays need a power cable run to them regardless. Once you're pulling a cable,
  two more conductors for data are nearly free.

**Build both.** The bus is a `link_wire` implementation behind the same `LinkOps` vtable
as `link_espnow`; a display uses whichever is present, preferring the wire. That keeps the
wired path optional rather than load-bearing, and gives you a clean RF-free fallback.

## Transport options, compared

| Option | Wires | Rate | Extra HW | Multi-drop | Verdict at 8 nodes |
|---|---|---|---|---|---|
| **CAN/TWAI** | 2 + GND | 1 Mbit/s (8 with FD) | TCAN1044V/node (~$0.60) | **yes** | ✅ **Recommended** |
| RS-485 | 2 + GND | 10 Mbit/s | transceiver/node | yes (half-duplex) | ✅ Equivalent alternative |
| UART chain | 3 (TX, RX, GND) | 2–5 Mbit/s | none | no (hops) | 🤔 Right for 2–3 nodes only |
| I2C | 2 + GND | 0.4–1 Mbit/s | none | yes | ❌ Not over cables |
| SPI | 4–5 | 40 Mbit/s | none | needs CS/node | ❌ Awkward to chain |
| USB | — | 12 Mbit/s | — | — | ❌ One OTG port, device *or* host |

### Why CAN wins at this scale

- **No topology.** Any display taps the bus at any point. Adding a ninth is plugging it in.
- **A dead node doesn't break its neighbours.** This is the decisive argument: an 8-deep
  UART chain is an 8-deep single point of failure, and one relay rebooting on a pothole
  takes out every display downstream of it.
- **Differential signalling** with real common-mode rejection, in a cabin full of ignition
  noise, injector drivers and a switching alternator. This is exactly the environment CAN
  was designed for.
- **Arbitration and error handling are in silicon**, not in your forwarding code.
- The displays' internal TWAI controllers are **otherwise completely idle**. You're
  spending a $0.60 transceiver and a peripheral you weren't using.
- 1 Mbit/s classic CAN against your ~80 kbit/s need is 8% bus load. Ample. And your
  message set maps naturally onto CAN IDs = topics, with priority for free.

### Why not a UART chain here

It's the right answer at 2–3 co-located displays: three wires, zero extra hardware, and
the hop structure gives you position numbering for free. At 8 units spread around a dash
it inverts — single-ended signalling over long runs, 8 hops of forwarding logic that can
wedge, and cascading failure. Keep it as the documented option for a minimal build.

### Why not I2C

I2C was designed for chips on one board. Over cables you get capacitance, ringing, no
noise immunity, and a bus that latches up when one device holds SDA low. In an automotive
electrical environment this fails intermittently, which is the worst way to fail. Don't.

## Physical link

Five conductors, bussed except for `POS`:

```
  1  GND
  2  +12V        bussed; local buck at each display
  3  CAN_H       bussed
  4  CAN_L       bussed
  5  POS         daisy-chained: POS_OUT of node k -> POS_IN of node k+1
```

- JST-GH or a small locking connector. Not a pin header — this lives in a vibrating car.
- Twisted pair for CAN_H/CAN_L, and **120 Ω termination at the two physical ends of the
  bus only**. (Opposite of the device A rule, where the vehicle bus is already terminated.)
- **12 V distribution, not 5 V.** Eight displays at ~250 mA each is ~2 A at 5 V, which a
  chained cable and its connectors will not carry gracefully. At 12 V it's ~1 A and the
  voltage drop stops mattering. Each display bucks locally.

## Role autodiscovery

Your instinct — "devices get roles from how they're wired" — is right, and it survives the
move to a bus. The trick is to keep **one daisy-chained wire purely for position
discovery** while all data rides the shared bus.

### 1. Am I the head? — the POS pin

Each display reads `POS_IN` at boot, with an internal pull-down. A display drives its own
`POS_OUT` high once it has claimed a position.

```
POS_IN low at boot, nothing upstream  ->  I am the HEAD  ->  radio on, I source the data
POS_IN driven high                    ->  I am a MEMBER  ->  radio off, data from the bus
```

Deterministic, instant, no timing assumptions. Prefer it over:

- **USB VBUS sense** — works (head is the one on USB-C), but breaks as soon as you power
  the stack from a car socket at the far end, or bench-power a middle unit. Use it as a
  *secondary hint*, never the decider.
- **"Listen for silence on the bus for 250 ms"** — tempting and wrong: on cold power-up
  everything boots at once, so silence proves nothing. Fallback of last resort only.

### 2. What's my position? — the enumeration walk

The POS wire sequences a token that travels over the CAN bus:

```
HEAD:      claim index 0, drive POS_OUT high
           broadcast on the bus:  ENUMERATE { index: 1, epoch: N }
NODE:      on seeing ENUMERATE{index: i} AND my POS_IN just went high:
              claim index i, drive POS_OUT high
              broadcast ENUMERATE { index: i+1, epoch: N }
           (nodes whose POS_IN is still low ignore it — only one node can claim)
LAST NODE: no successor responds within a timeout
HEAD:      timeout -> chain length known, report it to device B
```

Each display learns its position with no configuration, no DIP switches, no NVS state, and
it's robust to nodes booting in any order. Re-run on any `POS_IN` change (hot-plug) or on
a periodic watchdog.

### 3. What do I display? — position-indexed assignment

Position is not purpose. "Slot 0 shows RPM" is *policy*, and policy belongs on the control
plane:

```
B -> head (ctl):  SetLayout { [ {index: 0, layout_id: "tach"},
                                 {index: 1, layout_id: "boost"},
                                 {index: 2, layout_id: "temps"} ] }
```

The head rebroadcasts it on the bus; each display picks the entry matching its own index
and caches it in NVS. So: **wiring determines identity, the app determines meaning.** Swap
two displays physically and their layouts follow the sockets — almost certainly what you
want in a dash pod. Also give each unit a stable `device_id` so the app can offer "pin this
layout to *this* display regardless of position" as an override.

## Bus discipline

Two classes of traffic, two behaviours:

- **`rt` frames — fire and forget.** Broadcast on the bus, no acknowledgement, no
  retransmission. A depth-1 overwrite ring on the transmit side: if the previous frame
  hasn't gone out yet, **replace it**, never queue. Stale telemetry is worthless, and a
  queue that slowly builds is a latency bug that only appears after ten minutes of driving.
  On classic CAN, an 8-byte payload means an RT frame spans several CAN frames — use a
  low (high-priority) ID range so telemetry always wins arbitration.
- **`ctl` frames — end-to-end ARQ**, between the head and the specific target device. Do
  *not* implement per-hop reliability; on a bus there are no hops, and end-to-end is much
  easier to reason about. Use a high (low-priority) ID range so a 60 KB image transfer can
  never delay a tachometer update.

The CAN ID layout is worth designing deliberately, because arbitration priority falls out
of it for free:

```
  0x100–0x1FF   rt broadcast, by topic          (highest priority)
  0x200–0x2FF   enumeration / heartbeat / status
  0x600–0x6FF   ctl, addressed by device index  (lowest priority)
```

## Failure behaviour to decide now

- A display drops off the bus → head detects a missed heartbeat within ~500 ms, reports it
  to device B, and re-enumerates if `POS` changed.
- **A display sees no `rt` frame for N ms → it must show a clear "no data" state, never a
  frozen last value.** A gauge stuck at the last-known RPM is actively dangerous. Stale-data
  timeout and a visible degraded state are a safety requirement, not a nicety.
- Bus and radio both available → prefer the bus, fall back to radio, and expose which one
  is in use as a status field so you can debug it from the laptop.
- Head fails → do any members promote themselves? Simplest answer: no, they fall back to
  ESP-NOW individually. Decide this explicitly rather than discovering it in traffic.
