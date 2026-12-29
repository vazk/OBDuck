# MVP Console USB product protocol

## Scope and authority

This document is normative for the MVP product USB link between the Console and a directly
connected Hub, Gauge or receive-only Bridge (D-069). It specifies framing, versioning, message surfaces, provisioning,
resume behavior, and failure handling.

It does **not** specify SLCAN. On the Hub, these are separate logical USB-CDC interfaces:

| Interface | Protocol | Purpose |
|---|---|---|
| Console product CDC | This document: COBS records carrying bounded protobuf payloads | Device/project management, decoded live data, logs, local controls |
| Raw-CAN CDC | LAWICEL SLCAN | Existing CAN tools |

SLCAN is never wrapped in this protocol, and product messages are never injected into the
SLCAN stream. A Gauge exposes only the Console product interface, on the S3's built-in USB-Serial-JTAG port,
whose descriptors the chip fixes (D-070); `Hello` identifies it. Where a device exposes more than
one interface, the descriptors must name the functions so the Console does not guess from
serial-port order. In MVP builds, which function an interface carries is chosen at build time: a
product image puts the Console product protocol on the interface named here, and SLCAN takes the
Hub's second interface when it is built (D-093).

MVP authorizes secret provisioning through direct physical USB possession. The USB stream is
not encrypted. The Console stores secrets in the OS protected credential store; project
files contain references, not raw keys. `provision_cli`'s headless bench project is the one
exception: plain Node has no OS store, so it keeps its secrets in a file with mode 0600, and only
bench and development projects do this (D-093). Production flash encryption and Secure Boot are V1,
so an MVP device is explicitly a development unit whose flash must not be treated as
extraction-resistant.

## Record framing — frozen v1

Each wire record is:

```text
COBS(decoded_record) || 0x00
```

`decoded_record` is:

```text
+--------------------+----------------------+------------------+
| UsbHeader   16 B   | payload  0..2048 B  | CRC-16     2 B   |
+--------------------+----------------------+------------------+
```

All multi-byte integers are little-endian.

### `UsbHeader`

| Off | Size | Field | Rule |
|---|---:|---|---|
| 0 | u8 | `magic_0` | ASCII `O`, `0x4f`, frozen |
| 1 | u8 | `magic_1` | ASCII `D`, `0x44`, frozen |
| 2 | u8 | `major` | `1` for this protocol |
| 3 | u8 | `minor` | `0` initially |
| 4 | u16 | `message_type` | Registry below |
| 6 | u16 | `flags` | Exactly one of request/response/event |
| 8 | u32 | `request_id` | Nonzero for request/response; zero for events |
| 12 | u32 | `payload_length` | `0..2048`, exact bytes following the header |

Flags:

| Bit | Name | Meaning |
|---:|---|---|
| 0 | `REQUEST` | Console-to-device request |
| 1 | `RESPONSE` | Device response; same type and request ID |
| 2 | `EVENT` | Unsolicited device event; request ID is zero |
| 3–15 | reserved | zero on transmit; reject if set in protocol major 1 |

The CRC is **CRC-16/CCITT-FALSE** over `UsbHeader || payload`: polynomial `0x1021`, initial
value `0xffff`, no input/output reflection, final XOR `0x0000`. The resulting `u16` is
appended little-endian before COBS encoding. CRC detects accidental corruption and supplies
no authentication.

The receiver accumulates until `0x00`, COBS-decodes, and then validates, in order: decoded
length at least 18, magic, supported major, flags/request-ID relationship, declared payload
length, maximum length, and CRC. It discards an empty delimiter, malformed COBS, oversized
record, or bad CRC and resumes at the next delimiter. It must never allocate based on an
unvalidated length.

The decoded record is at most **2066 bytes**. Its maximum COBS form is **2075 bytes**, or
2076 including the delimiter. Implementations use fixed buffers and, after reaching the
encoded limit without a delimiter, discard through the next delimiter. Protobuf payload
definitions live in `schema/usb.proto`; nanopb options bound every `bytes`, `string`, and
repeated field. Protobuf is the payload encoding, not the record delimiter.

### Framing vector 1

A payload-free `Hello` request with `request_id = 1` is:

| Form | Hex |
|---|---|
| Header | `4f440100010001000100000000000000` |
| CRC value | `0x7e01` |
| Decoded record, CRC little-endian | `4f440100010001000100000000000000017e` |
| Complete COBS wire record | `044f440102010201020101010101010103017e00` |

The machine-readable vector is
[`../schema/testvectors/usb_framing_v1.json`](../schema/testvectors/usb_framing_v1.json).

## Version behavior

The record envelope—COBS delimiter, 16-byte header offsets, CRC algorithm, and `Hello` type
`0x0001`—is bootstrap-stable across protocol majors. A future major may replace payload
schemas and the rest of the message registry, but not the envelope needed to report a
version mismatch.

`Hello` is the first request after opening a port. Its response reports device kind, hardware
revision, firmware version, supported product-protocol major/minor range, provisioning state,
factory Wi-Fi MAC, stable device ID if assigned, active project ID/revision if assigned, and
size/capability limits. A device whose stored configuration fails validation at boot reports
provisioning state `FAULTED`, with the project ID and revision it keeps, and needs provisioning
again (D-087).

- Unknown magic: discard silently.
- Unsupported major: process no payload. If and only if the record is a structurally valid
  `Hello` request with a valid CRC, return a `Hello` response using the device's highest
  supported major, `UNSUPPORTED_MAJOR`, and its supported major/minor range. It also carries the
  device kind, hardware string and firmware version. It carries no other field, and nor does any
  other refusal outside `ExecuteCommand` (D-083, D-090). Discard other message types under an
  unsupported major. A Console whose major the device does not support reports the device's
  supported range and sends nothing further on that connection.
- Same major and newer minor: a receiver skips field numbers it does not know, refuses a known
  field with the wrong wire type or out of its bound, and answers an unknown message type
  `UNSUPPORTED` (`UNKNOWN_MESSAGE_TYPE`) (D-053).
- The Console must finish `Hello` negotiation before any state-changing request, and a device
  refuses one sent earlier with `WRONG_STATE` (`HELLO_REQUIRED`). Queries, `GetStatus` and
  `GetProvisionStatus` included, are answered before it. A second `Hello` on one connection is a
  query answered from current state: it changes nothing, the subscription and the cache included
  (D-090). The header's version fields decide negotiation; the payload's are informational.

`HelloResponse.hardware_revision` is the device's hardware string, the one its bundle names in
`hardware` and its manifest in `target_hardware`, at most 32 characters (D-093).

### Enum fields

Every protobuf enum field is the unsigned 32-bit value of its varint. A value above 2^32 − 1 is
malformed and refuses its message, as on a `uint32` field, the ten-byte form protobuf writes for a
negative number included. A value with no name in the receiver's schema is unknown: never a known
value, never zero, never success. A newer minor may add values (D-053), so each field handles an
unknown one by its row below rather than refusing the message (D-091).

| Field | Read by | An unknown value is |
|---|---|---|
| `ResponseStatus.status`, `CommandResult.status` | Console; Gauge on the radio | A refusal, shown as "status N" |
| `HelloResponse.device_kind` | Console | A device the Console provisions nothing on, shown as "kind N" |
| `HelloResponse.provisioning_state`, `GetStatusResponse.provisioning_state` | Console | Never healthy: the Console begins no transaction and shows "state N" |
| `StatusReport.can_mode` | Console over USB; Gauge over the radio | Shown as unknown, never as listen-only |
| `ProvisioningBundle.role` | Device at commit | Refused, `WRONG_TARGET` |
| `RosterEntry.role` | Hub at commit | Refused, `BUNDLE_CONTENT_INVALID` (`ROSTER_ROLE_INVALID`) |
| `AddLogMarkerCommand.kind` | Hub, once it has log storage | Stored as its number, never acted on |
| `LogStatus.stop_reason` | Console | Shown as its number |
| `DeviceInfo.role` | Not consumed yet | Informational: authority comes from the roster (invariant 6) |
| `ObjectManifest.object_type` | V1 object receiver | Refused, `UNSUPPORTED` |

