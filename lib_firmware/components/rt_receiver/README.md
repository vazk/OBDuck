# `rt_receiver` — a receiver's view of the Hub's RT

Shared by the receive-only Bridge (`bridge_rx`, step 4b) and the Gauge (`gauge_link`, step 5),
so both decide by one rule. A `radio_session::Receiver` with no send path.

| Rule | How |
|---|---|
| Invariant 1 | The device's provisioned dictionary binds only when the Hub's `ProjectBeacon` names its SHA-256, with the fixed MVP `dict_id`. Another dictionary unbinds it |
| A Gauge's beacon | With `set_expectation()`, `beacon::evaluate_project_beacon()` judges the beacon: project, Hub ID, a revision not lower than its own (D-084), dictionary, channel. Only `CANDIDATE_HUB` binds and offers its link-level source MAC through `take_candidate()`; `OUT_OF_SYNC` unbinds; anything else changes nothing |
| Invariant 2, D-084 | `gauge_ui::SignalSnapshot`. A group is stale once its age exceeds the smallest `max_age_ms` its members declare, and every member is then invalid together |
| A silent Hub | `HUB_SILENCE_MS`, 500 ms without RT, makes every group stale at once (the snapshot's silence limit) |
| The Hub's clock | A group's Hub age is its reported age plus the gap between its frame and the newest one. A frame older than the newest from the same Hub boot is dropped |
| A Hub restart, D-086 | A binding is scoped to the epoch its beacon came under. A frame from the Hub under another epoch forgets every value, goes back to waiting for the Hub and moves the binding generation; an RT frame doing so is dropped. Only a beacon from the new epoch binds again |
| Only the Hub | Frames from a logical address other than 0x01 are counted and ignored |

Not thread-safe: the device serialises the upcalls and the readers.
