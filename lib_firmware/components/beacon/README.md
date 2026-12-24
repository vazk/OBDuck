# `beacon` — plane `0x03`, and why a beacon proves nothing

D-046, and normative in
[`../../../docs/14-wire-format.md`](../../../docs/14-wire-format.md) §
*Beacon plane — fixed MVP framing*.

Two fixed bodies, both carried in an ordinary `NetHeader` with `plane = 0x03`, `dst = 0x00`,
the sender's common epoch/counter sequence, and ChaCha20-Poly1305 under the **project
broadcast key**:

| Kind | Bytes | Carries |
|---|---:|---|
| `ProjectBeacon` `0x01` | 76 | project and Hub IDs, project revision, full dictionary hash, channel |
| `StatusBeacon` `0x02` | 32 | CAN mode, status flags, project and state revisions, Hub `boot_nonce`, last error |

Both continue at 1 Hz **while RT streaming is stopped**. That is the point of the status
beacon: it is how a Console or Gauge still sees Hub state and command freshness when
telemetry is off. `BeaconScheduler` has no streaming input at all, which is the structural
version of that guarantee.

## Group-authenticated is not sender-authenticated

The broadcast key is held by every enrolled device (`PROJECT.md`, *`rt` is not protected
against enrolled devices*). So a valid beacon proves the sender is *in the project*. It does
not prove the sender is the Hub, and nothing in this component treats it as if it did:

- A `ProjectBeacon` yields a **candidate** Hub. `HubPeerBinding::observe_candidate()` returns
  `INSTALL_CANDIDATE` only when no verified peer exists.
- `KEEP_VERIFIED_PEER` is the insider case: **a pending candidate never evicts an already
  verified peer.** Only `confirm_with_pairwise_proof()` — called after a pairwise
  application-authenticated `GetStatus` response proves possession of the A/C directional key
  — commits or replaces a binding.
- A beacon never changes receiver state beyond freshness/UI indications and candidate peer
  discovery. No ACK, no retry, no fragmentation, no triggered action (invariant 12).

**The candidate MAC comes from ESP-NOW receive metadata, never from a body field.** That is
why `ProjectBeacon` has no MAC member: there is nothing to accidentally trust. The MAC reaches
`HubPeerBinding` only as a parameter the caller sourced from the link.

## Receive verdicts

`evaluate_project_beacon()` runs after the packet authenticates:

| Verdict | Meaning |
|---|---|
| `FOREIGN_PROJECT` | `project_id` is not the provisioned one. Drop |
| `NOT_THE_PROVISIONED_HUB` | Right project, wrong Hub stable ID. Drop |
| `STALE_REVISION` | Lower revision than the one held. Drop |
| `OUT_OF_SYNC` | An unexpected dictionary hash. Request reprovisioning rather than render under the wrong contract — invariant 1. A higher revision joins as `CANDIDATE_HUB` (D-084) |
| `WRONG_CHANNEL` | Sanity check only, evaluated last, never a substitute for the identity checks |
| `CANDIDATE_HUB` | May temporarily install the observed MAC with the derived LMK, pending pairwise proof |

Reserved fields are zero on transmit and **ignored** on receive: a beacon with reserved bits
set decodes normally and still evaluates to `CANDIDATE_HUB`, because a future minor may define
them. Unknown `beacon_kind` values are ignored *after* successful authentication — the kind
byte is the first **encrypted** byte, so it is not readable before then.

## Cadence

| | |
|---|---|
| `ProjectBeacon` | Once immediately on ESP-NOW enable or project-revision activation, then every 1000 ms |
| `StatusBeacon` | Once immediately when boot identity is ready, every 1000 ms, and once after a visible state change |
| State-change limit | At most **five immediate beacons per second**, as a sliding window over the last five sends |

A refused immediate beacon is **dropped, not queued** — the next periodic beacon carries the
state anyway, and queueing them would defeat the limit. A periodic beacon satisfies a pending
state change without spending budget. `BeaconScheduler` is pure logic over a monotonic
millisecond clock the caller supplies, with no timers, so the cadence is tested
deterministically. Those milliseconds are 64-bit: a 32-bit millisecond clock wraps after
49.7 days, and `14-wire-format.md` already widened the frame timestamp for that reason.
