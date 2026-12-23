# WP1: the ctl transport

Builds what D-074, D-075 and D-076 specify, after D-077 settles D-074's open points. It closes
the pairwise half of step 4 in [`../MVP-PLAN.md`](../MVP-PLAN.md) and gives step 7 its radio
path: a Gauge asking the Hub for `GetStatus`, and the Hub refusing a Gauge's mutations.

The owner approved D-077's content on 2026-12-23 as the 14 points listed under 1.1.

## What exists

| Piece | Where | State |
|---|---|---|
| One protected ctl frame each way | `radio_session`: `send_ctl_frame()`, `Receiver::on_ctl()` | Built and host-tested. Directional pair keys, separate pairwise replay table |
| The spec | `docs/14` § *CTL plane* | D-074's flags, records, close codes, bounds; a "Not yet specified" list |
| Vector class 13 | `schema/testvectors/radio_ctl_fragment_v1.json`, checked by `tools/tests/test_ctl_fragment_vector.py` | 27 valid frames, 29 refusals; 8 cases marked provisional |
| Echo | `schema/control.proto`, registry values 7 and 8 | Schema only |
| PMK | `link_espnow` sets `OBDuck-PMK-v1` on every start | Proven only to compile |
| LMK | `RadioSession::add_peer()` derives it into `Peer::lmk`; `EspNowLink::add_peer(mac, lmk)` installs one | No firmware calls either |
| Command target | `boot_identity::CommandTarget`: boot nonce, stale-nonce refusal, 16-entry result cache keyed on sender, nonce and request ID | Used only by its own test |
| Bench | `tools/protocol_bench`: one app, role chosen at build; `bench.py` gates | `gate_ctl()` returns NOT MEASURED; the session has no pairwise peer |

## Layers

```text
 ctl_dispatch    CtlEnvelope decode, critical rule, route by msg_type,
                 Echo responder, CommandRequest -> StatusReport | CommandResult
 ---------------------------------------------------------------------------
 ctl_transport   fragment codec, streams, window, ACK/NACK, retransmit,
                 deadlines, close codes, transmit budget
 ---------------------------------------------------------------------------
 radio_session   send_ctl_frame() / Receiver::on_ctl()   (unchanged)
```

Neither new component knows ESP-NOW exists, so both run on the host over `link_loopback`
(invariant 9). Neither allocates after construction.

---

## 1.1 Record D-077 and rewrite the current-state documents

**D-077: the ctl transport's open points.** The 14 points as approved:

| # | Rule |
|---:|---|
| 1 | `frag_index < frag_total` and `frag_total != 0` apply to frames that carry `DATA`. `ACK`, `NACK` and a bare `CLOSE` carry `frag_index = 0` and `frag_total = 0`; anything else is `MALFORMED` |
| 2 | Every fragment but a message's last carries exactly 211 bytes of message data |
| 3 | A request ends with plain `DATA`. Only a stream's final message ends with `DATA|CLOSE`. A one-way message, an object, ends `DATA|CLOSE` and its receiver answers a bare `CLOSE COMPLETE` or a failure |
| 4 | For a multi-fragment message the receiver sends one `ACK` (cumulative plus selective) for each `DATA` frame it accepts, and a `NACK` when it sees a gap. The response acknowledges a request's last fragment; the final `CLOSE` acknowledges a final message's last fragment |
| 5 | The high bit of `stream_id` is 0 when the initiator has the lower logical address of the two peers, 1 otherwise. Two peers never pick the same ID |
| 6 | A frame for a stream the receiver has no record of is answered with a bare `CLOSE`, new code 12 `UNKNOWN_STREAM`. A `CLOSE` is never answered. A receiver remembers the 8 most recently closed stream IDs per peer for 2 s and ignores frames for them |
| 7 | A repeated `OPEN` for a stream already answered and remembered as closed is run again. Every ctl operation is safe to repeat (D-064) |
| 8 | When a response turns out to be multi-fragment, the initiator's deadline becomes now + 2 s + 100 ms × its `frag_total`, at most 60 s |
| 9 | When a stream's total-attempt bound runs out, it closes `RETRY_EXHAUSTED`. A single-fragment request cannot reach that code inside its 500 ms deadline; it closes `TIMEOUT` |
| 10 | The ctl transmit budget is a bucket of 4 frames, refilled to 4 on every RT send, and every 1/60 s while no RT is sent |
| 11 | `GetStatus` over the radio is `CommandRequest{get_status}`. Success answers `StatusReport`; a refusal answers `CommandResult` with its status |
| 12 | Over the radio, `CommandRequest.sender_id` must equal the authenticated peer's device ID, else `PERMISSION_DENIED` |
| 13 | The `CRITICAL` flag must equal `CtlEnvelope.critical`, else `MALFORMED`. An unknown non-critical message closes `UNSUPPORTED`, which is how "ignore and carry on" ends a stream; an unknown critical one closes `UNSUPPORTED_CRITICAL` |
| 14 | An echo over its rate closes with new code 13 `RATE_LIMITED`. `BUSY` keeps its meaning: no free stream slot |

