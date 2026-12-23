# MVP Hub pin budget

The step 1 artifact required by [`../../rollout/MVP-PLAN.md`](../../rollout/MVP-PLAN.md)
§ *Step 1* and [`../../docs/03-hardware.md`](../../docs/03-hardware.md). It is incomplete.
Only the CAN pair is assigned, and the breakout's termination is checked. Every row marked
*not recorded* must be filled from the board's schematic and checked on the unit before the
TX gate or the SD breakout is wired.

## Board

| | Value |
|---|---|
| Board | ESP32-S3-MINI Nano development board, S3-N16R8 |
| Vendor and revision | *not recorded* |
| Schematic | *not recorded* |
| Flash / PSRAM | 16 MB flash, 8 MB octal PSRAM |
| PSRAM mode | Embedded in the chip: esptool reports `Embedded PSRAM 8MB (AP_3v3)` on an ESP32-S3 (QFN56) revision v0.2 (2026-12-22) |
| USB wiring | Native USB on GPIO19/20, with no USB-UART bridge: the ROM's USB-Serial-JTAG enumerates on the USB-C in download mode (2026-12-22) |
| Strapping-pin state | *not recorded* |
| Onboard 120 Ω on the CAN breakout | None fitted (checked on the unit, 2026-10-25) |

## Assignments

| Signal | GPIO | Direction | Notes |
|---|---|---|---|
| TWAI TX → SN65HVD230 `D` (through the `TX_ENABLE` gate) | 4 | out | Routed by the GPIO matrix; not a strapping, flash, PSRAM or USB pin. Not wired to anything else on the board (checked on the unit, 2026-10-25) |
| TWAI RX ← SN65HVD230 `R` | 5 | in | Same |
| `TX_ENABLE` | — | — | Unassigned. The OR gate (SN74LVC1G32) is not on hand |
| SDMMC 4-bit (CLK, CMD, D0–D3) | — | — | Unassigned. Step 8 |
| RTC I²C | — | — | Unassigned |

## Pins that are not available

| GPIO | Reason |
|---|---|
| 0, 3, 45, 46 | Strapping pins |
| 19, 20 | USB D−/D+ |
| 26–32 | SPI flash |
| 33–37 | Octal PSRAM on an R8 module |
| 43, 44 | UART0 console, if the board routes it |

GPIO4 and GPIO5 are ADC1 channels. ADC2 cannot be used while the radio is running, so if a
later revision senses VBAT on the ADC, it needs one of the other ADC1 pins (GPIO1, 2, 6–10).
