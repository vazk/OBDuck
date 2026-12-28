# `display_bundle` — the layout a Gauge installs, and the one it shows after a restart

Display bundle format 2 (D-100, [`docs/14-wire-format.md`](../../../docs/14-wire-format.md)
§ *Display bundle format 2 — candidate*) on the firmware side: decode, validate, keep, choose.
A Gauge decodes one format, so a format 1 bundle is refused `FORMAT_UNSUPPORTED` like any
other, and a Gauge holding one in a slot boots its built-in layout with the notice.
The USB transaction that carries a bundle is `usb_protocol`'s; this component is what that
transaction's commit calls, through the seams in `usb_protocol/object_service.hpp`.

```
bundle.hpp         check_bundle(): nanopb decode, docs/14's eleven steps in order on the
                   decoded message, first rule broken with its view, widget, channel and
                   style; only then the zero-started DisplayLayout
slot_store.hpp     the two display slots, digest written last; the CALLER names the slot
display_store.hpp  DisplayBundleStore (boot selection, commit to the slot not in use),
                   DisplayBundleActivator (ObjectActivator), DisplayBundleStatus
                   (ObjectStatusSource), DisplayTarget, DisplayBundleWorkspace
```

## Four places a test can pass while the code is wrong

| Trap | What this component does | Proven by |
|---|---|---|
| `GaugeColors` and `Channel` have non-zero C++ defaults; an omitted proto3 field is 0 | every model field is assigned from the wire, from explicit zeros | every encode case's full model compare |
| A count narrowed before it is judged: a `channel_count` of 2^32 - 1 is not 255 | every rule runs on nanopb's full-width struct; the model is built after the last step | the `channel_count_*` and `decimals_256` cases |
| The interpreter resolves names only once the beacon binds the dictionary | step 11 resolves names through the *parsed* dictionary itself | the `dictionary` cases at install |
| `ConfigStore::commit()` writes "the slot that is not the newest", which after a fallback is the one on screen | `commit()` writes the slot not in use | `display_bundle_store_test`, with a power cut at every byte |
| A panel that did not identify | a commit is refused `DISPLAY_UNAVAILABLE`; step 3 never skips the panel check | `a_commit_with_no_panel_running_is_display_unavailable` |

A NUL inside a string, which nanopb keeps and a C string then hides, is caught by a scan of the
accepted bytes, which records every string's wire length: a string is empty only when the wire's
is, and one holding a NUL fails the text grammar. An enum varint wider than 32 bits needs no scan: every
display.proto enum is generated `UENUM`, whose decoder refuses it, so the bundle is
`DECODE_FAILED` (D-091). `tools/tests/test_proto.py` fails if an enum stops being `UENUM`.

## Boot

`select_at_boot()` runs once, before the product task starts. It tries the slots whose digest
verifies, newest first, under the boot rules (steps 1 to 3 without the panel, and 5 to 10):
`ACTIVE`, `FELL_BACK` with the newest's rule in `boot_detail`, `REFUSED` or `NONE` with the
built-in layout (Q8). A slot naming another stable ID counts as nothing stored, as docs/17 says
of the slots left after the provisioning partitions are erased. `FACTORY` considers nothing.

## Memory

Nothing allocates. One `DisplayBundleWorkspace`, 114,884 bytes on the host build, holds the
encoded bundle, the nanopb struct, the candidate model and the slot store's digest buffer; a
Gauge allocates it once from PSRAM, and boot selection and a commit share it because both run on
the product task. The model a boot chooses goes into the caller's own `DisplayLayout`.

## Tests

```
make host-test
```

| Executable | What it covers |
|---|---|
| `display_bundle_vector_test` | vector class 17: every case's decode (full model), install (status, detail, human_detail) and boot (rule and indices, outcome, `dictionary_current`, UNAVAILABLE channels through the interpreter's `resolve_channel()`); and the wide-enum and embedded-NUL cases the vectors lack |
| `display_bundle_store_test` | boot outcomes, fallback, commit to the slot not in use, rollback by reinstalling, already-active, store failure, and a power cut at every byte and erase of a commit, with and without a fallback |
| `display_bundle_exchange_vector_test` | `usb_object_exchanges_v1.json` through this activator and store, on a Gauge assembled by `product_stack`'s `GaugeDisplay` over simulated flash; where the corpus and this component disagree, the step is pinned in `KNOWN_DIVERGENCES` |
| `display_bundle_fuzz_test` | P1 § 5.6 items 1 and 4: mutated vectors and noise through the decoder, and mutated slots through the boot selection, with zero allocations |
