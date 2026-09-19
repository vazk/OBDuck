# Hardware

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

## Device A — OBD-II bridge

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

**CAN controller (decided, D-001).** **MCP2518FD on SPI2** is the primary channel —
classic CAN *and* CAN FD. The internal TWAI is wired to a second transceiver as a spare
or second-bus channel. This eliminates R-01 outright and costs about $3.

**CAN transceiver (decided, D-002): TCAN1043-Q1.** The MCP2518FD is a *controller*; it
still needs a transceiver, so yes — a TCAN10xx-class part is required.

Note what this rules out: **SN65HVD230/232 is classic-CAN only (~1 Mbit/s)** and cannot
be used on an FD-capable design, despite being the part in most ESP32 CAN reference
designs including RejsaCAN. Don't copy that choice across.

TCAN1043-Q1 over the cheaper 8-pin TCAN1044V here for one reason: **the INH output**.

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
- Add a "silent/listen-only" capability — both TWAI and the MCP2518FD have listen-only
  modes; use it as the power-on default so the device physically cannot disturb the bus
  before you mean it to.

**Write-enable.** A physical jumper or momentary button that gates TX. Firmware boots
read-only, always. Phase 2 flashing additionally requires a host-signed authorisation.

**Storage and clock (D-015).** Run logging lives here, so device A also carries:

- **microSD on SDMMC 4-bit.** On ESP32-S3 the SDMMC host routes through the GPIO matrix, so
  any GPIO works — no IO_MUX constraint. Not SD-over-SPI: SPI2 belongs to the MCP2518FD.
  Power it from a switchable rail so it's genuinely off in sleep. Recommended but, since
  D-016 dropped always-on raw logging, no longer arithmetically forced — internal flash
  holds ~55 minutes. Fit it for history and for raw-capture dumps.
- **PCF85063 RTC + coin cell**, so logs carry wall-clock time across power cycles.
- **Holdup capacitance on 5 V plus an input-voltage sense line.** A car cuts power abruptly;
  a card that loses power mid-write can corrupt itself. A few hundred milliseconds of holdup
  is what lets the log close cleanly. See [`13-logging.md`](13-logging.md).
- For production, consider soldered **eMMC** instead of a card slot — no connector to
  vibrate loose, wider temperature range, controlled part quality.

## GPIO budget for device A — do this before PCB design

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

## Device B — USB host link

Simplest board in the system: any ESP32-S3 module with native USB broken out
(ESP32-S3-DevKitC-1, or a bare WROOM-1 + USB-C).

**USB class choice.** Start with **CDC-ACM** via TinyUSB: driverless on Windows 10+,
macOS and Linux, and `node-serialport` in Electron talks to it with no native module
headaches. If you later need more throughput or want to avoid CDC's flow-control quirks,
add a **vendor interface with MS OS 2.0 descriptors** so Windows binds WinUSB automatically
and use WebUSB/libusb — but do not start there.

**SLCAN/GVRET belongs on device A, not here.** Device B has no CAN hardware and never
touches a vehicle bus. Device A speaks SLCAN (LAWICEL) and GVRET over *its own* USB-C port,
which is what buys you SavvyCAN, `can-utils` via `slcand`, and python-can. `ESP32RET` is a
working reference implementation of GVRET on ESP32. Note this requires CAN **mode 2**
(unrestricted transmit) — see [`15-can-modes.md`](15-can-modes.md).

**Provisioning role (revised, D-013).** Device B *issues* membership certificates on behalf
of the owner key; the **owner** is an offline signing key and the **manager** is device A.
The physical act of plugging a new
device into the laptop over USB *is* the authorisation gesture (see `05-security.md`).

## Device C — AMOLED display

> **DECIDED (D-006): Waveshare ESP32-S3-Touch-AMOLED-1.43** for prototype and production.
> Driver is **SH8601** with **FT3168** touch (not CO5300/CST820 — that pairing is on other
> Waveshare AMOLED variants; verify by reading the panel ID at bringup). Board notes, pinout
> caveats and the graphics budget are in [`10-display-ui.md`](10-display-ui.md).

