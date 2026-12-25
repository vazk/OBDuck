#pragma once

// The gate-G2 payload messages from schema/usb.proto: the stable envelope's response
// preamble, discovery/status, the provisioning transaction, and live telemetry. And step 7's
// ExecuteCommand: the shared obduck.ctl.CommandRequest and the ExecuteCommandResponse.
//
// Log payloads (step 8) are deliberately absent. Their type numbers are in the frozen registry
// and the dispatcher answers UNSUPPORTED for them.
//
// Every field is fixed size. Decoding a message allocates nothing, and a bounded field whose
// encoded value exceeds its bound is a decode failure — never a truncation, because a
// truncated device id that still compares equal to something is how the wrong unit gets
// provisioned.
//
// The codec underneath is nanopb (D-059), through the generated schema/generated/usb.pb.h.
// These structs are the typed face the dispatcher and the tests use; messages.cpp converts
// between them and the generated structs and lets nanopb do the bytes. The wire bytes in
// schema/testvectors/usb_messages_v1.json come from protoc, so both are checked against
// the protobuf compiler rather than against each other.

#include "obduck/usb_protocol/bounded.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace usb_protocol {

using DeviceId = pb::BoundedBytes<16>;
using ProjectId = pb::BoundedBytes<16>;
using TransactionId = pb::BoundedBytes<16>;
using Sha256 = pb::BoundedBytes<32>;
using BootNonce = pb::BoundedBytes<16>;
using MacAddress = pb::BoundedBytes<6>;
using ChunkData = pb::BoundedBytes<1024>;

using HumanDetail = pb::BoundedString<96>;
using VersionString = pb::BoundedString<32>;
using HardwareString = pb::BoundedString<32>;
// Hello's hardware string is the one a bundle names (D-093): one value, one size, which
// messages.cpp asserts against usb.options.
using HardwareRevision = HardwareString;

// obduck.ctl.DeviceRole
constexpr uint32_t DEVICE_ROLE_UNSPECIFIED = 0;
constexpr uint32_t DEVICE_ROLE_HUB = 1;
constexpr uint32_t DEVICE_ROLE_BRIDGE = 2;
constexpr uint32_t DEVICE_ROLE_GAUGE = 3;
constexpr uint32_t DEVICE_ROLE_SERVICE_TOOL = 4;

// obduck.usb.ProvisioningState
constexpr uint32_t PROVISIONING_STATE_UNSPECIFIED = 0;
constexpr uint32_t PROVISIONING_STATE_FACTORY = 1;
constexpr uint32_t PROVISIONING_STATE_PROVISIONED = 2;
constexpr uint32_t PROVISIONING_STATE_PENDING_TRANSACTION = 3;
constexpr uint32_t PROVISIONING_STATE_FAULTED = 4;

// D-081: an event names one dictionary, a v1 dictionary holds one topic, and a topic carries
// at most 16 slots (D-055). Eight groups is the v1 dictionary's own bound. A device advertises
// MAX_TELEMETRY_SIGNALS in Hello and SubscribeTelemetry.
constexpr std::size_t MAX_TELEMETRY_SIGNALS = 16;
constexpr std::size_t MAX_ACQUISITION_GROUPS = 8;

// The data cap in docs/17-mvp-usb-protocol.md § Transaction sequence step 3.
constexpr std::size_t MAX_PROVISION_CHUNK_BYTES = 1024;

struct ResponseStatus {
    uint32_t status = 0;        // StatusCode
    uint32_t detail_code = 0;
    HumanDetail human_detail;   // diagnostic only; logic never branches on it
};

struct ProtocolRange {
    uint32_t min_major = 0;
    uint32_t max_major = 0;
    uint32_t max_minor = 0;
};

struct SizeLimits {
    uint32_t max_record_payload = 0;
    uint32_t max_provision_chunk = 0;
    uint32_t max_bundle_bytes = 0;
    uint32_t max_pipelined_requests = 0;
    uint32_t max_telemetry_signals = 0;
};

struct HelloRequest {
    uint32_t console_protocol_major = 0;
    uint32_t console_protocol_minor = 0;
    VersionString console_version;
};

struct HelloResponse {
    ResponseStatus status;
    uint32_t device_kind = DEVICE_ROLE_UNSPECIFIED;
    HardwareRevision hardware_revision;
    VersionString firmware_version;
    bool has_supported = false;
    ProtocolRange supported;
    uint32_t provisioning_state = PROVISIONING_STATE_UNSPECIFIED;
    MacAddress factory_wifi_mac;
    DeviceId device_id;
    ProjectId project_id;
    uint32_t project_revision = 0;
    bool has_limits = false;
    SizeLimits limits;
    TransactionId pending_transaction_id;
};

