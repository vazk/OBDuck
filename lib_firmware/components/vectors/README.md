# `vectors` — host-test support for the committed test vectors

Reads the JSON files in [`../../../schema/testvectors/`](../../../schema/testvectors) so a
component's conformance test asserts against the **committed** vector rather than a copy of
it pasted into C++.

That is the whole reason it exists. `../../../docs/14-wire-format.md` says "test vectors are
part of the specification" and "every production endpoint that implements a format must pass
that format's vectors". A test carrying its own copy of the expected bytes passes forever
after the vector changes, and nobody finds out.

## Not firmware

It allocates, it opens files, and it uses `std::string`. No application may put it in its
`REQUIRES`. Its `CMakeLists.txt` calls `idf_component_register()` with no sources under
ESP-IDF, so it contributes nothing to a target build even if someone widens `COMPONENTS`.

It lives under `components/` because that is where
[`../../README.md`](../../README.md) puts shared code and because several components' tests
need it — not because it is a firmware component.

## What is in it

| | |
|---|---|
| `obduck/vectors/hex.hpp` | Hex to bytes and back. Refuses odd lengths and non-hex digits |
| `obduck/vectors/json.hpp` | A minimal JSON reader: objects, arrays, strings, numbers, booleans, null. That is the whole of what the vector files use, and it must not grow into a general-purpose library |
| `obduck/vectors/vector_file.hpp` | `load_vector("radio_nonce_v1.json")`, resolved against `OBDUCK_TESTVECTORS_DIR` |

`OBDUCK_TESTVECTORS_DIR` is set once, in this component's `CMakeLists.txt`, and the configure
step fails if the directory is absent. No test hard-codes a relative path, so a test binary
run from any working directory finds the same committed files.

## Failures are loud

A missing file, a malformed file, a missing key, or a wrong type **aborts**. All four mean the
vector file and the test disagree about the specification, which is a repository defect. The
alternative — returning an empty string or a zero — makes a broken vector look like a passing
test, and a test that silently skips its vector is indistinguishable from one that passed.

The parser itself is tested, including the inputs it must refuse
([`test/vectors_test.cpp`](test/vectors_test.cpp)): everything else in the radio corpus trusts
it.
