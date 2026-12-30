# Handover

This file tells a new session where the work stands. It is a status record, not a design
document, and it decides nothing. A decision is a `D-nnn` entry in
[`../docs/00-decisions.md`](../docs/00-decisions.md), together with a rewrite of the current-state
documents it changes. A scope change belongs in [`MVP-PLAN.md`](MVP-PLAN.md).

Date of this record: 2026-12-29. **`main` holds everything and is pushed to `origin`** (owner,
2026-12-29). `main` was fast-forwarded to `feat/gaugev2` (D-110), then to `feat/v1-courier`,
which holds V1's Phase A and D-111 to D-113. `feat/gaugev2` stays checked out in this checkout
because another session works in it, and it is now behind `main`. Fast-forward it to `main`
before committing there (`git merge --ff-only main` with a clean tree), or move to `main`.
`feat/v1-courier` has its worktree at `.claude/worktrees/v1-courier`.

## Start here

1. Read [`../CLAUDE.md`](../CLAUDE.md). It says how the documents work: two kinds, with opposite
   rules. The decision log is append-only. `PROJECT.md`, `docs/12`, `docs/14` and `docs/15`
   always describe the system as it is now.
2. Read [`../PROJECT.md`](../PROJECT.md) for the vocabulary and the 14 invariants. Several are
   safety rules about a device fitted to a moving car.
3. Read [`execution/README.md`](execution/README.md), then
   [`execution/01-ctl-transport.md`](execution/01-ctl-transport.md). These are the task-level
   plan, with a checkbox per task. WP1, the ctl transport, is nearly done. Its plan holds the
   rules the code is built to and a table of what each side does with every frame.
4. Skim [`MVP-PLAN.md`](MVP-PLAN.md) for each step's entry and exit criteria, and
   [`MVP-PLAN-implementation-notes.md`](MVP-PLAN-implementation-notes.md) for what was built, what
   surprised, and what it does not prove. The newest sections sit just above *Cross-cutting
   issues*.
5. Prove the state with `make ci` (see *Prove the state*).
6. **For the Gauge v2 work, read [`execution/04-gauge-v2-handoff.md`](execution/04-gauge-v2-handoff.md)**
   and work on `feat/gaugev2`. It says where the branch stands, how to build, run and flash it,
   what bites, and the remaining steps in order. WP1's board run and the rest of MVP's packages
   are on `main`'s plan, unchanged.

## Where the work stands

**WP1, the ctl transport, is code-complete. What remains is the board run and its record.**

| WP1 section | State | Commit |
|---|---|---|
| §1.1 Decisions D-077, D-078, D-079 | Done | `5016c8c`, `31994e4`, `87565d4` |
| §1.2 Fragment codec, class 13 runner | Done | `c3cb763` |
| §1.3 Stream state machine, 44 adversarial tests | Done | `b60d08f` |
| §1.4 D-080 receive lanes, radio runner, transactional peer install | Done | `4bb6bce`, `8cd86b8` |
| §1.5 ctl dispatcher | Done (agent) | `740b4f3` |
| §1.6 Bench, host side: `ctl` commands, six ctl gates, class 13 on the boards | Done | `be8a7f0` |
| §1.6 Bench, firmware roles: the ctl driver, both roles on the runner, peers, keys, health | Done (agent) | `874fb38`, `a9e0856` |
| §1.7 Board run | Not started. Needs the owner at the bench | |
| §1.8 Record | Not started | |

**Also done this session:**

| Item | State | Commit |
|---|---|---|
| The execution plan, WP1 to WP12 and V1-B0 to V1-B7 | Written | `301499c` |
| A review of the first transport ([`execution/01-ctl-transport-review.md`](execution/01-ctl-transport-review.md)) and the plan revised after it | Done | `035e0b8` |
| WP2's report-tool fixes: stale records, cut keys, split lines | Done (agent) | `76b098a` |
| WP12: `flash_board.py`'s false failure after a verified flash; the simulated source's ranges by unit | Done (agent) | `5c990ac`, `3e6b3cd` |
| Hub USB: live telemetry over USB (D-081), `ExecuteCommand` through `CommandTarget` with RT stop and restart (D-082) | Done (agent) | `4edfdff`, `347d52b` |
| Wire-format class 9, `command_authority_v1.json`: 17 scenarios and 84 requests written from the documents, with a Python check that replays them through its own model (D-083) | Done | `8b0d335`, this batch's last commit |
| Class 9 on the Hub: the runner, the step-5 refusal no longer recorded, and every command payload fuzzed through the Console and a Gauge over USB and a Gauge over the radio | Done (agent) | `f6600d4` |
| The Console's `ExecuteCommand` client: builder, decoder behind the wire guard, boot-nonce tracking, `authority.ts`; class 9 in TypeScript; the response decoder fuzzed | Done (agent) | `4c47af6` |
| D-060's search for key material, run by `make firmware-build`: the bench's real keys in the tree, its history and every image, and the vectors' keys in the product images. None found | Done | `bd5a228` |
| The intermittent `provision_e2e` test: a harness race, now deterministic | Done (agent) | `89b1866` |

**Decisions recorded this session:**

- **D-077:** D-074's fourteen open points, with two refinements to rule 6 found while designing.
- **D-078:** a final message whose last fragment would carry 208 to 210 bytes ends with an empty
  `DATA|CLOSE`.
- **D-079:** after the review. Every response is acknowledged by a bare `CLOSE`. A stream closed
  with a bare `CLOSE` sends it again on any repeated data frame, so the transport never runs a
  request twice. `DATA|CLOSE` carries `COMPLETE` only. ACKs and NACKs coalesce. Echo's rate is
  a token bucket. The PMK check is an observation, not a gate.
- **D-080:** received frames queue by plane. RT and beacons go in latest-wins lanes of 4. ctl
  goes in a FIFO of 16 that RT never displaces.

- **D-081:** `TelemetryEvent.signals` is bounded by one topic, 16.
- **D-082:** one command cache. `ExecuteCommand` goes through `boot_identity::CommandTarget`
  only. docs/17 now states the check order and the codes.
