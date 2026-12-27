#include "obduck/usb_protocol/dispatcher.hpp"

namespace obduck {
namespace usb_protocol {
namespace {

// A refusal payload is one ResponseStatus submessage: two tag/length bytes plus the
// preamble's own 96-byte human_detail budget and its two varint fields.
constexpr std::size_t RESPONSE_STATUS_PAYLOAD_BUFFER = 128;
constexpr std::size_t COMPARE_BLOCK_BYTES = 64;
constexpr std::size_t DIGEST_BLOCK_BYTES = 64;

constexpr uint64_t FNV_OFFSET_BASIS = 1469598103934665603ull;
constexpr uint64_t FNV_PRIME = 1099511628211ull;

// Identifies a request payload for the idempotency cache. A retry must carry an identical
// payload; a reused request id with a different payload is REQUEST_ID_CONFLICT, and this is
// what tells them apart without storing the payload.
uint64_t fingerprint_payload(uint16_t message_type, const uint8_t* data, std::size_t length) {
    uint64_t hash = FNV_OFFSET_BASIS;
    hash ^= static_cast<uint64_t>(message_type);
    hash *= FNV_PRIME;
    for (std::size_t index = 0; index < length; ++index) {
        hash ^= static_cast<uint64_t>(data[index]);
        hash *= FNV_PRIME;
    }
    return hash;
}

template <std::size_t CAPACITY>
bool bounded_equal(const pb::BoundedBytes<CAPACITY>& left,
                   const pb::BoundedBytes<CAPACITY>& right) {
    return left.equals(right);
}

bool is_identifier_16(const TransactionId& value) {
    return value.length() == 16;
}

// An ExecuteCommand result as the CommandTarget records it, in its 32 opaque bytes (D-082):
//
//   0   u64  fingerprint of the request payload. CommandTarget keys on no payload, so this is
//            what tells a retry from a reused request ID with another payload
//   8   u8   status
//   9   u16  detail_code
//   11  u32  state_revision
//   15  u8   reason length
//   16       the reason, at most MAX_RECORDED_REASON_CHARS
//
// Little-endian. A replay is rebuilt from these, which is why it matches the first answer
// byte for byte: the first answer carries the same bounded reason.
constexpr std::size_t RECORD_FINGERPRINT = 0;
constexpr std::size_t RECORD_STATUS = 8;
constexpr std::size_t RECORD_DETAIL = 9;
constexpr std::size_t RECORD_STATE_REVISION = 11;
constexpr std::size_t RECORD_REASON_LENGTH = 15;
constexpr std::size_t RECORD_REASON = 16;
static_assert(RECORD_REASON + MAX_RECORDED_REASON_CHARS <= boot_identity::MAX_RESULT_BYTES,
              "a recorded command result must fit CommandTarget's result");

struct RecordedCommand {
    uint64_t fingerprint = 0;
    uint32_t status = 0;
    uint32_t detail_code = 0;
    uint32_t state_revision = 0;
    const char* reason = "";
    std::size_t reason_length = 0;
};

void put_le(uint8_t* out, uint64_t value, std::size_t width) {
    for (std::size_t index = 0; index < width; ++index) {
        out[index] = static_cast<uint8_t>((value >> (8 * index)) & 0xff);
    }
}

uint64_t get_le(const uint8_t* in, std::size_t width) {
    uint64_t value = 0;
    for (std::size_t index = 0; index < width; ++index) {
        value |= static_cast<uint64_t>(in[index]) << (8 * index);
    }
    return value;
}

// False when a field does not fit its width; such a result is answered and not recorded,
// which costs a retry its replay and nothing else (D-064).
bool pack_recorded(const RecordedCommand& in, boot_identity::CommandResult& out) {
    if (in.status > 0xffu || in.detail_code > 0xffffu ||
        in.reason_length > MAX_RECORDED_REASON_CHARS) {
        return false;
    }
    out = boot_identity::CommandResult();
    put_le(&out.bytes[RECORD_FINGERPRINT], in.fingerprint, 8);
    put_le(&out.bytes[RECORD_STATUS], in.status, 1);
    put_le(&out.bytes[RECORD_DETAIL], in.detail_code, 2);
    put_le(&out.bytes[RECORD_STATE_REVISION], in.state_revision, 4);
    put_le(&out.bytes[RECORD_REASON_LENGTH], in.reason_length, 1);
    for (std::size_t index = 0; index < in.reason_length; ++index) {
        out.bytes[RECORD_REASON + index] = static_cast<uint8_t>(in.reason[index]);
    }
    out.length = RECORD_REASON + in.reason_length;
    return true;
}

// `out.reason` points into `in`, which must outlive it.
bool unpack_recorded(const boot_identity::CommandResult& in, RecordedCommand& out) {
    if (in.length < RECORD_REASON) {
        return false;
    }
    const std::size_t reason_length =
        static_cast<std::size_t>(get_le(&in.bytes[RECORD_REASON_LENGTH], 1));
    if (reason_length > MAX_RECORDED_REASON_CHARS || in.length != RECORD_REASON + reason_length) {
        return false;
    }
    out.fingerprint = get_le(&in.bytes[RECORD_FINGERPRINT], 8);
    out.status = static_cast<uint32_t>(get_le(&in.bytes[RECORD_STATUS], 1));
    out.detail_code = static_cast<uint32_t>(get_le(&in.bytes[RECORD_DETAIL], 2));
    out.state_revision = static_cast<uint32_t>(get_le(&in.bytes[RECORD_STATE_REVISION], 4));
    out.reason = reinterpret_cast<const char*>(&in.bytes[RECORD_REASON]);
    out.reason_length = reason_length;
    return true;
}

// The characters of `reason` an answer carries, at most `limit`.
std::size_t reason_length(const char* reason, std::size_t limit) {
    std::size_t length = 0;
    while (reason != nullptr && reason[length] != '\0' && length < limit) {
        ++length;
    }
    return length;
}

// A refusal that is never recorded keeps all the reason the field holds.
constexpr std::size_t UNRECORDED_REASON_CHARS = HumanDetail::MAX_CHARS;

}  // namespace

Dispatcher::Dispatcher(const DispatcherConfig& config)
    : origin_(config.origin),
      device_(config.device),
      staging_(config.staging),
      digest_(config.digest),
      activator_(config.activator),
      status_source_(config.status_source),
      command_target_(config.command_target),
      command_executor_(config.command_executor),
      objects_(config.objects),
      max_object_chunk_bytes_(config.max_object_chunk_bytes) {
    if (staging_ != nullptr && device_.max_bundle_bytes == 0) {
        device_.max_bundle_bytes = static_cast<uint32_t>(staging_->capacity());
    }
    // A transaction that survived a reboot is pending again: docs/17 says only commit, abort
    // or a confirmed replacing BeginProvision end it, and Hello must report it. The retry
    // window for a duplicate chunk does not survive; the Console resumes through
    // GetProvisionStatus after a reboot (transaction step 4).
    if (staging_ != nullptr) {
        StagedTransaction recovered;
        if (staging_->recover_transaction(recovered) &&
            static_cast<uint64_t>(recovered.next_offset) <= recovered.manifest.encoded_size) {
            staged_transaction_id_ = recovered.transaction_id;
            staged_manifest_ = recovered.manifest;
            staged_next_offset_ = recovered.next_offset;
            staging_active_ = true;
        }
    }
    recover_object_transaction();
}

void Dispatcher::connection_reset() {
    hello_completed_ = false;
    telemetry_subscribed_ = false;
    granted_hz_ = 0;
    // Discard what the previous connection did not collect, from the consumer side. The
    // producer is the device's acquisition or radio task and keeps publishing across a
    // reconnect, so TelemetryPublisher::reset(), which rewrites both sides, is not safe here.
    telemetry_.take(discarded_event_);
    for (std::size_t index = 0; index < REQUEST_CACHE_ENTRIES; ++index) {
        cache_[index] = CacheEntry();
    }
    cache_next_ = 0;
    // Staging deliberately survives: transaction ids are what provide persistence across a
    // reconnect, and clearing staging here would turn a cable bump into a restart from zero.
}

void Dispatcher::drop_staging() {
    staging_fault_ = (staging_ != nullptr) && !staging_->clear();
    if (staging_fault_) {
        // The transaction is over in this boot either way; the fault is what GetStatus reports
        // until the next boot has looked at what the flash really holds.
        device_.storage_fault = true;
    }
    staging_active_ = false;
    staged_next_offset_ = 0;
    last_chunk_offset_ = 0;
    last_chunk_length_ = 0;
}

Dispatcher::Reply Dispatcher::make_reply(uint16_t message_type, uint32_t request_id,
                                         const uint8_t* payload,
                                         std::size_t payload_length) {
    Reply reply;
    UsbHeader header;
    header.message_type = message_type;
    header.flags = FLAG_RESPONSE;
    header.request_id = request_id;
    header.payload_length = static_cast<uint32_t>(payload_length);
    const std::size_t written =
        encode_record(header, payload, payload_length, reply_record_, MAX_WIRE_RECORD_SIZE);
    if (written == 0) {
        return reply;
    }
    reply.has_record = true;
    reply.record = reply_record_;
    reply.record_length = written;
    reply.message_type = message_type;
    return reply;
}

Dispatcher::Reply Dispatcher::make_status_reply(uint16_t message_type, uint32_t request_id,
                                                StatusCode status, uint32_t detail_code) {
    ResponseStatus preamble;
    preamble.status = static_cast<uint32_t>(status);
    preamble.detail_code = detail_code;

    uint8_t payload[RESPONSE_STATUS_PAYLOAD_BUFFER] = {};
    std::size_t payload_length = 0;
    if (!encode_status_only_payload(preamble, payload, sizeof(payload), payload_length)) {
        return Reply();
    }
    Reply reply = make_reply(message_type, request_id, payload, payload_length);
    reply.status = static_cast<uint32_t>(status);
    return reply;
}

Dispatcher::Reply Dispatcher::make_refusal_reply(uint16_t message_type, uint32_t request_id,
                                                 StatusCode status, uint32_t detail_code,
                                                 const char* reason) {
    ResponseStatus preamble;
    preamble.status = static_cast<uint32_t>(status);
    preamble.detail_code = detail_code;
    // A reason longer than the field is shortened rather than dropped: it is a label for a
    // person, and the machine-readable part is the detail code.
    if (reason != nullptr) {
        std::size_t length = 0;
        while (reason[length] != '\0' && length < preamble.human_detail.MAX_CHARS) {
            ++length;
        }
        preamble.human_detail.assign(reason, length);
    }

    uint8_t payload[RESPONSE_STATUS_PAYLOAD_BUFFER] = {};
    std::size_t payload_length = 0;
    if (!encode_status_only_payload(preamble, payload, sizeof(payload), payload_length)) {
        return Reply();
    }
    Reply reply = make_reply(message_type, request_id, payload, payload_length);
    reply.status = static_cast<uint32_t>(status);
    return reply;
}

Dispatcher::Reply Dispatcher::version_mismatch_reply(uint32_t request_id) {
    // "process no payload ... return a Hello response using the device's highest supported
    // major, UNSUPPORTED_MAJOR, and its supported major/minor range."
    HelloResponse response;
    response.status.status = static_cast<uint32_t>(StatusCode::UNSUPPORTED_MAJOR);
    response.device_kind = device_.kind;
    response.hardware_revision = device_.hardware_revision;
    response.firmware_version = device_.firmware_version;
    response.has_supported = true;
    response.supported.min_major = PROTOCOL_MAJOR;
    response.supported.max_major = PROTOCOL_MAJOR;
    response.supported.max_minor = PROTOCOL_MINOR;

    uint8_t payload[MAX_HELLO_RESPONSE_ENCODED] = {};
    std::size_t payload_length = 0;
    if (!encode_hello_response(response, payload, sizeof(payload), payload_length)) {
        return Reply();
    }
    Reply reply = make_reply(static_cast<uint16_t>(MessageType::HELLO), request_id, payload,
                             payload_length);
    reply.status = static_cast<uint32_t>(StatusCode::UNSUPPORTED_MAJOR);
    return reply;
}

Dispatcher::Reply Dispatcher::handle(const ReceiveOutcome& outcome, const PeerContext& peer) {
    if (outcome.status != ReceiveStatus::RECORD) {
        if (outcome.validation.version_reply_allowed) {
            return version_mismatch_reply(outcome.validation.header.request_id);
        }
        return Reply();  // discarded; there is nothing to answer
    }

    const ValidationResult& validation = outcome.validation;

    // Only requests are dispatched. A response or an event arriving at a device is a
    // protocol error, and answering it would invite a loop.
    if ((validation.header.flags & FLAG_REQUEST) == 0) {
        return Reply();
    }

    const uint16_t message_type = validation.header.message_type;
    const uint32_t request_id = validation.header.request_id;

    if (!is_registered_type(message_type)) {
        return make_status_reply(message_type, request_id, StatusCode::UNSUPPORTED,
                                 static_cast<uint32_t>(DetailCode::UNKNOWN_MESSAGE_TYPE));
    }

    // The safety boundary. Checked before the payload is parsed and before any state is
    // touched, so a refusal cannot depend on the contents of a message the caller was never
    // allowed to send.
    if (is_local_usb_only(message_type) && origin_ != TransportOrigin::LOCAL_USB) {
        return make_status_reply(message_type, request_id, StatusCode::PERMISSION_DENIED,
                                 static_cast<uint32_t>(DetailCode::LOCAL_USB_ONLY));
    }

    // D-048. `transport_authenticated` is deliberately not consulted: a Gauge that proved it
    // holds the pairwise key is still a Gauge.
    if (mutates_hub_state(message_type) && peer.role == PeerRole::GAUGE) {
        return make_status_reply(message_type, request_id, StatusCode::PERMISSION_DENIED,
                                 static_cast<uint32_t>(DetailCode::GAUGE_MAY_NOT_MUTATE));
    }

    if (!is_served_by(message_type, device_.kind)) {
        return make_status_reply(message_type, request_id, StatusCode::UNSUPPORTED,
                                 static_cast<uint32_t>(DetailCode::HUB_ONLY));
    }

    // ExecuteCommand is step 7's, not G2's, and needs its CommandTarget and executor.
    const bool execute_command =
        message_type == static_cast<uint16_t>(MessageType::EXECUTE_COMMAND);
    if (!is_implemented_in_g2(message_type) && !(execute_command && commands_available()) &&
        !serves_object_family(message_type)) {
        return make_status_reply(
            message_type, request_id, StatusCode::UNSUPPORTED,
            static_cast<uint32_t>(DetailCode::NOT_IMPLEMENTED_IN_THIS_BUILD));
    }

    const bool state_changing = mutates_hub_state(message_type);
    // D-082: one cache per request. ExecuteCommand's is the CommandTarget's, which checks the
    // boot nonce first; looking it up here would answer a captured command before its nonce
    // was read.
    const bool cached_here = state_changing && !execute_command;

    // "The Console must finish Hello negotiation before any state-changing request."
    if (state_changing && !hello_completed_) {
        return make_status_reply(message_type, request_id, StatusCode::WRONG_STATE,
                                 static_cast<uint32_t>(DetailCode::HELLO_REQUIRED));
    }

    uint64_t fingerprint = 0;
    if (cached_here) {
        fingerprint =
            fingerprint_payload(message_type, validation.payload, validation.payload_length);
        bool conflict = false;
        Reply cached;
        if (cache_lookup(request_id, message_type, fingerprint, conflict, cached)) {
            return cached;
        }
        if (conflict) {
            return make_status_reply(message_type, request_id, StatusCode::REQUEST_ID_CONFLICT,
                                     static_cast<uint32_t>(DetailCode::NONE));
        }
    }

    Reply reply;
    switch (static_cast<MessageType>(message_type)) {
        case MessageType::HELLO:
            reply = handle_hello(validation);
            break;
        case MessageType::GET_STATUS:
            reply = handle_get_status(validation);
            break;
        case MessageType::BEGIN_PROVISION:
            reply = handle_begin_provision(validation);
            break;
        case MessageType::WRITE_PROVISION_CHUNK:
            reply = handle_write_chunk(validation);
            break;
        case MessageType::GET_PROVISION_STATUS:
            reply = handle_provision_status(validation);
            break;
        case MessageType::COMMIT_PROVISION:
            reply = handle_commit_provision(validation);
            break;
        case MessageType::ABORT_PROVISION:
            reply = handle_abort_provision(validation);
            break;
        case MessageType::SUBSCRIBE_TELEMETRY:
            reply = handle_subscribe(validation);
            break;
        case MessageType::UNSUBSCRIBE_TELEMETRY:
            reply = handle_unsubscribe(validation);
            break;
        case MessageType::EXECUTE_COMMAND:
            reply = handle_execute_command(validation);
            break;
        case MessageType::BEGIN_OBJECT_TRANSFER:
            reply = handle_begin_object(validation);
            break;
        case MessageType::WRITE_OBJECT_CHUNK:
            reply = handle_write_object_chunk(validation);
            break;
        case MessageType::GET_OBJECT_TRANSFER_STATUS:
            reply = handle_object_transfer_status(validation);
            break;
        case MessageType::COMMIT_OBJECT_TRANSFER:
            reply = handle_commit_object(validation);
            break;
        case MessageType::ABORT_OBJECT_TRANSFER:
            reply = handle_abort_object(validation);
            break;
        case MessageType::GET_OBJECT_STATUS:
            reply = handle_object_status(validation);
            break;
        case MessageType::IDENTIFY_GAUGE:
            reply = handle_identify(validation);
            break;
        default:
            reply = make_status_reply(
                message_type, request_id, StatusCode::UNSUPPORTED,
                static_cast<uint32_t>(DetailCode::NOT_IMPLEMENTED_IN_THIS_BUILD));
            break;
    }

    if (cached_here && reply.has_record) {
        cache_store(request_id, message_type, fingerprint, reply.record, reply.record_length);
    }
    return reply;
}

bool Dispatcher::cache_lookup(uint32_t request_id, uint16_t message_type, uint64_t fingerprint,
                              bool& conflict_out, Reply& reply_out) {
    conflict_out = false;
    for (std::size_t index = 0; index < REQUEST_CACHE_ENTRIES; ++index) {
        const CacheEntry& entry = cache_[index];
        if (!entry.used || entry.request_id != request_id) {
            continue;
        }
        if (entry.message_type != message_type || entry.fingerprint != fingerprint) {
            conflict_out = true;
            return false;
        }
        for (std::size_t offset = 0; offset < entry.record_length; ++offset) {
            reply_record_[offset] = entry.record[offset];
        }
        reply_out.has_record = true;
        reply_out.record = reply_record_;
        reply_out.record_length = entry.record_length;
        reply_out.message_type = message_type;
        return true;
    }
    return false;
}

void Dispatcher::cache_store(uint32_t request_id, uint16_t message_type, uint64_t fingerprint,
                             const uint8_t* record, std::size_t record_length) {
    if (record_length > MAX_CACHED_RESPONSE_BYTES) {
        return;  // bounded cache: an oversized result is simply not replayable
    }
    CacheEntry& entry = cache_[cache_next_];
    entry.used = true;
    entry.request_id = request_id;
    entry.message_type = message_type;
    entry.fingerprint = fingerprint;
    entry.record_length = record_length;
    for (std::size_t offset = 0; offset < record_length; ++offset) {
        entry.record[offset] = record[offset];
    }
    cache_next_ = (cache_next_ + 1) % REQUEST_CACHE_ENTRIES;
}

// --- handlers --------------------------------------------------------------

uint32_t Dispatcher::provisioning_state() const {
    if (staging_active_) {
        return PROVISIONING_STATE_PENDING_TRANSACTION;
    }
    // D-087: a stored configuration that failed validation at boot is FAULTED, never
    // PROVISIONED, although its kept project ID and revision are still reported.
    if (device_.configuration_fault) {
        return PROVISIONING_STATE_FAULTED;
    }
    return device_.project_id.empty() ? PROVISIONING_STATE_FACTORY
                                      : PROVISIONING_STATE_PROVISIONED;
}

Dispatcher::Reply Dispatcher::handle_hello(const ValidationResult& validation) {
    HelloRequest request;
    if (!decode_hello_request(validation.payload, validation.payload_length, request)) {
        return make_status_reply(static_cast<uint16_t>(MessageType::HELLO),
                                 validation.header.request_id, StatusCode::INVALID_ARGUMENT,
                                 static_cast<uint32_t>(DetailCode::MALFORMED_PAYLOAD));
    }

    HelloResponse response;
    response.status.status = static_cast<uint32_t>(StatusCode::OK);
    response.device_kind = device_.kind;
    response.hardware_revision = device_.hardware_revision;
    response.firmware_version = device_.firmware_version;
    response.has_supported = true;
    response.supported.min_major = PROTOCOL_MAJOR;
    response.supported.max_major = PROTOCOL_MAJOR;
    response.supported.max_minor = PROTOCOL_MINOR;
    response.provisioning_state = provisioning_state();
    response.factory_wifi_mac = device_.factory_wifi_mac;
    response.device_id = device_.device_id;
    response.project_id = device_.project_id;
    response.project_revision = device_.project_revision;
    response.has_limits = true;
    response.limits.max_record_payload = static_cast<uint32_t>(MAX_PAYLOAD_SIZE);
    response.limits.max_provision_chunk = static_cast<uint32_t>(MAX_PROVISION_CHUNK_BYTES);
    response.limits.max_bundle_bytes = device_.max_bundle_bytes;
    response.limits.max_pipelined_requests = 1;
    response.limits.max_telemetry_signals = static_cast<uint32_t>(MAX_TELEMETRY_SIGNALS);
    if (staging_active_) {
        response.pending_transaction_id = staged_transaction_id_;
    }

    uint8_t payload[MAX_HELLO_RESPONSE_ENCODED] = {};
    std::size_t payload_length = 0;
    if (!encode_hello_response(response, payload, sizeof(payload), payload_length)) {
        return make_status_reply(static_cast<uint16_t>(MessageType::HELLO),
                                 validation.header.request_id, StatusCode::INTERNAL_ERROR, 0);
    }

    hello_completed_ = true;
    Reply reply = make_reply(static_cast<uint16_t>(MessageType::HELLO),
                             validation.header.request_id, payload, payload_length);
    reply.status = static_cast<uint32_t>(StatusCode::OK);
    return reply;
}

Dispatcher::Reply Dispatcher::handle_get_status(const ValidationResult& validation) {
    GetStatusRequest request;
    if (!decode_get_status_request(validation.payload, validation.payload_length, request)) {
        return make_status_reply(static_cast<uint16_t>(MessageType::GET_STATUS),
                                 validation.header.request_id, StatusCode::INVALID_ARGUMENT,
                                 static_cast<uint32_t>(DetailCode::MALFORMED_PAYLOAD));
    }

    GetStatusResponse response;
    response.status.status = static_cast<uint32_t>(StatusCode::OK);
    response.has_report = true;
    fill_status_report(response.report);
    response.telemetry_subscription_active = telemetry_subscribed_;
    response.log_read_session_active = false;
    response.provisioning_state = provisioning_state();
    if (staging_active_) {
        response.pending_transaction_id = staged_transaction_id_;
    }

    uint8_t payload[MAX_GET_STATUS_RESPONSE_ENCODED] = {};
    std::size_t payload_length = 0;
    if (!encode_get_status_response(response, payload, sizeof(payload), payload_length)) {
        return make_status_reply(static_cast<uint16_t>(MessageType::GET_STATUS),
                                 validation.header.request_id, StatusCode::INTERNAL_ERROR, 0);
    }
    Reply reply = make_reply(static_cast<uint16_t>(MessageType::GET_STATUS),
                             validation.header.request_id, payload, payload_length);
    reply.status = static_cast<uint32_t>(StatusCode::OK);
    return reply;
}

void Dispatcher::fill_status_report(StatusReport& report) const {
    report.project_id = device_.project_id;
    report.hub_device_id = device_.device_id;
    report.project_revision = device_.project_revision;
    report.state_revision = device_.state_revision;
    report.boot_nonce = device_.boot_nonce;
    report.streaming = device_.streaming;
    report.logging = device_.logging;
    report.storage_fault = device_.storage_fault;
    report.configuration_fault = device_.configuration_fault;
    report.dictionary_sha256 = device_.dictionary_sha256;
    report.fw_version = device_.firmware_version;
    report.uptime_us = device_.uptime_us;
    if (status_source_ != nullptr) {
        const LiveStatus live = status_source_->live_status();
        report.streaming = live.streaming;
        report.configuration_fault = device_.configuration_fault || live.configuration_fault;
        report.uptime_us = live.uptime_us;
    }
}

Dispatcher::Reply Dispatcher::handle_begin_provision(const ValidationResult& validation) {
    const uint16_t type = static_cast<uint16_t>(MessageType::BEGIN_PROVISION);
    const uint32_t request_id = validation.header.request_id;

    BeginProvisionRequest request;
    if (!decode_begin_provision_request(validation.payload, validation.payload_length,
                                        request)) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 static_cast<uint32_t>(DetailCode::MALFORMED_PAYLOAD));
    }
    if (staging_ == nullptr) {
        return make_refusal_reply(type, request_id, StatusCode::INTERNAL_ERROR, 0,
                                  "STAGING_UNAVAILABLE");
    }
    // D-090: the order of docs/17's Refusal codes table, rows B2 to B10. Every one of these is
    // refused before a single byte is written to staging.
    if (!is_identifier_16(request.transaction_id) || !request.has_manifest ||
        request.manifest.sha256.length() != 32) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 static_cast<uint32_t>(DetailCode::INVALID_IDENTIFIER));
    }

    const BundleManifest& manifest = request.manifest;

    // An identifier of the wrong length is refused here whatever the device holds, a factory
    // device included, rather than after the whole transfer at commit.
    if (manifest.target_device_id.length() != 16 || manifest.project_id.length() != 16) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 static_cast<uint32_t>(DetailCode::INVALID_IDENTIFIER));
    }
    if (manifest.bundle_format_version != SUPPORTED_BUNDLE_FORMAT_VERSION) {
        return make_status_reply(type, request_id, StatusCode::UNSUPPORTED,
                                 static_cast<uint32_t>(DetailCode::UNSUPPORTED_BUNDLE_FORMAT));
    }
    if (!device_.device_id.empty() &&
        !bounded_equal(manifest.target_device_id, device_.device_id)) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 static_cast<uint32_t>(DetailCode::WRONG_TARGET));
    }
    // The hardware string Hello reports is the one a bundle for this device names (D-093). The
    // activator checks the bundle's own at commit; the manifest's is checked before a byte.
    if (!manifest.target_hardware.equals(device_.hardware_revision.data(),
                                         device_.hardware_revision.length())) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 static_cast<uint32_t>(DetailCode::WRONG_TARGET));
    }
    // D-086: a device holding a configuration, even one that no longer validates, stays in its
    // project. Another project's manifest is refused before a byte is staged; moving a device to
    // another project takes erasing its provisioning partitions (D-087). The activator checks
    // again at commit.
    if (!device_.project_id.empty() &&
        !bounded_equal(manifest.project_id, device_.project_id)) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 static_cast<uint32_t>(DetailCode::WRONG_TARGET));
    }
    if (manifest.project_revision < device_.project_revision) {
        return make_status_reply(type, request_id, StatusCode::WRONG_STATE,
                                 static_cast<uint32_t>(DetailCode::ROLLBACK_REVISION));
    }
    // A manifest declaring no bytes is malformed, not too large.
    if (manifest.encoded_size == 0) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 static_cast<uint32_t>(DetailCode::MALFORMED_PAYLOAD));
    }
    if (manifest.encoded_size > static_cast<uint64_t>(device_.max_bundle_bytes) ||
        manifest.encoded_size > static_cast<uint64_t>(staging_->capacity())) {
        return make_status_reply(type, request_id, StatusCode::OUT_OF_SPACE,
                                 static_cast<uint32_t>(DetailCode::BUNDLE_TOO_LARGE));
    }

    bool resumed = false;
    if (staging_active_) {
        if (bounded_equal(staged_transaction_id_, request.transaction_id) &&
            bounded_equal(staged_manifest_.sha256, manifest.sha256)) {
            resumed = true;  // the same transaction, continuing where it stopped
        } else if (!request.replace_pending) {
            return make_status_reply(type, request_id, StatusCode::BUSY,
                                     static_cast<uint32_t>(DetailCode::TRANSACTION_BUSY));
        } else {
            staging_active_ = false;
        }
    }

    if (!resumed) {
        // Replaces whatever was staged, here or across a reboot. A slot that could not do
        // that holds nothing a transaction can trust, so nothing is reported as open.
        if (!staging_->open_transaction(request.transaction_id, manifest)) {
            staging_active_ = false;
            staged_next_offset_ = 0;
            return make_refusal_reply(type, request_id, StatusCode::INTERNAL_ERROR, 0,
                                      "STAGING_OPEN_FAILED");
        }
        staged_transaction_id_ = request.transaction_id;
        staged_manifest_ = manifest;
        staged_next_offset_ = 0;
        last_chunk_offset_ = 0;
        last_chunk_length_ = 0;
        staging_active_ = true;
    }

    BeginProvisionResponse response;
    response.status.status = static_cast<uint32_t>(StatusCode::OK);
    response.transaction_id = staged_transaction_id_;
    response.next_offset = staged_next_offset_;
    response.max_chunk_bytes = static_cast<uint32_t>(MAX_PROVISION_CHUNK_BYTES);
    response.resumed = resumed;

    uint8_t payload[MAX_PROVISION_RESPONSE_ENCODED] = {};
    std::size_t payload_length = 0;
    if (!encode_begin_provision_response(response, payload, sizeof(payload), payload_length)) {
        return make_status_reply(type, request_id, StatusCode::INTERNAL_ERROR, 0);
    }
    Reply reply = make_reply(type, request_id, payload, payload_length);
    reply.status = static_cast<uint32_t>(StatusCode::OK);
    return reply;
}

