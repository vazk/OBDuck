# System architecture

> ⚠️ **HISTORICAL — superseded in part.** Current technical state is
> [`12-system-overview.md`](../12-system-overview.md) plus the normative
> [`14-wire-format.md`](../14-wire-format.md). Decisions are in
> [`00-decisions.md`](../00-decisions.md). Retained for the reasoning, not as a specification.


## Device roles

| Type | Role | Radio | Wired I/O | Power |
|---|---|---|---|---|
| **A** — Bridge | CAN/OBD-II interface; sole *publisher* of vehicle telemetry; phase 2 flash executor | ESP-NOW (RX+TX) | CAN (+ 2nd CAN optional) | OBD-II pin 16, 12 V via buck |
| **B** — Host link | USB bridge to the Electron app; issues membership certificates on behalf of the owner key; phase 2 image source. **No CAN hardware.** | ESP-NOW (RX+TX) | USB-C device (CDC / vendor) | USB bus power |
| **C** — Display head | AMOLED gauge; *subscriber*; head-of-chain also relays to downstream C devices | ESP-NOW (RX only, head only) | Chain link in/out | USB-C (head) or chain (downstream) |
| **D** — TPMS (phase 2) | 315/433 MHz receiver, later programmer | ESP-NOW (RX+TX) | SPI to CC1101/SX1276 | TBD |

Key invariant: **there is exactly one publisher of vehicle telemetry (device A)** and
exactly one holder of network authority (device B). Everything else is a consumer. This
keeps the security model and the time base simple.

## Layer stack

```
+-----------------------------------------------------------+
|  app:  gauge UI (C)  |  OBD/UDS engine (A)  |  host proto (B)|
+-----------------------------------------------------------+
|  session:  pub/sub topics, subscriptions, schema dictionary |
+-----------------------------------------------------------+
|  transport:  rt (best-effort, latest-wins)                  |
|              ctl (reliable, fragmented, ACK/NACK, resumable)|
+-----------------------------------------------------------+
|  secure:  AEAD (ChaCha20-Poly1305 / AES-GCM), replay window |
+-----------------------------------------------------------+
|  link:  link_espnow | link_usb | link_loopback (host tests)   |
+-----------------------------------------------------------+
```

The single most important design decision in this project: **the layers above `link` must
not know which link they are running over.** One `link_if_t` vtable, three implementations.
That is what lets a type-C display work identically whether it is hearing ESP-NOW directly
or being fed down a wire, and it is what lets you unit-test the whole stack on a host with
a loopback link.

```c
typedef struct {
    esp_err_t (*send)(const uint8_t* payload, size_t len, LinkAddr dst, uint8_t flags);
    size_t    (*max_payload)(void);
    bool      (*is_reliable)(void);       // USB/UART: yes. ESP-NOW broadcast: no.
    uint32_t  (*link_rtt_us)(void);
} LinkOps;
```

## The two planes

Everything in this system is one of two things, and they have opposite requirements.

### Real-time plane (`rt`) — lossy by design

- Vehicle signals: RPM, TPS, MAP, coolant, lambda, etc.
- 20–60 Hz, tens of signals, a few hundred bytes per frame.
- **Latest value wins.** A dropped frame is replaced 16 ms later by a better one. Never
  retransmit real-time data — a late value is worse than no value.
- ESP-NOW **broadcast** from device A; all subscribers hear the same frame. This is the
  natural fit for your "B and C pull simultaneously, lossy is fine" requirement — there is
  no per-subscriber cost at all, so adding a sixth display costs device A nothing.
- Queue discipline on every hop: **depth-1 ring, overwrite on full.** Never block, never
  buffer stale telemetry.

### Control plane (`ctl`) — reliable, rare, potentially large

- Signal dictionary / schema, gauge layouts, background images, theme.
- Provisioning, key exchange, role assignment, time sync.
- Phase 2: ECU images, calibration maps, flash progress, results.
- **Unicast only.** Sequence numbers, sliding window, selective NACK, CRC32 per fragment,
  resume from offset, whole-object hash check.
