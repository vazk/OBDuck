#pragma once

// The dictionary this test binary was COMPILED against.
//
// schema/generated/sigdict_generated.h is the build-time artifact. No file in gauge_ui or
// fw_gauge includes it, and that is the whole point of invariant 8 - but a test that claims
// "this signal did not exist when the firmware was built" has to be able to prove the
// claim, not assert it in a comment.
//
// So exactly one translation unit in this repository includes that header, and it is this
// one. It is a test fixture. The generated header declares SignalDescriptor, SignalType and
// SignalStatus at global scope, which would collide with obduck::gauge_ui's own names, so
// the include is quarantined behind these two functions and never leaks into a test file.

namespace obduck {
namespace gauge_ui_test {

// True when the compile-time dictionary carries an active signal of this name.
bool build_time_dictionary_contains(const char* signal_name);

// Lowercase hex of the compile-time dictionary's identity.
const char* build_time_dictionary_sha256_hex();

// How many signals the compile-time dictionary carries.
unsigned build_time_dictionary_signal_count();

}  // namespace gauge_ui_test
}  // namespace obduck