`detail_code` is a `uint32`, not an enum.

## Request, response, and event rules

The Console draws a nonzero `request_id` at random from a cryptographically secure source for
every request and keeps no counter (D-064). The response repeats the request's type and ID.
At most one provisioning mutation, one object transfer and one log-read session may be active
on a device; ordinary queries may be pipelined up to the device-advertised limit, which is one
if omitted.

Retries use the same request ID and identical payload. The device keeps a bounded cache of
recent results for state-changing requests and MAY answer a retry from it; a cache miss
executes the request again, which is safe because every state-changing operation is
idempotent by domain state (D-064). The cache is an optimisation, never the mechanism that
prevents a double apply. A request ID reused with a different payload, or under another
message type, returns `REQUEST_ID_CONFLICT` while the cache holds the first. Each request uses
exactly one of two caches (D-082):

- **`ExecuteCommand`** uses the Hub's boot-scoped result cache, keyed by `(Console sender_id,
  boot_nonce, request_id)` and consulted only after the boot nonce is checked. It survives a
  USB reconnect and is cleared at boot. The boot nonce, not the cache, is what rejects a
  command from a previous Hub boot.
- **Every other state-changing request**, the provisioning transaction, the object
  transfer and the telemetry subscription, uses a per-connection cache. An entry is found by request ID and holds the
  message type and a fingerprint of at least 64 bits over the type and payload. A request whose
  type and fingerprint match an entry gets that entry's answer, byte for byte; one whose type or
  fingerprint differs is `REQUEST_ID_CONFLICT` (`NONE`) and leaves the entry in place. The cache
  records every answer a request's handler gave, refusals included, and no dispatcher refusal
  and no conflict. It holds at least the last such answer, MVP firmware four, and is cleared
  when the connection ends (D-090). Provisioning and object transaction IDs provide
  persistence across reconnects.

Every response payload begins semantically with:

```text
status_code
detail_code
human_detail      // optional, bounded, diagnostic only
```

Logic never branches on `human_detail`. Stable top-level status codes are:

| Code | Meaning |
|---:|---|
| 0 | `OK` |
| 1 | `INVALID_ARGUMENT` |
| 2 | `UNSUPPORTED` |
| 3 | `WRONG_STATE` |
| 4 | `PERMISSION_DENIED` |
| 5 | `BUSY` |
| 6 | `NOT_FOUND` |
| 7 | `INTEGRITY_FAILED` |
| 8 | `OUT_OF_SPACE` |
| 9 | `REQUEST_ID_CONFLICT` |
| 10 | `UNSUPPORTED_MAJOR` |
| 11 | `INTERNAL_ERROR` |

Every `OK` answer carries detail `NONE`. A response field, not the detail, says which kind of
success it was: duplicate, resumed, already active, nothing to clear, not subscribed (D-090).

Timeout is a Console-side outcome, not a fabricated device response. The Console reports it
explicitly and may retry only idempotently as described above.

### Refusal codes

A device answers every refusal with the status and detail below, and where several rules fail,
with the first in the order the case table lists them (D-090). A refusal carries the preamble
alone, except an `ExecuteCommand` refused from its step 2 on (§ *Live telemetry and commands*)
and an `UNSUPPORTED_MAJOR` `Hello` (§ *Version behavior*). Logic branches on a detail only
together with its status, and a detail a receiver does not know leaves that status's general
handling in place. `human_detail` is free text of at most 96 characters, and nothing compares it.

| Status | Used when |
|---|---|
| `INVALID_ARGUMENT` | The request is wrong whatever the device holds: a malformed field, a wrong target, a size or digest that disagrees with the manifest, or bundle content |
| `UNSUPPORTED` | The type, format or feature does not exist on this device or build |
| `WRONG_STATE` | The request could be right, but the device's state forbids it now: `Hello` not done, a rollback, an incomplete transfer, no valid configuration |
| `PERMISSION_DENIED` | This transport or this peer may not send the type (D-047, D-048) |
| `BUSY` | The one staging slot holds another transaction |
| `NOT_FOUND` | The request names a transaction the device does not stage |
| `INTEGRITY_FAILED` | Bytes or a hash the device holds disagree with what was sent: an overlap, the staged SHA-256, or the dictionary |
| `OUT_OF_SPACE` | The bundle cannot fit |
| `REQUEST_ID_CONFLICT` | A request ID reused with another payload or type while the cache holds the first |
| `UNSUPPORTED_MAJOR` | A `Hello` under a major the device does not support |
| `INTERNAL_ERROR` | The device itself failed; `human_detail` names the step |

The detail registry is append-only. `schema/testvectors/usb_authority_v1.json` is its
machine-readable form, and both endpoints are checked against it. V1's vector classes 10, 11
and 16 list the codes they use, and `tools/tests/test_v1_vectors.py` checks that this table,
`usb_authority_v1.json` and those classes agree.

| Code | Detail | Meaning |
|---:|---|---|
| 0 | `NONE` | No further detail. Every `OK` answer carries it |
| 1 | `LOCAL_USB_ONLY` | The type exists only on a directly attached USB interface |
| 2 | `GAUGE_MAY_NOT_MUTATE` | A Gauge peer sent a state-changing type |
| 3 | `HUB_ONLY` | A Hub-only type this device kind does not serve |
| 4 | `NOT_IMPLEMENTED_IN_THIS_BUILD` | Registered, and this build does not implement it |
| 5 | `HELLO_REQUIRED` | A state-changing request before `Hello` on this connection |
| 6 | `MALFORMED_PAYLOAD` | A payload or a staged bundle that does not decode, or a manifest declaring no bytes |
| 7 | `WRONG_TARGET` | Another device, role, hardware string or project |
| 8 | `UNSUPPORTED_BUNDLE_FORMAT` | A bundle format this device does not read |
| 9 | `ROLLBACK_REVISION` | A revision below the active or kept one |
| 10 | `BUNDLE_TOO_LARGE` | Above `max_bundle_bytes`, or above the decode buffer |
| 11 | `TRANSACTION_BUSY` | Another transaction holds the staging slot |
| 12 | `NO_TRANSACTION` | Nothing is staged |
| 13 | `TRANSACTION_MISMATCH` | Another transaction is staged |
| 14 | `NON_CONTIGUOUS_CHUNK` | A chunk neither at the next offset nor at the previous one |
| 15 | `OVERLAP_CONFLICT` | The previous offset with other bytes or another length |
| 16 | `INCOMPLETE_BUNDLE` | A commit before the declared size has arrived |
| 17 | `DIGEST_MISMATCH` | A SHA-256 that is not the manifest's |
| 18 | `DECLARED_SIZE_MISMATCH` | A size, or a chunk's end, that is not the manifest's |
| 19 | `DICTIONARY_MISMATCH` | Another signal dictionary than the active one |
| 20 | `RATE_REQUIRED` | `requested_hz` is 0 |
| 21 | `INVALID_IDENTIFIER` | An identifier or digest of the wrong length |
| 22 | `UNKNOWN_MESSAGE_TYPE` | A type with no registry entry, or a command with none set |
| 23 | `BUNDLE_CONTENT_INVALID` | A bundle content rule; `human_detail` names it |
| 24 | `CONFIGURATION_STORE_FAILED` | An acceptable bundle that could not be persisted |
| 25 | `OBJECT_TYPE_UNSUPPORTED` | An object type this device does not take (D-094) |
| 26 | `NOT_PROVISIONED` | An object transfer to a device with no active, valid configuration: factory or `FAULTED` (D-094) |
| 27 | `DISPLAY_UNAVAILABLE` | No display is running, so the Gauge takes no layout and cannot identify (D-094) |
| 28 | `ENVELOPE_AUTH_FAILED` | V1: an end-to-end envelope whose tag does not verify under the purpose's key (D-097) |
| 29 | `CHALLENGE_UNKNOWN` | V1: a challenge the target did not issue, or one already consumed or evicted |
| 30 | `CHALLENGE_EXPIRED` | V1: a challenge used after its expiry on the target's uptime |
| 31 | `DEADLINE_EXPIRED` | V1: a deadline or pending-record expiry already past on the target's uptime |
| 32 | `DEADLINE_TOO_FAR` | V1: a deadline or expiry further ahead than its bound |
| 33 | `STATE_REVISION_MISMATCH` | V1: a runtime command composed against another state revision |
| 34 | `REVISION_CONFLICT` | V1: a current revision that is not the target's active one |
| 35 | `TRANSACTION_CONFLICT` | V1: a pending transaction's ID with other content |
| 36 | `MEMBER_CONFLICT` | V1: an ID, MAC or address an active member already holds |
| 37 | `BASE_CONFIGURATION_MISMATCH` | V1: a patch whose base is not the Gauge's partial configuration |
| 38 | `ALREADY_APPLIED` | Registered by D-097 and never sent: an already-applied answer is `OK` / `NONE` with an `already_applied` field (D-098) |
| 39 | `JOIN_PROOF_INVALID` | V1: a join proof whose tag does not verify |

Codes 25 to 27 belong to the object transfer and `IdentifyGauge` (D-094). Codes 28 to 39 belong
to V1's end-to-end envelopes and join proof, `14-wire-format.md` § *V1 end-to-end envelopes —
frozen* and § *V1 join proof — frozen* (D-097); no MVP USB request answers them.

The dispatcher's checks come first, in this order, before any request's own:

| # | Case | Status / detail |
|---|---|---|
| D1 | `Hello` under an unsupported major | `UNSUPPORTED_MAJOR` / `NONE` |
| D2 | A type with no registry entry | `UNSUPPORTED` / `UNKNOWN_MESSAGE_TYPE` |
| D3 | A local-only type on a radio-facing dispatcher | `PERMISSION_DENIED` / `LOCAL_USB_ONLY` |
| D4 | A state-changing type from a Gauge peer | `PERMISSION_DENIED` / `GAUGE_MAY_NOT_MUTATE` |
| D5 | A Hub-only type on a device that does not serve it | `UNSUPPORTED` / `HUB_ONLY` |
| D6 | A registered type this build does not implement | `UNSUPPORTED` / `NOT_IMPLEMENTED_IN_THIS_BUILD` |
| D7 | A state-changing type before `Hello` | `WRONG_STATE` / `HELLO_REQUIRED` |
| D8 | A reused request ID with another type or payload | `REQUEST_ID_CONFLICT` / `NONE` |

Then each request's own, in order. "Staging" is what is staged after the refusal: as it was,
none, or dropped (D-085). A payload that does not decode is `INVALID_ARGUMENT`
(`MALFORMED_PAYLOAD`) for every request.

| # | Request and case | Status / detail | Staging |
|---|---|---|---|
| B1 | Begin: payload does not decode | `INVALID_ARGUMENT` / `MALFORMED_PAYLOAD` | as was |
| B2 | Begin: transaction ID not 16 bytes, no manifest, or manifest SHA-256 not 32 bytes | `INVALID_ARGUMENT` / `INVALID_IDENTIFIER` | as was |
| B3 | Begin: `target_device_id` or `project_id` not 16 bytes, on any device | `INVALID_ARGUMENT` / `INVALID_IDENTIFIER` | as was |
| B4 | Begin: unsupported bundle format | `UNSUPPORTED` / `UNSUPPORTED_BUNDLE_FORMAT` | as was |
| B5 | Begin: another target device ID | `INVALID_ARGUMENT` / `WRONG_TARGET` | as was |
| B6 | Begin: `target_hardware` is not the hardware string `Hello` reports | `INVALID_ARGUMENT` / `WRONG_TARGET` | as was |
| B7 | Begin: another project, on a provisioned or `FAULTED` device (D-086) | `INVALID_ARGUMENT` / `WRONG_TARGET` | as was |
| B8 | Begin: revision below the active or kept revision | `WRONG_STATE` / `ROLLBACK_REVISION` | as was |
| B9 | Begin: `encoded_size` is 0 | `INVALID_ARGUMENT` / `MALFORMED_PAYLOAD` | as was |
| B10 | Begin: `encoded_size` above `max_bundle_bytes` | `OUT_OF_SPACE` / `BUNDLE_TOO_LARGE` | as was |
| B11 | Begin: another transaction pending, `replace_pending` false | `BUSY` / `TRANSACTION_BUSY` | as was |
| B12 | Begin: the pending transaction's ID with another SHA-256 | `BUSY` / `TRANSACTION_BUSY` | as was |
| B13 | Begin: the staging slot cannot open | `INTERNAL_ERROR` / `NONE` | none |
| C1 | Chunk: nothing staged | `NOT_FOUND` / `NO_TRANSACTION` | none |
| C2 | Chunk: transaction ID not 16 bytes | `INVALID_ARGUMENT` / `INVALID_IDENTIFIER` | as was |
| C3 | Chunk: another transaction staged | `NOT_FOUND` / `TRANSACTION_MISMATCH` | as was |
| C4 | Chunk: data empty, or more than `max_provision_chunk` | `INVALID_ARGUMENT` / `MALFORMED_PAYLOAD` | as was |
| C5 | Chunk: at the next offset, its end past the declared size | `INVALID_ARGUMENT` / `DECLARED_SIZE_MISMATCH` | as was |
| C6 | Chunk: the previous offset with other bytes or another length | `INTEGRITY_FAILED` / `OVERLAP_CONFLICT` | as was |
| C7 | Chunk: neither the next offset nor the previous one | `INVALID_ARGUMENT` / `NON_CONTIGUOUS_CHUNK` | as was |
| C8 | Chunk: a storage write, progress record or read failed | `INTERNAL_ERROR` / `NONE` | as was |
| K1 | Commit: payload does not decode, or transaction ID not 16 bytes | `INVALID_ARGUMENT` / `MALFORMED_PAYLOAD`, or `INVALID_IDENTIFIER` | as was |
| K2 | Commit: nothing staged, and the request does not name the active bytes | `NOT_FOUND` / `NO_TRANSACTION` | none |
| K3 | Commit: another transaction staged | `NOT_FOUND` / `TRANSACTION_MISMATCH` | as was |
| K4 | Commit: `encoded_size` is not the manifest's | `INVALID_ARGUMENT` / `DECLARED_SIZE_MISMATCH` | as was |
| K5 | Commit: transfer incomplete | `WRONG_STATE` / `INCOMPLETE_BUNDLE` | as was |
| K6 | Commit: request SHA-256 is not the manifest's | `INVALID_ARGUMENT` / `DIGEST_MISMATCH` | as was |
| K7 | Commit: nothing can hash the staged bytes, because the build has no digest or no staging store | `INTERNAL_ERROR` / `NONE`, `DIGEST_UNAVAILABLE` in `human_detail` | as was |
| K8 | Commit: a staging read failed while the staged bytes were hashed, so nothing examined them | `INTERNAL_ERROR` / `NONE`, `STAGING_READ_FAILED` in `human_detail` | as was |
| K9 | Commit: the staged bytes' SHA-256 is not the manifest's | `INTEGRITY_FAILED` / `DIGEST_MISMATCH` | dropped |
| K10 | Commit: the build has no activator, in host test builds only | `UNSUPPORTED` / `NOT_IMPLEMENTED_IN_THIS_BUILD` | as was |
| K11 | Commit: bundle larger than the decode buffer, a build defect | `OUT_OF_SPACE` / `BUNDLE_TOO_LARGE` | dropped |
| K12 | Commit: the staging read failed after the SHA-256 matched, so nothing examined the bytes | `INTERNAL_ERROR` / `NONE`, `STAGING_READ_FAILED` in `human_detail` | as was |
| K13 | Commit: the staged bundle does not decode | `INVALID_ARGUMENT` / `MALFORMED_PAYLOAD` (D-068) | dropped |
| K14 | Commit: bundle format | `UNSUPPORTED` / `UNSUPPORTED_BUNDLE_FORMAT` | dropped |
| K15 | Commit: another device, role or hardware string; another project (D-086) | `INVALID_ARGUMENT` / `WRONG_TARGET` | dropped |
| K16 | Commit: rollback | `WRONG_STATE` / `ROLLBACK_REVISION` | dropped |
| K17 | Commit: any other content rule, including a bundle whose project or revision is not the manifest's | `INVALID_ARGUMENT` / `BUNDLE_CONTENT_INVALID`, the rule in `human_detail` | dropped |
| K18 | Commit: the store failed | `INTERNAL_ERROR` / `CONFIGURATION_STORE_FAILED` | dropped |
| A1 | Abort: transaction ID not 16 bytes | `INVALID_ARGUMENT` / `INVALID_IDENTIFIER` | as was |
| A2 | Abort: clearing the slot failed; `storage_fault` is set | `INTERNAL_ERROR` / `NONE` | none |
| S1 | Subscribe: `requested_hz` is 0 | `INVALID_ARGUMENT` / `RATE_REQUIRED` | — |
| S2 | Subscribe: no valid configuration, factory or `FAULTED` | `WRONG_STATE` / `NONE` | — |
| S3 | Subscribe: names another dictionary | `INTEGRITY_FAILED` / `DICTIONARY_MISMATCH` | — |

`GetStatus`, `GetProvisionStatus`, `UnsubscribeTelemetry` and an `AbortProvision` naming a
transaction that is not staged refuse nothing of their own. A refused subscription leaves the
subscription as it was.

## Message registry

| Type | Name | Direction | Purpose |
|---:|---|---|---|
| `0x0001` | `Hello` | request/response | Negotiate and identify the directly attached device |
| `0x0002` | `GetStatus` | request/response | Current project, faults, radio, stream/log state, CAN mode where applicable |
| `0x0010` | `BeginProvision` | request/response | Open or resume an inactive project-bundle transaction |
| `0x0011` | `WriteProvisionChunk` | request/response | Write the next bounded contiguous chunk |
| `0x0012` | `GetProvisionStatus` | request/response | Return transaction identity and next required offset |
| `0x0013` | `CommitProvision` | request/response | Verify, validate, and atomically activate the staged bundle |
| `0x0014` | `AbortProvision` | request/response | Delete inactive staging for the named transaction |
| `0x0020` | `SubscribeTelemetry` | request/response | Begin bounded decoded live events at the requested supported rate |
| `0x0021` | `UnsubscribeTelemetry` | request/response | Stop the subscription idempotently |
| `0x0022` | `TelemetryEvent` | event | Bounded values with dictionary identity and acquisition ages |
| `0x0023` | `IdentifyGauge` | request/response | Visible, time-bounded identification on a directly attached Gauge: `duration_ms`, clamped to 30 s, 0 ends it (D-094) |
| `0x0030` | `ListLogs` | request/response | Paged immutable log metadata |
| `0x0031` | `OpenLog` | request/response | Open one immutable log and return size/hash |
| `0x0032` | `ReadLogChunk` | request/response | Stateless bounded read by log ID, offset, and length |
| `0x0033` | `CloseLog` | request/response | Release the optional read handle |
| `0x0040` | `GetCanMode` | request/response | Hub only |
| `0x0041` | `SetCanMode` | request/response | Hub-local USB safety surface only |
| `0x0042` | `SetDiagnosticPoller` | request/response | Hub-local USB surface only; select an allowlisted profile operation |
| `0x0050` | `ExecuteCommand` | request/response | Console-only MVP product operations such as streaming/logging, using the shared command schema |
| `0x0060` | `BeginObjectTransfer` | request/response | Open or resume an inactive typed-object transaction |
| `0x0061` | `WriteObjectChunk` | request/response | Write the next bounded contiguous chunk |
| `0x0062` | `GetObjectTransferStatus` | request/response | Return the staged transaction's identity and next required offset |
| `0x0063` | `CommitObjectTransfer` | request/response | Verify, validate, and atomically activate the staged object |
| `0x0064` | `AbortObjectTransfer` | request/response | Delete inactive object staging for the named transaction |
| `0x0065` | `GetObjectStatus` | request/response | Per object type: formats, limits, the active and previous object, the boot outcome, and for a display bundle the panel's profile and the styles, fonts and units the image draws |

A type with no registry entry is `UNSUPPORTED` (`UNKNOWN_MESSAGE_TYPE`). A registered type this
build does not implement is `UNSUPPORTED` (`NOT_IMPLEMENTED_IN_THIS_BUILD`). A Hub-only type on a
device that does not serve it is `UNSUPPORTED` (`HUB_ONLY`). Each is answered only after framing
and version validation. Types are never reinterpreted within a major version.

## Provisioning bundle and transaction

The Console creates the project ID and reserves the Hub's stable device ID **before** any
Gauge is provisioned. This permits A/C key derivation even though the physical Hub is
connected last. Connecting the Hub binds that reserved identity to its factory MAC; it does
not create a new Hub identity.

The public project document contains:

- format version, 16-byte project ID, reserved 16-byte Hub ID, and project revision;
- vehicle-profile ID and content hash;
- ESP-NOW channel;
- telemetry plans and signal-dictionary content hash;
- device records: stable ID, observed factory MAC, role, permissions, and layout/config
  references.

The protected Console store contains, under opaque references:

- 32-byte broadcast application key;
- 32-byte `project_admin_key`;
- each 32-byte peer pair root;
- each 32-byte per-device management root where that trust profile uses one.

No secret value appears in the public project JSON or logs.

The serialized provisioning bundle sent to a device contains only the records and secrets
that device needs. Its manifest names bundle format, target stable ID and hardware, project
ID/revision, encoded byte length, decoded limits, and SHA-256 of the exact transferred bytes.
`decoded_size_limit` is the largest decoded size the bundle needs. In format 1 it equals
`encoded_size`, and a device ignores it; a later format may give it a meaning (D-090).
The bundle is declarative data; no scripts, bytecode, native modules, or downloadable shaders
are permitted.

### Bundle contents — format 1

The bundle is the protobuf message `ProvisioningBundle` in
[`../schema/provisioning.proto`](../schema/provisioning.proto), bounded by its `.options` file
and generated for both endpoints like the rest of this protocol (D-068).

| Carried | Hub | Gauge | Bridge |
|---|---|---|---|
| Bundle format, project ID and revision | yes | yes | yes |
| Its own stable ID, role and hardware string | yes | yes | yes |
| ESP-NOW channel, 1 to 11 | yes | yes | yes |
| Broadcast application key, 32 bytes | yes | yes | yes |
| Canonical signal dictionary text, `obduck/sigdict-canonical/v1` | yes | yes | yes |
| The Hub's stable ID | — | yes | — |
| Its own logical address, from `0x20` | — | yes | — |
| One pair root, 32 bytes, shared with the Hub | — | yes | — |
| Roster: per Gauge, stable ID, factory MAC, role, logical address and pair root | yes | — | — |

The Bridge is not in the Hub's roster. It has no pairwise relationship with the Hub, and
receiving the broadcast needs none (D-069).

A device computes the dictionary's identity from the bytes it receives. It never trusts a
declared hash. A Gauge whose dictionary disagrees with its Hub's learns so at join and refuses
to render.

A Gauge does not receive the Hub's radio MAC here. It learns it from the authenticated
`ProjectBeacon`, as [`../rollout/MVP.md`](../rollout/MVP.md) describes.

Format 1 carries no vehicle profile, telemetry plan, display layout, permissions or
`project_admin_key`. The first two have no runtime format yet. A layout is its own object,
installed by its own transfer (§ *Object transfer and layout install*). MVP permissions follow
from role, and MVP Console authority is physical USB possession.

`CommitProvision` refuses a bundle unless it decodes within bounds, targets this device, is not
a rollback, carries exactly its role's sections, holds only non-zero 32-byte keys, non-zero
16-byte stable IDs and unicast 6-byte MACs, names a channel from 1 to 11, and carries a
dictionary that parses. Roster IDs must be unique and must not repeat the Hub's own. A Gauge's
own logical address and every roster entry's are from `0x20` to `0x3F`, unique within the
roster, and a Hub's or a Bridge's own address is 0; a fault is `ADDRESS_INVALID`, a repeated
roster address `ADDRESS_CONFLICT` (D-084). Two roster entries may not share a factory MAC
(`MAC_CONFLICT`). A device holding an active configuration refuses a bundle of another project,
`WRONG_TARGET`, at `BeginProvision` and at commit, and so does a `FAULTED` device for the
project it keeps: re-homing needs the recovery step, which in MVP is erasing the provisioning
partitions (D-087). A stored
bundle that breaks these rules, such as one from before D-084, faults the device at boot until it
is provisioned again (D-086).

A content refusal carries detail code `BUNDLE_CONTENT_INVALID`, and `human_detail` names the
rule that failed. An acceptable bundle that could not be persisted carries
`CONFIGURATION_STORE_FAILED`; the Console then trusts the revision the next `Hello` reports.
A staged bundle that does not decode is `MALFORMED_PAYLOAD` (D-068). Target, format and
rollback refusals keep the codes `BeginProvision` uses (§ *Refusal codes*).

On a factory-fresh device the manifest's target stable ID is an assignment, not a match: the
device has none until this commit, and adopts that one from the moment the commit succeeds.

### Transaction sequence

1. `Hello` confirms target identity/capacity and returns any pending transaction. The Console
   begins nothing that `Hello` already shows the device would refuse: another device, another
   project, a lower revision, a larger bundle, or a provisioning state it has no name for. The
   device's checks remain authoritative (D-090, D-091).
2. `BeginProvision` supplies a random 16-byte `transaction_id`, manifest, total encoded size,
   and SHA-256. The device rejects a wrong target, rollback revision, incompatible format,
   or size above its advertised maximum before writing bytes. The target is the stable ID, the
   hardware string `Hello` reports and, on a device holding a configuration, its project. A
   revision equal to the active one is not a rollback: it replaces the active configuration
   with whatever bytes verify, because the device knows its configuration by the active
   bundle's SHA-256, not by its revision (D-090). One size has three names:

   | Field | Is |
   |---|---|
   | `BundleManifest.encoded_size` | The bundle's encoded length, at most `SizeLimits.max_bundle_bytes`, so it fits the 32-bit `next_offset` |
   | `CommitProvisionRequest.encoded_size` | The same number, repeated so the commit does not rely on staged state alone |
   | `GetProvisionStatusResponse.declared_size` | The same number, as the staged manifest declares it |

3. `WriteProvisionChunk` carries transaction ID, `offset`, and at most **1024 data bytes**.
   `BeginProvisionResponse.max_chunk_bytes` equals `SizeLimits.max_provision_chunk`, and the
   Console sends no chunk larger than either (D-090). MVP accepts contiguous chunks only. A
   chunk at the immediately previous offset with identical bytes is an idempotent retry;
   overlap with different bytes fails.
4. `GetProvisionStatus` returns the transaction ID, manifest hash and `next_offset` of the
   transaction staged, whatever the request names, or reports none (D-090). After disconnect or
   reboot, the Console resumes from the device's `next_offset` when the transaction ID and
   manifest hash match its own, whatever that offset is; otherwise it aborts and begins a new
   one.
5. `CommitProvision` is accepted only when the exact length and SHA-256 match and all nested
   fields, permissions, schema references, keys, and device limits validate. The device then
   atomically switches the active configuration slot and returns the activated revision. A
   commit refused before the staged bytes are examined (the transfer is incomplete, the
   request names a size or digest the manifest does not declare, nothing can hash them, or a
   staging read fails) leaves staging as it was (D-099). A
   commit whose staged bytes fail verification (their SHA-256 is not the manifest's, the bundle
   breaks a rule above, or it cannot be stored) drops staging, and the Console starts again with
   a new `BeginProvision` (D-085). A refused chunk leaves staging as it was. After a refused
   commit the Console reads `GetProvisionStatus` before anything else, and resumes or begins
   again from what it reports: the code does not say whether staging survived (D-090).
   `already_active` is answered when nothing is staged and the commit names the active bytes'
   SHA-256 and size, whatever transaction ID it names.
6. A device that activated a configuration restarts once the commit response has entered the
   USB transmit queue or the link drops, whichever comes first (D-093). Reconnecting `Hello`
   proves which revision became active.

Power loss or cable removal before successful commit leaves the previous configuration
active. MVP has one bounded staging slot and no clock-based expiry: it persists until commit,
a commit whose staged bytes fail verification, `AbortProvision`, or a `BeginProvision` with
`replace_pending` set that replaces a different pending transaction. Under D-088 the Console
aborts a pending transaction it does not know as its own and then begins, without setting
`replace_pending`. It cannot grow beyond the advertised bundle limit. `AbortProvision` never
touches the active slot. Naming a transaction that is not staged, it answers `OK` with
`staging_cleared` false and leaves any staged transaction alone (D-090). Commit of the
already-active bytes is idempotent.

Factory reset/re-home is deliberately not a normal protocol message. In MVP, re-homing is
erasing the provisioning partitions (D-087).

## Object transfer and layout install

Types `0x0060` to `0x0065` are one generic transfer for any typed object, with the provisioning
transaction's shape (D-094). Their manifest is `obduck.ctl.ObjectManifest`, the one that opens
an object transfer over the radio ([`14-wire-format.md`](14-wire-format.md) § *One typed
object-transfer protocol*), and their payloads are in [`../schema/usb.proto`](../schema/usb.proto).
In MVP only a Gauge accepts an object, and the only object it accepts is a display bundle in
the one format its image decodes: format 2 of [`14-wire-format.md`](14-wire-format.md)
§ *Display bundle format 2 — frozen* (D-100, D-105). A Gauge refuses every other format,
format 1 included, as `UNSUPPORTED` (`UNSUPPORTED_BUNDLE_FORMAT`): at Begin from the manifest,
and at commit and at boot from the bundle's own `format_version`. A dispatcher built without an object service, the Hub's and the Bridge's in MVP, answers all six
types and `IdentifyGauge` `UNSUPPORTED` (`NOT_IMPLEMENTED_IN_THIS_BUILD`). The protocol minor
stays 0: a Console finds the family by asking `GetObjectStatus`, and reports an older image's
`UNSUPPORTED` as a Gauge that needs its firmware updated.

Every type is local-USB-only: a radio-facing dispatcher refuses it `PERMISSION_DENIED`
(`LOCAL_USB_ONLY`) before reading the payload. Begin, Write, Commit and Abort are
state-changing, are refused `WRONG_STATE` (`HELLO_REQUIRED`) before `Hello`, and use the
per-connection result cache. The two status queries and `IdentifyGauge` are not cached. A
refusal is the response preamble alone.

There is one object staging slot per device, separate from provisioning's, so a pending layout
and a pending provisioning transaction never evict each other. It has no expiry. A provisioning
commit's restart leaves it staged, and its own commit then checks against the new
configuration. A device never replaces a pending transaction itself: the Console aborts one it
does not know, without asking (D-088).

### Sequence

1. `Hello` returns the device kind, stable ID, hardware string and provisioning state. A
   `FACTORY` or `FAULTED` Gauge takes no layout. The Console matches `Hello.device_id` to a
   project device record, never a port path, and refuses to install when the ID is not in the
   open project, the record is not a Gauge, or the hardware revision differs from the record's.
2. `GetStatus`: its `StatusReport.dictionary_sha256` must equal the project's current
   dictionary, or the Console has the operator provision the Gauge first.
3. `GetObjectStatus(OBJECT_TYPE_DISPLAY_BUNDLE)` returns the supported formats and size limit,
   the panel's display profile (the compile target), the styles, value fonts and display units
   the image draws, the active object's hash, and any pending transaction. The Console refuses a
   bundle in a format the Gauge does not list, or naming a value it does not draw, before a
   transfer. A Gauge that lists only an older format is told to update its firmware. If the
   active hash is the new bundle's, the layout is installed and the Console stops.
4. `BeginObjectTransfer` carries a random 16-byte transaction ID and the manifest. The same
   transaction ID with the same manifest resumes from `next_offset`, `resumed` true. The
   response's `max_chunk_bytes`, at most 1024, binds the Console.
5. `WriteObjectChunk` carries the transaction ID, `offset`, and 1 to `max_chunk_bytes` bytes.
   Chunks are contiguous. A chunk at the immediately previous offset with identical bytes is an
   idempotent retry, `duplicate_accepted` true. After a disconnect or a reboot,
   `GetObjectTransferStatus` gives the transaction ID, the manifest's SHA-256 and `next_offset`;
   the Console resumes only when the ID and hash are its own.
6. `CommitObjectTransfer` verifies, validates and persists the object to the display slot not
   in use, which becomes active atomically. The response carries `active_sha256` and
   `reboot_required` true, and the Gauge restarts once the response has entered the USB transmit
   queue.
7. The reconnecting `Hello` and `GetObjectStatus` prove which object is active; the Console
   trusts them over the commit's answer, then records on the device record the bundle it
   installed: the document ID and revision and the bundle's SHA-256. The Console keeps every
   bundle by its hash in the project directory; a bundle holds no secret.

Provisioning comes first: before it a Gauge has no stable ID to target and no dictionary to check
against. The wizard order is to provision each Gauge, install its layout, and provision the Hub
last; a Gauge needs no Hub to take a layout. Provisioning again keeps the layout, since the stable
ID does not change; if the dictionary changed, `dictionary_current` becomes false and the Console
offers to recompile. Erasing the provisioning partitions leaves the display slots, whose bundles
then target a stable ID the Gauge no longer has, so they are ignored.

### `BeginObjectTransfer` refusals

Checked in this order. Nothing is written to staging before every check has passed.

| # | Condition | Status | Detail |
|---:|---|---|---|
| 1 | The payload does not decode | `INVALID_ARGUMENT` | `MALFORMED_PAYLOAD` |
| 2 | A transaction ID that is not 16 bytes, no manifest, a `sha256` that is not 32 bytes, `object_id` other than `sha256`, or a target ID that is not 16 bytes | `INVALID_ARGUMENT` | `INVALID_IDENTIFIER` |
| 3 | No active, valid configuration: `FACTORY` or `FAULTED` | `WRONG_STATE` | `NOT_PROVISIONED` |
| 4 | An object type this device does not accept | `UNSUPPORTED` | `OBJECT_TYPE_UNSUPPORTED` |
| 5 | A format not in `supported_formats` | `UNSUPPORTED` | `UNSUPPORTED_BUNDLE_FORMAT` |
| 6 | `target_device_id` or `target_hw` is not this device's | `INVALID_ARGUMENT` | `WRONG_TARGET` |
| 7 | A display bundle on a Gauge whose panel did not identify | `WRONG_STATE` | `DISPLAY_UNAVAILABLE` |
| 8 | `encoded_size` 0 | `INVALID_ARGUMENT` | `MALFORMED_PAYLOAD` |
| 9 | `encoded_size` above the maximum | `OUT_OF_SPACE` | `BUNDLE_TOO_LARGE` |
| 10 | `decoded_size_limit` other than `encoded_size` | `INVALID_ARGUMENT` | `DECLARED_SIZE_MISMATCH` |
| 11 | Another transaction is staged, or the same ID with another manifest | `BUSY` | `TRANSACTION_BUSY` |

`GetObjectStatus` for a type the device does not accept is refused as check 4.

### `GetObjectStatus`

For a type the device accepts, the answer is `OK` with `supported_formats`, `max_encoded_bytes`,
the `active` and `previous` objects, `boot_outcome` and `boot_detail` (§ *At boot*), and
`pending_transaction_id` when a transaction is staged. For a display bundle, `display` adds:

| Field | Meaning |
|---|---|
| `display_profile` | The panel the Gauge identified at boot, the profile a bundle must name. `UNSPECIFIED`: no panel runs, and every display bundle and `IdentifyGauge` is refused `DISPLAY_UNAVAILABLE` |
| `dictionary_current` | The active bundle was compiled against the Gauge's provisioned dictionary |
| `built_in_layout` | No installed bundle is in use: a provisioned Gauge shows its built-in layout |
| `supported` | The `GaugeStyle`, `ValueFont` and `DisplayUnit` values the image draws, each list in `display.proto`'s order (D-100). `display_units` includes `UNSPECIFIED`, a lamp channel's unit |

A format 2 bundle that names a style, font or unit missing from `supported` is refused at
step 6 of [`14-wire-format.md`](14-wire-format.md)'s format 2 list, as `STYLE_UNSUPPORTED`,
`VALUE_FONT_UNSUPPORTED` or `DISPLAY_UNIT_INVALID`. Firmware that predates format 2 lists only
format 1 and sends no `supported`; the Console sends it nothing and has the operator update
its firmware.

### `WriteObjectChunk` refusals

Provisioning's rules, codes and order (§ *Refusal codes*, C1 to C7). A refused chunk leaves
staging as it was.

| Condition, in order | Status | Detail |
|---|---|---|
| The payload does not decode | `INVALID_ARGUMENT` | `MALFORMED_PAYLOAD` |
| Nothing staged | `NOT_FOUND` | `NO_TRANSACTION` |
| A transaction ID that is not 16 bytes | `INVALID_ARGUMENT` | `INVALID_IDENTIFIER` |
| Another transaction ID | `NOT_FOUND` | `TRANSACTION_MISMATCH` |
| No data, or more than the advertised `max_chunk_bytes` | `INVALID_ARGUMENT` | `MALFORMED_PAYLOAD` |
| At the next offset, the chunk's end past the manifest's `encoded_size` | `INVALID_ARGUMENT` | `DECLARED_SIZE_MISMATCH` |
| At the next offset, a staging write or progress record fails | `INTERNAL_ERROR` | `NONE` |
| At the previous chunk's offset, another length or different bytes | `INTEGRITY_FAILED` | `OVERLAP_CONFLICT` |
| Any other offset | `INVALID_ARGUMENT` | `NON_CONTIGUOUS_CHUNK` |

### `CommitObjectTransfer` outcomes

D-085's rule: a commit refused before the staged bytes are examined leaves staging as it was,
staged bytes that fail verification drop it, and every refusal leaves the active object as it
was. After the staged SHA-256 the device's activator judges the bytes, and says with each
refusal whether it made it before examining them, on the device's state or because its staging
read failed (D-099); that, never the detail code, decides whether staging is kept.

| Condition, in order | Status | Detail, and `human_detail` | Staging after |
|---|---|---|---|
| The payload does not decode | `INVALID_ARGUMENT` | `MALFORMED_PAYLOAD` | kept |
| A transaction ID that is not 16 bytes | `INVALID_ARGUMENT` | `INVALID_IDENTIFIER` | kept |
| Nothing staged, and the request names the active object's SHA-256 and size | `OK`, `already_active`, no restart | — | — |
| Nothing staged otherwise | `NOT_FOUND` | `NO_TRANSACTION` | — |
| Another transaction ID | `NOT_FOUND` | `TRANSACTION_MISMATCH` | kept |
| A size other than the manifest's, complete or not | `INVALID_ARGUMENT` | `DECLARED_SIZE_MISMATCH` | kept |
| Transfer incomplete | `WRONG_STATE` | `INCOMPLETE_BUNDLE` | kept |
| A SHA-256 other than the manifest's | `INVALID_ARGUMENT` | `DIGEST_MISMATCH` | kept |
| Nothing can hash the staged bytes: the build has no SHA-256 | `INTERNAL_ERROR` | `NONE`, `DIGEST_UNAVAILABLE` | kept |
| A staging read fails while the bytes are hashed: nothing examined them | `INTERNAL_ERROR` | `NONE`, `STAGING_READ_FAILED` | kept |
| The staged bytes' SHA-256 is not the manifest's | `INTEGRITY_FAILED` | `DIGEST_MISMATCH`, `STAGED_BYTES_MISMATCH` | dropped |
| An object type the device does not take: it cannot judge the bytes now | `UNSUPPORTED` | `OBJECT_TYPE_UNSUPPORTED` | kept |
| Larger than the device's decode buffer, a build defect | `OUT_OF_SPACE` | `BUNDLE_TOO_LARGE` | dropped |
| No active configuration: it cannot judge the bytes now | `WRONG_STATE` | `NOT_PROVISIONED` | kept |
| The staged bytes are the active object, which needs no panel | `OK`, `already_active`, no slot written, no restart | — | dropped |
| A panel that did not identify: it cannot judge the bytes now | `WRONG_STATE` | `DISPLAY_UNAVAILABLE` | kept |
| A staging read fails after the SHA-256 matched: nothing examined the bytes | `INTERNAL_ERROR` | `NONE`, `STAGING_READ_FAILED` | kept |
| The bundle does not decode | `INVALID_ARGUMENT` | `MALFORMED_PAYLOAD`, `DECODE_FAILED` | dropped |
| Its format is unsupported or not the manifest's | `UNSUPPORTED` | `UNSUPPORTED_BUNDLE_FORMAT` | dropped |
| Another device, hardware or panel | `INVALID_ARGUMENT` | `WRONG_TARGET`, `DEVICE_MISMATCH`, `HARDWARE_MISMATCH` or `DISPLAY_PROFILE_MISMATCH` | dropped |
| Another dictionary | `WRONG_STATE` | `DICTIONARY_MISMATCH` | dropped |
| Any other rule of the format | `INVALID_ARGUMENT` | `BUNDLE_CONTENT_INVALID`, the rule and the view, widget, channel and style it names, as `THRESHOLD_INVALID view 1 widget 1 channel 1` | dropped |
| The object cannot be stored | `INTERNAL_ERROR` | `CONFIGURATION_STORE_FAILED` | dropped |
| Accepted | `OK`, `active_sha256`, `reboot_required` | — | dropped |

The dictionary refusal is `WRONG_STATE` because the bundle is valid; what disagrees is the
dictionary the device holds. After a store failure the Console trusts `GetObjectStatus` after
the reconnect. `AbortObjectTransfer` refuses only a transaction ID that is not 16 bytes,
`INVALID_ARGUMENT` (`INVALID_IDENTIFIER`). Otherwise it is `OK`: it erases staging and answers
`staging_cleared` true only when it names the staged transaction.

### Interruptions

| Event | Active layout | Staging | Next step |
|---|---|---|---|
| Cable pulled or power lost before commit | unchanged | kept to the last durable byte | `GetObjectTransferStatus`, then resume |
| Power lost during the commit's slot write | the previous or the new one, complete, never a mixture | — | `GetObjectStatus` says which |
| A commit's answer lost to the restart | the new one | dropped | `GetObjectStatus` shows its hash |
| A refused chunk or commit | unchanged | as the tables above say | fix and retry, or begin again |
| `AbortObjectTransfer` | unchanged | erased | — |

### At boot

The display slots are two, A and B, each with a digest written last. At boot, after the
configuration loads and before the product task starts, a Gauge tries the slots whose digest is
valid newest first, by sequence, under the format's boot rules, and uses the first it accepts.
`GetObjectStatus` reports what it chose:

| State at boot | The Gauge | `boot_outcome` |
|---|---|---|
| `FACTORY` | considers no layout, renders nothing, and waits for provisioning; `built_in_layout` false | `NONE` |
| `FAULTED` (D-087) | has no valid configuration, so considers no layout, even one stored, and renders nothing; `built_in_layout` false | `NONE` |
| Nothing stored for this device | shows its built-in layout with a notice, `built_in_layout` | `NONE` |
| The newest slot is acceptable | renders it from its default view | `ACTIVE` |
| The newest slot was torn during its commit | uses the other, which the commit never replaced | `ACTIVE` |
| The newest slot is intact but refused, and the other is acceptable | renders the other; `boot_detail` names the newest's rule | `FELL_BACK` |
| Neither slot is acceptable | shows its built-in layout with a notice, `built_in_layout` | `REFUSED` |

A slot that older firmware left holding a format 1 bundle is refused at the format check,
`FORMAT_UNSUPPORTED`, like any other refused slot. A Gauge reflashed over a format 1 layout
therefore shows its built-in layout with the notice, `REFUSED`, until a layout is installed
again from its document.

`previous` is the other slot when it is acceptable for this device. A staged transaction is
never rendered, and `pending_transaction_id` names it. A commit writes the slot not in use with
the next sequence, so after a fallback it overwrites the refused slot, never the layout on
screen. The operator rolls back by reinstalling the previous bundle; there is no on-device revert
message.

### `IdentifyGauge`

For `duration_ms`, at most 30,000 and clamped to it, the Gauge shows a full-screen pattern: a
ring, the word `IDENTIFY`, and the first 8 hex digits of its stable device ID, which the Console
shows beside the record; an unprovisioned Gauge shows the last 6 digits of its factory MAC. No
signal value is shown meanwhile. The pattern ends at the deadline or on `duration_ms` 0, and a
repeat only moves the deadline. With no display running the answer is `WRONG_STATE`
(`DISPLAY_UNAVAILABLE`).

D-094 appended detail codes 25 `OBJECT_TYPE_UNSUPPORTED`, 26 `NOT_PROVISIONED` and 27
`DISPLAY_UNAVAILABLE` to the registry in § *Refusal codes*, which
[`../schema/testvectors/usb_authority_v1.json`](../schema/testvectors/usb_authority_v1.json)
pins.

## Live telemetry and commands

`TelemetryEvent` carries the full signal-dictionary SHA-256, monotonic acquisition time,
signal identifiers/values, and per-acquisition ages. It names one dictionary, and an
`obduck/sigdict-canonical/v1` dictionary holds one topic, so an event carries at most **16
signals**, one per slot of that topic (D-055), and at most **8 acquisition ages**, one per
declared group (D-081). A device advertises 16 in `SizeLimits.max_telemetry_signals` and
`SubscribeTelemetryResponse.max_signals_per_event`, and a receiver refuses an event with more
rather than truncating it. It is a Console view, not raw CAN capture. Backpressure drops
intermediate live events rather than blocking acquisition or radio RT; the next event is
current state. A subscription ends when its connection ends, and the Console resubscribes
after reconnect—there is no replay of missed live telemetry. A `SubscribeTelemetry` while
subscribed replaces the subscription's rate and dictionary check, and answers like the first.
One with `requested_hz` 0, or to a device with no valid configuration, factory or `FAULTED`, is
refused and leaves the subscription as it was (§ *Refusal codes*).

The Hub serves the event from its own RT: the values it publishes, the time on its own clock,
and each group's age from its acquisition. A signal is valid only while its acquisition group
is fresh; a stale group's members are all invalid together, from the Hub as from the Bridge
(D-084, D-086).

A receive-only Bridge serves the same `SubscribeTelemetry` and `TelemetryEvent` from the Hub's
radio broadcast. It carries the Hub's acquisition times and ages unchanged, reports a group it
has not heard within the group's maximum age as stale, and refuses `ExecuteCommand` (D-069).

Product-protocol `GetStatus` (`0x0002`) is the harmless bootstrap operation: it requires no
known boot nonce and returns the current Hub `boot_nonce`.

`ExecuteCommand`'s request payload is the shared `obduck.ctl.CommandRequest` itself, carrying
one command of the MVP operation set. Its response payload is `ExecuteCommandResponse`: the
response preamble, the shared `CommandResult`, and for `GetStatus` the `StatusReport`.
`GetStatus` inside `ExecuteCommand` is the same zero-nonce bootstrap and gives the same report;
every other command includes the current nonce. The payload command `request_id` MUST equal
the enclosing USB header `request_id`, avoiding two independent idempotency identities for one
operation. The direct Console uses its Console ID as `sender_id`: 16 random bytes made when the
project is created and kept in the project file. In MVP the Hub does not check it, because USB
possession is the Console's authority, but it keys the result cache (D-084). USB does not
weaken application state semantics merely because delivery is reliable.

The Hub checks an `ExecuteCommand` in this order. A refusal at any step changes nothing.

1. Authority, before the payload is read. A radio-facing dispatcher refuses it
   `PERMISSION_DENIED` (`LOCAL_USB_ONLY`), a Gauge is refused `PERMISSION_DENIED`
   (`GAUGE_MAY_NOT_MUTATE`), and a Console that has not finished `Hello` gets `WRONG_STATE`
   (`HELLO_REQUIRED`).
2. The payload. One that does not decode, or whose `request_id` is not the header's, is
   `INVALID_ARGUMENT` (`MALFORMED_PAYLOAD`). No command is `UNSUPPORTED`
   (`UNKNOWN_MESSAGE_TYPE`), never a no-op. A `sender_id` or `boot_nonce` that is not 16 bytes
   is `INVALID_ARGUMENT` (`INVALID_IDENTIFIER`), never padded.
3. The boot identity. A Hub with none answers `INTERNAL_ERROR`. A zero nonce on any command but
   `GetStatus`, or another boot's nonce, is `WRONG_STATE`.
4. The result cache. A result recorded for the same sender, nonce and request ID is returned as
   recorded, or `REQUEST_ID_CONFLICT` when the payload differs.
5. The project revision. A command other than `GetStatus` whose `project_revision` is not the
   active one is `WRONG_STATE`.
6. The command runs and its result is recorded. `GetStatus` and `GetLogStatus` change nothing
   and are not recorded. Only a command that ran is recorded: a refusal at steps 1 to 5 is not.

The refusals of steps 3 to 5 carry detail `NONE`. A refusal at step 1 is answered by the
preamble alone, as every type's dispatcher refusal is. From step 2 on, the preamble and the
`CommandResult` carry the same status and detail code, and the result adds the header's
`request_id` and the state revision. A `GetStatus` that succeeds adds the `StatusReport`
(D-083).

The state revision advances only when a command changed state, and a refusal reports 0. In MVP
the Hub holds one telemetry plan, the one its dictionary defines, and its `plan_id` is the
dictionary's `topic.id`: selecting it changes nothing, and any other plan is `NOT_FOUND`.

Every `ExecuteCommand` operation is idempotent by domain state (D-064). `SetStreaming` and
`SelectTelemetryPlan` set a desired state. `SetStreaming` answers `OK` once the desired state is
set; `StatusReport.streaming` reports whether RT is actually flowing, and a difference between
the two is a fault `GetStatus` shows, not a refusal (D-093). `StartLog` ensures a logging session
exists and returns that session's identity; `StopLog` ensures none exists. `AddLogMarker`
carries a Console-chosen marker identity, and a marker the log already holds is not added again.
A retry that executes a second time therefore changes nothing, whether or not the Hub's result
cache still holds the first answer.

In MVP the Hub has no log storage, and the Console records the log (D-095). `StartLog`,
`StopLog`, `AddLogMarker` and `GetLogStatus` run at step 6 and answer `UNSUPPORTED`
(`NOT_IMPLEMENTED_IN_THIS_BUILD`) until the Hub has log storage (D-095), and the session and
marker identities above are defined with that storage, as fields appended to `control.proto`
(D-093).

In MVP, `ExecuteCommand` exists only on the Hub's directly attached Console product USB
dispatcher. There is no radio alias for it. An authenticated Gauge may query pairwise status
for peer verification, but Hub firmware returns `PERMISSION_DENIED` for every Gauge-originated
runtime or logging mutation.

With a valid active project, the Hub starts RT automatically after safe startup.
`SetStreaming` overrides that desired state only for the current boot and is not written to
the project configuration. A reboot returns to automatic RT startup. This has no effect on
the independently enforced CAN mode and never starts logging.

## Logs

Logs are immutable while being read. `ListLogs` is paged and bounded. `OpenLog` returns a
stable log ID, exact length, and whole-object hash. `ReadLogChunk` is stateless by
`(log_id, offset, length)`, so reconnect/resume needs no mutable cursor; a duplicate read
returns identical bytes. The Console verifies the whole hash after retrieval. Reading an
active log is rejected in MVP rather than exposing a changing object.

## Local-only safety surfaces

`SetCanMode` and `SetDiagnosticPoller` are accepted only on the Hub's directly attached
Console product USB interface. There is no radio message that tunnels or aliases them.

- Mode 0 is always allowed.
- Mode 1 and an allowlisted diagnostic poller require the normal physical TX-enable state
  and profile policy.
- Mode 2 additionally requires the unrestricted-mode policy and physical TX gate described
  in `15-can-modes.md`.
- Mode 3 and ECU programming do not exist in MVP.

A request cannot make unavailable hardware permission true; failure is explicit. SLCAN raw
transmit is governed by the same Hub mode/gate even though it uses a different USB interface.

## Required vectors and failure tests

The registry is frozen together, but executable conformance is staged with the feature that
uses each message family. Firmware C/C++ and Console TypeScript pass the same applicable
vectors because they are the two product-USB endpoints.

### G2 — before step 6

1. Framing vector above plus empty, embedded-zero, and 2048-byte payload cases.
2. CRC known answer and single-bit corruption rejection.
3. Truncated COBS, decoded frame under 18 bytes, length mismatch, oversize, bad flags, zero
   request ID on request, nonzero event ID, unknown major, and unknown message type.
4. `Hello` negotiation across supported, newer-minor, and unsupported-major cases;
   `GetStatus`; duplicate ordinary requests with identical versus conflicting payloads.
5. Provision begin/chunk/status/resume/commit, duplicate chunk, conflicting overlap, wrong
   target, rollback revision, bad SHA-256, out-of-space, power loss before commit, and
   duplicate commit.
6. Subscribe/unsubscribe and bounded `TelemetryEvent` decoding, including backpressure that
   drops intermediate UI events without blocking acquisition.
7. Local-only mode/poller requests refused on every radio-facing dispatcher.

Fuzz the decoded-record parser and every G2 bounded protobuf payload on the host. Malformed
input must fail closed without reset, leak, active-configuration mutation, or unbounded
allocation.

### Step 7 — commands

1. Wire-format vector class 9: command authority and boot identity in both endpoints,
   [`../schema/testvectors/command_authority_v1.json`](../schema/testvectors/command_authority_v1.json).
2. Duplicate `ExecuteCommand` with identical payload versus `REQUEST_ID_CONFLICT`, including
   retry across a USB disconnect/reconnect during one Hub boot.
3. Every runtime/logging mutation refused for an authenticated Gauge identity, including with
   an otherwise valid current boot nonce and request ID.
4. A current-boot `SetStreaming{enabled:false}` stops RT while status remains available;
   rebooting with the same valid project automatically starts RT again and leaves logging
   stopped.

Fuzz every command payload and assert that malformed or unauthorized input causes no state
mutation.

### Step 7b — layouts

1. Wire-format vector class 17, display bundle format 2, in the Gauge firmware's decoder and
   validator and the Console's encoder and validator,
   [`../schema/testvectors/display_bundle_v2.json`](../schema/testvectors/display_bundle_v2.json),
   a format 1 bundle refused at the format check included.
2. The object transfer's scenarios against a Gauge built as `product_stack` builds one and
   against the Console's object session: install, resume after a disconnect and a reboot, the
   chunk rules on a Gauge advertising 512-byte chunks, every Begin refusal, D-085's commit
   rules with a commit kept while the panel is down, a commit that dropped staging retried
   under its request ID and answered from the cache, content, dictionary and panel refusals, a store failure, idempotent commits, abort,
   rollback by reinstalling, the boot fallback and the built-in layout, a Hub and a Bridge, and
   `IdentifyGauge`,
   [`../schema/testvectors/usb_object_exchanges_v1.json`](../schema/testvectors/usb_object_exchanges_v1.json).
3. The new types' properties and the radio origin refusing each `LOCAL_USB_ONLY`, in
   `usb_authority_v1.json`, and one `protoc --encode` case per new payload with its boundary
   lengths in `usb_messages_v1.json`.

Both files of items 1 and 2 are written by generators under `tools/vectors/`, whose `--check`
`make schema-test` runs. Fuzz the bundle decoder and validator (an accepted bundle always passes
`validate_layout()` and `set_layout()`), every new payload decoder in both languages, the
dispatcher with object staging (no activation without a complete, verified transfer, none twice
for one commit, and no change to the active object on a refusal), and the boot selection over
mutated slots, all with zero allocations.

### Step 8 — logs

1. Paged list and immutable open/close behavior, including active-log read rejection.
2. Reads resumed from arbitrary offsets, duplicate reads returning identical bytes, bounds
   failures, and whole-object-hash verification.
3. Disconnect/reconnect during retrieval without an implicit mutable cursor.

Fuzz every log payload and assert that malformed reads cannot alter stored run data.
