# `slcan` — LAWICEL SLCAN on the Hub

D-038 and MVP-PLAN.md step 1. SLCAN is the generic CAN-tool interface on the Hub's own USB
port: python-can, `slcand` and `can-utils` on Linux, and compatible SavvyCAN setups. It runs
on its own CDC interface, is never wrapped in COBS, and never carries the Console product
protocol.

`Session` turns the bytes a tool sends into calls on [`can::Bus`](../can), and received
frames into LAWICEL lines. It never reaches the controller around `Bus`, so SLCAN transmit is
governed by the Hub's CAN mode and TX gate like every other transmit. SLCAN cannot change the
CAN mode; that is `SetCanMode` on the product interface.

## Command surface

| Command | Does | Answers |
|---|---|---|
| `S0`–`S8` | Sets the bitrate, channel closed | CR, or BELL |
| `O` | Opens. In mode 0 the controller is still listen-only | CR, or BELL |
| `L` | Opens listen-only | CR, or BELL |
| `C` | Closes | CR |
| `t` `T` `r` `R` | Transmit standard, extended, and their remote frames | `z`/`Z` CR, or BELL |
| `F` | Status flags, channel open | `Fhh` CR, or BELL |
| `V` | Version | `Vhhss` CR |
| `N` | Serial number | `Nhhhh` CR |
| `Z0` `Z1` | Receive timestamps off or on | CR, or BELL |

Everything else answers BELL, including `s` custom bit timing and `M`/`m` acceptance filters.
A filter that was acknowledged and then ignored would mislead the tool about what it
receives.

`O` in mode 0 opens a receiving channel instead of failing, because the common tools send
`O` and stop at a refusal. Each transmit command then answers BELL. The Console's interface
probe sends `V` first (`app_console/src/serial/slcan_identification.ts`); the test suite
checks the answer has the form that probe classifies as SLCAN.

## Bounds

A command is at most 26 bytes before its CR (`T`, 8 ID digits, DLC, 16 data digits). A longer
line is discarded up to its CR and answered once with BELL. An output line is at most 31
bytes. Nothing allocates.

## Not thread-safe

The caller serialises `receive_bytes()` and `deliver_frame()`, because both reach `Bus`.
