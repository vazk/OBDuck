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
| Destroying an endpoint | Detaches it from the network |

`undeliverable_count()` counts frames that reached `pump()` with nobody to receive them —
useful when a test expects silence and wants to prove the frame was actually sent.

## Not in here

No packet loss injection, no latency model, no reordering, no duplication. Those belong to
whoever writes a test that actually needs them, measured against
[`../../../rollout/PROTOCOL-BENCH.md`](../../../rollout/PROTOCOL-BENCH.md) numbers rather
than invented here.
