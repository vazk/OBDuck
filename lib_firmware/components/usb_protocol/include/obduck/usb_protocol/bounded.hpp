#pragma once

// Fixed-capacity byte and string fields for the USB payload structs.
//
// These are the C++ face of the bounds in schema/usb.options. A bounded field whose encoded
// value exceeds its bound is a decode failure, never a truncation, because a truncated device
// id that still compares equal to something is how the wrong unit gets provisioned. The codec
// underneath is nanopb (D-059); these types exist so the dispatcher and its tests speak in
// terms of lengths and equality rather than nanopb's generated arrays.

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace usb_protocol {
namespace pb {

// Fixed-capacity byte field. `length() == 0` means the proto3 default, which is not encoded.
template <std::size_t CAPACITY>
class BoundedBytes {
public:
    static constexpr std::size_t MAX_BYTES = CAPACITY;

    bool assign(const uint8_t* source, std::size_t source_length) {
        if (source_length > CAPACITY) {
            return false;
        }
        for (std::size_t index = 0; index < source_length; ++index) {
            bytes_[index] = source[index];
        }
        length_ = source_length;
        return true;
    }

    void clear() {
        length_ = 0;
    }

    const uint8_t* data() const {
        return bytes_;
    }

    std::size_t length() const {
        return length_;
    }

    bool empty() const {
        return length_ == 0;
    }

    bool equals(const BoundedBytes& other) const {
        if (length_ != other.length_) {
            return false;
        }
        for (std::size_t index = 0; index < length_; ++index) {
            if (bytes_[index] != other.bytes_[index]) {
                return false;
            }
        }
        return true;
    }

private:
    uint8_t bytes_[CAPACITY] = {};
    std::size_t length_ = 0;
};

// Fixed-capacity UTF-8 field. Not NUL terminated: the length is authoritative, because a
// bounded string that relies on a terminator turns a missing byte into a buffer walk.
template <std::size_t CAPACITY>
class BoundedString {
public:
    static constexpr std::size_t MAX_CHARS = CAPACITY;

    bool assign(const char* source, std::size_t source_length) {
        if (source_length > CAPACITY) {
            return false;
        }
        for (std::size_t index = 0; index < source_length; ++index) {
            chars_[index] = source[index];
        }
        length_ = source_length;
        return true;
    }

    bool assign(const char* text) {
        std::size_t text_length = 0;
        if (text != nullptr) {
            while (text[text_length] != '\0') {
                ++text_length;
            }
        }
        return assign(text, text_length);
    }

    void clear() {
        length_ = 0;
    }

    const char* data() const {
        return chars_;
    }

    std::size_t length() const {
        return length_;
    }

    bool empty() const {
        return length_ == 0;
    }

    bool equals(const char* text) const {
        std::size_t index = 0;
        while (index < length_) {
            if (text[index] == '\0' || text[index] != chars_[index]) {
                return false;
            }
            ++index;
        }
        return text[index] == '\0';
    }

    // Exactly these characters, compared by length: neither side need be terminated.
    bool equals(const char* source, std::size_t source_length) const {
        if (source_length != length_) {
            return false;
        }
        for (std::size_t index = 0; index < length_; ++index) {
            if (source[index] != chars_[index]) {
                return false;
            }
        }
        return true;
    }

private:
    char chars_[CAPACITY] = {};
    std::size_t length_ = 0;
};

}  // namespace pb
}  // namespace usb_protocol
}  // namespace obduck
