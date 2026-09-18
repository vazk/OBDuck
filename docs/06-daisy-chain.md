# Type-C daisy chain: transport and role autodiscovery

## First, the question worth asking

You asked how to wire the chain. The prior question is **whether to wire it at all.**

Since `rt` telemetry is an ESP-NOW **broadcast**, every type-C display can simply listen.
Adding a sixth display costs device A literally nothing — no extra peer, no extra packet,
no extra CPU. The wireless-only design has no connectors, no cables behind a dash, no
chain-position logic, and no head-node single point of failure.

The chain earns its place if — and only if — one of these is true:

- You need **more than ~17 devices**, or want to avoid the ESP-NOW peer ceiling entirely.
- You need **deterministic latency/jitter** that 2.4 GHz in a metal box can't promise.
- You want a **wired fallback** when RF is congested (track days, car meets, dyno rooms).
- Displays are **mechanically ganged anyway** (a cluster pod) so one cable serves both
  power and data, and you want a single USB-C feeding the stack.

That last one is probably your real motivation, and it's a good one. **Recommendation:
build both.** The chain is a `link_wire` implementation behind the same `LinkOps` vtable
as `link_espnow`; a type-C display uses whichever is present. That's maybe 400 extra lines
and it makes the chain optional rather than load-bearing.

## Transport options, honestly compared

| Option | Wires | Rate | Extra HW | Multi-drop | Verdict |
|---|---|---|---|---|---|
| **UART chain** | 3 (TX, RX, GND) | 2–5 Mbit/s | none | no (point-to-point hops) | ✅ **Recommended** |
| **CAN/TWAI** | 2 + GND | 1 Mbit/s | transceiver per node (~$0.50) | yes | Good, but burns the only TWAI |
| **RS-485** | 2 + GND | 10 Mbit/s | transceiver per node | yes (half-duplex) | Good for long/noisy runs |
| **I2C** | 2 + GND | 0.4–1 Mbit/s | none | yes | ❌ Not over cables |
| **SPI** | 4–5 | 40 Mbit/s | none | needs CS per node | ❌ Awkward to chain |
| **USB** | — | 12 Mbit/s | — | — | ❌ One OTG port, device *or* host |

### Why UART wins for this

- **Zero additional hardware**, which was your constraint. ESP32-S3 has 3 UARTs; native
  USB Serial/JTAG handles the console, so UART1 and UART2 are both free — exactly the two
  you need (in and out).
- 2 Mbit/s over a short shielded cable is routine; you need ~80 kbit/s. Enormous margin.
- Point-to-point links mean **no addressing, no arbitration, no bus contention** — and the
  hop structure is what gives you free position numbering (below).
- It degrades gracefully: unplug the third display and the first two keep working.

### Why not I2C

I2C was designed for chips on one board. Over cables you get capacitance, ringing, no
noise immunity, and a bus that latches up when one device holds SDA low. Multi-master is
painful. In an automotive electrical environment this will fail intermittently, which is
the worst way for anything to fail. Don't.

### Why CAN is the respectable runner-up

If you're willing to spend a transceiver per node, CAN gives you a genuine multi-drop bus:
no chain topology at all, any display plugs into any point, differential signalling with
real noise immunity, and built-in arbitration. The cost is that it consumes the S3's only
TWAI controller (fine on a display, which has no other CAN use) and adds a part. If you
ever find the UART chain fighting electrical noise, this is the escalation path.

## Physical link

A 5-pin connector per display, two connectors per display (upstream / downstream):

```
  1  GND
  2  VBUS (5 V, from the head's USB-C, current-limited per hop)
  3  DATA_DOWN   head->tail   (upstream device's TX -> downstream's RX)
  4  DATA_UP     tail->head   (downstream's TX -> upstream's RX)
  5  PRESENCE    driven by the upstream device
```

JST-GH or a small locking connector — not a header, this lives in a vibrating car.
Twisted pair for DATA_DOWN/GND if runs exceed ~30 cm.

**Power warning:** a single USB-C port gives you 5 V at 0.5–3 A depending on negotiation.
Each AMOLED display at full brightness can pull several hundred mA. Four displays from one
USB-C is plausible but tight — budget it, size the wire, and consider injecting power at
the tail for longer chains. This is a more likely failure than anything protocol-related.

