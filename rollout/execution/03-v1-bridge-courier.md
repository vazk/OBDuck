# V1: the Bridge becomes the courier

The work breakdown for one part of [`../V1.md`](../V1.md): device B growing from MVP's
receive-only Bridge (D-069) into the courier between the Console and the fleet. It covers
V1.md § *Device B*, § *Wireless display provisioning*, § *Reliable object transfer to
displays*, and the Bridge lines of § *V1 acceptance*. The rest of V1 (the automotive Hub, the
harness, OTA, Secure Boot, flash encryption) is not here.

**V1 work may start before MVP acceptance** (owner, 2026-12-29), which replaces the owner's
choice of 2026-12-23 to build nothing here first. MVP's remaining steps wait on the bench, the
car and parts, not on code. This file decides nothing: every task marked **Decide** becomes a `D-nnn` with the rewrite of
the current-state documents it implies.

```text
Electron <-- USB/COBS --> B <-- ESP-NOW ctl --> A
                            \-- ESP-NOW ctl --> C1..N
```

## Where V1 starts

What MVP leaves behind, and what is missing:

| Area | At MVP's end | Missing for the courier |
|---|---|---|
| `fw_bridge` | Receives RT, decodes, serves `TelemetryEvent` over USB. Its epoch sequencer is never started. `tools/ci/build_firmware.sh` fails the image if it links `esp_now_send`, `esp_now_add_peer`, `esp_wifi_80211_tx`, `esp_wifi_scan_start` or `esp_wifi_connect` | A transmit path, pair keys, a relay, a scan |
| ctl transport | Built in MVP ([`01-ctl-transport.md`](01-ctl-transport.md)): single- and multi-fragment streams, window, ACK/NACK, deadlines, echo | An object sink that writes to staging instead of RAM |
| `radio_session` | `MAX_CTL_PEERS = 8` | B needs 9 (A plus eight Gauges); A needs 9 (B plus eight). Raised to 9 in V1-B1 |
| ESP-NOW encrypted peers | `CONFIG_ESP_WIFI_ESPNOW_MAX_ENCRYPT_NUM` raised on the Hub for eight Gauges in MVP step 5 | 9 on B and on A. Set in V1-B1 |
| Provisioning bundle | Format 1. The Bridge role carries only the common fields; a Bridge with Hub material or a roster is `SECTION_FORBIDDEN` | A/B root, B/C roots, peer list with logical addresses, `device_management_root`, `project_admin_key` on A, permissions |
| Console | `authority.ts` already names a `RADIO` origin "directly or through a Bridge" and refuses local-only types on it | No TypeScript pair-root KDF (D-044 requires the Console to pass its vector), no `project_admin_key`, no PAKE |
| Classes 10, 11, 12 | Semantics in `docs/14` § *V1 administrator and per-device management envelopes* and `docs/16` | No bytes, no vectors. Both documents call freezing them a gate before implementation |
| Object transfer control | `ObjectManifest` and `ObjectType` in `control.proto` | `BeginObjectTransfer`, `GetObjectTransferStatus`, `AbortObjectTransfer` exist only as names in V1.md |
| Display bundle | MVP installs a layout over USB (see [`02-mvp-remaining.md`](02-mvp-remaining.md), WP11) | Delivery over the radio |

## Decisions that bind this work

| Decision | What it requires here |
|---|---|
| D-015 | Raw logs never travel through B. B browses the run index, pulls short decoded-signal logs, shows logging status and drops markers |
| D-032 | B sends display assets straight to C, not through A. One bounded object-transfer service, sequential batches, a distinct LMK per edge, nine encrypted peers on B |
| D-033, D-050 | B relays a Console-created maintenance transfer and cannot originate one |
| D-034 | Displayed-code PAKE through B. Spike `protocomm_security2` first. No home-made PIN handshake. `project_admin_key` is held only by Electron and A |
| D-035 | B is an unprivileged courier. Authority never comes from being type B. No Wi-Fi or IP path |
| D-044 | The pair-root KDF is frozen; C and TypeScript both pass its vector |
| D-047, D-048 | CAN mode and poller controls have no radio surface. Only the Console commands; B relays and cannot create |
| D-064 | Every command is idempotent by domain state, with a best-effort request-ID cache |
| D-067 | The layout model is bounded; the bundle's wire format is not frozen yet |
| D-069 | V1's Bridge extends MVP's rather than replacing it |
| D-074, D-077 | The ctl transport and its settled points carry everything here |

