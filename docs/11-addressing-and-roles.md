# Addressing, roster, and the manager role

## Scope

Stable device IDs, authenticated permissions, and A's runtime-manager role are end-system
concepts. The address allocation and trust mechanism below are profile-specific:

- MVP/V1 private fleet uses project-assigned logical addresses and a symmetric roster.
- A conditional public/multi-owner profile may use certificates and addresses leased by A
  at join.

Neither logical addresses nor radio MACs are identity in either profile.

## ESP-NOW addressing

ESP-NOW is a link-layer protocol over 802.11 vendor-specific action frames. It has no IP,
DHCP, routing, ports, or sockets. The radio sends to a six-byte MAC address; the project's
application protocol adds a one-byte logical source and destination.

These identifiers serve different purposes:

| Identifier | Purpose | Security meaning |
|---|---|---|
| Factory MAC | ESP-NOW delivery and inventory/debugging | None; it is spoofable. |
| Stable device ID | Durable project identity used by layouts, inventory, and logs | Names a roster record; possession of a key authenticates it. |
| Logical address | Compact routing field in the project frame header | None by itself; it is covered by message authentication. |
| User label | `Boost left`, `Center`, and similar UI names | None. |

Do not rewrite the factory MAC to encode role or position. A failed display should be
replaceable without reflashing firmware, and a readable MAC pattern must not be mistaken for
authentication.

## V1 logical address plan

`dst` and `src` in the normal project header are one byte each:

```text
0x00        broadcast / any
0x01        device A — exactly one manager
0x10–0x1F   device B class
0x20–0x3F   device C class
0x40–0x4F   reserved for future service tools
0xF0–0xFE   diagnostics/reserved
0xFF        invalid/reserved
```

Electron assigns an unused address as part of a revisioned roster transaction: in MVP a
Gauge's address comes from `0x20` upward, and travels in the Hub's roster entry for that Gauge
and in the Gauge's own bundle (D-084). MVP/V1 does not need expiring address leases: the private fleet is small, A owns the roster, and
replacement/removal already uses an explicit wizard. A may reassign an address in a later
roster revision, so durable data always references stable device ID rather than logical
address.

The byte-level header is normative in [`14-wire-format.md`](14-wire-format.md). Wireless
provisioning happens before a device has a logical address and therefore uses the separate
bootstrap protocol in [`16-v1-wireless-provisioning.md`](16-v1-wireless-provisioning.md).

## Planned delivery patterns and V1 peer budget

- A sends `rt` as application-encrypted ESP-NOW broadcast. Every C listens directly and
  filters/authenticates the project frame.
- Commands and status use authenticated application-level `ctl`. Native ESP-NOW encrypted
  unicast is enabled where useful as defence in depth.
- B sends display bundles directly to the target C through their B/C pairwise relationship.
- A receives future maintenance packages directly from B through their A/B relationship.

Direct ESP-NOW reception by every C is the planned system topology. A wired multi-drop
display link remains a link-layer fallback only if installed-car RF measurements fail; it
would not change logical IDs, permissions, or the RT/CTL model.

The ESP-NOW peer table limits unicast, not reception of broadcast. For the V1 maximum, B is
tested with nine encrypted peers: eight C devices plus A. A likewise needs at most B plus
eight displays. Batch display updates are sequential, so only one bulk transfer competes
with real-time traffic at a time.

## Who decides what in MVP/V1

V1 deliberately separates user-facing administration from runtime management:

| | Project administrator | Runtime manager |
|---|---|---|
| Component | Electron project | Device A |
| Decides | Desired membership, permissions, configuration, and operator-requested runtime/log state | Which staged members are active and applies authorized desired state |
| Holds | `project_admin_key`, project database, project backup | `project_admin_key`, active roster, runtime keys and channel |
| Acts | During an explicit wizard/operation | Continuously while the vehicle system runs |
| UI | Yes | No |

Device B is neither one in V1. It transports Electron's end-to-end encrypted administrator
or runtime-control envelope to A and keeps only the pairwise records needed for its own links.
Possessing the A/B transport key authorizes neither a roster change nor a Hub state mutation.

In a later standalone-controller deployment, B may host the project-administrator service
after an explicit ownership/credential transfer. This moves the administrator endpoint; it
does not make all type-B devices authorities or combine administration with A's manager role.

The ECU-image signing key is separate again. Project administration may enroll a device;
it must not authorize an ECU image or bypass the physical/programming interlocks.

## MVP/V1 roster model

A roster has a `project_id` and monotonically increasing `project_revision`. Each member
record contains at least:

- stable device ID;
- device type and hardware/firmware compatibility information;
- factory/current ESP-NOW MAC;
- logical address;
- explicit permissions;
- pairwise key reference(s) required by that component;
- expected configuration hash;
- state: `PENDING`, `ACTIVE`, or `REVOKED`;
- provisioning transaction ID and expiry while pending.

Secrets are not copied into places that do not need them. For example, B gets B/C but not
A/C roots; C gets its A/C and B/C roots but never `project_admin_key`; other displays do not
get either pair root. Electron and each C also share a unique `device_management_root` so a
secret-bearing repair/configuration patch can remain opaque while B transports it. B never
receives that root.

Roster mutations have these rules:

1. Electron constructs the complete next revision.
2. A supplies a fresh one-use challenge bound to its boot, current revision, and an expiry.
3. The Electron-to-A envelope is encrypted and authenticated with an AEAD key derived from
   `project_admin_key`. It binds the challenge, project ID, current/next revisions,
   transaction ID, expiry, operation, and complete record/config data.
