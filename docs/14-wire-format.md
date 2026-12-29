# Canonical wire format and profile gates

**This document is normative for fields marked frozen and for a profile once that profile is
accepted.** Where a frozen byte-level rule disagrees with another document, this one wins.
Candidate encodings and conditional profiles are not silently made mandatory by appearing
here; they must pass their stated spike/trigger and then receive committed test vectors.

The RT body is the fixed layout below (D-066). The protocol bench measures the selected
stack on two boards; it does not choose an encoding. CTL object semantics, beacon framing, the
16-slot topic bound, the dictionary's canonical serialization, and the stable
bootstrap/version requirements are independent of the RT body in any case.

It exists because the earlier sketches were internally inconsistent in ways that would have
shipped: a header labelled 16 bytes whose fields summed to 14, a nonce specified as
`src (2 B) || counter (10 B)` when `src` is one byte and no counter was ever transmitted,
and a 16-bit schema identifier presented as sufficient when it isn't.

## Conventions

- **All integers are little-endian.** ESP32, x86 and ARM are all LE; no byte swapping anywhere.
- **Floats are IEEE-754 `binary32`, little-endian.** NaN is the "no value" sentinel for a
  present slot whose acquisition failed. Implementations must not assume `-ffast-math`.
- Offsets are byte offsets from the start of the named structure.
- Reserved fields are zero on transmit and **ignored** on receive.
- `u8`/`u16`/`u32`/`u48` denote unsigned integers of that width.
- `project_id` and stable device IDs are **16 random bytes**. They are serialized as those
  bytes in network order and displayed as lowercase hex only at UI boundaries; no UUID
  mixed-endian conversion is permitted.

## Pre-project provisioning boundary

The RT/CTL framing below begins only after a device has project identity, addressing, and
keys. Any provisioning trust profile therefore uses a separate, versioned bootstrap
protocol. V1's private-fleet wireless flow is specified semantically in
[`16-v1-wireless-provisioning.md`](16-v1-wireless-provisioning.md).

V1's bootstrap is frozen in § *V1 provisioning bootstrap — frozen* below (D-096): its own
frame, beginning `0xA8`, never `NetHeader` with zero or fake addresses. PAKE-protected
configuration data is opaque to B. A later certificate or Noise enrollment profile gets its
own bootstrap kinds or major. It does not reinterpret V1 PAKE frames.

## Frame anatomy

```
+---------------------+------------------------------+-----------+
| NetHeader  12 B     | ciphertext                   | tag 16 B  |
| cleartext, = AAD    | plane header + payload       | Poly1305  |
+---------------------+------------------------------+-----------+
```

The NetHeader travels in the clear because receivers filter on it before doing any crypto.
It is **fully covered as AEAD associated data**, so it is authenticated but not encrypted.
Everything after it is encrypted.

### NetHeader (12 bytes, cleartext, authenticated)

| Off | Size | Field | Notes |
|---|---|---|---|
| 0 | u8 | `magic` | `0xA7` — value **frozen forever** |
| 1 | u8 | `major` | protocol major — **`1`**. Offset and meaning frozen forever; the value changes only when the frame stops being parseable by an older receiver |
| 2 | u8 | `minor` | protocol minor — **`0`**. Offset and meaning frozen forever; increments for backward-compatible additions within a major |
| 3 | u8 | `dst` | logical address; `0x00` = broadcast |
| 4 | u8 | `src` | logical address of sender |
| 5 | u8 | `plane` | `0x01` = RT, `0x02` = CTL, `0x03` = beacon |
| 6 | u16 | `epoch` | sender's boot/key epoch |
| 8 | u32 | `counter` | monotonic per `(src, epoch)` |

### Bytes 0–2 are a permanently stable bootstrap prefix

An earlier draft put only the *minor* version in the clear header and said the major was
"negotiated at join". **That is circular**: two devices whose majors are incompatible would
have to parse a join exchange whose format may be exactly what differs between them.

So `magic`, `major` and `minor` occupy fixed offsets and **their meaning never changes across
any protocol version, ever.**

**The values are `magic = 0xA7`, `major = 1`, `minor = 0`.** Stating them is not bookkeeping;
it is the mechanism. A prefix whose value is undefined cannot detect a mismatch, and two
independent implementations of this document could each pick a different major and then
correctly refuse to speak to each other, both behaving exactly as specified. Nothing is
deployed yet, so if the protocol bench's RT selection changes the frame body before the first
release, `major` becomes `2` at no cost — cheap now, expensive once a fleet exists.

A receiver reads three bytes, and:

- `magic` wrong → not ours, drop silently.
- `major` differs → **incompatible.** Report which versions, refuse, parse nothing further.
  No handshake is attempted, because no handshake format can be assumed.
- `major` matches → the rest of this specification applies for that major.
- `minor` **higher** than the receiver knows → **accept the frame** and ignore what it does
  not understand. A minor difference is never a reason to refuse.
- `minor` lower than the receiver knows → accept; the sender merely omits later additions.

`minor` increments for **backward-compatible additions within a major** — a new optional
field, a new enumerated value, a new beacon kind. That is the entire distinction between the
two numbers: a major change means an older receiver can no longer parse the frame, a minor
change means it still can, and the accept-higher-minor rule is what makes the second case
worth having. A receiver that refused on an unknown minor would turn every compatible
addition into a fleet-wide flag day and collapse the two numbers back into one.

**Enum fields.** On every plane, a protobuf enum field is the unsigned 32-bit value of its
varint. A value above 2^32 − 1 is malformed. A value the receiver has no name for is unknown,
never a known value or zero, and is handled as that field's rule in
`17-mvp-usb-protocol.md` § *Enum fields* says (D-091).

Both rules are durable invariants, not MVP behaviour. Everything else in the frame, including
the handshake, may change freely between majors.

### Nonce construction

```
nonce[12] = src (1 B) || epoch (2 B) || counter (4 B) || 0x00 × 5
```

ChaCha20-Poly1305 with a 12-byte nonce. Uniqueness — which is the only property that
matters — holds because `(src, epoch, counter)` never repeats:

- **`counter`** increments on every protected application frame sent by this device in this
  epoch, across RT, CTL, and beacon planes. It never resets within an epoch.
- **`epoch`** is persisted in NVS and incremented **before** the first transmission after
  every boot, and again whenever `counter` would exceed `0xFFFF0000`. Persisting it *before*
  first transmit is what makes a crash-and-reboot safe.
- When `epoch` itself would wrap, the device **must not wrap**. It stops and demands a
  re-key. At ~1000 vehicle starts per year, 65536 epochs is ~65 years; counter exhaustion at
  60 Hz is ~2.3 years. Neither is a practical limit, but the failure must be explicit.

**The counter is transmitted, not implied.** The earlier design would have required
receivers to reconstruct an implicit counter, which cannot be done on a lossy broadcast link
— a receiver that misses frames loses sync and every subsequent frame fails authentication.

**Replay protection (durable invariant):** receivers keep, per `src`, the highest
`(epoch, counter)` seen plus a 64-bit sliding bitmap below it.

- **Lower epoch** → reject.
- **Same epoch**, counter already seen or below the window → reject. Otherwise accept and
  record the counter in the bitmap.
- **Higher epoch** → **accept**, once the frame authenticates, and **reset the window to that
  epoch with the counter bitmap cleared.** No bound is placed on how far the epoch may
  advance, and no separate re-proof is required first.

Accepting the advance *is* the mechanism working, not an edge case in it. A higher epoch
means the sender rebooted, and telling a reboot apart from a replayed recording is the entire
reason the receiver tracks epoch at all — the epoch costs a flash write per boot and two
bytes per frame to buy exactly that distinction. Rejecting the advance would keep the cost
and discard the benefit, and would produce a system in which a Hub is never heard again after
a power cycle: a failure that presents as an intermittent field fault rather than as a
specification violation.

A bound on the advance was considered and rejected. The threshold would have to be chosen
without field data, and it creates a certain failure in exchange for a speculative one — a
Gauge left unpowered while the Hub boots daily returns more epochs ahead than any sensible
bound and goes permanently deaf. The residual risk is an enrolled device deliberately
advancing its epoch to deafen a peer, and that risk is already bounded elsewhere: on `rt` an
enrolled device can forge telemetry outright, which is strictly worse and is the documented
insider limitation, while on `ctl` the pair key is held only by the two endpoints.

### `epoch` and `boot_nonce` are independent

They close different replay windows and MUST NOT be derived from each other:

- `epoch` is the persisted `u16` transport nonce epoch above. It changes before the first
  protected transmission after every sender boot. Together with `src` and `counter`, it
  prevents AEAD nonce reuse.
- `boot_nonce` is a fresh **16-byte random command-target identity** generated on every boot
  before that target accepts state-changing commands or proofs. It is not persisted. The Hub
  generates one in MVP and V1, as the target of Console commands, and publishes it in
  `StatusBeacon` and pairwise `GetStatus`. In V1 two more devices generate one at each boot
  (D-097): a Gauge, as the target of management envelopes, which it reports in its sealed
  `ManagementChallenge` (§ *V1 end-to-end envelopes — frozen*); and the Bridge, as a verifier
  of join proofs, which it reports in pairwise `GetStatus` (§ *V1 join proof — frozen*).
  Neither changes anything on another plane.

A state-changing command to the Hub carries the current `boot_nonce`; a mismatch is rejected
before request-ID lookup or mutation. The duplicate-result cache is scoped to
`(sender_id, boot_nonce, request_id)`, is cleared at boot, and is a bounded best-effort
optimisation. Every state-changing command is idempotent by domain state (D-064): run again
while its desired state still holds, it changes nothing, so an evicted entry costs the
Console's own retry its recorded answer and no second effect. That holds only while no newer
command has run in between. A relay that replays an older command after a newer one, inside
the older one's deadline, would make it undo the newer one. MVP has no such relay: the
Console commands the Hub over direct USB, and no radio peer may mutate Hub state. V1's runtime
envelope, which B relays, therefore also carries the state revision the command was composed
against, checked after the cache, and a replay that finds a moved revision is refused
(§ *Class 10, runtime*; D-097). `GetStatus` is the deliberate
bootstrap exception: it is harmless, MAY carry sixteen zero bytes when the caller does not
yet know the current value, and returns the authoritative nonce over pairwise CTL. No other
command accepts the zero/wildcard value. If secure random generation fails, the target
reports a fault and accepts no state-changing command.

The distinction matters because the header epoch belongs to the **sender**. A command sender
can remain powered while the Hub reboots, so the sender's epoch says nothing about whether
the command names the current Hub boot.

For MVP/V1, only the Console has Hub runtime/logging command authority. MVP carries those
commands over direct product USB; V1 may carry an end-to-end Console/A command envelope
through B. A Gauge's valid pairwise key authorizes non-mutating status and peer proof only,
not a Hub state change. A future standalone Controller derived from B requires its own
explicit controller credential and permission.

## Beacon plane — fixed MVP framing

Beacon packets use `plane = 0x03`, `dst = 0x00`, the normal `NetHeader`, the sender's common
epoch/counter sequence, and application ChaCha20-Poly1305 under the project broadcast key.
They are lossy group-authenticated broadcasts: no ACK, retry, fragmentation, or action may be
triggered by them. As with RT, an enrolled device holding the group key can forge one.

The first encrypted byte is `beacon_kind`:

| Value | Meaning |
|---|---|
| `0x01` | `ProjectBeacon` |
| `0x02` | `StatusBeacon` |

Unknown kinds are ignored after successful authentication. Both bodies below are fixed and
independent of the RT body layout.

### `ProjectBeacon` — 76-byte plaintext body

| Off | Size | Field | Notes |
|---|---:|---|---|
| 0 | u8 | `beacon_kind` | `0x01` |
| 1 | u8 | `flags` | zero in MVP |
| 2 | u16 | `reserved` | zero on transmit |
| 4 | 16 B | `project_id` | Must equal the provisioned project |
| 20 | 16 B | `hub_device_id` | Must equal the provisioned Hub stable ID |
| 36 | u32 | `project_revision` | Configuration/roster revision |
| 40 | 32 B | `signal_dictionary_sha256` | Full dictionary identity — SHA-256 over `obduck/sigdict-canonical/v1` |
| 72 | u8 | `espnow_channel` | Sanity check; receiver is already on this channel |
| 73 | 3 B | `reserved` | zero on transmit |

The Hub sends this once immediately after enabling ESP-NOW or activating a project revision,
then every **1000 ms** while the project is active, including while RT streaming is stopped.

The Gauge obtains the candidate Hub radio MAC only from ESP-NOW receive metadata, never from
a self-declared body field. After authentication it requires exact project and provisioned
Hub IDs. A revision lower than the Gauge's own is stale and dropped. An unexpected dictionary
hash marks the Gauge out of sync and requests reprovisioning rather than rendering data under
the wrong contract. A higher revision is the same Hub after a roster change, such as another
Gauge added, and joins like its own (D-084). With an acceptable revision and the expected hash,
it may temporarily install that observed MAC with the derived LMK. A binding holds for the
beacon's Hub epoch only: RT under another epoch drops the receiver's values and shows no data
until a ProjectBeacon of the new epoch binds again (D-086). It commits the peer binding only
after a pairwise application-authenticated `GetStatus` response proves possession of the A/C
directional key. Therefore the group beacon discovers a candidate; it is not by itself proof
that the sender is the Hub.

A Gauge renders RT once the beacon binds the dictionary, before the pairwise proof: RT is
group-authenticated by design (D-046), and the proof does not authenticate it. The proof gates
ctl only. A Gauge keeps the Hub it verified for the rest of its boot. A beacon is
group-authenticated and anyone enrolled can forge it, so a later candidate cannot displace a
verified Hub; a replaced Hub is found at the Gauge's next power-up. A receive-only Bridge never
joins, so it binds `dict_id` from an authenticated `ProjectBeacon` of the Hub's current epoch
(D-086, D-093).

### `StatusBeacon` — 32-byte plaintext body

| Off | Size | Field | Notes |
|---|---:|---|---|
| 0 | u8 | `beacon_kind` | `0x02` |
| 1 | u8 | `can_mode` | Modes from `15-can-modes.md` |
| 2 | u16 | `status_flags` | Bit 0 streaming; bit 1 logging; bit 2 storage fault; bit 3 configuration fault; remaining bits zero |
| 4 | u32 | `project_revision` | Active project revision |
| 8 | u32 | `state_revision` | Increments after every successful state mutation |
| 12 | 16 B | `boot_nonce` | Current Hub command-target boot identity |
| 28 | u16 | `last_error` | Stable error-code registry; zero means none |
| 30 | u16 | `reserved` | zero on transmit |

The Hub sends this once immediately after boot identity is ready, every **1000 ms**, and once
after a visible state change, rate-limited to at most five immediate beacons per second. It
continues while RT streaming is stopped. The beacon supports quick UI state and command
freshness, but pairwise `GetStatus` is authoritative when an enrolled-insider forgery must be
excluded. A beacon never changes receiver state beyond freshness/UI indications and candidate
peer discovery.

## RT plane — frozen fixed layout

Encrypted body of an `rt` frame:

| Off | Size | Field | Notes |
|---|---|---|---|
| 0 | u8 | `dict_id` | session-bound dictionary identifier — see below |
| 1 | u8 | `topic_id` | |
| 2 | u48 | `t_us` | monotonic microseconds since sender boot |
| 8 | u8 | `n_groups` | number of acquisition groups that follow |

