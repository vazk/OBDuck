# Final review of the MVP checkpoint

Date: 2026-09-20

Reviewed commit: `6602d72c639bc886b3ae3ccd679e5d1648e9c17e` on `main`, tag
`mvp-checkpoint-2026-09-20`. Every path below is relative to that commit's tree.

This document is the consolidated implementation review of the checkpoint described by
[`rollout/HANDOVER.md`](HANDOVER.md). It consolidates three review drafts written on the same day; the drafts were not kept.

It is an assessment, not a decision record. Protocol or scope decisions recommended here belong
in [`docs/00-decisions.md`](../docs/00-decisions.md), and plan changes belong in the rollout plan.

## Verification performed

The documented local CI run passed after ESP-IDF and Node 22.23.2 were loaded:

- 23 of 23 host C++ test executables passed.
- 123 schema tests passed.
- 193 Console tests passed.
- Console build and lint passed.
- Both ESP32-S3 product images built.
- `tools/check_proto_options.py` passed independently.
- `git diff --check` passed.

These are meaningful results for the implemented host-side scope. They do not demonstrate USB
CDC transport, CAN/TWAI behavior, ESP-NOW behavior, NVS or flash persistence, touch input,
physical display output, or any other hardware behavior. No board has run this code.

## Verdict

### Does the implementation make sense?

Yes. The major layers and invariants are coherent. Firmware logic is generally bounded and
allocation-conscious. Security and stale-data checks sit in sensible layers. Host-test seams,
external byte vectors, negative cases, allocation checks, and tests that were deliberately
proved capable of failing are all strong engineering choices.

### Is it reasonable?

Mostly. The caveat is that protocol infrastructure is much more mature than the vertical path
that carries the actual product risk. There is no complete flow through:

```text
Console
  -> USB CDC
  -> validated, persistent configuration
  -> Hub acquisition
  -> protected ESP-NOW
  -> physical Gauge display
```

The Hub application remains a scaffold, the display layer has never compiled, and most device
components are exercised only through host substitutes. The test count proves real properties,
but only for the part of the system that can currently run on a laptop.

### Is it overengineered?

The safety boundaries, stable identities, freshness rules, static limits, staging model, and
host-testable architecture are appropriate for a system attached to a moving vehicle.

The project has, however, carried alternatives beyond the point where their implementation cost
is visible. Handwritten protobuf mappings coexist with generated-but-unintegrated alternatives,
and the RT bench assumes a nanopb candidate that has not actually been designed against the
current acquisition-group model. Those are manageable transitional costs, but they should not
continue growing without explicit decisions.

## Immediate repository risk

### The checkpoint is not safely versioned

At review time, nearly the entire implementation was untracked or modified relative to a
documentation-only commit, and the repository had no configured remote. The exact reviewed
state therefore could not be reproduced from Git.

Make a checkpoint commit in logical pieces and push it before beginning corrective work. This
also allows the GitHub workflow to execute for the first time instead of relying solely on local
`make ci` runs.

## High-priority correctness findings

### 1. The signal-retirement path is broken end to end

Three defects meet in the first real slot retirement.

#### The generator and Gauge disagree on the tombstone format

The canonical generator emits a retired slot with `status`, `name`, `unit`, `type`, and
`retired_in` ([`canonical.py`](../tools/obduck_schema/canonical.py)). The Gauge parser recognizes no
`retired_in` key and returns `UNKNOWN_KEY`
([`dictionary.cpp`](../lib_firmware/components/gauge_ui/src/dictionary.cpp)).

The current firmware test fabricates a tombstone by changing only `status=active` to
`status=retired`, leaving fields that the generator omits and omitting the field the generator
writes ([`gauge_dictionary_test.cpp`](../lib_firmware/components/gauge_ui/test/gauge_dictionary_test.cpp)).
The test therefore does not exercise a real generated tombstone.

The field outcome is severe. Correct staged activation keeps an old dictionary on a Gauge that
rejects the new artifact, but the Hub then publishes under the newly activated dictionary
identifier. The Gauge bound to the old identifier drops every frame as unknown. The practical
result is a fleet of blank Gauges until Gauge firmware is updated to understand the generated
tombstone form. That is exactly the kind of phase-1 display failure the acceptance criteria are
intended to prevent.

#### The lock workflow blocks a legitimate retirement

The lock checker compares the `source` of an active locked entry with the newly retired signal,
whose source is empty. The prescribed `gen_schema.py --update-lock` operation runs that check
before updating the registry, so a legitimate retirement is rejected as a source change
([`lock.py`](../tools/obduck_schema/lock.py), [`gen_schema.py`](../tools/gen_schema.py)).

