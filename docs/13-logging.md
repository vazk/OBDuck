# Run logging

> Revised by D-016: **decoded signals only, no always-on raw CAN.** That changes the storage
> budget by roughly 10x and makes retrieval via device B viable after all.

## What gets logged

**Selected metrics — the signals already in the dictionary, in engineering units.** Not raw
CAN frames.

This is the right default. It's what phase 3's tuning analysis actually consumes, it's
already scaled and named, and it needs no post-processing before a chart can draw it.

### The trade-off, stated plainly

**You can only log what you're sampling.** A signal that isn't in the dictionary and isn't
being polled is not in the log, and *cannot be recovered later* — that run is gone. With raw
CAN you could always go back and re-decode with a better dictionary.

That matters most during phase 1, which is precisely when you're still discovering what your
car puts on the bus. The cheap mitigation is below.

### Raw capture on demand

Keep the capability, drop the cost: **a rolling raw-CAN ring buffer in PSRAM**, always
capturing, never written to storage unless asked.

```
CAN RX  ->  rolling PSRAM ring, fixed SIZE  ->  window length depends on bus load
                    |
                    +--> marker / command  ->  dump the window to storage
                    +--> otherwise          ->  overwritten, costs nothing
```

**Size the buffer in bytes, not seconds, and report the achieved window.** The window varies
by more than an order of magnitude with bus type:

| Bus | Rate | 4 MB buffer holds |
|---|---|---|
| Busy classic CAN, 500 kbit/s | ~40 kB/s | ~100 s |
| Busy CAN-FD, 500 k arb / 2 M data, 64 B payloads | **~385 kB/s** | **~10 s** |
| Dual bus | sum of both | proportionally less |

A fixed "60 seconds" would be ~23 MB on CAN-FD — **more than device A's entire 8 MB PSRAM.**
Firmware measures actual bus load, derives the window, and reports it; capturing CAN-FD or
dual-bus with a useful window wants 16 MB PSRAM.

Black-box style. You're driving, something odd happens, you long-press a display, and the
preceding minute of raw bus traffic is saved for SavvyCAN. All the reverse-engineering value
for ~2.4 MB of RAM you already have and zero steady-state storage.

Also worth a bounded "capture raw for the next N minutes" mode for deliberate
reverse-engineering sessions.

## Storage budget

| | Rate | Per hour |
|---|---|---|
| Raw CAN (rejected as always-on) | ~40 kB/s | ~150 MB |
| Decoded, naive — every signal at topic rate | ~8.8 kB/s | ~32 MB |
| **Decoded, per-signal rates** | **~4 kB/s** | **~12–15 MB** |

Per-signal rates are most of the win and nearly free: logging coolant temperature at 50 Hz
is absurd. Log each signal at its own natural rate — 50 Hz for RPM, TPS, MAP, lambda,
ignition timing; 1–5 Hz for temperatures, voltages, fuel level. Declare it in
`signals.yaml` alongside the existing metadata:

```yaml
- {slot: 0, name: rpm,       unit: rpm,  type: f32, log_hz: 50}
- {slot: 1, name: coolant_c, unit: "°C", type: f32, log_hz: 2}
```

Delta encoding with a change bitmap gets you roughly another 2x if you want it. Start
without it — per-signal rates alone bring an hour of driving down to a size that fits
comfortably anywhere.

## Does device A still need SD?

**Technically no longer forced — but yes, fit it.** The decision is now a judgement call
rather than an arithmetic one, so here's both sides honestly.

**Internal flash is now viable.** 16 MB minus two OTA slots and NVS leaves ~11 MB ≈ **55
minutes** at per-signal rates. Flash wear is not a constraint (rewriting an 11 MB partition
every ~55 min against ~100k erase cycles is on the order of a decade of continuous driving).

**But fit the card anyway:**

1. **History.** Phase 3 tuning is comparative — before/after, accumulating lambda error
   across sessions, reviewing a run from last month. "The most recent 55 minutes" is a real
   limitation, and a track day is 4–6 sessions.
2. **It's nearly free.** A slot is cents; SDMMC costs GPIOs device A has spare.
3. **Removability.** Pull a card, hand it to someone, swap a fresh one in.
4. **The raw-capture dumps land somewhere.** A 60-second raw window is ~2.4 MB — a few of
   those would eat the whole flash partition.

**If you want to simplify the board**, flash-only is a defensible v1 and the logging code
doesn't care which it writes to. Keep the abstraction so the decision is reversible.

### If you do fit it: SDMMC, not SPI

On ESP32-S3 the SDMMC host routes through the **GPIO matrix**, so any GPIO works for any SD
signal — no IO_MUX constraint. And SPI2 is already committed to the MCP2518FD, which must
never be starved. Power the card from a switchable rail so it's genuinely off in sleep.

### Add an RTC regardless