Then `n_groups` × acquisition group:

| Off | Size | Field | Notes |
|---|---|---|---|
| 0 | u16 | `age_ms` | age of this group's samples relative to `t_us`; `0xFFFF` = stale/unknown |
| 2 | u16 | `present` | bitmap of which of the topic's 16 slots are in this group |
| 4 | — | `f32[popcount(present)]` | values in ascending slot order |

### A topic carries at most 16 slots

**16 is a durable invariant (D-055)**, which is why `present` is a `u16` rather than a
`u32`. The number is a static-allocation bound — the compile-time array size that keeps the
RT path free of `malloc` — not an encoding limit, and it was fixed before the encoding was
selected so that the bench measured one payload shape.

A topic is a grouping, not a ceiling on how many signals the system carries: a dictionary may
hold several topics. The bound also closes an invariant-7 trap — slots are append-only and
never reused, so a dictionary grown past 16 could not later be repaired by renumbering.

A 16-signal, single-group frame: 12 + 9 + 4 + 64 + 16 = **105 bytes**. Three groups carrying
the same 16 signals add two more group headers: **113 bytes**. Both are well inside the
250-byte ESP-NOW v1 broadcast budget.

### Why acquisition groups

A single topic-level timestamp is wrong whenever signals in the frame were acquired at
different times — which is *always*, once polled OBD PIDs are involved. A 15-PID poll cycle
at 20 Hz means a given signal can be 750 ms older than the frame carrying it. Stamping them
all with `t_us` would silently misalign lambda against RPM in exactly the analysis phase 3
exists to do.

So signals are grouped by acquisition event, and each group carries its own age. Costs
4 bytes per group.

**This also fixes freshness.** "No frame in 500 ms → no data" is insufficient: frames can
keep flowing while one signal goes stale because its PID stopped responding. Freshness is
evaluated **per group**, not when the frame stops. A group is stale once its `age_ms` exceeds
the smallest `max_age_ms` its members declare, and then every member renders no data: a group
is one acquisition event, so its members are never shown half fresh (D-084). The dictionary
checker warns when one group's members declare different maximum ages.

Frame silence still counts. A receiver that hears no RT frame from its Hub for 500 ms marks every
group stale, whatever its declared maximum age. This is RT silence at the Hub's fixed rate,
distinct from the Console's rate-scaled silence limit for USB events (D-087, D-093).

### Group identity and omitted members — frozen

A wire group carries no identifier. **It is identified by membership** (D-063): the declared
acquisition group that its present slots belong to, as the bound dictionary declares them.
Position carries no meaning, because the sender emits only the groups due in a given frame.
A group whose present slots span two declared groups is refused whole, since no single age
applies to it. A group whose present bits name only slots the dictionary does not carry, or
only retired slots, is ignored with no state change.

**An emitted group is complete.** The sender includes every active member of the declared
group. A member whose acquisition failed is present with NaN, never omitted, so a group in
which every member failed still carries its membership bits and can be identified.

**A receiver clears what a group omits.** On applying a group it first clears the value of
every active slot of the identified group that is absent from `present`, then applies the
present slots, then refreshes the group's age. A group absent from a frame is untouched and
keeps ageing under its last reported age. Without the clearing rule a member the sender
stopped sending would keep its last value under an age it did not earn, which is invariant 2
failing at the receiver.

### Why `dict_id` and not a 16-bit hash

A 16-bit hash collides. Over a project's lifetime of schema changes the probability is not
negligible, and the consequence is a dictionary change that fails to trigger a re-handshake
— producing exactly the silent misinterpretation invariant 1 forbids. "Tripwire, not proof"
does not rescue it: a tripwire that fails to trip is the whole problem.

Two fixes. The obvious one is a 64-bit identifier in every frame; 8 bytes is affordable.
**The RT body uses:**

- The dictionary's true identity is the **full SHA-256 of its canonical serialization** — the
  frozen `obduck/sigdict-canonical/v1` form specified below.
- At join, device A assigns a **1-byte `dict_id`**, unique within `(src, epoch)`, and binds
  it to that full hash in the authenticated `JoinAccept`.
- RT frames carry only `dict_id`. **There is no collision risk at all** — A assigns the
  values and guarantees uniqueness, rather than hoping a truncated hash doesn't clash.
- A receiver seeing an unknown `dict_id` refuses to render and re-handshakes.
- `dict_id` is never reused within an epoch. Exhausting 256 dictionary changes in one epoch
  forces an epoch bump, which is free.

One byte instead of eight, and the collision is eliminated rather than made improbable.

**The full hash travels everywhere it is cheap:** the join handshake, the `ctl` dictionary
push, and every run log header.

### The dictionary hash is over `obduck/sigdict-canonical/v1` — frozen

A hash is an identity only if every implementation hashes the same bytes. `signals.yaml` is
the dictionary's *source*, not its identity, and YAML cannot supply one: it has no canonical
form by design, since quoting style, key order, block versus flow, number formatting and
anchors are all legal variations that change the bytes. Two conforming serializers would
therefore compute two different hashes for the same dictionary, each conclude it held a
dictionary the other did not, and refuse to interoperate under invariant 1 — the silent
mismatch this whole section exists to prevent, arriving through the identity instead of
through the frame.

**The canonical serialization is `obduck/sigdict-canonical/v1`** (durable invariant: a later
form takes a new name, it never redefines this one):

- The **format name is the first line**, so a consumer knows which form it holds before
  parsing anything else.
- Every other line is `key=value`, sorted into one fixed total order — groups by name, slots
  by ascending zero-padded index — in US-ASCII, with LF endings, no trailing whitespace, and
  exactly one final newline.
- Numbers are canonical decimal text. No float formatting is involved anywhere, because float
  formatting is where independent implementations diverge first.
- Documentation-only content — `description`, `note`, comments, source layout — is excluded.
  Editing a comment must not change a dictionary's identity and force a re-handshake.
- Retired slots **are** serialized, as exactly four lines: `status=retired`, `name`, `unit`
  and `type`, and nothing else (D-062). A tombstone says "never interpret this index", which
  is part of the contract invariant 7 protects, and it reserves the name forever. When a slot
  was retired is provenance, recorded in the slot registry, not in the identity.

**The canonical text is itself the stored artifact**, not a transient form produced on the way
to a hash. The bytes stored are the bytes hashed, so a stored copy verifies directly and the
question of whether it round-trips to the same identity never arises. That is what makes
invariant 11 hold without ambiguity.

Canonical YAML and RFC 8785 JSON canonicalization were both considered and rejected: the
first means specifying a YAML subset and writing a conforming serializer per language, the
second adds a second format to reason about along with ECMAScript number-formatting edge
cases. Neither buys anything at this scale.

A generated example is
[`../schema/generated/sigdict_canonical_v1.txt`](../schema/generated/sigdict_canonical_v1.txt),
and the byte-exact identity vector is
[`../schema/testvectors/sigdict_identity_v1.json`](../schema/testvectors/sigdict_identity_v1.json).

#### The `obduck/sigdict-canonical/v1` grammar — frozen

Stated in full so a second implementation can be written from this document alone (D-062).
The text is a sequence of lines. Every line ends in LF. There is no CR, no empty line, no
trailing whitespace, exactly one final LF, and every byte other than LF is printable US-ASCII
(`0x20` to `0x7E`). Every key below appears exactly once, in exactly this order, and a key not
listed here makes the text a different artifact, which a consumer refuses.

```text
obduck/sigdict-canonical/v1
dictionary.name=<ident>
dictionary.revision=<uint>
dictionary.vehicle_profile=<profile-id>
dictionary.provisional=<0|1>
topic.id=<uint>
topic.name=<ident>
group.<ident>.rate_hz=<decimal>          one line per declared group
slot.NNN.status=<active|retired>         one block per slot
slot.NNN.name=<ident>
slot.NNN.unit=<unit>
slot.NNN.type=<f32|bool>
slot.NNN.group=<ident>                   active slots only, in this order
slot.NNN.max_age_ms=<uint>
slot.NNN.log_hz=<decimal>
slot.NNN.source=<source>
```

Ordering. Group lines are sorted by group name in unsigned byte order. Slot blocks are sorted
by ascending slot index. `NNN` is the slot index as exactly three decimal digits, zero padded.

Values.

| Form | Grammar | Notes |
|---|---|---|
| `<ident>` | `[a-z][a-z0-9_]*` | signal, group, topic and dictionary names |
| `<unit>` | `[A-Za-z][A-Za-z0-9_]*` | |
| `<profile-id>` | `[a-z0-9][a-z0-9-]*` | the vehicle profile directory id |
| `<uint>` | `0` or `[1-9][0-9]*` | no sign, no leading zero |
| `<decimal>` | `<uint>` or `<uint>.[0-9]*[1-9]` | no sign, no exponent, no trailing zero in the fraction, no dot without a fraction; `0.250` is written `0.25` and `2.0` is written `2` |
| `<source>` | `dbc_signal:<Message>.<Signal>` or `obd_pid:<mm>.<pp>` | DBC names as in the profile; `mm` and `pp` are exactly two lowercase hexadecimal digits. Opaque to a display; the Hub's profile resolution gives it meaning |

Constraints a producer must enforce and a consumer must check, because a text that violates
one is refused whole.

- `topic.id` is 0 to 255. `dictionary.revision` is 0 to 65535. `dictionary.provisional` is the
  single character `0` or `1`.
- `slot.NNN.group` names a group declared above it. `max_age_ms` is 1 to 65534: `0` would make
  the signal permanently stale and `65535` is the RT stale sentinel. `rate_hz` and `log_hz` are
  greater than zero, so no decimal in v1 carries a sign.
- A retired slot carries exactly the four keys `status`, `name`, `unit` and `type`. An active
  slot carries all eight. Any other combination is refused.
- A name appears on at most one slot, active or retired. A retired slot's name is reserved
  forever, and its `unit` and `type` are the values it had when active.
- v1 static bounds, which are the display's allocation limits and therefore part of the
  contract: slot indices 0 to 15 (D-055); at most 8 groups; a signal or dictionary name of at
  most 39 bytes; a group name of at most 31; a unit of at most 11. At least one group and at
  least one slot.

The hash is the SHA-256 of these bytes exactly. A generated tombstone vector sits beside the
identity vector so that both the Python and the C++ parser prove they accept the four-line
form the generator produces.

### Time

`t_us` is **monotonic microseconds since sender boot, 48 bits** — 8.9 years of uptime. The
earlier `u32` microsecond field wrapped after **71 minutes**, which a track day or a road
trip exceeds routinely.

Wall-clock mapping is not in the hot path. `(epoch, boot_utc)` is published on `ctl` and
stored in each run header; consumers convert. Device A's RTC supplies `boot_utc`.

## CTL plane

`ctl` is pairwise, authenticated under the directional `ctl(sender, receiver)` key, and
reliable within bounds: a stream either completes and verifies, or fails explicitly with a
reason (D-074, D-077, D-078, D-079). This section is normative for the fragment header, the flags, the
records, the close codes, how a stream runs and ends, the bounds and the message registry.

### Fragment header

Encrypted body of a `ctl` frame:

| Off | Size | Field | Notes |
|---|---|---|---|
| 0 | u16 | `stream_id` | Nonzero. Chosen by the initiator: the high bit by logical address, the rest at random (§ *Streams*) |
| 2 | u32 | `frag_index` | |
| 6 | u32 | `frag_total` | |
| 10 | u8 | `flags` | The bitfield below |
| 11 | — | payload | Message bytes, or a record |

With the 12-byte `NetHeader` and the 16-byte tag, a 250-byte ESP-NOW frame leaves **211 bytes
of fragment payload**, and 207 after a close record.

**No per-fragment CRC32.** The Poly1305 tag already authenticates every byte of the fragment,
and a CRC adds nothing an attacker can't recompute. The whole-object **SHA-256** in the
object manifest stays: it serves a different purpose, verifying reassembly and giving the
object a content identity.

### Flags

| Bit | Value | Name | Meaning |
|---:|---:|---|---|
| 0 | `0x01` | `OPEN` | The initiator's first frame of a stream. Fragment 0 of the opening message |
| 1 | `0x02` | `DATA` | Carries fragment `frag_index` of `frag_total` of this direction's message |
| 2 | `0x04` | `ACK` | Payload is an acknowledgement record. No message data |
| 3 | `0x08` | `NACK` | Payload is a list of missing fragments, asking for them now |
| 4 | `0x10` | `CLOSE` | The sender's last frame of the stream. Payload begins with a close record |
| 5 | `0x20` | `CRITICAL` | On `OPEN` only: a receiver that does not understand the opening message must refuse the stream with `UNSUPPORTED_CRITICAL`, never ignore it |
| 6–7 | | reserved | Zero on transmit, ignored on receive (D-053) |

Valid combinations are `OPEN|DATA`, `OPEN|DATA|CRITICAL`, `DATA`, `DATA|CLOSE`, `ACK`, `NACK`
and `CLOSE`. Each of these is `MALFORMED` and closes the stream:

- any other combination;
- on a frame that carries `DATA`: `frag_total == 0`, `frag_index >= frag_total`, `OPEN` on a
  fragment other than 0, `CLOSE` on a fragment other than the message's last, or a fragment
  other than the last that does not carry exactly 211 bytes of message data, except as the
  next paragraph allows;
- a `frag_total` that differs between fragments of one message;
- on `ACK`, `NACK` and a bare `CLOSE`: a `frag_index` or `frag_total` other than 0;
- a `DATA|CLOSE` whose close record is not `COMPLETE`: a transport failure is a bare `CLOSE`
  (D-079);
- a `CRITICAL` flag that disagrees with the opening message's `CtlEnvelope.critical`.

Every fragment but a message's last carries exactly 211 bytes, so fragment *k* starts at byte
211 × *k* of its message. There is one exception (D-078). When the last fragment of a final
message would carry 208 to 210 bytes, more than fit after a close record, those bytes travel
in a plain `DATA` fragment at `frag_index = frag_total − 2`, and the message ends with an empty
`DATA|CLOSE`. Only that fragment may carry 208 to 210 bytes. The stream, not the frame, checks
that an empty `DATA|CLOSE` follows it. Offsets are unchanged.

### Records

Little-endian, after the 11-byte fragment header:

| Record | Layout | Notes |
|---|---|---|
| ACK | `u32 contiguous` then `u32 selective` | Every fragment below `contiguous` has arrived (cumulative); bit k of `selective` means fragment `contiguous + 1 + k` has too |
| NACK | `u8 count` then `count` × `u32 frag_index` | At most 16 entries. Sent when a gap is seen, so the sender need not wait out a timeout |
| Close | `u16 code` then `u16 detail` | `detail` is code-specific and diagnostic; logic never branches on it. When `DATA` is also set, the fragment's bytes follow the 4-byte record |

A `NACK` names at least one fragment, because it is sent when a gap is seen; an empty one is
`MALFORMED`. Bytes after an `ACK` record, after a `NACK`'s entries, or after a bare `CLOSE`'s
record are ignored: a later minor may extend a record (D-053).

### Close codes

A `u16` registry. Values are permanent and appended only. These are transport outcomes. An
application's own answer — `PERMISSION_DENIED`, `WRONG_STATE` and the rest — is the
`StatusCode` inside the response message, so one operation keeps one result vocabulary across
USB and radio.