- **D-083:** what a command's answer carries. Over USB, a step-1 refusal is the preamble alone,
  and from step 2 on the preamble and the `CommandResult` agree. The radio's `CommandResult`
  uses docs/17's registries, and docs/14 now has the table. Found while writing class 9.

- **D-084:** step 5's four open points. The Console assigns a Gauge's address from `0x20`. A
  stale group blanks every member. A Gauge joins a Hub whose revision is not lower than its own,
  which reverses docs/14's out-of-sync rule for a higher revision. The Console's `sender_id` is a
  random Console ID in the project file. The code is WP4's.

- **D-085:** a commit whose staged bytes fail verification drops staging. A commit refused
  before they are examined, or a refused chunk, leaves staging as it was.

- **D-086:** the final review's seven answers: replace rotates the broadcast key, a binding is scoped to the Hub's epoch, pre-D-084 bundles refused, the Hub's USB telemetry blanks a stale group, re-homing refused on the device, a MAC entering the roster bumps the revision, duplicate MACs refused.

- **D-087:** a faulted device reports `FAULTED` in Hello and a faulted Hub refuses mutations;
  the Console live view's silence limit scales with the granted rate.

- **D-088:** one Console at a time: a single instance, an exclusive project lock, and an unknown
  pending transaction aborted and replaced without asking.
- **D-089:** installing a layout is step 7b, over USB.

- **D-090 to D-093:** every USB outcome's status and detail, the cache and Hello rules, enums as
  unsigned 32-bit numbers, the zero-allocation gate's wording, and twelve choices recorded.
- **D-094:** the display bundle and its USB object transfer (step 7b).
- **D-095:** in MVP the Console records the log; the Hub's own log waits for its storage.
- **D-096, D-097:** V1-B0. ESP-IDF's SRP6a inside OBDuck's bootstrap frame; the class 10/11
  envelopes and the class 16 join proof. **D-097's join proof was designed by an agent where the
  approved proposal left it open, and the owner has not reviewed it:** a 120-byte HMAC
  `JOIN_PROOF`, a 188-byte `JOIN_ACCEPTED` carrying the broadcast key over the encrypted pairwise
  channel, a Bridge confirmation, ctl type 10, and a boot nonce for the Bridge. Nothing in MVP
  depends on it.
- **D-098:** two V1 envelope answers. Already applied is `OK / NONE` with an `already_applied`
  field; a plain refusal before an envelope opens is an unknown outcome until a sealed answer
  settles it. It also corrects D-096: the salt defect has not been reported upstream, and no
  TypeScript SRP client exists yet.
- **D-099:** staging is dropped only when its bytes were judged: a staging read after the SHA-256
  matched (docs/17 K12) and a provisioning commit with nothing to hash with (K7) keep it.

- **D-100 (2026-12-27):** display bundle format 2. Gauge styles are compiled from
  `schema/gauge_styles/<style_id>/style.json`. There are nine widget kinds, and channels with a
  per-channel gain and offset bound to a required `source_unit`. Format 2 replaces format 1, and
  the Gauge displays are two round 466 × 466 panels, 1.43 and 1.75 inch. It is still a
  **candidate**, not frozen. Its proto, vector class 17, firmware and Console exist on
  `feat/gaugev2` only: `main`'s Gauges run format 1, and a `feat/gaugev2` build runs format 2
  only. Its rollout placement is open in `MVP-PLAN.md`. The design agent's style spec, catalogue and the developer's replies are
  untracked in `research_notes/gauge-*.md`. GV0 imported the seven styles, the catalogue and the
  generator, with the golden PNGs in Git LFS (owner's choice). A clone needs `git lfs install`.
  The work is planned in [`execution/04-gauge-v2.md`](execution/04-gauge-v2.md), GV0 to GV11,
  on the branch `feat/gaugev2`. **To continue it, read
  [`execution/04-gauge-v2-handoff.md`](execution/04-gauge-v2-handoff.md)**: GV0 to GV6 and GV8
  are done. GV7's board half remains; GV9 draws every style in its own font, with two image
  fixes held for the design agent; GV11 waits only for the rollout placement and the merge to
  `main`. GV10, the 1.75 inch board, is deferred (owner, 2026-12-29).
- **D-101 (2026-12-28):** Gauge brightness. A project holds one level, unset or 20 to 100 %,
  and the Console writes it into every format 2 bundle as `brightness_percent`; unset keeps the
  built-in 63 %, and 1 to 19 or above 100 is refused as `BRIGHTNESS_INVALID`. A light-face view
  gets 60 % of the level. Built end to end; a Gauge outside the open project gets it unset.
- **D-102 (2026-12-28):** the Gauge's value fonts are TrueType subsets drawn by Tiny TTF, with
  raw bitmaps kept as a build option. Text is placed and repainted by its glyphs' ink. The five
  Reserved Font Name faces are kept, never presented under their reserved name. Built; not yet
  run on a board.
- **D-103 (2026-12-29):** the Console's designer gives a layout one style and one palette, for
  every gauge on every screen. The bundle format is unchanged.
- **D-104 (2026-12-29):** the Gauge's settings mode. A long press opens it; one option a page
  (Reset peaks, Device info, Exit), paged by vertical swipes, acted on by a tap; it closes on a
  long press, on Exit or after 10 s. Built; not yet run on a board.
- **D-105 (2026-12-29):** display bundle format 2 is frozen, changing only by addition; format 1
  is retired everywhere. Format 2's messages keep their `V2` names.
- **D-106 (2026-12-29):** OBDuck owns the Gauge styles: `tools/gauge_gen/gen.py` is their source,
  not the designer's renders. One size rule for small features (ticks and segments at least 4 px,
  gaps at least 3 px, counts from the length available), with the owner's other review choices
  (GV9b in `execution/04-gauge-v2.md`). Built and merged (`6074e1e` to `1655297`); not yet seen
  on the glass.
- **D-107 (2026-12-29):** the V1 Bridge transmits, on pairwise `ctl` only, as relay and courier;
  it holds no authority key. The receive-only build check stays until V1-B1.