#### CI does not require the lock to record a new slot

A legal appended slot is accepted when it is absent from `slots.lock.json`. Generated artifacts
can be refreshed and committed without updating the lock, and CI does not report that lock as
stale. The durable append-only record then fails to record the newly issued slot.

#### Required fix

Fix the parser, generator workflow, and lock-currency rule together. Add an end-to-end fixture
that:

1. Starts from an active locked signal.
2. Retires it through the supported update command.
3. Produces the real canonical tombstone.
4. Parses it successfully in the Gauge.
5. Requires the updated lock to be committed.
6. Still prevents deletion, reuse, un-retirement, and identity changes.

### 2. Schema validation permits dictionaries the Gauge cannot consume

The wire format and Gauge enforce at most 16 slots per topic, while
[`model.py`](../tools/obduck_schema/model.py) still allows 32. Because issued slots are append-only,
accepting slot 16 or above creates a dictionary that cannot later be repaired by renumbering.

There are additional predictable producer/consumer mismatches:

- Python permits dictionary revisions through `uint32`; the Gauge parser accepts only `uint16`.
- Python does not enforce the Gauge's maximum of eight acquisition groups.
- Python identifiers are not bounded to the Gauge's fixed name-buffer lengths.

The producer must enforce every static consumer bound. A dictionary accepted by the canonical
toolchain should not be rejectable by all Gauges for a known size limit.

### 3. Provisioning transfers bytes but does not validate or activate a configuration

The USB specification requires `CommitProvision` to validate nested fields, permissions, schema
references, keys, hardware compatibility, and device limits before atomically switching the
active configuration ([`docs/17-mvp-usb-protocol.md`](../docs/17-mvp-usb-protocol.md)).

The dispatcher currently verifies the transferred length and digest, then copies only
`project_id` and `project_revision` into in-memory state
([`dispatcher.cpp`](../lib_firmware/components/usb_protocol/src/dispatcher.cpp)). It does not:

- Decode or validate the bundle body.
- Validate keys, permissions, references, or decoded-size limits.
- Check `target_hardware`.
- Perform factory stable-ID assignment and binding.
- Write an inactive persistent configuration slot.
- Activate the dictionary, roster, keys, telemetry plan, or layout.

The injected configuration supplies staging and digest interfaces but no bundle validator or
active-configuration store
([`dispatcher.hpp`](../lib_firmware/components/usb_protocol/include/obduck/usb_protocol/dispatcher.hpp)).

The framing and resumable byte transfer are implemented. Provisioning semantics and persistent
atomic activation are not. Step 5 cannot safely provision real fleet keys until that vertical
slice exists.

### 4. Passing product builds omit most shared protocol components

The Hub target builds `main` and `crypto`, while `main` requires only `link`
([`fw_hub/CMakeLists.txt`](../fw_hub/CMakeLists.txt),
[`fw_hub/main/CMakeLists.txt`](../fw_hub/main/CMakeLists.txt)). Its entry point remains the W0
logging scaffold ([`hub_main.cpp`](../fw_hub/main/hub_main.cpp)).

Consequently, a green Hub build does not compile `usb_protocol`, `nanopb`, `wire`, `beacon`,
`pair_keys`, or `boot_identity`. The Gauge reaches `wire` through `gauge_ui`, but still excludes
USB, nanopb, beacon, boot identity, and the display stack.

Add a durable ESP-IDF compile-check application or explicit compile-only dependencies for every
shippable component. Otherwise host-clean shared code can stop compiling under the target
compiler while both product builds remain green.

The generated nanopb sources are not currently compiled into both product images. Their
component CMake file is evaluated during requirements discovery, but neither product dependency
closure reaches the component. Defining an ESP-IDF component is not the same as compiling it
into an image.

### 5. Command identity is unsafe both after cache eviction and after a Console restart

#### An evicted retry executes again

The protocol promises that retrying a state-changing command returns its recorded result without
applying the command twice. After the 16-entry cache evicts an old request, however,
`CommandTarget::evaluate()` treats it as unseen and returns `ACCEPT_AND_EXECUTE`
([`boot_identity.cpp`](../lib_firmware/components/boot_identity/src/boot_identity.cpp)). The test
explicitly expects that result despite being named "without ever double applying"
([`boot_identity_test.cpp`](../lib_firmware/components/boot_identity/test/boot_identity_test.cpp)).

This can duplicate non-idempotent effects such as log markers. A bounded result cache needs a
bounded replay or sequence window. A known-old request whose result has been evicted may be
rejected, but must not be executed again.

