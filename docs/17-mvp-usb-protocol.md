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
serial-port order.

MVP authorizes secret provisioning through direct physical USB possession. The USB stream is
not encrypted. The Console stores secrets in the OS protected credential store; project
files contain references, not raw keys. Production flash encryption and Secure Boot are V1,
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
  supported major, `UNSUPPORTED_MAJOR`, and its supported major/minor range. Discard other
  message types under an unsupported major.
- Same major and newer minor: ignore only fields explicitly optional in the protobuf schema;
  reject unknown critical message types.
- The Console must finish `Hello` negotiation before any state-changing request.

## Request, response, and event rules

The Console draws a nonzero `request_id` at random from a cryptographically secure source for
every request and keeps no counter (D-064). The response repeats the request's type and ID.
At most one provisioning mutation and one log-read session may be active on a device; ordinary
queries may be pipelined up to the device-advertised limit, which is one if omitted.

Retries use the same request ID and identical payload. The device keeps a bounded cache of
recent results for state-changing requests and MAY answer a retry from it; a cache miss
executes the request again, which is safe because every state-changing operation is
idempotent by domain state (D-064). The cache is an optimisation, never the mechanism that
prevents a double apply. A reused request ID with different payload returns
`REQUEST_ID_CONFLICT` while the cache holds the first. Each request uses exactly one of two
caches (D-082):

- **`ExecuteCommand`** uses the Hub's boot-scoped result cache, keyed by `(Console sender_id,
  boot_nonce, request_id)` and consulted only after the boot nonce is checked. It survives a
  USB reconnect and is cleared at boot. The boot nonce, not the cache, is what rejects a
  command from a previous Hub boot.
- **Every other state-changing request**, the provisioning transaction and the telemetry
  subscription, uses a per-connection cache keyed by request ID, message type and payload,
  cleared when the connection ends. Provisioning transaction IDs provide persistence across
  reconnects.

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

Timeout is a Console-side outcome, not a fabricated device response. The Console reports it
explicitly and may retry only idempotently as described above.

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
| `0x0023` | `IdentifyGauge` | request/response | Visible, time-bounded identification on a directly attached Gauge |
| `0x0030` | `ListLogs` | request/response | Paged immutable log metadata |
| `0x0031` | `OpenLog` | request/response | Open one immutable log and return size/hash |
| `0x0032` | `ReadLogChunk` | request/response | Stateless bounded read by log ID, offset, and length |
| `0x0033` | `CloseLog` | request/response | Release the optional read handle |
| `0x0040` | `GetCanMode` | request/response | Hub only |
| `0x0041` | `SetCanMode` | request/response | Hub-local USB safety surface only |
| `0x0042` | `SetDiagnosticPoller` | request/response | Hub-local USB surface only; select an allowlisted profile operation |
| `0x0050` | `ExecuteCommand` | request/response | Console-only MVP product operations such as streaming/logging, using the shared command schema |

An unknown type receives `UNSUPPORTED` only after framing/version validation. Types are never
reinterpreted within a major version.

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
installed by its own transfer. MVP permissions follow from role, and MVP Console authority is
physical USB possession.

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
Decoding, target, format and rollback refusals keep the codes `BeginProvision` already uses.

On a factory-fresh device the manifest's target stable ID is an assignment, not a match: the
device has none until this commit, and adopts that one from the moment the commit succeeds.

### Transaction sequence

1. `Hello` confirms target identity/capacity and returns any pending transaction.
2. `BeginProvision` supplies a random 16-byte `transaction_id`, manifest, total encoded size,
   and SHA-256. The device rejects a wrong target, rollback revision, incompatible format,
   or size above its advertised maximum before writing bytes.
3. `WriteProvisionChunk` carries transaction ID, `offset`, and at most **1024 data bytes**.
   MVP accepts contiguous chunks only. A chunk at the immediately previous offset with
   identical bytes is an idempotent retry; overlap with different bytes fails.
4. `GetProvisionStatus` returns the manifest hash and `next_offset`. After disconnect or
   reboot, the Console resumes only if these match its transaction; otherwise it aborts and
   begins a new one.
5. `CommitProvision` is accepted only when the exact length and SHA-256 match and all nested
   fields, permissions, schema references, keys, and device limits validate. The device then
   atomically switches the active configuration slot and returns the activated revision. A
   commit refused before the staged bytes are examined (the transfer is incomplete, or the
   request names a size or digest the manifest does not declare) leaves staging as it was. A
   commit whose staged bytes fail verification (their SHA-256 is not the manifest's, the bundle
   breaks a rule above, or it cannot be stored) drops staging, and the Console starts again with
   a new `BeginProvision` (D-085). A refused chunk leaves staging as it was.
6. If reboot is required, it occurs only after the commit response has entered the USB
   transmit queue. Reconnecting `Hello` proves which revision became active.

Power loss or cable removal before successful commit leaves the previous configuration
active. MVP has one bounded staging slot and no clock-based expiry: it persists until commit,
a commit whose staged bytes fail verification, `AbortProvision`, or an explicitly confirmed
`BeginProvision` that replaces a different pending transaction. It cannot grow beyond the advertised bundle limit. `AbortProvision`
never touches the active slot. Commit of the already-active transaction/revision is
idempotent.

Factory reset/re-home is deliberately not a normal protocol message. It requires the
device-specific physical recovery gesture defined by the provisioning design.

## Live telemetry and commands

`TelemetryEvent` carries the full signal-dictionary SHA-256, monotonic acquisition time,
signal identifiers/values, and per-acquisition ages. It names one dictionary, and an
`obduck/sigdict-canonical/v1` dictionary holds one topic, so an event carries at most **16
signals**, one per slot of that topic (D-055), and at most **8 acquisition ages**, one per
declared group (D-081). A device advertises 16 in `SizeLimits.max_telemetry_signals` and
`SubscribeTelemetryResponse.max_signals_per_event`, and a receiver refuses an event with more
rather than truncating it. It is a Console view, not raw CAN capture. Backpressure drops
intermediate live events rather than blocking acquisition or radio RT; the next event is
current state. The Console resubscribes after reconnect—there is no replay of missed live
telemetry.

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
`SelectTelemetryPlan` set a desired state. `StartLog` ensures a logging session exists and
returns that session's identity; `StopLog` ensures none exists. `AddLogMarker` carries a
Console-chosen marker identity, and a marker the log already holds is not added again. A retry
that executes a second time therefore changes nothing, whether or not the Hub's result cache
still holds the first answer.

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

### Step 8 — logs

1. Paged list and immutable open/close behavior, including active-log read rejection.
2. Reads resumed from arbitrary offsets, duplicate reads returning identical bytes, bounds
   failures, and whole-object-hash verification.
3. Disconnect/reconnect during retrieval without an implicit mutable cursor.

Fuzz every log payload and assert that malformed reads cannot alter stored run data.
