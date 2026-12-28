// The object transfer's payload messages over nanopb (D-094).
//
// The same discipline as messages.cpp: the typed struct converts into the generated one and
// nanopb does the bytes, under the bounds in schema/usb.options and control.options; the
// conversions never invent a value. The small helpers at the top repeat messages.cpp's private
// ones rather than share a header with it, so this family stays out of the G2 codec's file.
//
// Every buffer is the caller's or the stack's. nanopb is built without PB_ENABLE_MALLOC.

#include "obduck/usb_protocol/object_messages.hpp"

#include "pb_decode.h"
#include "pb_encode.h"
#include "usb.pb.h"

#include <cstring>
#include <type_traits>

namespace obduck {
namespace usb_protocol {
namespace {

const uint8_t EMPTY_INPUT[1] = {0};

// The typed bounds and the generated ones must agree, or a conversion would either refuse a
// legal value or copy past an array.
static_assert(sizeof(obduck_usb_GetObjectStatusResponse::supported_formats) / sizeof(uint32_t) ==
                  MAX_SUPPORTED_OBJECT_FORMATS,
              "usb.options supported_formats max_count must equal MAX_SUPPORTED_OBJECT_FORMATS");
static_assert(sizeof(obduck_usb_GetObjectStatusResponse::boot_detail) == MAX_BOOT_DETAIL_CHARS + 1,
              "usb.options boot_detail and BootDetail must agree");
static_assert(sizeof(obduck_ctl_ObjectManifest::target_hw) == HardwareString::MAX_CHARS + 1,
              "control.options ObjectManifest.target_hw and HardwareString must agree");
static_assert(sizeof(obduck_usb_WriteObjectChunkRequest_data_t::bytes) == MAX_OBJECT_CHUNK_BYTES,
              "usb.options WriteObjectChunkRequest.data and MAX_OBJECT_CHUNK_BYTES must agree");

// The budgets the dispatcher sizes its buffers from hold the widest message nanopb can emit.
static_assert(MAX_OBJECT_REQUEST_ENCODED >= obduck_usb_WriteObjectChunkRequest_size &&
                  MAX_OBJECT_REQUEST_ENCODED >= obduck_usb_BeginObjectTransferRequest_size &&
                  MAX_OBJECT_REQUEST_ENCODED >= obduck_usb_CommitObjectTransferRequest_size,
              "MAX_OBJECT_REQUEST_ENCODED is smaller than nanopb's bound");
static_assert(MAX_OBJECT_RESPONSE_ENCODED >= obduck_usb_BeginObjectTransferResponse_size &&
                  MAX_OBJECT_RESPONSE_ENCODED >= obduck_usb_WriteObjectChunkResponse_size &&
                  MAX_OBJECT_RESPONSE_ENCODED >= obduck_usb_GetObjectTransferStatusResponse_size &&
                  MAX_OBJECT_RESPONSE_ENCODED >= obduck_usb_CommitObjectTransferResponse_size &&
                  MAX_OBJECT_RESPONSE_ENCODED >= obduck_usb_AbortObjectTransferResponse_size &&
                  MAX_OBJECT_RESPONSE_ENCODED >= obduck_usb_IdentifyGaugeResponse_size,
              "MAX_OBJECT_RESPONSE_ENCODED is smaller than nanopb's bound");
static_assert(MAX_GET_OBJECT_STATUS_RESPONSE_ENCODED >= obduck_usb_GetObjectStatusResponse_size,
              "MAX_GET_OBJECT_STATUS_RESPONSE_ENCODED is smaller than nanopb's bound");
static_assert(MAX_OBJECT_MANIFEST_ENCODED >= obduck_ctl_ObjectManifest_size,
              "MAX_OBJECT_MANIFEST_ENCODED is smaller than nanopb's bound");

template <typename Enum>
uint32_t enum_number(const Enum& field) {
    typename std::underlying_type<Enum>::type number = 0;
    static_assert(sizeof(number) == sizeof(field), "an enum is stored as its underlying type");
    std::memcpy(&number, &field, sizeof(number));
    return static_cast<uint32_t>(number);
}

template <typename Generated>
bool encode_generated(const pb_msgdesc_t* fields, const Generated& message, uint8_t* out,
                      std::size_t capacity, std::size_t& length_out) {
    length_out = 0;
    if (out == nullptr && capacity != 0) {
        return false;
    }
    uint8_t scratch[1] = {0};
    pb_ostream_t stream = pb_ostream_from_buffer(out == nullptr ? scratch : out, capacity);
    if (!pb_encode(&stream, fields, &message)) {
        return false;
    }
    length_out = stream.bytes_written;
    return true;
}

template <typename Generated>
bool decode_generated(const pb_msgdesc_t* fields, Generated& message, const uint8_t* data,
                      std::size_t length) {
    if (data == nullptr && length != 0) {
        return false;
    }
    pb_istream_t stream = pb_istream_from_buffer(data == nullptr ? EMPTY_INPUT : data, length);
    return pb_decode(&stream, fields, &message);
}

template <typename GeneratedBytes, std::size_t CAPACITY>
bool bytes_to_generated(GeneratedBytes& out, const pb::BoundedBytes<CAPACITY>& in) {
    if (in.length() > sizeof(out.bytes)) {
        return false;
    }
    out.size = static_cast<pb_size_t>(in.length());
    std::memcpy(out.bytes, in.data(), in.length());
    return true;
}

template <std::size_t CAPACITY, typename GeneratedBytes>
bool bytes_from_generated(pb::BoundedBytes<CAPACITY>& out, const GeneratedBytes& in) {
    return out.assign(in.bytes, in.size);
}

template <std::size_t ARRAY, std::size_t CAPACITY>
bool string_to_generated(char (&out)[ARRAY], const pb::BoundedString<CAPACITY>& in) {
    if (in.length() >= ARRAY) {
        return false;
    }
    std::memcpy(out, in.data(), in.length());
    out[in.length()] = '\0';
    return true;
}

template <std::size_t CAPACITY, std::size_t ARRAY>
bool string_from_generated(pb::BoundedString<CAPACITY>& out, const char (&in)[ARRAY]) {
    std::size_t length = 0;
    while (length < ARRAY && in[length] != '\0') {
        ++length;
    }
    return out.assign(in, length);
}

bool status_to_generated(obduck_usb_ResponseStatus& out, const ResponseStatus& in) {
    out.status = static_cast<obduck_ctl_StatusCode>(in.status);
    out.detail_code = in.detail_code;
    return string_to_generated(out.human_detail, in.human_detail);
}

bool status_from_generated(ResponseStatus& out, const obduck_usb_ResponseStatus& in) {
    out.status = enum_number(in.status);
    out.detail_code = in.detail_code;
    return string_from_generated(out.human_detail, in.human_detail);
}

bool manifest_to_generated(obduck_ctl_ObjectManifest& out, const ObjectManifest& in) {
    if (!bytes_to_generated(out.object_id, in.object_id) ||
        !bytes_to_generated(out.target_device_id, in.target_device_id) ||
        !string_to_generated(out.target_hw, in.target_hw) ||
        !bytes_to_generated(out.sha256, in.sha256)) {
        return false;
    }
    out.object_type = static_cast<obduck_ctl_ObjectType>(in.object_type);
    out.format_version = in.format_version;
    out.encoded_size = in.encoded_size;
    out.decoded_size_limit = in.decoded_size_limit;
    return true;
}

bool manifest_from_generated(ObjectManifest& out, const obduck_ctl_ObjectManifest& in) {
    if (!bytes_from_generated(out.object_id, in.object_id) ||
        !bytes_from_generated(out.target_device_id, in.target_device_id) ||
        !string_from_generated(out.target_hw, in.target_hw) ||
        !bytes_from_generated(out.sha256, in.sha256)) {
        return false;
    }
    out.object_type = enum_number(in.object_type);
    out.format_version = in.format_version;
    out.encoded_size = in.encoded_size;
    out.decoded_size_limit = in.decoded_size_limit;
    return true;
}

bool stored_to_generated(obduck_usb_StoredObject& out, const StoredObjectStatus& in) {
    out.encoded_size = in.encoded_size;
    out.format_version = in.format_version;
    return bytes_to_generated(out.sha256, in.sha256);
}

bool stored_from_generated(StoredObjectStatus& out, const obduck_usb_StoredObject& in) {
    out.present = true;
    out.encoded_size = in.encoded_size;
    out.format_version = in.format_version;
    return bytes_from_generated(out.sha256, in.sha256);
}

// One of DisplaySupport's lists of enum values. The typed side holds each value as the
// number it is; nanopb's array holds it through the enum type, which carries any 32-bit
// number because every display.proto enum is generated unsigned (D-091).
template <typename Enum, std::size_t N, std::size_t M>
bool values_to_generated(Enum (&out)[N], pb_size_t& out_count, const uint32_t (&in)[M],
                         std::size_t count) {
    static_assert(N == M, "usb.options and object_service.hpp bound this list alike");
    if (count > N) {
        return false;
    }
    for (std::size_t index = 0; index < count; ++index) {
        out[index] = static_cast<Enum>(in[index]);
    }
    out_count = static_cast<pb_size_t>(count);
    return true;
}

template <typename Enum, std::size_t N, std::size_t M>
void values_from_generated(uint32_t (&out)[N], std::size_t& out_count, const Enum (&in)[M],
                           pb_size_t count) {
    static_assert(N == M, "usb.options and object_service.hpp bound this list alike");
    // nanopb never decodes more than the array holds.
    out_count = count < N ? count : N;
    for (std::size_t index = 0; index < out_count; ++index) {
        out[index] = enum_number(in[index]);
    }
}

bool support_to_generated(obduck_usb_DisplayObjectStatus& out, const DisplaySupport& in) {
    out.has_supported = in.present;
    if (!in.present) {
        return true;
    }
    return values_to_generated(out.supported.gauge_styles, out.supported.gauge_styles_count,
                               in.gauge_styles, in.gauge_style_count) &&
           values_to_generated(out.supported.value_fonts, out.supported.value_fonts_count,
                               in.value_fonts, in.value_font_count) &&
           values_to_generated(out.supported.display_units, out.supported.display_units_count,
                               in.display_units, in.display_unit_count);
}

void support_from_generated(DisplaySupport& out, const obduck_usb_DisplayObjectStatus& in) {
    out.present = in.has_supported;
    if (!in.has_supported) {
        return;
    }
    values_from_generated(out.gauge_styles, out.gauge_style_count, in.supported.gauge_styles,
                          in.supported.gauge_styles_count);
    values_from_generated(out.value_fonts, out.value_font_count, in.supported.value_fonts,
                          in.supported.value_fonts_count);
    values_from_generated(out.display_units, out.display_unit_count, in.supported.display_units,
                          in.supported.display_units_count);
}

#define OBDUCK_OBJECT_STATUS_TO(generated, message)                      \
    (generated).has_status = true;                                       \
    if (!status_to_generated((generated).status, (message).status)) {    \
        return false;                                                    \
    }

#define OBDUCK_OBJECT_STATUS_FROM(message, generated)                        \
    if ((generated).has_status &&                                            \
        !status_from_generated((message).status, (generated).status)) {      \
        return false;                                                        \
    }

}  // namespace

// --- the manifest ----------------------------------------------------------------------------

bool encode_object_manifest(const ObjectManifest& message, uint8_t* out, std::size_t capacity,
                            std::size_t& length_out) {
    length_out = 0;
    obduck_ctl_ObjectManifest generated = obduck_ctl_ObjectManifest_init_zero;
    if (!manifest_to_generated(generated, message)) {
        return false;
    }
    return encode_generated(obduck_ctl_ObjectManifest_fields, generated, out, capacity,
                            length_out);
}

bool decode_object_manifest(const uint8_t* data, std::size_t length,
                            ObjectManifest& message_out) {
    message_out = ObjectManifest();
    obduck_ctl_ObjectManifest generated = obduck_ctl_ObjectManifest_init_zero;
    if (!decode_generated(obduck_ctl_ObjectManifest_fields, generated, data, length)) {
        return false;
    }
    return manifest_from_generated(message_out, generated);
}

// --- BeginObjectTransfer ---------------------------------------------------------------------

bool encode_begin_object_transfer_request(const BeginObjectTransferRequest& message,
                                          uint8_t* out, std::size_t capacity,
                                          std::size_t& length_out) {
    length_out = 0;
    obduck_usb_BeginObjectTransferRequest generated =
        obduck_usb_BeginObjectTransferRequest_init_zero;
    if (!bytes_to_generated(generated.transaction_id, message.transaction_id)) {
        return false;
    }
    generated.has_manifest = message.has_manifest;
    if (message.has_manifest && !manifest_to_generated(generated.manifest, message.manifest)) {
        return false;
    }
    return encode_generated(obduck_usb_BeginObjectTransferRequest_fields, generated, out,
                            capacity, length_out);
}

bool decode_begin_object_transfer_request(const uint8_t* data, std::size_t length,
                                          BeginObjectTransferRequest& message_out) {
    message_out = BeginObjectTransferRequest();
    obduck_usb_BeginObjectTransferRequest generated =
        obduck_usb_BeginObjectTransferRequest_init_zero;
    if (!decode_generated(obduck_usb_BeginObjectTransferRequest_fields, generated, data,
                          length)) {
        return false;
    }
    if (!bytes_from_generated(message_out.transaction_id, generated.transaction_id)) {
        return false;
    }
    message_out.has_manifest = generated.has_manifest;
    return !generated.has_manifest ||
           manifest_from_generated(message_out.manifest, generated.manifest);
}

bool encode_begin_object_transfer_response(const BeginObjectTransferResponse& message,
                                           uint8_t* out, std::size_t capacity,
                                           std::size_t& length_out) {
    length_out = 0;
    obduck_usb_BeginObjectTransferResponse generated =
        obduck_usb_BeginObjectTransferResponse_init_zero;
    OBDUCK_OBJECT_STATUS_TO(generated, message);
    if (!bytes_to_generated(generated.transaction_id, message.transaction_id)) {
        return false;
    }
    generated.next_offset = message.next_offset;
    generated.max_chunk_bytes = message.max_chunk_bytes;
    generated.resumed = message.resumed;
    return encode_generated(obduck_usb_BeginObjectTransferResponse_fields, generated, out,
                            capacity, length_out);
}

bool decode_begin_object_transfer_response(const uint8_t* data, std::size_t length,
                                           BeginObjectTransferResponse& message_out) {
    message_out = BeginObjectTransferResponse();
    obduck_usb_BeginObjectTransferResponse generated =
        obduck_usb_BeginObjectTransferResponse_init_zero;
    if (!decode_generated(obduck_usb_BeginObjectTransferResponse_fields, generated, data,
                          length)) {
        return false;
    }
    OBDUCK_OBJECT_STATUS_FROM(message_out, generated);
    message_out.next_offset = generated.next_offset;
    message_out.max_chunk_bytes = generated.max_chunk_bytes;
    message_out.resumed = generated.resumed;
    return bytes_from_generated(message_out.transaction_id, generated.transaction_id);
}

// --- WriteObjectChunk ------------------------------------------------------------------------

bool encode_write_object_chunk_request(const WriteObjectChunkRequest& message, uint8_t* out,
                                       std::size_t capacity, std::size_t& length_out) {
    length_out = 0;
    obduck_usb_WriteObjectChunkRequest generated = obduck_usb_WriteObjectChunkRequest_init_zero;
    if (!bytes_to_generated(generated.transaction_id, message.transaction_id) ||
        !bytes_to_generated(generated.data, message.data)) {
        return false;
    }
    generated.offset = message.offset;
    return encode_generated(obduck_usb_WriteObjectChunkRequest_fields, generated, out, capacity,
                            length_out);
}

bool decode_write_object_chunk_request(const uint8_t* data, std::size_t length,
                                       WriteObjectChunkRequest& message_out) {
    message_out = WriteObjectChunkRequest();
    obduck_usb_WriteObjectChunkRequest generated = obduck_usb_WriteObjectChunkRequest_init_zero;
    if (!decode_generated(obduck_usb_WriteObjectChunkRequest_fields, generated, data, length)) {
        return false;
    }
    message_out.offset = generated.offset;
    return bytes_from_generated(message_out.transaction_id, generated.transaction_id) &&
           bytes_from_generated(message_out.data, generated.data);
}

bool encode_write_object_chunk_response(const WriteObjectChunkResponse& message, uint8_t* out,
                                        std::size_t capacity, std::size_t& length_out) {
    length_out = 0;
    obduck_usb_WriteObjectChunkResponse generated =
        obduck_usb_WriteObjectChunkResponse_init_zero;
    OBDUCK_OBJECT_STATUS_TO(generated, message);
    generated.next_offset = message.next_offset;
    generated.duplicate_accepted = message.duplicate_accepted;
    return encode_generated(obduck_usb_WriteObjectChunkResponse_fields, generated, out, capacity,
                            length_out);
}

bool decode_write_object_chunk_response(const uint8_t* data, std::size_t length,
                                        WriteObjectChunkResponse& message_out) {
    message_out = WriteObjectChunkResponse();
    obduck_usb_WriteObjectChunkResponse generated =
        obduck_usb_WriteObjectChunkResponse_init_zero;
    if (!decode_generated(obduck_usb_WriteObjectChunkResponse_fields, generated, data, length)) {
        return false;
    }
    OBDUCK_OBJECT_STATUS_FROM(message_out, generated);
    message_out.next_offset = generated.next_offset;
    message_out.duplicate_accepted = generated.duplicate_accepted;
    return true;
}

// --- GetObjectTransferStatus -----------------------------------------------------------------

bool encode_get_object_transfer_status_request(const GetObjectTransferStatusRequest& message,
                                               uint8_t* out, std::size_t capacity,
                                               std::size_t& length_out) {
    (void)message;
    obduck_usb_GetObjectTransferStatusRequest generated =
        obduck_usb_GetObjectTransferStatusRequest_init_zero;
    return encode_generated(obduck_usb_GetObjectTransferStatusRequest_fields, generated, out,
                            capacity, length_out);
}

bool decode_get_object_transfer_status_request(const uint8_t* data, std::size_t length,
                                               GetObjectTransferStatusRequest& message_out) {
    message_out = GetObjectTransferStatusRequest();
    obduck_usb_GetObjectTransferStatusRequest generated =
        obduck_usb_GetObjectTransferStatusRequest_init_zero;
    return decode_generated(obduck_usb_GetObjectTransferStatusRequest_fields, generated, data,
                            length);
}

bool encode_get_object_transfer_status_response(const GetObjectTransferStatusResponse& message,
                                                uint8_t* out, std::size_t capacity,
                                                std::size_t& length_out) {
    length_out = 0;
    obduck_usb_GetObjectTransferStatusResponse generated =
        obduck_usb_GetObjectTransferStatusResponse_init_zero;
    OBDUCK_OBJECT_STATUS_TO(generated, message);
    if (!bytes_to_generated(generated.transaction_id, message.transaction_id) ||
        !bytes_to_generated(generated.manifest_sha256, message.manifest_sha256)) {
        return false;
    }
    generated.transaction_active = message.transaction_active;
    generated.object_type = static_cast<obduck_ctl_ObjectType>(message.object_type);
    generated.next_offset = message.next_offset;
    generated.declared_size = message.declared_size;
    return encode_generated(obduck_usb_GetObjectTransferStatusResponse_fields, generated, out,
                            capacity, length_out);
}

bool decode_get_object_transfer_status_response(const uint8_t* data, std::size_t length,
                                                GetObjectTransferStatusResponse& message_out) {
    message_out = GetObjectTransferStatusResponse();
    obduck_usb_GetObjectTransferStatusResponse generated =
        obduck_usb_GetObjectTransferStatusResponse_init_zero;
    if (!decode_generated(obduck_usb_GetObjectTransferStatusResponse_fields, generated, data,
                          length)) {
        return false;
    }
    OBDUCK_OBJECT_STATUS_FROM(message_out, generated);
    message_out.transaction_active = generated.transaction_active;
    message_out.object_type = enum_number(generated.object_type);
    message_out.next_offset = generated.next_offset;
    message_out.declared_size = generated.declared_size;
    return bytes_from_generated(message_out.transaction_id, generated.transaction_id) &&
           bytes_from_generated(message_out.manifest_sha256, generated.manifest_sha256);
}

// --- CommitObjectTransfer --------------------------------------------------------------------

bool encode_commit_object_transfer_request(const CommitObjectTransferRequest& message,
                                           uint8_t* out, std::size_t capacity,
                                           std::size_t& length_out) {
    length_out = 0;
    obduck_usb_CommitObjectTransferRequest generated =
        obduck_usb_CommitObjectTransferRequest_init_zero;
    if (!bytes_to_generated(generated.transaction_id, message.transaction_id) ||
        !bytes_to_generated(generated.sha256, message.sha256)) {
        return false;
    }
    generated.encoded_size = message.encoded_size;
    return encode_generated(obduck_usb_CommitObjectTransferRequest_fields, generated, out,
                            capacity, length_out);
}

bool decode_commit_object_transfer_request(const uint8_t* data, std::size_t length,
                                           CommitObjectTransferRequest& message_out) {
    message_out = CommitObjectTransferRequest();
    obduck_usb_CommitObjectTransferRequest generated =
        obduck_usb_CommitObjectTransferRequest_init_zero;
    if (!decode_generated(obduck_usb_CommitObjectTransferRequest_fields, generated, data,
                          length)) {
        return false;
    }
    message_out.encoded_size = generated.encoded_size;
    return bytes_from_generated(message_out.transaction_id, generated.transaction_id) &&
           bytes_from_generated(message_out.sha256, generated.sha256);
}

bool encode_commit_object_transfer_response(const CommitObjectTransferResponse& message,
                                            uint8_t* out, std::size_t capacity,
                                            std::size_t& length_out) {
    length_out = 0;
    obduck_usb_CommitObjectTransferResponse generated =
        obduck_usb_CommitObjectTransferResponse_init_zero;
    OBDUCK_OBJECT_STATUS_TO(generated, message);
    if (!bytes_to_generated(generated.active_sha256, message.active_sha256)) {
        return false;
    }
    generated.object_type = static_cast<obduck_ctl_ObjectType>(message.object_type);
    generated.reboot_required = message.reboot_required;
    generated.already_active = message.already_active;
    return encode_generated(obduck_usb_CommitObjectTransferResponse_fields, generated, out,
                            capacity, length_out);
}

bool decode_commit_object_transfer_response(const uint8_t* data, std::size_t length,
                                            CommitObjectTransferResponse& message_out) {
    message_out = CommitObjectTransferResponse();
    obduck_usb_CommitObjectTransferResponse generated =
        obduck_usb_CommitObjectTransferResponse_init_zero;
    if (!decode_generated(obduck_usb_CommitObjectTransferResponse_fields, generated, data,
                          length)) {
        return false;
    }
    OBDUCK_OBJECT_STATUS_FROM(message_out, generated);
    message_out.object_type = enum_number(generated.object_type);
    message_out.reboot_required = generated.reboot_required;
    message_out.already_active = generated.already_active;
    return bytes_from_generated(message_out.active_sha256, generated.active_sha256);
}

// --- AbortObjectTransfer ---------------------------------------------------------------------

bool encode_abort_object_transfer_request(const AbortObjectTransferRequest& message,
                                          uint8_t* out, std::size_t capacity,
                                          std::size_t& length_out) {
    length_out = 0;
    obduck_usb_AbortObjectTransferRequest generated =
        obduck_usb_AbortObjectTransferRequest_init_zero;
    if (!bytes_to_generated(generated.transaction_id, message.transaction_id)) {
        return false;
    }
    return encode_generated(obduck_usb_AbortObjectTransferRequest_fields, generated, out,
                            capacity, length_out);
}

bool decode_abort_object_transfer_request(const uint8_t* data, std::size_t length,
                                          AbortObjectTransferRequest& message_out) {
    message_out = AbortObjectTransferRequest();
    obduck_usb_AbortObjectTransferRequest generated =
        obduck_usb_AbortObjectTransferRequest_init_zero;
    if (!decode_generated(obduck_usb_AbortObjectTransferRequest_fields, generated, data,
                          length)) {
        return false;
    }
    return bytes_from_generated(message_out.transaction_id, generated.transaction_id);
}

bool encode_abort_object_transfer_response(const AbortObjectTransferResponse& message,
                                           uint8_t* out, std::size_t capacity,
                                           std::size_t& length_out) {
    length_out = 0;
    obduck_usb_AbortObjectTransferResponse generated =
        obduck_usb_AbortObjectTransferResponse_init_zero;
    OBDUCK_OBJECT_STATUS_TO(generated, message);
    generated.staging_cleared = message.staging_cleared;
    return encode_generated(obduck_usb_AbortObjectTransferResponse_fields, generated, out,
                            capacity, length_out);
}

bool decode_abort_object_transfer_response(const uint8_t* data, std::size_t length,
                                           AbortObjectTransferResponse& message_out) {
    message_out = AbortObjectTransferResponse();
    obduck_usb_AbortObjectTransferResponse generated =
        obduck_usb_AbortObjectTransferResponse_init_zero;
    if (!decode_generated(obduck_usb_AbortObjectTransferResponse_fields, generated, data,
                          length)) {
        return false;
    }
    OBDUCK_OBJECT_STATUS_FROM(message_out, generated);
    message_out.staging_cleared = generated.staging_cleared;
    return true;
}

// --- GetObjectStatus -------------------------------------------------------------------------

bool encode_get_object_status_request(const GetObjectStatusRequest& message, uint8_t* out,
                                      std::size_t capacity, std::size_t& length_out) {
    obduck_usb_GetObjectStatusRequest generated = obduck_usb_GetObjectStatusRequest_init_zero;
    generated.object_type = static_cast<obduck_ctl_ObjectType>(message.object_type);
    return encode_generated(obduck_usb_GetObjectStatusRequest_fields, generated, out, capacity,
                            length_out);
}

bool decode_get_object_status_request(const uint8_t* data, std::size_t length,
                                      GetObjectStatusRequest& message_out) {
    message_out = GetObjectStatusRequest();
    obduck_usb_GetObjectStatusRequest generated = obduck_usb_GetObjectStatusRequest_init_zero;
    if (!decode_generated(obduck_usb_GetObjectStatusRequest_fields, generated, data, length)) {
        return false;
    }
    message_out.object_type = enum_number(generated.object_type);
    return true;
}

bool encode_get_object_status_response(const GetObjectStatusResponse& message, uint8_t* out,
                                       std::size_t capacity, std::size_t& length_out) {
    length_out = 0;
    if (message.supported_format_count > MAX_SUPPORTED_OBJECT_FORMATS) {
        return false;
    }
    obduck_usb_GetObjectStatusResponse generated = obduck_usb_GetObjectStatusResponse_init_zero;
    OBDUCK_OBJECT_STATUS_TO(generated, message);
    generated.object_type = static_cast<obduck_ctl_ObjectType>(message.object_type);
    generated.supported_formats_count = static_cast<pb_size_t>(message.supported_format_count);
    for (std::size_t index = 0; index < message.supported_format_count; ++index) {
        generated.supported_formats[index] = message.supported_formats[index];
    }
    generated.max_encoded_bytes = message.max_encoded_bytes;
    generated.has_active = message.active.present;
    if (message.active.present && !stored_to_generated(generated.active, message.active)) {
        return false;
    }
    generated.has_previous = message.previous.present;
    if (message.previous.present && !stored_to_generated(generated.previous, message.previous)) {
        return false;
    }
    generated.boot_outcome = static_cast<obduck_usb_ObjectBootOutcome>(message.boot_outcome);
    if (!string_to_generated(generated.boot_detail, message.boot_detail) ||
        !bytes_to_generated(generated.pending_transaction_id, message.pending_transaction_id)) {
        return false;
    }
    generated.has_display = message.has_display;
    if (message.has_display) {
        generated.display.display_profile =
            static_cast<obduck_display_DisplayProfile>(message.display_profile);
        generated.display.dictionary_current = message.dictionary_current;
        generated.display.built_in_layout = message.built_in_layout;
        if (!support_to_generated(generated.display, message.display_support)) {
            return false;
        }
    }
    return encode_generated(obduck_usb_GetObjectStatusResponse_fields, generated, out, capacity,
                            length_out);
}

bool decode_get_object_status_response(const uint8_t* data, std::size_t length,
                                       GetObjectStatusResponse& message_out) {
    message_out = GetObjectStatusResponse();
    obduck_usb_GetObjectStatusResponse generated = obduck_usb_GetObjectStatusResponse_init_zero;
    if (!decode_generated(obduck_usb_GetObjectStatusResponse_fields, generated, data, length)) {
        return false;
    }
    OBDUCK_OBJECT_STATUS_FROM(message_out, generated);
    message_out.object_type = enum_number(generated.object_type);
    if (generated.supported_formats_count > MAX_SUPPORTED_OBJECT_FORMATS) {
        return false;
    }
    message_out.supported_format_count = generated.supported_formats_count;
    for (std::size_t index = 0; index < message_out.supported_format_count; ++index) {
        message_out.supported_formats[index] = generated.supported_formats[index];
    }
    message_out.max_encoded_bytes = generated.max_encoded_bytes;
    if (generated.has_active && !stored_from_generated(message_out.active, generated.active)) {
        return false;
    }
    if (generated.has_previous &&
        !stored_from_generated(message_out.previous, generated.previous)) {
        return false;
    }
    message_out.boot_outcome = enum_number(generated.boot_outcome);
    message_out.has_display = generated.has_display;
    if (generated.has_display) {
        message_out.display_profile = enum_number(generated.display.display_profile);
        message_out.dictionary_current = generated.display.dictionary_current;
        message_out.built_in_layout = generated.display.built_in_layout;
        support_from_generated(message_out.display_support, generated.display);
    }
    return string_from_generated(message_out.boot_detail, generated.boot_detail) &&
           bytes_from_generated(message_out.pending_transaction_id,
                                generated.pending_transaction_id);
}

// --- IdentifyGauge ---------------------------------------------------------------------------

bool encode_identify_gauge_request(const IdentifyGaugeRequest& message, uint8_t* out,
                                   std::size_t capacity, std::size_t& length_out) {
    obduck_usb_IdentifyGaugeRequest generated = obduck_usb_IdentifyGaugeRequest_init_zero;
    generated.duration_ms = message.duration_ms;
    return encode_generated(obduck_usb_IdentifyGaugeRequest_fields, generated, out, capacity,
                            length_out);
}

bool decode_identify_gauge_request(const uint8_t* data, std::size_t length,
                                   IdentifyGaugeRequest& message_out) {
    message_out = IdentifyGaugeRequest();
    obduck_usb_IdentifyGaugeRequest generated = obduck_usb_IdentifyGaugeRequest_init_zero;
    if (!decode_generated(obduck_usb_IdentifyGaugeRequest_fields, generated, data, length)) {
        return false;
    }
    message_out.duration_ms = generated.duration_ms;
    return true;
}

bool encode_identify_gauge_response(const IdentifyGaugeResponse& message, uint8_t* out,
                                    std::size_t capacity, std::size_t& length_out) {
    length_out = 0;
    obduck_usb_IdentifyGaugeResponse generated = obduck_usb_IdentifyGaugeResponse_init_zero;
    OBDUCK_OBJECT_STATUS_TO(generated, message);
    generated.duration_ms = message.duration_ms;
    return encode_generated(obduck_usb_IdentifyGaugeResponse_fields, generated, out, capacity,
                            length_out);
}

bool decode_identify_gauge_response(const uint8_t* data, std::size_t length,
                                    IdentifyGaugeResponse& message_out) {
    message_out = IdentifyGaugeResponse();
    obduck_usb_IdentifyGaugeResponse generated = obduck_usb_IdentifyGaugeResponse_init_zero;
    if (!decode_generated(obduck_usb_IdentifyGaugeResponse_fields, generated, data, length)) {
        return false;
    }
    OBDUCK_OBJECT_STATUS_FROM(message_out, generated);
    message_out.duration_ms = generated.duration_ms;
    return true;
}

}  // namespace usb_protocol
}  // namespace obduck