| Code | Name | Meaning |
|---:|---|---|
| 0 | `COMPLETE` | Delivered, and for an object verified by length and SHA-256 |
| 1 | `TIMEOUT` | The stream's deadline passed |
| 2 | `RETRY_EXHAUSTED` | A fragment's retransmissions ran out |
| 3 | `CANCELLED` | The initiator abandoned the stream: operator, shutdown, or a newer request |
| 4 | `MALFORMED` | A header, a flag combination or a record did not decode, or fragments disagreed |
| 5 | `UNSUPPORTED` | The opening message is of a type the receiver does not handle, and was not critical |
| 6 | `UNSUPPORTED_CRITICAL` | The same, and it was critical |
| 7 | `TOO_LARGE` | Over the receiver's declared limit, refused before any data |
| 8 | `INTEGRITY_FAILED` | Reassembled length or SHA-256 did not match the manifest |
| 9 | `BUSY` | No free stream slot for this peer |
| 10 | `PEER_RESTARTED` | The peer's epoch advanced mid-stream, so its state is gone |
| 11 | `INTERNAL_ERROR` | |
| 12 | `UNKNOWN_STREAM` | A frame named a stream the receiver has no record of. Never sent in answer to a `CLOSE` |
| 13 | `RATE_LIMITED` | The receiver refuses this kind of request above its stated rate; echo's is 10 a second per peer |

### A single-fragment request and its response

A request that fits in one fragment, and a response that fits in one, are one stream of three
frames.

1. The initiator picks a `stream_id` (§ *Streams*). It sends one frame, `OPEN|DATA` (plus
   `CRITICAL` for a critical message), `frag_index 0`, `frag_total 1`, payload a `CtlEnvelope`.
2. The responder answers on the same `stream_id` with one frame, `DATA|CLOSE`, `frag_index 0`,
   `frag_total 1`: the close record (`COMPLETE`) followed by the response `CtlEnvelope`. A
   refusal at the transport level is a bare `CLOSE` with its code.
3. The initiator acknowledges the response with a bare `CLOSE COMPLETE` (D-079). It completes
   when the response arrives, not when its acknowledgement is delivered.

The response acknowledges the request. Until it arrives, the initiator resends its `OPEN` on
the retransmit schedule in § *Bounds*, at 60, 180 and 420 ms, each time under a new counter; a
responder that is already answering ignores the repeat. The responder resends its response on
the same schedule until the `CLOSE` arrives. Each side closes `TIMEOUT` 500 ms after its first
send if its answer never comes. The transport runs a request once. A caller that retries opens
a new stream, which D-064's request-ID cache makes safe.

### Longer messages and objects

A message longer than one fragment travels as 211-byte fragments, with up to 4 in flight.

- **How a message ends.** A message that expects an answer, a request, ends with plain `DATA`.
  The stream's final message, which nothing answers with data, ends with `DATA|CLOSE` on its
  last fragment, which is empty when the data's remainder is 208 to 210 bytes (§ *Flags*). Its
  receiver answers it, whatever its length, with a bare `CLOSE`: `COMPLETE`, or a failure
  (D-079). A bare `CLOSE COMPLETE` is never an answer to a request; an initiator that receives
  one while it waits for a response closes the stream `MALFORMED`.
- **Acknowledgement.** Each `DATA` frame a receiver accepts, new or repeated, schedules a
  cumulative `ACK`, except a request's last fragment, which the response acknowledges, and a
  final message's last fragment, which the bare `CLOSE` acknowledges. Each frame that shows a
  gap, new or repeated, schedules a `NACK`. Pending ACKs go as one frame carrying the newest
  state, and pending NACKs likewise.
- **Objects.** An object transfer is the same with the `ObjectManifest` as the opening message.
  The object's data is the final message.

### Streams

- **IDs.** The high bit of `stream_id` is 0 when the initiator has the lower logical address of
  the two peers, and 1 otherwise. The rest is random, the whole is nonzero, and it is neither
  in use nor remembered as closed for that peer. Two peers opening streams at once can never
  pick the same ID.
- **Unknown streams.** A frame for a stream the receiver has no record of is answered with a
  bare `CLOSE UNKNOWN_STREAM`. A `CLOSE` is never answered, so two confused peers cannot start a
  loop.
- **Closed streams.** A receiver remembers the 8 most recently closed stream IDs of each peer for
  2 s, with whether it closed each by sending a bare `CLOSE`, and with which code. It ignores
  frames for them, with one exception. If it closed the stream by sending a bare `CLOSE`, each
  repeated data-carrying frame (`OPEN|DATA`, `DATA` or `DATA|CLOSE`) draws that same `CLOSE`
  again, because the `CLOSE` was its answer and may have been lost (D-079). That covers a lost
  acknowledgement, a lost refusal and a lost `TIMEOUT` alike, and the memory covers a late
  `ACK`.
- **Opening the window.** An initiator sends only its `OPEN` fragment until it is acknowledged,
  then opens its window. A later fragment that overtook the `OPEN` would otherwise draw
  `UNKNOWN_STREAM`.

### Bounds

MVP and V1. A later decision may tune them from bench and car data.

| | Value | Why |
|---|---|---|
| Per-fragment retransmit timeout | 60 ms, doubling, capped at 240 ms | Above ESP-NOW's own MAC retries and one 60 Hz RT period, so a fragment is not resent while the link is still trying |
| Retransmissions per fragment | 4 (five transmissions), whether a timer or a `NACK` prompts them | At 10 % loss, 1 in 100,000 fragments exhausts |
| Deadline, single-fragment request | 500 ms from `OPEN` | Succeed or fail explicitly within 500 ms under 60 Hz RT |
| Deadline, single-fragment response | 500 ms from its first send, until the initiator's `CLOSE` arrives | The same bound for the answer |
| Deadline, multi-fragment stream | 2 s + 100 ms per fragment, never more than 60 s unless the opening message states a longer one | Explicit and bounded; an ECU package states its own |
| Deadline, multi-fragment response | 2 s + 100 ms × its `frag_total`, never more than 60 s from `OPEN`: for the initiator from the arrival of its first fragment, for the responder from that fragment's first send | A response's size is learned only when it arrives |
| Total attempts per stream | 2 × `frag_total` + 8; exhausting it closes `RETRY_EXHAUSTED` | Bounds a lossy link that keeps losing different fragments |
| Window | 4 fragments in flight per stream | |
| Streams | 2 open per peer per direction | One command and one object, so a status query is not queued behind a bundle |

A single-fragment request cannot reach `RETRY_EXHAUSTED`: its sends fall at 0, 60, 180 and
420 ms, and its 500 ms deadline comes first, so it closes `TIMEOUT`.

### `ctl` never starves `rt`

Invariant 4. The transmitter sends RT first. The `ctl` transmit budget is a bucket of 4
frames, refilled to 4 on every RT send, and every 1/60 s while no RT is sent. At 60 Hz that is
240 frames a second, far above what an MVP object needs and well below ESP-NOW's capacity, and
a device that publishes no RT gets the same rate. A `ctl` frame waiting for budget waits; an RT
frame never waits for `ctl`.

### `ctl` terminates. It does not retry forever.

> **A `ctl` stream either completes and verifies, or fails explicitly with a reason.**

- Bounded retransmissions per fragment, bounded total attempts, bounded wall-clock deadline,
  as above.
- On exhaustion: `CLOSE` with a failure code, surfaced to the operator. Never silent, never
  infinite.
- Resume-from-offset remains, but resuming is an operator-visible decision for anything that
  writes to a vehicle, not an automatic reflex.

### Message registry

The payload of an opening message, and of a response, is a `CtlEnvelope` from
[`../schema/control.proto`](../schema/control.proto). `msg_type` takes its values from
`CtlMessageType`; values are permanent.

| Value | Message | Notes |
|---:|---|---|
| 1 | `DeviceInfo` | |
| 2 | `ObjectManifest` | Opens an object transfer |
| 3 | `CommandRequest` | |
| 4 | `CommandResult` | |
| 5 | `StatusReport` | |
| 6 | `LogStatus` | |
| 7 | `EchoRequest` | A diagnostic round trip, harmless; never critical. A responder keeps a bucket of 10 tokens per peer, refilled at one per 100 ms; each echo takes one, and an echo that finds none closes `RATE_LIMITED` (D-075, D-077, D-079) |
| 8 | `EchoResponse` | The request's `sequence` and `payload`, byte for byte |
| 9 | `E2E_ENVELOPE` | V1. Always critical. The body is one envelope of § *V1 end-to-end envelopes — frozen*, not a protobuf message; B relays it between the Console and the target (D-097) |
| 10 | `JOIN` | V1. Always critical. The body is a 120- or 188-byte body of § *V1 join proof — frozen*, not a protobuf message (D-097) |

`EchoRequest.payload` is at most 1024 bytes, so an echo can span five fragments and exercise
the window and `NACK`.

- **Critical.** The `CRITICAL` flag on `OPEN` equals `CtlEnvelope.critical`. An opening
  message of a type the receiver does not handle closes `UNSUPPORTED`, or
  `UNSUPPORTED_CRITICAL` when it is critical, and is not acted on either way. A receiver that
  does not implement echo therefore closes it `UNSUPPORTED`.
- **`GetStatus`** over the radio is a `CommandRequest` with `get_status` set. Success is
  answered by a `StatusReport`, the message `GetStatusResponse` carries over USB. A refusal is
  answered by a `CommandResult` whose `status` says why.
- **The sender.** Over the radio, a `CommandRequest` carried as type 3 must have a `sender_id`
  equal to the device ID of the peer the frame authenticated as, or the request is refused
  `PERMISSION_DENIED`. Inside a type-9 envelope, `sender_id` is the Console ID and is not
  compared with the relaying peer: the envelope's key is the authority (D-084, D-097).
- **Command refusals.** A radio `CommandResult` uses the status and detail registries of
  [`17-mvp-usb-protocol.md`](17-mvp-usb-protocol.md), so one operation has one answer on both
  transports. The receiver checks the sender, then the command, then the request ID, then the
  boot nonce, and reports state revision 0 with every refusal (D-083):

  | Request over the radio | Status | Detail |
  |---|---|---|
  | `sender_id` not 16 bytes, or not the authenticated peer's device ID | `PERMISSION_DENIED` | `INVALID_IDENTIFIER` |
  | No command set | `UNSUPPORTED` | `UNKNOWN_MESSAGE_TYPE` |
  | `GetLogStatus`, in MVP | `UNSUPPORTED` | `NOT_IMPLEMENTED_IN_THIS_BUILD` |
  | Any other command but `GetStatus` | `PERMISSION_DENIED` | `LOCAL_USB_ONLY` |
  | A zero request ID | `INVALID_ARGUMENT` | `MALFORMED_PAYLOAD` |
  | A `boot_nonce` not 16 bytes | `INVALID_ARGUMENT` | `INVALID_IDENTIFIER` |
  | A target with no boot identity | `INTERNAL_ERROR` | `NONE` |
  | A nonce neither zero nor the current one | `WRONG_STATE` | `NONE` |

  In MVP no radio peer may mutate Hub state, whatever its role, so local-only is decided before
  role: a Gauge's mutation is `LOCAL_USB_ONLY` here, and `GAUGE_MAY_NOT_MUTATE` only over USB.

### One typed object-transfer protocol

Dictionary files, display bundles, logs, firmware and ECU packages use the same stream
mechanism. The `OPEN` payload is a nanopb manifest with at least:

```proto
message ObjectManifest {
  bytes      object_id          = 1;  // stable content identity
  ObjectType object_type        = 2;
  bytes      target_device_id   = 3;
  string     target_hw          = 4;
  uint32     format_version     = 5;
  uint64     encoded_size       = 6;
  uint64     decoded_size_limit = 7;
  bytes      sha256             = 8;  // exactly 32 bytes
}
```

Nanopb `.options` gives every `bytes` and `string` field a fixed `max_size`; decoding this
manifest performs no dynamic allocation.

The receiver rejects an unsupported type, wrong target, incompatible hardware/format, or
size beyond its declared limit before accepting data. Chunks go to inactive staging. `CLOSE`
can commit only after the exact encoded length and SHA-256 verify; otherwise the transfer
fails and the previous object remains active. Activation is atomic.

The same manifest opens the typed object transfer over a directly attached device's USB port
([`17-mvp-usb-protocol.md`](17-mvp-usb-protocol.md) § *Object transfer and layout install*),
so USB and the radio share the manifest, the object format and the receiver's activator and
stores. In MVP the USB transfer is the only one built, and a display bundle is the only type a
Gauge accepts (D-094).

Display bundles are declarative data only. They may contain layouts, images, fonts, palettes
and gauge-style parameters, but no scripts, bytecode, native modules or downloadable shaders.
Decoders validate pixel dimensions and decoded size before allocation. Formats 1 and 2, below,
carry layouts only.

For `OBJECT_TYPE_DISPLAY_BUNDLE` the manifest's fields are fixed by the bundle:

| Field | Value |
|---|---|
| `object_id` | equal to `sha256`: the content identity is the hash |
| `target_device_id`, `target_hw` | the bundle's own `target_device_id` and `target_hardware` |
| `format_version` | the bundle's own: 1 for format 1, 2 for format 2 |
| `encoded_size` | 1 to the receiver's advertised maximum |
| `decoded_size_limit` | equal to `encoded_size`: neither format is compressed |

### Display bundle format 1 — frozen

A display bundle is one protobuf message, `obduck.display.DisplayBundle` in
[`../schema/display.proto`](../schema/display.proto), bounded by `display.options` and generated
for both endpoints like the rest of the schema (D-094). It is the encoding of D-067's layout
model and holds nothing else. It is installed by the typed object transfer above. Gauges run format 1
until format 2, below, is frozen and built. A Gauge then decodes format 2 only (D-100).

```proto
enum DisplayProfile {               // values are permanent; an unknown value is refused
    DISPLAY_PROFILE_UNSPECIFIED = 0;
    DISPLAY_PROFILE_WAVESHARE_143_SH8601 = 1;       // 466 x 466, round
    DISPLAY_PROFILE_WAVESHARE_143_CO5300 = 2;       // 466 x 466, round
    DISPLAY_PROFILE_WAVESHARE_164_CO5300_V1 = 3;    // 280 x 456, portrait
    DISPLAY_PROFILE_WAVESHARE_164_CO5300_V2 = 4;    // 280 x 456, portrait
}
enum WidgetKind { WIDGET_KIND_UNSPECIFIED = 0; WIDGET_KIND_DIAL = 1; WIDGET_KIND_NUMBER = 2;
                  WIDGET_KIND_BAR = 3; WIDGET_KIND_LAMP = 4; }
message Colors  { uint32 background_rgb = 1; uint32 foreground_rgb = 2; uint32 accent_rgb = 3;
                  uint32 muted_rgb = 4; uint32 warning_rgb = 5; }
message Style   { WidgetKind kind = 1; Colors colors = 2; }
message SignalBinding { string signal_name = 1; string expected_unit = 2; }
message Scale   { float minimum = 1; float maximum = 2; uint32 decimals = 3; float dirty_epsilon = 4; }
message Bounds  { uint32 x = 1; uint32 y = 2; uint32 width = 3; uint32 height = 4; }
message Widget  { WidgetKind kind = 1; uint32 style_index = 2; string label = 3;
                  SignalBinding signal = 4; Scale scale = 5; Bounds bounds = 6; }
message View    { string name = 1; repeated Widget widgets = 2; }
message DisplayBundle {
    uint32 format_version = 1;        // 1
    bytes target_device_id = 2;       // 16 bytes, the Gauge's stable ID
    string target_hardware = 3;       // the board's hardware string, as in provisioning
    DisplayProfile display_profile = 4;
    bytes dictionary_sha256 = 5;      // 32 bytes: the dictionary this was compiled against
    bool follow_group = 6;
    uint32 default_view_index = 7;
    repeated Style styles = 8;
    repeated View views = 9;          // order is swipe order; widget order is paint order
}
```