// obduck.ctl.StatusReport, carried inside GetStatusResponse. Defined here because the USB
// endpoint has to decode it; its field numbers come from schema/control.proto and must not
// be changed independently of that file.
struct StatusReport {
    ProjectId project_id;
    DeviceId hub_device_id;
    uint32_t project_revision = 0;
    uint32_t state_revision = 0;
    BootNonce boot_nonce;
    uint32_t can_mode = 0;
    bool streaming = false;
    bool logging = false;
    bool storage_fault = false;
    bool configuration_fault = false;
    Sha256 dictionary_sha256;
    uint32_t last_error = 0;
    VersionString fw_version;
    uint64_t uptime_us = 0;
};

struct GetStatusRequest {
};

struct GetStatusResponse {
    ResponseStatus status;
    bool has_report = false;
    StatusReport report;
    bool telemetry_subscription_active = false;
    bool log_read_session_active = false;
    uint32_t provisioning_state = PROVISIONING_STATE_UNSPECIFIED;
    TransactionId pending_transaction_id;
};

struct BundleManifest {
    uint32_t bundle_format_version = 0;
    DeviceId target_device_id;
    HardwareString target_hardware;
    ProjectId project_id;
    uint32_t project_revision = 0;
    uint64_t encoded_size = 0;
    uint64_t decoded_size_limit = 0;
    Sha256 sha256;
};

struct BeginProvisionRequest {
    TransactionId transaction_id;
    bool has_manifest = false;
    BundleManifest manifest;
    bool replace_pending = false;
};

struct BeginProvisionResponse {
    ResponseStatus status;
    TransactionId transaction_id;
    uint32_t next_offset = 0;
    uint32_t max_chunk_bytes = 0;
    bool resumed = false;
};

struct WriteProvisionChunkRequest {
    TransactionId transaction_id;
    uint32_t offset = 0;
    ChunkData data;
};

struct WriteProvisionChunkResponse {
    ResponseStatus status;
    uint32_t next_offset = 0;
    bool duplicate_accepted = false;
};

struct GetProvisionStatusRequest {
    TransactionId transaction_id;
};

struct GetProvisionStatusResponse {
    ResponseStatus status;
    bool transaction_active = false;
    TransactionId transaction_id;
    Sha256 manifest_sha256;
    uint32_t next_offset = 0;
    uint64_t declared_size = 0;
};

struct CommitProvisionRequest {
    TransactionId transaction_id;
    Sha256 sha256;
    uint64_t encoded_size = 0;
};

struct CommitProvisionResponse {
    ResponseStatus status;
    uint32_t activated_project_revision = 0;
    bool reboot_required = false;
    bool already_active = false;
};

struct AbortProvisionRequest {
    TransactionId transaction_id;
};

struct AbortProvisionResponse {
    ResponseStatus status;
    bool staging_cleared = false;
};

struct SubscribeTelemetryRequest {
    uint32_t requested_hz = 0;
    Sha256 expected_dictionary_sha256;
};

struct SubscribeTelemetryResponse {
    ResponseStatus status;
    uint32_t granted_hz = 0;
    Sha256 dictionary_sha256;
    uint32_t max_signals_per_event = 0;
};

struct UnsubscribeTelemetryRequest {
};

struct UnsubscribeTelemetryResponse {
    ResponseStatus status;
    bool was_subscribed = false;
};

struct TelemetrySignal {
    uint32_t slot = 0;
    float value = 0.0f;
    uint32_t acquisition_group = 0;
    bool valid = false;
};

struct AcquisitionAge {
    uint32_t acquisition_group = 0;
    uint32_t age_ms = 0;
    bool stale = false;
};

struct TelemetryEvent {
    Sha256 dictionary_sha256;
    uint64_t monotonic_us = 0;
    TelemetrySignal signals[MAX_TELEMETRY_SIGNALS];
    std::size_t signal_count = 0;
    AcquisitionAge ages[MAX_ACQUISITION_GROUPS];
    std::size_t age_count = 0;
    uint32_t dropped_since_last = 0;
    uint32_t sequence = 0;
};

// --- ExecuteCommand (step 7) ---------------------------------------------------------------
//
// The request is obduck.ctl.CommandRequest from schema/control.proto, the shared command
// schema; the response is obduck.usb.ExecuteCommandResponse. Defined here because the USB
// endpoint encodes and decodes them; their field numbers come from the schema files.

using LogLabel = pb::BoundedString<32>;

// Which command a CommandRequest carries, numbered as the fields of its `command` oneof.
enum class CommandKind : uint32_t {
    // No command, or one this build does not know: protobuf skips a newer sender's command
    // number, so it reads as none. Refused, never a no-op.
    NONE = 0,
    GET_STATUS = 10,
    SET_STREAMING = 11,
    SELECT_TELEMETRY_PLAN = 12,
    START_LOG = 13,
    STOP_LOG = 14,
    ADD_LOG_MARKER = 15,
    GET_LOG_STATUS = 16
};