Dispatcher::Reply Dispatcher::handle_write_chunk(const ValidationResult& validation) {
    const uint16_t type = static_cast<uint16_t>(MessageType::WRITE_PROVISION_CHUNK);
    const uint32_t request_id = validation.header.request_id;

    WriteProvisionChunkRequest request;
    if (!decode_write_provision_chunk_request(validation.payload, validation.payload_length,
                                              request)) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 static_cast<uint32_t>(DetailCode::MALFORMED_PAYLOAD));
    }
    // D-090: rows C1 to C3. Nothing staged is NOT_FOUND, as a commit answers it.
    if (!staging_active_ || staging_ == nullptr) {
        return make_status_reply(type, request_id, StatusCode::NOT_FOUND,
                                 static_cast<uint32_t>(DetailCode::NO_TRANSACTION));
    }
    if (!is_identifier_16(request.transaction_id)) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 static_cast<uint32_t>(DetailCode::INVALID_IDENTIFIER));
    }
    if (!bounded_equal(staged_transaction_id_, request.transaction_id)) {
        return make_status_reply(type, request_id, StatusCode::NOT_FOUND,
                                 static_cast<uint32_t>(DetailCode::TRANSACTION_MISMATCH));
    }

    const std::size_t length = request.data.length();
    if (length == 0 || length > MAX_PROVISION_CHUNK_BYTES) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 static_cast<uint32_t>(DetailCode::MALFORMED_PAYLOAD));
    }

    bool duplicate = false;
    if (request.offset == staged_next_offset_) {
        if (static_cast<uint64_t>(request.offset) + length > staged_manifest_.encoded_size) {
            return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                     static_cast<uint32_t>(DetailCode::DECLARED_SIZE_MISMATCH));
        }
        // Bounds were settled at BeginProvision, so a write failure here is storage, not
        // space: named for the operator, because no detail code can say which step failed.
        if (!staging_->write(request.offset, request.data.data(), length)) {
            return make_refusal_reply(type, request_id, StatusCode::INTERNAL_ERROR, 0,
                                      "STAGING_WRITE_FAILED");
        }
        const uint32_t advanced = request.offset + static_cast<uint32_t>(length);
        if (!staging_->record_progress(advanced)) {
            return make_refusal_reply(type, request_id, StatusCode::INTERNAL_ERROR, 0,
                                      "STAGING_PROGRESS_FAILED");
        }
        last_chunk_offset_ = request.offset;
        last_chunk_length_ = static_cast<uint32_t>(length);
        staged_next_offset_ = advanced;
    } else if (request.offset == last_chunk_offset_ && last_chunk_length_ != 0) {
        // A chunk at the immediately previous offset with identical bytes is an idempotent
        // retry; overlap with different bytes fails.
        if (length != last_chunk_length_) {
            return make_status_reply(type, request_id, StatusCode::INTEGRITY_FAILED,
                                     static_cast<uint32_t>(DetailCode::OVERLAP_CONFLICT));
        }
        std::size_t compared = 0;
        while (compared < length) {
            uint8_t staged[COMPARE_BLOCK_BYTES] = {};
            const std::size_t block =
                (length - compared < COMPARE_BLOCK_BYTES) ? (length - compared)
                                                          : COMPARE_BLOCK_BYTES;
            if (!staging_->read(request.offset + compared, staged, block)) {
                return make_refusal_reply(type, request_id, StatusCode::INTERNAL_ERROR, 0,
                                          "STAGING_READ_FAILED");
            }
            for (std::size_t index = 0; index < block; ++index) {
                if (staged[index] != request.data.data()[compared + index]) {
                    return make_status_reply(
                        type, request_id, StatusCode::INTEGRITY_FAILED,
                        static_cast<uint32_t>(DetailCode::OVERLAP_CONFLICT));
                }
            }
            compared += block;
        }
        duplicate = true;
    } else {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 static_cast<uint32_t>(DetailCode::NON_CONTIGUOUS_CHUNK));
    }

    WriteProvisionChunkResponse response;
    response.status.status = static_cast<uint32_t>(StatusCode::OK);
    response.next_offset = staged_next_offset_;
    response.duplicate_accepted = duplicate;

    uint8_t payload[MAX_PROVISION_RESPONSE_ENCODED] = {};
    std::size_t payload_length = 0;
    if (!encode_write_provision_chunk_response(response, payload, sizeof(payload),
                                               payload_length)) {
        return make_status_reply(type, request_id, StatusCode::INTERNAL_ERROR, 0);
    }
    Reply reply = make_reply(type, request_id, payload, payload_length);
    reply.status = static_cast<uint32_t>(StatusCode::OK);
    return reply;
}