Device A has no clock and loses time at power-off. Without one, logs are labelled "run #47"
instead of a date — fine for a week, infuriating for a year, and useless for correlating
with video or a dyno sheet. **PCF85063 + coin cell**, ~$0.50, same part as on the display
board. Sync from device B or the laptop whenever present.

## Power-loss survival

Still the risk that matters, though less acutely at 4 kB/s than at 40. A car cuts power
abruptly and constantly — ignition off, pulled fuse, battery disconnect — and a card that
loses power mid-write can corrupt the file, the FAT, or its own internal mapping tables.

1. **Holdup capacitance plus early brown-out detection.** Sense the 12 V input; when it
   collapses, a few hundred milliseconds on the 5 V rail is enough to close the file and
   flush. This is the real fix.
2. **Pre-allocated contiguous log segments.** Never grow a file during logging; never touch
   FAT metadata per write.
3. **Segment-level sync**, so a crash costs the current segment and nothing earlier.
4. **Industrial or pSLC cards** for temperature and wear.

### The sleep-ordering constraint

D-002's power architecture has the TCAN1043's INH pin gating the buck, so the system is
genuinely unpowered when the vehicle sleeps. **That cut must not race the log close:**

```
bus goes quiet  ->  A notices  ->  close log, flush, sync  ->  only then permit sleep
```

Backwards, and every single ignition-off corrupts the log tail. Write it as an explicit
state machine, not an opportunistic flush.

## The write path

At 4 kB/s this is comfortable, but the hazard is unchanged: **SD cards stall for 100 ms or
more during internal garbage collection, without warning.** Never write from the sampling
path.

```
sampling  ->  ring buffer (a few tens of KB is now plenty)  ->  writer task, low priority
```

Instrument the high-water mark. If the buffer ever approaches full you want to know before
you lose samples, not after.

**Format:** compact fixed-record binary on storage. Don't format text in the write path.
Convert on export to CSV, or whatever the analysis tool wants.

## Runs are a first-class concept

```
Run {
    run_id, start_utc, duration, distance
    schema_hash        <- CRITICAL: without it, phase 3 cannot decode this log
    proto_version, fw_version, vehicle_id
    log_rates          per-signal rates in force for this run
    markers[]          timestamped annotations
    raw_captures[]     any raw windows dumped during the run
}
```

- **Auto start/stop** on engine state or first bus activity, so you never forget to record.
- **Store the dictionary itself, not just its hash.** A hash identifies data you still have;
  it does not preserve data you have lost. Each run header carries the full SHA-256 **and**
  the run directory contains the dictionary's canonical serialization in content-addressed
  storage (`dicts/<sha256>.yaml`, shared across runs that used it). The same applies to the
  `VehicleProfile` in force.

  With decoded-only logging the dictionary *is* the only key to the data. A log replayed
  under a different dictionary decodes to silently wrong values — invariant 1, deferred by
  months. Refuse to decode a log whose dictionary is missing.
- **Markers.** A long-press on a display stamps "something happened here", and doubles as
  the raw-capture trigger. The `InputEvent` path already exists. Costs nothing, worth a lot
  during testing.

## Retrieval — your original plan works

At decoded-only rates, pulling through device B over ESP-NOW is fine. I previously argued
against it on numbers that no longer apply:

| Path | 1-hour run (~12 MB) | 20-min run (~4 MB) |
|---|---|---|
| **ESP-NOW via device B** | **~4 min** | **~80 s** |
| USB from device A | ~12 s | ~4 s |
| On-demand Wi-Fi from device A | ~4 s | ~2 s |

**Device B as the everyday path is the right default now.** It's the convenient one — you're
sitting in the car, the laptop is on the passenger seat, and four minutes in the background
is nothing.

Still worth having, in rough order of value:

- **USB from device A** for the impatient case and for recovery. Device A already keeps a
  permanent USB-C port, and exposing the card as **USB Mass Storage** means the laptop just
  mounts a drive with no protocol to write at all — ESP-IDF ships
  `examples/peripherals/usb/device/tusb_msc` doing exactly this over SDMMC. Gate it on
  vehicle-stationary and logging-stopped, since the host owning the filesystem while
  firmware writes to it is its own corruption path.
- **On-demand Wi-Fi** — no longer justified by logging. Its case is now **phase 2 alone**,
  where a 2–8 MB ECU image is 40–160 s over ESP-NOW versus seconds over TCP. Open question
  Q7 goes back to being decided by phase 2, not by this.

Device B also owns: browsing the run index, live logging status, card free space and health,
and dropping a marker remotely.

## Consequences elsewhere

- **Device A BOM gains:** microSD on SDMMC 4-bit (optional but recommended), PCF85063 RTC +
  coin cell, holdup capacitance on 5 V, and a 12 V sense line for brown-out prediction.
- **`signals.yaml` gains a `log_hz` field** per signal.
- **Build order:** logging slots in after step 3 (device A publishing), since it reuses the
  sampling path. The run index is a `ctl` service, so it lands alongside step 5.
