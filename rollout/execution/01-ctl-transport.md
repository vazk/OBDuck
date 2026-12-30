# WP1: the ctl transport

Builds what D-074 to D-079 specify. It closes the pairwise half of step 4 in
[`../MVP-PLAN.md`](../MVP-PLAN.md) and gives step 7 its radio path: a Gauge asking the Hub for
`GetStatus`, and the Hub refusing a Gauge's mutations.

Revised on 2026-12-23 after a review of the first implementation,
[`01-ctl-transport-review.md`](01-ctl-transport-review.md). The review found a real protocol
gap, which D-079 closes. It also moved the RT-first scheduler, the receive queues and
transactional peer installation into this package, and strengthened the dispatch rules and
bench gates.

## What exists

| Piece | Where | State |
|---|---|---|
| One protected ctl frame each way | `radio_session`: `send_ctl_frame()`, `Receiver::on_ctl()` | Built and host-tested. Directional pair keys, separate pairwise replay table. `add_peer()` commits before anything below it can fail, and there is no `remove_peer()` |
| The spec | `docs/14` § *CTL plane* | Normative for D-074 and D-077 to D-079; nothing left "not yet specified" |
| Vector class 13 | `schema/testvectors/radio_ctl_fragment_v1.json`, checked by `tools/tests/test_ctl_fragment_vector.py` | 30 valid frames, 32 refusals, none provisional |
| Fragment codec | `lib_firmware/components/ctl_transport/fragment.*` | Committed; passes all of class 13 |
| Streams | `lib_firmware/components/ctl_transport/ctl_transport.*` | Committed, to D-079, the review's fixes and D-109. 55 registered tests pass, under ASan and UBSan too |
| Echo | `schema/control.proto`, registry values 7 and 8 | Schema only |
| PMK | `link_espnow` sets `OBDuck-PMK-v1` on every start | Proven only to compile. What a mismatch does is to be observed (D-079) |
| LMK | `RadioSession::add_peer()` derives it into `Peer::lmk`; `EspNowLink::add_peer(mac, lmk)` installs one | No firmware calls either |
| Command target | `boot_identity::CommandTarget`: boot nonce, stale-nonce refusal, 16-entry result cache keyed on sender, nonce and request ID | Used only by its own test |
| Receive queue | `link_espnow`: `RX_QUEUE_DEPTH = 16`, one queue for every plane, before authentication | A full queue drops the newest frame of any plane |
| Bench | `tools/protocol_bench`: one app, role chosen at build; `bench.py` gates | Report tool fixed (WP2). `gate_ctl()` returns NOT MEASURED; the session has no pairwise peer |

## Layers

```text
 radio runner    one task's fixed order: received frames, RT, then ctl   (§1.4)
 ---------------------------------------------------------------------------
 ctl_dispatch    CtlEnvelope decode, field checks, route by msg_type,    (§1.5)
                 Echo, CommandRequest -> StatusReport | CommandResult
 ---------------------------------------------------------------------------
 ctl_transport   fragment codec, streams, window, ACK/NACK, retransmit,  (§1.2, §1.3)
                 deadlines, close codes, transmit budget
 ---------------------------------------------------------------------------
 radio_session   send_ctl_frame() / Receiver::on_ctl()
```

None of these knows ESP-NOW exists, so all run on the host over `link_loopback` (invariant 9).
None allocates after construction.

---

## 1.1 The protocol decisions — done

| Decision | Commit | What it settles |
|---|---|---|
| D-077 | `5016c8c` | D-074's open points: fragment fields, the 211-byte rule, how messages end, stream IDs by logical address, unknown and closed streams, deadline growth, the budget refill, GetStatus over the radio, `sender_id`, the critical rule, `UNKNOWN_STREAM` and `RATE_LIMITED` |
| D-078 | `31994e4` | A final message whose last fragment would carry 208 to 210 bytes ends with an empty `DATA\|CLOSE` |
| D-079 | `87565d4` | Every response is acknowledged by a bare `CLOSE`; a closed stream's `CLOSE` is sent again on a repeated data frame, which replaces D-077 rule 7; `DATA\|CLOSE` carries `COMPLETE` only; ACKs and NACKs coalesce; NACK resends count against the per-fragment limit; Echo's token bucket; the PMK check becomes an observation |