## Order

```mermaid
flowchart LR
    B0["V1-B0 spec gates"] --> B1["V1-B1 pairwise links"]
    B1 --> B2["V1-B2 command relay"]
    B1 --> B3["V1-B3 inventory and status"]
    B2 --> B4["V1-B4 short logs and log control"]
    B1 --> B5["V1-B5 object transfer to displays"]
    B1 --> B6["V1-B6 wireless provisioning"]
    B2 --> B6
    B2 --> B7["V1-B7 acceptance"]
    B3 --> B7
    B4 --> B7
    B5 --> B7
    B6 --> B7
```

B5 and B6 can run in parallel once B1 is done. B2 needs class 10; B6 needs classes 10, 11 and
12 and the spike.

---

## V1-B0: spec gates

No firmware is written against a format that is not frozen and vector-tested. Each item ends
in a `D-nnn`, a rewrite of `docs/14` or `docs/16`, and a committed vector file whose C and
TypeScript runners both pass.

- [x] **Decided: the V1 Bridge transmits** (D-107, owner, 2026-12-29). Supersede D-069's receive-only clause for V1 builds.
  Replace the no-send symbol check with checks that still mean something: the Bridge image
  holds no `project_admin_key` and links no encoder for a roster or runtime-control envelope,
  and a host test proves the relay forwards ciphertext it cannot open.
- [x] **Class 10, Console↔Hub envelopes.** Frozen by D-097 and D-098, vectors and generator committed. The C runner (`hub_admin`) and the TypeScript runner pass every case (2026-12-29). The Console's AEAD is `@noble/ciphers`, which runs inside Electron (D-111). D-112 added `GetLogStatus`'s scenario. Purpose-separated keys from `project_admin_key`
  (one for roster mutation, one for runtime control), nonce construction, canonical field
  order, maximum plaintext, replay and deadline rules. The roster envelope binds a one-use
  `AdminChallenge`, A's boot identity, current and next revision, transaction ID and expiry.
  The runtime envelope binds Console ID, A's `boot_nonce`, project and state revision,
  request ID, desired state and deadline. Vector cases as `docs/14` § *Test vectors* lists
  for class 10.
- [x] **Class 11, Console↔Gauge management envelope.** Frozen by D-097 and D-098, vectors committed. The C runner (`gauge_management`) and the TypeScript runner pass every case (2026-12-29). Keys from that Gauge's
  `device_management_root`. Binds project revision, target device ID, transaction ID, expiry
  and configuration hash. Carries `InstallManagerPeer` for the "Hub connected last" flow.
- [x] **Spike `protocomm_security2`.** Done on the host (D-096): its session dies on one lost frame, so ESP-IDF's SRP6a is kept inside OBDuck's class-12 frame. The S3 timing and heap, and the radio parts, wait for a bench session and V1-B6.
- [ ] (was) **Spike over a custom ESP-NOW transport,** on two boards. Either it
  separates cleanly from its standard transports, or a reviewed alternative PAKE is chosen
  (D-034). Record the result.
- [x] **Class 12, the provisioning bootstrap envelope,** frozen by D-096, with `esp_srp` vendored and an SRP6a host test that runs the vector's SRP section. The rest of its C runner (`bootstrap`, with OBDuck's SRP6a server wrapper) and the TypeScript SRP client and runner pass every case (2026-12-29). The PAKE lockout delay is still unset. The format covers, after the spike: magic and version, message
  type, random session ID, sequence and replay rule, bounded length, and the mapping of PAKE
  messages onto ESP-NOW frames. It does not reuse `NetHeader` (`docs/14` § *Pre-project
  provisioning boundary*).