Dispatcher::Reply Dispatcher::handle_provision_status(const ValidationResult& validation) {
    const uint16_t type = static_cast<uint16_t>(MessageType::GET_PROVISION_STATUS);
    const uint32_t request_id = validation.header.request_id;

    GetProvisionStatusRequest request;
    if (!decode_get_provision_status_request(validation.payload, validation.payload_length,
                                             request)) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 static_cast<uint32_t>(DetailCode::MALFORMED_PAYLOAD));
    }

    GetProvisionStatusResponse response;
    response.status.status = static_cast<uint32_t>(StatusCode::OK);
    // The Console resumes only when the transaction identity and the manifest hash match what
    // it holds. Reporting the staged identity, rather than echoing the request, is what lets
    // it discover that they do not.
    if (staging_active_) {
        response.transaction_active = true;
        response.transaction_id = staged_transaction_id_;
        response.manifest_sha256 = staged_manifest_.sha256;
        response.next_offset = staged_next_offset_;
        response.declared_size = staged_manifest_.encoded_size;
    }

    uint8_t payload[MAX_PROVISION_RESPONSE_ENCODED] = {};
    std::size_t payload_length = 0;
    if (!encode_get_provision_status_response(response, payload, sizeof(payload),
                                              payload_length)) {
        return make_status_reply(type, request_id, StatusCode::INTERNAL_ERROR, 0);
    }
    Reply reply = make_reply(type, request_id, payload, payload_length);
    reply.status = static_cast<uint32_t>(StatusCode::OK);
    return reply;
}

