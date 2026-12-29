# `tools/protocol_bench` — the two-board protocol bench

Test equipment for [`../../rollout/PROTOCOL-BENCH.md`](../../rollout/PROTOCOL-BENCH.md) and
MVP-PLAN.md step 4. It runs the product's radio stack — `radio_session` over `link_espnow`,
with the transmit epoch persisted in NVS, the ctl transport and dispatcher above it, and the
radio runner owning all of it — on two boards, and reports what happens as lines on each
board's USB port. A host tool turns those lines into the acceptance gates.

It is not a product. It keys itself with the committed test vectors' **public** keys
(`radio_beacon_v1.json`'s broadcast key, `pair_root_kdf_v1.json`'s pair root and IDs). Its code
lives here, outside `lib_firmware/components`, which is the only directory `fw_hub`,
`fw_gauge` and `fw_bridge` search, so no product build can link it (D-060);
`tools/tests/test_protocol_bench.py` checks that.

| | |
|---|---|
| `firmware/` | One ESP-IDF application with a build-time role: `sdkconfig.role_a` or `sdkconfig.role_b` |
| `components/bench_core/` | Everything the firmware decides, host-tested: what role A sends, role B's checks, the fault link, the records, the microbenchmarks, the console commands, the vector runner, and the ctl roles: the driver behind the `ctl` commands, the receive-side loss, role A's GetStatus answer, and the pairwise peer and its native keys |
| `gen_vectors.py` | Turns `schema/testvectors/*.json` into C++ tables at build time, so both boards run the corpus the host runs. Nothing generated is committed |
| `bench.py` | Captures a board's records, sends it commands, and reports the gates |

## The boards

| Board | MAC | Role | Does |
|---|---|---|---|
| 1, the Hub's Nano S3-N16R8 | `44:bd:8d:7c:2e:04` | A | Publishes RT at the commanded rate and shape, a `ProjectBeacon` and a `StatusBeacon` every second whether or not RT is on, and injects faults. Answers ctl as the Hub: GetStatus from its bench state, Echo, and every mutation refused `PERMISSION_DENIED` |
| 2, the Waveshare 1.43 Gauge board for now | `28:84:85:b0:8a:e4` | B | Receives, checks every value and age against what A computed, tracks freshness per acquisition group, and streams one record per frame. Answers ctl Echo only, and broadcasts a hello every second |

Logical addresses are `0x01` (A) and `0x10` (B), channel 6. Either role runs on either board;
the second Nano takes board 2's place later with no change.

**Each board learns the other's MAC from the air**, so no MAC is written into the image. B
takes A's from the source of A's `ProjectBeacon`. A has nothing of B's to read otherwise — B
sent nothing before ctl, and a ctl frame cannot reach A before A holds B as a peer — so B
broadcasts a hello, an empty RT frame on topic `0xF1`, once a second, and A takes B's MAC from
its source. Both are authenticated under the broadcast key first, and the MAC is the link-level
source, never a body field (D-046). The first MAC installs the pairwise peer, keyed from
`pair_root_kdf_v1.json`'s public pair root, in the session and as a native ESP-NOW peer with its
LMK, together or not at all (`radio_runner::install_peer`); a different MAC later replaces it.
Each install prints a `peer` record.

**One task owns each board's radio.** The runner task takes received frames from the link's
lanes (D-080), sends RT when due, and polls the ctl transport, in that order on every cycle;
it wakes on each received frame, on A's RT timer, every 5 ms for the transport's timers, and at
once again after a cycle that took its full eight frames.
The command task hands it every command that touches the radio through a queue. Role B's
runner hands ctl frames to the transport through B's own receiver, which first shows each of
A's frames to the validator: A's ctl frames spend counters from the sequence the validator
tracks, and unseen they would count as lost.

**The boards' provisioned configurations are left alone.** The bench's partition table is the
part `fw_hub`'s and `fw_gauge`'s tables share — `nvs`, `phy_init` and a 1 MB factory app at
the same offsets — so the bench image ends exactly where the Hub's `prov_a` begins, and
`idf.py` refuses an image that would not fit. Nothing in the bench opens a `prov_*` partition.
Its epoch lives in NVS under its own namespace, `obduck_bench`; neither product uses NVS.
Going back is an ordinary flash of the product image (below), with no reprovisioning.

## Build and flash

Each command is one line, run from the repository root. `make firmware-build` builds both
roles along with everything else; to build only the bench:

```bash
. ~/esp/esp-idf-v5.5.5/export.sh && idf.py -C tools/protocol_bench/firmware -B build/protocol_bench_a -DSDKCONFIG=$PWD/build/protocol_bench_a/sdkconfig "-DSDKCONFIG_DEFAULTS=$PWD/tools/protocol_bench/firmware/sdkconfig.defaults;$PWD/tools/protocol_bench/firmware/sdkconfig.role_a" -DIDF_TARGET=esp32s3 build
```

```bash
. ~/esp/esp-idf-v5.5.5/export.sh && idf.py -C tools/protocol_bench/firmware -B build/protocol_bench_b -DSDKCONFIG=$PWD/build/protocol_bench_b/sdkconfig "-DSDKCONFIG_DEFAULTS=$PWD/tools/protocol_bench/firmware/sdkconfig.defaults;$PWD/tools/protocol_bench/firmware/sdkconfig.role_b" -DIDF_TARGET=esp32s3 build
```

Flash by MAC. No buttons: `flash_board.py` reads what each board is running now — `fw_hub`'s
TinyUSB ports (it asks for the 1200-baud reboot, D-072), or a built-in USB-Serial-JTAG port
(`fw_gauge` or the bench, reset through the port, D-070) — and the reset after writing is the
watchdog.

```bash
. ~/esp/esp-idf-v5.5.5/export.sh && python tools/flash_board.py build/protocol_bench_a --mac 44:bd:8d:7c:2e:04
```

```bash
. ~/esp/esp-idf-v5.5.5/export.sh && python tools/flash_board.py build/protocol_bench_b --mac 28:84:85:b0:8a:e4
```

Back to the products afterwards:

```bash
. ~/esp/esp-idf-v5.5.5/export.sh && python tools/flash_board.py build/fw_hub --mac 44:bd:8d:7c:2e:04
```

```bash
. ~/esp/esp-idf-v5.5.5/export.sh && python tools/flash_board.py build/fw_gauge --mac 28:84:85:b0:8a:e4
```

## Capture

Each board's port carries its records, its log and its console. Capture both, each in its own
terminal, for the whole session. **Commands are typed into the capture's terminal**: a
second program opening the same port would take some of the board's lines.

```bash
. ~/esp/esp-idf-v5.5.5/export.sh && python tools/protocol_bench/bench.py capture --mac 44:bd:8d:7c:2e:04 --out bench-a.log
```

```bash
. ~/esp/esp-idf-v5.5.5/export.sh && python tools/protocol_bench/bench.py capture --mac 28:84:85:b0:8a:e4 --out bench-b.log
```

The capture opens the port with pyserial's defaults, which leaves the board running. A board's
port holds what the board printed while nobody read it, from as long ago as its boot, and hands
it over when a capture opens. So the capture first reads and drops whatever arrives until the
port has been quiet for half a second (three seconds at most: a streaming board is never
quiet), then sends
`mark <token>` with a fresh token, and writes nothing until the board echoes it in a `mark`
record. A board that refuses the marker (a bench image older than `mark`) or has not echoed it
after five seconds (busy with a sweep, a heap window or the microbenchmarks) is captured
without one, with a warning. `--reset` then types `reboot`, so the capture continues at a
`boot` record. Every ten seconds the capture prints how many records of each type it has seen.
Ctrl-C stops it. `bench.py ports` lists the Espressif ports with their serial numbers;
`bench.py send` sends one command to a board nobody is capturing.

## The sessions

Each step names the `PROTOCOL-BENCH.md` section it serves. Type the commands into the named
board's capture terminal.

1. **Boot and vectors.** Restart both boards: type `reboot` into each. Each prints a `boot`
   record — role, MAC, ESP-IDF version, 160 MHz, image size, its persisted epoch — and then
   one `vec` record per wire-format class, 1 to 8, from the corpus generated out of
   `schema/testvectors/`. Classes 3 to 5 are the step 4 exit's RT vectors. `fail=0` on both
   boards is the "both boards pass the committed vectors" half of the exit.
2. **Codec and protected-packet corpus.** On A type `stream off`, then on each board
   `bench`. One `mb` record per case — 0, 1, 8 and 16 values, sparse and full, three and
   eight groups, the 250-byte frame, NaN/Inf/-0.0, and the counter and epoch limits — with
   body and frame sizes and p50, p95, p99, maximum and minimum for encode, seal,
   authenticate-and-decrypt, and decode, in nanoseconds. `bad` counts round trips that did not
   reproduce the body exactly. The `mbheap` record gives allocated blocks before and after
   and the command task's free stack. On A type `stream on` afterwards.