- **D-108 (2026-12-29):** corrects D-107: the V1 Bridge also forwards class-12 bootstrap frames,
  unchanged, during wireless provisioning, as docs/14 already specifies.
- **D-109 (2026-12-29):** `ctl` stays small while RT runs: one `ctl` frame per RT frame
  sustained, a deadline from the request, restarts recognised by boot nonce, one frame in flight.
- **D-110 (2026-12-29):** display bundle format 2 and the Gauge styles are MVP scope (step 7b), and
  `feat/gaugev2` merged into `main` by fast-forward. Every Gauge is reflashed from `main` and its
  layout reinstalled.
- **D-111 (2026-12-29):** the Console's ChaCha20-Poly1305 is `@noble/ciphers` 2.5.0 behind
  `aead.ts`, because Electron's BoringSSL has none. `npm run verify:host` runs RFC 8439's known
  answer inside Electron.
- **D-112 (2026-12-29):** A answers `GetLogStatus` at runtime step 4, beside `GetStatus`, with
  the current boot nonce, never deadline-checked or recorded. Class 10 gains the scenario
  `get_log_status_is_a_read`, by addition.
- **D-113 (2026-12-29):** a sealed answer settles only the request it echoes: challenge and
  transaction, or request ID.

The log was appended in the order written: D-095, D-094, D-096, D-097, then D-090 to D-093, then
D-098, D-099, D-100, D-101, D-102, D-103, D-104, D-105, D-106, D-107, D-108, D-109, D-110, D-111,
D-112, D-113.

**The next decision is D-114.**

## In flight

The Console restructure is merged, all three steps: an app bar of tabs only, a status bar of
OBDuck device badges, collapsible device rows, one Display Studio toolbar, the screens side by
side, Look and then Gauge types or Custom on the left, the States strip, the Issues panel, and
Properties without the look. So is the Install dialog. Nothing of this session's is in flight.
V1 Phase A and D-111 to D-113 are on `main`, and nothing of them is in flight. Phase B is next.
Another session has also committed to `feat/gaugev2` in this checkout, including D-101, so stage
by explicit paths only.

`/Users/vazkus/workspace/esp-obd2-ecosystem-r5`, on `r5-parallel`, is an older worktree that is
not this work's; leave it.

**Merging an agent's branch:**

1. Read its log and diff.
2. `git cherry-pick` its commits onto the branch it works for: `feat/gaugev2` for Gauge v2, and
   `main` otherwise. The usual conflicts are in `lib_firmware/CMakeLists.txt` and
   `tools/ci/idf_compile_check/main/CMakeLists.txt`, where several components add a line at the
   same place; keep every line. On `feat/gaugev2` they are in the Console's shared test files.
3. Rerun its gates in this checkout. Run `npm ci` first if `app_console/package.json` changed.
   Run `make ci` once per batch.
4. Tick the plan's boxes and update this file and the notes.
5. Remove the worktree and delete its branch.

## Prove the state before you trust this file

```bash
. /Users/vazkus/esp/esp-idf-v5.5.5/export.sh && nvm use 22 && make ci
```

Expected at this record's commit, all passing with no compiler warnings and no skipped check:

| Gate | Result |
|---|---|
| Host C++ tests | 66 programs, and the same 66 under ASan and UBSan (`make host-sanitize`) |
| Schema and tool tests | 394, all committed (2026-12-25). `gen_schema` prints D-084's warning for `polled_obd`'s mixed ages, by design |
| Console tests | 1820 |
| Firmware | `fw_hub`, `fw_gauge`, `fw_bridge`, both protocol-bench roles and `tools/ci/idf_compile_check`, for esp32s3 on ESP-IDF 5.5.5, then the key-material search: `No key material found` |

**On `feat/gaugev2`** (2026-12-28, at `efed0fc`): `make ci` passes.

| Gate | Result |
|---|---|
| Host C++ tests | 71 programs, and the same 71 under ASan and UBSan. `gauge_render_golden` is 103 of 107, with 4 listed failures |
| Schema and tool tests | 442 |
| Console tests | 2,259 in 77 files |
| Firmware | Every target, then `No key material found` |

**On `main` with V1 Phase A and D-111 to D-113** (2026-12-29, `make ci` on `934374d`): passes, with no
compiler warnings.

| Gate | Result |
|---|---|
| Host C++ tests | 89 programs, and the same 89 under ASan and UBSan |
| Schema and tool tests | 453, 5 font checks skipped as below |
| Console tests | 2,862 in 84 files |
| Firmware | Every target with no compiler warnings, the Bridge's no-send check, then `No key material found` |

One step skips, loudly: `gen_gauge_fonts.py --check` does not reconvert the fonts under ESP-IDF's
Python, which has no fontTools. It still compares them with their manifest and `style.json`. The
system Python reconverts them, and they are identical.

A claim of "no warnings" needs a build from an empty `build/`: an incremental build once hid one.
The clean-clone procedure that closed G1, including fetching the nanopb generator so nothing is
skipped, is in the notes under *Gate G1, closed by a clean-clone run*.

## The bench

| Board | MAC | Runs | State |
|---|---|---|---|
| Hub: ESP32-S3-MINI Nano S3-N16R8 with an SN65HVD230 breakout | `44:bd:8d:7c:2e:04` | `fw_hub` from `ec64e6d` | Provisioned at revision 3. Streams simulated RT on channel 6 and over USB. No TX gate; CTX is held high by firmware only |
| Gauge: Waveshare ESP32-S3-Touch-AMOLED-1.43, CO5300 panel | `28:84:85:b0:8a:e4` | `fw_gauge` from **`feat/gaugev2`** at `1bef03b` (2026-12-28): display bundle format 2 only, with resized display partitions | Provisioned as `gauge-1` at revision 3, logical address 0x20. It refuses its old format 1 layout and shows the built-in layout with the notice, until a format 2 layout is installed |
| Bridge: a second Nano | `44:bd:8d:7a:a0:e0` | `fw_bridge` from `ec64e6d` | Provisioned as `bridge-1` at revision 2, before D-084. A Bridge's bundle carries address 0, which an old bundle reads as, so it boots provisioned and relays the revision-3 Hub |

