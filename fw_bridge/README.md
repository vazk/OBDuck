# `fw_bridge` — Bridge firmware (device B)

Thin ESP-IDF application for the **Bridge**: a radio-to-USB courier for the Console with no
CAN hardware and no inherent authority. See D-042 and D-043 for the naming.

**Not an MVP deliverable — V1.** [`../rollout/MVP.md`](../rollout/MVP.md) lists "no device B"
as an explicit non-goal, and the protocol bench's second board runs test-peer firmware, not
this application. Scope is in [`../rollout/V1.md`](../rollout/V1.md).

The directory exists so the target naming is settled and unambiguous, not as an invitation to
start building it.

In V1 this target may relay an end-to-end authenticated Console command, but its ordinary
Bridge credential cannot originate one. A later standalone Controller is a separate role
with an explicit credential and permission grant.
