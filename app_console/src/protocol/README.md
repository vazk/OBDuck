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
| `wire_guard.ts` | The checks the generated decoder does not make: wire-type strictness, the schema's bounds, varint sanity |
| `messages.ts` | The G2 payloads from `schema/usb.proto` |
| `commands.ts` | Step 7's `ExecuteCommand`: the `CommandRequest` builder and the refusals it makes, the `ExecuteCommandResponse` decoder, and the boot-nonce tracker |
| `authority.ts` | Which types may travel on which transport, who may ask for what, and what this build implements |
| `telemetry_sink.ts` | The Console's end of backpressure: one slot, latest wins |
| `usb_client.ts` | Request identity, the `Hello` gate, routing of responses and events, and `begin_execute_command()` |
| `pair_keys.ts` | The frozen pair-root KDF (docs/14, D-044): canonical peer order, the SHA-256 salt, and each edge's directional CTL keys, ESP-NOW LMK and join-proof keys; V1-B0 groundwork, nothing in a production flow calls it yet |
| `aead.ts` | ChaCha20-Poly1305 behind one seam, for classes 10 to 12, on `@noble/ciphers` (D-111), because Electron's BoringSSL has none. `aead_known_answer.ts` holds RFC 8439's known answer, which `aead.test.ts` runs under Node and `verify/host_check.ts` inside Electron |
| `admin_messages.ts` | The `obduck.admin` bodies of the V1 end-to-end envelopes, encoded by hand from docs/14's field tables (there is no `schema/admin.proto` yet), with a decoder as strict as the wire guard; the nested `obduck.ctl` messages go through the generated codec |
| `e2e_envelope.ts` | V1 classes 10 and 11, the Console's end: the purpose- and direction-separated keys, the envelope, the builders that refuse what a Console may not send, and D-098's reading of an answer: only a sealed answer that names this request settles anything. Library code; nothing in a production flow calls it yet, and `project_admin_key` is not in the secret store (V1-B2) |
| `srp6a.ts` | The V1 PAKE's SRP6a client (D-096): ESP-IDF's `esp_prov/security/srp6a.py` transcribed for the 3072-bit group and SHA-512, with the salt used as its 16 bytes and A always 384 bytes, matching `esp_srp.c`'s encodings byte for byte |
| `bootstrap_frame.ts` | V1 class 12's frame: header, fragmentation and reassembly, the malformed-frame rules, `DISCOVERY`, `PAKE_REJECT`, the transcript-bound key schedule and the sealed records |
| `bootstrap_client.ts` | The Console's end of class 12: the requester's lockstep, retransmission and attempt limits, the aborts on a bad B or M2, and sealed records once the PAKE completes. No I/O; nothing in a production flow calls it yet |
| `vector_corpus.ts` | Test support: reading the committed vector files |
| `e2e_corpus.ts` | Test support: reading classes 10 and 11, turning `fields` into messages and re-sealing a step |
| `exchange_corpus.ts` | Test support: reading `usb_exchanges_v1.json`, framing what a runner plays, and masking, re-encoding and comparing fields with a wire walker of its own |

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

**The authority table is not a UI convenience.** `begin_request` and `begin_execute_command`
refuse to emit `SetCanMode`, `SetDiagnosticPoller`, `ExecuteCommand` or the provisioning family
on a transport that is not a directly attached product USB interface, and
`expected_dispatch_refusal` states where the Hub's boundary is without taking transport
authentication as an input — D-048 in one function signature. Both are pinned by
`usb_authority_v1.json`, which the firmware dispatcher runs too. That file's
`implemented_in_g2` stays false for `ExecuteCommand`, which step 7 added after the gate;
`is_implemented_in_this_build()` is the G2 families plus `ExecuteCommand`, the same rule as the
firmware dispatcher's.

**One `ExecuteCommand`, one request id.** docs/17 makes the payload's `request_id` equal the
header's, so `begin_request` refuses the type and only `begin_execute_command` builds it: one
CSPRNG draw goes into both. The client learns the Hub's boot nonce from a `GetStatus` report
that succeeded, product or `ExecuteCommand`, and forgets it when a command that carried it is
refused `WRONG_STATE` with detail `NONE`, the answer D-083 gives docs/17's steps 3 to 5. A
`WRONG_STATE` with another detail (`HELLO_REQUIRED`, or the log commands' answer while the Hub has
no storage) says nothing about the nonce. Until it knows one, only `GetStatus` goes out, with the
wildcard.

## Generated code

`generated/` holds ts-proto output from `schema/control.proto` and `schema/usb.proto`, written
by `tools/gen_ts_proto.py` and committed so that a build needs neither protoc nor the
generator. `make schema-validate` fails when it is stale. The firmware's counterpart is nanopb
(D-059) behind the same two `.proto` files.

`messages.ts` is adapters over that output, not a second codec. It converts between the
generated types and this module's interfaces, and it applies what the generated code leaves
out. That last part is the reason this section is worth reading:

