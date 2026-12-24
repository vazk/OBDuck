# `bridge_rx` — the receive-only Bridge's view of the Hub's RT

MVP step 4b (D-069). The session has already authenticated every frame under the provisioned
broadcast key, refused replays and decoded the body. `rt_receiver::HubReceiver`, which the Gauge
shares, decides which frames count and keeps the latest value and per-group freshness; this
component adds the Console's `TelemetryEvent`. It has no send path.

| Rule | How |
|---|---|
| Invariant 1 | The Bridge's own provisioned dictionary binds only when the Hub's `ProjectBeacon` names its SHA-256 (with the fixed MVP `dict_id`). A beacon naming another dictionary unbinds it and shows nothing |
| Invariant 2 | `gauge_ui::SignalSnapshot`, the rules a Gauge renders by, D-063 included. A group is stale once its age exceeds the smallest `max_age_ms` its members declare, and then every member is invalid together (D-084); an invalid signal carries zero, never its last value |
| A silent Hub | No RT frame for `HUB_SILENCE_MS` (500 ms, step 4b's exit) makes everything stale at once, because a slow group's declared age can be longer |
| The Hub's clock | `monotonic_us` is the newest frame's `t_us`; a group's `age_ms` is the Hub's reported age plus the gap between its frame and the newest one, both on the Hub's clock. The Bridge's clock decides staleness only |
| Latest value wins | A frame older than the newest from the same Hub boot is dropped. A new epoch is a Hub restart: everything it said before is forgotten, and nothing is shown until the new boot's beacon binds the dictionary again (D-086) |
| Only the Hub | Frames from a logical address other than the Hub's (0x01) are counted and ignored |

It does not compare the Hub's project revision with its own: whether revisions must match
between devices is an open question, and nothing here depends on it.

Not thread-safe: the application serialises the radio's upcalls and the event builder.

`bridge_rx_test` drives the Hub's real `rt_publisher` into it over `link_loopback` with the
committed dictionary: binding, the Hub's times and ages unchanged, a held group going stale
while the others update, a switched-off Hub within 500 ms, loss, duplication and corruption
with an independent oracle that no shown value is older than its `max_age_ms`, reordering,
another dictionary, another key, another address, a Hub restart with its beacon first and with
its RT first, and that the Bridge never
transmits.