`display.options` is the single source of D-067's bounds: a signal name of 39 bytes, an expected
unit of 11, a label of 15, a view name of 23 and a hardware string of 32 (each `max_size` one
more, for nanopb's terminator); 8 widgets per view, 16 styles and 8 views. With every bound at
its limit the largest valid encoding is `obduck_display_DisplayBundle_size`, 9,414 bytes.

**Field rules.** A decoder reads every `uint32` and enum value as unsigned, range-checks it
before narrowing it into the model, and assigns every value from the wire into a
zero-initialised model, never into the firmware's C++ defaults: in proto3 an omitted field
means 0.

| Field | Rule |
|---|---|
| `format_version` | 1, and equal to the manifest's |
| `target_device_id` | exactly 16 bytes, not all zero, equal to the device's stable ID |
| `target_hardware` | 1 to 32 bytes of printable ASCII, equal to the device's hardware string |
| `display_profile` | a known value; at install, equal to the panel the Gauge identified at boot |
| `dictionary_sha256` | exactly 32 bytes; at install, the SHA-256 of the Gauge's provisioned dictionary |
| `follow_group` | any value |
| `default_view_index` | below the number of views |
| `styles` | 0 to 16. A widget may reference only a style of its own kind. Unused or duplicate styles are accepted; the Console never emits them |
| `Style.kind`, `Widget.kind` | 1 to 4; 0 or an unknown value is refused |
| `Colors.*` | at most `0xFFFFFF`. The submessage is present even when every colour is 0 |
| `views` | 1 to 8 |
| `View.name` | 1 to 23 bytes of printable ASCII (`0x20` to `0x7E`) |
| `View.widgets` | 0 to 8 |
| `Widget.style_index` | below the number of styles |
| `Widget.label` | 0 to 15 bytes of printable ASCII |
| `SignalBinding.signal_name` | 1 to 39 bytes of the dictionary's `<ident>`, `[a-z][a-z0-9_]*`. A name that breaks the grammar could never resolve, so it is refused rather than degraded |
| `SignalBinding.expected_unit` | empty, accepting the dictionary's unit, or 1 to 11 bytes of `<unit>`, `[A-Za-z][A-Za-z0-9_]*` |
| `Scale.minimum`, `maximum` | finite binary32, minimum below maximum |
| `Scale.decimals` | 0 to 6 |
| `Scale.dirty_epsilon` | finite and at least 0 |
| `Bounds` | in panel pixels before the burn-in shift: x and y fit the model's `int16`, width and height at least 1, x + width and y + height within the panel the profile names |
| `Widget.signal`, `scale`, `bounds` | present |

The bundle has no renderer ABI. How a dial is drawn is the firmware's and may change without a
format change; what every field means may not.

**Signals and the dictionary.** Signals are named, never numbered (invariant 8). The widget kind
implies the type: a lamp takes `bool`, every other kind `f32`, and `expected_unit` is the
widget's half of invariant 1. `dictionary_sha256` binds the install, not the life of the
layout. At install the Gauge refuses a bundle compiled against another dictionary, then checks
every widget against its *parsed* provisioned dictionary, since the beacon may not have bound it:
a known signal of the wrong type or unit refuses the bundle, an unknown or retired one does not.
After a later dictionary change the Gauge keeps the layout and resolves it by name: a widget that
does not resolve shows `UNAVAILABLE`, the screen shows `DEGRADED`, and `GetObjectStatus` reports
`dictionary_current = false`. The bundle carries no project and none is checked.

**Target.** The device ID and hardware string are checked from the manifest before any byte is
staged, again from the bundle at commit, and at every boot. The display profile must match the
panel exactly at install; at boot it is not checked again. The geometry is not on the wire: it
comes from the profile. A Console retargets a document only between profiles of identical width,
height and clip shape.

**Evolution.** A bundle holds one format, and a Gauge accepts only the formats it lists in
`GetObjectStatus.supported_formats`. An unknown enum value is refused with a precise reason, so a
new widget kind or display profile may join format 1. An unknown field is skipped, as every
protobuf decoder does, so a field that changes what is drawn always starts a new format and an
older Gauge refuses it as an unsupported format. Producers never add a field within a format.
Raising a bound is a new format. Fields are never renumbered or reused. The Console's
`obduck/display-bundle-ir/v1` is a compiler form, not the wire.

**What makes a bundle invalid.** The firmware reports the first rule broken, in this order; the
Console's validator reports every issue. Each step runs over the styles and then the views and
widgets in order, and step 8 runs rule by rule.

1. It does not decode within `display.options`: truncation, a known field of the wrong wire
   type, a value wider than 32 bits, or a string, bytes or count over its bound. `DECODE_FAILED`
2. Its format is unsupported or differs from the manifest's. `FORMAT_UNSUPPORTED`
3. Its identity: a `target_device_id` that is not 16 bytes or is all zero, or a
   `dictionary_sha256` that is not 32 bytes, `ID_INVALID`; another device, `DEVICE_MISMATCH`;
   another hardware string, `HARDWARE_MISMATCH`; an unknown profile, `PROFILE_UNKNOWN`; at
   install only, another panel, `DISPLAY_PROFILE_MISMATCH`.
4. At install only, another dictionary. `DICTIONARY_MISMATCH`
5. A required submessage is absent: a style's `colors`, a widget's `signal`, `scale` or
   `bounds`. `FIELD_MISSING`
6. A value out of range before narrowing, named as the model's rule: a style kind,
   `STYLE_KIND_INVALID`; a colour, `STYLE_COLOR_INVALID`; a default view above 255,
   `DEFAULT_VIEW_OUT_OF_RANGE`; a widget kind, `WIDGET_KIND_INVALID`; a style index above 255,
   `STYLE_REFERENCE_OUT_OF_RANGE`; decimals above 255, `DECIMALS_INVALID`; x or y above 32,767
   or a width or height above 65,535, `BOUNDS_INVALID`.
7. `validate_layout()` fails, in its own order, without its dictionary check: `VIEW_REQUIRED`,
   `DEFAULT_VIEW_OUT_OF_RANGE`, `VIEW_NAME_REQUIRED`, `STYLE_REFERENCE_OUT_OF_RANGE`,
   `STYLE_KIND_MISMATCH`, `SIGNAL_NAME_REQUIRED`, `SCALE_INVALID`, `DECIMALS_INVALID`,
   `DIRTY_EPSILON_INVALID`, `BOUNDS_INVALID`, `BOUNDS_OUTSIDE_PANEL`.
8. A text grammar fails: `SIGNAL_NAME_INVALID`, `EXPECTED_UNIT_INVALID`, `LABEL_INVALID`,
   `VIEW_NAME_INVALID`, `HARDWARE_INVALID`.
9. At install only, a known active signal has the wrong type or unit: `SIGNAL_TYPE_MISMATCH`
   or `EXPECTED_UNIT_MISMATCH`.

A result names the view, widget and style indices the rule concerns, and a refused commit's
`human_detail` begins with the rule's name. At boot, steps 1 to 3 without the panel check and 5
to 8 apply; steps 4 and 9 do not, and a widget step 9 would refuse degrades instead.

**Producer rules,** normative for every encoder:

- Compile deterministically: styles deduplicated and sorted, views and widgets in authored order.
- Encode in field-number order and omit default values, as `protoc` does.
- Validate each float as binary32 rounds it (`Math.fround`): two values that round equal are not
  a valid scale, and a value that rounds to infinity is not finite.
- Write zero as +0.0, never -0.0.
- Always emit `colors`, `signal`, `scale` and `bounds`, including an empty `colors` for an
  all-black style.
- Refuse, before the transfer starts, anything the rules above refuse.

### Display bundle format 2 — candidate

Format 2 replaces format 1 (D-100). It is a candidate. It freezes once four things exist:
`display.proto` and `display.options` for format 2; the validator's rule order; a vector class
written by a generator with a Python self-check; and the style generator producing
`rounded_ring`'s tables and golden images. Until then, field names and numbers may change. The
model and the rules below may not change without a decision.

**What changes from format 1.**

| | Format 1 | Format 2 |
|---|---|---|
| Widget kinds | `dial`, `number`, `bar`, `lamp` | Adds `dual`, `columns`, `gforce`, `strip`, `xy` |
| Signals per widget | One `SignalBinding` and one `Scale` | 1 to 8 channels, each with its own signal, unit conversion, scale and thresholds |
| Per-widget choices | None | `variant`, `flags`, `param`, and a reference run on `xy`. Each channel adds `warn_lo`, `warn_hi`, `target` and `origin` |
| Style record | A widget kind and 5 colours | A compiled style, 7 colour roles, a value font, and a light-face flag |
| Display profiles | 1 to 4 | 1, 2 and 5. The portrait values 3 and 4 are refused |

**A style is compiled.** Its source is `schema/gauge_styles/<style_id>/style.json`, generated
into the firmware's and the Console's tables. The bundle names a style and carries no geometry.
How a style draws each kind is the firmware's, generated from that source. A Gauge that lacks
the named style or font refuses the bundle as an unknown enum value. `GetObjectStatus` reports
the style and font values an image supports.

**The message**, candidate. It is in [`../schema/display.proto`](../schema/display.proto) beside
format 1. Format 2's messages there have their own names (`DisplayBundleV2`, `ViewV2`,
`WidgetV2`, `StyleV2`, `ColorsV2`, `Channel`, `Point`), so format 1's generated code is unchanged
until format 1 is removed. The wire carries field numbers, not names. The two formats share
`DisplayProfile`, `WidgetKind` and `Bounds`. In outline:

```proto
enum WidgetKind  { ...; WIDGET_KIND_DUAL = 5; WIDGET_KIND_COLUMNS = 6; WIDGET_KIND_GFORCE = 7;
                   WIDGET_KIND_STRIP = 8; WIDGET_KIND_XY = 9; }     // 5 to 9: format 2 only
enum GaugeStyle  { GAUGE_STYLE_UNSPECIFIED = 0; GAUGE_STYLE_ROUNDED_RING = 1; ... }    // 7 styles
enum ValueFont   { VALUE_FONT_UNSPECIFIED = 0; VALUE_FONT_NUNITO_800 = 1; ... }        // 19 faces
enum DisplayUnit { DISPLAY_UNIT_UNSPECIFIED = 0; DISPLAY_UNIT_BAR = 1; ... }           // 14 units
enum WidgetFlag  { WIDGET_FLAG_NONE = 0; SHOW_VALUE = 1; SHOW_LABEL = 2; SHOW_PEAK = 4;
                   SHOW_LEVEL_BAR = 8; }
message ColorsV2 { uint32 background_rgb = 1; ... uint32 warning_rgb = 5; uint32 track_rgb = 6;
                   uint32 accent2_rgb = 7; }
message StyleV2  { reserved 1; ColorsV2 colors = 2; GaugeStyle style = 3;
                   ValueFont value_font = 4; bool light_face = 5; }
message Channel  { string label = 1; string signal_name = 2; string source_unit = 3;
                   DisplayUnit unit = 4; float gain = 5; float offset = 6; float minimum = 7;
                   float maximum = 8; uint32 decimals = 9; float dirty_epsilon = 10;
                   optional float warn_lo = 11; optional float warn_hi = 12;
                   optional float target = 13; optional float origin = 14; }
message Point    { float x = 1; float y = 2; }
message WidgetV2 { WidgetKind kind = 1; uint32 style_index = 2; reserved 3, 4, 5;
                   Bounds bounds = 6; uint32 channel_count = 7; uint32 variant = 8;
                   uint32 flags = 9; uint32 param = 10; uint32 reference_point_count = 11; }
message ViewV2   { string name = 1; repeated WidgetV2 widgets = 2;
                   repeated Channel channels = 3; repeated Point reference_points = 4; }
message DisplayBundleV2 { /* fields 1 to 7 as format 1's, format_version 2 */
                   repeated StyleV2 styles = 8; repeated ViewV2 views = 9;
                   uint32 brightness_percent = 10; }
```

**Brightness** is one level for the whole Gauge (D-101): `brightness_percent` from 20 to 100,
or 0 for unset, when the Gauge uses its built-in level, 63 %. The Console writes the project's one
level into every bundle it compiles, so a car's Gauges match. The Gauge sends the panel
`round(brightness_percent × 255 / 100)` when the bundle activates, and a view with a light-face
style gets 60 % of that level. The built-in layout uses the built-in level.

**A view owns its channels and reference points.** Widget *k*'s channels are the
`channel_count` entries that follow widget *k − 1*'s in the view's `channels`, and its reference
points follow the same rule in `reference_points`. The counts must add up to each list's length.
This makes the limit of 16 channels per view a bound that nanopb enforces, not only a rule. Nested
channels would make nanopb reserve 8 channels and a reference run for every one of 64 widgets:
108 KB, past its 64 KB message limit.

`GaugeStyle`, `ValueFont` and `DisplayUnit` list exactly the styles in
`schema/gauge_styles/index.json`, their palettes' value fonts, and the unit options in
`schema/gauge_catalogue/types.json`. `tools/check_gauge_enums.py` fails when they drift. Values
are appended and permanent.

Fields that format 1 used for something else are reserved, never reused. A format 1 decoder
therefore meets only unknown fields and refuses the bundle at its format check.

**Bounds.** Labels are 15 bytes, signal names 39 and source units 11, as in format 1. A view has
8 widgets, 16 channels and 102 reference points (two runs of 51). A widget has 1 to 8 channels and
at most 51 reference points. A bundle has 16 style records and 8 views. With every bound at its
limit, the largest encoding is `obduck_display_DisplayBundleV2_size`, 31,308 bytes.

**Field rules** beyond format 1's, which still apply where the field is unchanged:

| Field | Rule |
|---|---|
| `Style.style`, `Style.value_font` | A value the image supports. 0 or an unknown value is refused |
| `Style.colors` | Present, all seven roles at most `0xFFFFFF` |
| `WidgetV2.kind` | 1 to 9. A widget may reference any style: a style is no longer tied to a kind |
| `WidgetV2.channel_count` | `dial`, `number`, `bar` and `strip`: 1, `f32`. `lamp`: 1, `bool`. `dual`, `gforce` and `xy`: 2, `f32`. `columns`: 2 to 8, `f32`, all with the same `source_unit`, display unit, gain, offset, scale and `dirty_epsilon` |
| `ViewV2.channels`, `reference_points` | Their lengths equal the sums of the widgets' `channel_count` and `reference_point_count` |
| `Channel.signal_name` | As format 1's `signal_name` |
| `Channel.source_unit` | Required: 1 to 11 bytes of `<unit>`. It is the dictionary unit the conversion was written for |
| `Channel.unit` | A value the image's unit-text table has |
| `Channel.gain`, `offset` | Finite binary32. `gain` is not zero |
| A `lamp` channel | `source_unit` is `bool`, `unit` is unspecified, and every numeric field is unset: no conversion, scale, thresholds, target or origin |
| `Channel.minimum`, `maximum` | Finite, minimum below maximum, in the display unit |
| `Channel.decimals` | 0 to 3. The widest value the scale can produce, sign included, formats in at most 5 characters |
| `Channel.dirty_epsilon` | Finite and at least 0, in the display unit |
| `Channel.warn_lo`, `warn_hi` | Optional. Within the scale, and `warn_lo` below `warn_hi` when both are set. Refused on `lamp` and `gforce`. `columns` reads channel 0's and refuses them on the others |
| `Channel.target`, `origin` | Optional. On `dial`, `bar` and `dual` only, within the channel's scale |
| `WidgetV2.variant` | `dial`: 0 for a 270° sweep, 1 for a 180° sweep. `bar`: 0 horizontal, 1 vertical. Every other kind: 0 |
| `WidgetV2.flags` | `WidgetFlag` bits. An unknown bit is refused. There is no default: 0 shows neither value nor label |
| `WidgetV2.param` | `strip`: 0 for the default 30 s, or a window of 10 to 300 s. `gforce`: 0 for the default 8 samples, or a trail of 4 to 16. Every other kind: 0 |
| `WidgetV2.reference_point_count` | `xy` only, 0 to 51. Its points have x not decreasing, and both coordinates within the widget's channels' scales |
| `display_profile` | 1, 2 or 5 |
| `brightness_percent` | 0 for unset, or 20 to 100 |

