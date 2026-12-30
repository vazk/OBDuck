# V1 start: handoff for a development agent

What a new session needs to start V1's Bridge courier work: where the project stands, what to
build first, what is blocked on the owner, and how work lands. Written 2026-12-29. The task
breakdown, with a checkbox per task, is [`03-v1-bridge-courier.md`](03-v1-bridge-courier.md);
this file orders it and adds what the last sessions learned. This file decides nothing.

## Read first, in this order

1. [`../../CLAUDE.md`](../../CLAUDE.md): how the documents work. The decision log is
   append-only; `PROJECT.md`, `docs/12`, `docs/14` and `docs/15` describe the system as it is
   now and are rewritten in place.
2. [`../../PROJECT.md`](../../PROJECT.md): the vocabulary and the invariants. Hub = device A,
   Bridge = device B, Gauge = device C. `rt` is the broadcast telemetry plane; `ctl` is the
   authenticated, acknowledged, pairwise plane.
3. [`03-v1-bridge-courier.md`](03-v1-bridge-courier.md): V1-B0 to V1-B7.
4. `docs/00-decisions.md` D-096 to D-098 (the V1 envelopes, bootstrap and join proof), D-107
   and D-108 (the V1 Bridge transmits: pairwise `ctl`, and bootstrap frames forwarded
   unchanged), D-109 (`ctl` stays small while RT runs).
5. `docs/14-wire-format.md` § *V1 provisioning bootstrap — frozen*, § *V1 end-to-end
   envelopes — frozen*, § *V1 join proof — frozen*, and the CTL plane sections;
   `docs/16-v1-wireless-provisioning.md`.
6. `reviews/ctl-transport-design.md` (untracked, in the main checkout): a design review of the
   `ctl` transport written for an outside expert. Its findings are fixed; read it to
   understand the transport the Bridge will use.

## Where things stand

- **Branch.** All recent work is on `feat/gaugev2`, at `dec83d9` or later, not yet merged to
  `main` (the owner has not placed Gauge v2 in the rollout). Cut V1 work from the tip of
  `feat/gaugev2`, on a branch named `feat/v1-courier`, so it has D-107 to D-109 and the `ctl`
  fixes. Rebase it onto `main` once `feat/gaugev2` is merged.