**Flashed on 2026-12-26** with `tools/flash_board.py`, its first live run since its fix: both
boards flashed by MAC with no buttons. Both then booted **faulted**. Their revision-2 bundles
predate D-084's logical addresses, which the boot check has required since `443ab6b`. The
current tool upgraded the bench project to format 2 (gauge-1 gets 0x20, and the revision moves to
3), and `provision` brought both back. Any unit provisioned before 2026-12-24 needs the same.
The pre-upgrade project is kept in `~/.obduck/bench.backup-2026-12-26-pre-d084`.

**The Gauge renders the Hub's RT over the radio** (2026-12-26, product build `b746470`, seen by
the owner): BOUND, Hub VERIFIED at revision 3, one join install, ctl get_status answered. It
needed `b746470`: in the product build the radio never started, because Wi-Fi's static RX
buffers took the internal RAM the USB driver also needs. With the main stack cut to 10 KB
(`070e75c`), internal RAM after the radio is 24.4 KB in the diagnostics build and about 16 KB in
the product build. The status line reports the main stack's headroom (about 5 KB, warning under
2 KB) and LVGL's pool: 15.6 KB peak of 64 KB with the built-in layout (40 KB since `26bfba7`, in
step 7b below). Held in reserve: shrinking
that pool once an 8-widget layout has been measured on the board (about 24 KB), and Wi-Fi's
optional IRAM code (10 to 20 KB). Measure any feature that takes internal RAM on the board.

**Step 4b's board check passed** (2026-12-26): with `provision_cli watch` on the Bridge at 20 Hz,
the owner unplugged the Hub twice. Each time the two passive groups went STALE after about 200 ms
and every group by about 500 ms (to the 50 ms sampling), no stale value was shown, and fresh
values resumed with the Hub's restarted clock. The Gauge showed its single NO DATA label and
recovered. The Hub simulator's 10 s hold of one group every 30 s also showed STALE as it should.

**Step 7b on the boards** (2026-12-27): the Console, with the bench project migrated into the OS
store, compiled and installed a six-widget Display Studio layout on gauge-1; the Gauge boots it
(`boot outcome 2, showing the installed layout`). With it, LVGL's pool peaked at 17.0 KB, so
`26bfba7` sized the pool to 40 KB; internal RAM after the radio is now 48.9 KB in the diagnostics
build. **Frame time with six widgets is 14.6 ms average and 18 to 20 ms worst, against the 20 ms
period**: eight dials will likely overrun, which the dial styling work (colours and sizes, which
the owner wants improved) must take into account. The bench project is now `os-protected`:
`provision_cli` refuses it; `~/.obduck/bench.backup-2026-12-26-rev3` is the last headless copy.

**Gauge v2 on the Gauge** (2026-12-28, `feat/gaugev2`):
- **The font spike ran** (`tools/fonts/spike`). 4 bpp RLE took 22.6 ms to draw a 140 px value, so
  the fonts are now raw 4 bpp.
- **The panel link carries 18.6 MB/s,** but each flush wait cost one 10 ms tick, because esp_lcd's
  SPI IO ignores the callback's return value. `fw_gauge` now yields from the transfer-done
  interrupt (`2b0abb9`), and a full-screen frame fell from about 100 ms to 29 ms on the spike.
- **Not yet measured:** the product build's frame time, stack and pool with a format 2 layout.
  That waits for the owner to install one with the Console.

`gv6-font-spike.md` and the notes have the numbers. To put a Gauge back on `main`'s firmware,
flash `main`'s `fw_gauge` and reinstall a format 1 layout. `main`'s display partitions are
smaller, but they start at the same offsets.

Not yet observed: Console recording against the Hub, the Hub on its own power. The touch controller misses an I2C read about every
4 s (`FT5x06: I2C read error`) while still responding.

The bench project is in `~/.obduck/bench`, outside the repository; its keys are in a 0600 file
there. The repository's remote is `github.com/vazk/OBDuck`; the bench project and its keys
exist only on this laptop. Two Waveshare Gauges are on hand; only one has run.

## What is left, in order

The task breakdown is in [`execution/`](execution/README.md). Each package's boxes say what is done.

**Gauge v2** (D-100) runs alongside, on `feat/gaugev2`. Its remaining steps are in
[`execution/04-gauge-v2-handoff.md`](execution/04-gauge-v2-handoff.md): GV7's board half (needs
the owner), two image fixes held for the design agent, and GV11's merge to `main`. GV10 is
deferred. Where it falls in the rollout is an open row in `MVP-PLAN.md`. The list below is
`main`'s.

1. **WP1 §1.7, the board run.** It needs the owner:
   - put the Gauge back on USB;
   - confirm which board is on which port.

   Then flash role A to the Hub's Nano and role B to the Gauge by MAC with `tools/flash_board.py`.

   **First, check the boot record:** `heap_free` and `radio=`. The bench images leave about 90 KB
   of internal RAM, and whether Wi-Fi's heap fits shows only on a board. Wait for both `peer`
   records. Role B learns A's MAC from A's ProjectBeacon, and A learns B's from B's
   once-a-second hello, an empty RT frame on topic `0xF1`.

   **Then run, all from role B:**
   - vector classes 1 to 8 and 13 on both boards;
   - `ctl status` on a clean link;
   - `ctl echo` at 0, 64, 200, 211, 212, 600 and 1024 bytes;
   - `ctl mutate`;
   - `ctl drop`;
   - `ctl lmk bad`, `ctl unpeer` and `ctl pmk bad`, each followed by `good`.

   `ctl status` and `ctl mutate` draw `UNSUPPORTED` if run on A. Echo also has to run from role A
   for the "both ways" gate. A receiver-only `unpeer` needs a capture of its own; the
   bench README says why.

   Capture both boards on a timetable, as step 4 was run, and report every gate as PASS, FAIL
   or NOT MEASURED. Record what a different PMK does as a new `D-nnn` (D-079 rule 7). Flash
   `fw_hub` back to the Hub afterwards.
