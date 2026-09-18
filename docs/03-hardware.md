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
dump and cold crank, **very low quiescent current** (see R-04). Pick a synchronous buck
with a low-Iq mode (e.g. TPS62840/TPS62125-class, or an automotive part like the LM5164 /
MP2338 family), add a bidirectional TVS (SMBJ26CA-ish) plus a series reverse-polarity
FET on the 12 V input, and **do not fit an always-on power LED**. Target < 1 mA asleep.

**CAN transceiver.** Options: SN65HVD230/232 (3.3 V, well proven, used by RejsaCAN),
TJA1051T/3 (has a VIO pin for 3.3 V logic, 5 V bus side — better common-mode behaviour),
or MCP2562FD if you go FD. Whichever you pick:

- **No 120 Ω termination on the dongle** (R-10). If your dev board has one, cut it.
- Add a "silent/listen-only" capability — TWAI has a listen-only mode; use it as the
  power-on default so the device physically cannot disturb the bus before you mean it to.

**CAN controller decision.** Recommended: **MCP2518FD on SPI2** as the primary channel
(classic + FD), internal TWAI wired to an optional second transceiver as a spare. This
costs about $3 and eliminates R-01 entirely.

**Write-enable.** A physical jumper or momentary button that gates TX. Firmware boots
read-only, always. Phase 2 flashing additionally requires a host-signed authorisation.

## Device B — USB host link

Simplest board in the system: any ESP32-S3 module with native USB broken out
(ESP32-S3-DevKitC-1, or a bare WROOM-1 + USB-C).

**USB class choice.** Start with **CDC-ACM** via TinyUSB: driverless on Windows 10+,
macOS and Linux, and `node-serialport` in Electron talks to it with no native module
headaches. If you later need more throughput or want to avoid CDC's flow-control quirks,
add a **vendor interface with MS OS 2.0 descriptors** so Windows binds WinUSB automatically
and use WebUSB/libusb — but do not start there.

**Bonus worth taking:** also implement **SLCAN (LAWICEL)** and/or **GVRET** framing on a
second CDC interface or behind a mode switch. That instantly buys you SavvyCAN, `can-utils`
via `slcand`, and python-can — an enormous amount of free tooling for reverse-engineering
your car, without waiting for your Electron app to be good. `ESP32RET` is a working
reference implementation of GVRET on ESP32.

**Provisioning role.** Device B is the network owner. The physical act of plugging a new
device into the laptop over USB *is* the authorisation gesture (see `05-security.md`).

## Device C — AMOLED display

**Panel/board options** (all 466×466 round, QSPI, PSRAM on board):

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

**Chain connector.** See `06-daisy-chain.md`. Reserve 5 pins: `GND`, `CHAIN_TX`,
`CHAIN_RX`, `PRESENCE`, `VBUS/5V`.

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
