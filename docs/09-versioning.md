# Protocol versioning and compatibility

This is a first-class requirement, not a late addition: A/B/C already create independent OTA
streams, optional future service tools add more, and an open-source protocol may gain external
implementations. Mixed-version networks are the normal case, not the exception.

These compatibility rules are end-system rules. Specific fields used to carry a dictionary
binding depend on the RT encoding selected by the MVP nanopb spike; do not treat the
fixed-layout fallback's `dict_id` as mandatory before that decision.

**The governing rule, and it is a safety rule:** a device must never render or act on data
it cannot prove it understands. A gauge silently showing the wrong units is far worse than
a gauge showing "incompatible". Every mechanism below exists to make mismatch *loud*.

## Three version numbers, deliberately separate

Conflating these is the classic mistake. They change at different rates for different
reasons.

| | What it describes | Changes when | Where it travels |
|---|---|---|---|
| **`proto_version`** | Wire framing, header layout, `ctl` message envelope | Rarely | Every frame header |
| **dictionary identity** | Full SHA-256 of the canonical signal dictionary | Often | Join/activation, `ctl` dictionary objects, and logs; RT carries either a full/truncated protobuf field proven safe by the spike or a session-bound `dict_id` in the fixed fallback |
| **`fw_version`** | A specific device's build | Constantly | `DeviceInfo` on join |

A new signal added to `signals.yaml` bumps `schema_hash` and nothing else. Restructuring
the frame header bumps `proto_version`. A bug fix in the display's gauge renderer bumps
only that device's `fw_version`. Keeping them independent is what stops "I added a signal"
from looking like a breaking protocol change.

## Compatibility rules

### `proto_version` — semantic, MAJOR.MINOR

- **MAJOR** differs → **incompatible.** Refuse, report, do not guess.
- **MINOR** differs → compatible. The header layout is fixed; new minors only add optional
  `ctl` messages and new capability flags. A receiver ignores `ctl` messages it doesn't
  recognise (they carry a "critical" bit — see below).
- Never renumber or repurpose an existing field. Ever. Add a new one.

### `ctl` messages — protobuf rules, plus a criticality bit

nanopb gives you protobuf's forward compatibility for free (unknown fields are skipped),
but "skip what you don't understand" is wrong for a message like `BeginFlash`. So every
`ctl` message carries a **`critical`** flag:

```proto
message CtlEnvelope {
    uint32 msg_type  = 1;
    bool   critical  = 2;   // unknown + critical -> reject the whole exchange, report it
    bytes  body      = 3;
}
```

Unknown and not critical → ignore, log, carry on. Unknown and critical → refuse and surface
it. This is what lets you add features without a flag day while keeping dangerous
operations fail-closed.

### Signal dictionary — append-only, with tombstones

The same discipline as protobuf field numbers:

- **Slots are append-only.** Never renumber.
- **Never reuse a retired slot id.** Mark it and leave the hole:
  ```yaml
  - {slot: 7, name: map_kpa, status: retired, retired_in: "schema 0x4A2F",
     note: "superseded by slot 19, which is absolute rather than gauge pressure"}
  ```
- **Changing a slot's unit, scaling or meaning is a rename**, not an edit. Retire the old
  slot and add a new one. This rule exists because a display that renders slot 7 as kPa
  when the publisher now means psi is exactly the silent-wrong-data failure.
- `tools/gen_schema.py` enforces all three and fails the build otherwise. Put it in CI.

## The mechanism that gives you backward compatibility

**The signal dictionary is data, not code, and layouts reference signals by name.**

```
layout "boost" -> gauge { signal: "map_kpa", min: 0, max: 300 }
                                  |
                                  v  resolved at layout-load time, through the dictionary
                            slot 19 in schema 0x7B10
```

So a display can render a signal that did not exist when its firmware was built: device A
publishes a new dictionary, the display fetches it over `ctl`, and any layout naming the
new signal resolves. **Adding signals needs no display firmware update.** That is the whole
point of the schema-hash indirection, and it is why hardcoding slot indices into the
display firmware would be a serious mistake.

If a layout names a signal the current dictionary doesn't have, that *widget* shows
unavailable — the rest of the screen still works. Degrade per-widget, not per-screen.

## Discovery and reporting

Every device broadcasts `DeviceInfo` on join and on request:

```proto
message DeviceInfo {
    bytes  device_id      = 1;
    Role   role           = 2;   // A / B / C / D
    string fw_version     = 3;   // semver + git describe
    string build_id       = 4;   // exact commit, for bug reports
    uint32 proto_version  = 5;   // (major << 16) | minor
    bytes  dictionary_sha256 = 6; // exactly 32 bytes; nanopb max_size fixed
    uint64 capabilities   = 7;   // feature bitmap
    string hw_rev         = 8;
}
```