2. **WP1 §1.8:**
   - record the costs: RAM per stream slot (about 2.2 KB) and per pool, code size, latency, send
     failures, heap, lane drops;
   - tick the boxes;
   - update `MVP-PLAN.md` step 4's status.
3. **WP2, close step 4:**
   - a one-hour 60 Hz run, which needs nobody at the bench;
   - D-092 worded the zero-allocation gate; the existing bench data meets its heap-trace half,
     and the one-hour run is what its no-fall half needs;
   - a `D-nnn` recording step 4's measurements, which is R4's remaining half.
4. **WP3, close step 4b: done on the boards** (2026-12-26; see *The bench*). Every group was
   STALE by about 500 ms, to the 50 ms sampling.
5. **WP4, step 5, the Hub's RT on the Gauges.** The host half is built (D-084; `48b7668` to
   `e256cfa`): the Gauge joins and renders RT, the receive path is shared with the Bridge, the
   Hub loads its roster, both radios run on the runner, nine encrypted peers. What is left needs
   the boards: reflash a Gauge from bench role B to `fw_gauge`, bring up the second Gauge,
   provision a fresh bench project, then live values, the dictionary hash, a held group blank,
   Hub off → no data within 500 ms, and RT stopped and restarted. **First check the Gauge's
   internal RAM at boot:** about 86 KB is left after the static image, and the display's DMA
   buffers take 74.5 KB.
6. **WP5, step 2 at the car:** a capture
   (`python -m can.logger -i slcan -c <port> -b 500000 -f ~/obduck-captures/sti-1.asc`, with the
   Hub's diagnostics build), the STI profile, the replay fixture, real signals on the Hub. Step 5's
   exit needs these. Never commit captures.

   **First, the Accessport sniff** (notes, *A sniffing session recorder and a tester
   classifier*): `python3 tools/sniff_session.py --out ~/obduck-captures/ap-session-1` with the
   Hub tapped on the bus beside the Accessport, then `python3 tools/classify_tester.py` on the
   directory. It says whether the Accessport speaks SSM over CAN, OBD-II or K-line, which
   decides the emulator's shape and whether `ssm_address` joins `obd_pid` in the profile.
7. **WP6 to WP11:** step 1's transmit half (blocked on parts), step 9 in the car (needs a third
   Gauge), and the board runs of steps 6, 7, 7b (layouts, D-089 and D-094) and 8 (Console
   recording, D-095), all built on the host.

   **G2 is met on the host** (2026-12-23). Every case of docs/17's G2 list runs in both
   endpoints. The shared exchange corpus `usb_exchanges_v1.json` is run by
   `provisioning/test/usb_exchange_vector_test.cpp` and by the Console's `usb_exchanges` suites.
   Every G2 payload is fuzzed on both sides, and item 7 is proven on `ctl_dispatch`. D-090 then
   fixed every provisioning outcome and the corpus pins each one, D-088 settled another Console's
   pending transaction, and the Console now honours the advertised chunk size. Still open: after a
   timeout in a live-view call, the session can send nothing more on that connection.

   **Steps 6 and 7's Console is built on the host** (`a8a09e2`, `6c1a5db`): the renderer's three
   tabs, the wizard, the live view and a Hub command pane, all over the typed IPC. Neither has run
   against boards. Open points from building them:
   - `ExecuteCommandResponse` carries no `LogStatus`, `StartLog` returns no session identity, and
     `AddLogMarker` has no marker identity, though D-064 promises the last two. The Hub's own log
     needs all three when it gains storage (D-095); until then the log commands are `UNSUPPORTED`;
   - commands carry the project's current revision, so adding a Gauge record blocks Hub commands
     until the Hub is provisioned again. The window explains this;
   - `in_provisioned_hub_roster` is worked out from the Hub's provisioned revision and roster
     fingerprint, because the project file keeps no list of the Hub's roster;
   - a replaced Gauge's old unit needs its factory-reset gesture, which nothing tells the operator;
   - `npm ci` reports 15 audit findings in the existing lockfile.
8. **WP12, remaining small items:**
   - the Gauge's touch controller fails an I2C read about every 4 s; the FT5x06 driver's
     tuning-register writes at init are the first suspect;
   - pixel shift is seen in the log, not yet watched on the panel;
   - `provision_e2e`'s other ordering, where the commit's reply arrives before the restart,
     still rests on the simulator's 150 ms settle timer. To remove it, the simulator would
     restart once the host closes the port, or after a time limit;
   - record the choices built without a `D-nnn` (the open decisions below);
   - a git remote.

**To order:** an SN74LVC1G32 OR gate, a reference USB-CAN adapter (a CANable or PEAK PCAN-USB), a
microSD breakout, a third Gauge, and a logic analyser.

**V1:** the Bridge courier is planned in
[`execution/03-v1-bridge-courier.md`](execution/03-v1-bridge-courier.md). Since 2026-12-29 it may
start before MVP acceptance (owner). **To start it, read
[`execution/05-v1-handoff.md`](execution/05-v1-handoff.md).** WP2, WP4 to WP11 are deferred (owner, 2026-12-29), WP1's
board run waits for a bench session, and WP3 is met: the Hub on its own power works.
**Phase A is done** and on `main` (2026-12-29): V1-B0's four runner boxes and V1-B1's first two
are ticked. D-111 to D-113 settled the three questions it raised that block V1-B2 and V1-B4.
Next is Phase B: B1 (object transfer), B2 (provisioning bundle format 2) and B3 (the Bridge's
USB courier surface). Each is drafted for the owner's approval, never merged as a decision
without it. Before Phase C, the questions in the handoff's *Blocked on the owner* table that
block V1-B2 still need answers.

## Open decisions that block later work

Each needs a `D-nnn` and a rewrite of the affected current-state document, both halves. D-089 to
D-093 and D-098 settled the rest of what this table used to list: the layout step, the
zero-allocation wording, the enum rule, both corpus contradictions, the choices built without a
decision, and the two V1 envelope answers.

