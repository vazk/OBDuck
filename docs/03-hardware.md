# Hardware

## Scope

This document covers the hardware family, not one universal BOM. Device A has a supervised
MVP prototype, an automotive classic-CAN V1 product, and a conditional CAN-FD variant for a
future vehicle that requires it. Parts included in one variant are not mandatory in all
others. Device D and a wired display link are conditional extensions, not current-rollout
hardware.

## ESP32-S3 peripheral budget

What you actually have per chip (relevant subset):

| Peripheral | Count | Notes |
|---|---|---|
| CPU | 2 × Xtensa LX7 @ 240 MHz | Pin LVGL to one core, radio/CAN to the other |
| Wi-Fi | 802.11 b/g/n 2.4 GHz | ESP-NOW rides on this |
| BLE | 5.0 | Useful for provisioning fallback / phone app |
| **TWAI (CAN)** | **1** | **Classic CAN 2.0 only — no FD.** Needs external transceiver |
| USB OTG | 1 | Full-speed 12 Mbit/s, device *or* host, not both |
| USB Serial/JTAG | 1 | Separate from OTG; free console + debug |
| UART | 3 | UART0/1/2 |
| SPI (general) | 2 | SPI2/SPI3; AMOLED QSPI eats one |
| I2C | 2 | |
| I2S | 2 | |
| LCD_CAM | 1 | i80 / RGB parallel; not used by QSPI AMOLED |
| PSRAM | up to 8/16 MB | **Mandatory for the AMOLED framebuffer** |

Two consequences worth internalising:

- **One CAN controller.** If you want simultaneous access to two vehicle buses (common
  when the diagnostic bus and the powertrain bus differ), you need an external controller.
- **The USB OTG port is either a device or a host, not both.** Device B is a USB *device*.
  A type-C display cannot simultaneously be a USB device to the laptop and a USB host to
  the next display in the chain — which is one reason the chain should not use USB.

## Device A — Hub

```
OBD-II DA-15 (J1962)
  pin 16 (+12V) ──> reverse-polarity + TVS ──> buck ──> 5V ──> LDO ──> 3V3
  pin 4/5 (GND)
  pin 6/14 (CAN H/L) ──> transceiver ──> MCU
```

**Power.** This is the part people get wrong. Requirements: 9–16 V nominal, survive load
dump and cold crank, **very low quiescent current** (see R-04).

> **Correction (D-023): TPS62840 accepts only 1.8–6.5 V** and cannot sit on an automotive
> battery rail. An earlier draft listed it among 12 V candidates; that was wrong. It is a
> downstream part at most.

Wide-Vin, low-Iq candidates: **LM5164** (100 V, ~10.5 µA Iq), TPS62933 (3.8–30 V),
LMR33630. Add a bidirectional TVS plus a series reverse-polarity FET on the 12 V input, and
**do not fit an always-on power LED**. Target < 1 mA asleep.

**Part selection is not a design.** Before PCB, write down the test requirements rather
than picking plausible parts: **ISO 7637-2** (transients), **ISO 16750-2** (load dump, cold
crank, jump start, reverse battery), **CISPR 25** (EMI), **ISO 10605** (ESD), plus fusing
and wake-storm behaviour. TI's [TIDA-00699](https://www.ti.com/tool/TIDA-00699) shows the
scope of what qualification actually involves.

### Device A hardware variants

| Variant | CAN controller/transceiver | Purpose |
|---|---|---|
| MVP prototype | ESP32-S3-MINI Nano S3-N16R8 internal TWAI + SN65HVD230 | Supervised 2014 STI bring-up only; not an always-powered automotive product. |
| V1 classic-CAN product | Internal TWAI + automotive-qualified, wake-capable transceiver/power design; TCAN1043-Q1 is the current candidate | Durable installed 2014 STI product without an external CAN controller. |
| Conditional CAN-FD A | MCP2518FD (or selected equivalent) + appropriate FD-capable automotive transceiver | Added for a named target whose bus requires CAN FD or a second CAN channel. |
| Conditional legacy-diagnostic A | Target-specific K-line, J1850, or OEM electrical interface plus its protocol driver | Added only for a named older vehicle; a `VehicleProfile` alone cannot supply a missing physical layer. |