## Role autodiscovery

Your instinct — "devices get roles from how they're wired" — is right, and there's a clean
deterministic way to do it. Three mechanisms, layered:

### 1. Am I the head? — the PRESENCE pin

Each device reads its **upstream** PRESENCE pin at boot, with an internal pull-down.
An upstream device drives its downstream PRESENCE pin high.

```
no upstream presence  ->  I am the HEAD  ->  enable radio, become the chain's source
upstream presence     ->  I am a RELAY   ->  radio off, data comes from the wire
```

This is deterministic, instant, and needs no timing assumptions. Prefer it over:

- **USB VBUS sense** — works (head is the one plugged into USB-C), but breaks the moment
  you power the stack from a car USB socket at the tail, or bench-power a middle unit.
  Use it as a *secondary hint*, not the decider.
- **"Listen for silence on UART_IN for 250 ms"** — tempting and wrong: on cold power-up all
  devices boot simultaneously, so silence proves nothing. It only works as a fallback after
  a settling delay, and it's racy. Keep it as a last resort when PRESENCE is unavailable.

### 2. What's my position? — the enumeration token

Classic and robust. The head starts it; each hop increments.

```
HEAD:      index = 0
           send downstream:  ENUMERATE { index: 1, chain_epoch: N }
RELAY k:   receive ENUMERATE { index: i } -> my_index = i
           if downstream PRESENCE:  forward ENUMERATE { index: i+1 }
           else:                    send upstream  ENUM_DONE { total: i+1 }
HEAD:      receives ENUM_DONE -> knows chain length, reports it to device B over ESP-NOW
```

Each device now knows its position for free, with no configuration, no DIP switches and no
NVS state. Re-run enumeration whenever PRESENCE changes (hot-plug) or on a watchdog.

### 3. What do I display? — position-indexed assignment

Position is not the same as purpose. Position 0 showing RPM and position 1 showing boost is
a *policy*, and policy belongs on the control plane:

```
B -> head (ctl):  SetChainLayout { [ {index: 0, layout_id: "tach"},
                                      {index: 1, layout_id: "boost"},
                                      {index: 2, layout_id: "temps"} ] }
```

The head relays it down the wire; each device picks the entry matching its own index and
caches it in NVS. So: **wiring determines identity, the app determines meaning.** Swap two
displays physically and their layouts follow the sockets — which is almost certainly the
behaviour you want in a dash pod.

Give each device a stable `device_id` too, so the app can offer "pin this layout to *this*
display regardless of position" as an override.

## Forwarding discipline

This is where chains usually go wrong. Two classes of traffic, two behaviours:

- **`rt` frames — cut-through, never queue.** Forward as bytes arrive; do not wait for the
  full frame, do not buffer more than one. If the downstream link is busy, **drop**. A
  depth-1 overwrite ring per hop. Stale telemetry is worthless; a queue that builds is a
  latency bug that appears only after ten minutes of driving.
- **`ctl` frames — store, verify CRC, then forward.** These must arrive intact. A relay
  ACKs its upstream only after the downstream hop ACKs, or (simpler and better) treat the
  chain as a dumb pipe and run the ARQ **end to end** between the head and the target
  device, with relays doing pure byte forwarding. End-to-end is much easier to reason
  about; per-hop ARQ is a lot of state for no gain at these distances.

Also: **the UP direction matters.** Relays need to send subscriptions, enumeration
responses, errors and touch events back to the head. Don't design a one-way chain and then
discover you need a return path.

## Failure behaviour to decide now

- A relay reboots mid-drive → downstream displays go dark. Should the head detect the gap
  (PRESENCE drop / heartbeat timeout) and re-enumerate? Yes. How fast? Sub-second.
- A display sees no `rt` frame for N ms → show a clear "no data" state, not a frozen last
  value. **A gauge stuck at the last-known RPM is actively dangerous.** Stale-data timeout
  and a visible degraded state are a safety requirement, not a nicety.
- Chain and radio both present → head prefers the wire, falls back to radio, and says which
  it's using in a status field so you can debug it from the laptop.
