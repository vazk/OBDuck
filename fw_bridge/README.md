# `fw_bridge` — Bridge firmware (device B)

Thin ESP-IDF application for the **Bridge**: a radio-to-USB courier for the Console with no
CAN hardware and no inherent authority. See D-042 and D-043 for the naming.

**MVP builds a receive-only version, step 4b of
[`../rollout/MVP-PLAN.md`](../rollout/MVP-PLAN.md) (D-069).** It receives the Hub's RT
broadcast and serves the decoded telemetry to the Console over USB. It transmits nothing on
the radio and relays nothing. Nothing is built here yet; the protocol bench comes first, and
its second board is this hardware. The full courier is V1, in
[`../rollout/V1.md`](../rollout/V1.md).

In V1 this target may relay an end-to-end authenticated Console command, but its ordinary
Bridge credential cannot originate one. A later standalone Controller is a separate role
with an explicit credential and permission grant.