Bounds may overlap, and the widget list is the paint order, as in format 1.

**Units.** A channel shows `gain × value + offset`. The scale, thresholds, target, origin,
`dirty_epsilon` and reference run are all in the display unit. At install, a known signal whose
dictionary unit differs from `source_unit` refuses the bundle. After a later dictionary change,
that channel is `UNAVAILABLE`, and its gain is never applied. A Gauge never combines two signals.

**States.** Each channel resolves to `VALUE`, `NO_DATA`, `UNAVAILABLE` or `BLOCKED` exactly as
a format 1 widget does. `columns` and `dual` show each channel's state. `gforce` and `xy` are
`NO_DATA` when either channel is. No state shows a stale value. A peak marker, a `gforce` peak
envelope and an `xy` reference run are records and stay during `NO_DATA`.

**What makes a format 2 bundle invalid.** The firmware reports the first rule broken, in this
order. The Console's validator reports every issue.
- **Order within a step:** each step runs over the styles, then the bundle's own fields
  (`brightness_percent` and `default_view_index`), then the views in order, each view's widgets
  in order, and each widget's channels in order. For each element it applies the step's rules
  in the order listed. Step 7 checks a view's two count sums after its widgets.
- **Indices:** a result names the view, widget, channel and style indices the rule concerns. A
  channel's index counts within its widget.
- **Channels before step 7:** widget *k* owns the channels from the running sum of the earlier
  widgets' `channel_count`, up to its own, cut at the end of the list. A channel that no widget
  owns is not judged until step 7 refuses the counts.
- **Rule names:** rules shared with format 1 keep format 1's names.

1. It does not decode within `display.options`: truncation, a known field of the wrong wire
   type, a value wider than 32 bits, or a string, bytes or count over its bound. `DECODE_FAILED`
2. `format_version` is not 2, or differs from the manifest's. `FORMAT_UNSUPPORTED`
3. Its identity, as in format 1: `ID_INVALID`, `DEVICE_MISMATCH`, `HARDWARE_MISMATCH`, then
   `PROFILE_UNKNOWN` for a profile that is not 1, 2 or 5 (the portrait 3 and 4 included), and
   at install only `DISPLAY_PROFILE_MISMATCH`.
4. At install only, another dictionary. `DICTIONARY_MISMATCH`
5. A required submessage is absent: a style's `colors`, or a widget's `bounds`. `FIELD_MISSING`
6. A value out of range before narrowing:
   - a style or value font that is 0 or the image lacks: `STYLE_UNSUPPORTED`,
     `VALUE_FONT_UNSUPPORTED`;
   - a colour above `0xFFFFFF`: `STYLE_COLOR_INVALID`;
   - a widget kind that is not 1 to 9: `WIDGET_KIND_INVALID`;
   - a display unit the image's unit table lacks: `DISPLAY_UNIT_INVALID`;
   - a flag bit that is not defined: `FLAGS_INVALID`;
   - a `brightness_percent` from 1 to 19, or above 100: `BRIGHTNESS_INVALID`;
   - a default view above 255, a style index above 255, decimals above 255, or bounds
     wider than format 1 allows: format 1's names.
7. The structure:
   - no view: `VIEW_REQUIRED`;
   - a default view at or past the number of views: `DEFAULT_VIEW_OUT_OF_RANGE`;
   - an empty view name: `VIEW_NAME_REQUIRED`;
   - a style index at or past the number of styles: `STYLE_REFERENCE_OUT_OF_RANGE`;
   - a `channel_count` the kind does not take: `CHANNEL_COUNT_INVALID`;
   - channel counts that do not add up to the view's channel list: `CHANNELS_MISMATCH`;
   - a `reference_point_count` on a kind other than `xy`, or above 51:
     `REFERENCE_COUNT_INVALID`;
   - reference point counts that do not add up to the view's point list:
     `REFERENCE_POINTS_MISMATCH`;
   - a zero width or height: `BOUNDS_INVALID`;
   - bounds outside the panel: `BOUNDS_OUTSIDE_PANEL`.
8. Each channel:
   - no signal name: `SIGNAL_NAME_REQUIRED`;
   - no source unit: `SOURCE_UNIT_REQUIRED`;
   - a `lamp` channel whose source unit is not `bool`, or that sets a unit or any numeric
     field: `LAMP_CHANNEL_INVALID`. A float is set when its bits are not +0.0, or, for an
     optional field, when it is present. The rules below do not run on a `lamp` channel;
   - any other channel with no unit: `DISPLAY_UNIT_REQUIRED`;
   - a gain that is zero or not finite, or an offset that is not finite: `CONVERSION_INVALID`;
   - format 1's `SCALE_INVALID`, then `DECIMALS_INVALID` for more than 3 decimals;
   - a scale whose widest value needs more than 5 characters: `VALUE_TOO_WIDE`. The width is the
     longer of the minimum and the maximum, each written as C's `printf("%.*f")` writes it,
     with exactly `decimals` digits after the point. A negative value keeps its `-` even
     when it rounds to zero: −0.0004 at 3 decimals is `-0.000`, 6 characters. −0.0 is not
     negative;
   - format 1's `DIRTY_EPSILON_INVALID`;
   - a threshold that is not finite, outside the scale, not below the other threshold, on a
     `gforce`, or on a `columns` channel other than the widget's channel 0:
     `THRESHOLD_INVALID`;
   - a target or origin that is not finite, outside the scale, or on a kind other than
     `dial`, `bar` and `dual`: `TARGET_INVALID`, `ORIGIN_INVALID`;
   - a `columns` channel whose source unit, unit, gain, offset, minimum, maximum, decimals or
     `dirty_epsilon` differs from the widget's channel 0: `COLUMNS_MISMATCH`.

   "Within the scale" includes both ends.
9. Each widget:
   - a variant the kind does not take: `VARIANT_INVALID`;
   - a `param` outside its kind's range: `PARAM_INVALID`;
   - a reference point that is not finite, whose x is outside channel 0's scale or y outside
     channel 1's, or whose x is below the previous point's: `REFERENCE_RUN_INVALID`.
10. A text grammar, on the channels and then the view name: `SIGNAL_NAME_INVALID`,
    `SOURCE_UNIT_INVALID`, `LABEL_INVALID`, `VIEW_NAME_INVALID`. Step 3 has already
    required the device's own hardware string, so format 2 has no rule for its grammar.
11. At install only, a known active signal has the wrong type for its kind
    (`SIGNAL_TYPE_MISMATCH`), or a unit other than the channel's `source_unit`
    (`SOURCE_UNIT_MISMATCH`).

A refused commit's `human_detail` begins with the rule's name. `docs/17`'s mapping of rules to
statuses and details applies, and every new rule is `INVALID_ARGUMENT` /
`BUNDLE_CONTENT_INVALID`. At boot, steps 1 to 3 without the panel check, and steps 5 to 10,
apply. Steps 4 and 11 do not. A bundle compiled against another dictionary is kept, with
`dictionary_current = false`, as in format 1. A channel that step 11 would refuse is
`UNAVAILABLE` instead.

**Producer rules** are format 1's, plus four:
- Write each view's channels and reference points in widget order.
- Compute `flags` from the user's choices. It has no default: 0, which the wire omits, shows
  neither value nor label.
- Leave every numeric field of a `lamp` channel unset.
- Write the open project's brightness in `brightness_percent` for one of its own Gauges. Write 0
  for a Gauge the project does not hold, and when no project is open.

ECU packages add a target ECU identity and an ECU-image-key signature over the canonical
manifest and content hash. B transports the object but cannot authorize it. A accepts an ECU
package only in `MAINTENANCE_RX`; successful staging does not change A's CAN mode.

## Is there a standard we should use instead?

Partly yes, and the part that matters most is the part I was most likely to get wrong.

| Layer | Verdict |
|---|---|
| V1 provisioning authentication | SRP6a from ESP-IDF's `esp_srp.c` (RFC 5054 3072-bit group, SHA-512), vendored unmodified, inside the class-12 bootstrap frame. Protocomm and its AES-GCM session are not used (D-096). |
| V1 runtime pairwise channel | Provision an independent random root secret per peer edge and derive purpose/direction-separated application keys plus any native ESP-NOW LMK. |
| Conditional public/multi-owner join | Use a certificate-backed reviewed Noise handshake when that trust profile is triggered; do not burden V1 with it. |
| Control messages | Keep nanopb. Already standard. |
| Byte-stream framing | Keep COBS. Already standard. |
| Bulk transfer / OTA | The `ctl` object transfer above, over ESP-IDF's `esp_now` API. The `espressif/esp-now` component was evaluated and not adopted (D-073). |
| RT telemetry frame | No standard fits. Hand-rolled, specified above. |
| Vehicle signal definitions | **Adopt DBC** — see `06`/D-021. |
| CoAP block-wise, QUIC | Rejected. Impedance mismatch costs more than it saves. |

### MVP/V1 private-fleet pairwise key separation — frozen

Certificates and Noise are deferred for the private V1 fleet. Provisioning assigns one
independent 32-byte random **pair root** to each A/B, A/C, or B/C edge. Implementations must
not use that root directly for packets or reuse it on another edge.

The derivation is RFC 5869 HKDF-SHA-256, with extract and independently labelled expand
operations. Inputs have fixed sizes:

| Input | Size |
|---|---:|
| `pair_root` / IKM | 32 B |
| `project_id` | 16 B |
| `low_id`, `high_id` | 16 B each |

`low_id` and `high_id` are the two stable device IDs sorted by unsigned lexicographic byte
order. Equal IDs are invalid. All labels below are the exact case-sensitive ASCII bytes
shown, followed by one `0x00` delimiter. `||` means byte concatenation.

```text
salt = SHA-256(
    ASCII("OBDuck/pair-root/salt/v1") || 0x00 ||
    project_id || low_id || high_id
)

prk = HKDF-Extract-SHA256(salt, pair_root)

ctl(sender, receiver) = HKDF-Expand-SHA256(
    prk,
    ASCII("OBDuck/pair-root/ctl/v1") || 0x00 || sender_id || receiver_id,
    32
)

espnow_lmk = HKDF-Expand-SHA256(
    prk,
    ASCII("OBDuck/pair-root/espnow-lmk/v1") || 0x00 || low_id || high_id,
    16
)

join_proof(prover, verifier) = HKDF-Expand-SHA256(
    prk,
    ASCII("OBDuck/pair-root/join-proof/v1") || 0x00 || prover_id || verifier_id,
    32
)
```

Thus the derived values are:

- 32-byte application CTL key low→high;
- 32-byte application CTL key high→low;
- one 16-byte native ESP-NOW LMK shared by that peer edge;
- 32-byte join/key-possession proof keys in either required direction.

Never slice one large output into these purposes, omit Extract, substitute a zero salt, or
use a human-readable UUID representation. Directional labels prevent reflection; project and
canonical peer context prevent cross-project/edge reuse. This construction follows RFC 5869;
its `info` parameter is specifically intended to bind output keys to protocol context.

#### Frozen KDF vector 1

Full machine-readable values live in
[`../schema/testvectors/pair_root_kdf_v1.json`](../schema/testvectors/pair_root_kdf_v1.json).

| Value | Hex |
|---|---|
| `pair_root` | `000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f` |
| `project_id` | `00112233445566778899aabbccddeeff` |
| `low_id` | `102132435465768798a9babcbddcedfe` |
| `high_id` | `2031425364758697a8b9cadbecfd0e1f` |
| `salt` | `00e43bd2317c12213b9ad5b86a38412ec090a23000a19c09b31f461ba4c4d1b5` |
| `prk` | `1a93a36437b242db1d5670a2464deaa14b72df010061ffe39f25ee3917e3cf5a` |
| CTL low→high | `a4489e6dbbb4f775a3a13e5c3c149a47ae6a30d94bc223fb7e004bbea4cb43b6` |
| CTL high→low | `86e57a2632fde976591e18ecc564df39f9ff1b533a175c186e3c9defc5be06c4` |
| ESP-NOW LMK | `42a195bbab9a1fe8be6728043509113c` |
| Join proof low→high | `a8cd57518a58428447178988b8730188fbefb3c0ebd74f83a72feda00e40d73a` |
| Join proof high→low | `f4699c84e96febd2e36201e03d3aa6b55e400b6591d16a0dc0bb4fd94c27e6e9` |

Application `ctl` then uses the same explicit `(src, epoch, counter)` nonce and replay rules
as the transport above. Native ESP-NOW encryption is defence in depth and link delivery; it
does not replace application authentication or permission checks.

**The ESP-NOW primary master key is a fixed public constant (D-076):** the 16 bytes of ASCII
`OBDuck-PMK-v1` followed by three `0x00` bytes, hex `4f424475636b2d504d4b2d7631000000`.
Every device sets it explicitly with `esp_now_set_pmk()` when its link starts, so two builds
agree whatever ESP-IDF's own default is. It is not a secret and nothing relies on it being
one. ESP-IDF documents the PMK as the key that encrypts each stored LMK, and the LMK as the key
that encrypts the frame. Whether two devices whose PMKs differ still exchange encrypted frames
is for the protocol bench to record, not for this document to assume (D-079). Native
encryption's secrecy rests on the per-edge LMK above, and no frame is ever authenticated by
native encryption alone. Each encrypted peer occupies one of ESP-IDF's
encrypted-peer slots (`CONFIG_ESP_WIFI_ESPNOW_MAX_ENCRYPT_NUM`), so an image with more LMK
peers than its configured limit raises it.

This has no forward secrecy: compromise of a pair root exposes recordings for that pair.
That is an accepted V1 private-fleet tradeoff. A certificate/Noise design can return when a
real third-party or multi-owner requirement justifies its cost.

### Conditional public/multi-owner session profile

If the triggers in [`05-security.md`](05-security.md) are met, a certificate-backed Noise
handshake replaces provisioned pair roots for session establishment. Use Noise for the
handshake and key split, then feed its direction-separated outputs into this document's
datagram transport with explicit transmitted counters. Do not use Noise transport messages
with implicit counters on lossy ESP-NOW.

This profile adds proof of certified-key possession, transcript binding, and forward secrecy.
It reuses `NetHeader`, RT/CTL bodies, replay windows, object transfer, and permissions. Exact
pattern choice (`IK`, `XX`, or another reviewed pattern), certificate encoding, revocation,
and vectors are intentionally not frozen until the profile has a real owner-transfer or
third-party enrollment requirement.

