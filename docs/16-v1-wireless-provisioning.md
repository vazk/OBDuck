# V1 wireless provisioning

## Status and scope

This document defines the V1 commissioning flow for devices that join an existing private
project. It is deliberately narrower than a public device-identity system:

- Device C may have no user-accessible USB connector.
- Device B discovers and relays provisioning traffic between Electron and the new device.
- Electron is the project source of truth and the user-facing authority.
- Device A owns the active runtime roster and accepts only project-authorized roster changes.
- Provisioning uses a displayed one-time code and a password-authenticated key exchange
  (PAKE). The code is never sent as plaintext and is never itself a project key.

MVP keeps USB provisioning. V1 adds this wireless flow for C. Device A keeps USB-C for its
CAN adapter, diagnostics, logs, and recovery; wireless provisioning of A is optional.

## Design outcome

A user can add a display as follows:

1. Hold the hidden button on C until it enters provisioning mode.
2. Read the eight-digit code shown by C.
3. Electron reports the nearby candidate discovered through B.
4. Select the candidate and enter its code in Electron.
5. Electron and C establish an authenticated encrypted session through B.
6. Electron stages the required peer records on A and B, sends C its project configuration,
   and commits the change as one recoverable transaction.
7. C reboots onto the project channel and proves to A that it has the assigned key.

At no point does B learn the displayed code, the project administration key, or A's pair
root for C. B is an opaque transport relay plus a holder of its own B-to-C pair root.

## Trust model

### Parties

| Party | Trust and responsibility |
|---|---|
| Electron project | Creates the project, guides the user, assigns device IDs and permissions, and stores the project administration secret in the OS protected credential store. |
| Device A | Enforces the active runtime roster. It authenticates project-management envelopes and promotes a staged member only after the new device proves possession of its A-to-device key. |
| Device B | Provides USB-to-ESP-NOW transport, radio discovery, and its own runtime peer relationship. It must not be able to authorize roster changes by itself. |
| Device C | Generates and displays a fresh one-time setup code, authenticates Electron with PAKE, stages configuration atomically, and proves successful project join. |
| User | Establishes physical intent by pressing the device button and transfers the displayed code into Electron. |

V1 is a private, symmetric-key fleet. Certificates, CRLs, multi-owner delegation, and a
public third-party trust system remain deferred. If that requirement appears later, signed
roster operations can replace project-admin AEAD envelopes without changing the user flow.

### Persistent material

| Material | Stored by | Purpose |
|---|---|---|
| `project_id` and monotonically increasing `project_revision` | Electron, A, B, every C | Bind all configuration to one project and order changes. |
| `project_admin_key` | Electron and A only | Root for separately purpose-derived end-to-end AEAD keys for roster updates and Console runtime commands. B only relays opaque envelopes. |
| Per-device `device_management_root` | Electron and that C only | Derive end-to-end keys for later secret-bearing configuration/repair messages carried through B, including an A peer record when A is connected last. |
| Application broadcast key | Electron backup, A, and active C devices | Authenticate/encrypt project telemetry broadcast. It is delivered to C only after A accepts the join proof. |
| A-to-C pair root | A and that C | Derives purpose/direction-separated keys for status, peer/join proof, and native ESP-NOW encryption. It grants no Hub mutation permission. |
| B-to-C pair root | B and that C | Derives keys for display bundles, other B/C unicast, and native ESP-NOW encryption. |
| A-to-B pair root | A and B | Derives normal A/B runtime keys. It does not authorize roster mutation. |

Every pairwise edge gets an independent 32-byte random root. Runtime keys are derived with
purpose and direction separation as required by [`14-wire-format.md`](14-wire-format.md).
A root is never derived from a MAC address, serial number, displayed code, or another peer's
root.

### Ephemeral material

- C draws a fresh eight-digit code for each window, uniformly: a random u32 at or above
  4,200,000,000 is drawn again, and the rest is reduced mod 10^8. It renders as `1234 5678`;
  the PAKE password is the eight digits without the space.
- C also generates a random 64-bit provisioning `session_id`, never all zero.
- The code is used only as the PAKE password. It is erased as soon as PAKE succeeds or when
  the discovery window otherwise closes.
- PAKE session keys are erased after commit, abort, or timeout.
- Discovery beacons contain no code, verifier, project key, or other reusable secret.

Eight digits are the V1 default. The security comes from the physical button, short window,
strict attempt limit, and PAKE as a whole—not from treating an eight-digit value as a
high-entropy long-term credential.