**The rules the code builds to**, as they stand after all three:

| # | Rule |
|---:|---|
| 1 | `ACK`, `NACK` and a bare `CLOSE` carry `frag_index = 0`, `frag_total = 0` |
| 2 | Every fragment but a message's last carries 211 bytes, except D-078's one short fragment at `frag_total − 2` before an empty `DATA\|CLOSE` |
| 3 | A request ends with plain `DATA`; a response ends `DATA\|CLOSE` carrying `COMPLETE`. The initiator acknowledges **every** response with a bare `CLOSE COMPLETE`, and the responder resends until it arrives |
| 4 | Each accepted `DATA` schedules a cumulative `ACK` (not a request's last fragment, nor a response's last); each frame that shows a gap, new or repeated, schedules a `NACK`; pending ones coalesce |
| 5 | `stream_id`'s high bit is 0 when the initiator has the lower logical address |
| 6 | An unknown stream draws `CLOSE UNKNOWN_STREAM`; a `CLOSE` is never answered, malformed or not. Closed streams are remembered 8 per peer for 2 s. A repeated data frame for one this side closed with a bare `CLOSE` draws that `CLOSE` again; anything else for it is ignored. An initiator opens its window only after its `OPEN` is acknowledged |
| 7 | *(Replaced by D-079.)* Nothing is run twice by the transport |
| 8 | Deadlines: 500 ms for a single-fragment request or response from its first send; 2 s + 100 ms per fragment, at most 60 s, for longer ones, from the first fragment |
| 9 | Exhausting either retry bound closes `RETRY_EXHAUSTED`; 4 resends per fragment, however prompted |
| 10 | The budget: 4 frames, refilled on every RT send and every 1/60 s without RT |
| 11 | GetStatus over the radio: `CommandRequest{get_status}` → `StatusReport`, or `CommandResult` on refusal |
| 12 | `CommandRequest.sender_id` must equal the authenticated peer's device ID |
| 13 | `CRITICAL` must equal `CtlEnvelope.critical`; an unknown type closes `UNSUPPORTED` or `UNSUPPORTED_CRITICAL` |
| 14 | Echo: a per-peer bucket of 10 tokens, one back per 100 ms; none left closes `RATE_LIMITED` |

**What each side does with each frame.** Every cell has a test. "Answered" means a bare
`CLOSE` with the code goes back; a `CLOSE` itself is never answered.

| Frame arriving | Initiator, `REQUESTING` | Initiator, `RECEIVING_RESPONSE` | Responder, `COLLECTING` | Responder, `RESPONDING` |
|---|---|---|---|---|
| `OPEN\|DATA` | `MALFORMED`, answered | `MALFORMED`, answered | Fragment 0 again: re-`ACK` | Ignored: the response's resends answer it |
| `DATA` | First response fragment: the request is acknowledged | Stored; `ACK`, `NACK` on a gap | Stored; fragment 0 as plain `DATA` is `MALFORMED`, answered | Ignored |
| `DATA\|CLOSE` | The whole response, or its last fragment | The response's last fragment | A one-way message: `UNSUPPORTED`, answered | Ignored |
| `ACK` | Marks request fragments | Ignored | Ignored | Marks response fragments, but never closes the stream: only the `CLOSE` does |
| `NACK` | Request fragments due, within the resend limit | Ignored | Ignored | Response fragments due, within the resend limit |
| `CLOSE COMPLETE` | `MALFORMED`, not answered | `MALFORMED`, not answered | `MALFORMED`, not answered | The acknowledgement: `COMPLETE` |
| `CLOSE` with a failure | That code: a refusal | That code | That code: the initiator gave up | That code |

## 1.2 Fragment codec

`lib_firmware/components/ctl_transport`, host library `obduck_ctl_transport`.

- [x] `fragment.hpp`: the 11-byte header, flag bits, the three records, close codes 0 to 13.
  `encode_*()` writes into a caller's buffer; `parse_fragment()` returns a typed view or the
  reason it refuses.
