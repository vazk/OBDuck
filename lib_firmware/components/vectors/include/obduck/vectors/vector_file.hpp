#pragma once

// Locating and loading a committed test vector from schema/testvectors/.
//
// The directory comes from the OBDUCK_TESTVECTORS_DIR compile definition, set once in this
// component's CMakeLists.txt, so no test hard-codes a relative path and a test run from any
// working directory finds the same files.
//
// Test-support code, not firmware. See the README.

#include "obduck/vectors/json.hpp"

#include <string>

namespace obduck {
namespace vectors {

// Absolute path of the committed schema/testvectors/ directory this build was configured
// against.
const char* testvectors_directory();

// Reads and parses one vector file by name, for example "radio_nonce_v1.json".
//
// Aborts when the file is missing or malformed. A test that silently skips a vector it
// could not read is worse than no test: docs/14-wire-format.md says every endpoint must
// pass its format's vectors, and a skipped file looks identical to a passing one.
JsonValue load_vector(const std::string& file_name);

}  // namespace vectors
}  // namespace obduck