## Physical and user interface

### Device C physical controls

- **Enter provisioning:** hold the recessed button for approximately five seconds.
- **Visible state:** display `Ready to link`, the eight-digit code, and a two-minute
  countdown. The screen must clearly distinguish provisioning from normal gauge operation.
- **Cancel:** short press while the provisioning window is open, or allow the window to
  expire.
- **Attempts:** allow at most three failed PAKE attempts in one window. After that, close the
  window and apply a delay before a new window can start.
- **After PAKE:** stop public discovery, replace the two-minute code window with a five-minute
  authenticated transaction deadline, and show `Linking…`. A new candidate cannot attach to
  that session.
- **Provisioned device:** the same five-second action opens *link/repair* for the current
  project only. It does not silently erase keys or permit reassignment to a different
  project.
- **Factory reset/re-home:** use a separate deliberate gesture, such as holding the button
  for 15 seconds during boot while a visible countdown is shown. Erase project material only
  after the gesture completes.

RSSI and physical proximity are useful for sorting candidates in Electron. They are never an
authentication factor.

### Device A controls

A keeps USB-C in V1. USB is the preferred provisioning and recovery path because A already
needs it for the separate SLCAN and Console product interfaces, logs, diagnostics, and bench
use.

An optional wireless A flow must have both physical intent and a trusted code output. If A
has no display, use a per-unit factory QR containing a random high-entropy setup secret plus
a physical provisioning button; provide a separately encoded human fallback only if needed.
Do not turn its MAC or serial number into the secret, and do not reuse C's eight-digit
ephemeral-code strength for a permanent label. A button without a secret is not
authentication. The factory secret is disabled after successful ownership and becomes
usable again only after an explicit factory reset.

## Radio discovery

ESP32 uses one 2.4 GHz radio. V1 therefore uses one fixed **commissioning channel**, with
channel 6 as the initial default and channels 1–11 configurable for the deployment region.
The selected value must be validated in the installed vehicle.

1. C enters provisioning mode on the commissioning channel and sends a low-rate public
   beacon.
2. On Electron's request, B temporarily leaves the project runtime channel and scans the
   commissioning channel.
3. B reports candidates to Electron over USB, including RSSI and last-seen time.
4. During provisioning, B switches between the commissioning and runtime channels only at
   explicit transaction boundaries.

While B is away from the runtime channel, A continues to broadcast telemetry and existing C
devices continue to render it. Only laptop-to-project traffic through B is paused. Electron
must show this state rather than implying that B can monitor both channels simultaneously.

The `DISCOVERY` frame (`14-wire-format.md` § *V1 provisioning bootstrap — frozen*) carries
only the PAKE suite, the device role, the seconds left in the window, the hardware revision and
self-declared capabilities; its header carries the protocol version and `session_id`. C sends
it every 500 ms. The visual identifier is the first two bytes of `session_id`, shown on C and
in Electron as four hexadecimal digits. The displayed code, stable project device ID, and all
keys are excluded.

## Cryptographic session

The PAKE is SRP6a from ESP-IDF's `esp_srp.c`, used unmodified (D-096): RFC 5054's 3072-bit
group, SHA-512, a fixed identity, and the displayed code as password. C computes its own salt
and verifier for each window. ESP-IDF's protocomm component and its AES-GCM session are not
used: that session's implicit shared counter cannot survive a lost frame. After both proofs
verify, Electron and C derive two directional keys from the SRP key with HKDF-SHA-256, bound to
the whole transcript. Everything after the PAKE travels in ChaCha20-Poly1305 records with an
explicit nonce. The frames, rules and vectors are in `14-wire-format.md` § *V1 provisioning
bootstrap — frozen*. Do not create a custom password handshake from ECDH, hashes, or HMACs.

The logical endpoints are Electron and C. B forwards opaque provisioning frames and may add
transport correlation metadata, but it does not terminate the PAKE session. A recorded
exchange must not permit an offline code test, and knowledge of the code after the session
must not reveal the resulting project keys.

Before accepting project configuration, Electron validates the authenticated device report:
device type, hardware revision, firmware version, radio capabilities, stable factory
identity if present, and whether the device claims to belong to another project. The device
report is `Hello` over the sealed session.

## Existing-project transaction

The transaction is identified by a fresh random `transaction_id` and has a five-minute
default expiry from PAKE completion.
It uses **stage, device commit, join proof, promote** so a lost packet cannot silently create
a usable half-registration.