- [x] `fragment_vector_test.cpp` runs every case of class 13: each valid frame parses to its
  stated fields and re-encodes to its canonical bytes, and each refusal is refused. Injected
  defects fail it.
- [x] Registered in `lib_firmware/CMakeLists.txt` and `tools/ci/idf_compile_check`.
- [x] D-079: refuse a `DATA|CLOSE` whose code is not `COMPLETE`. Class 13 failed without it.

**Commit:** *Build the ctl fragment codec and its class 13 runner.*

## 1.3 Streams

`ctl_transport.hpp`: class `CtlTransport`, over caller-owned `StreamSlot`s. A slot holds one
outgoing message of up to 1051 bytes and a 1055-byte receive buffer (five 211-byte fragments).
The largest `CtlEnvelope`, by nanopb's generated bound, is 1045 bytes.

**Changes to what is written:**

- [x] **Register `ctl_transport_test` with CTest**, linking `obduck_ctl_transport`,
  `obduck_link_loopback` and `obduck_vectors`.
- [x] **D-079 rule 1: every response acknowledged.** The initiator queues `CLOSE COMPLETE`
  after any whole response. The responder stays in `RESPONDING` and resends on the schedule
  until the `CLOSE`, with the deadline counted from the first send. Remove the shortcut that
  closes a responder when an `ACK` covers every fragment.
- [x] **D-079 rule 2: the closed-stream answer.** A repeated data frame for a stream closed with
  a sent `CLOSE` draws it again. Remove the rule-7 rerun.
- [x] **D-079 rule 3:** a bare `CLOSE COMPLETE` to an initiator waiting for a response is
  `MALFORMED`, not an empty success.
- [x] **D-079 rule 4:** a repeated frame that still shows a gap schedules a `NACK`.
- [x] **D-079 rule 5:** every resend, whether a timer or a `NACK` prompted it, counts against the
  limit of 4.
- [x] **A malformed frame with the `CLOSE` bit** closes a known stream `MALFORMED` and is never
  answered.
- [x] **Sending only from `poll()`.** `request()`, `on_frame()`, `cancel()` and `on_rt_sent()`
  change state and send nothing. `on_rt_sent()` refills the budget, and the runner in §1.4
  decides when `poll()` runs, after RT.

**Tests.** The 27 existing ones, plus these, each seen failing before its fix:

- [x] A multi-fragment request whose single-fragment response is lost once: success, and the
  responder ran it once.
- [x] The same response lost every time: a bounded, explicit failure.
- [x] A lost final `CLOSE`, for a single-fragment response and for a multi-fragment one: drawn
  again, and both sides close `COMPLETE`.
- [x] A lost refusal: the repeated `OPEN` draws the same refusal.
- [x] One case per cell of the frame table above.
- [x] Each request fragment lost once; each response fragment lost once; `ACK` loss; `NACK`
  loss followed by a duplicate out-of-order fragment; a short burst; one fragment `NACK`ed again
  and again without the clock moving.
- [x] A malformed `CLOSE` (a short record, invalid flags with the `CLOSE` bit), to a known stream
  and to an unknown one: never answered.
- [x] The budget exhausted while control replies and retransmissions are queued.
- [x] The 10 % loss run under several seeds, not one.
- [x] Nothing sends outside `poll()`.

Two things the fixes turned up. Under D-079 rule 2, a responder that resends every
unacknowledged fragment of a response at once drew one `CLOSE` per fragment, so pending `CLOSE`s
for one stream now coalesce. And a peer's restart shows only to a side that heard its old epoch,
so the restart test now lets one exchange happen first.

**Commit:** *Build the ctl stream state machine and its adversarial tests.*

## 1.4 The radio runner, the receive queues and peer installation

The firmware glue every device reuses: the bench first, then `fw_hub` and `fw_gauge` in steps 5
and 7.

- [x] **Decide: the receive queues** (moved here from WP4). D-080, as recommended:
  - the ESP-NOW receive callback reads the cleartext plane byte and files the frame by plane;
  - RT and beacons go to latest-wins queues, which drop the oldest frame;
  - ctl goes to a FIFO with its own depth and an overflow counter;
  - each queued frame carries its arrival time, so latency is measured from arrival, not from
    when a task got to it.

  The callback stays minimal and never blocks. A flood that claims the ctl plane can still
  fill the ctl queue before authentication; that is a radio denial of service, which nothing
  at this layer prevents. Depths: RT 4, beacons 4, ctl 16. Arrival times are for measurement;
  the transport's timers keep the task's own forward-only clock.
