# `usb_protocol` — the MVP Console USB product protocol

The firmware half of gate G2. [`../../../docs/17-mvp-usb-protocol.md`](../../../docs/17-mvp-usb-protocol.md)
is normative; this component implements it and proves it against
[`../../../schema/testvectors/`](../../../schema/testvectors).

It is the device side of the link: it receives requests, answers them, and publishes events.
The Console side is [`app_console/src/protocol/`](../../../app_console/src/protocol), and the
two run the same vector corpus because they are the two product-USB endpoints (D-051).

## What is here

| Header | What it owns |
|---|---|
| `framing.hpp` | COBS, CRC-16/CCITT-FALSE, the 16-byte `UsbHeader`, the ordered receive validation, and `RecordReceiver` |
| `message_types.hpp` | The frozen message registry and the per-type properties the dispatcher enforces |
| `bounded.hpp` | The fixed-capacity bytes and string field types the payload structs are built from |
| `messages.hpp` | The G2 payloads from `schema/usb.proto`: response preamble, Hello, GetStatus, the provisioning transaction, telemetry. And step 7's `ExecuteCommand`: the shared `obduck.ctl.CommandRequest` and `ExecuteCommandResponse` |
| `dispatcher.hpp` | Authority, the negotiation gate, request idempotency, the provisioning state machine, and `ExecuteCommand`'s checks through `boot_identity::CommandTarget` |
| `telemetry.hpp` | The single-slot backpressure publisher |

## Three things that are not style choices

**It allocates nothing.** Every buffer is a fixed array sized from the frozen limits, so a
declared length can never become an allocation size — the specification's "must never allocate
based on an unvalidated length". `usb_fuzz_test` replaces global `operator new` and requires a
count of zero across the whole parse path, so a future change that sizes a buffer from a header
field fails a test instead of a bench.

**Validation order is part of the wire format.** Decoded length, magic, supported major,
flags/request-ID relationship, declared payload length, maximum length, then CRC. A record that
fails two checks reports the earlier one, which is why `validate_record()` records the first
failure and keeps going rather than returning at the first one: the specification also requires
a version-mismatch reply to a *structurally valid* Hello request with a *valid CRC* under an
unsupported major, and proving that needs the later checks to have run.

**The authority rules are a safety boundary.** `SetCanMode`, `SetDiagnosticPoller` and
`ExecuteCommand` are refused by any dispatcher not constructed for a directly attached USB
transport, and a Gauge is refused every Hub mutation *even when its transport authentication is
valid* (D-048, invariant 6). Both checks run before the payload is parsed and before any state
is touched, so a refusal cannot depend on the contents of a message the caller was not allowed
to send. `usb_authority_v1.json` pins the table; the Console runs the same file.

**Which device serves a Hub-only type** is `is_served_by()`. A Hub serves all of them. The
receive-only Bridge (D-069) serves the telemetry subscription - `SubscribeTelemetry`,
`UnsubscribeTelemetry`, `TelemetryEvent` - from the Hub's radio broadcast, and refuses every
other Hub-only type, `ExecuteCommand` first, as `UNSUPPORTED` with detail `HUB_ONLY`. A Gauge
serves none. The vector's `hub_only` column is unchanged; the Bridge exception is this
function's, and `usb_dispatcher_test` covers it.

**The live half of `GetStatus`** - whether RT is flowing, a fault found after boot, the uptime -
comes from an optional injected `StatusSource`, because only the running application knows it.
A reconnect discards a telemetry event the previous connection never collected by taking it,
the consumer's own operation, because the producer keeps publishing across the reconnect.

## What it deliberately does not own

- **Crypto.** The whole-object digest arrives through the `Digest` interface in
  `dispatcher.hpp`. Production injects SHA-256; the host tests inject a deterministic
  stand-in, because what is under test is that a commit whose digest does not match is
  refused, not the strength of the hash.
- **Storage.** Staging arrives through `StagingStore`. `MemoryStagingStore<N>` is for host
  tests and bring-up; firmware supplies a flash-backed one
  ([`provisioning::FlashStagingStore`](../provisioning/include/obduck/provisioning/staging_store.hpp)),
  and that store's `open_transaction`, `record_progress` and `recover_transaction` are what
  make a transaction survive a reboot. A staging failure is reported through the response's
  `human_detail`, naming the operation that failed.
- **Transport.** Nothing here opens a USB device, and nothing knows it is on USB. That is
  invariant 9 and it is what lets the whole gate be verified on a laptop.
