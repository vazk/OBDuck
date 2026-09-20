# `nanopb` — vendored protobuf runtime

The nanopb runtime at the tag [`versions.json`](../../../versions.json) pins, vendored
byte for byte, plus the `.pb.c` this repository generates from `schema/*.proto`.

[`D-059`](../../../docs/00-decisions.md) decided this. `07-libraries.md` had claimed nanopb
was an Espressif component-registry package; it is not published under `nanopb/nanopb` or
`espressif/nanopb`, and the pinned tag ships no `idf_component.yml`, so **no build step here
may assume a registry fetch**. An `idf_component.yml` git reference was rejected too: it
feeds only the ESP-IDF build, leaving the host tests needing a second mechanism for the same
library, and `CLAUDE.md` requires protocol code to build and run on the host.

```
include/   pb.h, pb_common.h, pb_encode.h, pb_decode.h    VENDORED, never edited
src/       pb_common.c, pb_encode.c, pb_decode.c          VENDORED, never edited
LICENSE.txt                                               Zlib, travels with the code
VENDOR.json                                               tag, commit, SHA-256 per file
test/      nanopb_runtime_test.cpp                        the host proof
```

The generated `control.pb.{c,h}` and `usb.pb.{c,h}` are **not** here. They live in
[`schema/generated/`](../../../schema/generated), beside the `.proto` they come from; this
component compiles them and exports their directory.

## Changing anything

| You want to | Do |
|---|---|
| Re-vendor, or move to a new pinned tag | Change `versions.json`, then `make schema-nanopb` |
| Regenerate after editing a `.proto` or `.options` | `make schema-nanopb` |
| Check a clean checkout | `python3 tools/vendor_nanopb.py --check` (offline) |

**A vendored file is never edited in place.** That is the one failure mode vendoring has:
silence a warning in `pb_decode.c` and this copy has quietly forked, while `versions.json`
goes on naming a version the repository no longer contains. `VENDOR.json` records a SHA-256
per file, `tools/vendor_nanopb.py --check` verifies them with no network, and
`tools/tests/test_nanopb.py` runs that check. If nanopb genuinely needs a fix, it goes
upstream and comes back as a new pinned tag.

## Two properties the build depends on

**Nothing allocates.** Every `bytes`, `string` and repeated field is bounded in
`schema/control.options` and `schema/usb.options`, so nanopb compiles it to a fixed array.
A field that lost its bound would compile to a `pb_callback_t` and still build — nanopb does
not warn, and an options file it cannot find yields a perfectly good header with every bound
gone. Three separate things watch for it: `tools/check_proto_options.py` reads the
`.options` text, `tools/gen_nanopb.py` counts callbacks in its own output and refuses to
write one, and `nanopb_runtime_test.cpp` measures the C structs a compiler actually
produced. `PB_ENABLE_MALLOC` stays off, and the test `#error`s if it is ever on.

**The generator and the runtime are the same version.** A generator and a runtime at
different versions produce encoding bugs nobody looks for, which is why D-059 pins both.
`tools/gen_nanopb.py` reads the pin, asks the generator its version, and refuses to run on a
mismatch. `tools/vendor_nanopb.py` keeps its checkout of the pinned tag under `build/`, and
`gen_nanopb.py` prefers that checkout precisely because it is provably the same tag the
runtime came from.

> **There is no pip route to the pinned generator (D-065).** At `nanopb-0.4.9.2` the
> repository root carries no `setup.py` and no `pyproject.toml`, so
> `pip install git+https://github.com/nanopb/nanopb@nanopb-0.4.9.2` fails with *"does not
> appear to be a Python project"*. The PyPI wheel is built by
> `extra/poetry/poetry_build.sh`, which repackages `generator/` into a `nanopb` module
> first — and PyPI itself stops at 0.4.9.1, so there is no pip route to the pinned version
> at all. `tools/vendor_nanopb.py` fetches the tag directly instead, which D-065 records as the
> route; `versions.json` no longer claims a pip specification.

## Where it is built

`lib_firmware/CMakeLists.txt` adds it to the host build, and `CMakeLists.txt` here registers
it as an ESP-IDF component. Nothing requires it yet: `fw_hub` and `fw_gauge` set
`COMPONENTS main`, so the ESP-IDF build compiles only `main`'s dependency closure. The first
application code that encodes a `ctl` message adds `nanopb` to its `REQUIRES` and the
component compiles into the image then.