struct CommandRequest {
    DeviceId sender_id;             // 16 bytes, the Console's provisioned manager ID
    uint32_t request_id = 0;        // equals the header's
    uint32_t project_revision = 0;
    BootNonce boot_nonce;           // 16 bytes; zero only for GetStatus
    CommandKind kind = CommandKind::NONE;
    bool enabled = false;           // SetStreaming
    uint32_t plan_id = 0;           // SelectTelemetryPlan, StartLog
    LogLabel label;                 // StartLog
    uint32_t marker_kind = 0;       // AddLogMarker: obduck.ctl.LogMarkerKind
};

// obduck.ctl.CommandResult.
struct CommandResult {
    uint32_t request_id = 0;
    uint32_t status = 0;            // StatusCode
    uint32_t detail_code = 0;
    uint32_t state_revision = 0;
    HumanDetail human_detail;       // diagnostic only; logic never branches on it
};

struct ExecuteCommandResponse {
    ResponseStatus status;
    bool has_result = false;
    CommandResult result;
    bool has_report = false;        // GetStatus only
    StatusReport report;
};

// Encoded-size budgets. Every one fits inside the 2048-byte payload cap; the largest,
// TelemetryEvent at 16 signals and 8 groups, measures 292 bytes in the committed vector and
// at most 521 by nanopb's own reckoning, and is given headroom here rather than sized to
// that exact case.
constexpr std::size_t MAX_HELLO_REQUEST_ENCODED = 64;
constexpr std::size_t MAX_HELLO_RESPONSE_ENCODED = 320;
constexpr std::size_t MAX_GET_STATUS_RESPONSE_ENCODED = 448;
constexpr std::size_t MAX_PROVISION_REQUEST_ENCODED = MAX_PROVISION_CHUNK_BYTES + 64;
constexpr std::size_t MAX_PROVISION_RESPONSE_ENCODED = 192;
constexpr std::size_t MAX_TELEMETRY_EVENT_ENCODED = 1280;
// nanopb's bounds are 90 and 392 bytes.
constexpr std::size_t MAX_COMMAND_REQUEST_ENCODED = 128;
constexpr std::size_t MAX_EXECUTE_COMMAND_RESPONSE_ENCODED = 448;

// --- encode ----------------------------------------------------------------
//
// Each returns false when the message does not fit or a bounded field is inconsistent, and
// writes `length_out` on success. Fields equal to their proto3 default are not emitted, and
// submessages are emitted whenever present, so the output is byte-identical to
// `protoc --encode`.

// A response payload carrying nothing but the preamble. Every response message in the schema
// has `status` as field 1, so this is a valid encoding of *any* of them — which is what lets
// a refusal be sent for a message type whose success payload the refuser never built.
bool encode_status_only_payload(const ResponseStatus& status, uint8_t* out,
                                std::size_t capacity, std::size_t& length_out);

// Reads field 1 of any response payload. The Console uses it to learn the outcome of a
// response whose remaining fields it does not understand — a newer minor, or a refusal.
bool decode_response_preamble(const uint8_t* data, std::size_t length,
                              ResponseStatus& status_out);

bool encode_hello_request(const HelloRequest& message, uint8_t* out, std::size_t capacity,
                          std::size_t& length_out);
bool encode_hello_response(const HelloResponse& message, uint8_t* out, std::size_t capacity,
                           std::size_t& length_out);
bool encode_get_status_request(const GetStatusRequest& message, uint8_t* out,
                               std::size_t capacity, std::size_t& length_out);
bool encode_get_status_response(const GetStatusResponse& message, uint8_t* out,
                                std::size_t capacity, std::size_t& length_out);
bool encode_begin_provision_request(const BeginProvisionRequest& message, uint8_t* out,
                                    std::size_t capacity, std::size_t& length_out);
bool encode_begin_provision_response(const BeginProvisionResponse& message, uint8_t* out,
                                     std::size_t capacity, std::size_t& length_out);
bool encode_write_provision_chunk_request(const WriteProvisionChunkRequest& message,
                                          uint8_t* out, std::size_t capacity,
                                          std::size_t& length_out);
bool encode_write_provision_chunk_response(const WriteProvisionChunkResponse& message,
                                           uint8_t* out, std::size_t capacity,
                                           std::size_t& length_out);
bool encode_get_provision_status_request(const GetProvisionStatusRequest& message,
                                         uint8_t* out, std::size_t capacity,
                                         std::size_t& length_out);
bool encode_get_provision_status_response(const GetProvisionStatusResponse& message,
                                          uint8_t* out, std::size_t capacity,
                                          std::size_t& length_out);
bool encode_commit_provision_request(const CommitProvisionRequest& message, uint8_t* out,
                                     std::size_t capacity, std::size_t& length_out);
