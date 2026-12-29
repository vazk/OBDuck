# MVP: the work after the ctl transport

The work breakdown for everything left in [`../MVP-PLAN.md`](../MVP-PLAN.md) besides WP1.
Entry and exit criteria stay in `MVP-PLAN.md`: this file says how to get there, and it decides
nothing. Each **Decide** task is a question for the owner. It ends in a `D-nnn` and the
rewrite of the current-state documents it implies. Each one is listed with a recommendation,
so it can be settled quickly when its package starts.

Packages are numbered in the order of the handover's *What is left*. WP1 is in
[`01-ctl-transport.md`](01-ctl-transport.md).

---

## WP2: close step 4

**Deferred by the owner (2026-12-29).**

**Report-tool fixes** (`tools/protocol_bench`). Do these before WP1's bench work, which edits
the same files.

- [x] **Records from before the capture.** `command_capture` writes every line it reads,
  including lines the board queued before anyone listened. Those stale `rx` records land in
  the same segment as fresh ones, and `rx_intervals` measures one long false gap: the
  "43-second outage". Fix: the capture sends a marker command on open and drops everything
  before the board echoes it. Test with a log that starts with stale lines.
- [x] **Keys cut at 19 characters.** `records.cpp` copies a key only while `position < 20`,
  so `rej_INCOMPATIBLE_MAJOR` leaves the board as `rej_INCOMPATIBLE_MA`. Fix: a key bound
  that fits the longest key with room to spare, and a `bench_core` test that uses the longest
  real key.
- [x] **Lost trailing fields.** Two candidates:
  - `LineBuilder::append` drops text that does not fit, and `print_builder` never checks
    `truncated()`;
  - `bench.py` reads with a 0.5 s timeout, so `readline()` can return half a line. The rest
    then lacks the `OBB1` prefix and is dropped.

  Fix both: the board emits an explicit truncation record, and the host joins partial reads
  until a newline. A test for each.
- [ ] **Decide: the zero-allocation gate.** Recommendation: "No allocation in our code in
  steady state, and no fall in free heap over the run". The Wi-Fi driver allocates per frame
  and frees at once, and the gate as worded counts that.
- [ ] **One-hour 60 Hz run.** Unattended, both boards on the bench firmware, over 65 minutes.
  `bench.py report`.
- [ ] **Record R4's remaining half:** a `D-nnn` with the step-4 measurements (sizes, timings,
  loss, inter-arrival, heap, the channel shortlist).
- [ ] `MVP-PLAN.md` step 4 status: met, or what is not.

## WP3: close step 4b

- [x] Physical: the owner switches the Hub off while `provision_cli watch` runs on the Bridge
  (2026-12-26, twice).
- [x] Pass: every value shows no data within 500 ms, never its last value. Measured: the
  passive groups STALE after about 200 ms, every group by about 500 ms, at 20 Hz sampling.
- [x] `MVP-PLAN.md` step 4b status: met. The Hub on its own power, away from the laptop's USB,
  was tested by the owner and works (2026-12-29).

## WP4: step 5, the Hub's RT on the Gauges

**Deferred by the owner (2026-12-29).** Starts on the Hub's simulated source. Its exit needs WP5's real signals.

**Decided: D-084**, as recommended in the table below. Each blocks code below. The receive-queue question moved to WP1 §1.4, because
the radio runner needs it.

| Question | Recommendation |
|---|---|
| **A Gauge's logical address.** The roster in `schema/provisioning.proto` has no logical address, and a Gauge's bundle has none of its own. `RadioSession::add_peer()` needs one, and `docs/11` lists it as a roster field | Add `logical_address` to `RosterEntry` and the Gauge's own address to its bundle, assigned by the Console from `0x20`. It stays in bundle format 1 as an appended field, never renumbered |
| **A half-stale group.** `bridge_rx` ages a group by its strictest member, so a member still inside its own maximum age shows stale | Invariant 2 is per acquisition group. A stale group blanks every member, and the dictionary checker warns when one group's members declare different maximum ages |
| **Project revision at join.** Adding a Gauge bumps the revision; existing Gauges keep the older one | A Gauge joins a Hub of the same project whose revision is not lower than its own. The Hub accepts any roster member regardless of the revision that member holds |