#### A restarted Console can reuse a live boot's request ID

`UsbClient` increments request IDs only within the current process
([`usb_client.ts`](../app_console/src/protocol/usb_client.ts)). A Console restart begins again from
the configured initial ID, normally one. The Hub's boot-scoped cache matches sender identity,
Hub boot nonce, and request ID, but carries no command-payload fingerprint.

During one long Hub boot, a restarted Console can therefore send a new command under an old ID
and receive the cached result of a different command without the new command being examined.

A payload fingerprint would detect different payloads but would not distinguish an intentional
new repetition such as a second identical log marker. The protocol invariant must be that
command operation IDs are unique per `(sender_id, Hub boot_nonce)`, including across Console
process restarts. That likely requires persisted boot-scoped sequencing or a schema change that
adds a sufficiently large operation or Console-session identity. Decide this before step 7
implements command dispatch.

### 6. Epoch persistence cannot distinguish a fresh device from a storage failure

`EpochStore::load_epoch()` returns `false` to mean no epoch has ever been stored
([`nonce.hpp`](../lib_firmware/components/wire/include/obduck/wire/nonce.hpp)). `begin_boot()` treats
every false return as a fresh device and begins again from epoch 1
([`nonce.cpp`](../lib_firmware/components/wire/src/nonce.cpp)).

A production NVS implementation must distinguish `FOUND`, `NOT_FOUND`, and `ERROR`. Treating a
read or corruption error as `NOT_FOUND` can reuse an AEAD nonce under an unchanged key. Change
the interface before implementing the target store and halt transmission on storage error.

### 7. Partial acquisition-group updates can keep old values falsely fresh

Membership is the appropriate group-identity rule. Positional identity fails whenever a group
that is not due is omitted. Membership alone, however, does not define what an omitted member of
an emitted group means.

`SignalSnapshot::apply_group()` currently refreshes the group's age when any recognized member
is present, but overwrites only slots named by `present`
([`snapshot.cpp`](../lib_firmware/components/gauge_ui/src/snapshot.cpp)). If a group previously
carried A and B and later records contain only A, B retains its old value while A repeatedly
refreshes B's group age. B can remain visibly fresh indefinitely.

The correct rule is:

1. Identify the group from the membership of the present slots.
2. Clear `slot_has_value` for every active dictionary slot in that identified group.
3. Apply every slot set in `present`.
4. Refresh the group's age after the complete update.

This produces unambiguous behavior without adding wire bytes:

- A group absent from the frame retains its last sample and continues ageing.
- A group present with an omitted member clears that member immediately.
- A present member whose acquisition failed carries NaN and renders as no data.
- A present member with a normal value updates normally.

If every member failed, the group must still carry its membership bits with NaN values so the
receiver can identify the group. Add a test where one member disappears while a sibling in the
same group continues to update.

### 8. `TelemetryPublisher` is unsynchronized across its documented producer and consumer

The class says acquisition calls `publish()` and the USB writer calls `take()`, but all shared
state--including the full `TelemetryEvent`--is ordinary unsynchronized memory
([`telemetry.hpp`](../lib_firmware/components/usb_protocol/include/obduck/usb_protocol/telemetry.hpp),
[`telemetry.cpp`](../lib_firmware/components/usb_protocol/src/telemetry.cpp)).

If those calls run from different ESP-IDF tasks or cores, the program has a C++ data race and
may produce torn events or lost accounting. Either document and enforce single-task ownership or
use a critical section, length-one overwrite queue, or sequence-protected double buffer.

### 9. The Console opens negotiation on an unsuccessful Hello

[`usb_client.ts`](../app_console/src/protocol/usb_client.ts) assigns `negotiated` whenever a Hello
payload decodes, including replies carrying `INTERNAL_ERROR` or `UNSUPPORTED_MAJOR`. The firmware
opens its gate only on the successful path.

The existing unsupported-major test checks the status but not that `hello_completed` remains
false ([`usb_client.test.ts`](../app_console/src/protocol/usb_client.test.ts)). The client should
require `OK` and confirm that the advertised range covers the requested protocol version before
opening the gate.

### 10. The handwritten C++ protobuf reader accepts overflowing ten-byte varints

[`pb.cpp`](../lib_firmware/components/usb_protocol/src/pb.cpp) limits a varint to ten bytes but does
not require the tenth byte to contain only the one valid high bit. Values above `uint64` can
wrap during the unsigned shift and be accepted as smaller values.

