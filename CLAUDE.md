# CLAUDE.md

**Starting a new session? Read [`rollout/HANDOVER.md`](rollout/HANDOVER.md) first.** It says
what is built, what no test proves, and what blocks the next step.

**Read [`PROJECT.md`](PROJECT.md) first.** It defines what this project is, its three
phases, its vocabulary, its non-goals, and the invariants that hold across all work here.
[`docs/12-system-overview.md`](docs/12-system-overview.md) is the technical companion, and
[`docs/14-wire-format.md`](docs/14-wire-format.md) is normative for fields/profiles marked
frozen—where one of those rules disagrees with another document, it wins. Candidate sections
remain gated by their named spike or trigger. [`rollout/README.md`](rollout/README.md) defines
what is actually built in MVP, V1, and V2;
[`docs/16-v1-wireless-provisioning.md`](docs/16-v1-wireless-provisioning.md) defines the V1
provisioning transaction, while
[`docs/17-mvp-usb-protocol.md`](docs/17-mvp-usb-protocol.md) defines the separate direct-USB
MVP product protocol.

## How the documents work

Two different kinds of document, with opposite rules. Confusing them produces archaeological
layers instead of a design.

There are also **two roadmap axes**. `PROJECT.md` uses capability phases (observe, write,
tune) to describe where the system can grow. `rollout/` uses delivery stages (MVP, V1,
optional V2) to define what is actually built next. They are not synonyms. A feature omitted
from a rollout stage is deferred from that release, not removed from the target architecture.

| | Rule |
|---|---|
| **`docs/00-decisions.md`** | **Append-only history.** Never rewrite an entry. New decisions supersede old ones by adding a new `D-nnn`. |
| **`PROJECT.md`, `docs/12-system-overview.md`, `docs/14-wire-format.md`, `docs/15-can-modes.md`** | **Always current. Rewritten in place.** They describe the system as it is now. They must contain **no superseded content and no "this was changed" banners** — that is what the decision log is for. |
| **Other numbered `docs/`** | Current analysis, kept accurate. When one is fully superseded it moves to `docs/archive/`, it does not linger with a banner. |
| **`rollout/*.md`** | Release scope and acceptance. May deliberately choose a narrower implementation than the target system. It does not silently turn an omission into a permanent architecture decision. |

So: when a decision changes the design, **add a `D-nnn` entry AND rewrite the current-state
documents to match.** Not one or the other.

## Before changing anything

- **Check [`docs/00-decisions.md`](docs/00-decisions.md).** Most architectural questions are
  already settled there with reasoning. If you think a decision is wrong, say so and cite the
  entry — don't silently work around it.
- **Use the vocabulary in `PROJECT.md` precisely.** `rt` vs `ctl`, project administrator vs
  manager, `capabilities` vs `permissions`, slot vs signal, profile vs dictionary vs ROM
  definition. These distinctions are load-bearing.
- **Label scope when it matters:** durable invariant, MVP/V1/V2 implementation, or
  conditional extension. Avoid unqualified words such as “never,” “removed,” or “the system
  uses” when the statement is only true for one rollout stage.
- **Deferred is not rejected.** Remove a capability from the end-system documents only when
  an explicit decision or non-goal rejects it, not because a rollout file leaves it out.
- **The invariants in `PROJECT.md` are not style preferences.** Several are safety rules
  about a system attached to a moving vehicle.

## Repo shape

```
fw_hub/        thin ESP-IDF app for the Hub
fw_bridge/     thin ESP-IDF app for the Bridge
fw_gauge/      thin ESP-IDF app for the Gauge
fw_tpms_tool/  conditional future TPMS Service Tool app
lib_firmware/  shared ESP-IDF components used by the firmware targets
app_console/   Console (Electron implementation)
schema/        DBC vehicle profiles, signals.yaml, control.proto, usb.proto, testvectors/,
               gauge_styles/ and gauge_catalogue/ (from tools/gauge_gen/)
hardware/      KiCad, BOM
tools/         gen_schema.py, simulators, host-side tests
docs/          current design documents; 00 is the append-only decision log
docs/archive/  superseded analysis, kept for its reasoning
rollout/       release-specific MVP, V1, and V2 scope
```

The repository itself is the `obduck/` namespace. Do not repeat the project name in each
target directory: use root directory `fw_hub/`, referred to as `obduck/fw_hub`, rather than
`obduck-hub-fw/`.

## Conventions

- ESP-IDF 5.x, not Arduino.
- Protocol and transport code must build and run on the host against `link_loopback`, with
  unit tests, and must pass the committed wire-format test vectors. Do not write protocol
  logic that can only be tested on hardware.
- `schema/` is generated from, never edited alongside, its outputs.
- Never commit keys, VINs, or vehicle logs.
