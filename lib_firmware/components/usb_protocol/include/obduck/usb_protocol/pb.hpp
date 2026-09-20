#pragma once

// A bounded protobuf reader and writer for the MVP USB payloads.
//
// Why this exists rather than generated nanopb code: versions.json records that nanopb's
// integration method (git submodule, idf_component.yml git ref, or vendored) is still an
// open decision, and nanopb is not installed on this bench. The record envelope, validation
// ordering, dispatcher authority and backpressure — the substance of gate G2 — do not depend
// on that decision, and blocking them on a packaging question would be the wrong trade.
//
// What keeps this honest: the wire bytes in schema/testvectors/usb_messages_v1.json are
// produced by `protoc --encode`, not by this code. Both endpoints must decode protoc's bytes
// into the expected fields AND re-encode them byte for byte. When nanopb and ts-proto do
// arrive they are verified against the same file, so swapping either in is a mechanical
// change with a test that already exists.
//
// Deliberately a subset: varint, fixed32, length-delimited. No groups, no packed repeated
// scalars (the schema has none), no maps. It allocates nothing and writes nothing outside
// the caller's buffer.

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace usb_protocol {
namespace pb {

enum class WireType : uint8_t {
    VARINT = 0,
    FIXED64 = 1,
    LENGTH = 2,
    FIXED32 = 5
};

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

private:
    char chars_[CAPACITY] = {};
    std::size_t length_ = 0;
};

class Reader {
public:
    Reader(const uint8_t* data, std::size_t length) : data_(data), length_(length) {
        if (data == nullptr && length != 0) {
            failed_ = true;
            length_ = 0;
        }
    }

    // Reads the next tag. Returns false at the end of the buffer or on a malformed tag;
    // failed() distinguishes the two.
    bool next(uint32_t& field_number, WireType& wire_type);

    bool at_end() const {
        return offset_ >= length_;
    }

    bool failed() const {
        return failed_;
    }

    bool read_varint(uint64_t& value);
    bool read_uint32(uint32_t& value);
    bool read_uint64(uint64_t& value);
    bool read_bool(bool& value);
    bool read_enum(uint32_t& value);
    bool read_float(float& value);

    // Returns a view into the source buffer. Nothing is copied and nothing is allocated.
    bool read_length_delimited(const uint8_t*& data_out, std::size_t& length_out);

    template <std::size_t CAPACITY>
    bool read_bytes(BoundedBytes<CAPACITY>& field) {
        const uint8_t* data = nullptr;
        std::size_t length = 0;
        if (!read_length_delimited(data, length)) {
            return false;
        }
        // Exceeding the declared bound is a decode failure, never a truncation. A truncated
        // identifier that still verifies against something is how a wrong device gets
        // provisioned.
        if (!field.assign(data, length)) {
            failed_ = true;
            return false;
        }
        return true;
    }

    template <std::size_t CAPACITY>
    bool read_string(BoundedString<CAPACITY>& field) {
        const uint8_t* data = nullptr;
        std::size_t length = 0;
        if (!read_length_delimited(data, length)) {
            return false;
        }
        if (!field.assign(reinterpret_cast<const char*>(data), length)) {
            failed_ = true;
            return false;
        }
        return true;
    }

    // Enters a submessage. The returned reader is bounded by the submessage length.
    bool read_submessage(Reader& sub_out);

    bool skip(WireType wire_type);

private:
    const uint8_t* data_ = nullptr;
    std::size_t length_ = 0;
    std::size_t offset_ = 0;
    bool failed_ = false;
};

class Writer {
public:
    Writer(uint8_t* data, std::size_t capacity) : data_(data), capacity_(capacity) {
        if (data == nullptr && capacity != 0) {
            failed_ = true;
            capacity_ = 0;
        }
    }

    // proto3 default values are not encoded, which is what makes the output byte-identical
    // to `protoc --encode`.
    bool uint32_field(uint32_t field_number, uint32_t value);
    bool uint64_field(uint32_t field_number, uint64_t value);
    bool bool_field(uint32_t field_number, bool value);
    bool enum_field(uint32_t field_number, uint32_t value);
    bool float_field(uint32_t field_number, float value);
    bool bytes_field(uint32_t field_number, const uint8_t* data, std::size_t length);
    bool string_field(uint32_t field_number, const char* text, std::size_t length);

    // A submessage is written whenever it is present, including when it encodes to zero
    // bytes: presence is meaningful for a message field where it is not for a scalar.
    bool message_field(uint32_t field_number, const uint8_t* encoded, std::size_t length);

    template <std::size_t CAPACITY>
    bool bytes_field(uint32_t field_number, const BoundedBytes<CAPACITY>& field) {
        return bytes_field(field_number, field.data(), field.length());
    }

    template <std::size_t CAPACITY>
    bool string_field(uint32_t field_number, const BoundedString<CAPACITY>& field) {
        return string_field(field_number, field.data(), field.length());
    }

    std::size_t size() const {
        return offset_;
    }

    bool failed() const {
        return failed_;
    }

private:
    bool write_byte(uint8_t byte);
    bool write_varint(uint64_t value);
    bool write_tag(uint32_t field_number, WireType wire_type);

    uint8_t* data_ = nullptr;
    std::size_t capacity_ = 0;
    std::size_t offset_ = 0;
    bool failed_ = false;
};

}  // namespace pb
}  // namespace usb_protocol
}  // namespace obduck