Dispatcher::StagedDigest Dispatcher::check_staged_digest(const Sha256& expected,
                                                         std::size_t length) {
    // The commit answers a missing digest or staging store before it asks (D-099), and Begin
    // refused a manifest SHA-256 of any other length; neither reaches here in a build that runs.
    if (digest_ == nullptr || staging_ == nullptr || expected.length() != 32) {
        return StagedDigest::MISMATCH;
    }
    digest_->reset();
    std::size_t offset = 0;
    while (offset < length) {
        uint8_t block[DIGEST_BLOCK_BYTES] = {};
        const std::size_t size =
            (length - offset < DIGEST_BLOCK_BYTES) ? (length - offset) : DIGEST_BLOCK_BYTES;
        if (!staging_->read(offset, block, size)) {
            return StagedDigest::READ_FAILED;
        }
        digest_->update(block, size);
        offset += size;
    }
    uint8_t computed[32] = {};
    digest_->finish(computed);
    for (std::size_t index = 0; index < 32; ++index) {
        if (computed[index] != expected.data()[index]) {
            return StagedDigest::MISMATCH;
        }
    }
    return StagedDigest::MATCH;
}

Dispatcher::Reply Dispatcher::handle_commit_provision(const ValidationResult& validation) {
    const uint16_t type = static_cast<uint16_t>(MessageType::COMMIT_PROVISION);
    const uint32_t request_id = validation.header.request_id;

    CommitProvisionRequest request;
    if (!decode_commit_provision_request(validation.payload, validation.payload_length,
                                         request)) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 static_cast<uint32_t>(DetailCode::MALFORMED_PAYLOAD));
    }

    // D-090 row K1: an identifier of the wrong length, wherever it appears.
    if (!is_identifier_16(request.transaction_id)) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 static_cast<uint32_t>(DetailCode::INVALID_IDENTIFIER));
    }

    CommitProvisionResponse response;
    bool activated = false;

    if (!staging_active_) {
        // Commit of the already-active transaction/revision is idempotent (docs/17), after
        // the restart step 6 allows as well. It is known by the active bytes' SHA-256 and
        // size, in the boot that committed as after a restart: step 5 accepts a commit only
        // when both match, and a transaction ID alone does not say which bytes it names. A
        // successful commit records both.
        const bool names_active_bytes =
            !device_.active_bundle_sha256.empty() &&
            bounded_equal(request.sha256, device_.active_bundle_sha256) &&
            request.encoded_size == device_.active_bundle_bytes;
        if (names_active_bytes) {
            response.status.status = static_cast<uint32_t>(StatusCode::OK);
            response.activated_project_revision = device_.project_revision;
            response.already_active = true;
        } else {
            return make_status_reply(type, request_id, StatusCode::NOT_FOUND,
                                     static_cast<uint32_t>(DetailCode::NO_TRANSACTION));
        }
    } else if (!bounded_equal(staged_transaction_id_, request.transaction_id)) {
        return make_status_reply(type, request_id, StatusCode::NOT_FOUND,
                                 static_cast<uint32_t>(DetailCode::TRANSACTION_MISMATCH));
    } else if (request.encoded_size != staged_manifest_.encoded_size) {
        // K4 before K5: a request naming another size is wrong whatever was transferred, and
        // INCOMPLETE_BUNDLE would tell the Console to resume a transfer that may be complete.
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 static_cast<uint32_t>(DetailCode::DECLARED_SIZE_MISMATCH));
    } else if (static_cast<uint64_t>(staged_next_offset_) != staged_manifest_.encoded_size) {
        return make_status_reply(type, request_id, StatusCode::WRONG_STATE,
                                 static_cast<uint32_t>(DetailCode::INCOMPLETE_BUNDLE));
    } else if (!bounded_equal(request.sha256, staged_manifest_.sha256)) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 static_cast<uint32_t>(DetailCode::DIGEST_MISMATCH));
    } else if (digest_ == nullptr || staging_ == nullptr) {
        // Nothing can hash the staged bytes, so nothing judges them: the transaction stays
        // staged, as the object commit's does (D-099).
        return make_refusal_reply(type, request_id, StatusCode::INTERNAL_ERROR, 0,
                                  "DIGEST_UNAVAILABLE");
    } else {
        const StagedDigest staged = check_staged_digest(
            staged_manifest_.sha256, static_cast<std::size_t>(staged_next_offset_));
        if (staged == StagedDigest::READ_FAILED) {
            // The staging read failed, so the bytes were not examined. Nothing says they are
            // wrong: staging stays as it was (D-085), and a storage fault is INTERNAL_ERROR /
            // NONE (D-090), named as a chunk's failed read is.
            return make_refusal_reply(type, request_id, StatusCode::INTERNAL_ERROR, 0,
                                      "STAGING_READ_FAILED");
        }
        if (staged == StagedDigest::MISMATCH) {
            // The staged bytes are not what the manifest declared. The active configuration is
            // untouched, and staging is dropped: bytes that fail verification are worth
            // nothing, so the Console begins again (D-085).
            drop_staging();
            return make_refusal_reply(type, request_id, StatusCode::INTEGRITY_FAILED,
                                      static_cast<uint32_t>(DetailCode::DIGEST_MISMATCH),
                                      "STAGED_BYTES_MISMATCH");
        }

        // The bytes are exactly what the manifest named. Whether they are an acceptable
        // configuration is the activator's decision (D-068), and a build without one refuses
        // rather than reporting an activation that persists nothing.
        if (activator_ == nullptr) {
            return make_status_reply(
                type, request_id, StatusCode::UNSUPPORTED,
                static_cast<uint32_t>(DetailCode::NOT_IMPLEMENTED_IN_THIS_BUILD));
        }
        const ActivationResult activation = activator_->activate(
            *staging_, static_cast<std::size_t>(staged_next_offset_), staged_manifest_);

        // D-085. The transaction is over when the bytes were judged: a refused bundle does not
        // become acceptable on a retry, and after a storage failure only a reconnecting Hello
        // can say what runs. A refusal made before the activator examined them - its staging
        // read failed - keeps them for the same commit to try again (D-099). The activator says
        // which; the detail code does not decide it.
        if (activation.activated || activation.bytes_examined) {
            drop_staging();
        }
        if (!activation.activated) {
            return make_refusal_reply(type, request_id, activation.status,
                                      activation.detail_code, activation.reason);
        }

        // Atomic activation: the activator has persisted it, so the in-memory view follows.
        // A first provisioning assigns the stable ID, and Hello must report it from now on,
        // not only after the next boot.
        device_.device_id = staged_manifest_.target_device_id;
        device_.project_id = staged_manifest_.project_id;
        device_.project_revision = staged_manifest_.project_revision;
        device_.active_bundle_sha256 = staged_manifest_.sha256;
        device_.active_bundle_bytes = staged_manifest_.encoded_size;
        ++device_.state_revision;

        response.status.status = static_cast<uint32_t>(StatusCode::OK);
        response.activated_project_revision = device_.project_revision;
        response.already_active = false;
        // The product transport restarts after this response is queued (docs/17 step 6), which
        // is how the device starts running what it just activated.
        response.reboot_required = true;
        activated = true;
    }

    uint8_t payload[MAX_PROVISION_RESPONSE_ENCODED] = {};
    std::size_t payload_length = 0;
    if (!encode_commit_provision_response(response, payload, sizeof(payload), payload_length)) {
        return make_status_reply(type, request_id, StatusCode::INTERNAL_ERROR, 0);
    }
    Reply reply = make_reply(type, request_id, payload, payload_length);
    reply.status = static_cast<uint32_t>(StatusCode::OK);
    reply.configuration_activated = activated;
    return reply;
}

