# CLAUDE.md

**Read [`PROJECT.md`](PROJECT.md) first.** It defines what this project is, its three
phases, its vocabulary, its non-goals, and the invariants that hold across all work here.
[`docs/12-system-overview.md`](docs/12-system-overview.md) is the technical companion, and
[`docs/14-wire-format.md`](docs/14-wire-format.md) is **normative** — where it disagrees with
any other document, it wins.

## How the documents work

Two different kinds of document, with opposite rules. Confusing them produces archaeological
layers instead of a design.

| | Rule |
|---|---|
| **`docs/00-decisions.md`** | **Append-only history.** Never rewrite an entry. New decisions supersede old ones by adding a new `D-nnn`. |
| **`PROJECT.md`, `docs/12-system-overview.md`, `docs/14-wire-format.md`, `docs/15-can-modes.md`** | **Always current. Rewritten in place.** They describe the system as it is now. They must contain **no superseded content and no "this was changed" banners** — that is what the decision log is for. |
| **Other numbered `docs/`** | Current analysis, kept accurate. When one is fully superseded it moves to `docs/archive/`, it does not linger with a banner. |

So: when a decision changes the design, **add a `D-nnn` entry AND rewrite the current-state
documents to match.** Not one or the other.

## Before changing anything

- **Check [`docs/00-decisions.md`](docs/00-decisions.md).** Most architectural questions are
  already settled there with reasoning. If you think a decision is wrong, say so and cite the
  entry — don't silently work around it.
- **Use the vocabulary in `PROJECT.md` precisely.** `rt` vs `ctl`, owner vs manager,
  `capabilities` vs `grants`, slot vs signal, profile vs dictionary vs ROM definition. These
  distinctions are load-bearing.
- **The invariants in `PROJECT.md` are not style preferences.** Several are safety rules
  about a system attached to a moving vehicle.

## Repo shape

```
schema/      DBC vehicle profiles, signals.yaml, control.proto, testvectors/
firmware/    components/ (shared) + apps/ (one per device role)
desktop/     Electron app
hardware/    KiCad, BOM
tools/       gen_schema.py, simulators, host-side tests
docs/        current design documents; 00 is the append-only decision log
docs/archive/  superseded analysis, kept for its reasoning
```

## Conventions

- ESP-IDF 5.x, not Arduino.
- Protocol and transport code must build and run on the host against `link_loopback`, with
  unit tests, and must pass the committed wire-format test vectors. Do not write protocol
  logic that can only be tested on hardware.
- `schema/` is generated from, never edited alongside, its outputs.
- Never commit keys, VINs, or vehicle logs.