Then:

- [x] **Gauge.**
  - [x] Read the stored bundle in `on_configuration`: dictionary, broadcast key, Hub ID, Hub
    pair root, and its own logical address.
  - [x] Start `link_espnow` and `radio_session`.
  - [x] Learn the Hub's MAC through `beacon::evaluate_project_beacon` and `HubPeerBinding`;
    both exist and are called only by tests today.
  - [x] Add the Hub as a peer with its LMK, through WP1's helper.
  - [x] Feed RT into the snapshot the UI already reads.
  - [x] Share the receive path with `bridge_rx` rather than copy it: move the binding and
    freshness logic into a component both use. `BridgeReceiver`'s snapshot is private today.
  - [x] Show the provisioned dictionary's hash.
  - [x] An unprovisioned Gauge shows that it waits for provisioning. It does not fall back to
    the demo dictionary.
- [x] **Hub.**
  - [x] Read the roster and add each Gauge as a peer with its LMK.
  - [x] Set `CONFIG_ESP_WIFI_ESPNOW_MAX_ENCRYPT_NUM=9` in `fw_hub/sdkconfig.defaults` (eight
    Gauges plus a future Bridge) and delete the stale `sdkconfig`.
  - [x] Local bench control to stop and restart RT. The status beacon's streaming flag
    reports the real state; today `rt_publisher.cpp` always sets it.
  - [x] Answer ctl GetStatus through WP1.
  - [x] Simulated source with plausible ranges: RPM 0–8000, voltage 11–15 V. The dictionary
    declares no ranges, only units, so the range is chosen by unit.
- [x] **Host tests:**
  - the Gauge's receive path over `link_loopback`: beacon, binding, peer, RT, stale, Hub
    silent;
  - the Hub's roster loading;
  - the per-plane queues.
- [ ] **Boards** (physical: both Gauges powered and reachable):
  - [ ] reflash the Gauge from bench role B to `fw_gauge`, and bring up the second Gauge;
  - [ ] provision a fresh bench project for Hub, Bridge and both Gauges with
    `provision_cli`;
  - [ ] one Gauge, then both: live values, the dictionary hash, a held group blank, the Hub
    off → no data within 500 ms;
  - [ ] stop and restart RT; the status beacon continues while RT is stopped.
- [ ] Record. Step 5 stays open until WP5 replaces the simulated source.

## WP5: step 2's vehicle half

**Deferred by the owner (2026-12-29).** The owner's sessions at the car; the laptop work in between is mine.

- [ ] The Hub's diagnostics build, which the handover's capture command runs against.
- [ ] Physical, at the car: ignition on, engine running, a capture of several minutes:
  `python -m can.logger -i slcan -c <port> -b 500000 -f ~/obduck-captures/sti-1.asc`.
  Captures stay outside the repository; never commit vehicle logs.
- [ ] Identify the STI signals that are broadcast passively (RPM, coolant, speed and others)
  from the capture.
- [ ] Write the STI `VehicleProfile` and DBC under `schema/`, and generate from it.
- [ ] The host replay fixture: the capture replayed through the Hub's decode pipeline,
  asserting known values.
- [ ] Replace the simulated source on the Hub with CAN decode against the profile.
- [ ] Physical, at the car: the Gauges show real values. That closes step 5.
- [ ] Polled signals such as PID `0x42` wait for WP6.

## WP6: step 1's transmit half

**Deferred by the owner (2026-12-29).**

Blocked on parts: the SN74LVC1G32 OR gate and a reference USB-CAN adapter.

- [ ] Wire the gate so `TX_ENABLE` holds CTX recessive in hardware. Check it on a scope before
  the car.