- [ ] **Object-transfer control messages** in `control.proto` with bounds in `control.options`:
  `BeginObjectTransfer`, `GetObjectTransferStatus`, `AbortObjectTransfer` and their results;
  resume by offset; how they sit beside D-074's rule that the `ObjectManifest` opens the
  stream.
- [x] **Display bundle over the radio,** its format: D-094 froze it for USB, and the object transfer reuses `ObjectManifest`.
- [ ] (the radio delivery itself is V1-B5) **Display bundle over the radio.** Reuse the format MVP WP11 freezes for USB install. If
  that work leaves the bundle container unfrozen, freeze it here: container, layout encoding,
  image and font formats, decoded-size limits, vectors.
- [ ] **Bundle format 2.** B gains its A/B root, one B/C root per Gauge, and the peer list with
  logical addresses. C gains B's identity, its B/C root and its `device_management_root`.
  A gains B as a roster member with no command permission, and `project_admin_key`. A
  permissions field. The firmware validator's section rules and the Console's builder change
  together, with vectors.
- [ ] **The Bridge's USB courier surface** in `usb.proto`: relay an opaque envelope to a target
  device ID and return its answer, report scan candidates, carry provisioning frames, report
  object-transfer progress. A new authority vector file says which origin may send each type.
- [x] **Class 16, the join proof** (`JOIN_PROOF`, `JOIN_ACCEPTED`, `PEER_CONFIRMED`), frozen by D-097 with vectors. The batch review found it safe as specified, with gaps listed in the handover. The C runner (`join_proof`, for the Gauge, the Hub and the Bridge) passes every case (2026-12-29); the gaps stay unbuilt.
- [x] **TypeScript pair-root KDF** passing `schema/testvectors/pair_root_kdf_v1.json`. D-044
  already requires it, and the Console lacks it.

## V1-B1: pairwise links

- [x] `radio_session`: raise `MAX_CTL_PEERS` to at least 9 and test a full table. 9, with `nine_peers_test` on a Hub-shaped and a Bridge-shaped centre (2026-12-29). The Hub's roster stays 8.
- [x] `CONFIG_ESP_WIFI_ESPNOW_MAX_ENCRYPT_NUM` at least 9 in `fw_bridge` and `fw_hub`
  `sdkconfig.defaults`; delete the stale `sdkconfig` files so the change takes effect. Both are
  9, and both builds refuse fewer than `MAX_CTL_PEERS` (2026-12-29).
- [ ] `fw_bridge`: start `epoch_store` and the `NonceSequencer`, load bundle format 2, add the
  Hub and each Gauge as peers with their LMKs.
- [ ] `fw_hub`: add B from its roster. `fw_gauge`: add B as its second peer.
- [ ] Bench: GetStatus and echo A↔B and B↔C while A broadcasts RT at 60 Hz. Nine encrypted peers
  configured on B, with the peers present on the bench exchanging traffic.

## V1-B2: Console commands relayed through B

- [ ] Console: class 10 runtime envelope encoder; `project_admin_key` in the secret store.
- [ ] Bridge: a USB relay request becomes a ctl stream to A carrying the ciphertext unchanged;
  the answer comes back the same way. B sees routing metadata only.
- [ ] Hub: the ctl dispatcher accepts a runtime-control envelope from B, opens it with the
  runtime-control key, checks boot nonce, revision, deadline and replay, then runs the same
  command executor as USB `ExecuteCommand`. A plain `CommandRequest` mutation over the radio
  stays refused.
- [ ] Tests: B cannot originate a command (an envelope built without the key fails); a captured
  envelope replayed or used after a Hub reboot fails; a past deadline fails; a Gauge's
  mutation is still refused; `SetCanMode` and `SetDiagnosticPoller` have no radio path at all.

