#include "obduck/usb_protocol/pb.hpp"

#include <cstring>

namespace obduck {
namespace usb_protocol {
namespace pb {
namespace {

constexpr std::size_t MAX_VARINT_BYTES = 10;

}  // namespace

bool Reader::read_varint(uint64_t& value) {
    if (failed_) {
        return false;
    }
    uint64_t result = 0;
    std::size_t shift = 0;
    std::size_t consumed = 0;
    while (offset_ < length_) {
        const uint8_t byte = data_[offset_];
        ++offset_;
        ++consumed;
        if (consumed > MAX_VARINT_BYTES) {
            failed_ = true;
            return false;
        }
        if (consumed == MAX_VARINT_BYTES && (byte & 0xfe) != 0) {
            // The tenth byte can carry only bit 63 and no continuation. Anything more
            // does not fit a uint64, and shifting it in would silently wrap: a plausible
            // wrong number rather than a refusal.
            failed_ = true;
            return false;
        }
        result |= static_cast<uint64_t>(byte & 0x7f) << shift;
        if ((byte & 0x80) == 0) {
            value = result;
            return true;
        }
        shift += 7;
    }
    failed_ = true;  // a varint that runs off the end of the buffer
    return false;
}

bool Reader::next(uint32_t& field_number, WireType& wire_type) {
    if (failed_ || offset_ >= length_) {
        return false;
    }
    uint64_t tag = 0;
    if (!read_varint(tag)) {
        return false;
    }
    const uint32_t number = static_cast<uint32_t>(tag >> 3);
    const uint8_t kind = static_cast<uint8_t>(tag & 0x07);
    if (number == 0) {
        failed_ = true;
        return false;
    }
    if (kind != 0 && kind != 1 && kind != 2 && kind != 5) {
        failed_ = true;  // groups were removed in proto3 and nothing here emits them
        return false;
    }
    field_number = number;
    wire_type = static_cast<WireType>(kind);
    return true;
}

bool Reader::read_uint32(uint32_t& value) {
    uint64_t wide = 0;
    if (!read_varint(wide)) {
        return false;
    }
    if (wide > 0xffffffffull) {
        failed_ = true;
        return false;
    }
    value = static_cast<uint32_t>(wide);
    return true;
}

bool Reader::read_uint64(uint64_t& value) {
    return read_varint(value);
}

bool Reader::read_bool(bool& value) {
    uint64_t wide = 0;
    if (!read_varint(wide)) {
        return false;
    }
    value = (wide != 0);
    return true;
}

bool Reader::read_enum(uint32_t& value) {
    return read_uint32(value);
}

bool Reader::read_float(float& value) {
    if (failed_ || offset_ + 4 > length_) {
        failed_ = true;
        return false;
    }
    const uint32_t bits = static_cast<uint32_t>(data_[offset_]) |
                          (static_cast<uint32_t>(data_[offset_ + 1]) << 8) |
                          (static_cast<uint32_t>(data_[offset_ + 2]) << 16) |
                          (static_cast<uint32_t>(data_[offset_ + 3]) << 24);
    offset_ += 4;
    float result = 0.0f;
    static_assert(sizeof(result) == sizeof(bits), "float is not 32 bits on this target");
    std::memcpy(&result, &bits, sizeof(result));
    value = result;
    return true;
}

bool Reader::read_length_delimited(const uint8_t*& data_out, std::size_t& length_out) {
    uint64_t declared = 0;
    if (!read_varint(declared)) {
        return false;
    }
    // The declared length is checked against the bytes that actually remain before it is
    // used for anything. Nothing is sized from it.
    if (declared > static_cast<uint64_t>(length_ - offset_)) {
        failed_ = true;
        return false;
    }
    data_out = data_ + offset_;
    length_out = static_cast<std::size_t>(declared);
    offset_ += length_out;
    return true;
}

bool Reader::read_submessage(Reader& sub_out) {
    const uint8_t* data = nullptr;
    std::size_t length = 0;
    if (!read_length_delimited(data, length)) {
        return false;
    }
    sub_out = Reader(data, length);
    return true;
}

bool Reader::skip(WireType wire_type) {
    if (failed_) {
        return false;
    }
    switch (wire_type) {
        case WireType::VARINT: {
            uint64_t ignored = 0;
            return read_varint(ignored);
        }
        case WireType::FIXED64: {
            if (offset_ + 8 > length_) {
                failed_ = true;
                return false;
            }
            offset_ += 8;
            return true;
        }
        case WireType::LENGTH: {
            const uint8_t* data = nullptr;
            std::size_t length = 0;
            return read_length_delimited(data, length);
        }
        case WireType::FIXED32: {
            if (offset_ + 4 > length_) {
                failed_ = true;
                return false;
            }
            offset_ += 4;
            return true;
        }
    }
    failed_ = true;
    return false;
}

bool Writer::write_byte(uint8_t byte) {
    if (failed_ || offset_ >= capacity_) {
        failed_ = true;
        return false;
    }
    data_[offset_] = byte;
    ++offset_;
    return true;
}

bool Writer::write_varint(uint64_t value) {
    uint64_t remaining = value;
    while (remaining >= 0x80) {
        if (!write_byte(static_cast<uint8_t>((remaining & 0x7f) | 0x80))) {
            return false;
        }
        remaining >>= 7;
    }
    return write_byte(static_cast<uint8_t>(remaining));
}

bool Writer::write_tag(uint32_t field_number, WireType wire_type) {
    const uint64_t tag = (static_cast<uint64_t>(field_number) << 3) |
                         static_cast<uint64_t>(wire_type);
    return write_varint(tag);
}

bool Writer::uint32_field(uint32_t field_number, uint32_t value) {
    if (value == 0) {
        return true;
    }
    return write_tag(field_number, WireType::VARINT) && write_varint(value);
}

bool Writer::uint64_field(uint32_t field_number, uint64_t value) {
    if (value == 0) {
        return true;
    }
    return write_tag(field_number, WireType::VARINT) && write_varint(value);
}

bool Writer::bool_field(uint32_t field_number, bool value) {
    if (!value) {
        return true;
    }
    return write_tag(field_number, WireType::VARINT) && write_varint(1);
}

bool Writer::enum_field(uint32_t field_number, uint32_t value) {
    return uint32_field(field_number, value);
}

bool Writer::float_field(uint32_t field_number, float value) {
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    if (bits == 0) {
        return true;  // positive zero is the proto3 default; negative zero is not
    }
    if (!write_tag(field_number, WireType::FIXED32)) {
        return false;
    }
    return write_byte(static_cast<uint8_t>(bits & 0xff)) &&
           write_byte(static_cast<uint8_t>((bits >> 8) & 0xff)) &&
           write_byte(static_cast<uint8_t>((bits >> 16) & 0xff)) &&
           write_byte(static_cast<uint8_t>((bits >> 24) & 0xff));
}

bool Writer::bytes_field(uint32_t field_number, const uint8_t* data, std::size_t length) {
    if (length == 0) {
        return true;
    }
    if (data == nullptr) {
        failed_ = true;
        return false;
    }
    if (!write_tag(field_number, WireType::LENGTH) || !write_varint(length)) {
        return false;
    }
    for (std::size_t index = 0; index < length; ++index) {
        if (!write_byte(data[index])) {
            return false;
        }
    }
    return true;
}

bool Writer::string_field(uint32_t field_number, const char* text, std::size_t length) {
    return bytes_field(field_number, reinterpret_cast<const uint8_t*>(text), length);
}

bool Writer::message_field(uint32_t field_number, const uint8_t* encoded, std::size_t length) {
    if (encoded == nullptr && length != 0) {
        failed_ = true;
        return false;
    }
    if (!write_tag(field_number, WireType::LENGTH) || !write_varint(length)) {
        return false;
    }
    for (std::size_t index = 0; index < length; ++index) {
        if (!write_byte(encoded[index])) {
            return false;
        }
    }
    return true;
}

}  // namespace pb
}  // namespace usb_protocol
}  // namespace obduck
