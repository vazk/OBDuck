# `radio_session` — the frozen radio rules as one send path and one receive path

`docs/12-system-overview.md` § 3 draws it as `secure (AEAD)` under `transport`. It assembles
`wire`, `beacon` and `pair_keys` over `link::Link`, and knows nothing about which link is
underneath (invariant 9), so its tests run over `link_loopback`, faults included.

## Transmit

| Call | Plane | Key | Destination |
|---|---|---|---|
| `send_rt()`, `send_rt_body()` | RT `0x01` | project broadcast key | broadcast |
| `send_project_beacon()`, `send_status_beacon()` | beacon `0x03` | project broadcast key | broadcast |
| `send_ctl_frame()` | CTL `0x02` | `ctl(own, peer)` from the edge's pair root | the peer's MAC |

Every frame takes its `(epoch, counter)` from the one `NonceSequencer` the device owns, so the
counter is a single sequence across planes (D-045, D-046). Until that sequencer has persisted
an epoch with `begin_boot()`, every send is refused with `SEQUENCER_REFUSED`: nothing is ever
protected under an epoch that is not durable. A body that does not encode, or a ctl frame to a
peer with no key, is refused before a nonce is taken. Once a nonce is taken it is spent, even
if the link then refuses the frame.

## Receive, in order

1. Bounds, the version gate on bytes 0–2, then the rest of the `NetHeader`. No crypto yet.
2. The key, by plane and source. RT and beacons must be addressed to broadcast and open under
   the broadcast key. CTL must be addressed to this device and come from a peer with a pair
   key; it opens under `ctl(peer, own)`, so a reflected frame does not authenticate.
3. Authentication. Nothing after the header is parsed before the tag verifies.
4. Replay, recorded only now, so a forged frame never moves a window.
5. The body: `RtReader` for RT, the fixed beacon bodies, or the opaque ctl bytes. A
   `ProjectBeacon` naming another project is refused here; the rest of its expectation is the
   receiver's to judge.

Every frame either reaches a `Receiver` upcall, is ignored as an unknown beacon kind (docs/14:
ignored after authentication), or is counted against exactly one `RejectReason`:
`OVERSIZED`, `MALFORMED`, `NOT_OURS`, `INCOMPATIBLE_MAJOR`, `UNKNOWN_PLANE`, `NOT_ADDRESSED`,
`UNKNOWN_SENDER`, `BAD_TAG`, `FOREIGN_PROJECT`, `STALE_EPOCH` and `REPLAY`.

**A foreign project is a bad tag.** Another project's frame fails authentication exactly as a
corrupted one does, and a receiver must not act on either. `FOREIGN_PROJECT` counts a
`ProjectBeacon` that authenticates under this project's key but names another project, and,
only when test equipment installs `set_diagnostic_foreign_key()`, a frame that opens under that
other key. Product firmware never knows another project's key.

## Two replay tables

The counter is one sequence per sender, but the keys are two domains. Every enrolled device
holds the broadcast key, so any of them can forge an RT frame with the Hub's source address and
an epoch far ahead. If that moved the window ctl uses, an insider could deafen the pairwise
channel, which docs/14 relies on being held only by its two endpoints. So frames authenticated
under the broadcast key and frames authenticated under a pair key are tracked in separate
`ReplayTable`s. A ctl window sees gaps where RT went by, which the window tolerates.
`a_group_key_forgery_cannot_move_the_pairwise_replay_window` is the test.

## Allocation

`add_peer()` derives the edge's two directional ctl keys and its ESP-NOW LMK once; mbedTLS's
HKDF allocates, so that is configuration, not steady state. After it, sending and receiving use
the session's fixed buffers and the stack. `the_steady_state_send_and_receive_paths_allocate_nothing`
replaces the C++ allocator in its test binary and counts: zero across 500 rounds of RT, beacon,
ctl, a replay and a corrupted frame. It cannot see C `malloc`; the C path in steady state is
mbedTLS's ChaCha20-Poly1305 on a stack context, and the bench's heap trace measures the rest on
the boards.

## What is not here

The ctl transport — fragment header, flags, ACK/NACK, retry, deadline — is the `ctl_transport`
component, to `docs/14-wire-format.md` § *CTL plane* (D-074, D-077 to D-079). This layer
protects and authenticates one ctl frame and hands its plaintext up; the transport sits above
`Receiver::on_ctl()` and `send_ctl_frame()` and changed nothing below them.
Permissions are not here either: authenticating a peer is not authorising it (invariant 6).
The ESP-NOW LMK is derived here and installed by the device glue, the only layer that knows
ESP-NOW exists.

## Threads

One task sends and one task receives; neither side is reentrant. The counters are plain words
read by other tasks for statistics. Timing hooks: `set_cycle_clock()` makes every send record
its encode, seal and link cycles and every upcall carry its authenticate and decode cycles.