Designing the stream state machine showed two gaps in rule 6, closed in D-077's text before it
was committed. A repeated last fragment of a final message is answered with the same `CLOSE`
again, because a lost `CLOSE` would otherwise leave the responder failing a stream the
initiator completed. An initiator sends only its `OPEN` until that fragment is acknowledged,
because a fragment that overtook the `OPEN` would draw `UNKNOWN_STREAM`.

Tasks:

- [x] Append D-077 to `docs/00-decisions.md`, with the reasoning behind each point.
- [x] Rewrite `docs/14` § *CTL plane*: rules 1 to 10 and 14 into *Flags*, *Records*,
  *Close codes*, *A single-fragment request*, *Longer messages*, *Bounds* and *`ctl` never
  starves `rt`*; rules 11 to 13 into *Message registry*. Delete *Not yet specified*.
- [x] Correct the `CtlEnvelope` comment in `schema/control.proto` (rule 13). Regenerate, and
  check that `make schema-validate` agrees.
- [x] Vector class 13: drop the `provisional` marks, add frames and refusals for close codes 12
  and 13, and teach `test_ctl_fragment_vector.py`'s separate decoder the new codes. Show the
  test failing on a corrupted copy.
- [x] Remove the ctl row from the handover's open decisions.
- [x] **D-078**, found writing the fragmenter: a final message whose last fragment would carry
  208 to 210 bytes cannot be encoded under D-077 rules 2 and 3 (a 200-byte echo's response is
  one). The owner chose an empty closing `DATA|CLOSE` after a plain `DATA` of those bytes.
  docs/14 and class 13 (one valid frame, two refusals) follow.
- [ ] `make ci`, then commit: *Settle the ctl transport's open points (D-077)*.

## 1.2 Fragment codec

`lib_firmware/components/ctl_transport`, host library `obduck_ctl_transport`.

- [ ] `fragment.hpp`: the 11-byte header, flag bits, the three records, close codes 0 to 13,
  `FRAGMENT_PAYLOAD_BYTES = 211`. `encode_*()` writes into a caller's buffer; `parse()`
  returns a typed view or the close code that refuses it.
- [ ] Every rule of `docs/14` § *Flags* and D-077 rules 1 and 2 as checks in `parse()`, each
  reached by a test.
- [ ] `fragment_vector_test.cpp` runs every case of class 13: each valid frame parses to its
  stated fields and re-encodes to its exact bytes; each refusal is refused with its stated
  code. Fails on a corrupted copy of the vector file.
- [ ] Add the component to `lib_firmware/CMakeLists.txt` and to
  `tools/ci/idf_compile_check/main/CMakeLists.txt`.

## 1.3 Streams

`ctl_transport.hpp`: class `CtlTransport`.

**Interface.**

- `request(peer, message, critical, callback)`: opens a stream as initiator. The callback gets
  the close code and, on `COMPLETE`, the response bytes.
