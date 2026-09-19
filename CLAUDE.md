# CLAUDE.md

**Read [`PROJECT.md`](PROJECT.md) first.** It defines what this project is, its three
phases, its vocabulary, its non-goals, and the invariants that hold across all work here.
[`docs/12-system-overview.md`](docs/12-system-overview.md) is the technical companion, and
[`docs/14-wire-format.md`](docs/14-wire-format.md) is **normative** — where it disagrees with
any other document, it wins.

## Before changing anything

- **Check [`docs/00-decisions.md`](docs/00-decisions.md).** Most architectural questions are
  already settled there with reasoning. If you think a decision is wrong, say so and cite
  the entry — don't silently work around it.
- **Use the vocabulary in `PROJECT.md` precisely.** `rt` vs `ctl`, owner vs manager,
  `capabilities` vs `grants`, slot vs signal. These distinctions are load-bearing.
- **The invariants in `PROJECT.md` are not style preferences.** Several are safety rules
  about a system attached to a moving vehicle.

## Repo shape

```
schema/      signals.yaml + control.proto — single source of truth for both ends
firmware/    components/ (shared) + apps/ (one per device role)
desktop/     Electron app
hardware/    KiCad, BOM
tools/       gen_schema.py, simulators, host-side tests
docs/        numbered design documents; 00 is the decision log
```

## Conventions

- ESP-IDF 5.x, not Arduino.
- Protocol and transport code must build and run on the host against `link_loopback`, with
  unit tests. Do not write protocol logic that can only be tested on hardware.
- `schema/` is generated from, never edited alongside, its outputs. Change the source and
  regenerate.
- Never commit keys, VINs, or vehicle logs.
- Record architectural decisions in `docs/00-decisions.md` as new `D-nnn` entries; don't
  rewrite history in the other docs, add a superseding note and link to the decision.