- **A known field with the wrong wire type is skipped by generated code**, because the
  protobuf specification permits it. This protocol refuses it (D-053).
- **Nothing generated enforces a length.** nanopb enforces every `max_size` and `max_count`
  from `schema/*.options` on the firmware, so the Console enforces the same numbers.
- **`BinaryWriter.uint32(-1)` wraps silently.** Encoding checks each integer's domain first.

All three live in `wire_guard.ts` and `generated/descriptors.ts`, and every decoder runs the
guard before decoding. Removing that call does not cause a type error; it quietly makes the
Console accept messages the firmware rejects.

One more correction lives in `messages.ts`: **ts-proto reads every enum as `int32`**, so a
status code, device kind, provisioning state or CAN mode at or above 2^31, which the guard
accepts as a 32-bit value, would decode as a negative number. Every decoder passes each enum
through `wire_uint32()`, which gives back the value on the wire.

One trap worth stating: a string's `max_size` in `schema/*.options` is the character budget
**plus one**, because nanopb's C array also holds a terminator. `descriptors.ts` emits the
budget, one less than the option.

The wire bytes stay anchored to `protoc --encode` output in `usb_messages_v1.json`, so both
endpoints are checked against the protobuf compiler rather than against each other.

## Tests

```
npm test
```

| File | What it proves |
|---|---|
| `framing.test.ts` | The committed vectors reproduce exactly; the failure corpus is discarded for the specified reason with the specified *first* error; COBS round-trips across the 254-byte run boundary; the reader's buffers never grow |
| `messages.test.ts` | Every payload vector decodes into the named fields and re-encodes to protoc's exact bytes; over-bound fields are refused, a bare `ResponseStatus` nested as the firmware's runner nests it; an unknown field from a newer minor is skipped; every enum at or above 2^31 decodes as the value on the wire |
| `commands.test.ts` | Wire-format class 9 (`command_authority_v1.json`): every local-USB command built to protoc's bytes or refused for its one fault, every answer decoded and re-encoded exactly, the boot nonce learned and forgotten scenario by scenario; the radio steps are left to the firmware with a count |
| `authority.test.ts` | The shared registry and authority corpus, the outbound guard, and what this build implements |
| `usb_client.test.ts` | Negotiation, request identity and retry, unsolicited-response rejection, version-mismatch reporting, telemetry coalescing, and `ExecuteCommand`'s id, sender, nonce and retry |
| `usb_exchanges.test.ts` | G2 items 4 to 6 (`usb_exchanges_v1.json`): every 1.0 request step built by the client to the corpus's bytes under its forced request ID, both retries returned as the same bytes, every answer decoded into its expected status, detail and fields, and again under every status a placeholder allows; the negotiation gate after every Hello. `../provisioning/usb_exchanges_session.test.ts` plays the same corpus to the provisioning session |
| `fuzz.test.ts` | 20 000 hostile streams with bounded buffers, guaranteed resynchronisation, and no response ever delivered for a request nobody made; 40 000 payloads up to 2048 bytes, mutated from `usb_messages_v1.json` or noise, across all 19 G2 decoders, each of which returns a message within every bound or null, never throws, and takes both paths; 40 000 mutated `ExecuteCommandResponse`s that decode within every bound or throw `CommandDecodeError` |
| `admin_envelope.test.ts` | Wire-format class 10 (`admin_envelope_v1.json`): the KDF; the seven envelopes byte for byte; every scenario step sealed under a Console key re-sealed to its bytes, tampering and header changes included; the Console's builders against every step, built exactly or refused for the step's reason; and every answer read as D-098 says: sealed and bound settles, plain or missing stays unknown, a replayed sealed answer settles nothing, `STATE_REVISION_MISMATCH` asks for `GetStatus` |
| `management_envelope.test.ts` | Wire-format class 11 (`management_envelope_v1.json`), by the same contract, for `InstallManagerPeer` |
| `provisioning_bootstrap.test.ts` | Wire-format class 12 (`provisioning_bootstrap_v1.json`): every SRP case byte for byte from code, salt, `a` and B, the wrong code and ESP-IDF's published anchor; the key schedule; every frame, sealed record, fragmentation, reassembly and malformed case; the client driven through every scenario, building each genuine request's exact frames and accepting each answer; and every requester case |
| `vector_corpus.test.ts` | The corpus is present and large enough that the loops above are not vacuous |

## Not built here

`UsbClient` takes its `sender_id` as an option, and `begin_execute_command()` refuses while it
is null. `ProvisionSession` passes the open project's Console ID (D-084 (4), `console_id_hex` in
`project.json`) as that option, in the Console's main process and in `provision_cli`; without an
open project, as for `provision_cli status`, it stays null. Nothing outside the tests calls
`begin_execute_command()` yet: there is no command user interface. Also not here: log transfer
(step 8), and the ESP-NOW RT decoder (never — that is firmware). The provisioning session and
the live view are in `../provisioning/` and `../main/`. `rollout/README.md`'s scope rule:
"useful later" is not a reason.
