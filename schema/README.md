# `schema` — declarative artifacts and test vectors

Three sibling artifacts sharing one units and expression layer, plus vectors exercised by the
production endpoints that implement each format. See
[`../docs/12-system-overview.md`](../docs/12-system-overview.md) § 6.

```
vehicle/<make-model-year>/   VehicleProfile — DBC plus a diagnostic companion file
signals.yaml                 SignalDictionary — the wire contract
control.proto (+ .options)   ctl messages, compiled by nanopb and ts-proto
usb.proto (+ .options)       Console USB product protocol payloads (D-047)
provisioning.proto (+ .options)  the provisioning bundle (D-068)
display.proto (+ .options)   the display bundle, format 2 (D-100, D-105)
admin.proto (+ .options)     the V1 end-to-end envelope bodies, classes 10 and 11 (D-097, D-098)
gauge_styles/<style_id>/     a Gauge style: style.json, kind SVGs, golden images (Git LFS), notes (D-100)
gauge_catalogue/             the Console's gauge types, units, presets, editor rules and example screens
slots.lock.json              append-only registry of every slot ever issued (invariant 7)
generated/                   every generated output; committed, never hand-edited
testvectors/                 committed vectors; required runners depend on the format endpoints
```

**Generated from, never edited alongside, its outputs** ([`../CLAUDE.md`](../CLAUDE.md)).
Three generators write into `generated/`, and each has a `--check` mode that CI runs:

| Generator | Writes | From |
|---|---|---|
| `../tools/gen_schema.py` | `sigdict_generated.h`, `signals.ts`, `sigdict_canonical_v1.txt`, two vector files, `slots.lock.json` | `signals.yaml` |
| `../tools/gen_nanopb.py` | `control.pb.{c,h}`, `display.pb.{c,h}`, `usb.pb.{c,h}`, `provisioning.pb.{c,h}`, `admin.pb.{c,h}` | `*.proto` + `*.options`, D-059 |
| `../tools/gen_gauge_styles.py` | `gauge_styles_generated.hpp`, `gauge_styles.ts`: the style tables and the unit text, and the Console's copy of `gauge_styles.ts` in `app_console/src/display_studio/preview/` | `gauge_styles/*/style.json`, `gauge_styles/_system/`, `gauge_catalogue/types.json`, `display.proto`'s enum numbers, D-100 |

`gauge_styles/` and `gauge_catalogue/` are written by `../tools/gauge_gen/` (its README has the
rebuild), never by hand. The golden PNGs need Chromium to rebuild, so CI does not regenerate
them.

`slots.lock.json` and everything in `generated/` are committed on purpose. The registry is
what makes invariant 7 enforceable *across commits* rather than only within one, and the
generated sources are what lets the firmware build offline. The registry is written only by
`gen_schema.py --update-lock`; `--check` and `tools/check_slots.py` both fail when it does not
record what `signals.yaml` says, so an appended slot cannot be committed unrecorded.

## Three kinds of vector, and why the difference matters

`testvectors/` holds both, and confusing them breaks the test suite in a way that looks like a
real regression:

| Kind | Files | Rule |
|---|---|---|
| **Generated** | `sigdict_identity_v1.json`, `signal_decode_v1.json` | Written by `gen_schema.py`. Editing `signals.yaml` **must** change them; `--check` fails when they are stale |
| **Generated from a fixture** | `sigdict_tombstone_v1.json` | Written by `gen_schema.py` from `tools/testdata/slots/tombstoned.yaml` (D-062), because the committed dictionary has no retired slot. Editing `signals.yaml` **must not** change it; `--check` still fails when it is stale |
| **Hand-authored** | the `radio_*`, `usb_*` and `pair_root_kdf_*` files | Written from a specification — `docs/14-wire-format.md` and `docs/17-mvp-usb-protocol.md`. Editing `signals.yaml` **must not** touch them |
| **Hand-authored, by a generator** | `display_bundle_v2.json`, `usb_object_exchanges_v1.json` | Expectations written by hand from D-100 in `../tools/vectors/gen_display_v2_vectors.py` and from D-094 in `gen_object_exchanges.py`, which carry their own fixture dictionary. `gen_display_v2_vectors.py` also reads the catalogue's `rounded_ring` screens, so a catalogue edit makes it stale. Editing `signals.yaml` **must not** touch them; `make schema-test` runs each generator's `--check` and a Python model of each file |

There is a third, easy to miss: `../tools/testdata/invalid_vectors/` holds deliberately
corrupt copies of the two *generated* files, so the runner can be watched failing. They are
derived by `../tools/make_invalid_vectors.py` rather than hand-corrupted, because a
hand-corrupted copy rots the moment the dictionary hash moves — the runner then fails for
staleness instead of for the corruptions the file documents, and the step-2 exit criterion
stops proving what it claims. **Anything that moves the dictionary hash must be followed by
`python3 tools/make_invalid_vectors.py`**; `make schema-test` fails until it is.

`tools/tests/test_generator.py` states the generated set explicitly in `GENERATED_VECTORS`
rather than listing hand-authored files to skip. Hand-authored vectors arrive whenever a new
part of the protocol is specified, and a skip-list silently turns each new one into a test
failure — which is exactly what happened when the radio and USB corpora landed. Adding a
*generated* vector is rare and deliberate, so that is the side worth requiring an edit.

Several hand-authored vectors are anchored to something outside this repository:
`radio_aead_v1.json` carries the published RFC 8439 §2.8.2 ChaCha20-Poly1305 vector, so the
crypto is pinned to a standard rather than merely agreeing with its own generator.

MVP step 2 owns the generator, firmware host runner, and Console test-harness foundation. G1
consumes radio wire-format classes 1, 2, and 6–8 before the bench; the bench finalizes
selected-RT classes 3–5. These are firmware formats, so production Console TypeScript is not
a required runner. G2 consumes the core/step-6 USB framing, provisioning, and live-telemetry
corpus. Step 7 consumes command-semantic class 9 and `ExecuteCommand` cases; step 7b consumes
display-bundle class 17 and the object-transfer corpus; step 8 consumes
the log-transfer cases. Firmware C/C++ and Console TypeScript must both pass each USB subset
because they are the actual endpoints. A vector JSON committed without every applicable
endpoint runner is not a closed gate.

Two CI-enforced rules:

- **Slots are append-only** — never renumbered, never reused, retired slots tombstoned.
  Changing a signal's unit or meaning is a rename, not an edit (invariant 7).
- **Never commit keys, VINs, or vehicle logs.**