bool encode_commit_provision_response(const CommitProvisionResponse& message, uint8_t* out,
                                      std::size_t capacity, std::size_t& length_out);
bool encode_abort_provision_request(const AbortProvisionRequest& message, uint8_t* out,
                                    std::size_t capacity, std::size_t& length_out);
bool encode_abort_provision_response(const AbortProvisionResponse& message, uint8_t* out,
                                     std::size_t capacity, std::size_t& length_out);
bool encode_subscribe_telemetry_request(const SubscribeTelemetryRequest& message,
                                        uint8_t* out, std::size_t capacity,
                                        std::size_t& length_out);
bool encode_subscribe_telemetry_response(const SubscribeTelemetryResponse& message,
                                         uint8_t* out, std::size_t capacity,
                                         std::size_t& length_out);
bool encode_unsubscribe_telemetry_request(const UnsubscribeTelemetryRequest& message,
                                          uint8_t* out, std::size_t capacity,
                                          std::size_t& length_out);
bool encode_unsubscribe_telemetry_response(const UnsubscribeTelemetryResponse& message,
                                           uint8_t* out, std::size_t capacity,
                                           std::size_t& length_out);
bool encode_telemetry_event(const TelemetryEvent& message, uint8_t* out, std::size_t capacity,
                            std::size_t& length_out);
// CommandKind::NONE encodes a request with no command, which a receiver refuses; a value that
// is not a CommandKind fails.
bool encode_command_request(const CommandRequest& message, uint8_t* out, std::size_t capacity,
                            std::size_t& length_out);
bool encode_execute_command_response(const ExecuteCommandResponse& message, uint8_t* out,
                                     std::size_t capacity, std::size_t& length_out);

// --- decode ----------------------------------------------------------------
//
// Each returns false on any malformed input: a truncated varint, a length that runs past the
// buffer, a wire type that does not match the field, a bounded field over its limit, or more
// repeated entries than the schema allows. Unknown field numbers are skipped, which is what
// lets a newer minor add an optional field without breaking an older peer.

bool decode_hello_request(const uint8_t* data, std::size_t length, HelloRequest& message_out);
bool decode_hello_response(const uint8_t* data, std::size_t length,
                           HelloResponse& message_out);
bool decode_get_status_request(const uint8_t* data, std::size_t length,
                               GetStatusRequest& message_out);
bool decode_get_status_response(const uint8_t* data, std::size_t length,
                                GetStatusResponse& message_out);
bool decode_begin_provision_request(const uint8_t* data, std::size_t length,
                                    BeginProvisionRequest& message_out);
bool decode_begin_provision_response(const uint8_t* data, std::size_t length,
                                     BeginProvisionResponse& message_out);
bool decode_write_provision_chunk_request(const uint8_t* data, std::size_t length,
                                          WriteProvisionChunkRequest& message_out);
bool decode_write_provision_chunk_response(const uint8_t* data, std::size_t length,
                                           WriteProvisionChunkResponse& message_out);
bool decode_get_provision_status_request(const uint8_t* data, std::size_t length,
                                         GetProvisionStatusRequest& message_out);
bool decode_get_provision_status_response(const uint8_t* data, std::size_t length,
                                          GetProvisionStatusResponse& message_out);
bool decode_commit_provision_request(const uint8_t* data, std::size_t length,
                                     CommitProvisionRequest& message_out);
bool decode_commit_provision_response(const uint8_t* data, std::size_t length,
                                      CommitProvisionResponse& message_out);
bool decode_abort_provision_request(const uint8_t* data, std::size_t length,
                                    AbortProvisionRequest& message_out);
bool decode_abort_provision_response(const uint8_t* data, std::size_t length,
                                     AbortProvisionResponse& message_out);
bool decode_subscribe_telemetry_request(const uint8_t* data, std::size_t length,
                                        SubscribeTelemetryRequest& message_out);
bool decode_subscribe_telemetry_response(const uint8_t* data, std::size_t length,
                                         SubscribeTelemetryResponse& message_out);
bool decode_unsubscribe_telemetry_request(const uint8_t* data, std::size_t length,
                                          UnsubscribeTelemetryRequest& message_out);
bool decode_unsubscribe_telemetry_response(const uint8_t* data, std::size_t length,
                                           UnsubscribeTelemetryResponse& message_out);
bool decode_telemetry_event(const uint8_t* data, std::size_t length,
                            TelemetryEvent& message_out);
// A command number this build does not know decodes as CommandKind::NONE, as an unset one
// does; the caller refuses both.
bool decode_command_request(const uint8_t* data, std::size_t length,
                            CommandRequest& message_out);
bool decode_execute_command_response(const uint8_t* data, std::size_t length,
                                     ExecuteCommandResponse& message_out);

}  // namespace usb_protocol
}  // namespace obduck
