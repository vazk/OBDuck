# Run logging

> Supersedes the earlier "no" to open question Q5. Logging moves into phase 1 as a device A
> capability, with hardware consequences.

## Yes, log on device A

Device A is the only device that sees raw CAN losslessly. Everything downstream is either
lossy by design (`rt` is a best-effort broadcast) or already decoded to the subscribed
signal set. Logging anywhere else means logging a **degraded copy**, which is exactly the
wrong thing to keep.

It also decouples logging from the radio entirely: no bandwidth ceiling, no dropouts when
you drive out of range, and no dependence on device B being powered.

## Two streams, very different profiles

Log **both**. They serve different purposes and cost wildly different amounts.

| | **Raw CAN** | **Decoded signals** |
|---|---|---|
| Content | Every frame: timestamp, ID, DLC, data, flags | The `rt` signal frames, in engineering units |
| For | Reverse engineering, SavvyCAN replay, finding signals you don't know about yet | Phase 3 log analysis — VE autotune, knock histograms, virtual dyno |
| Rate | ~2,000 frames/s on a busy 500 kbit/s bus | 40 signals at 50 Hz |
| Size | **~40 kB/s ≈ 150 MB/hour** (classic CAN; several hundred MB/hour on a busy CAN-FD bus) | **~9 kB/s ≈ 32 MB/hour** |
| Keep | Selected runs | Everything |

## So: does device A need an SD slot? Yes.

Internal flash cannot do this. A 16 MB part, minus two OTA slots and NVS, leaves roughly
11 MB for data — **about four and a half minutes** of raw CAN. Even a 32 MB part doesn't
change the conclusion. A 32 GB card holds ~200 hours.

### SDMMC, not SPI

On ESP32-S3 the **SDMMC host routes through the GPIO matrix**, so any GPIO works for any SD
signal — unlike the original ESP32, which forced dedicated IO_MUX pins. Use **SDMMC 4-bit**.

Two reasons to prefer it over SD-over-SPI here:

1. SPI2 is already committed to the MCP2518FD. Putting the card on SPI3 would work, but
   you'd be sharing a bus type with the thing that must never be starved.
2. SDMMC is the peripheral designed for this and handles the card protocol properly.
   Throughput is beside the point at 40 kB/s, but robustness isn't.

### Also add an RTC

Device A has no clock and loses time at power-off. Without one, your logs are labelled
"run #47" instead of a date — which is fine for a week and infuriating for a year, and
useless for correlating with video or a dyno sheet. A **PCF85063 plus a coin cell** is about
$0.50 and it's the same part already on the display board. Sync it from the laptop or
device B whenever they're present.

## The risk that actually matters: power-loss corruption

**This is the part that will bite you if you don't design for it.** A car cuts power
abruptly and often — ignition off, a pulled fuse, a battery disconnect. An SD card that
loses power mid-write can corrupt the file, the FAT, or (on cheap cards) the card's own
internal mapping tables, which bricks it outright. This is the standard failure mode of
dashcams and hobby data loggers.

Four mitigations, in order of value:

1. **Holdup capacitance plus early brown-out detection.** Watch the 12 V input through a
   comparator or ADC; when it collapses, you have a few hundred milliseconds on a few tens
   of millifarads of 5 V holdup to finish the current write, close the file, and flush.
   This is the real fix and it is cheap. Everything else is damage limitation.
2. **Pre-allocated, contiguous, fixed-size log segments.** Never grow a file during logging
   and never touch FAT metadata per write — allocate a large file up front and write into
   it. Directory updates happen at segment boundaries and on clean close.
3. **Segment-level sync**, so a crash costs you the current segment and nothing earlier.
4. **Industrial or pSLC cards** rated for automotive temperature. A consumer microSD baking
   under a dashboard is a wear and reliability problem, not just a temperature-spec one.

A raw-partition log structure (skipping FAT entirely) is more crash-proof still, but you
lose "pull the card and open it on a laptop". **FAT plus holdup capacitance is the right
trade** — most of the robustness, all of the convenience.

### The sleep-ordering constraint

D-002's power architecture has the TCAN1043's INH pin gating the buck's enable, so the
system is genuinely unpowered when the vehicle sleeps. **That cut must not race the log
close.** Required ordering:

```
bus goes quiet  ->  A notices  ->  close log, flush, sync  ->  only then permit sleep
```

Getting this backwards means every single ignition-off corrupts the tail of your log. Write
it as an explicit state machine, not as an opportunistic flush.

## The write path

SD cards stall. Internal garbage collection can block a write for **100 ms or more**, with
no warning. Writing synchronously from the CAN receive path would drop frames every time
that happens.