| Question | Blocks | Recommendation or note |
|---|---|---|
| What a different ESP-NOW PMK does | Nothing; recorded after §1.7 | D-079 made it an observation |
| D-097's join proof, before V1-B6 builds it: check 7 (transaction and revision) is undefined for an active member and for a Hub connected last, since `RosterEntry` carries neither; C's retries from `LINK_REPAIR` have no cadence or bound (invariant 13); A promotes C before C accepts; the spec should say a JOIN body never travels outside pairwise ctl and is never logged, with a constant-time tag compare | V1-B6 | Raised by the batch review; D-097 is otherwise safe as specified |
| The class-12 origin in docs/17's authority model, and the PAKE lockout delay | V1-B6 | Unspecified. docs/14 defers the delay to docs/16, which sets none, so the Gauge's bootstrap leaves it unbuilt. The agent suggests 60 s |
| **Smaller spec gaps found by the Phase A runners**, none decided in code. Class 10/11: an expired pending record at steps 7 and 8; step 8's "aborted and replaced" against the vector; a pending record "persisted" but deleted at boot; no answer for a failed install; no rule for a target without a boot identity. Class 12: the AAD of fragments that differ in `minor`; fragments from two MACs interleaving. Class 16: the Gauge ignores `version`. Vector gaps: rules 4 and 5's order in class 16; class 11 never challenges after a reboot; header overrides and inner plaintexts not recorded | Before each format's endpoint is wired (Phase C, V1-B6) | Each, with a recommendation, is in the notes' *V1 Phase A* entry |
| **Stream slots with nine peers.** Four slots and a BUSY with no turn left some of nine continuously asking peers unanswered for 4 s; a request every 100 ms from each was served | V1-B1's bench run | Owner, 2026-12-29: settle the slot count and any fairness rule at that run, with the bench's real traffic |
| **One result cache or two.** If USB `ExecuteCommand` and the runtime envelope share `CommandTarget`, their records differ (USB stores a fingerprint); `HubAdmin` owns its own for now | V1-B2 | Owner, 2026-12-29: decide when Phase C wires `HubAdmin` into `fw_hub` |
| Not yet proven on a hosted runner: the workflow's schema job now installs Node, the Console's packages and protoc 29.0, so its ts-proto check and strict-mode tsc tests should run there instead of skipping | Nothing | Check the next hosted run's log for SKIPPED |
| A crash while holding `console.lock.reclaim` leaves it for good; recovery is by hand, as the Console's message now says (`f5c721b`). Cloned VMs that share a machine ID can both hold a project on a shared drive (documented in the README) | Nothing | — |
| D-098's management resend assumes the Gauge keeps its last applied `transaction_id` across a restart; docs/14 and docs/16 never say so, and without it a resend after a restart gets a sealed conflict, not `already_applied` | V1-B6 | Raised by the fix-round review |
| V1 flash encryption breaks the staging store's progress bitmap and unaligned writes | V1 | The staging format changes with flash encryption |

Open on evidence, not decision: the STI signal set (step 2), the ESP-NOW channel (step 9), and the
Gauge power design (step 9). The Hub's own log storage waits until the Hub has storage (D-095).

## What no test proves

- **Layouts (step 7b):** a format 1 layout installed and booted on gauge-1 (2026-12-27), and a
  `feat/gaugev2` build refusing it showed the built-in layout with its notice (2026-12-28).
  IdentifyGauge, and a boot fallback from a damaged bundle, have run on the host only.
- **Gauge v2 (D-100)** has run on the host only, apart from the font spike and the panel link
  fix. No format 2 layout has been installed on a Gauge. The renderer's frame time, stack and
  pool with one, its warnings, states and swipes on the panel, and its match with the golden
  images on glass are all unmeasured. Six of the seven styles draw only as fill arcs. The
  light-face brightness cap is computed but never sent to the panel.
