# Review: remaining `ctl` transport work

**Reviewed:** 2026-12-23

**Scope:** [`01-ctl-transport.md`](01-ctl-transport.md), the completed work recorded in
[`02-mvp-remaining.md`](02-mvp-remaining.md), and the uncommitted implementation under
[`lib_firmware/components/ctl_transport`](../../lib_firmware/components/ctl_transport/).

## Executive summary

The overall layering is sound, and the uncommitted implementation is a good foundation. The
`radio_session` / transport / dispatch split is appropriate; fixed caller-owned storage, bounded
retries, explicit close codes, and host execution over `link_loopback` all fit the project's
invariants.

The transport should not be committed or used as the foundation for dispatch and bench work yet.
There are three design-level blockers:

1. A lost single-fragment response to a multi-fragment request cannot be recovered, even though
   the request may already have been executed.
2. The transport's push-style sending cannot itself guarantee that RT is sent before CTL.
3. D-076's assumption that both endpoints must share an ESP-NOW PMK, and the corresponding
   “mismatched PMK delivers nothing” board gate, disagree with the pinned ESP-IDF documentation.

There are also several implementation defects and a CI omission: the stream test file is not
registered with CTest, NACK-driven resends can exceed the per-fragment retry limit, malformed
`CLOSE` frames can be answered despite the no-answer rule, and phase-specific frame validation is
too permissive.

The recommended order is to settle the protocol corrections first, strengthen and register the
transport tests, change CTL transmission to an RT-first pull scheduler, and only then build
dispatch, firmware glue, and the board bench.

## What is already good

- `radio_session`, `ctl_transport`, and the planned `ctl_dispatch` have clear responsibilities.
- The transport does not know about ESP-NOW and runs on the host over `link_loopback`.
- Stream storage is fixed and caller-owned, allowing different Hub and Gauge pool sizes without
  steady-state allocation.
- Transport close codes are kept separate from application `StatusCode` results.
- Partitioning stream IDs by initiator address avoids simultaneous-open collisions cheaply.
- Deadlines, total-attempt bounds, per-fragment retry bounds, and closed-stream memory all support
  the invariant that a stream ends explicitly rather than retrying forever.
- D-078's empty closing fragment is internally coherent within the chosen wire format.
- The fragment codec is small, typed, and tested against the independent class-13 vector.
- The explicit `now_us` arguments are at least as testable as an injected clock object.

## Blocking findings

### P0 — A lost response to a multi-fragment request cannot be recovered

This is the most important correctness issue.

The responder frees a single-fragment response immediately after it is sent:

- [`ctl_transport.cpp`, single-response completion](../../lib_firmware/components/ctl_transport/src/ctl_transport.cpp#L930)

If that response is lost after a multi-fragment request:

1. The initiator still considers the request's last fragment unacknowledged because the response
   was meant to acknowledge it.
2. The initiator retransmits that last plain `DATA` fragment, not the request's `OPEN`.
3. The responder has already freed and remembered the stream.
4. Closed-stream handling reruns only an `OPEN`; it ignores a repeated plain request fragment:
   [`ctl_transport.cpp`, closed-stream handling](../../lib_firmware/components/ctl_transport/src/ctl_transport.cpp#L431).
5. The initiator eventually returns `RETRY_EXHAUSTED` or `TIMEOUT`, although the responder may
   already have executed the operation.

D-077 says a repeated `OPEN` is how a lost response is recovered, but the current initiator never
returns to `OPEN` in this case. The existing lost-response test covers only a single-fragment
request, where the last fragment happens to be the `OPEN`.

#### Recommended correction

Require a bare `CLOSE COMPLETE` acknowledgement for **every response**, including a
single-fragment response. The responder retains and retransmits the response until that close is
received.

This makes the common exchange three frames rather than two, but it has important advantages:

- The same response reliability rule applies to every request size.
- Recovery does not re-execute the application operation.
- A lost response is retransmitted directly.
- A lost response acknowledgement is already handled naturally: the initiator's closed-stream
  memory can resend its final `CLOSE` when the response repeats.
- The state machine becomes simpler for future commands and object transfer.

This changes D-074/D-077 and therefore requires a new superseding decision plus a rewrite of the
current-state protocol document.

If retaining the two-frame optimization is mandatory, the alternative is an explicit
restart-from-`OPEN` state: after a response wait expires, the initiator must reset the request
transmit state and resend the entire request beginning with `OPEN`; the responder must reset the
same stream cleanly. That is substantially more complex and easier to get wrong.

Required regression tests:

- Multi-fragment request, single-fragment response lost once, then success.
- Multi-fragment request, single-fragment response repeatedly lost, then bounded explicit
  failure.
- Single- and multi-fragment responses with their final acknowledgement lost.
- The responder operation is executed exactly once when the response, rather than the request,
  is lost.

### P0 — The current API cannot guarantee that RT never waits for CTL

The four-frame bucket is useful rate limiting, but it is not an RT-priority scheduler.
`request()`, `on_frame()`, `poll()`, and `on_rt_sent()` can all call `service()` and transmit CTL
immediately. For example, `on_frame()` services queued CTL before returning:

- [`ctl_transport.cpp`, receive path](../../lib_firmware/components/ctl_transport/src/ctl_transport.cpp#L388)
- [`ctl_transport.cpp`, transmit service](../../lib_firmware/components/ctl_transport/src/ctl_transport.cpp#L939)

Consequently, the future radio-owner task can enter `on_frame()` or `poll()` just before an RT
deadline and synchronously send CTL first. The budget proves “no more than four CTL frames per
refill”; it does not prove “RT is always checked and sent first.” The firmware-glue text in §1.5
does not define an ordering strong enough to close that gap.

#### Recommended correction

Use a pull-style transmit interface:

1. `request()`, `on_frame()`, `cancel()`, and timer processing update state and queue work but do
   not send.
2. Expose `drain_tx(now_us, max_frames)` or `next_tx()`.
3. The single radio-owner task follows this order:
   1. Process queued receive events and timers without transmitting.
   2. Check and send due RT.
   3. Refill the CTL budget if RT was sent.
   4. Drain bounded CTL work.
4. `on_rt_sent()` refills accounting only; it does not send by itself.

This puts invariant 4 in one scheduler whose order can be tested directly. Add a host test in
which RT becomes due while ACKs, closes, and data retransmissions are queued, and prove the RT send
is observed first.

### P0 — D-076 and the PMK board matrix use the wrong ESP-NOW model

D-076 currently says that both endpoints must hold the same PMK and LMK and that mismatched PMKs
must prevent delivery:

- [`docs/00-decisions.md`, D-076](../../docs/00-decisions.md#L1927)

The pinned ESP-IDF v5.5.5 documentation says instead:

- The PMK encrypts the locally held LMK.
- The per-peer LMK encrypts the transmitted vendor action frame.
- An encrypted receiving peer must be configured with the same LMK.

See ESP-IDF's `docs/en/api-reference/network/esp_now.rst`, section **Security**, in the pinned
toolchain. Under that model, different local PMKs with the same LMK should not be expected to
break over-air interoperability.

#### Recommended correction

- Add a new decision superseding the incorrect claims in D-076; the decision log is append-only.
- Rewrite the current-state documentation and source comments that say PMKs must match.
- Keeping an explicit fixed public PMK is acceptable if deterministic local configuration is the
  goal, but it should be described as an explicit local LMK-wrapping setting, not a shared on-air
  interoperability key.
- Replace the board matrix with:
  - same LMK and different PMKs: encrypted unicast succeeds;
  - different LMKs: encrypted unicast fails;
  - no encrypted receiver peer: encrypted unicast fails;
  - broadcast continues independently throughout.

The board run should record the actual pinned-IDF behavior, but it should not declare failure when
the behavior matches Espressif's documented PMK/LMK separation.

## Important implementation findings

### P1 — The stream test suite is not registered with CTest

The component CMake file registers only `ctl_fragment_vector_test`:

- [`ctl_transport/CMakeLists.txt`](../../lib_firmware/components/ctl_transport/CMakeLists.txt#L21)

The 1,055-line
[`ctl_transport_test.cpp`](../../lib_firmware/components/ctl_transport/test/ctl_transport_test.cpp)
is not built or run by `make host-test`. A green repository test run therefore does not currently
exercise the transport state machine.

Register it with `obduck_add_host_test`, linking at least:

- `obduck_ctl_transport`
- `obduck_link_loopback`
- `obduck_vectors`

The test was compiled and run manually during this review: all 27 cases passed, including under
ASan/UBSan. That is useful evidence for the current cases, but CI registration is still required.

### P1 — NACK-driven retransmissions bypass the per-fragment retry limit

The four-retransmission check exists in the timer path:

- [`ctl_transport.cpp`, retransmission timers](../../lib_firmware/components/ctl_transport/src/ctl_transport.cpp#L786)

`on_nack()` marks a fragment due immediately, while `send_due_fragment()` checks only the total
stream-attempt bound. A peer can repeatedly NACK one fragment and cause more than four resends of
that fragment before the total-attempt bound closes the stream.

Check `fragment.sends` before every resend, regardless of whether it became due through an RTO or
a NACK. Add a test that repeatedly NACKs the same fragment without advancing the retransmit clock.

### P1 — A malformed CLOSE can be answered despite the no-answer rule

The receive-path comment says a `CLOSE` is never answered, even when malformed, but a malformed
frame that names an open stream always calls `finish(... MALFORMED, MALFORMED)` and queues a close:

- [`ctl_transport.cpp`, malformed-frame handling](../../lib_firmware/components/ctl_transport/src/ctl_transport.cpp#L404)

When a malformed frame has the `CLOSE` bit set, close the local stream as malformed without
transmitting a response. Add cases for a short close record and invalid flag combinations that
include `CLOSE`, both for known and unknown streams.

### P1 — Phase-specific frame validation is too permissive

The implementation parses frame shape but accepts several records in stream phases where they do
not have a valid protocol meaning:

- A bare `CLOSE COMPLETE` received while an initiator is waiting for a response is accepted as
  successful completion with an empty response.
- ACK and NACK records are accepted without checking whether this side is currently sending the
  message they refer to.
- An ACK can claim every response fragment and let the responder close without receiving the
  specified final bare `CLOSE`.
- `DATA|CLOSE` accepts failure close codes even though transport-level failures are specified as
  bare closes.

Add a normative role × phase × frame-kind table to the plan and protocol document. Each invalid
cell should say whether it is ignored or closes `MALFORMED`, and every cell should have a test.
At minimum, a request that expects a typed response must not turn `CLOSE COMPLETE` into a
successful empty response.

### P2 — A duplicate gap does not trigger another NACK

`nack_due` is set only when the fragment exposing a gap is new. If the first NACK is lost and the
same out-of-order fragment repeats, no new NACK is scheduled. RTO recovery still exists, so this
is not fatal, but it unnecessarily loses fast recovery.

Schedule a NACK whenever an accepted frame still demonstrates a gap, including a duplicate, while
allowing queued NACKs to coalesce.

### P2 — ACK wording and implementation disagree under budget pressure

D-077 says one ACK is sent for every accepted data frame. The implementation holds a boolean
`ack_due`, so several frames arriving while the transmit budget is empty coalesce into one
cumulative ACK. Coalescing is reasonable and preferable, but the normative language should allow
it explicitly instead of claiming an observable one-for-one behavior.

Suggested wording: every accepted non-final data fragment schedules a cumulative ACK; multiple
pending ACKs may coalesce into the newest cumulative/selective state.

### P2 — The long-response sender deadline starts too early

The responder starts the long-response deadline when the response is prepared, not when its first
fragment is successfully handed to the radio. The specification says the response deadline begins
with its first fragment. Normally the difference is small, but queue and budget pressure can make
it significant.

Set the response-send deadline when fragment zero is successfully sent for the first time.

## Dispatch-plan improvements

The proposed `ctl_dispatch` boundary is appropriate. Before implementation, make these validation
rules explicit and add tests for them:

- `CommandRequest.sender_id` must be exactly 16 bytes before comparison with the authenticated
  peer ID.
- `boot_nonce` must be exactly 16 bytes. Never copy a short value into a zero-initialized array,
  because that could turn malformed input into the all-zero GetStatus wildcard.
- `request_id` must be nonzero.
- Reject malformed protobuf, unacceptable trailing data, and an unset command oneof.
- Enforce that Echo is never critical; a critical flag and a matching `Envelope.critical=true`
  are still semantically invalid for Echo.
- Validate that a response type matches the request: GetStatus produces `StatusReport` or its
  defined refusal `CommandResult`; Echo produces `EchoResponse`.
- A radio mutation must return exactly `PERMISSION_DENIED`, with no mutation and no
  `state_revision` change, even when sender ID, request ID, boot nonce, and pairwise keys are all
  valid.
- Keep permission checks separate from authentication and from `CommandTarget` nonce/cache rules.

The storage statement in §1.3 should also be corrected. Generated nanopb reports
`obduck_ctl_CtlEnvelope_size == 1045`, not 1055. The current transport's 1051-byte final-message
capacity is enough. Add a compile-time assertion in `ctl_dispatch` that the generated maximum
envelope fits the transport, so future schema growth fails the build instead of becoming a runtime
surprise.

## Echo rate limiting

“At most 10 a second per peer” does not define a precise algorithm. A fixed window or token bucket
can permit 20 requests in a rolling one-second interval at a boundary, while an exact sliding
window needs more state. The intended behavior should be frozen before implementation.

There is also a system-level issue: ten maximum-size echoes per second from each of eight peers can
greatly exceed the global CTL budget. RT remains protected by the transport bucket, but useful CTL
work such as GetStatus can be starved.

Recommended policy:

- Specify a per-peer algorithm, preferably a fixed-storage token bucket.
- Add a small global diagnostic budget, or charge Echo tokens by response fragments/bytes rather
  than one token per request.
- Keep command/status traffic ahead of diagnostic Echo work.
- Test rate behavior at window boundaries and across multiple peers.

A global or cost-weighted limit would extend D-075/D-077 and should be recorded as a decision
rather than added silently in dispatch code.

## Firmware-glue improvements

### Reconcile §1.5 with WP4's queue decision

Section 1.5 proposes a dedicated SPSC CTL ring. WP4 later proposes one receive queue per plane with
different policies. Building both independently would create throwaway glue and could still leave
the shared raw `link_espnow` queue as the first overflow point.

Resolve the queue architecture before writing §1.5 and build a reusable radio runner:

- Raw Wi-Fi callback work remains minimal and non-blocking.
- Authentication happens before untrusted traffic can consume application-plane queue capacity
  where practical.
- RT/beacon queues use an explicit latest-wins policy.
- CTL uses bounded FIFO semantics and records overflow.
- Queued CTL items preserve arrival timestamps so deadline and latency measurements are not based
  only on when the sender task eventually drains them.
- Host tests cover overflow, wakeups, RT-first ordering, and shutdown/restart behavior.

### Make peer installation transactional

The planned helper installs a peer in both `RadioSession` and `EspNowLink`. At present,
`RadioSession::add_peer()` derives and commits its peer before `EspNowLink::add_peer()` can fail,
and RadioSession has no peer-removal rollback. A failure can leave the two tables inconsistent and
make retries report `DUPLICATE`.

Prefer one of:

1. Prepare/derive peer keys into a temporary value, install the native ESP-NOW peer, then commit
   the RadioSession peer.
2. Add a secure `RadioSession::remove_peer()` and roll back on native installation failure.

Test native-add failure, duplicate installation, rollback, LMK rotation, and replay-state reset.

## Bench and board-gate improvements

The bench is the right place to prove target behavior, but several gates need stronger pass
conditions.

### GetStatus

On a clean link, require all of the following:

- transport close code `COMPLETE`;
- a successfully decoded `StatusReport`;
- matching peer/Hub identity and current boot nonce;
- every request within 500 ms, with p50/p95/p99/max reported.

“Completes or fails explicitly within 500 ms” is not enough for the normal gate: a system where
every request times out explicitly would pass. Fault-injection cases can separately require a
bounded explicit failure.

### Mutation refusal

- First obtain the current nonce through GetStatus.
- Send a well-formed `SetStreaming` with the authenticated peer's sender ID and valid nonce.
- Require application status exactly `PERMISSION_DENIED`.
- Require streaming state and `state_revision` to remain unchanged.

### Stream accounting

Include peer and stream ID in open and completion records. At capture end, wait at least the
maximum applicable deadline and prove that every opened stream has exactly one terminal record.
Checking only records that happened to be emitted cannot detect orphaned streams.

### Radio and scheduler health

While sustained CTL runs alongside RT, require and report:

- RT p50/p95/p99/max inter-arrival and maximum gap;
- CTL latency and retransmission distributions;
- transport send failures;
- `link_espnow` `tx_no_mem`, `tx_refused`, and send-callback failures;
- receive-queue drops by plane;
- free-heap trend and stack high-water marks.

The pinned ESP-IDF documentation recommends avoiding sends too close together because send
callbacks can become disordered. The four-frame window should therefore be validated against
driver `NO_MEM`/failure counters, not only application completion.

### Loss tests

One fixed random seed is useful for reproducibility but not sufficient by itself. Add deterministic
cases for:

- each request and response fragment lost once;
- ACK, NACK, response, and final close loss;
- short burst loss;
- NACK loss followed by duplicate out-of-order data;
- repeated NACK of one fragment;
- budget exhaustion while control replies and retransmissions are queued;
- multiple deterministic random seeds.

## Plan and status-document cleanup

The execution plan is stale in several places:

- §1.1's D-077/D-078 commit is already present, but its final checkbox is still open.
- “What exists” still describes the pre-D-077 spec and provisional vectors.
- Class 13 currently contains 30 valid frames and 31 refusals, not 27 and 29.
- `radio_session` documentation still says the CTL transport is not built.
- The §1.3 maximum envelope size says 1055 bytes; generated nanopb says 1045.

Update these when the transport commit lands, but keep status cleanup separate from any new
protocol decision so the history remains understandable.

## Recommended revised execution order

1. **Protocol corrections**
   - Decide uniform response acknowledgement versus restart-from-`OPEN`.
   - Supersede the incorrect PMK claims and board expectation.
   - Define the role/phase/frame table and ACK coalescing behavior.
2. **Codec and transport CI**
   - Register `ctl_transport_test`.
   - Add the missing adversarial cases.
   - Fix NACK retry enforcement, malformed-CLOSE handling, and phase validation.
3. **RT-first scheduler and reusable glue**
   - Convert transport sending to pull/drain semantics.
   - Resolve the per-plane queue architecture.
   - Implement transactional peer installation.
4. **Dispatch**
   - Add strict protobuf and fixed-size field validation.
   - Implement Echo, GetStatus, exact mutation refusal, and client helpers.
5. **Bench**
   - Add pairwise configuration, commands, correlated records, strengthened gates, and corrected
     PMK/LMK cases.
6. **Board run and recording**
   - Run class 13 on both boards.
   - Run clean, loss, sustained-load, mutation, LMK, and PMK cases.
   - Record RAM per slot, total pool sizes, code size, latency, send failures, heap, queue drops,
     and what the run does not prove.

For reviewability, split the current planned “transport and dispatch” commit into smaller commits:

1. Protocol corrections and current-state documentation.
2. Fragment codec and vector runner.
3. Stream state machine and registered adversarial tests.
4. RT-first scheduler, queues, and peer-install helper.
5. Dispatch and client helpers.
6. Bench roles and host gates.
7. Board evidence and status records.

## Verification performed during this review

- `make host-test`: 42 of 42 registered test executables passed.
- The unregistered `ctl_transport_test.cpp` was compiled manually: 27 of 27 tests passed.
- The same stream suite passed under AddressSanitizer and UndefinedBehaviorSanitizer.
- The pinned ESP-IDF v5.5.5 `idf_compile_check` built `ctl_transport` successfully for ESP32-S3.
- `git diff --check` passed.
- No implementation or plan source files were changed as part of the review; this document is the
  only added artifact.

Passing the current tests establishes that the implemented happy paths and listed fault cases are
working. It does not resolve the protocol and scheduler gaps above, because the current test corpus
does not exercise them.