Dispatcher::Reply Dispatcher::handle_abort_provision(const ValidationResult& validation) {
    const uint16_t type = static_cast<uint16_t>(MessageType::ABORT_PROVISION);
    const uint32_t request_id = validation.header.request_id;

    AbortProvisionRequest request;
    if (!decode_abort_provision_request(validation.payload, validation.payload_length,
                                        request)) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 static_cast<uint32_t>(DetailCode::MALFORMED_PAYLOAD));
    }

    if (!is_identifier_16(request.transaction_id)) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 static_cast<uint32_t>(DetailCode::INVALID_IDENTIFIER));
    }

    AbortProvisionResponse response;
    response.status.status = static_cast<uint32_t>(StatusCode::OK);
    // Abort never touches the active slot, and it never clears a *different* transaction's
    // staging just because the Console asked about one that is not there.
    if (staging_active_ && bounded_equal(staged_transaction_id_, request.transaction_id)) {
        drop_staging();
        if (staging_fault_) {
            return make_refusal_reply(type, request_id, StatusCode::INTERNAL_ERROR, 0,
                                      "STAGING_CLEAR_FAILED");
        }
        response.staging_cleared = true;
    }

    uint8_t payload[MAX_PROVISION_RESPONSE_ENCODED] = {};
    std::size_t payload_length = 0;
    if (!encode_abort_provision_response(response, payload, sizeof(payload), payload_length)) {
        return make_status_reply(type, request_id, StatusCode::INTERNAL_ERROR, 0);
    }
    Reply reply = make_reply(type, request_id, payload, payload_length);
    reply.status = static_cast<uint32_t>(StatusCode::OK);
    return reply;
}

