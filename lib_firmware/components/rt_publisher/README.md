# `rt_publisher` — the Hub's RT from a simulated source

MVP step 4b (D-069). Until step 2 defines the runtime telemetry plan, a provisioned Hub
publishes one topic of simulated values for the signals in its provisioned dictionary, with
per-acquisition-group ages, under its provisioned broadcast key, and the two beacons at 1 s
(D-049, D-068). This component is that publisher. It is written against `radio_session` only,
so its tests run over `link_loopback` exactly as it runs on the Hub over ESP-NOW (invariant 9).

| Piece | Does |
|---|---|
| `TopicPlan` | The four facts the publisher needs from a dictionary: the topic, each declared group's active members and period, and which slots are booleans. Built by `product_stack::topic_plan_from_dictionary()` on the Hub, so this component does not depend on `gauge_ui` |
| `SimulatedTopic` | Each group due on its own cadence, acquired at the instant it fell due, so its age is how late it is sent. Every member in one wire group (D-063). Anonymous 0..100 waveforms whose period comes from the slot index; booleans alternate. One group can be held: not emitted while its window is open, while the others continue |
| `HubPublisher` | `start()` sends both beacons at once; `tick()` sends the beacons that are due, then one RT frame with every group due, stamped with the Hub's monotonic time. Every refusal is counted |

**No vehicle constants.** Nothing here knows what a signal means (`lib_firmware/README.md`).

**`dict_id` is fixed at `MVP_DICT_ID` (1).** `docs/14-wire-format.md` binds it to the full
dictionary hash in the authenticated `JoinAccept`; MVP has no join yet and a receive-only Bridge
never joins, so the `ProjectBeacon` carries the hash it stands for, as the protocol bench does.

**The `StatusBeacon` always says listen-only.** Starting RT never enables vehicle-bus
transmission (D-049).

`rt_publisher_test` covers the plan rules, the cadence and ages, complete groups, the held
group, the beacons, and that nothing reaches the air before the epoch is persisted.
`bridge_rx_test` drives this publisher into the Bridge's receiver.