4. A rejects stale, skipped, replayed, conflicting, or expired operations and consumes the
   challenge after one attempt.
5. A persists a new member as pending.
6. The device proves possession of its assigned A/device key, bound to the transaction and a
   fresh A boot nonce.
7. Only then does A promote the record to active and return the current broadcast key over
   the authenticated pairwise channel.

This is an application-level authorization check. Native ESP-NOW success, a known MAC, a
claimed role, or receipt through B is never enough.

## MVP/V1 provisioning and normal join

MVP devices receive their project image directly over USB. V1 C devices may use the
displayed-code PAKE flow through B. The full flow, including C-first/A-last setup, atomic
configuration slots, repair, re-home, and failure recovery, is in
[`16-v1-wireless-provisioning.md`](16-v1-wireless-provisioning.md).

After provisioning, an ordinary reboot is not a new ownership ceremony:

1. C starts on its stored runtime channel.
2. C sends an authenticated presence/join message with its stable device ID, logical
   address, project revision, boot epoch, and nonce.
3. A finds an active matching roster record and verifies the A/C key proof.
4. A returns current dictionary binding, time base, configuration status, and any required
   revision reconciliation.
5. C renders telemetry only after the normal transport and dictionary checks succeed.

If C presents a future/unknown revision or cannot authenticate, A does not silently replace
its roster. The device enters a visible repair state.

## Capabilities versus permissions

The distinction is load-bearing:

| | `capabilities` | `permissions` |
|---|---|---|
| Meaning | What the firmware says it can do | What the project allows this member to do |
| Source | Device report | Electron-authorized A roster |
| Use | Compatibility and feature negotiation | Authorization |
| Trusted by itself | No | Yes, after message authentication and roster checks |

Initial permissions should remain small:

```text
device C: SUBSCRIBE_RT | QUERY_HUB_STATUS | SEND_DISPLAY_EVENT
device B: SUBSCRIBE_RT | RELAY_HOST_CTL | PUSH_DISPLAY_ASSET | STAGE_ECU_PACKAGE
device D: REPORT_SERVICE_OBSERVATION
```

Neither C nor the ordinary B role has `CONTROL_RUNTIME` or `CONTROL_LOGGING`. The Console is
the sole controller in MVP/V1: direct USB in MVP and an end-to-end authenticated command
carried opaquely through B in V1. A later standalone Controller derived from B may receive a
separate controller credential and those permissions explicitly; `RELAY_HOST_CTL` cannot be
used to originate a command.

`STAGE_ECU_PACKAGE` permits B to deliver the exact package declared by an already accepted,
end-to-end authenticated Console request after A enters maintenance receive mode. It does not
permit B to request that state transition, substitute another object, or authorize vehicle
programming. A separately requires the ECU-image signature, vehicle interlocks, explicit
Console confirmation, and fresh `PROGRAM_ENABLE` action.

`REPORT_SERVICE_OBSERVATION` lets a service tool submit a bounded typed result, such as a
TPMS sensor ID and capture metadata. It does not authorize D to publish telemetry, send raw
CAN, or register the ID in an ECU; the Console confirms that operation and A executes it.

Capabilities cannot add permissions. A display cannot mutate Hub state even if it advertises
such a capability or holds a valid A/C pairwise transport key.

## MVP/V1 channels

The project stores one fixed runtime ESP-NOW channel selected by installed-car testing. V1
also defines one fixed commissioning channel, initially channel 6 and configurable within
the allowed regional set.

The ESP32 has one radio. B explicitly leaves the runtime channel while it scans or relays a
provisioning session, and Electron shows that laptop-to-project traffic is temporarily
paused. A and existing displays remain on the runtime channel, so gauge telemetry continues.

## MVP/V1 removal, revocation, and group-key rotation

Removing a member is an explicit project revision:

1. A marks the member revoked and deletes its pairwise material.
2. B deletes any pairwise relationship it held for that member.
3. Electron records the revocation and removes local operational credentials for it.
4. A distributes a fresh application broadcast key individually to remaining authorized
   displays, with an activation boundary and rollback/error reporting.
5. The removed device can no longer decrypt future telemetry or authenticate unicast.

Adding a member does not require group-key rotation because the new member did not know an
old key. Re-homing the removed hardware requires its deliberate physical factory-reset
gesture; changing a user-visible label or repairing the same project does not.

## Conditional public/multi-owner profile

The compact logical ranges remain useful, but allocation may change from project-assigned
values to **leases issued by A at join**. Certificates carry stable device ID, public keys,
permissions, project/owner scope, and validity; they do not carry a logical address. A can
then resolve collisions or reuse expired addresses without changing durable layout bindings.

The join uses a reviewed public-key handshake such as Noise to prove possession and derive
session keys. A checks certificate validity and revocation before issuing a lease and the
current runtime material. This profile is triggered by public third-party hardware,
multi-owner transfer, remote enrollment, or a peer scale that makes pre-provisioned symmetric
relationships inappropriate. It is not part of MVP/V1 and is not required merely because it
is architecturally possible.

## Security limitation

Every active C knows the broadcast group key, so a compromised enrolled C can forge
apparently valid `rt` traffic. The roster cannot prevent that because A is not on the receive
path between attacker and another display. The invariant remains: `rt` is advisory only and
never triggers actions. Commands additionally require an explicitly authorized controller
identity; in MVP/V1 that is the Console, not C or ordinary B. See
[`05-security.md`](05-security.md).