### 1. Discover and authenticate C

1. C opens the physical provisioning window and starts its beacon.
2. Electron asks B to scan and shows matching candidates.
3. The user chooses the candidate and enters its displayed code.
4. Electron and C complete PAKE through B.
5. Electron rejects a mismatched, unsupported, already-owned, or rate-limited device before
   changing the project.

### 2. Prepare the project change

Electron creates:

- a stable random device ID for C;
- the next `project_revision`;
- a random per-device `device_management_root` for confidential future repair/configuration;
- independent random A-to-C and B-to-C pair roots;
- C's role, which carries its permissions (D-068), its display identity, and its initial
  configuration;
- a transaction expiry and the **configuration hash**: the SHA-256 the provisioning manifest
  declares for the exact bundle bytes.

The one-time code is not forwarded to A and is not included in the project record.

### 3. Stage A and B

B returns to the runtime project channel and first obtains a fresh, bounded
`AdminChallenge` from A. The challenge (`14-wire-format.md` § *V1 end-to-end envelopes*,
class 10) includes A's `boot_nonce`, a random 16-byte challenge ID, the current project
revision, A's uptime and the challenge's expiry on A's uptime clock. A records it as one-use.
Electron then sends:

- A an end-to-end encrypted and authenticated `StageMember` envelope containing the
  consumed challenge, A's boot nonce, the transaction ID, the current and next project
  revisions, C's device ID, MAC, role and logical address, the A-to-C root, the configuration
  hash, and the pending record's expiry on A's uptime. The envelope uses an AEAD key derived
  from `project_admin_key`; B cannot read, create, modify, or replay it.
- B its own pending member record containing C device ID and MAC, B-to-C root, permissions,
  project revision, configuration hash, and expiry.

A and B persist these records as **pending**, never active. A verifies the project ID,
current revision, challenge/boot binding, expiry, AEAD tag, and replay/transaction uniqueness
before staging. A consumes the challenge whether the authorized request succeeds or fails.
Conflicting revisions fail visibly; they are not merged by last writer wins. A's pending record
holds only within the boot that staged it, and is deleted at A's boot: no clock survives A's
reboot to judge an expiry. Electron re-stages it under the same transaction with a fresh
challenge. A re-stage that finds the same record already staged is answered `OK` with
`already_applied` true.

Every answer A gives once an envelope opens is sealed. A refusal of an envelope before it
opens is plain and unauthenticated, and B could forge one in place of a sealed `OK`, so
Electron treats it as an unknown outcome until a sealed answer settles it: it resends the same
request under a fresh challenge (D-098).

### 4. Stage and commit C

B returns to the commissioning channel. Over the PAKE-protected session, Electron sends C:

- project ID and proposed revision;
- runtime ESP-NOW channel;
- stable C device ID;
- A and B peer identities/MAC addresses;
- per-device `device_management_root`;
- A-to-C and B-to-C pair roots;
- permissions and initial display configuration;
- transaction ID, expiry, and configuration hash.

The configuration travels as `17-mvp-usb-protocol.md`'s provisioning records inside sealed
bootstrap records: `BeginProvision`, `WriteProvisionChunk`, `GetProvisionStatus` and
`CommitProvision`, so the radio and USB share one staging and activation path. C validates
fixed field bounds and hardware compatibility, writes the inactive slot and reads it back.
Its `GetProvisionStatus` reporting the whole bundle staged is `READY_TO_COMMIT`. Electron then
sends `CommitProvision`, which is `COMMIT`. C atomically activates the slot, erases the
one-time code and PAKE state, and reboots onto the runtime project channel.

### 5. Prove join and promote

On the runtime channel, C opens its pairwise session with A, reads A's boot nonce with a
zero-nonce `GetStatus`, and sends A a `JOIN_PROOF` authenticated with the join-proof key
derived from the new A-to-C root and bound to the transaction ID, project revision, and A's
boot nonce. A promotes C's pending roster entry only after this proof verifies.

A returns `JOIN_ACCEPTED`, authenticated under the reverse join-proof key and encrypted by the
pairwise session, containing the current application broadcast key, A's dictionary hash, and
A's active revision. C stores the broadcast key only at this point and then accepts normal
telemetry, pairwise status/proof messages, and permitted B-to-C display-object traffic. It does
not gain Hub command authority. C proves itself to B the same way under the B-to-C root, and B
promotes its pending B-to-C peer on that proof and answers `PEER_CONFIRMED`. Electron records
the committed revision only after it observes the required confirmations. The bodies and
checks are frozen in `14-wire-format.md` § *V1 join proof — frozen* (vector class 16).

