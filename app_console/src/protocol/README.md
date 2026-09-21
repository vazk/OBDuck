# `src/protocol/` — the Console end of the MVP USB product protocol

The Console half of gate G2.
[`../../../docs/17-mvp-usb-protocol.md`](../../../docs/17-mvp-usb-protocol.md) is normative;
this implements it and proves it against
[`../../../schema/testvectors/`](../../../schema/testvectors).

The firmware half is
[`lib_firmware/components/usb_protocol`](../../../lib_firmware/components/usb_protocol). The
two run the same vector corpus because they are the two product-USB endpoints (D-051), and a
shared vector only one side executes does not close a gate.

## What is here

| Module | What it owns |
|---|---|
| `usb_constants.ts` | The frozen limits, flags, registry, status codes and field bounds |
| `framing.ts` | COBS, CRC-16/CCITT-FALSE, the 16-byte `UsbHeader`, the ordered validation, and `RecordReader` |
| `proto_wire.ts` | A bounded protobuf reader/writer — varint, fixed32, length-delimited, nothing else |
| `messages.ts` | The G2 payloads from `schema/usb.proto` |
| `authority.ts` | Which types may travel on which transport, and who may ask for what |
| `telemetry_sink.ts` | The Console's end of backpressure: one slot, latest wins |
| `usb_client.ts` | Request identity, the `Hello` gate, and routing of responses and events |
| `vector_corpus.ts` | Test support: reading the committed vector files |

## It owns no I/O

Bytes arrive through `UsbClient.consume()` and leave as `Uint8Array` records the caller
writes. That is what makes the whole of it testable without a serial port, and it keeps the
same separation `../serial/` keeps from the other side: that module reports what the OS says
is attached and never decides that a port is a Hub.

**Identifying an interface needs a probe, not a descriptor.**
`docs/17-mvp-usb-protocol.md` says interface descriptors must name the functions "so the
Console does not guess from serial-port order". On macOS `node-serialport` exposes no
`pnpId`, so no interface number and no interface name reach the Console, and the Hub's two
CDC interfaces are indistinguishable before one is opened. The Console therefore identifies
an interface by opening it, sending the harmless SLCAN version query first, and sending `Hello`
only if it did not answer as SLCAN (`src/serial/slcan_identification.ts`), using the grouping and probe order
`../serial/port_discovery.ts` already provides. The requirement is still correct for Linux,
Windows and anyone with a USB inspector; it is a specification defect only in stating it as
though it works everywhere. Recorded in the G2 section of
[`../../../rollout/MVP-PLAN-implementation-notes.md`](../../../rollout/MVP-PLAN-implementation-notes.md).

## Two rules that are not style choices

**Bounded fields fail, they do not truncate.** A `bytes` field longer than its `usb.options`
bound is a decode failure. A truncated device id that still compares equal to something is how
the wrong unit gets provisioned.

**The authority table is not a UI convenience.** `begin_request` refuses to emit
`SetCanMode`, `SetDiagnosticPoller`, `ExecuteCommand` or the provisioning family on a
transport that is not a directly attached product USB interface, and `expected_dispatch_refusal`
states where the Hub's boundary is without taking transport authentication as an input — D-048
in one function signature. Both are pinned by `usb_authority_v1.json`, which the firmware
dispatcher runs too.

## Generated code

There is none. `proto_wire.ts` is a hand-written bounded codec rather than `ts-proto` output,
because `versions.json` pins ts-proto but records that it is not yet a dependency, and its
firmware counterpart nanopb has an integration method that is still an open decision. The wire
bytes are anchored to `protoc --encode` output in `usb_messages_v1.json`, so both directions
are checked against the protobuf compiler rather than against the firmware. When ts-proto is
adopted it is verified against the same file.

## Tests

```
npm test
```

| File | What it proves |
|---|---|
| `framing.test.ts` | The committed vectors reproduce exactly; the failure corpus is discarded for the specified reason with the specified *first* error; COBS round-trips across the 254-byte run boundary; the reader's buffers never grow |
| `messages.test.ts` | Every payload vector decodes into the named fields and re-encodes to protoc's exact bytes; over-bound fields are refused; an unknown field from a newer minor is skipped |
| `authority.test.ts` | The shared registry and authority corpus, and the outbound guard |
| `usb_client.test.ts` | Negotiation, request identity and retry, unsolicited-response rejection, version-mismatch reporting, and telemetry coalescing |
| `fuzz.test.ts` | 20 000 hostile streams and 20 000 random payloads with bounded buffers, guaranteed resynchronisation, and no response ever delivered for a request nobody made |
| `vector_corpus.test.ts` | The corpus is present and large enough that the loops above are not vacuous |

## Not built here

Command execution (step 7), log transfer (step 8), the provisioning wizard and the live view
(step 6), and the ESP-NOW RT decoder (never — that is firmware). `rollout/README.md`'s scope
rule: "useful later" is not a reason.