- `on_frame(meta, peer, bytes)`: fed from `Receiver::on_ctl()`.
- `set_responder(Responder*)`: `on_request(peer, message, Reply&)` answers with a response,
  or with a transport close code (`UNSUPPORTED`, `RATE_LIMITED` and so on).
- `poll(now_us)`: retransmits, deadlines, budget refill, closed-stream expiry.
- `on_rt_sent()`: refills the budget (rule 10).
- The clock and the random source are injected, so every timer is driven by the test.

**Storage.** A fixed pool of stream slots shared by all peers. The caller sets the pool size:
the Hub needs more slots than a Gauge. Each slot holds one outgoing and one incoming message
buffer, sized for the largest message: a `CtlEnvelope` carrying a 1024-byte echo is 5
fragments, 1055 bytes. A per-peer limit of 2 streams in each direction (D-074) is enforced on
top of the pool. A full pool, or a peer at its limit, refuses with `BUSY`.

**Behaviour.**

- [ ] Stream IDs: random, nonzero, high bit by logical address (rule 5), not in use, not in the
  closed-stream memory.
- [ ] Single-fragment exchange. `OPEN|DATA` out; `DATA|CLOSE` back, or a bare `CLOSE`.
  Retransmit at 60, 180 and 420 ms; `TIMEOUT` at 500 ms.
- [ ] Multi-fragment messages. 211-byte fragments, a window of 4, an `ACK` per accepted
  fragment, a `NACK` on a gap of at most 16 entries, resends on `NACK` or timeout. The
  retransmit timeout starts at 60 ms, doubles, and is capped at 240 ms. 4 resends per
  fragment; at most 2 × `frag_total` + 8 attempts per stream.
- [ ] Deadlines: 500 ms for a single-fragment request; 2 s + 100 ms per fragment for a longer
  one, growing as rule 8 says.
- [ ] Unknown streams, closed-stream memory, repeated `OPEN` (rules 6 and 7).
- [ ] `PEER_RESTARTED`: a frame of an open stream that arrives under a higher epoch than the
  stream began under closes it.
- [ ] Transmit budget (rule 10). Queued frames wait for budget; nothing here ever delays RT.

**Tests,** over two `RadioSession`s on `link_loopback`. Each test is seen failing before the
code passes it:

- [ ] Round trip; response lost; every frame lost → `TIMEOUT` at 500 ms, never
  `RETRY_EXHAUSTED`.
- [ ] 1024-byte message both ways at 0 % and 10 % loss, with reorder and duplication, under a
  fixed seed.
- [ ] A gap answered by `NACK` before any timeout fires.
- [ ] The attempt bound → `RETRY_EXHAUSTED`; the deadline grows on a long response.
- [ ] `UNKNOWN_STREAM`; a `CLOSE` never answered; a closed stream forgotten after 2 s.
- [ ] Both peers opening at once never collide.
- [ ] A third stream to one peer → `BUSY`.
- [ ] `PEER_RESTARTED` after the peer's `begin_boot()` with a higher epoch.
- [ ] Never more than 4 ctl frames between two RT sends; the budget refills with no RT.
- [ ] No allocation in steady state, counted the way `radio_session`'s test counts.

## 1.4 Dispatch, Echo and GetStatus

`lib_firmware/components/ctl_dispatch` over `control.pb.h`.

- [ ] Decode `CtlEnvelope`. Check rule 13. Route on `msg_type`.
- [ ] Echo responder (D-075): returns `sequence` and the payload byte for byte. At most 10 a
  second per peer; the rest close `RATE_LIMITED` (rule 14).
- [ ] `CommandRequest` on a Hub:
  - `sender_id` must equal the peer's device ID (rule 12);
  - `get_status` passes `CommandTarget` with the zero nonce allowed, and answers
    `StatusReport` from a `StatusProvider` the firmware implements (rule 11);
  - every mutating command from a radio peer is refused `PERMISSION_DENIED` with no state
    change (D-048);
  - an unset `command` oneof is refused, never treated as nothing to do.
- [ ] Client helpers: build a `GetStatus` or Echo request; parse `StatusReport`,
  `CommandResult` or `EchoResponse`.