The device UI ends with either `Linked` or a specific recoverable failure—not a silent
timeout.

## Initial project and “A connected last”

Electron may provision one or more C devices before A exists, but this necessarily uses two
configuration stages because A's identity/MAC and A-to-C roots do not exist yet:

1. Electron creates the project and directly initializes the USB-connected B. It generates
   the project ID, runtime channel, broadcast key, and `project_admin_key` locally. B does
   not receive the broadcast key or an A/B root until A exists and accepts it as a peer.
2. Each C completes PAKE through B. It receives a **partial** project configuration:
   project identity/revision, runtime channel, C identity/permissions,
   B identity and B-to-C root, plus a unique `device_management_root` known only to Electron
   and that C. It does not receive a placeholder A identity or fake A key.
3. C atomically commits the partial configuration and shows `Waiting for vehicle unit` on
   the runtime channel. Electron keeps the desired C member pending.
4. When A is connected over USB, Electron reads A's real identity and MAC, creates independent
   A-to-B and A-to-C roots, and writes `project_admin_key`, the complete initial roster, and
   A's required roots directly to A as one project image. Electron also installs B's A peer
   record and A-to-B root directly over the already connected USB link.
5. For each waiting C, Electron first obtains a one-use `ManagementChallenge` from C through
   B, then sends an `InstallManagerPeer` envelope (class 11) encrypted end to end under a key
   derived from that C's `device_management_root`. The envelope binds the challenge, C's
   `boot_nonce`, the current and next project revisions, the transaction ID, the SHA-256 of
   the partial configuration it patches, A's identity, MAC and logical address, and the A-to-C
   root. B transports this nested ciphertext but cannot read, alter or replay it. A waiting C
   generates a boot nonce at each boot and issues challenges as a management target; it has no
   clock that could enforce an expiry. If C's answer does not reach Electron, or arrives as a
   plain refusal that only a sealed answer can confirm (D-098), Electron resends the same
   transaction under a fresh challenge, and a C that already applied it answers `OK` with
   `already_applied` true.
6. C atomically installs the manager peer, erases the superseded partial slot, and performs
   its normal join proof. A supplies the broadcast key only in `JOIN_ACCEPTED`; Electron
   marks the member active as A confirms it. B receives the broadcast key through its own
   authenticated A/B activation if it is allowed to subscribe to `rt`.

This preserves the proposed “A last” wizard without inventing A data early or making B an
authority. Disconnecting the laptop before A is provisioned leaves C devices in an explicit
waiting state and does not create an independent project controller. Loss of Electron's
encrypted project backup before A is added requires deliberately factory-resetting those
waiting devices; B cannot reconstruct the management roots.

## Failure and recovery rules

- Every stage is idempotent by `(project_id, project_revision, transaction_id)`. A repeated
  stage is answered `OK` with detail `NONE` and `already_applied` true, never with a detail
  code that says so (D-090 part 3, D-098).
- Only a sealed answer is an outcome. A plain refusal relayed by B before an envelope opens,
  like a missing answer, leaves the outcome unknown until a sealed answer settles it: a sealed
  `GetStatus` for a runtime command, the same request resent under a fresh challenge for a
  roster or management request. Electron reports neither success nor failure meanwhile, and
  an outcome no sealed answer settles stays unknown (D-098).
- Pending records are deleted after abort. A's pending record also holds only within the boot
  that staged it, and its expiry runs on A's uptime clock.
- Before C commits, any failure leaves its previous configuration active.
- If C commits but cannot prove the join, it enters `LINK_REPAIR`; it does not erase the new
  configuration or pretend to be active. Electron can resume the same transaction while it
  remains valid or explicitly abort and restore the previous slot. A never sends it the
  broadcast key while it is pending.
- If A promoted C but Electron missed the acknowledgement, reconciliation reads A's roster
  and completes the local record. It does not allocate a second identity.
- Power loss at every persistent-write boundary must be covered by a test. A device boots
  from either the old complete slot or the new complete slot, never a partially written
  record.
- An invalid code, forged beacon, stale session, wrong project, wrong revision, or expired
  transaction produces a distinct bounded error.
- RF jamming remains detectable denial of service. Provisioning cannot make it impossible.

## Remove, replace, and repair

