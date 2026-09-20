#include "obduck/vectors/hex.hpp"

#include <cstdio>
#include <cstdlib>

namespace obduck {
namespace vectors {
namespace {

bool hex_digit_value(char character, uint8_t& value_out) {
    if (character >= '0' && character <= '9') {
        value_out = static_cast<uint8_t>(character - '0');
        return true;
    }
    if (character >= 'a' && character <= 'f') {
        value_out = static_cast<uint8_t>((character - 'a') + 10);
        return true;
    }
    if (character >= 'A' && character <= 'F') {
        value_out = static_cast<uint8_t>((character - 'A') + 10);
        return true;
    }
    return false;
}

const char HEX_DIGITS[] = "0123456789abcdef";

}  // namespace

bool bytes_from_hex(const std::string& text, std::vector<uint8_t>& bytes_out) {
    bytes_out.clear();

    if ((text.size() % 2) != 0) {
        return false;
    }

    bytes_out.reserve(text.size() / 2);
    for (std::size_t index = 0; index < text.size(); index = index + 2) {
        uint8_t high = 0;
        uint8_t low = 0;
        if (!hex_digit_value(text[index], high) || !hex_digit_value(text[index + 1], low)) {
            bytes_out.clear();
            return false;
        }
        bytes_out.push_back(static_cast<uint8_t>((high << 4) | low));
    }
    return true;
}

std::vector<uint8_t> require_bytes_from_hex(const std::string& text) {
    std::vector<uint8_t> bytes;
    if (!bytes_from_hex(text, bytes)) {
        std::fprintf(stderr, "obduck::vectors: not a hex string: \"%s\"\n", text.c_str());
        std::abort();
    }
    return bytes;
}

std::string hex_from_bytes(const uint8_t* data, std::size_t length) {
    std::string text;
    text.reserve(length * 2);
    for (std::size_t index = 0; index < length; index = index + 1) {
        text.push_back(HEX_DIGITS[(data[index] >> 4) & 0x0f]);
        text.push_back(HEX_DIGITS[data[index] & 0x0f]);
    }
    return text;
}

std::string hex_from_bytes(const std::vector<uint8_t>& bytes) {
    return hex_from_bytes(bytes.data(), bytes.size());
}

}  // namespace vectors
}  // namespace obduck