Dispatcher::Reply Dispatcher::handle_subscribe(const ValidationResult& validation) {
    const uint16_t type = static_cast<uint16_t>(MessageType::SUBSCRIBE_TELEMETRY);
    const uint32_t request_id = validation.header.request_id;

    SubscribeTelemetryRequest request;
    if (!decode_subscribe_telemetry_request(validation.payload, validation.payload_length,
                                            request)) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 static_cast<uint32_t>(DetailCode::MALFORMED_PAYLOAD));
    }
    if (request.requested_hz == 0) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 static_cast<uint32_t>(DetailCode::RATE_REQUIRED));
    }
    // D-090 row S3. A factory device holds no dictionary, and a faulted one's configuration
    // failed validation at boot, so it holds none either (load_active_configuration() sets
    // the hash only for a configuration that validates): there is nothing to decode values
    // against (invariant 1). Before S2, because a device with no dictionary has none to
    // mismatch, and DICTIONARY_MISMATCH tells the Console the two dictionaries differ.
    if (device_.project_id.empty() || device_.configuration_fault) {
        return make_status_reply(type, request_id, StatusCode::WRONG_STATE,
                                 static_cast<uint32_t>(DetailCode::NONE));
    }
    // Invariant 1: never render data you cannot prove you understand. A Console that named a
    // dictionary is refused rather than fed values under a different one.
    if (!request.expected_dictionary_sha256.empty() &&
        !bounded_equal(request.expected_dictionary_sha256, device_.dictionary_sha256)) {
        return make_status_reply(type, request_id, StatusCode::INTEGRITY_FAILED,
                                 static_cast<uint32_t>(DetailCode::DICTIONARY_MISMATCH));
    }

    granted_hz_ = (request.requested_hz < device_.max_telemetry_hz) ? request.requested_hz
                                                                    : device_.max_telemetry_hz;
    telemetry_subscribed_ = true;

    SubscribeTelemetryResponse response;
    response.status.status = static_cast<uint32_t>(StatusCode::OK);
    response.granted_hz = granted_hz_;
    response.dictionary_sha256 = device_.dictionary_sha256;
    response.max_signals_per_event = static_cast<uint32_t>(MAX_TELEMETRY_SIGNALS);

    uint8_t payload[MAX_PROVISION_RESPONSE_ENCODED] = {};
    std::size_t payload_length = 0;
    if (!encode_subscribe_telemetry_response(response, payload, sizeof(payload),
                                             payload_length)) {
        return make_status_reply(type, request_id, StatusCode::INTERNAL_ERROR, 0);
    }
    Reply reply = make_reply(type, request_id, payload, payload_length);
    reply.status = static_cast<uint32_t>(StatusCode::OK);
    return reply;
}