- [ ] Meter CTX at 3.3 V while RESET is held, before any car session.
- [ ] Cross-check received traffic against the reference adapter.
- [ ] Modes 1 and 2 stay refused until all of the above are recorded. Then the diagnostic
  poller for PID `0x42`.

## WP7: G2 and step 6, the Console

**Deferred by the owner (2026-12-29).**

- [x] **Decide: `TelemetryEvent.signals` bound.** D-081: one topic, 16. Recommendation: one topic, 16, matching D-055.
  The current 32 in `schema/usb.options` cites reasoning D-055 replaced.
- [x] **Hub serves telemetry over USB.** `hub_runtime`, latest-wins. `SubscribeTelemetry` and `TelemetryEvent` from the
  Hub's own RT; nothing in `fw_hub` calls `product_stack::telemetry()` yet. Backpressure
  never blocks acquisition.
- [x] **G2 exit:** the remaining `17-mvp-usb-protocol.md` G2 corpus in C++ and TypeScript, host
  parser fuzzing, and dispatcher tests proving `SetCanMode` and `SetDiagnosticPoller`
  unreachable over the radio.
  An audit on 2026-12-23 found what is missing:
  - [x] Item 7 on `ctl_dispatch`: ctl types 65 and 66, and a `CommandRequest` oneof pinned to
    its seven commands, so adding a CAN-mode command fails a test.
  - [x] Shared exchange vectors for items 4 to 6, run by both endpoints. They cover newer-minor
    Hello, a conflicting duplicate, every item-5 failure with real SHA-256, and subscribe and
    unsubscribe.
  - [x] Fuzz the nine unfuzzed G2 payloads on both sides, seeded from `usb_messages_v1.json`,
    up to the full payload size.
  - [x] A dispatcher fuzz that can fail: staging, digest and a counting activator configured,
    and records re-framed with a valid CRC.
  - [x] The Console's G2 decoders read an enum of 2³¹ or more as negative. Fixed, and the
    firmware's decoders, which read such a value through a C enum (undefined behaviour), too.
  - [x] Checks that cannot fail, among them `string_field_over_bound` on the Console.
- [x] **Electron, main process:** project create and reopen; secrets through `SecretStore`.
  `project_store.ts` deliberately writes a 0600 JSON file today, and step 6's exit needs the
  OS-protected store. Typed IPC only; the renderer gets no serial access.
- [x] **Electron, renderer:**
  - device discovery by `Hello`, never by port order;
  - compatibility display;
  - the provisioning wizard: Gauges first, Hub last, "Waiting for vehicle unit";
  - add, replace and remove, each bumping `project_revision`;
  - the live view over the Hub's USB or the Bridge, with dictionary identity and visible
    reconnect and backpressure.
- [ ] Reuse `provision_cli`'s session and builder code; the CLI stays as the headless path.
- [ ] Tests: the Console suites, plus a run of the wizard against the boards.

## WP8: step 7, commands and Gauge status

**Deferred by the owner (2026-12-29).**

- [x] **Decide: one command cache.** D-082, as recommended. `usb_protocol`'s dispatcher keys its cache on request ID,
  type and payload fingerprint. `boot_identity::CommandTarget` keys its cache on sender, boot
  nonce and request ID, as D-064 and `docs/17` require. Recommendation:
  `ExecuteCommand` goes through `CommandTarget` only, and the dispatcher's cache stays for the
  provisioning family.
- [x] **Hub `ExecuteCommand` over USB:**
  - `GetStatus`;
  - `SetStreaming`, for the current boot only (D-049);
  - `SelectTelemetryPlan`;
  - the log commands, answered `WRONG_STATE` until WP9 provides storage.
  - Today every one is refused `NOT_IMPLEMENTED_IN_THIS_BUILD`.
- [x] Wire-format class 9 in C++ and TypeScript: retry, stale nonce, authority.
  - [x] The corpus, `schema/testvectors/command_authority_v1.json`, written from docs/14 and
    docs/17 before reading the code, with a Python check that replays it through its own model.
    It found two answers no document stated, settled as D-083.
  - [x] The C++ runner, against the USB dispatcher, `CommandTarget` and `ctl_dispatch`. It found
    the Hub recording a step-5 refusal, now corrected.
  - [x] The TypeScript runner, against the Console's command client.
