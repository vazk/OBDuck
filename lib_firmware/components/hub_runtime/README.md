# `hub_runtime` — the Hub's runtime as a directly attached Console sees it

Gate G2: the Hub serves `SubscribeTelemetry` and `TelemetryEvent` over its product USB from its
own RT ([`../../../docs/17-mvp-usb-protocol.md`](../../../docs/17-mvp-usb-protocol.md) § *Live
telemetry and commands*, D-081). Step 7: `HubCommands` is the Hub's domain behind
`ExecuteCommand` (D-082), below.

`HubTelemetry` is an `rt_publisher::RtObserver`. The publisher calls it once per tick, on its own
task, after the frame went to the radio, with the groups acquired at that tick. It keeps each
slot's newest value and each group's acquisition time, and at the subscribed rate builds an
event and hands it to the product stack's single-slot publisher.

| Rule | How |
|---|---|
| Backpressure never reaches acquisition | Nothing here waits. The event goes to `usb_protocol::TelemetryPublisher`, which keeps the newest and counts what it overwrote. A Console that stops reading costs dropped events, never a late or missing RT frame |
| The Hub's clock | `monotonic_us` is the tick the event describes. A group's `age_ms` runs from its acquisition to that tick: the age it was sent with, plus the time since. It keeps growing while the group is not acquired |
| Invariant 2, as the Bridge reports it | A group is stale once older than its strictest member's `max_age_ms`, or never acquired (`age_ms` 65535). A signal is valid only while its group is not stale, so every member of a stale group is invalid together (D-084); an invalid signal carries zero, never its last value. `bridge_rx` applies the same rule, so the Console reads one event shape from either source |
| D-063 | An acquired group must be one declared group's active members. A member it leaves out shows no data until sent again; a group spanning two groups, or naming a retired slot, is refused and counted |
| The dictionary's numbering | Groups and slots are numbered as the dictionary numbers them, not as the publisher's plan does: a plan leaves out a group with no active member, and the Console names groups by the dictionary's index |
| One topic, 16 signals | An event carries one entry per active slot of the dictionary's one topic, at most 16 (D-081, D-055) |

**The dictionary arrives as a `TelemetryLayout`**, read by `product_stack`'s
`telemetry_layout_from_dictionary()` with the canonical parser, for the reason `rt_publisher`
takes a `TopicPlan`: `fw_hub` never depends on `gauge_ui`.

**What the view shows is what the Hub acquired.** It is the values the radio carried, read off
the same groups, and is told about every acquisition whether or not the radio took the frame.

Not thread-safe and needs no lock: the publisher's task makes every call but `attach()`, which
runs before the publisher starts.

## `HubCommands` — what each command does

`usb_protocol`'s dispatcher has refused anyone but the directly attached Console, checked the boot
nonce and the result cache through `boot_identity::CommandTarget`, and checked the project
revision before it calls `execute()`. What is left is the domain, and every command sets a state
rather than toggling one, so a retry the cache no longer holds changes nothing (D-064).

| Command | Does |
|---|---|
| `SetStreaming` | The desired RT state for the current boot only (D-049). The publisher stops or resumes RT frames; its beacons continue, the `StatusBeacon` says which, and acquisition carries on, so the Console's live view stays live. Reports a change, and so advances the state revision, only when the desired state moved. A Hub whose radio never started takes the desired state and keeps reporting what is true |
| `SelectTelemetryPlan` | The Hub holds one plan, its dictionary's topic, whose `plan_id` is the dictionary's `topic.id` (docs/17). Selecting it changes nothing; any other is `NOT_FOUND` |
| `StartLog`, `StopLog`, `AddLogMarker`, `GetLogStatus` | `UNSUPPORTED` with `NOT_IMPLEMENTED_IN_THIS_BUILD` until the Hub has log storage (D-093, D-095): in MVP the Console records the log |

`GetStatus` never reaches it: the dispatcher answers that itself.

`hub_commands_test` sends a Console's records through the real dispatcher and `CommandTarget` into
`HubCommands`, which drives the real publisher on `link_loopback`, and checks the air: RT stops and
resumes while the `StatusBeacon` continues and says so, a late retry of a stop never stops RT
again, an evicted retry changes nothing, a Gauge changes nothing, and a reboot streams again and
refuses the command captured before it.

## Tests

`command_authority_vector_test` is the firmware runner for wire-format class 9,
[`command_authority_v1.json`](../../../schema/testvectors/command_authority_v1.json): every step of
every scenario, `local_usb` steps through the real USB dispatcher into `HubCommands` and radio steps
through `ctl_dispatch`, sharing one `CommandTarget` that each boot begins again. It compares every
response field but `human_detail`, replays byte for byte, and the Hub's streaming flag, logging flag
and state revision after each step. The Hub does not answer ctl yet (WP4), so the radio's
`StatusProvider` is the test's, reporting what the USB `GetStatus` reports.

`hub_command_fuzz_test` fuzzes every command payload through the same three doors, the Console and a
Gauge over USB and a Gauge over the radio (docs/17 § *Step 7 — commands*). It seeds from valid
encodings of all seven commands, mutates them by field and by byte with a seeded xorshift64*, and
checks docs/17's check order against what each request decodes to: only a request that reaches
step 6 is answered OK or changes anything, nothing allocates, a Gauge changes nothing, no radio
mutation is answered OK, and a request refused at steps 1 to 5 leaves no record. That last check
sends a valid request under the refused one's sender and request ID, which must run rather than
draw `REQUEST_ID_CONFLICT`. Both tests share `test/hub_command_rig.hpp`, and both pass under
`-fsanitize=address,undefined`. That build is manual, not a CTest target.

`hub_telemetry_test` drives the Hub's real publisher over `link_loopback` with the plan and layout
read from the committed dictionary: the values the radio carried with the Hub's time and ages,
the dictionary's group numbering where the plan's differs, a held group going stale and blank
while the others stay fresh, the subscribed rate, a Console that never reads costing no frame,
and the view's rules by hand.