3. **Broadcast streaming.** A starts at 60 Hz with the `telemetry` shape: a fast group in every
   frame, a medium group every third, a slow group every fifteenth. On A, step through
   `rate 20`, `rate 50` and `rate 60`, and for each rate the shapes `shape zero`, `shape one`,
   `shape eight`, `shape sixteen`, `shape sixteen3`, `shape worst` and `shape max`, a minute
   each. B checks every value and age, the dictionary and topic binding, the counter sequence,
   and inter-arrival. End on `shape telemetry`.
4. **Streaming off with the status path alive.** On A type `stream off`, wait ten seconds, then
   `stream on`. B's `stale` records show each acquisition group going stale on its own
   `max_age_ms` (100, 500 and 2000 ms), `silence_ms` being the time since the last frame. The
   `StatusBeacon` keeps arriving every second with the streaming flag cleared, plus one
   immediate beacon at each change, at most five a second; B counts `sb_imm` and any rate
   violation, `sb_ratev`. Toggle quickly a few times to exercise the rate limit.
5. **Faults.** On A, one at a time, about a minute each: `fault drop 10` (B counts sequence
   gaps), `fault corrupt 10` (B refuses each one: bad tag, or not-ours, incompatible major or
   not-addressed when a header byte is hit), `fault duplicate 10` and `fault replay 10` (B
   refuses replays, including frames below the 64-frame window), `fault stale 10` (A captures
   a frame, advances its persisted epoch as a reboot would, and resends the old frame: B
   refuses a stale epoch), and `fault foreign 10` (another project's key, the same logical
   source 0x01: B's radio receives it and authentication refuses it; B counts it as
   `FOREIGN_PROJECT` because it holds that key for diagnosis only). Then `fault none`. A's
   `stat` records count what it injected, so B's refusals can be reconciled with them.
6. **Reset and persistence.** Restart A several times with `reboot`: each `boot` record shows
   a higher epoch, and B's `rx` records show the new epoch accepted at once with the counter
   from 0. Type `reset-after-persist` on A: the next boot persists its epoch and restarts again
   before sending anything (a `persist_reset` record), so B sees the epoch jump by two with no
   refusal. Do the same on B. Counter exhaustion is proven on the host
   (`epoch_store_test`), not by billions of sends.
7. **Allocation.** With A streaming at 60 Hz, type `heap 60` on each board. A `heap` record
   gives the number of allocations traced in the window, and an `alloc` record per traced
   allocation gives its call stack for `addr2line` against `build/protocol_bench_a/obduck_protocol_bench.elf`.
   Every `stat` record also gives the allocated-block count, which must not move in steady
   state.
8. **The one-hour run.** `fault none`, `rate 60`, `shape telemetry`, then leave both
   captures running for at least an hour without touching anything.