- [ ] Gauge status reconciliation over the radio with WP1's GetStatus. A Gauge's mutations are
  refused `PERMISSION_DENIED` with no state change.
- [ ] At least nine encrypted peers configured and tested on the Hub.
- [x] Console: command client.
- [x] Console: command UI.
- [x] Fuzz every command payload: the firmware through all three doors, the Console's response
  decoder.
- [x] D-060's search: no key material in the source tree or build outputs.
  `tools/check_key_material.py`, run at the end of `make firmware-build`, looks for the real
  project keys under `~/.obduck` in the tree, its history and every image, and for the vectors'
  keys in the product images. It found none.

## WP9: step 8, recording in the Console

**Deferred by the owner (2026-12-29).**

D-095: the MVP Hub has no log storage, so the Console records the log. The Hub's own log waits
until the Hub has storage; P2's format proposal is kept as analysis for that step.

- [x] Start, stop and mark a recording in the Console, from a live view of the Hub or a Bridge.
  Nothing else starts one, and a Gauge cannot.
- [x] Every `TelemetryEvent` written as it arrives, before the window's coalescing, with the
  dictionary embedded (invariant 11), flushed at least once a second.
- [x] List, open and export recordings to CSV.
- [ ] Run against a Hub on the bench.

## WP10: step 9, in the car

**Deferred by the owner (2026-12-29).** Needs the third Gauge.

- [ ] Install the Hub and three Gauges as intended. Start from channels 1, 10 and 3.
- [ ] The RF run of `MVP.md` § *RF validation*, engine running, with phone, hotspot and
  Bluetooth nearby.
- [ ] Every bullet of `MVP.md` § *MVP acceptance*, each recorded.
- [ ] Decide the channel and the Gauge power arrangement from the evidence.

## WP11: installing a layout on a Gauge

**Deferred by the owner (2026-12-29).**

MVP acceptance needs it, and `MVP-PLAN.md` does not schedule it.

- [x] **Decide where it sits in `MVP-PLAN.md`.** D-089: step 7b. Recommendation: a step 7b after step 7, using
  USB only. Radio delivery is V1 ([`03-v1-bridge-courier.md`](03-v1-bridge-courier.md),
  V1-B5).
- [x] Gauge UX phase 6 ([`../../GAUGE-UX-plan.md`](../../GAUGE-UX-plan.md)): a `D-nnn` freezing
  `DisplayBundle`; a TypeScript encoder; a C++ decoder and validator; golden fixtures,
  malformed inputs and fuzzing; staging, verification, atomic activation and rollback on the
  Gauge.
- [x] Gauge UX phase 7: USB install from Display Studio, with progress, cancellation, resume
  and failure reasons; identify a display; assignment by stable device ID.
- [ ] Exit: one Console edit compiled, transferred, activated, rebooted and rendered on each
  supported board geometry, which D-094 sets to the round 1.43 panel. Needs the board.

## WP12: smaller items

- [x] `flash_board.py` reports a failure when esptool's watchdog reset errors as the board
  leaves the bus, after every image verified. Fixed against a fake esptool; the next real flash
  is its first live run.
- [ ] The Gauge's touch controller fails an I2C read about every 4 s; suspect the FT5x06
  driver's register writes at init.
- [ ] Pixel shift: watch it on the panel, not only in the log.
- [ ] Record the choices built without a `D-nnn` (the handover's list), or change them.
- [ ] A git remote for backup. The owner's choice of host.

## Parts to order

| Part | Unblocks |
|---|---|
| SN74LVC1G32 OR gate | WP6, and polled signals in WP5 |
| A reference USB-CAN adapter (CANable or PEAK PCAN-USB) | WP6 |
| A microSD breakout | WP9 |
| A third Gauge | WP10 |
| A logic analyser | Debugging any of the above |