**Panel/board options** (all 466×466 round, QSPI, PSRAM on board) — kept for reference:

| Board | Panel driver | Touch | Notes |
|---|---|---|---|
| Waveshare ESP32-S3-Touch-AMOLED-1.43 | CO5300 | CST820 | IMU on board |
| Waveshare ESP32-S3-Touch-AMOLED-1.75 | CO5300 | CST9217 | Dual mic |
| Waveshare ESP32-S3-Touch-AMOLED-1.32 | CO5300 | CST820 | Smallest |
| LilyGO T-Display-S3-AMOLED-1.43/1.75 | SH8601 | — | Battery connector |
| LilyGO T-Display-S3 AMOLED (1.91") | RM67162 | — | 536×240 rectangular |

Pick **one** driver family and stick to it — CO5300 and SH8601 are similar but not
identical, and supporting both doubles your panel-bringup work for no benefit. The
Waveshare CO5300 boards have the better-maintained ESP-IDF/BSP path today.

**Graphics budget.** 466 × 466 × 2 B = **434 KB** per full frame. Plan:
- PSRAM framebuffer(s), DMA transfers, LVGL 9 with partial/dirty-rect refresh.
- Two partial buffers of ~1/10 screen in *internal* SRAM beats one full buffer in PSRAM
  for a gauge UI, because PSRAM bandwidth is the constraint, not memory size.
- Design gauges as small dirty regions from the start (R-08).
- Implement pixel-shift anti-burn-in before you have 100 hours on a panel, not after.

**No data connector (D-022).** Displays subscribe over ESP-NOW independently — no wired bus,
no head node, no position discovery. They need power only. The wired design below is retained
as the option if RF testing ever justifies a fallback; see
[`archive/06-daisy-chain.md`](archive/06-daisy-chain.md), and note the POS bug recorded there.
Five conductors, *if revisited*:

```
  1  GND
  2  +12V        bussed; each display has its own local buck
  3  CAN_H       bussed
  4  CAN_L       bussed
  5  POS         daisy-chained (OUT of node k -> IN of node k+1), for position discovery
```

Each display needs a **TCAN1044V** (8-pin, VIO drives 3.3 V logic directly, 8 Mbit/s,
±58 V) on its otherwise-idle internal TWAI. No INH needed — displays aren't parasitically
powered.

**Power: distribute 12 V, not 5 V.** Eight AMOLED displays at ~250 mA each is ~2 A at 5 V
— too much to push down a chained cable, and the voltage drop will bite you at the far
end. At 12 V the same load is ~1 A total and each node bucks locally. This is the single
most likely source of "it works on the bench, it's flaky in the car".

Fit **termination (120 Ω) at the two physical ends of the display bus only** — the
opposite of the rule for device A, which taps an already-terminated vehicle bus.

## Device D — TPMS (phase 2)

CC1101 (sub-GHz transceiver, SPI, does 315 *and* 433 MHz, TX-capable) is the usual choice
over an SX127x for TPMS because the modulation formats are simple OOK/FSK and CC1101's
raw-mode is well documented. Port decoders from `rtl_433` for the sensor families you
care about.

For *programming* sensors you additionally need a **125 kHz LF activation coil** and a
driver — this is a separate, significant sub-project. Scope "read" first.

## Bench setup you will want regardless

- A **CAN bus simulator or a junkyard ECU on a bench harness.** Do not develop against
  your own car. An ECU + ignition switch + 12 V supply on a board is a weekend and saves
  you months.
- A **USB power meter** or, better, a bench supply with µA resolution, for R-04.
- A **logic analyser** for the chain link and QSPI bringup.
- `SavvyCAN` + a known-good USB CAN adapter as a reference to check your device A against.