The current administrator UI—Electron in MVP/V1—keeps the inventory and makes mismatch
visible: every device, its versions, and concrete remediation. V1 B transports this data but
does not own the policy. If a later standalone B is explicitly provisioned to host the
administrator UI, the same view moves with it.

### Prefer capability flags over version comparison

`if (peer.proto_version >= 0x00020003)` ages badly and breaks for third-party
implementations of an open protocol. `if (peer.capabilities & CAP_ISOTP_WRITE)` states what
you actually need. Reserve version comparison for the MAJOR compatibility gate; express
everything else as capabilities.

## Behaviour on mismatch

Three tiers, and each has a defined, visible behaviour:

| Tier | Condition | Behaviour |
|---|---|---|
| **Compatible** | Same proto MAJOR, known schema, all needed capabilities | Normal. |
| **Degraded** | Known proto, unknown schema *or* some layout signals unresolved | Fetch the dictionary; render what resolves; unresolved widgets show unavailable; **persistent badge on screen**; report to B. |
| **Incompatible** | proto MAJOR differs, or a critical `ctl` message is unknown | **Refuse.** Full-screen message naming the device, both versions, and which needs updating. No partial rendering. |

Two non-negotiables, both safety:

- **Never render a value from an unknown schema.** Fetch the dictionary or show nothing.
- **Stale data is its own failure mode.** No `rt` frame for N ms (suggest 500 ms) → the
  gauge shows a clear no-data state, never a frozen last value.

## Dictionary identity in RT

The dictionary's true identity is the **full SHA-256 of its canonical serialization** —
`obduck/sigdict-canonical/v1`, frozen in
[`14-wire-format.md`](14-wire-format.md) — which travels in the join handshake, the `ctl`
dictionary push, and every run log header, along with the dictionary itself, stored
content-addressed.

The canonical text is itself the stored artifact, so the bytes stored are exactly the bytes
hashed. `signals.yaml` is the source and never the identity.

The MVP spike chooses the hot-path representation:

- If nanopb RT passes, its schema/dictionary field and size are frozen from the measured
  candidate, while the full SHA-256 remains the authoritative identity outside the hot path.
- If nanopb fails and the fixed-layout fallback is selected, RT carries the **1-byte
  session-bound `dict_id`** specified in [`14-wire-format.md`](14-wire-format.md). A assigns
  it and binds it to the full hash in authenticated activation, eliminating hash collision
  rather than merely making one improbable.

In either case, an unknown or unbound identifier means do not render; fetch/reconcile or show
an explicit incompatible/no-data state.

## OTA update ordering

With multiple device types you need a defined order, or you'll break a network by updating
the wrong end first.

**Rule: update consumers/relays before producers.** Displays → current B/service tools → A.

Device A is the publisher of both telemetry and the schema. If A updates first and starts
publishing a schema the displays' `ctl` handler can't negotiate, everything degrades at
once. If displays update first, they simply carry on with the current schema until A
catches up.

Additional rules worth enforcing in the administrator tooling:
- **The administrator UI refuses to push an image whose `proto_version` MAJOR differs from
  the rest of the fleet**, unless you explicitly confirm a fleet-wide upgrade. Electron owns
  this policy in MVP/V1; a future administrator-capable B may own it later.
- **Never OTA device A while the vehicle is moving.** Same interlock as phase-2 flashing.
- Keep a rollback slot and a "last known good" marker on every device. ESP-IDF's OTA
  rollback with `esp_ota_mark_app_valid_cancel_rollback()` does this; use it.

## Testing

Two things in CI, both cheap and both repeatedly valuable:

1. **Golden wire vectors.** For every released `proto_version`, commit a directory of
   encoded frames. New decoders must still decode old vectors, and old decoders (kept as
   checked-in reference implementations) must gracefully handle new ones. This catches
   accidental breaking changes better than any review.
2. **A compatibility matrix test.** Run the host-side transport against pairs of
   (proto_version, schema_hash) combinations and assert each lands in the right tier —
   compatible, degraded, or incompatible — with the right user-visible outcome.

## Deprecation policy

State it publicly, since the protocol is open source:

- A MAJOR is supported for **one subsequent MAJOR release**, then dropped.
- Retired signal slots are never reused, and remain documented in `signals.yaml` forever.
- Breaking changes go in a `CHANGELOG.md` with a migration note, and bump MAJOR. No
  exceptions, no "it's only a small break".