```
CAN RX ISR  ->  ring buffer in PSRAM (a few hundred KB = several seconds of headroom)
                         |
                         v
            writer task, low priority, other core  ->  SDMMC
```

Device A's module has 8 MB PSRAM, so a generous buffer costs nothing. Instrument the
high-water mark and log it — if the buffer ever approaches full, you want to know before
you lose frames rather than after.

**Format:** write a compact fixed-record binary format on the card. Do not format text in
the hot path — `sprintf` at 2,000 frames/s is pure waste. Convert on export to whatever the
tool wants: candump text for `can-utils` and SavvyCAN, Vector ASC, or MF4 for professional
tooling.

## Runs are a first-class concept

Not a rolling log — a **session index** with real metadata:

```
Run {
    run_id, start_utc, duration, odometer/distance
    schema_hash        <- CRITICAL: without it, phase 3 cannot decode this log
    proto_version, fw_version, vehicle_id
    bus_config         (bitrate, FD or classic, which channel)
    size_raw, size_decoded
    markers[]          timestamped annotations
}
```

- **Auto start/stop** on engine state or first bus activity, so you never forget to press
  record.
- **The `schema_hash` in the run header is not optional.** A log recorded under one
  dictionary and replayed under another decodes to silently wrong values — the exact failure
  the versioning invariants exist to prevent. Store it, and refuse to decode a log whose
  dictionary you no longer have.
- **Markers.** A long-press on a display, or a button, stamps "something happened here". The
  `InputEvent` path already exists for this. It is enormously useful during testing and
  costs nothing.

## Retrieval: pulling through device B is the wrong path for raw logs

This is the part of the proposal worth reconsidering. The numbers:

| Path | 150 MB raw log | 11 MB decoded log (20-min run) |
|---|---|---|
| **ESP-NOW via device B** | ~50 minutes | ~3.5 minutes |
| **USB from device A** (CDC or MSC) | ~2–3 minutes | ~10 s |
| **On-demand Wi-Fi from device A** | ~30–75 s | ~4 s |
| Physically pull the card | seconds — but A is under the dash | — |

ESP-NOW tops out around 400 kbit/s. It is an excellent telemetry bus and a poor bulk pipe.

**Two better answers, and you should build both:**

### 1. USB Mass Storage from device A

Device A already keeps a permanent USB-C port (for commissioning, recovery and SLCAN). Add
a mode where it **exposes the SD card as a USB MSC device** — the laptop just mounts it as a
drive, and there is no protocol to write at all. ESP-IDF ships a first-party example
(`examples/peripherals/usb/device/tusb_msc`) doing exactly this with SDMMC as the backing
store.

Guard it: MSC mode only when the vehicle is stationary and logging is stopped, since the
host owning the filesystem while firmware writes to it is a corruption path of its own.

### 2. On-demand Wi-Fi — and this solves a second problem

Device A raises a SoftAP on request; the laptop connects and pulls over TCP/HTTP. Roughly
2–5 MB/s, so a full run comes down in under a minute.

**This is the same mechanism already proposed for phase-2 ECU image transfer** (open question
Q7, still undecided). Bulk log retrieval and multi-megabyte image push are the same problem,
and one `link_wifi_tcp` implementation behind the existing link abstraction serves both.
That's a strong argument for deciding Q7 in favour of building it.

### What device B *is* good for

Not nothing — just not bulk:

- **Browsing the run index** — what runs exist, when, how long, how big. Small, and exactly
  what you want on a phone-sized view or the desktop app.
- **Pulling decoded-signal logs** for short runs. ~3.5 minutes for 20 minutes of driving is
  tolerable when you're sitting in the car and don't want to re-plug a cable.
- **Live status** — logging active, buffer high-water, card free space, card health.
- **Dropping a marker** remotely.

So the flow becomes: browse and trigger from device B, fetch bulk over USB or Wi-Fi.

## Production note: eMMC over microSD

For a production device A, consider soldered **eMMC** instead of a card slot: no connector to
vibrate loose, no card to be removed or counterfeited, wider temperature range, and
controlled part quality. The cost is losing removability and a slightly more complex build.
Prototype with microSD, decide at production.

## Consequences elsewhere

- **Device A BOM gains:** SDMMC card slot (4-bit), PCF85063 RTC + coin cell, holdup
  capacitance on 5 V, and an input-voltage sense line for brown-out prediction.
- **Power the card from a switchable rail** so it's genuinely off in sleep and doesn't
  undermine the sub-1 mA target.
- **Build order:** logging slots in after step 3 (device A publishing) and before step 5
  (`ctl`), since the run index is a `ctl` service.
- **Open question Q7 (ESP-NOW only, or on-demand Wi-Fi) should now be decided yes.**