Add shared C++ and TypeScript cases for the largest valid `uint64`, invalid tenth-byte high bits,
overlong encodings, and `uint32` overflow. The Console writer should also reject negative and
out-of-domain integer inputs before encoding them.

## Build and specification gaps

### Fresh CI does not install the schema toolchain dependency

The schema workflow selects the pinned Python and immediately invokes the schema targets without
installing [`tools/requirements.txt`](../tools/requirements.txt)
([`.github/workflows/ci.yml`](../.github/workflows/ci.yml)). The schema loader imports PyYAML, so a
fresh runner is not guaranteed to work even though the prepared development machine passes.

### The mbedTLS manifest is not enforced

The vendored mbedTLS copy carries a `MANIFEST.sha256`, but no script or test verifies it. Nanopb
vendoring has an executable integrity check; mbedTLS currently has only a manifest file. Add the
check to local and hosted CI.

### The canonical dictionary form is not fully specified

[`docs/14-wire-format.md`](../docs/14-wire-format.md) says the canonical lines use one fixed total
order but does not enumerate the exact header order, active and retired slot keys, per-slot key
order, three-digit index padding, boolean spellings, or the complete decimal grammar.

Those details currently live in [`canonical.py`](../tools/obduck_schema/canonical.py) and the
generated example. A second implementation cannot be written from the normative document alone.
Document the grammar and add cross-language conformance cases for active and retired slots.

### The planned RT bench lacks a comparable nanopb candidate

There is no nanopb RT message in `schema/`. The only candidate is pseudocode in
[`rollout/MVP.md`](MVP.md), and it carries parallel `values` and `age_ms` arrays,
effectively one age per value. The implemented fixed representation carries one age per
acquisition group.

The bench as currently written would therefore compare two data models, not two encodings of one
model. Before scheduling it, choose one of two honest paths:

1. Design and implement a group-based nanopb RT candidate, account for that implementation cost
   in the plan, and then bench it against the fixed representation; or
2. Record a decision selecting the already implemented fixed representation, and re-scope the
   bench to target timing, protected-packet behavior, memory, simultaneous RT/CTL load, and RF.

The fixed layout's roughly 105-byte full-topic size proves the fallback fits. It does not prove
what an equivalent group-based nanopb representation would cost. The current rollout plan says
the bench decides, so changing that order requires an explicit decision rather than a silent
shortcut.

## Transitional protobuf implementation

The repository currently contains:

- A handwritten C++ protobuf reader and handwritten USB message mappings used by the
  firmware-side host implementation.
- Generated nanopb C sources that are tested independently but not integrated into either
  product image.
- A handwritten TypeScript reader and message mappings used by the Console.
- A `ts-proto` version pin but no installed or generated TypeScript alternative.

This is not two active codecs in each product. Generated artifacts are ordinary schema outputs;
the technical debt is that the handwritten implementations duplicate schema semantics and are
intended to be temporary.

That is reasonable transitional scaffolding if it is removed soon. Before substantially
expanding the message set, either integrate nanopb and `ts-proto`, or explicitly retain the
handwritten implementations and remove the unused alternatives. Do not maintain every
representation indefinitely.

## Lower-priority hardening

### Secret-store durability and serialization

The secret store writes a fixed `.tmp` path and renames it atomically, but does not fsync the
file or directory ([`secret_store.ts`](../app_console/src/secret_store/secret_store.ts)). A power
loss after reported success can lose the update, and concurrent writers can collide on the same
temporary filename. Fix this before real project keys are entrusted to the store.

### Console request lifecycle

`UsbClient` does not enforce the negotiated pipelining cap and has no request timeout.
`connection_reset()` drops pending requests, so cross-reconnect retry must be retained above the
client or implemented explicitly. This is incomplete rather than presently wrong because the
main process does not yet drive the protocol.

### USB interface probing

Avoid sending product-protocol bytes blindly to a CDC interface that may be SLCAN. On platforms
where descriptors do not distinguish the ports, identify the SLCAN interface with a harmless
query before sending an OBDuck Hello record.

### COBS boundary corpus

The corpus covers a 254-byte nonzero run followed by zero, but not a decoded record ending
exactly on a 254-byte nonzero boundary. The current implementations agree, so this is not an
interoperability defect today; an exact terminal-boundary vector would make the contract clearer
for a third implementation.

### Documentation drift

Several comments and READMEs describe an earlier repository state: nanopb not installed,
protocol directories empty, obsolete package status, old component lists, and `PROJECT.md`
saying there is no firmware. Archive historical implementation notes by work package and keep a
short current-state index.

## Things not worth changing now

