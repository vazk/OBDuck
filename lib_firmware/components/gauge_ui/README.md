# `gauge_ui` — what a Gauge draws, decided where a laptop can check it

Everything that decides **what** to draw. Nothing that draws.

That split is the deliverable of [`../../../rollout/MVP-PLAN.md`](../../../rollout/MVP-PLAN.md)
step 3, not a side effect of it. A layout interpreter that can only be tested by looking at a
screen is in the wrong place, and three of `PROJECT.md`'s invariants live on this side of the
line:

| | Enforced in | Proven by |
|---|---|---|
| **1** Never render data you cannot prove you understand | `SignalDictionary::is_renderable()`, and the unit check in `LayoutInterpreter::resolve()` | `gauge_dictionary_test`, `gauge_layout_test` |
| **2** Stale data is a failure state, per acquisition group | `SignalSnapshot::effective_age_ms()` / `group_is_stale()` | `gauge_freshness_test` |
| **8** Layouts reference signals by name, never by slot index | `Widget` has no slot field; `LayoutInterpreter::resolve()` goes through the dictionary | `gauge_layout_test` |

## What is in here

```
dictionary.hpp   the RUNTIME signal dictionary: parses obduck/sigdict-canonical/v1,
                 computes its SHA-256, and refuses to be renderable until an
                 authenticated identity binds it
layout.hpp       declarative layout data, display bundle format 2's model. A Channel is scalars
                 plus one signal NAME
snapshot.hpp     latest values, and the per-acquisition-group clock
interpreter.hpp  layout + dictionary + snapshot -> RenderPlan: per widget and per channel,
                 each channel's own state, value, warning and scale end
records.hpp      what a Gauge remembers between plans: warning with hysteresis, peak hold,
                 and the strip, gforce and xy histories, reserved for every widget at boot
sim_source.hpp   a simulated signal source, so none of the above needs a radio
burn_in.hpp      pixel-shift policy
identify.hpp     IdentifyGauge's window (deadline, clamp, 0 ends it) and the code it shows;
                 fw_gauge draws the pattern
settings.hpp     the settings mode (D-104): its pages, what a tap does and where, the 10 s
                 timeout, "Peaks reset", and one input a press; gauge_render draws it
rt_adapter.hpp   the ONLY file here that knows the RT body exists
```

## The runtime dictionary is the whole point

`schema/generated/sigdict_generated.h` is a **build-time** artifact. No file in this component
and no file in `fw_gauge` includes it. Exactly one translation unit in the repository does —
`test/build_time_dictionary.cpp` — and it is a test fixture whose job is to prove that a
signal used in a test was *not* in the dictionary this binary was compiled against.

What a Gauge holds instead is the canonical serialization itself, parsed at runtime.
`docs/14-wire-format.md` freezes that form and says "the canonical text is itself the stored
artifact, not a transient form produced on the way to a hash", so the bytes parsed here are
the bytes hashed and a stored copy verifies directly.

That is what lets `gauge_layout_test.a_layout_renders_a_signal_that_did_not_exist_when_the_firmware_was_built`
be a real proof rather than a claim: it asserts the name is absent from the compiled-in
dictionary, renders the layout against it and gets `UNAVAILABLE`, then hands the interpreter a
dictionary with the signal appended and gets a value in the unit the *dictionary* supplied.

## Parsing is strict, and every refusal is invariant 1

The canonical form is frozen and a later form takes a new name, so within v1 an unknown key
means the producer is not speaking v1. The parser refuses unknown keys, non-ASCII bytes, CR
line endings, trailing whitespace, empty lines, a missing final newline, duplicate keys,
slots out of ascending order, slot indices at or above 16 (D-055), duplicate signal names
(invariant 7), a slot naming an undeclared acquisition group, and a `max_age_ms` of 0 or of
the 0xFFFF stale sentinel.

D-053's "accept a higher minor and ignore what you do not understand" is about the
**protocol**. It does not apply to an artifact whose identity is a hash of exactly these
bytes.

## Freshness is per acquisition group, and there are two ways to go stale

`docs/14-wire-format.md`: "frames can keep flowing while one signal goes stale because its PID
stopped responding". A Gauge that handles only one of the two cases will freeze a needle in
the other:

1. **The group is still in every frame but its reported `age_ms` grows.** Caught by comparing
   the reported age with the signal's `max_age_ms`.
2. **The frames stop carrying the group at all.** Nothing in the frame mentions it, so it can
   only be caught by ageing the group **locally** from when it was last updated.

`effective_age_ms()` is therefore reported age *plus* locally elapsed time. The frame-level
"no frame in 500 ms" timeout catches neither case and is a separate screen badge, which is
why step 3 refuses to accept stopping the whole feed as proof.

## Things this component deliberately does not do

- **It does not define how a `View` is serialized.** That is display bundle format 2 (D-100,
  `docs/14-wire-format.md`, `schema/display.proto`). [`../display_bundle/`](../display_bundle/)
  decodes a bundle into `layout.hpp`'s model, validates it, keeps it in the two display slots
  and chooses one at boot; staging and the whole-object hash check (invariant 14) belong to the
  USB object transfer. The bounds in `layout.hpp` and `dictionary.hpp` must equal
  `display.options`, and `display_bundle` fails to build when they do not.
- **It holds no vehicle constants.** The simulated source's default waveform is an anonymous
  0..100 sweep whose period comes from the slot index. An application supplies ranges that
  look like a car, by name, through the dictionary.
- **It does not know which link it is on** (invariant 9). It does not depend on `link` at all.

## The step-4 seam

`rt_adapter.hpp` is the only file here that includes `obduck/wire/rt.hpp`.
`SignalSnapshot::apply_group()` takes an age, a bitmap and a float array — primitives — so a
change to the RT body would cost one adapter function and not a rewrite of the render path.
D-066 selected the fixed layout, and D-055's 16-slot bound is part of it.

## Tests

```
make host-test
```

Nine executables, 153 cases:

| Executable | Cases | What it covers |
|---|---|---|
| `gauge_dictionary_test` | 32 | canonical parsing, the committed identity vector, every refusal, binding |
| `gauge_layout_test` | 24 | invariant 8 including the signal-added-after-build case, invariant 1, dirty regions, and format 2's channel: gain × value + offset in the display unit, and a source unit the dictionary no longer carries |
| `gauge_layout_validation_test` | 13 | the format 2 model's structure, and the interpreter's views |
| `gauge_freshness_test` | 20 | invariant 2, including one group held stale while the others keep updating |
| `gauge_channels_test` | 16 | every channel on its own: state, `dirty_epsilon`, warning, scale ends; `dual` and `columns` per channel, `gforce` and `xy` as one; peak hold, strip, gforce and xy history across a swipe; invariants 1 and 2 for every kind and every channel |
| `gauge_records_test` | 16 | warning hysteresis, peak hold, the strip's clock and gaps, the gforce trail and envelope, the xy bins and their expiry |
| `gauge_sim_source_test` | 12 | cadence from the dictionary, determinism, the real RT encode/decode round trip |
| `gauge_burn_in_test` | 9 | bounded offsets, the ring closes, no repaint claimed for a shift that did not move |
| `gauge_identify_test` | 11 | IdentifyGauge's deadline, clamp and code |

The dictionary tests read `schema/generated/sigdict_canonical_v1.txt` and
`schema/testvectors/sigdict_identity_v1.json` rather than carrying a copy, so a generator
change that alters the canonical text fails here instead of drifting.
