# `link` — the link-layer interface

One interface, several implementations. `Link` moves opaque bytes between two 6-byte
addresses and knows nothing else: no planes, no epochs, no nonces, no slots, no AEAD, no
protobuf. Anything that reads a payload belongs above this layer.

That boundary is [`../../../PROJECT.md`](../../../PROJECT.md) invariant 9 — *nothing above
the `link` layer knows which link it's running on* — which is what lets the transport,
secure and manager layers be unit-tested on a laptop. See
[`../../../docs/12-system-overview.md`](../../../docs/12-system-overview.md) § 3.

## What it defines

| | |
|---|---|
| `LINK_MAX_PAYLOAD_BYTES` | 250. ESP-NOW's v1 payload cap, and therefore every link's cap |
| `Address` | 6 bytes, because ESP-NOW addresses are Wi-Fi MACs. A **logical** address is a different thing and lives above this layer |
| `Status` | `OK`, `NOT_STARTED`, `PAYLOAD_TOO_LARGE`, `QUEUE_FULL`, `UNKNOWN_PEER`, `INVALID_ARGUMENT` |
| `Frame` | Fixed storage, no allocation, usable from a driver callback |
| `ReceiveHandler` | A function pointer plus an opaque context, not `std::function`, which may allocate |
| `LaneQueues` | Received frames waiting for the task that owns the radio, in up to 4 lanes with their own depths (24 frames in all). A full lane either drops its oldest frame or refuses the newcomer. Which lane a frame goes in is a `Classifier` from the layer above, so this layer still reads no payload (D-080) |

`Status::OK` from `send()` means the link accepted the frame. It is not a delivery
guarantee: `rt` is lossy by design and no link implementation retransmits on its own
(invariant 3).

`frames_in_flight()` says how many accepted frames the driver has not yet reported sent, and
`forget_frame_in_flight()` gives one up whose report never came. The ctl transport sends its
next frame only when none is in flight (D-109). A link whose driver reports nothing keeps the
defaults, 0 and nothing, and is never busy.

## Implementations

[`link_loopback`](../link_loopback) exists today. `link_espnow` and `link_usb` do not, and
neither is W0 work.