- [x] **A radio runner.** One task, one order on every cycle:
  1. hand received frames to `RadioSession::receive()`, which feeds ctl to the transport;
  2. if RT is due, send it and call `on_rt_sent()`;
  3. call `CtlTransport::poll()`, which sends what the budget allows.

  It takes an injected clock, so a host test can show that RT made due while ACKs, closes and
  retransmissions are queued leaves the device first.
- [x] **Transactional peer installation.** Split `RadioSession::add_peer()` so the keys are
  derived into a value first. The native ESP-NOW peer is installed with its LMK next, and the
  session's peer is committed last; a native failure leaves both tables unchanged. Tests:
  - the native add fails, and a retry succeeds;
  - a duplicate is refused;
  - a re-installed peer has its replay state reset.
- [x] Host tests for queue overflow by plane, RT-first order, and clearing the lanes on a
  restart. The wakeups are FreeRTOS task notifications in `link_espnow`, device-only; a board
  run is their test.

What was built: `link::LaneQueues`, generic lanes filed by a classifier from above, so `link`
still reads no payload. `radio_session` gives D-080's lane table and `lane_for()`. `link_espnow`
files into the lanes under a short critical section, and either its own task delivers or the
runner takes; the Hub, Bridge and bench images pass D-080's lanes. The runner,
`lib_firmware/components/radio_runner`, takes at most 8 received frames per cycle, so a flood
delays RT by a bounded amount. `RadioSession` splits `add_peer()` into `derive_peer()`,
`install_peer()` and `remove_peer()`, and `radio_runner::install_peer()` installs the native
peer between the two halves, removing it again if the session refuses. No firmware uses the
runner yet: the bench does in §1.6, the Hub and Gauge in step 5.

**Commit:** *Run the radio in one order, queue by plane, and install peers in one step.*

## 1.5 Dispatch, Echo and GetStatus

`lib_firmware/components/ctl_dispatch` over `control.pb.h`.

- [x] `static_assert(obduck_ctl_CtlEnvelope_size <= ctl_transport::MAX_MESSAGE_BYTES)`, so schema
  growth fails the build.
- [x] Decode `CtlEnvelope`. Malformed protobuf is refused. Rule 13. Route on `msg_type`.
- [x] **Field checks before any use:**
  - `sender_id` exactly 16 bytes, then equal to the peer's device ID (rule 12);
  - `boot_nonce` exactly 16 bytes, never padded: a short value copied into a zeroed array would
    become the all-zero GetStatus wildcard;
  - `request_id` nonzero;
  - an unset `command` oneof refused, never treated as nothing to do.
- [x] **Echo** (D-075, D-079 rule 6): `sequence` and the payload back byte for byte; the per-peer
  token bucket, in fixed storage.
- [x] **`CommandRequest` on a Hub:**
  - `get_status` passes `CommandTarget` with the zero nonce allowed, and answers `StatusReport`
    from a `StatusProvider` the firmware implements;
  - every mutating command from a radio peer answers exactly `PERMISSION_DENIED`, with no
    mutation and no change to `state_revision`, even when sender, request ID, nonce and pair keys
    are all valid (D-048).
  - Permission is decided apart from authentication, which `radio_session` did, and apart from
    `CommandTarget`'s nonce and cache rules.
- [x] **Client helpers:** build a GetStatus or Echo request. Check that the answer's type fits
  the request: GetStatus gets `StatusReport` or `CommandResult`; Echo gets `EchoResponse`.
- [x] Tests for every branch, including a short `boot_nonce` and a short `sender_id`.

A critical Echo is answered: `CRITICAL` changes only what a receiver that does not know the
type does, and D-075's "never critical" is a rule for senders.

