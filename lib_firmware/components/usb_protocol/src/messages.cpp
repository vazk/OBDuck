#include "obduck/usb_protocol/messages.hpp"

namespace obduck {
namespace usb_protocol {
namespace {

using pb::Reader;
using pb::WireType;
using pb::Writer;

constexpr std::size_t RESPONSE_STATUS_BUFFER = 128;
constexpr std::size_t PROTOCOL_RANGE_BUFFER = 24;
constexpr std::size_t SIZE_LIMITS_BUFFER = 40;
constexpr std::size_t STATUS_REPORT_BUFFER = 256;
constexpr std::size_t BUNDLE_MANIFEST_BUFFER = 192;
constexpr std::size_t TELEMETRY_SIGNAL_BUFFER = 32;
constexpr std::size_t ACQUISITION_AGE_BUFFER = 32;

bool finish(Writer& writer, std::size_t& length_out) {
    if (writer.failed()) {
        return false;
    }
    length_out = writer.size();
    return true;
}

// --- nested encoders -------------------------------------------------------

bool encode_response_status(const ResponseStatus& message, uint8_t* out, std::size_t capacity,
                            std::size_t& length_out) {
    Writer writer(out, capacity);
    writer.enum_field(1, message.status);
    writer.uint32_field(2, message.detail_code);
    writer.string_field(3, message.human_detail);
    return finish(writer, length_out);
}

bool encode_protocol_range(const ProtocolRange& message, uint8_t* out, std::size_t capacity,
                           std::size_t& length_out) {
    Writer writer(out, capacity);
    writer.uint32_field(1, message.min_major);
    writer.uint32_field(2, message.max_major);
    writer.uint32_field(3, message.max_minor);
    return finish(writer, length_out);
}

bool encode_size_limits(const SizeLimits& message, uint8_t* out, std::size_t capacity,
                        std::size_t& length_out) {
    Writer writer(out, capacity);
    writer.uint32_field(1, message.max_record_payload);
    writer.uint32_field(2, message.max_provision_chunk);
    writer.uint32_field(3, message.max_bundle_bytes);
    writer.uint32_field(4, message.max_pipelined_requests);
    writer.uint32_field(5, message.max_telemetry_signals);
    return finish(writer, length_out);
}

bool encode_status_report(const StatusReport& message, uint8_t* out, std::size_t capacity,
                          std::size_t& length_out) {
    Writer writer(out, capacity);
    writer.bytes_field(1, message.project_id);
    writer.bytes_field(2, message.hub_device_id);
    writer.uint32_field(3, message.project_revision);
    writer.uint32_field(4, message.state_revision);
    writer.bytes_field(5, message.boot_nonce);
    writer.enum_field(6, message.can_mode);
    writer.bool_field(7, message.streaming);
    writer.bool_field(8, message.logging);
    writer.bool_field(9, message.storage_fault);
    writer.bool_field(10, message.configuration_fault);
    writer.bytes_field(11, message.dictionary_sha256);
    writer.uint32_field(12, message.last_error);
    writer.string_field(13, message.fw_version);
    writer.uint64_field(14, message.uptime_us);
    return finish(writer, length_out);
}

bool encode_bundle_manifest(const BundleManifest& message, uint8_t* out, std::size_t capacity,
                            std::size_t& length_out) {
    Writer writer(out, capacity);
    writer.uint32_field(1, message.bundle_format_version);
    writer.bytes_field(2, message.target_device_id);
    writer.string_field(3, message.target_hardware);
    writer.bytes_field(4, message.project_id);
    writer.uint32_field(5, message.project_revision);
    writer.uint64_field(6, message.encoded_size);
    writer.uint64_field(7, message.decoded_size_limit);
    writer.bytes_field(8, message.sha256);
    return finish(writer, length_out);
}

bool encode_telemetry_signal(const TelemetrySignal& message, uint8_t* out,
                             std::size_t capacity, std::size_t& length_out) {
    Writer writer(out, capacity);
    writer.uint32_field(1, message.slot);
    writer.float_field(2, message.value);
    writer.uint32_field(3, message.acquisition_group);
    writer.bool_field(4, message.valid);
    return finish(writer, length_out);
}

bool encode_acquisition_age(const AcquisitionAge& message, uint8_t* out, std::size_t capacity,
                            std::size_t& length_out) {
    Writer writer(out, capacity);
    writer.uint32_field(1, message.acquisition_group);
    writer.uint32_field(2, message.age_ms);
    writer.bool_field(3, message.stale);
    return finish(writer, length_out);
}

// Writes a present submessage into `writer` using a stack scratch buffer.
template <std::size_t BUFFER_SIZE, typename Message, typename Encoder>
bool write_submessage(Writer& writer, uint32_t field_number, const Message& message,
                      Encoder encoder) {
    uint8_t buffer[BUFFER_SIZE] = {};
    std::size_t length = 0;
    if (!encoder(message, buffer, BUFFER_SIZE, length)) {
        return false;
    }
    return writer.message_field(field_number, buffer, length);
}

// --- nested decoders -------------------------------------------------------

bool decode_response_status(Reader& reader, ResponseStatus& message) {
    uint32_t field = 0;
    WireType wire = WireType::VARINT;
    while (reader.next(field, wire)) {
        bool ok = true;
        switch (field) {
            case 1:
                ok = (wire == WireType::VARINT) && reader.read_enum(message.status);
                break;
            case 2:
                ok = (wire == WireType::VARINT) && reader.read_uint32(message.detail_code);
                break;
            case 3:
                ok = (wire == WireType::LENGTH) && reader.read_string(message.human_detail);
                break;
            default:
                ok = reader.skip(wire);
                break;
        }
        if (!ok) {
            return false;
        }
    }
    return !reader.failed();
}

bool decode_protocol_range(Reader& reader, ProtocolRange& message) {
    uint32_t field = 0;
    WireType wire = WireType::VARINT;
    while (reader.next(field, wire)) {
        bool ok = true;
        switch (field) {
            case 1:
                ok = (wire == WireType::VARINT) && reader.read_uint32(message.min_major);
                break;
            case 2:
                ok = (wire == WireType::VARINT) && reader.read_uint32(message.max_major);
                break;
            case 3:
                ok = (wire == WireType::VARINT) && reader.read_uint32(message.max_minor);
                break;
            default:
                ok = reader.skip(wire);
                break;
        }
        if (!ok) {
            return false;
        }
    }
    return !reader.failed();
}

bool decode_size_limits(Reader& reader, SizeLimits& message) {
    uint32_t field = 0;
    WireType wire = WireType::VARINT;
    while (reader.next(field, wire)) {
        bool ok = true;
        switch (field) {
            case 1:
                ok = (wire == WireType::VARINT) &&
                     reader.read_uint32(message.max_record_payload);
                break;
            case 2:
                ok = (wire == WireType::VARINT) &&
                     reader.read_uint32(message.max_provision_chunk);
                break;
            case 3:
                ok = (wire == WireType::VARINT) &&
                     reader.read_uint32(message.max_bundle_bytes);
                break;
            case 4:
                ok = (wire == WireType::VARINT) &&
                     reader.read_uint32(message.max_pipelined_requests);
                break;
            case 5:
                ok = (wire == WireType::VARINT) &&
                     reader.read_uint32(message.max_telemetry_signals);
                break;
            default:
                ok = reader.skip(wire);
                break;
        }
        if (!ok) {
            return false;
        }
    }
    return !reader.failed();
}

bool decode_status_report(Reader& reader, StatusReport& message) {
    uint32_t field = 0;
    WireType wire = WireType::VARINT;
    while (reader.next(field, wire)) {
        bool ok = true;
        switch (field) {
            case 1:
                ok = (wire == WireType::LENGTH) && reader.read_bytes(message.project_id);
                break;
            case 2:
                ok = (wire == WireType::LENGTH) && reader.read_bytes(message.hub_device_id);
                break;
            case 3:
                ok = (wire == WireType::VARINT) &&
                     reader.read_uint32(message.project_revision);
                break;
            case 4:
                ok = (wire == WireType::VARINT) && reader.read_uint32(message.state_revision);
                break;
            case 5:
                ok = (wire == WireType::LENGTH) && reader.read_bytes(message.boot_nonce);
                break;
            case 6:
                ok = (wire == WireType::VARINT) && reader.read_enum(message.can_mode);
                break;
            case 7:
                ok = (wire == WireType::VARINT) && reader.read_bool(message.streaming);
                break;
            case 8:
                ok = (wire == WireType::VARINT) && reader.read_bool(message.logging);
                break;
            case 9:
                ok = (wire == WireType::VARINT) && reader.read_bool(message.storage_fault);
                break;
            case 10:
                ok = (wire == WireType::VARINT) &&
                     reader.read_bool(message.configuration_fault);
                break;
            case 11:
                ok = (wire == WireType::LENGTH) &&
                     reader.read_bytes(message.dictionary_sha256);
                break;
            case 12:
                ok = (wire == WireType::VARINT) && reader.read_uint32(message.last_error);
                break;
            case 13:
                ok = (wire == WireType::LENGTH) && reader.read_string(message.fw_version);
                break;
            case 14:
                ok = (wire == WireType::VARINT) && reader.read_uint64(message.uptime_us);
                break;
            default:
                ok = reader.skip(wire);
                break;
        }
        if (!ok) {
            return false;
        }
    }
    return !reader.failed();
}

bool decode_bundle_manifest(Reader& reader, BundleManifest& message) {
    uint32_t field = 0;
    WireType wire = WireType::VARINT;
    while (reader.next(field, wire)) {
        bool ok = true;
        switch (field) {
            case 1:
                ok = (wire == WireType::VARINT) &&
                     reader.read_uint32(message.bundle_format_version);
                break;
            case 2:
                ok = (wire == WireType::LENGTH) && reader.read_bytes(message.target_device_id);
                break;
            case 3:
                ok = (wire == WireType::LENGTH) &&
                     reader.read_string(message.target_hardware);
                break;
            case 4:
                ok = (wire == WireType::LENGTH) && reader.read_bytes(message.project_id);
                break;
            case 5:
                ok = (wire == WireType::VARINT) &&
                     reader.read_uint32(message.project_revision);
                break;
            case 6:
                ok = (wire == WireType::VARINT) && reader.read_uint64(message.encoded_size);
                break;
            case 7:
                ok = (wire == WireType::VARINT) &&
                     reader.read_uint64(message.decoded_size_limit);
                break;
            case 8:
                ok = (wire == WireType::LENGTH) && reader.read_bytes(message.sha256);
                break;
            default:
                ok = reader.skip(wire);
                break;
        }
        if (!ok) {
            return false;
        }
    }
    return !reader.failed();
}

bool decode_telemetry_signal(Reader& reader, TelemetrySignal& message) {
    uint32_t field = 0;
    WireType wire = WireType::VARINT;
    while (reader.next(field, wire)) {
        bool ok = true;
        switch (field) {
            case 1:
                ok = (wire == WireType::VARINT) && reader.read_uint32(message.slot);
                break;
            case 2:
                ok = (wire == WireType::FIXED32) && reader.read_float(message.value);
                break;
            case 3:
                ok = (wire == WireType::VARINT) &&
                     reader.read_uint32(message.acquisition_group);
                break;
            case 4:
                ok = (wire == WireType::VARINT) && reader.read_bool(message.valid);
                break;
            default:
                ok = reader.skip(wire);
                break;
        }
        if (!ok) {
            return false;
        }
    }
    return !reader.failed();
}

bool decode_acquisition_age(Reader& reader, AcquisitionAge& message) {
    uint32_t field = 0;
    WireType wire = WireType::VARINT;
    while (reader.next(field, wire)) {
        bool ok = true;
        switch (field) {
            case 1:
                ok = (wire == WireType::VARINT) &&
                     reader.read_uint32(message.acquisition_group);
                break;
            case 2:
                ok = (wire == WireType::VARINT) && reader.read_uint32(message.age_ms);
                break;
            case 3:
                ok = (wire == WireType::VARINT) && reader.read_bool(message.stale);
                break;
            default:
                ok = reader.skip(wire);
                break;
        }
        if (!ok) {
            return false;
        }
    }
    return !reader.failed();
}

// Reads a submessage field into `target` using `decoder`, and marks it present.
template <typename Message, typename Decoder>
bool read_submessage(Reader& reader, WireType wire, Message& target, bool& present,
                     Decoder decoder) {
    if (wire != WireType::LENGTH) {
        return false;
    }
    Reader sub(nullptr, 0);
    if (!reader.read_submessage(sub)) {
        return false;
    }
    if (!decoder(sub, target)) {
        return false;
    }
    present = true;
    return true;
}

}  // namespace

// --- response preamble -----------------------------------------------------

bool encode_status_only_payload(const ResponseStatus& status, uint8_t* out,
                                std::size_t capacity, std::size_t& length_out) {
    Writer writer(out, capacity);
    if (!write_submessage<RESPONSE_STATUS_BUFFER>(writer, 1, status, encode_response_status)) {
        return false;
    }
    return finish(writer, length_out);
}

bool decode_response_preamble(const uint8_t* data, std::size_t length,
                              ResponseStatus& status_out) {
    Reader reader(data, length);
    bool present = false;
    uint32_t field = 0;
    WireType wire = WireType::VARINT;
    while (reader.next(field, wire)) {
        bool ok = true;
        if (field == 1) {
            ok = read_submessage(reader, wire, status_out, present, decode_response_status);
        } else {
            ok = reader.skip(wire);
        }
        if (!ok) {
            return false;
        }
    }
    return !reader.failed() && present;
}

// --- Hello -----------------------------------------------------------------

bool encode_hello_request(const HelloRequest& message, uint8_t* out, std::size_t capacity,
                          std::size_t& length_out) {
    Writer writer(out, capacity);
    writer.uint32_field(1, message.console_protocol_major);
    writer.uint32_field(2, message.console_protocol_minor);
    writer.string_field(3, message.console_version);
    return finish(writer, length_out);
}

bool decode_hello_request(const uint8_t* data, std::size_t length, HelloRequest& message_out) {
    Reader reader(data, length);
    uint32_t field = 0;
    WireType wire = WireType::VARINT;
    while (reader.next(field, wire)) {
        bool ok = true;
        switch (field) {
            case 1:
                ok = (wire == WireType::VARINT) &&
                     reader.read_uint32(message_out.console_protocol_major);
                break;
            case 2:
                ok = (wire == WireType::VARINT) &&
                     reader.read_uint32(message_out.console_protocol_minor);
                break;
            case 3:
                ok = (wire == WireType::LENGTH) &&
                     reader.read_string(message_out.console_version);
                break;
            default:
                ok = reader.skip(wire);
                break;
        }
        if (!ok) {
            return false;
        }
    }
    return !reader.failed();
}

bool encode_hello_response(const HelloResponse& message, uint8_t* out, std::size_t capacity,
                           std::size_t& length_out) {
    Writer writer(out, capacity);
    if (!write_submessage<RESPONSE_STATUS_BUFFER>(writer, 1, message.status,
                                                  encode_response_status)) {
        return false;
    }
    writer.enum_field(2, message.device_kind);
    writer.string_field(3, message.hardware_revision);
    writer.string_field(4, message.firmware_version);
    if (message.has_supported &&
        !write_submessage<PROTOCOL_RANGE_BUFFER>(writer, 5, message.supported,
                                                 encode_protocol_range)) {
        return false;
    }
    writer.enum_field(6, message.provisioning_state);
    writer.bytes_field(7, message.factory_wifi_mac);
    writer.bytes_field(8, message.device_id);
    writer.bytes_field(9, message.project_id);
    writer.uint32_field(10, message.project_revision);
    if (message.has_limits && !write_submessage<SIZE_LIMITS_BUFFER>(writer, 11, message.limits,
                                                                    encode_size_limits)) {
        return false;
    }
    writer.bytes_field(12, message.pending_transaction_id);
    return finish(writer, length_out);
}

bool decode_hello_response(const uint8_t* data, std::size_t length,
                           HelloResponse& message_out) {
    Reader reader(data, length);
    bool status_present = false;
    uint32_t field = 0;
    WireType wire = WireType::VARINT;
    while (reader.next(field, wire)) {
        bool ok = true;
        switch (field) {
            case 1:
                ok = read_submessage(reader, wire, message_out.status, status_present,
                                     decode_response_status);
                break;
            case 2:
                ok = (wire == WireType::VARINT) && reader.read_enum(message_out.device_kind);
                break;
            case 3:
                ok = (wire == WireType::LENGTH) &&
                     reader.read_string(message_out.hardware_revision);
                break;
            case 4:
                ok = (wire == WireType::LENGTH) &&
                     reader.read_string(message_out.firmware_version);
                break;
            case 5:
                ok = read_submessage(reader, wire, message_out.supported,
                                     message_out.has_supported, decode_protocol_range);
                break;
            case 6:
                ok = (wire == WireType::VARINT) &&
                     reader.read_enum(message_out.provisioning_state);
                break;
            case 7:
                ok = (wire == WireType::LENGTH) &&
                     reader.read_bytes(message_out.factory_wifi_mac);
                break;
            case 8:
                ok = (wire == WireType::LENGTH) && reader.read_bytes(message_out.device_id);
                break;
            case 9:
                ok = (wire == WireType::LENGTH) && reader.read_bytes(message_out.project_id);
                break;
            case 10:
                ok = (wire == WireType::VARINT) &&
                     reader.read_uint32(message_out.project_revision);
                break;
            case 11:
                ok = read_submessage(reader, wire, message_out.limits, message_out.has_limits,
                                     decode_size_limits);
                break;
            case 12:
                ok = (wire == WireType::LENGTH) &&
                     reader.read_bytes(message_out.pending_transaction_id);
                break;
            default:
                ok = reader.skip(wire);
                break;
        }
        if (!ok) {
            return false;
        }
    }
    return !reader.failed();
}

// --- GetStatus -------------------------------------------------------------

bool encode_get_status_request(const GetStatusRequest&, uint8_t* out, std::size_t capacity,
                               std::size_t& length_out) {
    Writer writer(out, capacity);
    return finish(writer, length_out);
}

bool decode_get_status_request(const uint8_t* data, std::size_t length, GetStatusRequest&) {
    Reader reader(data, length);
    uint32_t field = 0;
    WireType wire = WireType::VARINT;
    while (reader.next(field, wire)) {
        if (!reader.skip(wire)) {
            return false;
        }
    }
    return !reader.failed();
}

bool encode_get_status_response(const GetStatusResponse& message, uint8_t* out,
                                std::size_t capacity, std::size_t& length_out) {
    Writer writer(out, capacity);
    if (!write_submessage<RESPONSE_STATUS_BUFFER>(writer, 1, message.status,
                                                  encode_response_status)) {
        return false;
    }
    if (message.has_report && !write_submessage<STATUS_REPORT_BUFFER>(writer, 2, message.report,
                                                                      encode_status_report)) {
        return false;
    }
    writer.bool_field(3, message.telemetry_subscription_active);
    writer.bool_field(4, message.log_read_session_active);
    writer.enum_field(5, message.provisioning_state);
    writer.bytes_field(6, message.pending_transaction_id);
    return finish(writer, length_out);
}

bool decode_get_status_response(const uint8_t* data, std::size_t length,
                                GetStatusResponse& message_out) {
    Reader reader(data, length);
    bool status_present = false;
    uint32_t field = 0;
    WireType wire = WireType::VARINT;
    while (reader.next(field, wire)) {
        bool ok = true;
        switch (field) {
            case 1:
                ok = read_submessage(reader, wire, message_out.status, status_present,
                                     decode_response_status);
                break;
            case 2:
                ok = read_submessage(reader, wire, message_out.report, message_out.has_report,
                                     decode_status_report);
                break;
            case 3:
                ok = (wire == WireType::VARINT) &&
                     reader.read_bool(message_out.telemetry_subscription_active);
                break;
            case 4:
                ok = (wire == WireType::VARINT) &&
                     reader.read_bool(message_out.log_read_session_active);
                break;
            case 5:
                ok = (wire == WireType::VARINT) &&
                     reader.read_enum(message_out.provisioning_state);
                break;
            case 6:
                ok = (wire == WireType::LENGTH) &&
                     reader.read_bytes(message_out.pending_transaction_id);
                break;
            default:
                ok = reader.skip(wire);
                break;
        }
        if (!ok) {
            return false;
        }
    }
    return !reader.failed();
}

// --- provisioning ----------------------------------------------------------

bool encode_begin_provision_request(const BeginProvisionRequest& message, uint8_t* out,
                                    std::size_t capacity, std::size_t& length_out) {
    Writer writer(out, capacity);
    writer.bytes_field(1, message.transaction_id);
    if (message.has_manifest &&
        !write_submessage<BUNDLE_MANIFEST_BUFFER>(writer, 2, message.manifest,
                                                  encode_bundle_manifest)) {
        return false;
    }
    writer.bool_field(3, message.replace_pending);
    return finish(writer, length_out);
}

bool decode_begin_provision_request(const uint8_t* data, std::size_t length,
                                    BeginProvisionRequest& message_out) {
    Reader reader(data, length);
    uint32_t field = 0;
    WireType wire = WireType::VARINT;
    while (reader.next(field, wire)) {
        bool ok = true;
        switch (field) {
            case 1:
                ok = (wire == WireType::LENGTH) &&
                     reader.read_bytes(message_out.transaction_id);
                break;
            case 2:
                ok = read_submessage(reader, wire, message_out.manifest,
                                     message_out.has_manifest, decode_bundle_manifest);
                break;
            case 3:
                ok = (wire == WireType::VARINT) &&
                     reader.read_bool(message_out.replace_pending);
                break;
            default:
                ok = reader.skip(wire);
                break;
        }
        if (!ok) {
            return false;
        }
    }
    return !reader.failed();
}

bool encode_begin_provision_response(const BeginProvisionResponse& message, uint8_t* out,
                                     std::size_t capacity, std::size_t& length_out) {
    Writer writer(out, capacity);
    if (!write_submessage<RESPONSE_STATUS_BUFFER>(writer, 1, message.status,
                                                  encode_response_status)) {
        return false;
    }
    writer.bytes_field(2, message.transaction_id);
    writer.uint32_field(3, message.next_offset);
    writer.uint32_field(4, message.max_chunk_bytes);
    writer.bool_field(5, message.resumed);
    return finish(writer, length_out);
}

bool decode_begin_provision_response(const uint8_t* data, std::size_t length,
                                     BeginProvisionResponse& message_out) {
    Reader reader(data, length);
    bool status_present = false;
    uint32_t field = 0;
    WireType wire = WireType::VARINT;
    while (reader.next(field, wire)) {
        bool ok = true;
        switch (field) {
            case 1:
                ok = read_submessage(reader, wire, message_out.status, status_present,
                                     decode_response_status);
                break;
            case 2:
                ok = (wire == WireType::LENGTH) &&
                     reader.read_bytes(message_out.transaction_id);
                break;
            case 3:
                ok = (wire == WireType::VARINT) && reader.read_uint32(message_out.next_offset);
                break;
            case 4:
                ok = (wire == WireType::VARINT) &&
                     reader.read_uint32(message_out.max_chunk_bytes);
                break;
            case 5:
                ok = (wire == WireType::VARINT) && reader.read_bool(message_out.resumed);
                break;
            default:
                ok = reader.skip(wire);
                break;
        }
        if (!ok) {
            return false;
        }
    }
    return !reader.failed();
}

bool encode_write_provision_chunk_request(const WriteProvisionChunkRequest& message,
                                          uint8_t* out, std::size_t capacity,
                                          std::size_t& length_out) {
    Writer writer(out, capacity);
    writer.bytes_field(1, message.transaction_id);
    writer.uint32_field(2, message.offset);
    writer.bytes_field(3, message.data);
    return finish(writer, length_out);
}

bool decode_write_provision_chunk_request(const uint8_t* data, std::size_t length,
                                          WriteProvisionChunkRequest& message_out) {
    Reader reader(data, length);
    uint32_t field = 0;
    WireType wire = WireType::VARINT;
    while (reader.next(field, wire)) {
        bool ok = true;
        switch (field) {
            case 1:
                ok = (wire == WireType::LENGTH) &&
                     reader.read_bytes(message_out.transaction_id);
                break;
            case 2:
                ok = (wire == WireType::VARINT) && reader.read_uint32(message_out.offset);
                break;
            case 3:
                ok = (wire == WireType::LENGTH) && reader.read_bytes(message_out.data);
                break;
            default:
                ok = reader.skip(wire);
                break;
        }
        if (!ok) {
            return false;
        }
    }
    return !reader.failed();
}

bool encode_write_provision_chunk_response(const WriteProvisionChunkResponse& message,
                                           uint8_t* out, std::size_t capacity,
                                           std::size_t& length_out) {
    Writer writer(out, capacity);
    if (!write_submessage<RESPONSE_STATUS_BUFFER>(writer, 1, message.status,
                                                  encode_response_status)) {
        return false;
    }
    writer.uint32_field(2, message.next_offset);
    writer.bool_field(3, message.duplicate_accepted);
    return finish(writer, length_out);
}

bool decode_write_provision_chunk_response(const uint8_t* data, std::size_t length,
                                           WriteProvisionChunkResponse& message_out) {
    Reader reader(data, length);
    bool status_present = false;
    uint32_t field = 0;
    WireType wire = WireType::VARINT;
    while (reader.next(field, wire)) {
        bool ok = true;
        switch (field) {
            case 1:
                ok = read_submessage(reader, wire, message_out.status, status_present,
                                     decode_response_status);
                break;
            case 2:
                ok = (wire == WireType::VARINT) && reader.read_uint32(message_out.next_offset);
                break;
            case 3:
                ok = (wire == WireType::VARINT) &&
                     reader.read_bool(message_out.duplicate_accepted);
                break;
            default:
                ok = reader.skip(wire);
                break;
        }
        if (!ok) {
            return false;
        }
    }
    return !reader.failed();
}

bool encode_get_provision_status_request(const GetProvisionStatusRequest& message,
                                         uint8_t* out, std::size_t capacity,
                                         std::size_t& length_out) {
    Writer writer(out, capacity);
    writer.bytes_field(1, message.transaction_id);
    return finish(writer, length_out);
}

bool decode_get_provision_status_request(const uint8_t* data, std::size_t length,
                                         GetProvisionStatusRequest& message_out) {
    Reader reader(data, length);
    uint32_t field = 0;
    WireType wire = WireType::VARINT;
    while (reader.next(field, wire)) {
        bool ok = true;
        switch (field) {
            case 1:
                ok = (wire == WireType::LENGTH) &&
                     reader.read_bytes(message_out.transaction_id);
                break;
            default:
                ok = reader.skip(wire);
                break;
        }
        if (!ok) {
            return false;
        }
    }
    return !reader.failed();
}

bool encode_get_provision_status_response(const GetProvisionStatusResponse& message,
                                          uint8_t* out, std::size_t capacity,
                                          std::size_t& length_out) {
    Writer writer(out, capacity);
    if (!write_submessage<RESPONSE_STATUS_BUFFER>(writer, 1, message.status,
                                                  encode_response_status)) {
        return false;
    }
    writer.bool_field(2, message.transaction_active);
    writer.bytes_field(3, message.transaction_id);
    writer.bytes_field(4, message.manifest_sha256);
    writer.uint32_field(5, message.next_offset);
    writer.uint64_field(6, message.declared_size);
    return finish(writer, length_out);
}

bool decode_get_provision_status_response(const uint8_t* data, std::size_t length,
                                          GetProvisionStatusResponse& message_out) {
    Reader reader(data, length);
    bool status_present = false;
    uint32_t field = 0;
    WireType wire = WireType::VARINT;
    while (reader.next(field, wire)) {
        bool ok = true;
        switch (field) {
            case 1:
                ok = read_submessage(reader, wire, message_out.status, status_present,
                                     decode_response_status);
                break;
            case 2:
                ok = (wire == WireType::VARINT) &&
                     reader.read_bool(message_out.transaction_active);
                break;
            case 3:
                ok = (wire == WireType::LENGTH) &&
                     reader.read_bytes(message_out.transaction_id);
                break;
            case 4:
                ok = (wire == WireType::LENGTH) &&
                     reader.read_bytes(message_out.manifest_sha256);
                break;
            case 5:
                ok = (wire == WireType::VARINT) && reader.read_uint32(message_out.next_offset);
                break;
            case 6:
                ok = (wire == WireType::VARINT) &&
                     reader.read_uint64(message_out.declared_size);
                break;
            default:
                ok = reader.skip(wire);
                break;
        }
        if (!ok) {
            return false;
        }
    }
    return !reader.failed();
}

bool encode_commit_provision_request(const CommitProvisionRequest& message, uint8_t* out,
                                     std::size_t capacity, std::size_t& length_out) {
    Writer writer(out, capacity);
    writer.bytes_field(1, message.transaction_id);
    writer.bytes_field(2, message.sha256);
    writer.uint64_field(3, message.encoded_size);
    return finish(writer, length_out);
}

bool decode_commit_provision_request(const uint8_t* data, std::size_t length,
                                     CommitProvisionRequest& message_out) {
    Reader reader(data, length);
    uint32_t field = 0;
    WireType wire = WireType::VARINT;
    while (reader.next(field, wire)) {
        bool ok = true;
        switch (field) {
            case 1:
                ok = (wire == WireType::LENGTH) &&
                     reader.read_bytes(message_out.transaction_id);
                break;
            case 2:
                ok = (wire == WireType::LENGTH) && reader.read_bytes(message_out.sha256);
                break;
            case 3:
                ok = (wire == WireType::VARINT) &&
                     reader.read_uint64(message_out.encoded_size);
                break;
            default:
                ok = reader.skip(wire);
                break;
        }
        if (!ok) {
            return false;
        }
    }
    return !reader.failed();
}

bool encode_commit_provision_response(const CommitProvisionResponse& message, uint8_t* out,
                                      std::size_t capacity, std::size_t& length_out) {
    Writer writer(out, capacity);
    if (!write_submessage<RESPONSE_STATUS_BUFFER>(writer, 1, message.status,
                                                  encode_response_status)) {
        return false;
    }
    writer.uint32_field(2, message.activated_project_revision);
    writer.bool_field(3, message.reboot_required);
    writer.bool_field(4, message.already_active);
    return finish(writer, length_out);
}

bool decode_commit_provision_response(const uint8_t* data, std::size_t length,
                                      CommitProvisionResponse& message_out) {
    Reader reader(data, length);
    bool status_present = false;
    uint32_t field = 0;
    WireType wire = WireType::VARINT;
    while (reader.next(field, wire)) {
        bool ok = true;
        switch (field) {
            case 1:
                ok = read_submessage(reader, wire, message_out.status, status_present,
                                     decode_response_status);
                break;
            case 2:
                ok = (wire == WireType::VARINT) &&
                     reader.read_uint32(message_out.activated_project_revision);
                break;
            case 3:
                ok = (wire == WireType::VARINT) &&
                     reader.read_bool(message_out.reboot_required);
                break;
            case 4:
                ok = (wire == WireType::VARINT) && reader.read_bool(message_out.already_active);
                break;
            default:
                ok = reader.skip(wire);
                break;
        }
        if (!ok) {
            return false;
        }
    }
    return !reader.failed();
}

bool encode_abort_provision_request(const AbortProvisionRequest& message, uint8_t* out,
                                    std::size_t capacity, std::size_t& length_out) {
    Writer writer(out, capacity);
    writer.bytes_field(1, message.transaction_id);
    return finish(writer, length_out);
}

bool decode_abort_provision_request(const uint8_t* data, std::size_t length,
                                    AbortProvisionRequest& message_out) {
    Reader reader(data, length);
    uint32_t field = 0;
    WireType wire = WireType::VARINT;
    while (reader.next(field, wire)) {
        bool ok = true;
        switch (field) {
            case 1:
                ok = (wire == WireType::LENGTH) &&
                     reader.read_bytes(message_out.transaction_id);
                break;
            default:
                ok = reader.skip(wire);
                break;
        }
        if (!ok) {
            return false;
        }
    }
    return !reader.failed();
}

bool encode_abort_provision_response(const AbortProvisionResponse& message, uint8_t* out,
                                     std::size_t capacity, std::size_t& length_out) {
    Writer writer(out, capacity);
    if (!write_submessage<RESPONSE_STATUS_BUFFER>(writer, 1, message.status,
                                                  encode_response_status)) {
        return false;
    }
    writer.bool_field(2, message.staging_cleared);
    return finish(writer, length_out);
}

bool decode_abort_provision_response(const uint8_t* data, std::size_t length,
                                     AbortProvisionResponse& message_out) {
    Reader reader(data, length);
    bool status_present = false;
    uint32_t field = 0;
    WireType wire = WireType::VARINT;
    while (reader.next(field, wire)) {
        bool ok = true;
        switch (field) {
            case 1:
                ok = read_submessage(reader, wire, message_out.status, status_present,
                                     decode_response_status);
                break;
            case 2:
                ok = (wire == WireType::VARINT) && reader.read_bool(message_out.staging_cleared);
                break;
            default:
                ok = reader.skip(wire);
                break;
        }
        if (!ok) {
            return false;
        }
    }
    return !reader.failed();
}

// --- telemetry -------------------------------------------------------------

bool encode_subscribe_telemetry_request(const SubscribeTelemetryRequest& message,
                                        uint8_t* out, std::size_t capacity,
                                        std::size_t& length_out) {
    Writer writer(out, capacity);
    writer.uint32_field(1, message.requested_hz);
    writer.bytes_field(2, message.expected_dictionary_sha256);
    return finish(writer, length_out);
}

bool decode_subscribe_telemetry_request(const uint8_t* data, std::size_t length,
                                        SubscribeTelemetryRequest& message_out) {
    Reader reader(data, length);
    uint32_t field = 0;
    WireType wire = WireType::VARINT;
    while (reader.next(field, wire)) {
        bool ok = true;
        switch (field) {
            case 1:
                ok = (wire == WireType::VARINT) && reader.read_uint32(message_out.requested_hz);
                break;
            case 2:
                ok = (wire == WireType::LENGTH) &&
                     reader.read_bytes(message_out.expected_dictionary_sha256);
                break;
            default:
                ok = reader.skip(wire);
                break;
        }
        if (!ok) {
            return false;
        }
    }
    return !reader.failed();
}

bool encode_subscribe_telemetry_response(const SubscribeTelemetryResponse& message,
                                         uint8_t* out, std::size_t capacity,
                                         std::size_t& length_out) {
    Writer writer(out, capacity);
    if (!write_submessage<RESPONSE_STATUS_BUFFER>(writer, 1, message.status,
                                                  encode_response_status)) {
        return false;
    }
    writer.uint32_field(2, message.granted_hz);
    writer.bytes_field(3, message.dictionary_sha256);
    writer.uint32_field(4, message.max_signals_per_event);
    return finish(writer, length_out);
}

bool decode_subscribe_telemetry_response(const uint8_t* data, std::size_t length,
                                         SubscribeTelemetryResponse& message_out) {
    Reader reader(data, length);
    bool status_present = false;
    uint32_t field = 0;
    WireType wire = WireType::VARINT;
    while (reader.next(field, wire)) {
        bool ok = true;
        switch (field) {
            case 1:
                ok = read_submessage(reader, wire, message_out.status, status_present,
                                     decode_response_status);
                break;
            case 2:
                ok = (wire == WireType::VARINT) && reader.read_uint32(message_out.granted_hz);
                break;
            case 3:
                ok = (wire == WireType::LENGTH) &&
                     reader.read_bytes(message_out.dictionary_sha256);
                break;
            case 4:
                ok = (wire == WireType::VARINT) &&
                     reader.read_uint32(message_out.max_signals_per_event);
                break;
            default:
                ok = reader.skip(wire);
                break;
        }
        if (!ok) {
            return false;
        }
    }
    return !reader.failed();
}

bool encode_unsubscribe_telemetry_request(const UnsubscribeTelemetryRequest&, uint8_t* out,
                                          std::size_t capacity, std::size_t& length_out) {
    Writer writer(out, capacity);
    return finish(writer, length_out);
}

bool decode_unsubscribe_telemetry_request(const uint8_t* data, std::size_t length,
                                          UnsubscribeTelemetryRequest&) {
    Reader reader(data, length);
    uint32_t field = 0;
    WireType wire = WireType::VARINT;
    while (reader.next(field, wire)) {
        if (!reader.skip(wire)) {
            return false;
        }
    }
    return !reader.failed();
}

bool encode_unsubscribe_telemetry_response(const UnsubscribeTelemetryResponse& message,
                                           uint8_t* out, std::size_t capacity,
                                           std::size_t& length_out) {
    Writer writer(out, capacity);
    if (!write_submessage<RESPONSE_STATUS_BUFFER>(writer, 1, message.status,
                                                  encode_response_status)) {
        return false;
    }
    writer.bool_field(2, message.was_subscribed);
    return finish(writer, length_out);
}

bool decode_unsubscribe_telemetry_response(const uint8_t* data, std::size_t length,
                                           UnsubscribeTelemetryResponse& message_out) {
    Reader reader(data, length);
    bool status_present = false;
    uint32_t field = 0;
    WireType wire = WireType::VARINT;
    while (reader.next(field, wire)) {
        bool ok = true;
        switch (field) {
            case 1:
                ok = read_submessage(reader, wire, message_out.status, status_present,
                                     decode_response_status);
                break;
            case 2:
                ok = (wire == WireType::VARINT) && reader.read_bool(message_out.was_subscribed);
                break;
            default:
                ok = reader.skip(wire);
                break;
        }
        if (!ok) {
            return false;
        }
    }
    return !reader.failed();
}

bool encode_telemetry_event(const TelemetryEvent& message, uint8_t* out, std::size_t capacity,
                            std::size_t& length_out) {
    if (message.signal_count > MAX_TELEMETRY_SIGNALS ||
        message.age_count > MAX_ACQUISITION_GROUPS) {
        return false;
    }
    Writer writer(out, capacity);
    writer.bytes_field(1, message.dictionary_sha256);
    writer.uint64_field(2, message.monotonic_us);
    for (std::size_t index = 0; index < message.signal_count; ++index) {
        if (!write_submessage<TELEMETRY_SIGNAL_BUFFER>(writer, 3, message.signals[index],
                                                       encode_telemetry_signal)) {
            return false;
        }
    }
    for (std::size_t index = 0; index < message.age_count; ++index) {
        if (!write_submessage<ACQUISITION_AGE_BUFFER>(writer, 4, message.ages[index],
                                                      encode_acquisition_age)) {
            return false;
        }
    }
    writer.uint32_field(5, message.dropped_since_last);
    writer.uint32_field(6, message.sequence);
    return finish(writer, length_out);
}

bool decode_telemetry_event(const uint8_t* data, std::size_t length,
                            TelemetryEvent& message_out) {
    Reader reader(data, length);
    message_out.signal_count = 0;
    message_out.age_count = 0;
    uint32_t field = 0;
    WireType wire = WireType::VARINT;
    while (reader.next(field, wire)) {
        bool ok = true;
        switch (field) {
            case 1:
                ok = (wire == WireType::LENGTH) &&
                     reader.read_bytes(message_out.dictionary_sha256);
                break;
            case 2:
                ok = (wire == WireType::VARINT) && reader.read_uint64(message_out.monotonic_us);
                break;
            case 3: {
                // More entries than the schema allows is a decode failure, not a silent
                // drop: a consumer that renders a truncated event is rendering something
                // the publisher did not send.
                if (message_out.signal_count >= MAX_TELEMETRY_SIGNALS) {
                    return false;
                }
                bool present = false;
                ok = read_submessage(reader, wire,
                                     message_out.signals[message_out.signal_count], present,
                                     decode_telemetry_signal);
                if (ok) {
                    ++message_out.signal_count;
                }
                break;
            }
            case 4: {
                if (message_out.age_count >= MAX_ACQUISITION_GROUPS) {
                    return false;
                }
                bool present = false;
                ok = read_submessage(reader, wire, message_out.ages[message_out.age_count],
                                     present, decode_acquisition_age);
                if (ok) {
                    ++message_out.age_count;
                }
                break;
            }
            case 5:
                ok = (wire == WireType::VARINT) &&
                     reader.read_uint32(message_out.dropped_since_last);
                break;
            case 6:
                ok = (wire == WireType::VARINT) && reader.read_uint32(message_out.sequence);
                break;
            default:
                ok = reader.skip(wire);
                break;
        }
        if (!ok) {
            return false;
        }
    }
    return !reader.failed();
}

}  // namespace usb_protocol
}  // namespace obduck
