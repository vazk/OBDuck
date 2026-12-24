# Handover

This file tells a new session where the work stands. It is a status record, not a design
document. It decides nothing. A decision belongs in [`../docs/00-decisions.md`](../docs/00-decisions.md)
as a `D-nnn` entry, and a scope change belongs in [`MVP-PLAN.md`](MVP-PLAN.md).

Date of this record: 2026-12-22. `main` is at `d9a565f` or later, and the tree was clean when this
session ended.

## Read these first

1. [`../CLAUDE.md`](../CLAUDE.md): how the documents work. Two kinds exist, with opposite rules.
2. [`../PROJECT.md`](../PROJECT.md): the vocabulary and the 14 invariants. Several are safety rules
   about a device fitted to a moving car.
3. [`MVP-PLAN.md`](MVP-PLAN.md): the execution order and each step's entry and exit criteria, with a
   status paragraph under every step that has started.
4. [`MVP-PLAN-implementation-notes.md`](MVP-PLAN-implementation-notes.md): what was built, what it
   cost, what surprised, and what it does not prove. The newest sections are nearest the end.
5. [`execution/README.md`](execution/README.md): the task-level plan for everything below, in work
   packages WP1 to WP12 and V1-B0 to V1-B7, with a checkbox per task.

## Where this session stopped

- **D-074, D-075 and D-076 are recorded** (`d9a565f`) with the docs/14 rewrite: the ctl transport's
  flags, records, close codes and bounds, Echo in `control.proto`, and the fixed ESP-NOW PMK, which
  `link_espnow` now sets. **D-077 settles the points the drafts left open** (2026-12-23), with
  docs/14 § CTL plane rewritten and vector class 13 normative throughout. **D-078** closes a gap
  D-077 left: a final message of 208 to 210 bytes past its last full fragment ends with an empty
  `DATA|CLOSE`. **D-079** follows a review of the first implementation: every response is
  acknowledged by a bare `CLOSE`, a closed stream's `CLOSE` is sent again on a repeat, and the
  PMK-mismatch check becomes an observation. **The ctl fragment codec and the stream state
  machine are committed** (`execution/01-ctl-transport.md` §1.2 and §1.3), host-tested with 44
  cases that include every loss and phase case the review listed. **§1.4 is committed**: D-080's
  receive lanes in `link` and `link_espnow`, the radio runner (received frames, RT, then ctl),
  and transactional peer installation. No firmware uses the runner yet. §1.6's host side is
  committed: the bench's `ctl` commands, six ctl gates in `bench.py`, and class 13 in the boards'
  vector run. **§1.5's dispatcher is committed** (`ctl_dispatch`). Next: §1.6's firmware roles. Neither the envelope dispatch nor the bench's pairwise cases exist.
- **Step 4b's last check is not done:** with the Hub on a charger and no cable to the laptop, the
  Bridge kept showing its live values, but the Hub was never switched off to show no data within
  500 ms.
- **The Gauge board still runs the protocol bench's role B** and is unplugged; the Bridge took its
  USB socket.

## Prove the state before you trust this file

```bash
. /Users/vazkus/esp/esp-idf-v5.5.5/export.sh && nvm use 22 && make ci
```

Expected at `d9a565f`, all passing with no compiler warnings and no skipped check:

| Gate | Result |
|---|---|
| Host C++ tests | 41 programs |
| Schema and tool tests | 238 |
| Console tests | 327 (one run in six once showed a failure whose test was not captured) |
| Firmware | `fw_hub`, `fw_gauge`, `fw_bridge`, both protocol-bench roles and `tools/ci/idf_compile_check`, for esp32s3 on ESP-IDF 5.5.5 |

A claim of "no warnings" needs a build from an empty `build/`: an incremental build once hid one.
The clean-clone procedure that closed G1, including fetching the nanopb generator so nothing is
skipped, is in the notes under *Gate G1, closed by a clean-clone run*.

## What was accomplished, 2026-10-25 to 2026-12-22