### V1 provisioning bootstrap — frozen

A device without project keys speaks only this protocol, on the commissioning channel, in
ESP-NOW frames of at most 250 bytes without native ESP-NOW encryption (D-096). Its bytes are
frozen by vector class 12, `schema/testvectors/provisioning_bootstrap_v1.json`; the section
takes effect for an endpoint once that endpoint passes the vectors.

- **C** broadcasts `DISCOVERY`, and unicasts every response to the MAC the request came from,
  taken from receive metadata.
- **B** forwards frames unchanged, in both directions, between the Console's USB and the
  candidate's MAC. B may read bytes 0–13 to route frames and to report candidates. It never
  reassembles, alters, delays on purpose, or originates a bootstrap frame.
- **The Console** is the PAKE client and the only requester. C is the server and the only
  responder.

`NetHeader` is never used here, and a bootstrap frame cannot be taken for a project frame: its
first byte is `0xA8`, never `0xA7`.

#### Frame

| Off | Size | Field | Rule |
|---:|---:|---|---|
| 0 | u8 | `magic` | `0xA8`. Frozen forever. Any other value: drop silently. |
| 1 | u8 | `major` | `1`. Offset and meaning frozen forever, as for `NetHeader`. |
| 2 | u8 | `minor` | `0`. A higher minor is accepted (§ *Versions* below). |
| 3 | u8 | `kind` | Registry below |
| 4 | 8 B | `session_id` | C's random window identity, raw bytes, never all zero |
| 12 | u16 | `seq` | `0` for `DISCOVERY`. At least 1 for every request and response. |
| 14 | u8 | `frag_index` | `0 … frag_total − 1` |
| 15 | u8 | `frag_total` | `1 … 10` |
| 16 | ≤ 234 B | fragment | Every fragment but a message's last carries exactly 234 bytes. The last carries 1–234. |

A message is at most 10 × 234 = **2340 bytes**, and fragment *k* starts at byte 234 × *k* of
its message. A sender refuses to send a longer one. Integers in the header are little-endian;
the SRP values (A, B, salt, M1, M2) are big-endian octet strings.

| `kind` | Name | Direction | Message bytes |
|---:|---|---|---|
| `0x01` | `DISCOVERY` | C → broadcast | § *DISCOVERY*, one fragment, `seq` 0 |
| `0x10` | `PAKE_START` | Console → C | `suite (u8) ‖ A (384 B)` = 385 |
| `0x11` | `PAKE_CHALLENGE` | C → Console | `salt (16 B) ‖ B (384 B)` = 400 |
| `0x12` | `PAKE_PROOF` | Console → C | `M1 (64 B)` |
| `0x13` | `PAKE_CONFIRM` | C → Console | `M2 (64 B)` |
| `0x14` | `PAKE_REJECT` | C → Console | `reason (u8) ‖ attempts_left (u8)` |
| `0x20` | `SEALED` | both | `ciphertext ‖ tag (16 B)` (§ *Key schedule and sealed records*) |

C answers request *n* with response `seq` *n*.

| `PAKE_REJECT` reason | Name | Meaning |
|---:|---|---|
| 1 | `WRONG_PROOF` | M1 did not verify. One attempt used. |
| 2 | `LOCKED_OUT` | The third failed proof. The window is closed. |
| 3 | `UNSUPPORTED_SUITE` | |
| 4 | `BAD_STATE` | A proof with no attempt open, a sealed record before `PAKE_CONFIRM`, or a `PAKE_START` or `PAKE_PROOF` after it |
| 5 | `BAD_PUBLIC_VALUE` | A is shorter than 384 bytes or not in `[1, N − 1]` |

`attempts_left` is 3 minus the failed proofs so far. A reject is unauthenticated, so the
Console treats it only as "this attempt failed".

#### `DISCOVERY`

| Off | Size | Field | Rule |
|---:|---:|---|---|
| 0 | u8 | `suite` | `0x01` = SRP6a-3072-SHA512 with the key schedule below |
| 1 | u8 | `device_role` | `DeviceRole` from `control.proto`. `3` (Gauge) in V1. |
| 2 | u8 | `window_seconds_left` | Whole seconds left in the window, 0–120, advisory, for the Console's countdown |
| 3 | u8 | `hw_rev_len` | 0–24 |
| 4 | u32 | `capabilities` | Self-declared and not trustworthy. Zero in V1. Bits are appended only. |
| 8 | `hw_rev_len` B | `hw_rev` | Printable ASCII |

- C sends it every 500 ms while its window is open and no PAKE has completed, and stops at
  `PAKE_CONFIRM`.
- It carries no code, verifier, key or stable device ID. Its fields are advisory: the
  authoritative device report is `Hello` over the sealed session.
- The visual identifier is the first two bytes of `session_id`, which C shows beside the code
  and the Console beside the candidate, as four uppercase hexadecimal digits.

#### SRP6a, matching ESP-IDF v5.5.5 `esp_srp.c` byte for byte

| Symbol | Definition |
|---|---|
| N, g | RFC 5054 Appendix A, the 3072-bit group, g = 5 |
| H | SHA-512 |
| I | ASCII `OBDuck/pake/v1` (14 bytes). Fixed and never transmitted. |
| P | The eight displayed digits as ASCII, no separator. C draws them from its CSPRNG: a u32, drawn again while it is at least 4,200,000,000, then reduced mod 10^8 and written with leading zeros. |
| salt | 16 random bytes, always 16, always used as bytes and never as an integer |
| x | `H(salt ‖ H(I ‖ ":" ‖ P))`, as a 512-bit big-endian integer |
| v | `g^x mod N` |
| k | `H(PAD(N) ‖ PAD(g))`. PAD left-pads with zeros to 384 bytes. |
| a, A | Console. `a` is at least 256 random bits. `A = g^a mod N`, sent as exactly 384 bytes. |
| b, B | C, inside `esp_srp.c`. `b` is 256 random bits. `B = (k·v + g^b) mod N`, sent left-padded to 384 bytes. |
| u | `H(PAD(A) ‖ PAD(B))`. Abort if u = 0. |
| S | C: `(A · v^u)^b mod N`. Console: `(B − k·g^x)^(a + u·x) mod N`. |
| K | `H(S_min)`, 64 bytes. **`S_min` is S big-endian with no leading zero byte.** |
| M1 | `H( (H(N) ⊕ H(PAD(g))) ‖ H(I) ‖ salt ‖ A ‖ B_min ‖ K )`. **A is its 384 bytes; `B_min` is B with no leading zero byte.** |
| M2 | `H( A ‖ M1 ‖ K )` |

- The quirks in bold are `esp_srp.c`'s and are normative here. Vector class 12 pins both,
  with a 383-byte B and a short S, and ESP-IDF's published `wifiprov` salt and verifier anchor
  x and v.
- C computes the salt and verifier itself once per window and never calls
  `esp_srp_gen_salt_verifier()` or `esp_srp_srv_pubkey()`: ESP-IDF v5.5.5 returns a 15-byte
  salt from them about one time in 256 (D-096). It then uses `esp_srp_set_salt_verifier()`,
  `esp_srp_srv_pubkey_from_salt_verifier()`, `esp_srp_get_session_key()` and
  `esp_srp_exchange_proofs()`.
- C refuses an A outside `[1, N − 1]` before `esp_srp.c` sees it. The Console aborts on a B
  outside `[1, N − 1]`, and compares M2 in constant time.

#### Session rules

**Lockstep.** The Console has at most one outstanding request.

- Its first `PAKE_START` in a session has `seq` 1. Every new request takes the next `seq`,
  including a new `PAKE_START` after a reject. A retransmission repeats the identical frames.
- C keeps the last answered `seq` *L* (0 before its first answer) and the exact frames of that
  answer. A complete request with `seq` = *L* is answered by resending those frames, and
  nothing else happens. `seq` = *L* + 1 is processed. Every other `seq`, `seq` 0 included, is
  dropped.
- A request C drops, ignores or rate-limits does not advance *L*. **A `SEALED` request that
  fails authentication is dropped and does not advance *L*,** so an injected frame cannot
  desynchronise the session.
- The Console accepts response frames only for its outstanding `seq`.
- `seq` never wraps. At `0xFFFF` the session ends.

**Reassembly.** Each side reassembles one message at a time.

- A fragment whose `seq`, `kind` or `frag_total` differs from the message in progress replaces
  it. A repeated fragment overwrites its copy. Fragments may arrive in any order.
- These frames are malformed and dropped: shorter than 16 or longer than 250 bytes,
  `frag_total` 0 or above 10, `frag_index` ≥ `frag_total`, an empty fragment, a fragment before
  the last of other than 234 bytes, or, at C, a `session_id` other than its current one or a
  `major` other than 1.

**What C does with a complete request,** in this order:

1. After `PAKE_CONFIRM`, frames of the session are accepted only from the MAC that completed
   the PAKE.
2. `PAKE_START`: after `PAKE_CONFIRM`, `BAD_STATE`. Otherwise, if C has acted on two
   `PAKE_START`s in the last 1000 ms, the request is dropped. Otherwise it discards the
   previous attempt's b and B, and answers `UNSUPPORTED_SUITE` for a suite other than 1,
   `BAD_PUBLIC_VALUE` for an unusable A, or `PAKE_CHALLENGE` from a fresh b.
3. `PAKE_PROOF`: after `PAKE_CONFIRM`, or with no attempt open, `BAD_STATE`. Otherwise the
   attempt ends: a valid M1 is answered `PAKE_CONFIRM`; an invalid one, or one shorter than 64
   bytes, is a failed proof, answered `WRONG_PROOF`, or `LOCKED_OUT` at the third, after which
   C drops every frame of the session and a new window waits the delay
   `16-v1-wireless-provisioning.md` sets.
4. `SEALED`: before `PAKE_CONFIRM`, `BAD_STATE`. Otherwise the record is opened (§ *Key
   schedule and sealed records*) and its inner message handled (§ *Inner types*).
5. Any other `kind` is ignored.

Bytes after the known fields of a message are ignored.

**C's timers, on its monotonic clock.** The window runs 120 s from the gesture to
`PAKE_CONFIRM`; the transaction then has 300 s to `CommitProvision`. A frame that arrives at
or after either limit is dropped. On expiry, and on cancel (a short press), C erases the code,
verifier, SRP state, session keys and staging, and forgets `session_id`.

