# `rt_publisher` — the Hub's RT from a simulated source

MVP step 4b (D-069). Until step 2 defines the runtime telemetry plan, a provisioned Hub
publishes one topic of simulated values for the signals in its provisioned dictionary, with
per-acquisition-group ages, under its provisioned broadcast key, and the two beacons at 1 s
(D-049, D-068). This component is that publisher. It is written against `radio_session` only,
so its tests run over `link_loopback` exactly as it runs on the Hub over ESP-NOW (invariant 9).

| Piece | Does |
|---|---|
| `TopicPlan` | The five facts the publisher needs from a dictionary: the topic, each declared group's active members and period, which slots are booleans, and each active slot's unit. Built by `product_stack::topic_plan_from_dictionary()` on the Hub, so this component does not depend on `gauge_ui` |
| `SimulatedTopic` | Each group due on its own cadence, acquired at the instant it fell due, so its age is how late it is sent. Every member in one wire group (D-063). A sine whose period comes from the slot index, across a range chosen by the slot's unit: rpm 0..8000, kph 0..200, pct 0..100, degC -10..110, kPa 20..250, V 11..15, and 0..100 for any other unit; booleans alternate. One group can be held: not emitted while its window is open, while the others continue |
| `HubPublisher` | `start()` sends both beacons at once; `tick()` sends the beacons that are due, then one RT frame with every group due, stamped with the Hub's monotonic time, then tells its `RtObserver`, if it has one, what it acquired. Every refusal is counted |
| Streaming control | `set_streaming()` stops or resumes RT frames for the current boot (D-049), from any task; the next tick applies it and sends a `StatusBeacon` at once, within the rate limit. The beacons continue while RT is stopped, the `StatusBeacon`'s streaming flag reports what is true, `set_state_revision()` sets its `state_revision`, and acquisition keeps its cadence. Nothing is persisted |
| `RtObserver` | Told once per tick, on the publisher's task and after the radio send, which groups were acquired. It must not block. The Hub's Console view of its own RT is one (`hub_runtime`, D-081) |

**Ranges by unit, not by signal.** The dictionary declares a unit for every signal and no
range, so the unit chooses the range. Nothing here knows what a signal means: two slots in rpm
sweep alike. The ranges are not a vehicle's constants either (`lib_firmware/README.md`): they
fit any road vehicle, nothing but this simulation reads them, and a vehicle's own numbers come
from its profile.

**`dict_id` is fixed at `MVP_DICT_ID` (1).** `docs/14-wire-format.md` binds it to the full
dictionary hash in the authenticated `JoinAccept`; MVP has no join yet and a receive-only Bridge
never joins, so the `ProjectBeacon` carries the hash it stands for, as the protocol bench does.

**The `StatusBeacon` always says listen-only.** Starting RT never enables vehicle-bus
transmission (D-049).

`rt_publisher_test` covers the plan rules, the cadence and ages, complete groups, each unit's
range, the held group, the beacons, and that nothing reaches the air before the epoch is persisted.
`bridge_rx_test` drives this publisher into the Bridge's receiver.
