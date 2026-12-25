// The G2 payload messages over nanopb.
//
// Each encode_* converts the typed struct into the generated nanopb struct and lets pb_encode
// produce the bytes; each decode_* lets pb_decode fill the generated struct and converts back.
// nanopb enforces the bounds in schema/usb.options (a bytes field over its size, a string over
// its budget, a repeated field over its count, a wrong wire type, a truncated varint, a zero
// field number, and an enum varint above 2^32 - 1, D-091) and skips unknown fields, which is the D-053 minor-version behaviour. The
// conversions never invent a value: a generated string longer than the typed field can hold
// is a failure, not a truncation, although the bounds are sized so it cannot happen.
//
// Every buffer is the caller's or the stack's. nanopb is built without PB_ENABLE_MALLOC.

#include "obduck/usb_protocol/messages.hpp"

#include "pb_decode.h"
#include "pb_encode.h"
#include "usb.pb.h"

#include <cstring>
#include <type_traits>

namespace obduck {
namespace usb_protocol {
namespace {

const uint8_t EMPTY_INPUT[1] = {0};

// The typed arrays and nanopb's must hold the same number of entries: decode copies
// `signals_count` entries out of nanopb's array into the typed one, so a bound raised in
// usb.options alone would overrun it (D-081 lowered both together).
static_assert(sizeof(obduck_usb_TelemetryEvent::signals) / sizeof(obduck_usb_TelemetrySignal) ==
                  MAX_TELEMETRY_SIGNALS,
              "usb.options TelemetryEvent.signals max_count must equal MAX_TELEMETRY_SIGNALS");
static_assert(sizeof(obduck_usb_TelemetryEvent::ages) / sizeof(obduck_usb_AcquisitionAge) ==
                  MAX_ACQUISITION_GROUPS,
              "usb.options TelemetryEvent.ages max_count must equal MAX_ACQUISITION_GROUPS");

// The budgets the dispatcher sizes its buffers from hold the widest message nanopb can emit.
static_assert(MAX_COMMAND_REQUEST_ENCODED >= obduck_ctl_CommandRequest_size,
              "MAX_COMMAND_REQUEST_ENCODED is smaller than nanopb's bound");
static_assert(MAX_EXECUTE_COMMAND_RESPONSE_ENCODED >= obduck_usb_ExecuteCommandResponse_size,
              "MAX_EXECUTE_COMMAND_RESPONSE_ENCODED is smaller than nanopb's bound");
static_assert(sizeof(obduck_ctl_StartLogCommand::label) == LogLabel::MAX_CHARS + 1,
              "control.options StartLogCommand.label and LogLabel must agree");
// D-093: Hello's hardware string is the one a manifest names, so one size holds both.
static_assert(sizeof(obduck_usb_HelloResponse::hardware_revision) == HardwareRevision::MAX_CHARS + 1,
              "usb.options HelloResponse.hardware_revision and HardwareRevision must agree");
static_assert(sizeof(obduck_usb_BundleManifest::target_hardware) ==
                  sizeof(obduck_usb_HelloResponse::hardware_revision),
              "Hello's hardware string and the manifest's have one size");

// --- generic plumbing ----------------------------------------------------------------------

// The number an enum field arrived with. nanopb stores whatever number the wire carried, and in
// C++ loading a number outside a C enum's range through the enum type is undefined behaviour,
// so the field is read as the integer its storage holds.
//
// D-091: that number is unsigned and at most 2^32 - 1. nanopb generates every enum of
// schema/ as UENUM, because none declares a negative value, and decodes a UENUM through its
// unsigned path, which refuses a varint wider than the field ("integer too large") rather than
// keeping its low bits. tools/tests/test_proto.py keeps every enum free of negative values,
// which is what keeps nanopb on that path: an enum with one becomes ENUM, whose decoder casts
// to int32_t first and would accept the ten-byte form.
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

// --- field conversions -----------------------------------------------------------------------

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
    // The generated array carries a terminator, so it holds ARRAY - 1 characters.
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

void range_to_generated(obduck_usb_ProtocolRange& out, const ProtocolRange& in) {
    out.min_major = in.min_major;
    out.max_major = in.max_major;
    out.max_minor = in.max_minor;
}

void range_from_generated(ProtocolRange& out, const obduck_usb_ProtocolRange& in) {
    out.min_major = in.min_major;
    out.max_major = in.max_major;
    out.max_minor = in.max_minor;
}

void limits_to_generated(obduck_usb_SizeLimits& out, const SizeLimits& in) {
    out.max_record_payload = in.max_record_payload;
    out.max_provision_chunk = in.max_provision_chunk;
    out.max_bundle_bytes = in.max_bundle_bytes;
    out.max_pipelined_requests = in.max_pipelined_requests;
    out.max_telemetry_signals = in.max_telemetry_signals;
}

void limits_from_generated(SizeLimits& out, const obduck_usb_SizeLimits& in) {
    out.max_record_payload = in.max_record_payload;
    out.max_provision_chunk = in.max_provision_chunk;
    out.max_bundle_bytes = in.max_bundle_bytes;
    out.max_pipelined_requests = in.max_pipelined_requests;
    out.max_telemetry_signals = in.max_telemetry_signals;
}

bool report_to_generated(obduck_ctl_StatusReport& out, const StatusReport& in) {
    if (!bytes_to_generated(out.project_id, in.project_id) ||
        !bytes_to_generated(out.hub_device_id, in.hub_device_id) ||
        !bytes_to_generated(out.boot_nonce, in.boot_nonce) ||
        !bytes_to_generated(out.dictionary_sha256, in.dictionary_sha256) ||
        !string_to_generated(out.fw_version, in.fw_version)) {
        return false;
    }
    out.project_revision = in.project_revision;
    out.state_revision = in.state_revision;
    out.can_mode = static_cast<obduck_ctl_CanMode>(in.can_mode);
    out.streaming = in.streaming;
    out.logging = in.logging;
    out.storage_fault = in.storage_fault;
    out.configuration_fault = in.configuration_fault;
    out.last_error = in.last_error;
    out.uptime_us = in.uptime_us;
    return true;
}

bool report_from_generated(StatusReport& out, const obduck_ctl_StatusReport& in) {
    if (!bytes_from_generated(out.project_id, in.project_id) ||
        !bytes_from_generated(out.hub_device_id, in.hub_device_id) ||
        !bytes_from_generated(out.boot_nonce, in.boot_nonce) ||
        !bytes_from_generated(out.dictionary_sha256, in.dictionary_sha256) ||
        !string_from_generated(out.fw_version, in.fw_version)) {
        return false;
    }
    out.project_revision = in.project_revision;
    out.state_revision = in.state_revision;
    out.can_mode = enum_number(in.can_mode);
    out.streaming = in.streaming;
    out.logging = in.logging;
    out.storage_fault = in.storage_fault;
    out.configuration_fault = in.configuration_fault;
    out.last_error = in.last_error;
    out.uptime_us = in.uptime_us;
    return true;
}

bool manifest_to_generated(obduck_usb_BundleManifest& out, const BundleManifest& in) {
    if (!bytes_to_generated(out.target_device_id, in.target_device_id) ||
        !string_to_generated(out.target_hardware, in.target_hardware) ||
        !bytes_to_generated(out.project_id, in.project_id) ||
        !bytes_to_generated(out.sha256, in.sha256)) {
        return false;
    }
    out.bundle_format_version = in.bundle_format_version;
    out.project_revision = in.project_revision;
    out.encoded_size = in.encoded_size;
    out.decoded_size_limit = in.decoded_size_limit;
    return true;
}

bool manifest_from_generated(BundleManifest& out, const obduck_usb_BundleManifest& in) {
    if (!bytes_from_generated(out.target_device_id, in.target_device_id) ||
        !string_from_generated(out.target_hardware, in.target_hardware) ||
        !bytes_from_generated(out.project_id, in.project_id) ||
        !bytes_from_generated(out.sha256, in.sha256)) {
        return false;
    }
    out.bundle_format_version = in.bundle_format_version;
    out.project_revision = in.project_revision;
    out.encoded_size = in.encoded_size;
    out.decoded_size_limit = in.decoded_size_limit;
    return true;
}

// Every response carries its preamble; a refusal is a preamble and nothing else.
#define OBDUCK_RESPONSE_STATUS_TO(generated, message)                    \
    (generated).has_status = true;                                       \
    if (!status_to_generated((generated).status, (message).status)) {    \
        return false;                                                    \
    }

#define OBDUCK_RESPONSE_STATUS_FROM(message, generated)                      \
    if ((generated).has_status &&                                            \
        !status_from_generated((message).status, (generated).status)) {      \
        return false;                                                        \
    }

}  // namespace

// --- preamble --------------------------------------------------------------------------------

bool encode_status_only_payload(const ResponseStatus& status, uint8_t* out, std::size_t capacity,
                                std::size_t& length_out) {
    obduck_usb_ResponsePreamble generated = obduck_usb_ResponsePreamble_init_zero;
    generated.has_status = true;
    if (!status_to_generated(generated.status, status)) {
        length_out = 0;
        return false;
    }
    return encode_generated(obduck_usb_ResponsePreamble_fields, generated, out, capacity,
                            length_out);
}

bool decode_response_preamble(const uint8_t* data, std::size_t length, ResponseStatus& status_out) {
    status_out = ResponseStatus();
    obduck_usb_ResponsePreamble generated = obduck_usb_ResponsePreamble_init_zero;
    if (!decode_generated(obduck_usb_ResponsePreamble_fields, generated, data, length)) {
        return false;
    }
    // A response without its preamble is not a response. The typed decoders tolerate the
    // omission because their caller checks the status it needs; this one exists to report
    // the status and has nothing to report.
    return generated.has_status && status_from_generated(status_out, generated.status);
}

// --- Hello -----------------------------------------------------------------------------------

bool encode_hello_request(const HelloRequest& message, uint8_t* out, std::size_t capacity,
                          std::size_t& length_out) {
    obduck_usb_HelloRequest generated = obduck_usb_HelloRequest_init_zero;
    generated.console_protocol_major = message.console_protocol_major;
    generated.console_protocol_minor = message.console_protocol_minor;
    if (!string_to_generated(generated.console_version, message.console_version)) {
        length_out = 0;
        return false;
    }
    return encode_generated(obduck_usb_HelloRequest_fields, generated, out, capacity, length_out);
}

bool decode_hello_request(const uint8_t* data, std::size_t length, HelloRequest& message_out) {
    message_out = HelloRequest();
    obduck_usb_HelloRequest generated = obduck_usb_HelloRequest_init_zero;
    if (!decode_generated(obduck_usb_HelloRequest_fields, generated, data, length)) {
        return false;
    }
    message_out.console_protocol_major = generated.console_protocol_major;
    message_out.console_protocol_minor = generated.console_protocol_minor;
    return string_from_generated(message_out.console_version, generated.console_version);
}

bool encode_hello_response(const HelloResponse& message, uint8_t* out, std::size_t capacity,
                           std::size_t& length_out) {
    length_out = 0;
    obduck_usb_HelloResponse generated = obduck_usb_HelloResponse_init_zero;
    OBDUCK_RESPONSE_STATUS_TO(generated, message);
    generated.device_kind = static_cast<obduck_ctl_DeviceRole>(message.device_kind);
    if (!string_to_generated(generated.hardware_revision, message.hardware_revision) ||
        !string_to_generated(generated.firmware_version, message.firmware_version) ||
        !bytes_to_generated(generated.factory_wifi_mac, message.factory_wifi_mac) ||
        !bytes_to_generated(generated.device_id, message.device_id) ||
        !bytes_to_generated(generated.project_id, message.project_id) ||
        !bytes_to_generated(generated.pending_transaction_id, message.pending_transaction_id)) {
        return false;
    }
    generated.has_supported = message.has_supported;
    if (message.has_supported) {
        range_to_generated(generated.supported, message.supported);
    }
    generated.provisioning_state =
        static_cast<obduck_usb_ProvisioningState>(message.provisioning_state);
    generated.project_revision = message.project_revision;
    generated.has_limits = message.has_limits;
    if (message.has_limits) {
        limits_to_generated(generated.limits, message.limits);
    }
    return encode_generated(obduck_usb_HelloResponse_fields, generated, out, capacity, length_out);
}

bool decode_hello_response(const uint8_t* data, std::size_t length, HelloResponse& message_out) {
    message_out = HelloResponse();
    obduck_usb_HelloResponse generated = obduck_usb_HelloResponse_init_zero;
    if (!decode_generated(obduck_usb_HelloResponse_fields, generated, data, length)) {
        return false;
    }
    OBDUCK_RESPONSE_STATUS_FROM(message_out, generated);
    message_out.device_kind = enum_number(generated.device_kind);
    if (!string_from_generated(message_out.hardware_revision, generated.hardware_revision) ||
        !string_from_generated(message_out.firmware_version, generated.firmware_version) ||
        !bytes_from_generated(message_out.factory_wifi_mac, generated.factory_wifi_mac) ||
        !bytes_from_generated(message_out.device_id, generated.device_id) ||
        !bytes_from_generated(message_out.project_id, generated.project_id) ||
        !bytes_from_generated(message_out.pending_transaction_id,
                              generated.pending_transaction_id)) {
        return false;
    }
    message_out.has_supported = generated.has_supported;
    if (generated.has_supported) {
        range_from_generated(message_out.supported, generated.supported);
    }
    message_out.provisioning_state = enum_number(generated.provisioning_state);
    message_out.project_revision = generated.project_revision;
    message_out.has_limits = generated.has_limits;
    if (generated.has_limits) {
        limits_from_generated(message_out.limits, generated.limits);
    }
    return true;
}

// --- GetStatus -------------------------------------------------------------------------------

bool encode_get_status_request(const GetStatusRequest& message, uint8_t* out,
                               std::size_t capacity, std::size_t& length_out) {
    (void)message;
    obduck_usb_GetStatusRequest generated = obduck_usb_GetStatusRequest_init_zero;
    return encode_generated(obduck_usb_GetStatusRequest_fields, generated, out, capacity,
                            length_out);
}

bool decode_get_status_request(const uint8_t* data, std::size_t length,
                               GetStatusRequest& message_out) {
    message_out = GetStatusRequest();
    obduck_usb_GetStatusRequest generated = obduck_usb_GetStatusRequest_init_zero;
    return decode_generated(obduck_usb_GetStatusRequest_fields, generated, data, length);
}

bool encode_get_status_response(const GetStatusResponse& message, uint8_t* out,
                                std::size_t capacity, std::size_t& length_out) {
    length_out = 0;
    obduck_usb_GetStatusResponse generated = obduck_usb_GetStatusResponse_init_zero;
    OBDUCK_RESPONSE_STATUS_TO(generated, message);
    generated.has_report = message.has_report;
    if (message.has_report && !report_to_generated(generated.report, message.report)) {
        return false;
    }
    generated.telemetry_subscription_active = message.telemetry_subscription_active;
    generated.log_read_session_active = message.log_read_session_active;
    generated.provisioning_state =
        static_cast<obduck_usb_ProvisioningState>(message.provisioning_state);
    if (!bytes_to_generated(generated.pending_transaction_id, message.pending_transaction_id)) {
        return false;
    }
    return encode_generated(obduck_usb_GetStatusResponse_fields, generated, out, capacity,
                            length_out);
}

bool decode_get_status_response(const uint8_t* data, std::size_t length,
                                GetStatusResponse& message_out) {
    message_out = GetStatusResponse();
    obduck_usb_GetStatusResponse generated = obduck_usb_GetStatusResponse_init_zero;
    if (!decode_generated(obduck_usb_GetStatusResponse_fields, generated, data, length)) {
        return false;
    }
    OBDUCK_RESPONSE_STATUS_FROM(message_out, generated);
    message_out.has_report = generated.has_report;
    if (generated.has_report && !report_from_generated(message_out.report, generated.report)) {
        return false;
    }
    message_out.telemetry_subscription_active = generated.telemetry_subscription_active;
    message_out.log_read_session_active = generated.log_read_session_active;
    message_out.provisioning_state = enum_number(generated.provisioning_state);
    return bytes_from_generated(message_out.pending_transaction_id,
                                generated.pending_transaction_id);
}

// --- provisioning ----------------------------------------------------------------------------

bool encode_begin_provision_request(const BeginProvisionRequest& message, uint8_t* out,
                                    std::size_t capacity, std::size_t& length_out) {
    length_out = 0;
    obduck_usb_BeginProvisionRequest generated = obduck_usb_BeginProvisionRequest_init_zero;
    if (!bytes_to_generated(generated.transaction_id, message.transaction_id)) {
        return false;
    }
    generated.has_manifest = message.has_manifest;
    if (message.has_manifest && !manifest_to_generated(generated.manifest, message.manifest)) {
        return false;
    }
    generated.replace_pending = message.replace_pending;
    return encode_generated(obduck_usb_BeginProvisionRequest_fields, generated, out, capacity,
                            length_out);
}

bool decode_begin_provision_request(const uint8_t* data, std::size_t length,
                                    BeginProvisionRequest& message_out) {
    message_out = BeginProvisionRequest();
    obduck_usb_BeginProvisionRequest generated = obduck_usb_BeginProvisionRequest_init_zero;
    if (!decode_generated(obduck_usb_BeginProvisionRequest_fields, generated, data, length)) {
        return false;
    }
    if (!bytes_from_generated(message_out.transaction_id, generated.transaction_id)) {
        return false;
    }
    message_out.has_manifest = generated.has_manifest;
    if (generated.has_manifest &&
        !manifest_from_generated(message_out.manifest, generated.manifest)) {
        return false;
    }
    message_out.replace_pending = generated.replace_pending;
    return true;
}

bool encode_begin_provision_response(const BeginProvisionResponse& message, uint8_t* out,
                                     std::size_t capacity, std::size_t& length_out) {
    length_out = 0;
    obduck_usb_BeginProvisionResponse generated = obduck_usb_BeginProvisionResponse_init_zero;
    OBDUCK_RESPONSE_STATUS_TO(generated, message);
    if (!bytes_to_generated(generated.transaction_id, message.transaction_id)) {
        return false;
    }
    generated.next_offset = message.next_offset;
    generated.max_chunk_bytes = message.max_chunk_bytes;
    generated.resumed = message.resumed;
    return encode_generated(obduck_usb_BeginProvisionResponse_fields, generated, out, capacity,
                            length_out);
}

bool decode_begin_provision_response(const uint8_t* data, std::size_t length,
                                     BeginProvisionResponse& message_out) {
    message_out = BeginProvisionResponse();
    obduck_usb_BeginProvisionResponse generated = obduck_usb_BeginProvisionResponse_init_zero;
    if (!decode_generated(obduck_usb_BeginProvisionResponse_fields, generated, data, length)) {
        return false;
    }
    OBDUCK_RESPONSE_STATUS_FROM(message_out, generated);
    if (!bytes_from_generated(message_out.transaction_id, generated.transaction_id)) {
        return false;
    }
    message_out.next_offset = generated.next_offset;
    message_out.max_chunk_bytes = generated.max_chunk_bytes;
    message_out.resumed = generated.resumed;
    return true;
}

bool encode_write_provision_chunk_request(const WriteProvisionChunkRequest& message,
                                          uint8_t* out, std::size_t capacity,
                                          std::size_t& length_out) {
    length_out = 0;
    obduck_usb_WriteProvisionChunkRequest generated =
        obduck_usb_WriteProvisionChunkRequest_init_zero;
    if (!bytes_to_generated(generated.transaction_id, message.transaction_id) ||
        !bytes_to_generated(generated.data, message.data)) {
        return false;
    }
    generated.offset = message.offset;
    return encode_generated(obduck_usb_WriteProvisionChunkRequest_fields, generated, out,
                            capacity, length_out);
}

bool decode_write_provision_chunk_request(const uint8_t* data, std::size_t length,
                                          WriteProvisionChunkRequest& message_out) {
    message_out = WriteProvisionChunkRequest();
    obduck_usb_WriteProvisionChunkRequest generated =
        obduck_usb_WriteProvisionChunkRequest_init_zero;
    if (!decode_generated(obduck_usb_WriteProvisionChunkRequest_fields, generated, data,
                          length)) {
        return false;
    }
    message_out.offset = generated.offset;
    return bytes_from_generated(message_out.transaction_id, generated.transaction_id) &&
           bytes_from_generated(message_out.data, generated.data);
}

bool encode_write_provision_chunk_response(const WriteProvisionChunkResponse& message,
                                           uint8_t* out, std::size_t capacity,
                                           std::size_t& length_out) {
    length_out = 0;
    obduck_usb_WriteProvisionChunkResponse generated =
        obduck_usb_WriteProvisionChunkResponse_init_zero;
    OBDUCK_RESPONSE_STATUS_TO(generated, message);
    generated.next_offset = message.next_offset;
    generated.duplicate_accepted = message.duplicate_accepted;
    return encode_generated(obduck_usb_WriteProvisionChunkResponse_fields, generated, out,
                            capacity, length_out);
}

bool decode_write_provision_chunk_response(const uint8_t* data, std::size_t length,
                                           WriteProvisionChunkResponse& message_out) {
    message_out = WriteProvisionChunkResponse();
    obduck_usb_WriteProvisionChunkResponse generated =
        obduck_usb_WriteProvisionChunkResponse_init_zero;
    if (!decode_generated(obduck_usb_WriteProvisionChunkResponse_fields, generated, data,
                          length)) {
        return false;
    }
    OBDUCK_RESPONSE_STATUS_FROM(message_out, generated);
    message_out.next_offset = generated.next_offset;
    message_out.duplicate_accepted = generated.duplicate_accepted;
    return true;
}

bool encode_get_provision_status_request(const GetProvisionStatusRequest& message,
                                         uint8_t* out, std::size_t capacity,
                                         std::size_t& length_out) {
    length_out = 0;
    obduck_usb_GetProvisionStatusRequest generated =
        obduck_usb_GetProvisionStatusRequest_init_zero;
    if (!bytes_to_generated(generated.transaction_id, message.transaction_id)) {
        return false;
    }
    return encode_generated(obduck_usb_GetProvisionStatusRequest_fields, generated, out,
                            capacity, length_out);
}

bool decode_get_provision_status_request(const uint8_t* data, std::size_t length,
                                         GetProvisionStatusRequest& message_out) {
    message_out = GetProvisionStatusRequest();
    obduck_usb_GetProvisionStatusRequest generated =
        obduck_usb_GetProvisionStatusRequest_init_zero;
    if (!decode_generated(obduck_usb_GetProvisionStatusRequest_fields, generated, data,
                          length)) {
        return false;
    }
    return bytes_from_generated(message_out.transaction_id, generated.transaction_id);
}

bool encode_get_provision_status_response(const GetProvisionStatusResponse& message,
                                          uint8_t* out, std::size_t capacity,
                                          std::size_t& length_out) {
    length_out = 0;
    obduck_usb_GetProvisionStatusResponse generated =
        obduck_usb_GetProvisionStatusResponse_init_zero;
    OBDUCK_RESPONSE_STATUS_TO(generated, message);
    generated.transaction_active = message.transaction_active;
    if (!bytes_to_generated(generated.transaction_id, message.transaction_id) ||
        !bytes_to_generated(generated.manifest_sha256, message.manifest_sha256)) {
        return false;
    }
    generated.next_offset = message.next_offset;
    generated.declared_size = message.declared_size;
    return encode_generated(obduck_usb_GetProvisionStatusResponse_fields, generated, out,
                            capacity, length_out);
}

bool decode_get_provision_status_response(const uint8_t* data, std::size_t length,
                                          GetProvisionStatusResponse& message_out) {
    message_out = GetProvisionStatusResponse();
    obduck_usb_GetProvisionStatusResponse generated =
        obduck_usb_GetProvisionStatusResponse_init_zero;
    if (!decode_generated(obduck_usb_GetProvisionStatusResponse_fields, generated, data,
                          length)) {
        return false;
    }
    OBDUCK_RESPONSE_STATUS_FROM(message_out, generated);
    message_out.transaction_active = generated.transaction_active;
    message_out.next_offset = generated.next_offset;
    message_out.declared_size = generated.declared_size;
    return bytes_from_generated(message_out.transaction_id, generated.transaction_id) &&
           bytes_from_generated(message_out.manifest_sha256, generated.manifest_sha256);
}

bool encode_commit_provision_request(const CommitProvisionRequest& message, uint8_t* out,
                                     std::size_t capacity, std::size_t& length_out) {
    length_out = 0;
    obduck_usb_CommitProvisionRequest generated = obduck_usb_CommitProvisionRequest_init_zero;
    if (!bytes_to_generated(generated.transaction_id, message.transaction_id) ||
        !bytes_to_generated(generated.sha256, message.sha256)) {
        return false;
    }
    generated.encoded_size = message.encoded_size;
    return encode_generated(obduck_usb_CommitProvisionRequest_fields, generated, out, capacity,
                            length_out);
}

bool decode_commit_provision_request(const uint8_t* data, std::size_t length,
                                     CommitProvisionRequest& message_out) {
    message_out = CommitProvisionRequest();
    obduck_usb_CommitProvisionRequest generated = obduck_usb_CommitProvisionRequest_init_zero;
    if (!decode_generated(obduck_usb_CommitProvisionRequest_fields, generated, data, length)) {
        return false;
    }
    message_out.encoded_size = generated.encoded_size;
    return bytes_from_generated(message_out.transaction_id, generated.transaction_id) &&
           bytes_from_generated(message_out.sha256, generated.sha256);
}

bool encode_commit_provision_response(const CommitProvisionResponse& message, uint8_t* out,
                                      std::size_t capacity, std::size_t& length_out) {
    length_out = 0;
    obduck_usb_CommitProvisionResponse generated = obduck_usb_CommitProvisionResponse_init_zero;
    OBDUCK_RESPONSE_STATUS_TO(generated, message);
    generated.activated_project_revision = message.activated_project_revision;
    generated.reboot_required = message.reboot_required;
    generated.already_active = message.already_active;
    return encode_generated(obduck_usb_CommitProvisionResponse_fields, generated, out, capacity,
                            length_out);
}

bool decode_commit_provision_response(const uint8_t* data, std::size_t length,
                                      CommitProvisionResponse& message_out) {
    message_out = CommitProvisionResponse();
    obduck_usb_CommitProvisionResponse generated = obduck_usb_CommitProvisionResponse_init_zero;
    if (!decode_generated(obduck_usb_CommitProvisionResponse_fields, generated, data, length)) {
        return false;
    }
    OBDUCK_RESPONSE_STATUS_FROM(message_out, generated);
    message_out.activated_project_revision = generated.activated_project_revision;
    message_out.reboot_required = generated.reboot_required;
    message_out.already_active = generated.already_active;
    return true;
}

bool encode_abort_provision_request(const AbortProvisionRequest& message, uint8_t* out,
                                    std::size_t capacity, std::size_t& length_out) {
    length_out = 0;
    obduck_usb_AbortProvisionRequest generated = obduck_usb_AbortProvisionRequest_init_zero;
    if (!bytes_to_generated(generated.transaction_id, message.transaction_id)) {
        return false;
    }
    return encode_generated(obduck_usb_AbortProvisionRequest_fields, generated, out, capacity,
                            length_out);
}

bool decode_abort_provision_request(const uint8_t* data, std::size_t length,
                                    AbortProvisionRequest& message_out) {
    message_out = AbortProvisionRequest();
    obduck_usb_AbortProvisionRequest generated = obduck_usb_AbortProvisionRequest_init_zero;
    if (!decode_generated(obduck_usb_AbortProvisionRequest_fields, generated, data, length)) {
        return false;
    }
    return bytes_from_generated(message_out.transaction_id, generated.transaction_id);
}

bool encode_abort_provision_response(const AbortProvisionResponse& message, uint8_t* out,
                                     std::size_t capacity, std::size_t& length_out) {
    length_out = 0;
    obduck_usb_AbortProvisionResponse generated = obduck_usb_AbortProvisionResponse_init_zero;
    OBDUCK_RESPONSE_STATUS_TO(generated, message);
    generated.staging_cleared = message.staging_cleared;
    return encode_generated(obduck_usb_AbortProvisionResponse_fields, generated, out, capacity,
                            length_out);
}

bool decode_abort_provision_response(const uint8_t* data, std::size_t length,
                                     AbortProvisionResponse& message_out) {
    message_out = AbortProvisionResponse();
    obduck_usb_AbortProvisionResponse generated = obduck_usb_AbortProvisionResponse_init_zero;
    if (!decode_generated(obduck_usb_AbortProvisionResponse_fields, generated, data, length)) {
        return false;
    }
    OBDUCK_RESPONSE_STATUS_FROM(message_out, generated);
    message_out.staging_cleared = generated.staging_cleared;
    return true;
}

// --- telemetry -------------------------------------------------------------------------------

bool encode_subscribe_telemetry_request(const SubscribeTelemetryRequest& message, uint8_t* out,
                                        std::size_t capacity, std::size_t& length_out) {
    length_out = 0;
    obduck_usb_SubscribeTelemetryRequest generated =
        obduck_usb_SubscribeTelemetryRequest_init_zero;
    generated.requested_hz = message.requested_hz;
    if (!bytes_to_generated(generated.expected_dictionary_sha256,
                            message.expected_dictionary_sha256)) {
        return false;
    }
    return encode_generated(obduck_usb_SubscribeTelemetryRequest_fields, generated, out,
                            capacity, length_out);
}

bool decode_subscribe_telemetry_request(const uint8_t* data, std::size_t length,
                                        SubscribeTelemetryRequest& message_out) {
    message_out = SubscribeTelemetryRequest();
    obduck_usb_SubscribeTelemetryRequest generated =
        obduck_usb_SubscribeTelemetryRequest_init_zero;
    if (!decode_generated(obduck_usb_SubscribeTelemetryRequest_fields, generated, data,
                          length)) {
        return false;
    }
    message_out.requested_hz = generated.requested_hz;
    return bytes_from_generated(message_out.expected_dictionary_sha256,
                                generated.expected_dictionary_sha256);
}

bool encode_subscribe_telemetry_response(const SubscribeTelemetryResponse& message,
                                         uint8_t* out, std::size_t capacity,
                                         std::size_t& length_out) {
    length_out = 0;
    obduck_usb_SubscribeTelemetryResponse generated =
        obduck_usb_SubscribeTelemetryResponse_init_zero;
    OBDUCK_RESPONSE_STATUS_TO(generated, message);
    generated.granted_hz = message.granted_hz;
    if (!bytes_to_generated(generated.dictionary_sha256, message.dictionary_sha256)) {
        return false;
    }
    generated.max_signals_per_event = message.max_signals_per_event;
    return encode_generated(obduck_usb_SubscribeTelemetryResponse_fields, generated, out,
                            capacity, length_out);
}

bool decode_subscribe_telemetry_response(const uint8_t* data, std::size_t length,
                                         SubscribeTelemetryResponse& message_out) {
    message_out = SubscribeTelemetryResponse();
    obduck_usb_SubscribeTelemetryResponse generated =
        obduck_usb_SubscribeTelemetryResponse_init_zero;
    if (!decode_generated(obduck_usb_SubscribeTelemetryResponse_fields, generated, data,
                          length)) {
        return false;
    }
    OBDUCK_RESPONSE_STATUS_FROM(message_out, generated);
    message_out.granted_hz = generated.granted_hz;
    message_out.max_signals_per_event = generated.max_signals_per_event;
    return bytes_from_generated(message_out.dictionary_sha256, generated.dictionary_sha256);
}

bool encode_unsubscribe_telemetry_request(const UnsubscribeTelemetryRequest& message,
                                          uint8_t* out, std::size_t capacity,
                                          std::size_t& length_out) {
    (void)message;
    obduck_usb_UnsubscribeTelemetryRequest generated =
        obduck_usb_UnsubscribeTelemetryRequest_init_zero;
    return encode_generated(obduck_usb_UnsubscribeTelemetryRequest_fields, generated, out,
                            capacity, length_out);
}

bool decode_unsubscribe_telemetry_request(const uint8_t* data, std::size_t length,
                                          UnsubscribeTelemetryRequest& message_out) {
    message_out = UnsubscribeTelemetryRequest();
    obduck_usb_UnsubscribeTelemetryRequest generated =
        obduck_usb_UnsubscribeTelemetryRequest_init_zero;
    return decode_generated(obduck_usb_UnsubscribeTelemetryRequest_fields, generated, data,
                            length);
}

bool encode_unsubscribe_telemetry_response(const UnsubscribeTelemetryResponse& message,
                                           uint8_t* out, std::size_t capacity,
                                           std::size_t& length_out) {
    length_out = 0;
    obduck_usb_UnsubscribeTelemetryResponse generated =
        obduck_usb_UnsubscribeTelemetryResponse_init_zero;
    OBDUCK_RESPONSE_STATUS_TO(generated, message);
    generated.was_subscribed = message.was_subscribed;
    return encode_generated(obduck_usb_UnsubscribeTelemetryResponse_fields, generated, out,
                            capacity, length_out);
}

bool decode_unsubscribe_telemetry_response(const uint8_t* data, std::size_t length,
                                           UnsubscribeTelemetryResponse& message_out) {
    message_out = UnsubscribeTelemetryResponse();
    obduck_usb_UnsubscribeTelemetryResponse generated =
        obduck_usb_UnsubscribeTelemetryResponse_init_zero;
    if (!decode_generated(obduck_usb_UnsubscribeTelemetryResponse_fields, generated, data,
                          length)) {
        return false;
    }
    OBDUCK_RESPONSE_STATUS_FROM(message_out, generated);
    message_out.was_subscribed = generated.was_subscribed;
    return true;
}

bool encode_telemetry_event(const TelemetryEvent& message, uint8_t* out, std::size_t capacity,
                            std::size_t& length_out) {
    length_out = 0;
    if (message.signal_count > MAX_TELEMETRY_SIGNALS ||
        message.age_count > MAX_ACQUISITION_GROUPS) {
        return false;
    }
    obduck_usb_TelemetryEvent generated = obduck_usb_TelemetryEvent_init_zero;
    if (!bytes_to_generated(generated.dictionary_sha256, message.dictionary_sha256)) {
        return false;
    }
    generated.monotonic_us = message.monotonic_us;
    generated.signals_count = static_cast<pb_size_t>(message.signal_count);
    for (std::size_t index = 0; index < message.signal_count; ++index) {
        generated.signals[index].slot = message.signals[index].slot;
        generated.signals[index].value = message.signals[index].value;
        generated.signals[index].acquisition_group = message.signals[index].acquisition_group;
        generated.signals[index].valid = message.signals[index].valid;
    }
    generated.ages_count = static_cast<pb_size_t>(message.age_count);
    for (std::size_t index = 0; index < message.age_count; ++index) {
        generated.ages[index].acquisition_group = message.ages[index].acquisition_group;
        generated.ages[index].age_ms = message.ages[index].age_ms;
        generated.ages[index].stale = message.ages[index].stale;
    }
    generated.dropped_since_last = message.dropped_since_last;
    generated.sequence = message.sequence;
    return encode_generated(obduck_usb_TelemetryEvent_fields, generated, out, capacity,
                            length_out);
}

bool decode_telemetry_event(const uint8_t* data, std::size_t length,
                            TelemetryEvent& message_out) {
    message_out = TelemetryEvent();
    obduck_usb_TelemetryEvent generated = obduck_usb_TelemetryEvent_init_zero;
    if (!decode_generated(obduck_usb_TelemetryEvent_fields, generated, data, length)) {
        return false;
    }
    if (!bytes_from_generated(message_out.dictionary_sha256, generated.dictionary_sha256)) {
        return false;
    }
    message_out.monotonic_us = generated.monotonic_us;
    message_out.signal_count = generated.signals_count;
    for (std::size_t index = 0; index < generated.signals_count; ++index) {
        message_out.signals[index].slot = generated.signals[index].slot;
        message_out.signals[index].value = generated.signals[index].value;
        message_out.signals[index].acquisition_group = generated.signals[index].acquisition_group;
        message_out.signals[index].valid = generated.signals[index].valid;
    }
    message_out.age_count = generated.ages_count;
    for (std::size_t index = 0; index < generated.ages_count; ++index) {
        message_out.ages[index].acquisition_group = generated.ages[index].acquisition_group;
        message_out.ages[index].age_ms = generated.ages[index].age_ms;
        message_out.ages[index].stale = generated.ages[index].stale;
    }
    message_out.dropped_since_last = generated.dropped_since_last;
    message_out.sequence = generated.sequence;
    return true;
}


// --- ExecuteCommand --------------------------------------------------------------------------

namespace {

bool result_to_generated(obduck_ctl_CommandResult& out, const CommandResult& in) {
    out.request_id = in.request_id;
    out.status = static_cast<obduck_ctl_StatusCode>(in.status);
    out.detail_code = in.detail_code;
    out.state_revision = in.state_revision;
    return string_to_generated(out.human_detail, in.human_detail);
}

bool result_from_generated(CommandResult& out, const obduck_ctl_CommandResult& in) {
    out.request_id = in.request_id;
    out.status = enum_number(in.status);
    out.detail_code = in.detail_code;
    out.state_revision = in.state_revision;
    return string_from_generated(out.human_detail, in.human_detail);
}

}  // namespace

bool encode_command_request(const CommandRequest& message, uint8_t* out, std::size_t capacity,
                            std::size_t& length_out) {
    length_out = 0;
    obduck_ctl_CommandRequest generated = obduck_ctl_CommandRequest_init_zero;
    if (!bytes_to_generated(generated.sender_id, message.sender_id) ||
        !bytes_to_generated(generated.boot_nonce, message.boot_nonce)) {
        return false;
    }
    generated.request_id = message.request_id;
    generated.project_revision = message.project_revision;
    switch (message.kind) {
        case CommandKind::NONE:
            break;
        case CommandKind::GET_STATUS:
            generated.which_command = obduck_ctl_CommandRequest_get_status_tag;
            break;
        case CommandKind::SET_STREAMING:
            generated.which_command = obduck_ctl_CommandRequest_set_streaming_tag;
            generated.command.set_streaming.enabled = message.enabled;
            break;
        case CommandKind::SELECT_TELEMETRY_PLAN:
            generated.which_command = obduck_ctl_CommandRequest_select_telemetry_plan_tag;
            generated.command.select_telemetry_plan.plan_id = message.plan_id;
            break;
        case CommandKind::START_LOG:
            generated.which_command = obduck_ctl_CommandRequest_start_log_tag;
            generated.command.start_log.plan_id = message.plan_id;
            if (!string_to_generated(generated.command.start_log.label, message.label)) {
                return false;
            }
            break;
        case CommandKind::STOP_LOG:
            generated.which_command = obduck_ctl_CommandRequest_stop_log_tag;
            break;
        case CommandKind::ADD_LOG_MARKER:
            generated.which_command = obduck_ctl_CommandRequest_add_log_marker_tag;
            generated.command.add_log_marker.kind =
                static_cast<obduck_ctl_LogMarkerKind>(message.marker_kind);
            break;
        case CommandKind::GET_LOG_STATUS:
            generated.which_command = obduck_ctl_CommandRequest_get_log_status_tag;
            break;
        default:
            return false;
    }
    return encode_generated(obduck_ctl_CommandRequest_fields, generated, out, capacity,
                            length_out);
}

bool decode_command_request(const uint8_t* data, std::size_t length,
                            CommandRequest& message_out) {
    message_out = CommandRequest();
    obduck_ctl_CommandRequest generated = obduck_ctl_CommandRequest_init_zero;
    if (!decode_generated(obduck_ctl_CommandRequest_fields, generated, data, length)) {
        return false;
    }
    if (!bytes_from_generated(message_out.sender_id, generated.sender_id) ||
        !bytes_from_generated(message_out.boot_nonce, generated.boot_nonce)) {
        return false;
    }
    message_out.request_id = generated.request_id;
    message_out.project_revision = generated.project_revision;
    switch (generated.which_command) {
        case obduck_ctl_CommandRequest_get_status_tag:
            message_out.kind = CommandKind::GET_STATUS;
            break;
        case obduck_ctl_CommandRequest_set_streaming_tag:
            message_out.kind = CommandKind::SET_STREAMING;
            message_out.enabled = generated.command.set_streaming.enabled;
            break;
        case obduck_ctl_CommandRequest_select_telemetry_plan_tag:
            message_out.kind = CommandKind::SELECT_TELEMETRY_PLAN;
            message_out.plan_id = generated.command.select_telemetry_plan.plan_id;
            break;
        case obduck_ctl_CommandRequest_start_log_tag:
            message_out.kind = CommandKind::START_LOG;
            message_out.plan_id = generated.command.start_log.plan_id;
            if (!string_from_generated(message_out.label, generated.command.start_log.label)) {
                return false;
            }
            break;
        case obduck_ctl_CommandRequest_stop_log_tag:
            message_out.kind = CommandKind::STOP_LOG;
            break;
        case obduck_ctl_CommandRequest_add_log_marker_tag:
            message_out.kind = CommandKind::ADD_LOG_MARKER;
            message_out.marker_kind = enum_number(generated.command.add_log_marker.kind);
            break;
        case obduck_ctl_CommandRequest_get_log_status_tag:
            message_out.kind = CommandKind::GET_LOG_STATUS;
            break;
        default:
            // Unset, or a newer sender's command that protobuf skipped. Never a no-op.
            message_out.kind = CommandKind::NONE;
            break;
    }
    return true;
}

bool encode_execute_command_response(const ExecuteCommandResponse& message, uint8_t* out,
                                     std::size_t capacity, std::size_t& length_out) {
    length_out = 0;
    obduck_usb_ExecuteCommandResponse generated = obduck_usb_ExecuteCommandResponse_init_zero;
    OBDUCK_RESPONSE_STATUS_TO(generated, message);
    generated.has_result = message.has_result;
    if (message.has_result && !result_to_generated(generated.result, message.result)) {
        return false;
    }
    generated.has_report = message.has_report;
    if (message.has_report && !report_to_generated(generated.report, message.report)) {
        return false;
    }
    return encode_generated(obduck_usb_ExecuteCommandResponse_fields, generated, out, capacity,
                            length_out);
}

bool decode_execute_command_response(const uint8_t* data, std::size_t length,
                                     ExecuteCommandResponse& message_out) {
    message_out = ExecuteCommandResponse();
    obduck_usb_ExecuteCommandResponse generated = obduck_usb_ExecuteCommandResponse_init_zero;
    if (!decode_generated(obduck_usb_ExecuteCommandResponse_fields, generated, data, length)) {
        return false;
    }
    OBDUCK_RESPONSE_STATUS_FROM(message_out, generated);
    message_out.has_result = generated.has_result;
    if (generated.has_result && !result_from_generated(message_out.result, generated.result)) {
        return false;
    }
    message_out.has_report = generated.has_report;
    if (generated.has_report && !report_from_generated(message_out.report, generated.report)) {
        return false;
    }
    return true;
}

}  // namespace usb_protocol
}  // namespace obduck