- **The Hub's domain.** `ExecuteCommand` (step 7) is checked here, in `docs/17`'s order:
  authority, the payload, then the boot nonce and the result cache through
  `boot_identity::CommandTarget`, then the project revision. Only then does an injected
  `CommandExecutor` run the command, and its result is recorded in that boot-scoped cache, never
  in the dispatcher's per-connection one (D-082). Only a command that ran is recorded: a refusal
  before it runs, the project revision's included, is not (D-083). The recorded result carries a
  fingerprint of the request, so a reused request ID with another payload is still
  `REQUEST_ID_CONFLICT`, and a replay is rebuilt byte for byte. A dispatcher given no target and executor answers
  `ExecuteCommand` as not implemented, as a Gauge's and a Bridge's do.
- **Logs (step 8).** Their type numbers are in the registry and the
  dispatcher answers `UNSUPPORTED` for them, which is the fail-closed behaviour: a receiver
  never treats a type it cannot execute as a success.
- **SLCAN.** A separate CDC interface. It is never wrapped in this protocol and this protocol
  is never injected into it.

## Generated code

The payload codec is nanopb (D-059, D-065): `messages.cpp` converts between the typed structs
in `messages.hpp` and the generated `schema/generated/usb.pb.h`, and `pb_encode`/`pb_decode`
do the bytes. The bounds in `schema/usb.options` are what nanopb enforces — a bytes field over
its size, a string over its budget, a repeated field over its count, a wrong wire type, a
truncated varint — and they are the same numbers the typed structs are sized from, checked by
`tools/check_proto_options.py`. Nothing outside `messages.cpp` includes a nanopb header, which
is why the component links `obduck_nanopb` privately.

The wire bytes are anchored to `protoc --encode` output in
`schema/testvectors/usb_messages_v1.json`, so both this codec and the Console's are checked
against the protobuf compiler rather than against each other.

## Tests

```
make host-test
```

| Executable | What it proves |
|---|---|
| `usb_framing_test` | The committed vectors reproduce exactly; the failure corpus is discarded for the specified reason with the specified *first* error; COBS round-trips across the 254-byte run boundary; CRC catches every single-bit flip; the receiver resynchronises |
| `usb_messages_test` | Every payload vector decodes into the named fields and re-encodes to protoc's exact bytes; bounded fields over their limit are refused, not truncated; an unknown field from a newer minor is skipped |
| `usb_dispatcher_test` | The shared authority corpus; Hello negotiation across supported, newer-minor and unsupported-major; the full provisioning transaction including duplicate chunk, conflicting overlap, wrong target, rollback, bad digest, incomplete bundle, out of space, cable removal and duplicate commit |
| `usb_exchange_vector_test` | G2 items 4 to 6 from `usb_exchanges_v1.json`, the exchange corpus the Console runs too: every firmware scenario, step by step, against a Hub built as `product_stack` builds one, with flash staging, real SHA-256, the real activator and store, and reboots over the same simulated flash. Each step's status, detail, listed fields and resulting state are compared. It is registered in [`../provisioning/`](../provisioning/CMakeLists.txt), because it needs the activator and this component never depends on that one |
| `usb_command_test` | `ExecuteCommand` against a real `CommandTarget`: who may ask, malformed and mismatched requests, the zero-nonce `GetStatus`, zero and stale nonces refused before the cache, a captured command after a reboot, a target with no identity, the project revision, the state revision, byte-identical replays across a reconnect, `REQUEST_ID_CONFLICT`, eviction, and the dispatcher's own cache never answering one |
| `usb_telemetry_test` | Acquisition runs at full rate whatever the reader does; the next event is current state; the publisher does not grow |
| `usb_fuzz_test` | 200 000 hostile streams with bounded buffers and guaranteed resynchronisation; 60 000 mutations of the committed message vectors, all twenty G2 payloads up to the 2048-byte cap, each decoder accepting some, the 1024-byte chunk bound met from both sides; 8 000 mutated requests, re-framed with a valid CRC, into a dispatcher with staging, SHA-256 and a counting activator, which never activates and never changes the active configuration although commits reach the digest; zero allocations throughout |

The fuzzer was last built under `-fsanitize=address,undefined` before its G2 payload and
dispatcher fuzzes were rebuilt. That is a manual build, not a CTest target: see the G2 section of
[`../../../rollout/MVP-PLAN-implementation-notes.md`](../../../rollout/MVP-PLAN-implementation-notes.md)
for the exact command and for what a sanitizer job in CI would need.
