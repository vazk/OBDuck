#pragma once

// Hex helpers for host tests and committed test vectors.
//
// Test-support code, not firmware: it uses std::string and std::vector, which the RT path
// must not. See this component's README.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace obduck {
namespace vectors {

// Lowercase hex, no separators. Returns false for odd length or a non-hex digit and leaves
// `bytes_out` empty - a malformed vector file must be loud, not silently short.
bool bytes_from_hex(const std::string& text, std::vector<uint8_t>& bytes_out);

// Aborts with the offending text if it is not valid hex. For use where a bad vector file is
// a defect in the repository rather than a runtime condition.
std::vector<uint8_t> require_bytes_from_hex(const std::string& text);

std::string hex_from_bytes(const uint8_t* data, std::size_t length);

std::string hex_from_bytes(const std::vector<uint8_t>& bytes);

}  // namespace vectors
}  // namespace obduck