D-001/D-002 record the FD-capable direction and automotive power reasoning; D-035 scopes
that hardware to the conditional variant rather than every A revision. The V1 PCB should
not pay the SPI, GPIO, driver, and validation cost merely as insurance.

SLCAN applies only to CAN-capable A variants. A later non-CAN diagnostic variant still uses
the Console product protocol for configuration and decoded data, but needs a transport-aware
PC tooling path selected for that named vehicle rather than pretending the link is CAN.

The **SN65HVD230/232 is prototype-only**: it is classic-CAN-only, lacks the desired
automotive wake/power behavior, and is not accepted for a permanently installed product.
It must not be copied into the FD variant.

The selected MVP controller is the **ESP32-S3-MINI Nano development board, S3-N16R8**
(16 MB flash, 8 MB PSRAM). Record its exact vendor/revision, schematic, GPIO labels, USB
wiring, strapping-pin state, and PSRAM mode in the MVP pin-budget artifact before wiring the
CAN gate or SD breakout; similar “Nano” boards are not assumed pin-compatible.

TCAN1043-Q1 remains attractive for the automotive V1/FD designs because of **INH**:

```
CAN bus ──> TCAN1043 ──INH──> buck EN
                          └─> buck OFF while the vehicle sleeps
   wake-up pattern on bus ──> INH asserts ──> buck starts ──> ESP32 boots
```

That collapses the dongle's parasitic draw (R-04) to the transceiver's own sleep current,
rather than "ESP32 in deep sleep with the buck, the transceiver and everything else still
powered". It is a materially better power architecture than gating things in firmware, and
worth the 14-pin package and two extra GPIOs.

- 14-pin SOIC/VSON, VIO 2.8–5.5 V, ±58 V bus fault (±70 V on `H` variants).
- 2 Mbit/s base part; specify the **`-G` variant for a 5 Mbit/s FD data phase**.
- Standby *and* sleep modes, local and remote (ISO 11898-2:2016 WUP) wake.

Regardless of part:

- **No 120 Ω termination on the dongle** (R-10). If your dev board has one, cut it.
- Add a "silent/listen-only" capability — both TWAI and the conditional MCP2518FD have
  listen-only modes; use it as the power-on default so the device physically cannot disturb
  the bus before you mean it to.

**Write controls.** `TX_ENABLE` electrically gates TXD and is the only hardware boundary
that can make A unable to transmit. The separate `PROGRAM_ENABLE` control is a guarded
physical switch sensed by firmware. Programming requires a fresh OFF-to-ON transition for
the current staged package; booting with it on grants nothing. Firmware boots read-only,
always, and phase-2 flashing additionally requires an ECU-image-key authorisation verified
on A. See [`15-can-modes.md`](15-can-modes.md).

**Storage and clock (D-015).** Run logging lives here, so device A also carries:

- **microSD on SDMMC 4-bit.** On ESP32-S3 the SDMMC host routes through the GPIO matrix, so
  any GPIO works — no IO_MUX constraint. It also avoids contention with an MCP2518FD on the
  conditional FD board. Power it from a switchable rail so it's genuinely off in sleep.
  Recommended but, since D-016 dropped always-on raw logging, no longer arithmetically
  forced—internal flash
  holds ~55 minutes. Fit it for history and for raw-capture dumps.
- **PCF85063 RTC + coin cell**, so logs carry wall-clock time across power cycles.
- **Holdup capacitance on 5 V plus an input-voltage sense line.** A car cuts power abruptly;
  a card that loses power mid-write can corrupt itself. A few hundred milliseconds of holdup
  is what lets the log close cleanly. See [`13-logging.md`](13-logging.md).
- For production, consider soldered **eMMC** instead of a card slot — no connector to
  vibrate loose, wider temperature range, controlled part quality.

## GPIO budget for the CAN-FD-capable A variant

First pass, to be confirmed against the schematic:

| Function | Pins |
|---|---|
| MCP2518FD (SCK, MOSI, MISO, CS, INT) | 5 |
| SDMMC 4-bit (CLK, CMD, D0–D3) | 6 |
| TCAN1043 (TXD, RXD, STB, EN, nINH sense, WAKE) | 6 |
| Internal TWAI + 2nd transceiver | 2–3 |
| I²C for RTC (SDA, SCL, INT) | 3 |
| USB D+/D− (GPIO19/20, fixed) | 2 |
| `TX_ENABLE` sense, `PROGRAM_ENABLE` sense | 2 |
| VBAT sense (ADC), status LED | 2 |
| **Total** | **~28** |

A WROOM-1 with octal PSRAM leaves roughly **31 usable GPIOs** (GPIO33–37 go to PSRAM), minus
strapping-pin constraints on GPIO0/3/45/46. Feasible but tight. **The second CAN channel is
the first thing to cut** if pins run short.

The V1 classic-CAN board omits MCP2518FD and the second CAN channel, so it must get its own
smaller pin table before schematic capture rather than inheriting this worst-case budget.

## Device B — Bridge

The MVP/V1 development hardware reuses the **ESP32-S3-MINI Nano S3-N16R8** selected for
device A. B does not populate A's CAN transceiver, TX gate, SD, or vehicle-power wiring; the
shared board choice reduces bring-up and lets the second board serve as the protocol-bench
peer before B enters the product rollout. A later production B may use a smaller custom PCB
without changing its software role.

**USB class choice.** Start with **CDC-ACM** via TinyUSB: driverless on Windows 10+,
macOS and Linux, and `node-serialport` in Electron talks to it with no native module
headaches. If you later need more throughput or want to avoid CDC's flow-control quirks,
add a **vendor interface with MS OS 2.0 descriptors** so Windows binds WinUSB automatically
and use WebUSB/libusb — but do not start there.

**SLCAN belongs on device A, not here.** Device B has no CAN hardware and never touches a
vehicle bus. Device A speaks LAWICEL SLCAN over a dedicated logical USB-CDC interface on its
own USB-C port, which buys Linux `slcand`/`can-utils`, python-can, and compatible SavvyCAN
setups. The Console's COBS-framed product protocol remains a separate logical interface;
neither protocol is multiplexed inside the other. Raw CAN transmit requires CAN **mode 2**
(unrestricted transmit)—see [`15-can-modes.md`](15-can-modes.md). GVRET is deferred unless a
measured SavvyCAN-platform or throughput need justifies a second CAN-tool protocol.

**V1 control and object-transfer role.** Device B is a courier for the Console, not an
independent authority. It opens encrypted pairwise `ctl` streams directly to A or C. Display
bundles go B→C without routing through A; later ECU packages go B→A for staging, but B cannot
authorize a vehicle write. In V1 it also scans the fixed commissioning channel and forwards
opaque PAKE traffic between Electron and a C in physical provisioning mode; it never receives
the displayed code or project administration key. See
[`16-v1-wireless-provisioning.md`](16-v1-wireless-provisioning.md).

The end-system direction permits a later standalone B with a display and storage. It may
host project-administrator credentials only after an explicit transfer; that does not add
CAN hardware or make authority inherent in the B board.

## Device C — Gauge

> **Current MVP/V1 reference (D-006, D-071): Waveshare ESP32-S3-Touch-AMOLED-1.43.**
> It ships with either an **SH8601** or a **CO5300** panel controller, and **FT3168** touch.
> Board notes, pinout caveats and the graphics budget are in
> [`10-display-ui.md`](10-display-ui.md).

This selects the current display implementation, not an eternal end-system vendor lock. A
later C revision may change module/panel if it preserves the display contract, performance,
recovery path, and environmental requirements.

MVP/V1 supports this board's two panel controllers, chosen at boot from the panel's ID as the
vendor's demo does, and refuses any other (D-071). It does not add drivers for similarly named
boards: a different module is a later C hardware variant with its own board-support component
and qualification.

