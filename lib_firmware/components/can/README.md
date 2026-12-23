# `can` — the Hub's CAN channel and its modes

[`../../../docs/15-can-modes.md`](../../../docs/15-can-modes.md) and
[`../../../PROJECT.md`](../../../PROJECT.md) invariant 5, for the classic-CAN Hub. MVP-PLAN.md
step 1.

## What it defines

| | |
|---|---|
| `Frame`, `Bitrate` | One classic CAN frame; the nine LAWICEL rates, numbered as `S0` to `S8` |
| `Mode` | `LISTEN_ONLY`, `DIAGNOSTIC`, `UNRESTRICTED`. Values match `CanMode` in `schema/control.proto`. Mode 3 has no enumerator: it does not exist in MVP |
| `Gates` | What the hardware and the profile currently allow: the `TX_ENABLE` gate, and the unrestricted-transmit policy |
| `ModeLadder` | Starts in mode 0 and refuses a transmitting mode the gates do not allow. `reconcile()` falls back to mode 0 when they stop allowing it |
| `transmit_permitted()` | The firmware policy: nothing in mode 0, data frames to diagnostic request IDs in mode 1, anything valid in mode 2 |
| `Controller` | The hardware seam. `can_twai` implements it on the ESP32-S3; tests use `FakeController` |
| `Bus` | The only route to the controller. Keeps the mode, the open channel and the controller's listen-only state consistent |

## What this can and cannot enforce

Mode 0 against modes 1 and 2 is enforced **electrically**, by the `TX_ENABLE` OR gate. This
component is not that gate. It refuses to enter a transmitting mode while the gate reads
disabled and falls back when the gate is switched off, so the firmware's state agrees with
the hardware's. A bug here cannot make a gated node transmit.

Mode 1 against mode 2 is **firmware policy and nothing more**. No gate can tell a diagnostic
request from any other frame.

## Two questions decide listen-only

The **mode** is Hub-wide safety state; mode 0 forces listen-only. The **channel** is what a
tool opened; SLCAN `L` asks for listen-only in any mode. The controller is listen-only when
either says so. A mode change while the channel is open restarts the controller, always
stop-then-start, and a failed restart closes the channel rather than leaving it half-set.

## Not thread-safe

`Bus` assumes one caller at a time. The Hub serialises the TinyUSB task and the CAN receive
task with one mutex (`fw_hub/main/hub_main.cpp`).

## Tests

`can_mode_test` pins the ladder, the allowlist and the policy. `can_bus_test` drives `Bus`
over `FakeController`, which records every start, stop and transmit, and counts a transmit
that reaches a stopped or listen-only controller and a start that was not preceded by a stop.
`obduck_can_fake` exports the fake to other components' tests.