Built by an agent in its own worktree. Permission is decided before the request ID and nonce, so
every radio mutation answers exactly `PERMISSION_DENIED` and never reaches `CommandTarget`; only
`get_status` and `get_log_status` are named as reads, so a command added later is refused by
default. 40 tests at first, written against stubs (38 failed), and 24 injected defects each caught; 44 now, 37 in `ctl_dispatch_test` and 7 in `ctl_dispatch_loopback_test`.
One injection found a gap: a 15-byte `sender_id` decodes zero-filled and matched a peer whose ID
ends in `0x00`; that case is now tested. Not yet called from any esp32s3 image.

**Commit:** *Dispatch ctl envelopes: Echo, GetStatus and refused mutations.*

## 1.6 Bench roles and gates

- [x] `session_config()` adds the other role as a pairwise peer, keyed from the committed
  pair-root vector. The bench is test equipment keyed from public vectors, as it is today.
- [x] Both roles run on §1.4's runner. Role A answers ctl while it publishes RT at 60 Hz; its
  `StatusProvider` reports bench state.
- [x] New `bench_core` commands:
  - `ctl status <count> <hz>`: GetStatus requests;
  - `ctl echo <bytes> <count>`, in either direction;
  - `ctl mutate`: GetStatus for the nonce, then a well-formed `SetStreaming`;
  - `ctl lmk good|bad`, `ctl pmk good|bad` and `ctl unpeer`: re-add the peer with a wrong key,
    or remove the receiver's encrypted peer;
  - `ctl drop <ppm>`: receive-side loss, to exercise retransmission on the air.
- [x] Records: one when a stream opens and one when it ends, each with peer and stream ID, kind,
  bytes, close code, latency and retransmissions. `bench.py` parses them.