**Graphics budget.** 466 × 466 × 2 B = **434 KB** per full frame. Plan:
- PSRAM framebuffer(s), DMA transfers, LVGL 9 with partial/dirty-rect refresh.
- Two partial buffers of ~1/10 screen in *internal* SRAM beats one full buffer in PSRAM
  for a gauge UI, because PSRAM bandwidth is the constraint, not memory size.
- Design gauges as small dirty regions from the start (R-08).
- Implement pixel-shift anti-burn-in before you have 100 hours on a panel, not after.

**Asset staging.** Backgrounds, layouts, palettes and gauge styles arrive from B as typed
display bundles over pairwise `ctl`. Store them in an inactive flash data partition or SD
slot, enforce encoded and decoded size limits, verify the whole-object hash, then switch the
active bundle atomically. A failed transfer must leave the previous UI usable.

**V1 provisioning and recovery.** A production display may omit a user-accessible USB-C
connector. It needs a recessed, debounced provisioning button and uses the display for a
fresh one-time code and visible countdown. The button must be operable without opening the
powered enclosure but difficult to trigger accidentally. A separate long held-at-boot
gesture performs factory re-home; ordinary provision/repair mode must never erase project
keys.

Omitting the connector does not mean omitting factory access. Retain concealed fixture/pogo
pads for power, ground, UART TX/RX, EN, BOOT, and preferably JTAG. Signed OTA with rollback
is the normal field-recovery path; these pads are for manufacture, bring-up, and last-resort
recovery.

**Default direct-radio variant (D-022).** Displays subscribe over ESP-NOW independently—no
wired bus, head node, or position discovery in MVP/V1. They need power only. The wired design
below is retained as the option if RF testing ever justifies a fallback; see
[`archive/06-daisy-chain.md`](archive/06-daisy-chain.md), and note the POS bug recorded there.
Five conductors, *if revisited*:

```
  1  GND
  2  +12V        bussed; each display has its own local buck
  3  CAN_H       bussed
  4  CAN_L       bussed
  5  POS         daisy-chained (OUT of node k -> IN of node k+1), for position discovery
```

If the wired fallback is ever activated, each display variant would add a **TCAN1044V**
(8-pin, VIO drives 3.3 V logic directly, 8 Mbit/s, ±58 V) on its otherwise-idle internal
TWAI. The normal ESP-NOW C hardware does not fit this transceiver.

**Power: distribute 12 V, not 5 V.** Eight AMOLED displays at ~250 mA each is ~2 A at 5 V
— too much to push through a shared harness, and the voltage drop will bite you at the far
end. At 12 V the same load is ~1 A total and each node bucks locally. This is the single
most likely source of "it works on the bench, it's flaky in the car".

For that conditional wired variant, fit **termination (120 Ω) at the two physical ends of
the display bus only**—the opposite of device A, which taps an already-terminated vehicle
bus.

## Optional future device D — TPMS service tool

CC1101 (sub-GHz transceiver, SPI, does 315 *and* 433 MHz, TX-capable) is the usual choice
over an SX127x for TPMS because the modulation formats are simple OOK/FSK and CC1101's
raw-mode is well documented. Port decoders from `rtl_433` for the sensor families you
care about.

Passive capture works only while a sensor is transmitting. A reliable per-wheel service
workflow may therefore add a **125 kHz LF trigger coil** and driver to wake the nearby
sensor. That is activation, not permission to modify the sensor or vehicle.

The tool sends a bounded observation—sensor ID, protocol, capture confidence, and optional
wheel label—to the Console through B, or stages it at A. The Console asks the operator to
confirm the mapping; A alone performs the car-specific diagnostic operation that registers
the IDs in the ECU. D has no raw-CAN or ECU-write permission. This remains unscheduled and
is not a prerequisite for ECU work.

## Bench setup you will want regardless

- A **CAN bus simulator or a junkyard ECU on a bench harness.** Do not develop against
  your own car. An ECU + ignition switch + 12 V supply on a board is a weekend and saves
  you months.
- A **USB power meter** or, better, a bench supply with µA resolution, for R-04.
- A **logic analyser** for CAN/SPI/QSPI bring-up and any later wired display-link experiment.
- `SavvyCAN` + a known-good USB CAN adapter as a reference to check your device A against.