- Latency is irrelevant; integrity is everything.

Keeping these physically separate — different frame types, different queues, different
task priorities — is what stops a 400 KB background image transfer from stuttering the
tachometer.

## Publish / subscribe

Device A publishes `topic_id`s. Subscribers register interest over `ctl`; A maintains a
subscription set and only samples/encodes what somebody wants.

```
B -> A  ctl: Subscribe{topics=[ENGINE_FAST, ENGINE_SLOW], rate_hz=60}
C -> A  ctl: Subscribe{topics=[ENGINE_FAST], rate_hz=30}
A -> *  rt:  SignalFrame{schema_hash, seq, t_us, topic=ENGINE_FAST, values[...]}
```

Because `rt` is broadcast, the subscription is really just a hint that lets A decide
*what to sample and how fast*; it is not a delivery filter. Subscribers filter locally.
This is the cheap and robust design: no per-peer state in the hot path.

**The run logger is a permanent local subscriber** (D-024) whose configured signals and
rates participate in this planner exactly like a remote one — that is what reconciles
"device A records runs" with "A stops polling when the last subscriber lapses".

Rate is the max of all subscribers' requests, per topic. When the last subscriber for a
topic goes away (no `SubscribeRenew` within a timeout), A stops polling that PID — which
matters, because on a 500 kbit/s diagnostic bus, request/response PID polling is the
actual bottleneck for how many signals you can sample per second.

## Time

Timestamp CAN frames **at device A, in device A's clock**, at the moment of reception —
not when the laptop receives them. Jitter on the ESP-NOW link is tens of milliseconds and
would otherwise be baked into your logs forever.

Run a simple offset/skew sync over `ctl` (request/response, take the minimum-RTT sample,
like a stripped-down NTP). ±1 ms across the network is easy and more than enough. Every
`rt` frame carries A's microsecond timestamp; consumers translate to their own clock.

## Repository layout

```
esp-obd2-ecosystem/
├── docs/                      # this
├── schema/
│   ├── control.proto          # control-plane messages (nanopb + ts-proto)
│   └── signals.yaml           # signal dictionary -> generates C + TS + .proto
├── firmware/
│   ├── components/
│   │   ├── link_espnow/       # ESP-NOW link impl
│   │   ├── link_wifi_tcp/     # on-demand bulk channel (phase 2)
│   │   ├── link_usb/          # TinyUSB CDC/vendor link impl
│   │   ├── transport/         # rt + ctl, fragmentation, ARQ
│   │   ├── secure/            # identity, provisioning, AEAD, replay
│   │   ├── sigdict/           # generated signal dictionary + RT codec
│   │   ├── obd/               # TWAI/MCP2518FD, ISO-TP, OBD-II PIDs, UDS
│   │   └── ui/                # LVGL gauge widgets, theme, asset cache
│   └── apps/
│       ├── device_a_bridge/
│       ├── device_b_host/
│       ├── device_c_display/
│       └── device_d_tpms/     # phase 2
├── desktop/                   # Electron app
├── hardware/                  # KiCad, BOM, enclosure
└── tools/
    ├── gen_schema.py          # signals.yaml -> C header + TS + .proto
    ├── sim_bus.py             # replay a CAN log into device A over USB
    └── host_tests/            # link/transport unit tests on the host
```

## Build strategy

One ESP-IDF project per app under `firmware/apps/`, all sharing
`firmware/components/` via `EXTRA_COMPONENT_DIRS`. This gives four independently
flashable images while keeping one copy of the protocol code.

Insist on two things early, because retrofitting them is miserable:

1. **The transport and codec layers must build and run on the host** (Linux/macOS), with
   a loopback link, under a normal test runner. Debugging a windowed ARQ protocol through
   a serial console on real hardware is a bad time.
2. **A protocol version + schema hash in every frame**, checked on receipt, with an
   explicit "incompatible, refuse to render" path. You will change the schema.