Dispatcher::Reply Dispatcher::handle_unsubscribe(const ValidationResult& validation) {
    const uint16_t type = static_cast<uint16_t>(MessageType::UNSUBSCRIBE_TELEMETRY);
    const uint32_t request_id = validation.header.request_id;

    UnsubscribeTelemetryRequest request;
    if (!decode_unsubscribe_telemetry_request(validation.payload, validation.payload_length,
                                              request)) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 static_cast<uint32_t>(DetailCode::MALFORMED_PAYLOAD));
    }

    UnsubscribeTelemetryResponse response;
    response.status.status = static_cast<uint32_t>(StatusCode::OK);
    response.was_subscribed = telemetry_subscribed_;  // idempotent: twice is not an error
    telemetry_subscribed_ = false;
    granted_hz_ = 0;

    uint8_t payload[MAX_PROVISION_RESPONSE_ENCODED] = {};
    std::size_t payload_length = 0;
    if (!encode_unsubscribe_telemetry_response(response, payload, sizeof(payload),
                                               payload_length)) {
        return make_status_reply(type, request_id, StatusCode::INTERNAL_ERROR, 0);
    }
    Reply reply = make_reply(type, request_id, payload, payload_length);
    reply.status = static_cast<uint32_t>(StatusCode::OK);
    return reply;
}

Dispatcher::Reply Dispatcher::command_reply(uint32_t request_id, StatusCode status,
                                            uint32_t detail_code, uint32_t state_revision,
                                            const char* reason, std::size_t reason_length,
                                            const StatusReport* report) {
    const uint16_t type = static_cast<uint16_t>(MessageType::EXECUTE_COMMAND);
    ExecuteCommandResponse response;
    response.status.status = static_cast<uint32_t>(status);
    response.status.detail_code = detail_code;
    response.has_result = true;
    response.result.request_id = request_id;
    response.result.status = static_cast<uint32_t>(status);
    response.result.detail_code = detail_code;
    response.result.state_revision = state_revision;
    if (reason != nullptr && reason_length != 0) {
        response.status.human_detail.assign(reason, reason_length);
        response.result.human_detail.assign(reason, reason_length);
    }
    if (report != nullptr) {
        response.has_report = true;
        response.report = *report;
    }

    uint8_t payload[MAX_EXECUTE_COMMAND_RESPONSE_ENCODED] = {};
    std::size_t payload_length = 0;
    if (!encode_execute_command_response(response, payload, sizeof(payload), payload_length)) {
        return make_status_reply(type, request_id, StatusCode::INTERNAL_ERROR, 0);
    }
    Reply reply = make_reply(type, request_id, payload, payload_length);
    reply.status = static_cast<uint32_t>(status);
    return reply;
}