**The Console's timers, recommended rather than wire-visible.** First retransmission at
250 ms, doubling to 1 s, at most 8 sends; then an explicit failure, never a silent retry
(invariant 13's spirit). At most three `PAKE_START`s per typed code, and never a silent retry
of a code.

#### Key schedule and sealed records

```text
TH    = SHA-256( ASCII("OBDuck/pake/transcript/v1") ‖ 0x00 ‖ session_id (8) ‖ suite (1) ‖
                 salt (16) ‖ A (384) ‖ B (384, padded) ‖ M1 (64) ‖ M2 (64) )
prk   = HKDF-Extract-SHA256(salt = TH, IKM = K (64))
k_c2d = HKDF-Expand-SHA256(prk, ASCII("OBDuck/pake/console-to-device/v1") ‖ 0x00, 32)
k_d2c = HKDF-Expand-SHA256(prk, ASCII("OBDuck/pake/device-to-console/v1") ‖ 0x00, 32)
```

A `SEALED` message is `ChaCha20-Poly1305(key, nonce, AAD, inner) ‖ tag`, then fragmented.

- `key` is `k_c2d` from the Console and `k_d2c` from C.
- `nonce[12] = dir (1) ‖ 0x00 0x00 ‖ seq (u32 LE) ‖ 0x00 × 5`. `dir` is `0x01` for
  Console → C and `0x02` for C → Console: this document's nonce shape, with `src` replaced by
  the direction and a zero epoch.
- `AAD` is frame bytes 0–13 (`magic` to `seq`), which every fragment of the message shares.
- `inner = inner_type (u8) ‖ inner_body`, at most 2340 − 16 = 2324 bytes.

Each `(key, nonce)` protects one plaintext. C seals its answer to `seq` *n* once and resends
those exact bytes; the Console never re-encrypts a request under a used `seq`. Both ends erase
the keys at commit, abort, cancel or expiry. Neither key is stored.

#### Inner types

| `inner_type` | Direction | `inner_body` |
|---:|---|---|
| `0x00` | C → Console | `ERROR`: `u16 code`. `1` = unsupported inner type, `2` = an empty inner message. |
| `0x01` | both | `PRODUCT_RECORD`: one `17-mvp-usb-protocol.md` decoded record without its CRC (`UsbHeader ‖ payload`). Requests carry the `REQUEST` flag, responses `RESPONSE`. |
| `0x02` | both | `E2E_ENVELOPE`: one class-11 envelope (§ *V1 end-to-end envelopes*), for repair |

Over this path C serves only `Hello`, `GetStatus`, `BeginProvision`, `WriteProvisionChunk`,
`GetProvisionStatus`, `CommitProvision` and `AbortProvision`, and refuses every other type
`UNSUPPORTED` under `17-mvp-usb-protocol.md`'s own rule. The transaction, staging and D-085
rules are that document's, unchanged. Over the radio, `Hello` advertises a chunk limit of at
most 1024 bytes, so a `WriteProvisionChunk` record seals into five fragments.

#### Versions

- C drops a frame whose `major` is not 1: it cannot answer in a format the sender understands.
- The Console reads C's `major` and `minor` from `DISCOVERY` and refuses to start with an
  unsupported major ("incompatible device firmware").
- A higher `minor` is accepted. An unknown `kind` is ignored, an unknown `suite` draws
  `UNSUPPORTED_SUITE`, and an unknown `inner_type` draws `ERROR 1`.
- A later certificate or Noise enrollment profile takes new `kind` and `suite` values, or a
  new major. It never reinterprets these.

### V1 end-to-end envelopes — frozen

One format carries every end-to-end message between the Console and a target that B relays
(D-097): Console ↔ A roster and runtime messages (vector class 10,
`schema/testvectors/admin_envelope_v1.json`) and Console ↔ C management messages (class 11,
`schema/testvectors/management_envelope_v1.json`). The section takes effect for an endpoint
once that endpoint passes its class.

B sees routing metadata and ciphertext only. A/C pair roots must never occur in B-readable
payload.

#### Envelope

| Off | Size | Field | Rule |
|---:|---:|---|---|
| 0 | u8 | `magic` | `0xAE`. Frozen forever. |
| 1 | u8 | `major` | `1` |
| 2 | u8 | `minor` | `0` |
| 3 | u8 | `purpose` | `0x01` roster (class 10), `0x02` runtime (class 10), `0x03` management (class 11) |
| 4 | u8 | `direction` | `0x01` Console → target, `0x02` target → Console |
| 5 | u8 | `kind` | Per purpose, below |
| 6 | u16 | `body_length` | Ciphertext length, 0–512 |
| 8 | 16 B | `project_id` | |
| 24 | 16 B | `target_id` | The stable ID of the target, A (class 10) or the C (class 11), in both directions. B routes by it. |
| 40 | 12 B | `nonce` | 12 bytes from the sender's CSPRNG, fresh for every envelope |
| 52 | `body_length` | ciphertext | ChaCha20-Poly1305 of the protobuf body |
| 52 + n | 16 B | tag | AAD = bytes 0–51 |

- An envelope is at most 580 bytes.
- **Random nonces** are safe here: a key protects at most thousands of envelopes over a
  project's life, far below the 2^32 bound for random 96-bit nonces, and they need no state on
  a Console that keeps no continuity across restarts (D-064's reasoning). A sender whose random
  source fails sends nothing.
- Bodies are protobuf messages of package `obduck.admin`, defined by the tables below:
  `schema/admin.proto` must match them field for field, and its `admin.options` bounds every
  `bytes` field at the size its rule gives. An encoder writes fields in
  ascending field-number order, once each, with default values omitted, and always writes a
  set message field even when it is empty, which is what nanopb and ts-proto do. A receiver
  decodes any valid encoding and never re-encodes to compare: the tag covers the exact bytes.
- **Refusals before the envelope opens are a plain, unauthenticated `CommandResult`** with
  request ID 0 and state revision 0. **Every answer after it opens is an envelope** of the
  purpose's answer kind, sealed under its target → Console key.
- **An answer that is not sealed is never an outcome.** B, or anything else on the path, can
  drop a sealed `OK` and forge a plain refusal in its place. So the Console treats a plain
  refusal, like a missing answer, as an unknown outcome until a sealed answer settles it
  (D-098):
  - for a runtime command, a sealed `GetStatus`, read once the command's deadline has passed,
    shows whether its effect holds; before the deadline the Console may also resend it. The
    result cache answers a resend with the first result, sealed; a sealed
    `STATE_REVISION_MISMATCH` alone does not say whether the first applied, so the Console then
    reads `GetStatus`;
  - for a roster or management request, the same request resent under a fresh challenge gets a
    sealed result: `OK` with `already_applied` when the first was applied, and otherwise the
    target's own answer.

  Until then the Console reports neither success nor failure. It shows the plain refusal as
  an unverified report from the path, and an outcome that no sealed answer settles stays
  unknown.

#### Keys

```text
admin_salt  = SHA-256( ASCII("OBDuck/project-admin/salt/v1") ‖ 0x00 ‖ project_id ‖ hub_id )
admin_prk   = HKDF-Extract-SHA256(admin_salt, project_admin_key (32))
roster_c2h  = HKDF-Expand(admin_prk, ASCII("OBDuck/project-admin/roster/console-to-hub/v1")  ‖ 0x00, 32)
roster_h2c  = HKDF-Expand(admin_prk, ASCII("OBDuck/project-admin/roster/hub-to-console/v1")  ‖ 0x00, 32)
runtime_c2h = HKDF-Expand(admin_prk, ASCII("OBDuck/project-admin/runtime/console-to-hub/v1") ‖ 0x00, 32)
runtime_h2c = HKDF-Expand(admin_prk, ASCII("OBDuck/project-admin/runtime/hub-to-console/v1") ‖ 0x00, 32)

mgmt_salt   = SHA-256( ASCII("OBDuck/device-management/salt/v1") ‖ 0x00 ‖ project_id ‖ device_id )
mgmt_prk    = HKDF-Extract-SHA256(mgmt_salt, device_management_root (32))
mgmt_c2d    = HKDF-Expand(mgmt_prk, ASCII("OBDuck/device-management/console-to-device/v1") ‖ 0x00, 32)
mgmt_d2c    = HKDF-Expand(mgmt_prk, ASCII("OBDuck/device-management/device-to-console/v1") ‖ 0x00, 32)
```

D-044's rules apply: never slice one output, never skip Extract or use a zero salt, IDs are raw
16 bytes, and a target uses the one key that `purpose` and `direction` name. A key of one
purpose cannot open another's envelope, and an answer cannot be reflected as a request.

#### What a target checks before the envelope opens

In this order, each refused with a plain `CommandResult`:

1. Shorter than 68 bytes, or `magic` not `0xAE`: `INVALID_ARGUMENT / MALFORMED_PAYLOAD`.
2. `major` not 1: `UNSUPPORTED_MAJOR / NONE`.
3. `body_length` above 512, or not the length that arrived: `INVALID_ARGUMENT / MALFORMED_PAYLOAD`.
4. `project_id` or `target_id` not the target's: `INVALID_ARGUMENT / WRONG_TARGET`.
5. `direction` not `0x01`: `INVALID_ARGUMENT / MALFORMED_PAYLOAD`.
6. A `purpose` the target does not serve (A serves roster and runtime, C management), or a
   `kind` that is not one of the purpose's requests: `UNSUPPORTED / UNKNOWN_MESSAGE_TYPE`.
7. The tag does not verify under the purpose's Console → target key:
   `PERMISSION_DENIED / ENVELOPE_AUTH_FAILED`. Nothing is consumed.

A body that then does not decode is answered `INVALID_ARGUMENT / MALFORMED_PAYLOAD`, sealed,
and consumes nothing.

None of these refusals is authenticated, so the Console reads each as an unknown outcome, never
as a refusal it can act on (§ *Envelope*; D-098).

#### Challenges

Roster and management requests bind a one-use challenge the target issued, and the target's
`boot_nonce`. A target holds at most 4 outstanding challenges, in RAM only; a fifth evicts the
oldest. Each lives 60 s on the target's uptime clock. A target issues at most 4 in any second
and drops further challenge requests. Deadlines and expiries run on the target's monotonic
uptime, within the boot its `boot_nonce` names: no clock is shared.

#### Class 10, roster (`purpose 0x01`)

| `kind` | Dir | Body |
|---:|---|---|
| `0x01` | C→A | `AdminChallengeRequest {}`, empty. Authenticated so that only the Console can make A issue challenges. |
| `0x02` | A→C | `AdminChallenge` |
| `0x03` | C→A | `RosterRequest` |
| `0x04` | A→C | `RosterResult` |

| Message | Field | # | Type | Rule |
|---|---|---:|---|---|
| `AdminChallenge`, `ManagementChallenge` | `challenge_id` | 1 | bytes | 16, random |
| | `boot_nonce` | 2 | bytes | 16, the target's current one |
| | `project_revision` | 3 | uint32 | The target's active revision |
| | `uptime_us` | 4 | uint64 | The target's uptime when it issued the challenge |
| | `expires_uptime_us` | 5 | uint64 | `uptime_us` + 60 s |
| `RosterRequest` | `challenge_id` | 1 | bytes | 16 |
| | `boot_nonce` | 2 | bytes | 16 |
| | `current_revision` | 3 | uint32 | |
| | `next_revision` | 4 | uint32 | |
| | `transaction_id` | 5 | bytes | 16, random, nonzero |
| | `expires_uptime_us` | 6 | uint64 | The pending record's expiry on A's uptime |
| | `op`: `stage_member` | 10 | `StageMember` | oneof |
| | `op`: `abort_transaction` | 11 | `AbortTransaction {}` | oneof |
| `StageMember` | `device_id` | 1 | bytes | 16 |
| | `factory_mac` | 2 | bytes | 6 |
| | `role` | 3 | `obduck.ctl.DeviceRole` | `DEVICE_ROLE_GAUGE` |
| | `pair_root` | 4 | bytes | 32, the A-to-C root |
| | `logical_address` | 5 | uint32 | `0x20`–`0x3F` (D-084) |
| | `configuration_sha256` | 6 | bytes | 32, the manifest SHA-256 of C's bundle |
| `RosterResult` | `challenge_id` | 1 | bytes | The request's, echoed |
| | `transaction_id` | 2 | bytes | |
| | `status` | 3 | `obduck.ctl.StatusCode` | |
| | `detail_code` | 4 | uint32 | |
| | `project_revision` | 5 | uint32 | A's active revision |
| | `pending_revision` | 6 | uint32 | The pending record's next revision, 0 when none |
| | `already_applied` | 7 | bool | `OK` only: the request found its effect already in place and changed nothing but a pending record's expiry (D-098) |

`StageMember` carries `RosterEntry`'s fields with their numbers (`provisioning.proto`), plus
the configuration hash. Permissions follow the role, as in the bundle (D-068). Oneof numbers
12 and 13 are reserved for `RemoveMember` and `RotateBroadcastKey`, which
`16-v1-wireless-provisioning.md` § *Remove, replace, and repair* needs; they are specified with
vectors before they are implemented.

**After the envelope opens, A checks a `RosterRequest` in this order:**

1. `challenge_id` is outstanding: otherwise `WRONG_STATE / CHALLENGE_UNKNOWN`. **From here the
   challenge is consumed, whatever the outcome.**
2. `boot_nonce` is A's current one: `WRONG_STATE / NONE`.
3. A's uptime is at most the challenge's expiry: `WRONG_STATE / CHALLENGE_EXPIRED`.
4. `current_revision` equals A's active revision: `WRONG_STATE / REVISION_CONFLICT`.
   Conflicting revisions fail visibly. `next_revision` is above it: `WRONG_STATE /
   ROLLBACK_REVISION`.
5. `expires_uptime_us` is in the future, `INVALID_ARGUMENT / DEADLINE_EXPIRED`, and at most
   600 s ahead, `INVALID_ARGUMENT / DEADLINE_TOO_FAR`.
6. `transaction_id` is 16 nonzero bytes and an op is set: `INVALID_ARGUMENT /
   MALFORMED_PAYLOAD`.
7. `AbortTransaction` deletes the pending record if it has this `transaction_id` and answers
   OK. When no pending record has it, the answer is OK with `already_applied` true.
8. A pending record with the same `transaction_id` and the same content (current and next
   revisions and op) is answered OK with `already_applied` true, with only its expiry
   refreshed; with other content,
   `INVALID_ARGUMENT / TRANSACTION_CONFLICT`. A pending record of another transaction is
   aborted and replaced without asking (D-088).
9. `StageMember`'s content: a nonzero 16-byte ID that is not A's, a unicast nonzero MAC,
   `DEVICE_ROLE_GAUGE`, a nonzero root, an address from `0x20` to `0x3F` and a 32-byte hash,
   else `INVALID_ARGUMENT / BUNDLE_CONTENT_INVALID`. An ID, MAC or address an active member
   already holds: `INVALID_ARGUMENT / MEMBER_CONFLICT`.
10. A persists the pending record atomically and answers OK.

**A pending record holds only within the boot that staged it,** and A deletes it at boot:
A's expiry could not be evaluated after a reboot without a trusted clock. The Console
re-stages it under the same transaction with a fresh challenge. Promotion follows the join
proof (§ *V1 join proof*).

#### Class 10, runtime (`purpose 0x02`)

| `kind` | Dir | Body |
|---:|---|---|
| `0x01` | C→A | `RuntimeCommand` |
| `0x02` | A→C | `RuntimeResult` |

| Message | Field | # | Type | Rule |
|---|---|---:|---|---|
| `RuntimeCommand` | `deadline_uptime_us` | 1 | uint64 | On A's uptime. 0 for `GetStatus` and `GetLogStatus`. |
| | `expected_state_revision` | 2 | uint32 | A's `state_revision` the command was composed against |
| | `request` | 3 | `obduck.ctl.CommandRequest` | The existing message, unchanged |
| `RuntimeResult` | `result` | 1 | `obduck.ctl.CommandResult` | |
| | `status` | 2 | `obduck.ctl.StatusReport` | For `GetStatus` only |

The command binds the Console identity (`request.sender_id`), the boot (`request.boot_nonce`),
the project revision, the state revision, the request ID, the desired state and the deadline.

**After the envelope opens, A checks a `RuntimeCommand` in this order:**

1. `sender_id` is 16 bytes and not zero: `PERMISSION_DENIED / INVALID_IDENTIFIER`. It is not
   compared with the relaying peer; this is the envelope's own rule that D-077 rule 12 leaves
   to it. The key authenticates the Console, and the ID scopes the result cache.
2. A command is set: `UNSUPPORTED / UNKNOWN_MESSAGE_TYPE`. The request ID is not zero:
   `INVALID_ARGUMENT / MALFORMED_PAYLOAD`. `boot_nonce` is 16 bytes: `INVALID_ARGUMENT /
   INVALID_IDENTIFIER`.
3. `boot_nonce` is A's current one, or zero for `GetStatus` only: `WRONG_STATE / NONE`
   (D-045). After a reboot, an old envelope's deadline could look current on the new uptime
   clock; this check comes first and refuses it.
4. `GetStatus` is answered now, with the `StatusReport`; it is neither deadline-checked nor
   recorded.
5. A's uptime is at most `deadline_uptime_us`, `WRONG_STATE / DEADLINE_EXPIRED`, and the
   deadline is at most 30 s ahead, `INVALID_ARGUMENT / DEADLINE_TOO_FAR`.
6. `CommandTarget`'s result cache, keyed by `(sender_id, boot_nonce, request_id)`: a replay
   is answered with the recorded result (D-064, D-082).
7. `expected_state_revision` equals A's `state_revision`: `WRONG_STATE /
   STATE_REVISION_MISMATCH`.
8. The project revision, then execution, both `CommandTarget`'s existing steps. A records an
   executed command's result and seals it.

A refusal reports state revision 0 (D-083) and is not recorded.

**Why the state revision is a precondition.** Suppose the Console sends `SetStreaming{false}`,
then `SetStreaming{true}`, inside one deadline. If B replays the first after its cache entry
is evicted, the stream would stop again, an effect the Console did not command at that time.
The second command moved the revision, so the replay is refused. A lost answer is still
recovered: the retry hits the cache or draws `STATE_REVISION_MISMATCH`, and the Console reads
status and sees its desired state, as D-064 intends.

The Console takes A's uptime and state revision from a sealed `GetStatus` and then from each
result, sets a deadline of at most 10 s, and never reports a timeout before its deadline has
passed, so no command it reported as failed can still run. A plain refusal counts as no answer
here (§ *Envelope*; D-098). `SetCanMode` and
`SetDiagnosticPoller` have no field in `CommandRequest` and so no radio path (D-047). Over
direct USB, `ExecuteCommand` is unchanged.

#### Class 11, management (`purpose 0x03`)

| `kind` | Dir | Body |
|---:|---|---|
| `0x01` | C→device | `ManagementChallengeRequest {}`, empty |
| `0x02` | device→C | `ManagementChallenge`, the fields of `AdminChallenge`, with C's own `boot_nonce` and uptime |
| `0x03` | C→device | `ManagementRequest` |
| `0x04` | device→C | `ManagementResult` |

| Message | Field | # | Type | Rule |
|---|---|---:|---|---|
| `ManagementRequest` | `challenge_id` | 1 | bytes | 16 |
| | `boot_nonce` | 2 | bytes | 16 |
| | `current_revision` | 3 | uint32 | |
| | `next_revision` | 4 | uint32 | |
| | `transaction_id` | 5 | bytes | 16, random, nonzero |
| | `base_configuration_sha256` | 6 | bytes | 32, the manifest SHA-256 of the configuration it patches |
| | `op`: `install_manager_peer` | 10 | `InstallManagerPeer` | oneof |
| `InstallManagerPeer` | `hub_device_id` | 1 | bytes | 16 |
| | `hub_mac` | 2 | bytes | 6 |
| | `hub_logical_address` | 3 | uint32 | `0x01` |
| | `a_to_c_pair_root` | 4 | bytes | 32 |
| `ManagementResult` | `challenge_id` | 1 | bytes | Echoed |
| | `transaction_id` | 2 | bytes | |
| | `status` | 3 | `obduck.ctl.StatusCode` | |
| | `detail_code` | 4 | uint32 | |
| | `project_revision` | 5 | uint32 | C's active revision |
| | `already_applied` | 6 | bool | `OK` only: the request's transaction was already applied, and nothing changed (D-098) |

**After the envelope opens, C checks a `ManagementRequest` in this order:**

1. to 3. The challenge, consumed from here, its boot nonce and its expiry, as A checks them.
4. The same `transaction_id` C last applied, with `next_revision` its active revision: `OK /
   NONE` with `already_applied` true. As on USB, every `OK` carries detail `NONE`, and the kind
   of success is a field (D-090 part 3).
5. `current_revision` equals C's active revision, `WRONG_STATE / REVISION_CONFLICT`, and
   `next_revision` is above it, `WRONG_STATE / ROLLBACK_REVISION`.
6. C holds a partial configuration (no manager peer) whose manifest SHA-256 is
   `base_configuration_sha256`: `WRONG_STATE / BASE_CONFIGURATION_MISMATCH`.
7. `transaction_id` and the op are set, as for A; then the peer's content: a nonzero 16-byte
   ID that is not C's, a unicast nonzero MAC, address `0x01` and a nonzero root, else
   `INVALID_ARGUMENT / BUNDLE_CONTENT_INVALID`.
8. C writes the manager peer into its inactive slot, verifies it, activates it atomically at
   `next_revision`, answers OK, then joins.

A Gauge generates a 16-byte `boot_nonce` at each boot and uses it as a management-command
target only. It changes nothing on any other plane.

#### Carriage and sizes

- **Radio.** `CtlEnvelope{ msg_type = 9 E2E_ENVELOPE, critical = true, body = envelope }`
  over the relaying peer's pairwise `ctl` stream. The answer is the same type carrying the
  sealed answer, or a `CommandResult` (type 4) for a refusal before the envelope opens. A
  receiver that does not know type 9 closes the stream `UNSUPPORTED_CRITICAL`, as an MVP Hub
  does. A accepts type 9 from any roster peer, at most 4 a second per peer: authority is the
  key, never the peer's role (invariant 6).
- **USB, Console ↔ B.** The Bridge courier surface carries the envelope bytes and
  `target_id` unchanged.
- **Inside class 12.** `inner_type 0x02`.

| Envelope | Body ≤ | Envelope ≤ | 211-byte `ctl` fragments |
|---|---:|---:|---:|
| `AdminChallengeRequest`, `ManagementChallengeRequest` | 0 | 68 | 1 |
| `AdminChallenge`, `ManagementChallenge` | 56 | 124 | 1 |
| `RosterRequest` with `StageMember` | 185 | 253 | 2 |
| `RosterResult`, `ManagementResult` | 60 | 128 | 1 |
| `RuntimeCommand` (`StartLog` with a 32-character label) | 110 | 178 | 1 |
| `RuntimeResult` with `StatusReport` | 300 | 368 | 2 |
| `ManagementRequest` with `InstallManagerPeer` | 170 | 238 | 2 |
| Bound | 512 | 580 | 3 |

`CtlEnvelope.body`'s 1034-byte bound covers the 580-byte maximum.

**Detail codes.** These envelopes and the join proof use detail codes 28 to 39 of the detail
registry in `17-mvp-usb-protocol.md` § *Refusal codes*: 28 `ENVELOPE_AUTH_FAILED`,
29 `CHALLENGE_UNKNOWN`, 30 `CHALLENGE_EXPIRED`, 31 `DEADLINE_EXPIRED`, 32 `DEADLINE_TOO_FAR`,
33 `STATE_REVISION_MISMATCH`, 34 `REVISION_CONFLICT`, 35 `TRANSACTION_CONFLICT`,
36 `MEMBER_CONFLICT`, 37 `BASE_CONFIGURATION_MISMATCH`, 38 `ALREADY_APPLIED` and
39 `JOIN_PROOF_INVALID`. Code 38 is registered and never sent: an already-applied answer is
`OK / NONE` with `already_applied` (D-098). Classes 10, 11 and 16 carry each answer's
`detail_code` number in its body and list the numbers they use, so a runner checks them.

### V1 join proof — frozen

After C activates a configuration that names A (class 12's commit, or class 11's
`InstallManagerPeer`), it proves to A, and to B, that it holds the edge's new root, and A
answers with the broadcast key (D-097). The bodies are frozen by vector class 16,
`schema/testvectors/join_proof_v1.json`.

A JOIN body is the whole `CtlEnvelope.body` of `msg_type = 10 JOIN`, critical, on the pairwise
`ctl` session between C and the verifier, which encrypts and authenticates it under that
edge's `ctl` keys. A installs a pending member as a pairwise peer when it stages it, and grants
it nothing but `GetStatus` and JOIN until it is promoted. C learns the verifier's
`boot_nonce` from a zero-nonce `GetStatus` on the same session. B generates a `boot_nonce` at
each boot for this purpose and reports it the same way.

| Off | Size | Field | Rule |
|---:|---:|---|---|
| 0 | u8 | `kind` | `0x01` `JOIN_PROOF` (C → A or B), `0x02` `JOIN_ACCEPTED` (A → C), `0x03` `PEER_CONFIRMED` (B → C) |
| 1 | u8 | `version` | `1` |
| 2 | u16 | reserved | Zero on transmit, covered by the tag |
| 4 | 16 B | `project_id` | |
| 20 | 16 B | `prover_id` | C's stable ID |
| 36 | 16 B | `verifier_id` | A's or B's stable ID |
| 52 | 16 B | `transaction_id` | The transaction that staged C |
| 68 | u32 | `project_revision` | The revision C activated |
| 72 | 16 B | `verifier_boot_nonce` | The verifier's current boot nonce |
| 88 | u32 | `active_revision` | `JOIN_ACCEPTED` only: A's active revision after promotion |
| 92 | 32 B | `dictionary_sha256` | `JOIN_ACCEPTED` only: A's dictionary hash |
| 124 | 32 B | `broadcast_key` | `JOIN_ACCEPTED` only |
| end − 32 | 32 B | `tag` | `HMAC-SHA256(key, ASCII("OBDuck/join/v1") ‖ 0x00 ‖ every byte before the tag)` |

`JOIN_PROOF` and `PEER_CONFIRMED` are 120 bytes, `JOIN_ACCEPTED` 188, each one `ctl`
fragment. The key is the frozen `join_proof(sender, receiver)` of the edge's pair root
(§ *MVP/V1 private-fleet pairwise key separation*): `join_proof(C, A)` for C's proof to A,
`join_proof(A, C)` for A's answer, and likewise with B on the B-to-C root.

**A verifier checks a JOIN body in this order,** each refusal a `CommandResult` (type 4):

1. The authenticated peer is a pending or active member: `PERMISSION_DENIED /
   INVALID_IDENTIFIER`.
2. `kind` is `JOIN_PROOF`, `INVALID_ARGUMENT / MALFORMED_PAYLOAD`; `version` is 1,
   `UNSUPPORTED_MAJOR / NONE`; the body is 120 bytes, `INVALID_ARGUMENT / MALFORMED_PAYLOAD`.
3. `prover_id` is the authenticated peer's device ID: `PERMISSION_DENIED / INVALID_IDENTIFIER`.
4. `project_id` and `verifier_id` are the verifier's: `INVALID_ARGUMENT / WRONG_TARGET`.
5. The tag verifies under `join_proof(C, verifier)`: `PERMISSION_DENIED / JOIN_PROOF_INVALID`.
6. `verifier_boot_nonce` is the current one: `WRONG_STATE / NONE`.
7. `transaction_id` and `project_revision` are the member's: `WRONG_STATE /
   TRANSACTION_MISMATCH`.
8. A pending member is promoted atomically, and A makes `project_revision` its active
   revision. An active member is not changed. Either way the answer is `JOIN_ACCEPTED` (A) or
   `PEER_CONFIRMED` (B), which echoes bytes 4–87.

A proof repeated after a lost answer is answered again, byte for byte. A pending member does
not survive A's reboot (§ *Class 10, roster*); an active one does, and proves again under the
new boot nonce.

**C accepts `JOIN_ACCEPTED`** only when its tag verifies under `join_proof(A, C)`, it is 188
bytes, bytes 4–87 equal its proof's, and `active_revision` is at least its own revision
(D-084). It then stores `broadcast_key`, and only then, if `dictionary_sha256` is its own;
otherwise it keeps no key and shows that it needs provisioning, as for a `ProjectBeacon` of
another dictionary. Any other answer is ignored, and C keeps proving from `LINK_REPAIR`.
`PEER_CONFIRMED` is accepted on the same rules under `join_proof(B, C)`, without the key fields.

The group-keyed `rt` broadcast is separate from pairwise control. Its insider limitation is
documented rather than papered over; see [`05-security.md`](05-security.md).

## Test vectors are part of the specification

`schema/testvectors/` ships, and CI enforces, at minimum:

1. **Nonce construction** — `(src, epoch, counter)` → 12-byte nonce, including epoch
   rollover and counter-exhaustion cases.
2. **AEAD** — fixed key, nonce, AAD and plaintext → exact expected ciphertext and tag.
3. **RT encode/decode** — fixed-layout multi-group frames with sparse `present` bitmaps,
   byte-exact, authored from the frozen layout (D-066).
   [`../schema/testvectors/radio_rt_body_v1.json`](../schema/testvectors/radio_rt_body_v1.json).
4. **Endianness and float** — a frame containing `+0.0`, `-0.0`, NaN, ±Inf, denormals, and
   values near `f32` precision boundaries.
   [`../schema/testvectors/radio_rt_float_v1.json`](../schema/testvectors/radio_rt_float_v1.json).
5. **Time width** — `u48` values across the 32-bit boundary.
   [`../schema/testvectors/radio_rt_time_v1.json`](../schema/testvectors/radio_rt_time_v1.json).
6. **Replay window** — ordered, reordered, duplicate, and stale-epoch sequences with
   expected accept/reject verdicts, plus an epoch advance: accepted, window reset, and a
   counter already seen under the previous epoch accepted again under the new one.
7. **Pair-root KDF** — fixed project/device IDs and root → exact directional `ctl`, LMK,
   and join-proof keys, including reversed sender/receiver cases.
8. **Beacon bodies** — byte-exact `ProjectBeacon` and `StatusBeacon` bodies and protected
   packets, including wrong project/revision, reserved-bit handling, and candidate MAC binding
   to receive metadata rather than an untrusted body field.
9. **Command authority and boot identity** — zero-nonce `GetStatus` accepted; an authenticated
   Gauge mutation rejected even with the current nonce; an authorized Console zero-nonce
   mutation rejected; its current-nonce mutation accepted; its stale nonce rejected after
   target reboot; a retry within a boot answered from the result cache; the cache cleared
   across boot identities; and a cache miss that re-executes with no state change (D-064).
   [`../schema/testvectors/command_authority_v1.json`](../schema/testvectors/command_authority_v1.json).
10. **Administrator and runtime envelopes** — the KDF; the six envelope kinds byte for byte;
    roster and runtime scenarios covering replay, wrong authority, wrong boot, wrong revision,
    challenge expiry and deadline, tampered bytes, transaction conflicts, already-applied
    answers, bounded challenges, and the state-revision precondition (D-097, D-098).
    [`../schema/testvectors/admin_envelope_v1.json`](../schema/testvectors/admin_envelope_v1.json).
11. **Device-management envelope** — the KDF; the four kinds byte for byte; `InstallManagerPeer`
    with wrong-device, wrong-project, wrong-key, stale-revision, base-mismatch, replay and
    already-applied cases (D-097, D-098).
    [`../schema/testvectors/management_envelope_v1.json`](../schema/testvectors/management_envelope_v1.json).
12. **Provisioning bootstrap** — SRP6a known answers through `esp_srp.c`'s encodings,
    including a leading-zero salt, a 383-byte B and a short S, anchored on ESP-IDF's published
    verifier; the key schedule; every frame and sealed record byte for byte; boundary lengths,
    reassembly and malformed frames; device scenarios for the lockstep rule, attempts and
    lockout, rate limit, timeouts, versions and public values; the Console's refusals (D-096).
    [`../schema/testvectors/provisioning_bootstrap_v1.json`](../schema/testvectors/provisioning_bootstrap_v1.json).
13. **CTL fragment framing** — byte-exact fragment headers for every valid flag combination,
    the ACK, NACK and close records, reserved flag bits ignored, and the refusals: invalid
    combinations, zero or overrun `frag_total`/`frag_index`, a zero `stream_id`, short or
    over-long records, nonzero fragment fields on a record, an empty `NACK`, `CLOSE` before a
    message's last fragment, a short fragment before the last, and the one short fragment D-078
    allows (D-074, D-077, D-078).
    [`../schema/testvectors/radio_ctl_fragment_v1.json`](../schema/testvectors/radio_ctl_fragment_v1.json).
14. **Display bundle format 1** — byte-exact bundles an encoder must produce from their model,
    decode-only bundles (an unknown field, -0.0, fields out of order), refused bundles with the
    first rule, its indices and the commit's answer at install and at boot, and the dictionary
    verdicts at both stages, against a fixture dictionary the file carries (D-094). Written by
    `tools/vectors/gen_display_vectors.py`.
    [`../schema/testvectors/display_bundle_v1.json`](../schema/testvectors/display_bundle_v1.json).
15. **Reserved** — for the Hub's own run log, deferred until the Hub has log storage (D-095).
16. **Join proof** — the join-proof keys of both edges; `JOIN_PROOF`, `JOIN_ACCEPTED` and
    `PEER_CONFIRMED` byte for byte; A's promotion and B's confirmation with every refusal,
    the idempotent repeat and a reboot; and C's verdict on each answer (D-097).
    [`../schema/testvectors/join_proof_v1.json`](../schema/testvectors/join_proof_v1.json).
17. **Display bundle format 2** — byte-exact bundles an encoder must produce from their model,
    one of each of the nine widget kinds, per-view channel and reference-point lists at their
    bounds, a maximal bundle, and each of the catalogue's `rounded_ring` example screens
    (`schema/gauge_catalogue/screens/rounded_ring/`); decode-only bundles (an unknown field,
    -0.0, fields out of order); refused bundles with the first rule, its step, its view,
    widget, channel and style indices and the commit's answer at install and at boot; and the
    dictionary verdicts per channel at both stages, against a fixture dictionary and Gauge
    image the file carries (D-100). Written by `tools/vectors/gen_display_v2_vectors.py`.
    [`../schema/testvectors/display_bundle_v2.json`](../schema/testvectors/display_bundle_v2.json).

Every production endpoint that implements a format must pass that format's vectors. For MVP
radio classes 1–8 and 13, the endpoints are Hub/Gauge firmware: run the host-built firmware
tests and the two-board bench; do not add an otherwise unused Console radio implementation. For
class 9 and the separate MVP USB corpus, both firmware C/C++ and Console TypeScript must pass
because they are the actual command/USB endpoints. Class 14 is run by the Gauge firmware's
decoder and validator and by the Console's encoder and validator, the bundle's two endpoints.
Class 17 is run by the Gauge firmware's decoder and validator and by the Console's encoder
and validator once GV2 and GV4 build them.
V1 classes 10–12 run in Console TypeScript and in the firmware that terminates them: the Hub for
class 10, the Gauge for classes 11 and 12. Class 16 runs in Hub, Gauge and Bridge firmware; the
Console is not its endpoint. Each endpoint runs the cases for its role, and the Bridge relays
classes 10–12 and implements none of them. The generated corpora are written by the scripts in
`tools/vectors/`, whose `--check` mode `make schema-test` runs. This endpoint rule catches
interpretation drift without creating test-only production protocol stacks.