## V1-B3: inventory and status

- [ ] Bridge: collect `DeviceInfo` and `StatusReport` from A and each C over ctl; report them,
  with per-peer RSSI and loss, to the Console.
- [ ] Console: device inventory, firmware compatibility and radio quality views.

## V1-B4: short logs and log control

- [ ] Run index browsing, live logging status and markers through B. Markers and start/stop are
  commands, so they travel as class 10 envelopes.
- [ ] Short decoded-signal logs from A to the Console through B, over the object-transfer
  service in the A→B direction. Raw logs stay on USB mass storage from A (D-015).

## V1-B5: object transfer to displays

- [ ] ctl transport: an object sink interface, so a multi-fragment stream writes to a staging
  partition instead of a RAM buffer.
- [ ] Gauge: an inactive staging slot, resume by offset, checks on size, target, hardware and
  format before data, the whole-object SHA-256, atomic activation. A failure leaves the old
  bundle active and reports why. Decoders enforce pixel dimensions and decoded size before
  allocating.
- [ ] Bridge: takes a manifest and chunks over USB and streams them to one Gauge at a time,
  under the ctl transmit budget.
- [ ] Console: bundle builder, targeted and batch delivery, progress, cancel, resume, failure
  reasons. This is Gauge UX phase 8 in [`../../GAUGE-UX-plan.md`](../../GAUGE-UX-plan.md).
- [ ] Tests: interrupted transfer, corrupted hash, wrong target, too large, power cut during
  staging; RT stale-data targets hold on every Gauge while a transfer runs.

## V1-B6: wireless display provisioning

Specified in [`../../docs/16-v1-wireless-provisioning.md`](../../docs/16-v1-wireless-provisioning.md).

- [ ] Gauge: the provisioning gesture, commissioning channel, an eight-digit code shown for
  two minutes, the state machine of `docs/16` § *Device state machine*, and an inactive
  configuration slot with atomic commit.
- [ ] Bridge: scan on the commissioning channel, report candidates with RSSI, switch channels
  only at transaction boundaries, relay PAKE frames it cannot read.
- [ ] Console: the PAKE client in TypeScript, the wizard, and a visible "Bridge off the runtime
  channel" state.
- [ ] The transaction: A and B stage expiring pending records (A's through a class 10 roster
  envelope bound to a fresh `AdminChallenge`); C stages and commits; C proves its join key;
  A sends the broadcast key only in `JoinAccepted`, then promotes the roster entry.
- [ ] The "Hub connected last" flow, using class 11 `InstallManagerPeer`.
- [ ] Remove, replace and repair; broadcast-key rotation when a member is removed.
- [ ] Tests from `docs/16` § *Acceptance tests*: a wrong code, a timeout, power loss at each
  persistence boundary, and a captured exchange from which B cannot recover the code.

## V1-B7: acceptance, the Bridge lines

From [`../V1.md`](../V1.md) § *V1 acceptance*. Each is run and recorded:

- [ ] B gives reliable laptop access and is not needed for Gauges or logging.
- [ ] B delivers a display bundle straight to each C; an interrupted or corrupt transfer leaves
  the previous bundle active.
- [ ] Display-asset transfer does not break the RF and stale-data targets for live Gauges.
- [ ] Adding, replacing or revoking a display through the wizard leaves the project consistent.
- [ ] A wrong code, timeout, interrupted transaction or power loss at any persistence boundary
  cannot produce a silently active half-provisioned member.
- [ ] B cannot authorise a roster update or recover the setup code from a captured exchange.
- [ ] B cannot originate a Console command, and a Gauge cannot change Hub runtime or logging
  state. Relaying a valid end-to-end Console command is the only V1 command path through B.

## Hardware

- V1 Gauge hardware has a recessed provisioning button. The prototype may use an existing
  button or a touch gesture for the spike and the first builds.
- The nine-peer test needs the peers configured, not all present; the bench's boards exchange
  traffic while the rest of the table is full.