Dispatcher::Reply Dispatcher::handle_execute_command(const ValidationResult& validation) {
    // Authority, the Hello gate and the build's support were settled before this was called:
    // docs/17's step 1. What follows is its steps 2 to 6, and nothing before step 6 changes
    // any state.
    const uint16_t type = static_cast<uint16_t>(MessageType::EXECUTE_COMMAND);
    const uint32_t request_id = validation.header.request_id;
    const uint32_t malformed = static_cast<uint32_t>(DetailCode::MALFORMED_PAYLOAD);
    const uint32_t invalid_identifier = static_cast<uint32_t>(DetailCode::INVALID_IDENTIFIER);
    const uint32_t none = static_cast<uint32_t>(DetailCode::NONE);

    // 2. The payload.
    CommandRequest command;
    if (!decode_command_request(validation.payload, validation.payload_length, command)) {
        return command_reply(request_id, StatusCode::INVALID_ARGUMENT, malformed, 0, nullptr, 0,
                             nullptr);
    }
    if (command.request_id != request_id) {
        // docs/17: one operation, one idempotency identity.
        const char* reason = "REQUEST_ID_MISMATCH";
        return command_reply(request_id, StatusCode::INVALID_ARGUMENT, malformed, 0, reason,
                             reason_length(reason, UNRECORDED_REASON_CHARS), nullptr);
    }
    if (command.kind == CommandKind::NONE) {
        // Unset, or a newer sender's command: refused, never a no-op.
        return command_reply(request_id, StatusCode::UNSUPPORTED,
                             static_cast<uint32_t>(DetailCode::UNKNOWN_MESSAGE_TYPE), 0, nullptr,
                             0, nullptr);
    }
    // Never padded: a short nonce in a zeroed array would be the GetStatus wildcard.
    if (command.sender_id.length() != boot_identity::SENDER_ID_BYTES ||
        command.boot_nonce.length() != boot_identity::BOOT_NONCE_BYTES) {
        return command_reply(request_id, StatusCode::INVALID_ARGUMENT, invalid_identifier, 0,
                             nullptr, 0, nullptr);
    }

    // 3 and 4. The boot identity, then the result cache, in CommandTarget's order (D-082).
    boot_identity::SenderId sender_id = {};
    boot_identity::BootNonce boot_nonce = {};
    for (std::size_t index = 0; index < sender_id.size(); ++index) {
        sender_id[index] = command.sender_id.data()[index];
        boot_nonce[index] = command.boot_nonce.data()[index];
    }
    const bool get_status = command.kind == CommandKind::GET_STATUS;
    const boot_identity::CommandClass command_class =
        get_status ? boot_identity::CommandClass::GET_STATUS
                   : boot_identity::CommandClass::STATE_CHANGING;
    const uint64_t fingerprint =
        fingerprint_payload(type, validation.payload, validation.payload_length);
    boot_identity::CommandResult recorded;
    const boot_identity::CommandVerdict verdict =
        command_target_->evaluate(command_class, sender_id, boot_nonce, request_id, recorded);
    switch (verdict) {
        case boot_identity::CommandVerdict::ACCEPT_AND_EXECUTE:
            break;
        case boot_identity::CommandVerdict::ACCEPT_CACHED_RESULT: {
            RecordedCommand replay;
            if (unpack_recorded(recorded, replay) && replay.fingerprint == fingerprint) {
                return command_reply(request_id, static_cast<StatusCode>(replay.status),
                                     replay.detail_code, replay.state_revision, replay.reason,
                                     replay.reason_length, nullptr);
            }
            // Another payload under a recorded key. Not recorded over: the first request's
            // answer stays for its own retry.
            return command_reply(request_id, StatusCode::REQUEST_ID_CONFLICT, none, 0, nullptr,
                                 0, nullptr);
        }
        // The answers ctl_dispatch gives these on the radio: one operation, one answer.
        case boot_identity::CommandVerdict::REJECT_ZERO_NONCE: {
            const char* reason = "ZERO_BOOT_NONCE";
            return command_reply(request_id, StatusCode::WRONG_STATE, none, 0, reason,
                                 reason_length(reason, UNRECORDED_REASON_CHARS), nullptr);
        }
        case boot_identity::CommandVerdict::REJECT_STALE_BOOT_NONCE: {
            const char* reason = "STALE_BOOT_NONCE";
            return command_reply(request_id, StatusCode::WRONG_STATE, none, 0, reason,
                                 reason_length(reason, UNRECORDED_REASON_CHARS), nullptr);
        }
        case boot_identity::CommandVerdict::REJECT_TARGET_FAULT:
            break;
    }
    if (verdict != boot_identity::CommandVerdict::ACCEPT_AND_EXECUTE) {
        // Accepted only by name: a verdict this code does not list is refused, not run.
        const char* reason = "BOOT_IDENTITY_FAULT";
        return command_reply(request_id, StatusCode::INTERNAL_ERROR, none, 0, reason,
                             reason_length(reason, UNRECORDED_REASON_CHARS), nullptr);
    }

    if (get_status) {
        // The bootstrap: never recorded, and it names the nonce the request was checked
        // against, which the Console needs for every other command.
        StatusReport report;
        fill_status_report(report);
        report.boot_nonce.assign(command_target_->boot_nonce().data(),
                                 boot_identity::BOOT_NONCE_BYTES);
        return command_reply(request_id, StatusCode::OK, none, device_.state_revision, nullptr,
                             0, &report);
    }

    // 5. A Hub whose stored configuration failed validation at boot runs nothing (D-087). It
    //    keeps that configuration's revision, so the revision check below would pass. Refused
    //    like it, unrecorded; GetLogStatus is a query and changes nothing, so it still runs.
    if (device_.configuration_fault && command.kind != CommandKind::GET_LOG_STATUS) {
        const char* reason = "CONFIGURATION_FAULT";
        return command_reply(request_id, StatusCode::WRONG_STATE, none, 0, reason,
                             reason_length(reason, UNRECORDED_REASON_CHARS), nullptr);
    }

    //    Then the project revision the Console composed this against. A refusal like those
    //    before it: it changes nothing, the result cache included, so the same request ID
    //    composed against the active revision still runs. Only a command that ran is recorded
    //    (D-083).
    if (command.project_revision != device_.project_revision) {
        const char* reason = "PROJECT_REVISION";
        return command_reply(request_id, StatusCode::WRONG_STATE, none, 0, reason,
                             reason_length(reason, UNRECORDED_REASON_CHARS), nullptr);
    }

    // 6. The command runs and its result is recorded.
    const CommandOutcome outcome = command_executor_->execute(command, device_.state_revision + 1);
    if (outcome.changed) {
        ++device_.state_revision;
    }

    RecordedCommand record;
    record.fingerprint = fingerprint;
    record.status = static_cast<uint32_t>(outcome.status);
    record.detail_code = outcome.detail_code;
    record.state_revision = outcome.status == StatusCode::OK ? device_.state_revision : 0;
    record.reason = outcome.reason;
    record.reason_length = reason_length(outcome.reason, MAX_RECORDED_REASON_CHARS);
    // GetLogStatus is a query: nothing to make idempotent, as CommandTarget treats GetStatus.
    if (command.kind != CommandKind::GET_LOG_STATUS) {
        boot_identity::CommandResult packed;
        if (pack_recorded(record, packed)) {
            command_target_->record_result(boot_identity::CommandClass::STATE_CHANGING, sender_id,
                                           request_id, packed);
        }
    }
    return command_reply(request_id, outcome.status, record.detail_code, record.state_revision,
                         record.reason, record.reason_length, nullptr);
}

std::size_t Dispatcher::build_telemetry_event_record(uint8_t* out, std::size_t capacity) {
    if (!telemetry_subscribed_) {
        return 0;
    }
    TelemetryEvent event;
    if (!telemetry_.take(event)) {
        return 0;
    }
    event.sequence = telemetry_sequence_;
    ++telemetry_sequence_;
    if (event.dictionary_sha256.empty()) {
        event.dictionary_sha256 = device_.dictionary_sha256;
    }

    uint8_t payload[MAX_TELEMETRY_EVENT_ENCODED] = {};
    std::size_t payload_length = 0;
    if (!encode_telemetry_event(event, payload, sizeof(payload), payload_length)) {
        return 0;
    }

    UsbHeader header;
    header.message_type = static_cast<uint16_t>(MessageType::TELEMETRY_EVENT);
    header.flags = FLAG_EVENT;
    header.request_id = 0;  // an event carries no request id
    header.payload_length = static_cast<uint32_t>(payload_length);
    return encode_record(header, payload, payload_length, out, capacity);
}

}  // namespace usb_protocol
}  // namespace obduck
