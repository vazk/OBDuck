# `link_loopback` — the in-memory link for host tests

A `LoopbackNetwork` holds any number of `LoopbackLink` endpoints. Sending queues a frame;
nothing is delivered until `pump()` is called. That explicitness is the point: a host test
decides when frames cross the wire, so an assertion never races a background task and a
failure is always reproducible.

```cpp
LoopbackNetwork network;
LoopbackLink hub(network, HUB_ADDRESS);
LoopbackLink gauge(network, GAUGE_ADDRESS);

gauge.set_receive_handler(&on_frame, &recorder);
hub.send(obduck::link::ADDRESS_BROADCAST, payload, length);

network.pump();   // one broadcast frame, delivered to every other endpoint
```

## Behaviour worth knowing

| | |
|---|---|
| Broadcast | Delivered to every attached endpoint except the sender. One frame, many deliveries — the `rt` fan-out |
| Unicast to an unattached address | `UNKNOWN_PEER` at `send()`, like an ESP-NOW peer that was never added |
| Payload over 250 bytes, or empty, or null | Rejected at `send()`; nothing is queued |
| Queue | `LOOPBACK_QUEUE_CAPACITY` frames, then `QUEUE_FULL`. A real link has a bounded driver queue and pretending otherwise hides backpressure bugs |
| Sending from inside a receive handler | Lands in the **next** `pump()`. A responder cannot make `pump()` loop forever |
| Send completion | A sent frame is in flight until `pump()` carries it, delivered or lost, as ESP-NOW's send callback reports it. `withhold_send_completion(true)` makes one endpoint's reports never come |
| Destroying an endpoint | Detaches it from the network |
| Faults | Off by default; see *Faults* below |

`undeliverable_count()` counts frames that reached `pump()` with nobody to receive them —
useful when a test expects silence and wants to prove the frame was actually sent.

## Faults

The protocol bench injects loss, duplication, corruption and reordering on two boards, and
each of those has to be reproducible here first. `set_faults()` takes a `FaultConfig`: a seed
and a rate per fault in parts per million.

| Fault | Applies | Effect |
|---|---|---|
| reorder | per frame, on the medium | the frame swaps places with the one queued after it, so every receiver sees the same order |
| loss | per delivery | each receiver of a broadcast loses it independently, as separate radios do |
| corrupt | per delivery | one byte of that receiver's copy is XORed with a nonzero mask; other receivers get the bytes as sent |
| duplicate | per delivery | that receiver is handed the frame twice in a row |

The faults are deterministic: the same seed and the same sends give the same faults on every
run and every platform. The generator is splitmix64 rather than `std::mt19937` with a
`std::` distribution, because the standard fixes the engine but not the distributions. Each
fault draws from its own stream, and every stream is drawn for every opportunity whether or
not its fault is enabled, so adding one fault to a scenario changes nothing about the others.
`set_faults()` restarts the streams, so setting the same configuration twice replays the same
faults. `fault_counters()` says what was injected; `clear_faults()` returns to a perfect
medium, which is the default.

`radio_session_test` drives every one of these faults through the real session and checks
that each fails closed.

## Not in here

No latency model. Delivery happens at `pump()`, so a test decides when, and a timing number
from a laptop would mean nothing about a radio anyway; the bench measures time on the boards.