- **Console recording (step 8)** has never run against a Hub.
- **SRP6a** has never run on an S3 (V1-B0's bench measurement).
- **V1 classes 10, 11, 12 and 16** run every vector case on the host, on `feat/v1-courier`: the C++
  runners for all four under ASan and UBSan, and the TypeScript runners for 10, 11 and 12. None
  is wired into a `fw_*` app, and none has run on a board. The class runners run under Node.
  Inside Electron only RFC 8439's known answer has run (`npm run verify:host`), on the same
  `aead.ts`. The pending roster record, the Gauge's last `transaction_id` and the runtime result
  cache are RAM models.

Read this before reporting anything as working.

- **The ctl stack has run on a board only in its smallest use.** `fw_hub` and `fw_gauge` have
  carried the runner, the transport, the dispatcher and the LMK peer install since `e256cfa`, and
  a Gauge's join and ctl GetStatus ran between the boards on 2026-12-26: one short exchange a
  boot. Multi-fragment streams, the window, retransmission, deadlines, D-080's lanes under load
  and the echo gates have run on the host only (`link_loopback`, ASan and UBSan, injected
  defects); WP1's board run is what measures them. `link_espnow`'s lanes, critical sections and
  task-notification wakeups have no test at all. A design review of the transport for an outside
  expert is in `reviews/ctl-transport-design.md` (untracked), with its open findings.
- **WP4's radio path** has run on the host only: the Gauge's join, its RAM with Wi-Fi up, nine
  native LMK peers, and the Hub's roster over the air are unproven.
- **A migrated project** cannot be opened by `provision_cli`, because plain Node has no OS
  store. Keep the bench project at `~/.obduck/bench` headless while the CLI drives it.
- **Class 9** runs on the host only.
- **The final review's fix round** (D-086): see the notes for what each fix proves. The built
  images' sdkconfig is checked from the generated headers (the Hub's 9 encrypted peers, the
  Gauge's Wi-Fi in PSRAM) and guarded at compile time, but no flashed image has been read back.
  The Console has not run against real devices.
- **The bench's ctl roles** are host-tested against a model of ESP-NOW's native peer table, not
  against ESP-NOW. On a board, nothing has yet shown the runner's wakeups, `set_pmk()`, the
  window of 4 against the driver's queue, the runner's stack, or the heap left for Wi-Fi.
- **The fixes proven against fakes only:**
  - the bench report tool was proven against a fake board;
  - `flash_board.py`'s verified-then-reset fix was proven against a fake esptool;
  - the bench's ctl gates were proven against synthetic records.
- **CAN** has been received only with the ignition on and the engine off. It was never
  cross-checked against a second adapter and never recorded. The Hub cannot transmit, but only
  because the firmware says so: invariant 5's hardware gate is not fitted, and CTX between reset
  and `app_main` is unmeasured.
- **The Gauge** has run on one board, a CO5300. The SH8601 path has never run. Its ID read returns
  0xFF, which an undriven line also reads, so the picture is the only evidence. Invariant 1 was
  seen on the board only in the log, before the display was on.
- **The radio** has run on a bench, not in a car. Live-data loss on the bench's channel 6 was about
  6 %, with bursts of at most 5 frames. Native LMK peers and the PMK have never run.
- **The Bridge** has shown one Hub's simulated data. Whether its Wi-Fi station ever transmits on
  its own is unmeasured; only a sniffer would show that. Its firmware contains no send function,
  which the build checks.
- **Provisioning** has run once per board. Not observed: a power cut during a real flash write,
  staging resumed across a real reboot, and CAN staying quiet during provisioning, which ran with
  no bus attached.
- **Stored keys.** The Hub and the Gauge use their stored keys for the radio on the host since
  WP4; never yet over the air.
- **The key search** knows only the keys on the laptop that runs it: the Console's secrets files
  under `~/.obduck`. A clean clone has none, so there it checks for PEM keys and the vectors'
  keys only. It skips test-vector keys whose bytes step by a constant, such as all `0xFF`,
  because erased flash holds them. It exempts the protocol bench from the vector-key search
  because the bench carries the vectors as test data.
- **CI.** No hosted CI has run. The Electron Console's own UI has not driven a board; the
  command-line tool has.

## Where to look first in a code review

Places where a test can pass while the code is wrong.

1. **`ctl_transport.cpp`'s `finish()`** frees the slot before the completion handler runs, so a
   handler can open the next request at once. That is safe only because opening a request touches
   the outgoing buffer and never the incoming one, where the response lives.
2. **`ctl_transport.cpp` measures the closed-stream memory as `now_us - closed_at_us`, unsigned.**
   It needs a clock that only moves forward. The runner passes its own cycle time to `on_frame()`,
   never a frame's arrival time, for this reason.
3. **`CtlTransport` sends only from `poll()`.** A call to `service()` added anywhere else breaks
   RT-first ordering (invariant 4), and no type error says so. `nothing_is_sent_outside_poll`
   guards it.
4. **`ctl_dispatch` decides permission before the request ID and nonce,** and names only two
   commands as reads. Moving a check earlier, or adding a command to that list, lets a radio
   mutation reach `CommandTarget`. A 15-byte `sender_id` decodes zero-filled; the explicit length
   check is what stops it matching a peer whose ID ends in `0x00`.
5. **`radio_runner::install_peer()`** removes the native peer again when the session refuses at
   the end. The test reaches that path only by a fake that installs a competing peer in between.
6. **D-078's short fragment is checked in two places.** The frame check allows 208 to 210 bytes at
   `frag_total − 2`. The stream refuses it unless an empty `DATA|CLOSE` follows. Loosening the
   first without the second accepts lengths that have two encodings.
7. **`crypto_mbedtls.cpp`** calls `std::abort()` when an mbedTLS call fails, because three
   interface functions return `void`. It runs `aead_open()` in two passes, because mbedTLS
   overwrites the buffer on a failed tag; on the board, open costs about twice seal.
8. **`fw_gauge/main/gauge_main.cpp`** reads the pin sign-off through `const volatile bool`. As an
   ordinary constant, the optimiser deletes the display path and the build still passes without
   LVGL.
9. **`gauge_lvgl.cpp`:** setting any style invalidates the whole object.
   `set_indicator_opa()` and `apply_palette()` guard against that.
10. **`wire_guard.ts`** adds what ts-proto leaves out. Deleting a call to it is not a type error,
    and the Console then accepts messages the firmware rejects.
11. **`tools/flash_board.py`** matches a board's bootloader by MAC; a Gauge must never receive the
    Hub's image. It now excuses a failing watchdog reset only after every image's hash was
    verified and `Leaving...` was printed.
12. **A string's `max_size` in `schema/*.options`** is the character budget plus one, for nanopb's
    terminator.

## Two ESP-IDF defects to report to Espressif

The V1-B0 spike found these in ESP-IDF v5.5.5. OBDuck's design avoids both. The owner files them.

1. **protocomm SRP6a: a 15-byte salt about 1 time in 256.** `_esp_srp_gen_salt_verifier()` in
   `components/protocomm/src/crypto/srp6a/esp_srp.c` draws the salt into an MPI and serialises it
   at its minimal length (line 330), but records `len_s = salt_len` (line 336). When the first
   byte is 0x00, the salt is 15 bytes and the verifier is computed over them. Callers that copy
   `salt_len` bytes (lines 472 and 653) read one byte past the heap block, and a correct password
   then fails. Fix: write the salt with `mbedtls_mpi_write_binary` at `salt_len`. Also,
   `calculate_x()` logs the passphrase at debug level (line 183).
2. **protocomm security 2: a misaligned access to the AES-GCM IV counter.** `session_t.iv`, a
   `uint8_t[12]` after a `uint16_t`, is cast to `aes_gcm_iv_t` in `security2.c` (lines 80, 274, 485
   and 535), so `iv->counter` is a misaligned `uint32_t` access; UBSan reports it. Fix: read and
   write the counter with `memcpy`.

## Recovering a unit held by another project or record

MVP firmware has no factory-reset gesture. A provisioned or faulted unit refuses another
project's bundle (D-086, D-087), and a Nano moved between roles keeps its old ID. To free it,
erase only its provisioning partitions, then provision it as new:

```bash
python -m esptool --port <port> erase_region <prov_a offset> <prov_a size>
```

Do the same for `prov_b` and `prov_stage`. The offsets and sizes are in that app's
`partitions.csv`. **Never erase all of flash, and never `nvs`.** NVS holds the radio epoch, and a
device reprovisioned into the same project with its epoch restarted repeats nonces under the same
group key (D-045).

## Environment traps

1. **ESP-IDF's `export.sh`** holds for the current shell only. `idf.py: command not found` means an
   unsourced shell.
2. **Two ESP-IDF checkouts exist.** `~/esp/esp-idf-v5.5.5` is the pinned one; `~/esp/esp-idf` is
   6.0.1, where `crypto` does not compile. A `build/` directory configured under one fails under
   the other.
3. **A stale `sdkconfig`** silently ignores changes to `sdkconfig.defaults`: delete it.
4. **Node defaults to 20** in a new shell: `nvm use 22`. `versions.json` pins 22.23.2, but this
   laptop has 22.23.3, which meets D-058's 22.12 floor; `nvm use 22.23.2` fails here.
5. **The `.gitignore` rule `secrets/`** hides a directory of that name at any depth.
6. **A bare `python`** may be a system interpreter without esptool; use the one ESP-IDF exports.
   On these boards esptool's RTS reset after writing lands back in the bootloader. The watchdog
   reset does not, which is why `flash_board.py` uses it.
7. **The S3's built-in USB port.** Opening it with DTR and RTS low resets the chip; pyserial's
   defaults do not. The port holds output while nobody reads it. `bench.py capture` therefore
   drains it and waits for its own `mark` echo. `--reset` types `reboot` after the marker instead
   of toggling DTR and RTS, so a hung app needs resetting by hand.
8. **Commit history was rewritten on 2026-12-23** for every commit from D-074's on. Hashes quoted
   before `7c31c14` in old transcripts do not exist; the documents were corrected. **It was
   rewritten again on 2026-12-29**, from `14b3c33` on, before the first push of that work, to drop
   nine `Co-Authored-By: Claude` lines. Trees, authors and dates are unchanged. Hashes quoted
   in commit messages and in the documents were mapped to the new commits. Hashes from those
   days in old transcripts, and in the local branch `gaugev2-held-for-design-review`, are the old
   ones.
9. **A stale object file after restoring a source.** Restoring a file and rebuilding within the
   same second can reuse a stale object. When injecting and removing a defect, `sleep 1; touch` the
   file before the rebuild.
10. **Agent worktrees.** They live under `.claude/worktrees/` and show as locked while an agent
    runs. On 2026-12-23 every agent's worktree started at `7c31c14`, an old commit, not at
    `main`, and each had to fast-forward before starting. Name the commit to start from in the
    brief, and tell the agent to fast-forward to it. Merging may still need a rebase or a
    cherry-pick with conflicts.
    Agents also share the session's scratchpad: give each its own subfolder in the brief, since
    on 2026-12-29 one agent's injection script replaced another's of the same name.
    **Never symlink `app_console/node_modules` into a worktree.** `make ci`'s `npm ci` empties
    the directory a link points to. On 2026-12-29 it emptied the main checkout's copy, which
    `npm ci` there restored. Run `npm ci` in the worktree instead.
11. **The repository was renamed** from `esp-obd2-ecosystem` to `OBDuck` on 2026-12-24. CMake
    build directories record absolute paths, so every `build/` subdirectory but `vendor` was
    deleted and rebuilt. The class 9 and exchange-corpus generators lived in the session's
    scratchpad and were lost with it: the corpora are committed with each step's `protoc_text`,
    and their Python self-checks re-encode every byte, but the next change to either needs a
    generator written into `tools/`. The older `esp-obd2-ecosystem-r5` worktree still points at
    the old path; `git worktree repair /Users/vazkus/workspace/esp-obd2-ecosystem-r5` reconnects
    it.

12. **`ELECTRON_RUN_AS_NODE=1` is set in a VS Code terminal,** and a shell started from it
    inherits it. Electron then runs as plain Node, and `npm run verify:host` fails with
    `Cannot read properties of undefined (reading 'whenReady')`. Run it as
    `env -u ELECTRON_RUN_AS_NODE npm run verify:host`.

## How the work was done

- **One commit per finished piece on `main`,** after the gates its change touches pass, and the
  commit message names them. The full `make ci` runs once per batch, on the merged tree, before
  the batch's status commit, with no warnings and no skipped check. The owner chose this on
  2026-12-23 because a full run per commit made a batch take too long. A from-scratch build, for
  a claim of no warnings, is for a batch that closes a gate. The status documents (this file, the implementation notes, `MVP-PLAN.md`'s step
  status, and the execution plan's boxes) move in the same commit or the one right after. Updating
  this file alone leaves the notes stale.
- **Each new test is seen failing before its fix,** or each suite is shown failing on an injected
  defect, and the commit says which. Vectors are written outside the code that consumes them where
  possible.
- **Specification gaps go to the owner** as proposals with a recommendation, never chosen
  quietly. D-077 to D-080 came that way. D-078 and D-079 were found while building and reviewing,
  and the owner chose each.
- **Agents build in parallel** in their own worktrees. Each has an explicit set of files it may
  touch and any decision numbers pre-assigned; none edits `rollout/`. The main session
  cherry-picks, resolves conflicts, runs `make ci` on the merged tree, and records.
- **A review is answered point by point:** accepted, re-ranked, or argued against with the
  reason. The first transport's review and its answer are in
  [`execution/01-ctl-transport-review.md`](execution/01-ctl-transport-review.md) and the notes.
- **Hardware sessions are scripted.** Both boards are captured in `bench.py`'s log format while
  commands run on a timetable, and every flash goes through `flash_board.py`. Physical steps are
  asked of the owner when they are needed.
- **Shell commands given to the owner are single lines,** never continued with a backslash.