- [ ] Tests: every branch above, including a mutation sent with a valid nonce and valid pair
  keys still refused, and a sender ID that is not the peer's refused.

## 1.5 Firmware glue

`RadioSession` has one sending task and one receiving task, and neither side is reentrant.
The receive task calls `on_ctl()`; RT is sent from the publisher task. So:

- [ ] `on_ctl()` copies the frame into a fixed single-producer, single-consumer ring. The task
  that sends drains it into `CtlTransport::on_frame()`, calls `poll()`, and calls
  `on_rt_sent()` after each RT frame. On a device that sends no RT, a Gauge, a small task does
  the same.
- [ ] A helper that installs a peer in both places: `RadioSession::add_peer()` derives the LMK,
  and `EspNowLink::add_peer(mac, lmk)` installs it.
- [ ] Both are written for reuse by `fw_hub` and `fw_gauge` in step 5, and first used by the
  bench.

## 1.6 Bench roles and gates

After WP2's report-tool fixes, which touch the same files.

- [ ] `session_config()` adds the other role as a pairwise peer, keyed from the committed
  pair-root vector. The bench is test equipment keyed from public vectors, as it is today.
- [ ] Role A answers ctl while it publishes RT at 60 Hz. Its `StatusProvider` reports bench
  state.
- [ ] New `bench_core` commands:
  - `ctl status <count> <hz>`: GetStatus requests;
  - `ctl echo <bytes> <count>`, in either direction;
  - `ctl mutate`: one `SetStreaming` request, expected to be refused;
  - `ctl lmk good|bad` and `ctl pmk good|bad`: re-add the peer with a wrong key;
  - `ctl drop <ppm>`: receive-side loss, to exercise retransmission on the air.
- [ ] A `ctl` record per finished stream: kind, bytes, close code, latency, retransmissions.
  `bench.py` parses it.
- [ ] `gate_ctl()` checks:
  - GetStatus completes or fails explicitly within 500 ms, p99 under 60 Hz RT;
  - no stream ends without a close code;
  - every mutation is refused;
  - Echo returns byte-identical payloads at 0, 64, 200, 211, 212, 600 and 1024 bytes;
  - RT's p99 inter-arrival holds its step-4 gate while ctl runs;
  - D-076's matrix: matching PMK and LMK deliver; a bad LMK delivers nothing; a bad PMK
    delivers nothing; broadcast keeps arriving throughout.
- [ ] Add class 13 to the bench's `BENCH_VECTOR_FILES`, so both boards run it.
- [ ] Host tests for the new commands and records in `bench_core_test`, and for the gate in
  `bench.py`'s tests.

## 1.7 Board run

Physical steps for the owner, asked for when they are needed:

- put the Gauge board back on USB (the Bridge holds its socket now);
- confirm which board is on which port.

Then:

- [ ] Flash role A to the Hub's Nano and role B to the Gauge with `tools/flash_board.py`, by MAC.
- [ ] Vector classes 1 to 8 and 13 on both boards.
- [ ] The ctl session: status, echo sizes both ways, mutate, drop, and the LMK and PMK matrix.
  Capture both boards on a timetable, as step 4 was run.
- [ ] `bench.py report`, with every gate stated as passed, failed or not measured.
- [ ] Flash `fw_hub` back to the Hub, and leave the Gauge on role B until WP4 needs it.

## 1.8 Record

- [ ] Implementation notes: what was built, what it cost (code size, RAM per stream slot,
  latency), what surprised, what it does not prove.
- [ ] `MVP-PLAN.md` step 4 status; the handover; tick this file.
- [ ] Commit.

## Commits

1. *Settle the ctl transport's open points (D-077)*: 1.1.
2. *Build the ctl transport and its dispatch*: 1.2 to 1.5, host-tested.
3. *Give the protocol bench its ctl roles and gates*: 1.6.
4. *Run the ctl bench on the boards*: 1.7 and 1.8.

Each lands after `make ci` passes with no warnings and no skipped check, with the status
documents updated in the same commit.
