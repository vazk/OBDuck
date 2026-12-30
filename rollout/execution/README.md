# Execution plan

The task-level breakdown beneath [`../MVP-PLAN.md`](../MVP-PLAN.md) and [`../V1.md`](../V1.md),
written on 2026-12-23 from the handover's *What is left*.

These files decide nothing and change no scope:

- a decision is a `D-nnn` in [`../../docs/00-decisions.md`](../../docs/00-decisions.md);
- scope and exit criteria stay in `MVP-PLAN.md` and `V1.md`;
- a task marked **Decide** is a question for the owner, listed with a recommendation.

| File | Covers |
|---|---|
| [`01-ctl-transport.md`](01-ctl-transport.md) | WP1: D-077 to D-079, the ctl transport, the radio runner and receive queues, dispatch, Echo, the bench's ctl roles, and the board run. Closes the pairwise half of step 4. Revised after [`01-ctl-transport-review.md`](01-ctl-transport-review.md) |
| [`02-mvp-remaining.md`](02-mvp-remaining.md) | WP2 to WP12: closing steps 4 and 4b, steps 5, 2, 1, 6, 7, 8 and 9, installing a layout, smaller items, parts |
| [`03-v1-bridge-courier.md`](03-v1-bridge-courier.md) | V1-B0 to V1-B7: the Bridge as courier. Planned now and built after MVP acceptance |
| [`04-gauge-v2.md`](04-gauge-v2.md) | GV0 to GV11: display bundle format 2 (D-100), the compiled Gauge styles, the Console's gauge designer and the 1.75 inch board. Built on `feat/gaugev2`; its rollout placement is open |
| [`04-gauge-v2-handoff.md`](04-gauge-v2-handoff.md) | Where Gauge v2 stands on `feat/gaugev2`, how to build, run and flash it, and the remaining steps in order |
| [`05-v1-handoff.md`](05-v1-handoff.md) | For a development agent starting V1: what to build first (the V1 message code, the Bridge's radio groundwork), what to draft for the owner, what is blocked on the owner, and how work lands |
| [`console-ux-redesign.md`](console-ux-redesign.md) | The Console's UI review and the structure the owner approved on 2026-12-28, being built on `feat/gaugev2` |

## Order

```mermaid
flowchart TD
    WP2a["WP2 report-tool fixes"] --> WP1b["WP1 bench roles and board run"]
    WP1a["WP1 D-077, transport, dispatch (host)"] --> WP1b
    WP1b --> WP2b["WP2 one-hour run, R4 record"]
    WP3["WP3 Hub switch-off"]
    WP1b --> WP4["WP4 step 5 on the simulated source"]
    WP4 --> WP5["WP5 step 2 at the car, real signals"]
    WP5 --> WP7["WP7 G2 and step 6 Console"]
    WP7 --> WP8["WP8 step 7 commands"]
    WP8 --> WP11["WP11 layout install"]
    WP8 --> WP9["WP9 step 8 logging"]
    WP9 --> WP10["WP10 step 9 in the car"]
    WP11 --> WP10
    WP6["WP6 step 1 transmit"] --> WP10
    WP10 --> V1["V1-B0 onward"]
```

What blocks each package:

| Package | Blocked by |
|---|---|
| WP1 host work, WP2 report-tool fixes | Nothing. In progress |
| WP1 board run | The Gauge back on USB (physical) |
| WP2 one-hour run | Boards free for 65 minutes; nobody needs to be there |
| WP3 | The owner switching the Hub off |
| WP4 | WP1; four decisions; both Gauges powered |
| WP5 | The owner at the car |
| WP6 | Parts: the OR gate and a reference USB-CAN adapter |
| WP9 | Parts: the microSD breakout |
| WP10 | Parts: a third Gauge |

## How work lands

- One commit per finished piece on `main`, after `make ci` passes with no warnings and no
  skipped check.
- The same commit updates the status documents together: this directory's checkboxes,
  [`../HANDOVER.md`](../HANDOVER.md), [`../MVP-PLAN-implementation-notes.md`](../MVP-PLAN-implementation-notes.md),
  and the step's status paragraph in `MVP-PLAN.md`.
- Each new test is seen failing before the code passes it.
- Hardware runs are driven from the laptop: `tools/flash_board.py` by MAC, `bench.py` on a
  timetable. Physical steps are asked for when they are needed.