- **Repair same device:** PAKE re-establishes a private session, but C accepts a
  secret-bearing change only when the nested envelope also authenticates under its existing
  `device_management_root` and names the same project/device ID. The displayed code alone
  cannot replace project keys. Reconcile the existing roster record; do not create a
  duplicate member. The nested envelope travels inside the sealed bootstrap session as inner
  type `0x02`.
- **Replace device:** provision the replacement as a new device, transfer only explicitly
  selected display configuration, confirm it works, then revoke the old member.
- **Remove device:** A and B delete their pairwise records, Electron marks the member
  revoked, and the application broadcast key is rotated for the remaining C devices.
- **Add device:** does not by itself require broadcast-key rotation.
- **Re-home device:** requires the explicit factory-reset gesture. Project keys and both
  configuration slots are erased before a new project can claim it.

## Device state machine

```text
UNPROVISIONED
    | physical long press
    v
PROVISION_WINDOW -- PAKE succeeds --> PAKE_ESTABLISHED
    | timeout / 3 failures                 |
    +--------------> safe state            | valid config
                                           v
                                     CONFIG_STAGED
                                           | COMMIT
                                           v
                                       COMMITTING
                                           | atomic activation + reboot
                                           v
                                      LINK_REPAIR
                                           | join proof accepted
                                           v
                                       PROVISIONED
```

For an already provisioned device, timeout or cancellation returns to `PROVISIONED` with
the old configuration. `UNPROVISIONED` is reached again only by the explicit re-home reset.

## Wire-format boundary

Provisioning happens before a device has a project address or project keys. It therefore
uses a separate bootstrap envelope and **must not** pretend to be a normal encrypted RT/CTL
frame.

The bootstrap frame, the PAKE mapping, the session rules and their vectors are frozen in
`14-wire-format.md` § *V1 provisioning bootstrap — frozen* (D-096).

After C joins, all traffic uses the normal project transport. Roster administration messages
remain application-layer encrypted and authenticated for Electron-to-A so B can neither
read newly assigned pair roots nor exercise the authority of its transport link. The
challenge and envelope encodings are frozen in `14-wire-format.md` § *V1 end-to-end
envelopes — frozen*, and the join proof in § *V1 join proof — frozen* (D-097).

## Hardware and manufacturing requirements

Removing a user USB-C connector from C does not remove recovery access. Production C boards
retain concealed fixture/pogo pads for at least:

- power and ground;
- UART TX/RX;
- EN and BOOT;
- JTAG or the chosen production debug interface where practical.

Normal field recovery uses signed OTA with rollback. Factory pads are for manufacturing,
bring-up, and last-resort recovery and need not be accessible in the installed enclosure.

The provisioning button must not be easy to trigger accidentally, but it must be operable
without opening a powered enclosure. Its input needs debounce and a defined held-at-boot
behavior. The display remains the trusted output for the one-time code.

## Acceptance tests

V1 provisioning is not complete until automated or fixture-driven tests cover:

- correct code, wrong code, three-attempt lockout, timeout, cancel, and a fresh code on each
  new window;
- passive capture and active relay attempts that do not reveal or validate the code offline;
- a spoofed discovery beacon that cannot complete authentication;
- B inspection demonstrating that it never receives the plaintext code,
  `project_admin_key`, `device_management_root`, or A-to-C root outside its opaque relay
  payload;
- duplicate, reordered, stale, and replayed transaction messages;
- power loss after every persistent stage and commit boundary;
- B channel switching while existing A/C telemetry continues;
- C commit followed by missing A, wrong A key, expired pending entry, and later repair;
- A-connected-last setup, including interruption before and during each encrypted
  `InstallManagerPeer` patch;
- Electron disconnect/restart and roster reconciliation without duplicate identities;
- add, repair, replace, remove, group-key rotation, and explicit factory re-home;
- maximum supported fleet size and ESP-NOW encrypted-peer limits;
- recovery of a C without USB-C by signed OTA and by the concealed factory fixture.

## Implementation references

- ESP-NOW user guide: <https://github.com/espressif/esp-now/blob/master/User_Guide.md>
- ESP-IDF v5.5.5 SRP6a: `components/protocomm/src/crypto/srp6a/esp_srp.c`, vendored at
  `lib_firmware/third_party/esp_srp`.
- IDF's reference SRP6a client, which the Console's client, not yet written, is to transcribe
  with the salt used as bytes: `tools/esp_prov/security/srp6a.py`.
- RFC 5054 (SRP for TLS), Appendix A, for the group.