- [x] **`gate_ctl()` on a clean link:**
  - every GetStatus `COMPLETE`, with a decoded `StatusReport` naming the right Hub and its
    current boot nonce, each within 500 ms; p50, p95, p99 and max reported;
  - every mutation answered exactly `PERMISSION_DENIED`, with streaming and `state_revision`
    unchanged;
  - Echo byte-identical at 0, 64, 200 (a 210-byte envelope, D-078's path), 211, 212, 600 and
    1024 bytes, both ways;
  - after the capture ends, a wait past the longest deadline, then every opened stream has
    exactly one end record.
- [x] **Under `ctl drop`:** every stream ends explicitly within its bound.
- [x] **Radio health while ctl runs beside RT:**
  - RT inter-arrival at p50, p95, p99 and max, and the longest gap, holding step 4's gate;
  - ctl latency and retransmission distributions;
  - transport send failures;
  - `link_espnow`'s `tx_no_mem`, `tx_refused` and send-callback failures, which test whether a
    window of 4 suits the driver;
  - receive drops by plane;
  - free heap over the run, and stack high-water marks.
- [x] **Keys (D-076, D-079):**
  - matching LMKs deliver;
  - a different LMK delivers nothing;
  - no encrypted peer on the receiver delivers nothing;
  - with only the PMKs different, whatever happens is recorded, not judged;
  - broadcast keeps arriving throughout.
- [x] Add class 13 to the bench's `BENCH_VECTOR_FILES`, so both boards run it.
- [x] Host tests for the new commands, records and gates.

**Host side, committed first:**

- `bench_core` parses every `ctl` command above.
- `bench.py` reads `ctl_open` and `ctl_end` records, and `gate_ctl` became the six gates above.
- Class 13 runs in the boards' vector corpus.
- The vectors gate requires class 13 from each board.

The firmware roles, records and key commands wait for §1.5's dispatcher.

**Firmware roles,** built by an agent and merged as `874fb38` and `a9e0856`:

- **The driver.** A host-tested `CtlDriver` in `bench_core` runs one stream at a time, so a
  commanded rate is a ceiling. A mutate is GetStatus, then SetStreaming asking for the opposite
  of the reported flag, then GetStatus again.
- **Role A** answers as the Hub: `CtlDispatcher(CommandTarget, BenchStatus)`, with the boot
  nonce the StatusBeacon carries. **Role B** answers Echo only.
- **The runner.** Both roles run on it, the link with no delivery task of its own, woken by the
  receive notification, role A's RT timer and a 5 ms tick. Role B's receiver hands each ctl
  frame to the validator first, so A's ctl frames are not counted as RT gaps; B then polls
  after each cycle.
- **MACs.** Role B learns A's MAC from A's ProjectBeacon. A learns B's from a hello B broadcasts
  every second: an empty RT frame on topic `0xF1`. The first MAC heard installs the peer through
  `install_peer`.
- **Keys and health.** `ctl lmk`/`pmk`/`unpeer` re-install only the native peer;
  `EspNowLink::set_pmk()` is new. The stat records gain the transport, driver, link, lane and
  runner counters.
- **Tests.** 18 tests over two boards on `link_loopback`, with a model of ESP-NOW's native peer
  table, all failing first against stubs. The record contract is pinned by committed
  transcripts, which the Python tests feed through `bench.py`, where all six ctl gates pass.

Limits:

- `ctl status` and `ctl mutate` belong on role B; on A they draw `UNSUPPORTED`.
- A receiver-only `unpeer` cannot be labelled by the asking board, so it runs in a capture of
  its own.
- Static internal RAM is 73–74 % on the bench images, about 90 KB left; whether Wi-Fi's heap
  fits shows in the boot record's `heap_free`.

**Commit:** *Give the protocol bench its ctl roles and gates.*

## D-109's changes, from the outside-expert design review (2026-12-29)

`reviews/ctl-transport-design.md` (untracked) reviewed this transport for an outside expert. Its
findings are fixed (`8dd242d` to `715de40`): while RT runs, `ctl` sustains one frame per RT frame
after a burst of 4 (RT counts as running for 250 ms after its last frame); an initiator's deadline
runs from the request; a peer restart is recognised from its authenticated boot nonce, not its
epoch; one frame is in flight per link, a lost send report released after 50 ms; a peer's state is
freed when it leaves the roster (`radio_runner::remove_peer()`); and a peer opens no more streams
than its closed-stream memory covers, 8 a 2 s (the responder counts 1.5 s), refused
`RATE_LIMITED`. No byte on the wire changed. The board run below now also measures airtime and RT
inter-arrival with `ctl` at the cap, that every send report arrives well inside 50 ms
(`send_reports_lost` and `tx_in_flight_forgotten` stay 0 on a clean link), and the 250 ms "RT
running" threshold at the Hub's real rates. The bench's `ctl status 600 20` now takes about 150 s,
and echo runs about 4 a second.

## 1.7 Board run

Physical steps for the owner, asked for when they are needed:

- put the Gauge board back on USB (the Bridge holds its socket now);
- confirm which board is on which port.

Then:

- [ ] Flash role A to the Hub's Nano and role B to the Gauge with `tools/flash_board.py`, by MAC.
- [ ] Vector classes 1 to 8 and 13 on both boards.
- [ ] Clean, lossy and sustained-load runs; mutation; the LMK, no-peer and PMK cases. Capture both
  boards on a timetable, as step 4 was run.
- [ ] `bench.py report`, with every gate stated as passed, failed or not measured.
- [ ] The PMK observation becomes a `D-nnn` that states the PMK's role from the evidence.
- [ ] Flash `fw_hub` back to the Hub, and leave the Gauge on role B until WP4 needs it.

## 1.8 Record

- [ ] Implementation notes:
  - the costs: RAM per slot and in total for each pool, code size, latency, send failures,
    heap, queue drops;
  - what surprised;
  - what the run does not prove.
- [ ] `MVP-PLAN.md` step 4 status, the handover, `radio_session`'s README (the transport is now
  built), and this file's checkboxes.

**Commit:** *Run the ctl bench on the boards.*

## Commits

Each lands after `make ci` passes with no warnings and no skipped check, with the status
documents updated in the same commit. Status cleanup stays apart from protocol decisions.

1. Protocol: D-077, D-078 and D-079. Done.
2. The fragment codec and its class 13 runner (§1.2).
3. The stream state machine and its adversarial tests (§1.3).
4. The radio runner, the receive queues and peer installation (§1.4).
5. Dispatch and the client helpers (§1.5).
6. Bench roles and host gates (§1.6).
7. Board evidence and the status records (§1.7, §1.8).