| Area | State |
|---|---|
| **Step 1, passive CAN capture** | The Hub received live STI traffic on the car: about 1,080 frames per second across 17 IDs at 500 kbit/s, no errors, ignition on and engine off. No capture was recorded. Modes 1 and 2 stay refused: no `TX_ENABLE` gate is fitted |
| **Step 3, Gauge bring-up** | Met on hardware, on one Waveshare 1.43 with a CO5300 panel. 40 to 45 fps, average frame 7.5 ms, two partial buffers in internal SRAM; a signal the dictionary lacks shows N/A alone; a held group shows NO DATA while the rest update; touch and swipes work; orange styling at the owner's request |
| **R3, provisioning** | Complete. The tool provisioned a Gauge, a Hub and a Bridge into one bench project, each restarting into its configuration and keeping it |
| **Gate G1** | Closed by a clean-clone `make ci`, which the owner chose over hosted CI |
| **Step 4, the protocol bench** | Run on both boards. Passed: vector classes 1 to 8 on both (81 of 81 each); body 77 B, frame at most 250 B; encode and seal p99 0.37 ms and open and decode p99 0.39 ms at 240 MHz and -O2; hostile inputs refused with no restart; at 60 Hz, p99 inter-arrival 33.7 ms and no gap over 125 ms in 38 minutes; free heap unchanged across that run. Channel pre-screen shortlist: 1, 10, 3 |
| **Step 4b, the receive-only Bridge** | Run on hardware. The Hub broadcasts simulated RT; a second Nano as the Bridge shows the Hub's values, dictionary identity and per-group ages through `watch`, and a held group as stale; with the Hub on a charger and no cable to the laptop, the values kept coming |
| **Flashing** | Every board flashes without buttons: `python tools/flash_board.py build/<app> --mac <mac>`. The Gauge and Bridge keep the S3's built-in USB port (D-070); the Hub reboots into its bootloader on a 1200-baud request (D-072) |
| **Decisions** | D-069 the receive-only Bridge as step 4b; D-070 the Gauge's built-in USB port; D-071 both 1.43 panel controllers; D-072 the Hub's bootloader request; D-073 ESP-IDF's `esp_now` directly; D-074 the ctl transport, D-075 Echo and D-076 a fixed ESP-NOW PMK, with docs/14 rewritten and an independent vector class 13 for ctl frames |

## The bench

| Board | MAC | Runs | State |
|---|---|---|---|
| Hub: ESP32-S3-MINI Nano S3-N16R8 with an SN65HVD230 breakout | `44:bd:8d:7c:2e:04` | `fw_hub` | Provisioned at revision 2. Broadcasting simulated RT on channel 6. No TX gate; CTX is held high by firmware only |
| Gauge: Waveshare ESP32-S3-Touch-AMOLED-1.43, CO5300 panel | `28:84:85:b0:8a:e4` | The protocol bench's role B | Its Gauge configuration (revision 2) is intact: the bench never writes the `prov_*` partitions. Reflash `build/fw_gauge` to go back |
| Bridge: a second Nano | `44:bd:8d:7a:a0:e0` | `fw_bridge` | Provisioned as `bridge-1` at revision 2 |

The bench project is in `~/.obduck/bench`, outside the repository; its keys are in a 0600 file
there. The repository has no git remote, so this laptop holds the only copy.

## What is left, in order

Broken down task by task in [`execution/`](execution/README.md).

1. **Build the ctl transport** to D-074 and D-077 to D-079 ([`execution/01-ctl-transport.md`](execution/01-ctl-transport.md)):
   a `ctl_transport` component over `RadioSession::send_ctl_frame()` and `Receiver::on_ctl()`,
   tested over `link_loopback` and acting as the firmware runner for vector class 13; then the
   `CtlEnvelope` dispatch over `control.pb.h`, reusing `boot_identity::CommandTarget`; then the
   bench's ctl roles and `bench.py`'s gates. Then run its bench cases on the boards: GetStatus
   over the radio within 500 ms under 60 Hz RT, a Gauge's Hub mutations refused, Echo at several
   sizes, and D-076's checks (matching PMK and LMK deliver; a wrong LMK, and separately a wrong
   PMK, deliver nothing; broadcast continues).
2. **Close step 4.** A full one-hour 60 Hz run, which needs nobody at the bench. Decide the
   zero-allocation gate's wording, below. Record the measurements as a `D-nnn`, which is R4's
   remaining half. The report tool's three faults are fixed (*Fix the bench report tool*): stale records before a
   capture marker are dropped, keys may be 32 characters, and a cut line says so. That is proven
   against a fake board only; the first capture on the boards is the real test.
3. **Close step 4b:** switch the Hub off while `watch` runs and confirm no data within 500 ms.
4. **Step 5: the Hub's RT on the Gauges,** on the simulated source first. The Gauge has to read its
   provisioned dictionary and key instead of the embedded demo dictionary, and the decisions below
   marked "step 5" come first. Raise `CONFIG_ESP_WIFI_ESPNOW_MAX_ENCRYPT_NUM` to at least 8 on the Hub before an
   eight-Gauge roster (the real default on ESP-IDF 5.5.5 is 7, not 6 as `esp_now.h` still says).