### Two-pass AEAD open

The crypto interface promises that authentication failure leaves the output buffer unchanged
([`crypto.hpp`](../lib_firmware/components/crypto/include/obduck/crypto/crypto.hpp)). That is an API
and transactional property, not a security boundary: a caller must ignore the buffer after a
failed open whether it contains old bytes, zeros, or unspecified output.

A one-pass API with output explicitly unspecified on failure would be simpler. However, the
current behavior is implemented, documented, tested, and not blocking the MVP. Defer the change
because it has low current value and would alter an established contract, not because it awaits
a performance optimization result.

### Crypto fail-stop behavior

`std::abort()` on a supposedly infallible cryptographic primitive failure is defensible for a
device in a car. Widening the affected `void` functions to return `bool` is useful only when
callers have a defined safe recovery action. It is not a current priority.

### Quadratic RT group lookup

`RtReader::group_at()` walking from the start is insignificant at the eight-group bound unless
target evidence proves otherwise.

### Different vendoring directory conventions

The differing mbedTLS and nanopb directory conventions are cosmetic. The missing mbedTLS
integrity check matters; matching directory shapes does not.

## Parallel execution plan

The work should not be treated as one serial queue. In particular, the multi-week provisioning
slice must not block verified small fixes, and display bring-up does not depend on USB
provisioning work.

### Lane A — checkpoint and small correctness fixes

Start immediately:

1. Commit and push the checkpoint.
2. Fix the 16-slot and all other schema/Gauge bound mismatches.
3. Fix the generated tombstone parser and the retirement lock workflow.
4. Require `slots.lock.json` to be current in CI.
5. Fix Hello negotiation and protobuf integer validation.
6. Change epoch loading to a tri-state result.
7. Correct command-cache eviction semantics and record the boot-scoped command-ID decision.
8. Install Python requirements and verify the mbedTLS manifest in CI.
9. Add ESP-IDF compile coverage for every shippable shared component.
10. Specify the canonical dictionary grammar completely.

### Lane B — physical Gauge bring-up

Start the same day, independently of Lane A where paths do not overlap:

1. Confirm the board schematic and fill the pin map.
2. Record and install the display component versions.
3. Compile the currently excluded display sources.
4. Run the Gauge application on the boards already on hand.
5. Validate panel initialization, touch behavior, pixel shifting, and stale/no-data rendering.

This is the highest-risk uncompiled code in the repository and should not sit behind unrelated
protocol work.

### Lane C — real provisioning vertical slice

Begin after the checkpoint, while the smaller fixes and display work continue:

1. Define the serialized per-device bundle contents.
2. Add bounded decoding and semantic validation.
3. Add flash-backed inactive staging and persistent transaction metadata.
4. Add an active-configuration store with atomic switch and recovery behavior.
5. Inject real SHA-256 and validate target hardware, stable IDs, permissions, keys, references,
   and limits.
6. Drive the transaction with a host CLI before building the Console wizard.
7. Prove power-loss behavior around every activation boundary.

### Lane D — RT decision and protocol bench preparation

Proceed in parallel at the decision/design level:

1. Decide whether implementing a semantically equivalent group-based nanopb candidate is worth
   its cost.
2. Either implement that candidate or record selection of the fixed representation.
3. Correct the protocol-bench plan so it measures comparable representations or explicitly
   measures only the selected stack.
4. Run the two-board timing, memory, protected-packet, simultaneous-load, and RF tests.
5. Record the final RT decision and remove unused product paths.

### Lane E — later hardening and cleanup

Before real project secrets and regular device management:

1. Synchronize `TelemetryPublisher` according to the chosen task ownership model.
2. Implement the selected partial-group clearing rule and its tests.
3. Harden secret-store durability and writer serialization.
4. Complete Console timeouts, negotiated pipelining, and reconnect behavior.
5. Integrate one production protobuf path per endpoint and remove transitional duplication.
6. Add the remaining boundary vectors and refresh stale documentation.

## Final conclusion

The checkpoint is a strong protocol-and-tooling foundation, not yet an integrated MVP. The code
is generally thoughtful rather than gratuitously complex, but its green checks currently say
more about host-side contracts than about the product path.

The immediate goal should be to preserve the work in version control, close the irreversible
schema and command-identity traps, compile and run the display hardware in parallel, and then
build one real provisioning-to-persistence vertical slice. At the same time, the RT plan must
acknowledge that the nanopb candidate is not yet an equivalent implementation. Once those pieces
are explicit, the existing test discipline provides a good base for completing the MVP without
carrying unnecessary alternatives forward.