- **MVP.** Code-complete on the host. Every remaining MVP step is a hardware run the owner
  deferred (WP1's board run, WP2, WP4 to WP11, the Gauge v2 board test). WP3 is met. Do not
  start any of them.
- **V1 may start before MVP acceptance** (owner, 2026-12-29).
- **The V1 Bridge transmits** (D-107, D-108): on pairwise `ctl` to the Hub and each Gauge, and,
  during wireless provisioning only, class-12 bootstrap frames forwarded unchanged. Never RT,
  never on the broadcast key. It holds no `project_admin_key` and no `device_management_root`.
- **Frozen V1 formats with committed vectors, and no code that reads or writes them:**

  | Class | What | Vector file | Endpoints that must run it |
  |---|---|---|---|
  | 10 | Console↔Hub end-to-end envelopes (roster and runtime control) | `schema/testvectors/admin_envelope_v1.json` | Hub (C++), Console (TypeScript) |
  | 11 | Console↔Gauge management envelope | `schema/testvectors/management_envelope_v1.json` | Gauge (C++), Console (TypeScript) |
  | 12 | Provisioning bootstrap (SRP6a inside OBDuck's frame) | `schema/testvectors/provisioning_bootstrap_v1.json` | Gauge (C++; `esp_srp` is vendored and its SRP section has a host test), Console (TypeScript SRP6a client, transcribed from ESP-IDF's reference client `~/esp/esp-idf-v5.5.5/tools/esp_prov/security/srp6a.py`, as D-096 says) |
  | 16 | Join proof (`JOIN_PROOF`, `JOIN_ACCEPTED`, `PEER_CONFIRMED`) | `schema/testvectors/join_proof_v1.json` | Gauge, Hub and Bridge (C++) |

  The TypeScript pair-root KDF already passes `pair_root_kdf_v1.json`.

## Phase A: build now (host only, no owner decision needed)

Two independent tracks; run them in parallel, each in its own worktree.

### A1. The V1 message code: classes 10, 11, 12 and 16

For each class, write the code that seals, opens, encodes and decodes its messages in every
endpoint the table names, and a runner test that replays every case of its vector file through
that code: the exact bytes, and every refusal with its rule. This is V1-B0's "runners" boxes.

- **Where.** Follow the repository's patterns: a firmware component under
  `lib_firmware/components/` per concern (look at how `crypto`, `pair_keys`, `ctl_dispatch`
  and the class 9 and class 13 runners are laid out), host-built against `link_loopback`; the
  Console's code under `app_console/src/` beside `authority.ts` and the class 9 runner.
- **Keys.** Class 10's keys come from `project_admin_key` by D-044-style HKDF, one for roster
  mutation and one for runtime control, each direction separate; class 11's from the Gauge's
  `device_management_root`; class 16's from the frozen `join_proof(C, verifier)` key. Use the
  existing `crypto` interface; add primitives only if it lacks them.
- **Rules to get right.** Challenges are one-use and bound to the target's `boot_nonce`;
  deadlines and expiries run on the target's monotonic clock within one boot (D-097); the state
  revision is checked after the result cache; a refusal before the envelope opens is a plain
  `CommandResult`, and the Console treats it as an unknown outcome until a sealed answer settles
  it (D-098). `already_applied` is `OK / NONE` with the field set.
- **Class 12's TypeScript SRP client** must pass the vector's SRP section byte for byte.
- **Done when:** every case of the four vector files passes in every endpoint the table names,
  under ASan and UBSan for the C++; each runner was seen failing on injected defects; the V1-B0
  boxes in `03-v1-bridge-courier.md` are ticked.

### A2. The Bridge's radio groundwork (V1-B1's host parts)

- `radio_session`: raise `MAX_CTL_PEERS` to at least 9 (the Hub needs the Bridge plus eight
  Gauges; the Bridge needs the Hub plus eight Gauges), and test a full table, including the
  `ctl` transport's per-peer state (`CtlTransport::forget_peer()` exists) and D-109's open-rate
  limit with nine peers.
- `CONFIG_ESP_WIFI_ESPNOW_MAX_ENCRYPT_NUM` at least 9 in `fw_bridge` and `fw_hub`
  `sdkconfig.defaults`; delete the stale `sdkconfig` files so the change takes effect.
- **The Bridge's build check** (D-107, D-108). Today `tools/ci/build_firmware.sh` fails a
  Bridge image that links any send function. Replace it, in the same change that first gives
  the Bridge a send path, with checks that still mean something: the Bridge image holds no
  `project_admin_key` and links no encoder for a roster or runtime-control envelope; its
  pairwise sends go through `ctl_transport`; its only other send is forwarding a bootstrap
  frame unchanged; and a host test proves the relay forwards ciphertext it cannot open. Until
  the Bridge has a send path, keep the old check.
- **Done when:** the host tests pass with nine peers on both sides, every firmware target
  builds with no warnings, and the V1-B1 boxes that need no board are ticked.

## Phase B: draft for the owner's approval (spec gates)

Each item below changes a wire format, so it ends in a `D-nnn` that **the owner approves**. Draft
the specification text (the `docs/14` or `docs/16` section), the proto changes and the vector
file with its generator and Python self-check, on a branch, and bring the owner a proposal with
a recommendation. Do not write the decision entry or merge the format until the owner agrees.

- **B1. Object-transfer control messages** in `control.proto` with bounds in
  `control.options`: `BeginObjectTransfer`, `GetObjectTransferStatus`, `AbortObjectTransfer`
  and their results; resume by offset; how they sit beside D-074's rule that the
  `ObjectManifest` opens the stream. The `ctl` design review notes that object transfer over
  `ctl` is not yet specified. Bulk transfers run at the D-109 cap while RT runs (about 60
  frames a second) and at the full rate when RT is stopped.
- **B2. Provisioning bundle format 2** (not to be confused with display bundle format 2): the
  Bridge gains its A/B root, one B/C root per Gauge and the peer list with logical addresses;
  the Gauge gains the Bridge's identity, its B/C root and its `device_management_root`; the
  Hub gains the Bridge as a roster member with no command permission, and
  `project_admin_key`. A permissions field. The firmware validator's section rules and the
  Console's builder change together, with vectors.
- **B3. The Bridge's USB courier surface** in `usb.proto`: relay an opaque envelope to a target
  device ID and return its answer, report scan candidates, carry provisioning frames, report
  object-transfer progress; a new authority vector file says which origin may send each type.

## Phase C: after Phase B is approved

V1-B1's firmware: `fw_bridge` starts `epoch_store` and the `NonceSequencer`, loads provisioning
bundle format 2, and adds the Hub and each Gauge as peers with their LMKs; `fw_hub` adds the
Bridge from its roster; `fw_gauge` adds the Bridge as its second peer. Then V1-B2 (command relay)
and V1-B3 (inventory) on the host. The V1-B1 bench run needs the owner and is not part of this
handoff.

## Blocked on the owner: do not decide these

Each has a recommendation already put to the owner. If one is needed for your work, stop and ask.

| Question | Recommendation | Needed by |
|---|---|---|
| Record the three numbers the `ctl` fixes chose: RT counts as running for 250 ms after its last frame; a lost send report is released after 50 ms; the responder counts its closes over 1.5 s | Yes, as one decision | Before WP1's board run |
| A floor for `ctl` on a slow Hub: with RT at 5 Hz, D-109's cap gives about 5 `ctl` frames a second | At least 60 frames a second, whatever the RT rate | Before V1-B2's relayed commands |
| Accept that a request may run twice across a responder reboot, now that a restart is learned from the boot nonce | Accept: commands are idempotent and the boot nonce check bounds it | Before V1-B2 |
| D-097's join-proof gaps: a member's re-join has no defined check; retries have no cadence or bound; the Hub accepts a Gauge before it has the answer; spec hygiene | Check a member's re-join against the Hub's revision and roster entry (transaction only on a first join); back off 1 s doubling to 10 s with jitter; keep the order; state that JOIN bodies travel only on pairwise `ctl`, are never logged, and are compared in constant time | V1-B6 |
| D-098: the Gauge must remember its last applied `transaction_id` across a restart | Store, in one write with the change itself: the transaction ID, the kind of change, its result (with the new revision or hash) and the boot nonce it happened in | V1-B6 |
| `needle_dial`'s numerals in the `blocked` state (docs/18 says no text) | The owner's call; the change that hides them is on branch `gaugev2-held-for-design-review` (its `fine_line` commit is obsolete: D-106 chose the opposite) | Gauge styles, not V1 |
| Merge `feat/gaugev2` into `main` (format 2 replacing step 7b's format 1 within MVP), and push | The owner's call | Rebasing `feat/v1-courier` |

## How work lands

- **One commit per finished piece,** staged by explicit paths only, never `git add -A` or a
  directory: other sessions share this checkout.
- **Commit identity:** `git -c user.email=vazkus@yahoo.com commit`. No Claude or Co-Authored-By
  attribution line (the owner's global instructions).
- **Message:** an imperative summary, prose saying what and why, then a `Gates:` paragraph
  listing what ran.
- **Testing cadence:** per commit, only the gates the change touches. One full `make ci` per
  batch of merges, on the merged tree, before the batch's status commit, never per merge.
- **Each new test is seen failing first,** or on a compiling injected defect. An injected
  defect that does not compile proves nothing. A few defects are enough.
- **Status documents move together, once per batch:** the boxes in `03-v1-bridge-courier.md`,
  `../HANDOVER.md` and `../MVP-PLAN-implementation-notes.md` (newest entry first).
- **Decisions** are the owner's. A decision changes the design only with a new `D-nnn` and a
  rewrite of the current-state documents it touches. The next free number is in
  `../HANDOVER.md` ("The next decision is ..."); another session may append at the same time,
  so check the log's last entry just before appending, and commit the entry alone at once.
- **Agents in worktrees** start behind; fast-forward them to the branch tip first, and merge
  their work by cherry-picking, then rerun the gates in the main checkout.

## Other work in progress: leave it alone

A separate session refines the Gauge's rendering and styles (D-106). Do not edit
`lib_firmware/components/gauge_render/`, `tools/gauge_gen/`, `tools/fonts/`,
`schema/gauge_styles/`, `schema/gauge_catalogue/` or the Console's `display_studio/preview/` and
designer.

## Facts worth not rediscovering

- **Host build and tests:** `cmake -S lib_firmware -B build/host -DCMAKE_BUILD_TYPE=Debug &&
  cmake --build build/host --parallel && ctest --test-dir build/host`. Sanitizers:
  `make host-sanitize`.
- **Firmware:** `. ~/esp/esp-idf-v5.5.5/export.sh && idf.py -C fw_bridge -B build/fw_bridge build`
  (likewise `fw_hub`, `fw_gauge`, and the bench roles in `tools/protocol_bench`). A stale
  `sdkconfig` ignores `sdkconfig.defaults` changes: delete it.
- **`make ci`:** run it with ESP-IDF exported and Node 22 (`source ~/.nvm/nvm.sh && nvm use 22`).
  Do not put `/opt/homebrew/bin` first on `PATH`: its `python3` lacks PyYAML and the schema
  tests fail on it. The Console's `provision_e2e` test needs `cmake` on `PATH`.
- **Worktrees lack untracked dependencies.** Symlink them from the main checkout and never commit
  them. Never symlink `app_console/node_modules`: `make ci`'s `npm ci` empties a linked target, so
  run `npm ci` in the worktree. The others: `build/vendor/nanopb-0.4.9.2` (needed by `tools/gen_nanopb.py`) and, for font or
  generator work, `tools/gauge_gen/node_modules` and `tools/fonts/node_modules`. Delete the
  symlinks before removing the worktree.
- **Generated files** come from their generators only: `tools/gen_nanopb.py`,
  `tools/gen_ts_proto.py`, and each vector class's generator under `tools/vectors/`, all with
  `--check`, which `bash tools/ci/schema_validate.sh` runs.
- **Vectors are written from the documents, not from the code,** and their verdicts by hand.
- **Git LFS** holds the golden images; a fresh worktree may need `git lfs pull`.
- **Shell commands given to the owner** are single lines, never continued with a backslash.

## Reporting back

At the end of each batch, report: the commit hashes, the gate numbers, which boxes in
`03-v1-bridge-courier.md` were ticked, anything that needed an owner decision, and anything in the
documents found to be wrong.