5. **Step 2's vehicle half:** record a capture on the car
   (`python -m can.logger -i slcan -c <port> -b 500000 -f ~/obduck-captures/sti-1.asc`, with the
   Hub's diagnostics build), build the STI profile from it, and replace the simulated source.
   Step 5's exit needs real signals.
6. **Step 1's transmit half** needs parts not on the bench: the SN74LVC1G32 OR gate, checked on a
   scope before the car, and a reference USB-CAN adapter for the cross-check. Polled signals such
   as PID `0x42` need the gate too. Meter CTX at 3.3 V while RESET is held before any car session.
7. **Steps 6 to 9:** the Console wizard and live view (G2 closes after step 5), Console commands and
   Gauge status over the radio (step 7), commanded logging to SD (step 8, needs the microSD
   breakout), and in-car RF and acceptance (step 9, needs a third Gauge; start from channels 1, 10
   and 3).
8. **Smaller items:**
   - Done on 2026-12-23, proven against a fake esptool only: `flash_board.py` no longer reports a
     verified flash as failed when the watchdog reset errors; the next real flash is its first
     live run. The Hub's simulated source sweeps each signal across a range chosen by its unit
     (rpm 0..8000, V 11..15).
   - The Gauge's touch controller fails an I2C read about every 4 s; the FT5x06 driver's
     tuning-register writes at init are the first suspect.
   - Pixel shift is seen in the log, not yet watched on the panel.
   - Installing a layout on a Gauge (Gauge UX phases 6 and 7) is needed for MVP acceptance and is
     not scheduled in `MVP-PLAN.md`.
   - A git remote, for backup if not for CI.

**To order:** SN74LVC1G32 OR gate, a reference USB-CAN adapter (a CANable or PEAK PCAN-USB), a
microSD breakout, a third Gauge, and a logic analyser.

## Open decisions that block later work

Each needs a `D-nnn` and a rewrite of the affected current-state document, both halves.

| Question | Blocks | Why |
|---|---|---|
| The zero-allocation gate counts the Wi-Fi driver's per-frame allocations, which are freed at once and do not grow | Closing step 4 | Reword to "none in our code, and no growth", or accept the driver's |
| A Gauge has no logical address: `RosterEntry` in `provisioning.proto` has none, nor does a Gauge's own bundle, and `RadioSession::add_peer()` needs one | Step 5 | `docs/11` lists the logical address as a roster field; bundle format 1 left it out |
| A half-stale group: the Bridge shows STALE beside values still inside their own max age | Step 5 | Invariant 2 is per acquisition group; whether a stale group blanks every member |
| Whether a device's project revision must match the Hub's at join | Step 5 | Adding a Gauge bumps the revision; existing Gauges keep the older one. A Bridge is added at the current revision |
| `TelemetryEvent.signals` has no stated bound | Step 6 | The current 32 cites a bitmap width D-055 replaced with 16 |
| No MVP step installs a layout | Step 9 | See item 8 above |
| Built without a `D-nnn`: `ctl_dispatch` answers a radio `CommandRequest` with a stale nonce `WRONG_STATE`, a zero request ID `INVALID_ARGUMENT` and an unset command `UNSUPPORTED`, codes neither docs/14 nor docs/17 states; the Bridge binds `dict_id` from the Hub's ProjectBeacon because it never joins; 500 ms without RT makes every group stale; `Hello.hardware_revision` carries the hardware string, capped at 24 characters; a device restarts if the link drops while a commit reply is held; bench secrets are a 0600 JSON file; the Hub's second USB interface and the Gauge's port are build-time choices between product protocol and log | Nothing yet | Each extends what the documents state. Record them, or change them |
| V1 flash encryption breaks the staging store's progress bitmap and unaligned writes | V1 | The staging format changes with flash encryption |

Open on evidence, not decision: the STI signal set (step 2), the log storage (step 8), the ESP-NOW
channel (step 9), and the Gauge power design (step 9).

## What no test proves

Read this before reporting anything as working.

- **CAN** has been received only with the ignition on and the engine off, never cross-checked
  against a second adapter, and never recorded. The Hub cannot transmit, by firmware only:
  invariant 5's hardware gate is not fitted, and CTX between reset and `app_main` is unmeasured.
- **The Gauge** has run on one board, a CO5300. The SH8601 path has never run. Its ID read returns
  0xFF, which an undriven line also reads; the picture is the evidence. Invariant 1 was seen on the
  board only in the log, before the display was on.
- **The radio** has run on a bench, not in a car. Live-data loss on the bench's channel 6 was about
  6 % with bursts of at most 5 frames. The pairwise ctl path, native LMK peers and the PMK have
  never run on a board, and no firmware runs vector class 13 yet.
- **The Bridge** has shown one Hub's simulated data. Whether its Wi-Fi station ever transmits on its
  own is not measured; only a sniffer shows that. Its firmware contains no send function, which
  the build checks.
- **Provisioning** has run once per board. Not observed: a power cut during a real flash write,
  staging resumed across a real reboot, and CAN staying quiet during provisioning, which ran with no
  bus attached. The tool's fix for the Hub's vanishing ports is covered by a test and has not been
  re-run against the Hub.
- **Neither the Hub nor the Gauge uses what it stores** for the radio's keys toward each other yet:
  that is step 5. The Hub uses its provisioned broadcast key and dictionary for RT.
- **No hosted CI has run**, and the workflow as written would skip the generated-code checks. The
  Electron Console's own UI has not driven a board; the command-line tool has.

## Where to look first in a code review

Places where a test can pass while the code is wrong.

1. `crypto_mbedtls.cpp` calls `std::abort()` when an mbedTLS call fails, because three interface
   functions return `void`. And it runs `aead_open()` in two passes, because mbedTLS overwrites the
   buffer on a failed tag; on the board, open costs about twice seal.
2. `fw_gauge/main/gauge_main.cpp` reads the pin sign-off through `const volatile bool`. As an
   ordinary constant the optimiser deletes the display path and the build still passes without
   LVGL.
3. `gauge_lvgl.cpp`: setting any style invalidates the whole object. A per-frame style call once
   repainted half the screen every frame; `set_indicator_opa()` and `apply_palette()` guard it.
4. `wire_guard.ts` adds what ts-proto leaves out. Deleting a call to it is not a type error; it makes
   the Console accept messages the firmware rejects.
5. `tools/flash_board.py` matches a board's bootloader by MAC. Two boards in one socket get the
   same port name, and a Gauge must never receive the Hub's image.
6. The Hub's bootloader request (D-072) drops off the bus before switching the PHY. Without that the
   host never re-enumerates and the old ports stay listed and dead.
7. `TelemetryPublisher` is single-producer, single-consumer. `boot_identity`'s result cache is
   best-effort, harmless only because every command is idempotent (D-064).
8. A string's `max_size` in `schema/*.options` is the character budget plus one for nanopb's
   terminator.

## Seven environment traps

1. ESP-IDF's `export.sh` holds for the current shell only. `idf.py: command not found` means an
   unsourced shell.
2. Two ESP-IDF checkouts exist. `~/esp/esp-idf-v5.5.5` is the pinned one; `~/esp/esp-idf` is 6.0.1,
   where `crypto` does not compile. A `build/` directory configured under one fails under the other.
3. A stale `sdkconfig` silently ignores changes to `sdkconfig.defaults`: delete it.
4. Node defaults to 20 in a new shell: `nvm use 22`. `versions.json` pins 22.23.2, but this laptop
   has 22.23.3, which meets D-058's 22.12 floor; `nvm use 22.23.2` fails here.
5. The `.gitignore` rule `secrets/` hides a directory of that name at any depth.
6. A bare `python` may be a system interpreter without esptool. Use the one ESP-IDF exports. On these
   boards esptool's RTS reset after writing lands back in the bootloader; the watchdog reset does
   not, which is why `flash_board.py` uses it.
7. Opening an S3's built-in USB port with DTR and RTS low resets the chip; with pyserial's defaults
   it does not. The port also holds output while nobody reads it, so a capture can begin with stale
   lines, even a stale ROM banner. `bench.py capture` now drains the port and waits for its own
   `mark` echo; `--reset` types `reboot` after the marker instead of toggling DTR and RTS, so a hung
   app needs resetting by hand.

## How the work was done

Agents built in parallel on paths that did not overlap and reported what they skipped. Every new
test was shown failing before it passed, and suites were proved able to fail by injecting a defect.
Test vectors are anchored outside the code that consumes them where possible. Specification gaps
were raised as proposals for the owner, not chosen quietly; D-074 to D-076 came that way. Hardware
sessions were scripted: both boards captured in `bench.py`'s log format while commands ran on a
timetable, and every flash went through `flash_board.py`.