9. **Channel pre-screen** (MVP-PLAN.md step 4's addition). `scan` on each board lists the
   access points heard per channel, 1 to 13. Then type `sweep` on A, and within ten seconds
   `sweep` on B. A hops all thirteen channels, sending five probes per 60 ms visit, for 106 s;
   B dwells 7 s on each channel and prints one `sweep` record per channel with probes received
   against probes sent while it listened, and the RSSI. Both return to channel 6. RT stops on
   A during its sweep, and a scan leaves the home channel for about 1.6 s.
10. **Pairwise ctl** (`PROTOCOL-BENCH.md` § *Bidirectional pairwise CTL*). Each board prints a
    `peer` record once it holds the other: B within a second of A's first beacon, A within a
    second of B's first hello. With A streaming at 60 Hz and `fault none`:
    - on B, `ctl status 600 20`: GetStatus, the zero boot nonce first and the reported one
      after;
    - on B and then on A, `ctl echo <n> 3` for each of 0, 64, 200, 211, 212, 600 and 1024;
    - on B, `ctl mutate`: GetStatus, a well-formed `SetStreaming` asking for the opposite of
      what A reported, GetStatus again;
    - on both, `ctl drop 100000`; then on B `ctl status 200 20` and `ctl echo 1024 10`, and on
      A `ctl echo 600 10`; then `ctl drop 0` on both;
    - on B, each pair followed by `ctl status 20 10`: `ctl lmk bad`, `ctl lmk good`; `ctl
      unpeer`, `ctl lmk good`, which re-adds the native peer; `ctl pmk bad`, `ctl pmk good`.

    Each stream prints a `ctl_open` and a `ctl_end` on the board that opened it. A `ctl_cmd`
    record answers each `ctl` command: `STARTED`, `BUSY` or `NO_PEER` for a run, `OK` or
    `REFUSED` for the rest, with the keys and loss now in force. A run opens one stream at a
    time, so its rate is a ceiling, and the transport holds each peer to 8 streams in any 2 s,
    both directions together (D-109): `ctl status 600 20` runs at about 4 a second and takes
    about 150 s, and the echo runs likewise. Under `ctl drop`, with both boards opening at once,
    a stream may end `RATE_LIMITED`, an explicit end. Leave both captures running for 3 s after
    the last stream.
    Keep `fault none` throughout: A's transmit faults hit its ctl answers too. `ctl status` and
    `ctl mutate` on A ask B, which is not a command target and closes them `UNSUPPORTED`; the
    clean-link GetStatus gate counts those as failures, so they belong in a capture of their
    own.

    `keys=` is the printing board's own state. After `ctl unpeer` on B, ESP-NOW refuses B's
    sends at the link (`ctl_send_fail` and `tx_refused` count them), so nothing of B's reaches
    the air. The case where only the receiver lacks the peer, `ctl unpeer` on A with B asking,
    reaches A's radio and stops there, but B's records then say `keys=good`, which the clean-link
    GetStatus gate counts as failures: run it in a capture of its own, and read A's `ctl_rx`
    staying flat.

Then report:

```bash
python3 tools/protocol_bench/bench.py report bench-b.log --tx bench-a.log
```

`--json` gives the same as JSON. The command exits 1 when any gate fails.

The report keeps nothing before a capture's first marker and never measures an interval across
a marker, since the capture heard nothing in between. It reads a capture with no marker, from
an older `bench.py`, whole, and warns that records the board held from before the capture
cannot be excluded: they show as one long false gap. It also warns of any record cut on the
board.

## What the report judges

| Gate | From | Verdict |
|---|---|---|
| Full 16-value RT body ≤ 180 bytes | `mb case=sixteen_full body` | PASS / FAIL |
| Protected payload ≤ 250 bytes | every `tx`, `rx` and `mb` size | PASS / FAIL |
| Encode + encrypt ≤ 1 ms on the sender | A's `tx` records, `enc + seal` per frame, else A's microbenchmark | p50, p95, p99, max |
| Authenticate + decode ≤ 1 ms on the receiver | B's `rx` records, `open + dec` per frame, else B's microbenchmark | p50, p95, p99, max |
| Zero allocation in steady state | `heap` windows, and allocated blocks across `stat` records after warm-up | PASS / FAIL |
| 60 Hz p99 inter-arrival ≤ 100 ms, no unexplained gap ≥ 500 ms, over one hour | B's `rx` records | NOT MEASURED until a 60 Hz run lasts an hour |
| ctl GetStatus on a clean link: every one complete, matched, within 500 ms | `ctl_end` of `kind=status`, `drop=0`, `keys=good`: `close=COMPLETE`, `app=OK`, `check=1`, `us` at most 500 000; p50, p95, p99 and max | PASS / FAIL. An explicit failure is not a pass on a clean link |
| ctl Echo byte-identical at every size, both ways | `ctl_end` of `kind=echo` from each role at 0, 64, 200, 211, 212, 600 and 1024 bytes, each `check=1` | PASS / FAIL |
| ctl mutation from a radio peer refused, nothing changed | `ctl_end` of `kind=mutate`: `app=PERMISSION_DENIED`, `check=1` (streaming and `state_revision` unchanged) | PASS / FAIL |
| ctl every opened stream ends exactly once | Each `ctl_open` against its `ctl_end` by peer and stream; a capture that stops within 3 s of an open cannot judge it | PASS / FAIL |
| ctl under receive loss: every stream ends explicitly, in bound | `ctl_end` with `drop` above 0: a close code, `us` at most 3 s; how many completed is the value | PASS / FAIL |
| ctl keys: a wrong LMK or no encrypted peer delivers nothing | `keys=lmk_bad` and `keys=unpeer` never `COMPLETE`. `keys=pmk_bad` is reported, not judged (D-079) | PASS / FAIL |
| Vector classes 1 to 8 and 13, each board | `vec` records, and every `mb` round trip | PASS / FAIL |
| Hostile inputs fail closed | refusals by reason, no unplanned restart, no value or age corrupted | NOT MEASURED until bad tag, replay, stale epoch and foreign project have all been injected |

A gap of 500 ms or more is explained only by a `StatusBeacon` saying streaming had stopped, by
the sender's epoch changing across it, or by B's channel sweep. Anything else fails the gate.
If B dropped records on the board (`ring_drop` in its `stat` records, when the host stops
reading) the per-frame timeline is incomplete and the inter-arrival gate is not measured.

The rest of the report — the frame-size distribution, the validation cost, the stale-detection
latency, refusals by reason, beacon timing, RSSI, the least free stack of every task, the
microbenchmark table, the sweep and the scan — is the material for the decision-log entry.

## Records

One line each, `OBB1 <type> key=value ...`. Times are microseconds since the board booted;
latencies are nanoseconds from the CPU cycle counter at 160 MHz. Everything else on the port is
log and is skipped. Keys are at most 32 characters. A record that does not fit its line ends
after its last whole pair with `truncated=1`; it is never cut silently.

| Type | Board | Key fields |
|---|---|---|
| `boot` | both | `role mac idf app cpu_mhz opt reset image channel epoch_state epoch radio crypto heap_*` |
| `vec` | both | `class label pass fail first`, and `class=all` |
| `tx` | A | `t plane e c sz enc seal link st` |
| `rx` | B | `t e c sz topic g tus open dec val rssi ok` |
| `bcn` | B | `t e c kind`, then `verdict` (project) or `flags` (status), `exact rssi` |
| `rej` | B | `t reason hdr`, and `plane e c` once the header parsed, `sz` |
| `stale`, `fresh` | B | `t group`, and for stale `cause=expired\|unknown silence_ms late_ms` |
| `stat` | both | every second: counters, refusals by reason, sequence, beacons, RSSI, heap, free stack per task; the ctl transport's `ctl_sent ctl_send_fail ctl_budget_wait ctl_rtx ctl_rx ctl_malformed`, the driver's `ctl_opened ctl_ended ctl_abandoned`, `ctl_lost ctl_drop keys peer`; the link's `tx_ok tx_fail tx_refused tx_nomem rx_unclassified`; each receive lane's `q_rt_drop q_rt_refuse q_ctl_drop q_ctl_refuse q_bcn_drop q_bcn_refuse`; the runner's `run_cycles run_cut` |
| `ctl_open` | both | `t peer sid kind bytes drop keys`: a ctl stream this board opened |
| `ctl_end` | both | the same, then `close us rtx app check`: how it ended |
| `ctl_cmd` | both | `t role what result keys drop peer`: what a `ctl` command did |
| `peer` | both | `t role addr mac result replaced keys`: the other board's MAC heard and the pairwise peer installed |
| `mode` | A | `rate shape stream fault every foreign` after each change |
| `mb`, `mbheap` | both | the microbenchmark |
| `heap`, `alloc` | both | the allocation probe |
| `scan`, `sweep` | both | the channel pre-screen |
| `persist_reset` | both | the boot that persisted its epoch and restarted before sending |
| `cmd` | both | the result of parsing a typed command |
| `mark` | both | `t role token`: the echo of the capture's marker |

`components/bench_core/test/bench_core_test.cpp` pins the per-frame formats, and
`tools/tests/test_protocol_bench.py` parses them. The ctl records are pinned from both ends:
`bench_ctl_test` runs both roles' driver, transport and dispatcher over `link_loopback` and
fails unless they print exactly `components/bench_core/test/ctl_records_a.txt` and `_b.txt`,
and `test_protocol_bench.py` feeds those files to `bench.py`, whose six ctl gates must pass.

## What the host proves, and what waits for the boards

`bench_ctl_test` runs both roles' driver, runner, transport and dispatcher over two sessions on
`link_loopback`, below a model of ESP-NOW's native peer table in which a unicast frame leaves
only toward a native peer and arrives only when both ends hold the same LMK. It proves what the
`ctl` commands send, what each record says, that every stream ends once under loss, how each
board learns the other's MAC and installs the peer, and what the key commands change.

Only the boards can show the rest: the runner task's wakeups and the link without its own
delivery task; what ESP-NOW really does with a wrong LMK, no native peer, and a PMK that differs
(D-079 records that one, and does not judge it); whether a window of four suits the driver
(`tx_nomem`, `tx_fail`); ctl latency beside 60 Hz RT; the runner's stack high-water mark; and the
free heap at boot, now that both images hold about 74 % of internal RAM statically.

`PROTOCOL-BENCH.md` also lists an unknown sender, a stale project revision, a replayed request
and an unsupported critical message. The transport's and dispatcher's host tests cover each, but
no bench command puts one on the air. "Status both ways" stops at role B, which is not a command
target and closes GetStatus `UNSUPPORTED`.
