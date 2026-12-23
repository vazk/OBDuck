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

}  // namespace

Dispatcher::Dispatcher(const DispatcherConfig& config)
    : origin_(config.origin),
      device_(config.device),
      staging_(config.staging),
      digest_(config.digest),
      activator_(config.activator),
      status_source_(config.status_source) {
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

    if (!is_implemented_in_g2(message_type)) {
        return make_status_reply(
            message_type, request_id, StatusCode::UNSUPPORTED,
            static_cast<uint32_t>(DetailCode::NOT_IMPLEMENTED_IN_THIS_BUILD));
    }

    const bool state_changing = mutates_hub_state(message_type);

    // "The Console must finish Hello negotiation before any state-changing request."
    if (state_changing && !hello_completed_) {
        return make_status_reply(message_type, request_id, StatusCode::WRONG_STATE,
                                 static_cast<uint32_t>(DetailCode::HELLO_REQUIRED));
    }

    uint64_t fingerprint = 0;
    if (state_changing) {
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
        default:
            reply = make_status_reply(
                message_type, request_id, StatusCode::UNSUPPORTED,
                static_cast<uint32_t>(DetailCode::NOT_IMPLEMENTED_IN_THIS_BUILD));
            break;
    }

    if (state_changing && reply.has_record) {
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
    response.provisioning_state =
        staging_active_
            ? PROVISIONING_STATE_PENDING_TRANSACTION
            : (device_.project_id.empty() ? PROVISIONING_STATE_FACTORY
                                          : PROVISIONING_STATE_PROVISIONED);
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
    response.report.project_id = device_.project_id;
    response.report.hub_device_id = device_.device_id;
    response.report.project_revision = device_.project_revision;
    response.report.state_revision = device_.state_revision;
    response.report.boot_nonce = device_.boot_nonce;
    response.report.streaming = device_.streaming;
    response.report.logging = device_.logging;
    response.report.storage_fault = device_.storage_fault;
    response.report.configuration_fault = device_.configuration_fault;
    response.report.dictionary_sha256 = device_.dictionary_sha256;
    response.report.fw_version = device_.firmware_version;
    response.report.uptime_us = device_.uptime_us;
    if (status_source_ != nullptr) {
        const LiveStatus live = status_source_->live_status();
        response.report.streaming = live.streaming;
        response.report.configuration_fault = device_.configuration_fault || live.configuration_fault;
        response.report.uptime_us = live.uptime_us;
    }
    response.telemetry_subscription_active = telemetry_subscribed_;
    response.log_read_session_active = false;
    response.provisioning_state =
        staging_active_
            ? PROVISIONING_STATE_PENDING_TRANSACTION
            : (device_.project_id.empty() ? PROVISIONING_STATE_FACTORY
                                          : PROVISIONING_STATE_PROVISIONED);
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
    if (!is_identifier_16(request.transaction_id) || !request.has_manifest) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 static_cast<uint32_t>(DetailCode::INVALID_IDENTIFIER));
    }

    const BundleManifest& manifest = request.manifest;

    // Every one of these is refused before a single byte is written to staging.
    if (manifest.bundle_format_version != SUPPORTED_BUNDLE_FORMAT_VERSION) {
        return make_status_reply(type, request_id, StatusCode::UNSUPPORTED,
                                 static_cast<uint32_t>(DetailCode::UNSUPPORTED_BUNDLE_FORMAT));
    }
    if (!device_.device_id.empty() &&
        !bounded_equal(manifest.target_device_id, device_.device_id)) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 static_cast<uint32_t>(DetailCode::WRONG_TARGET));
    }
    if (manifest.sha256.length() != 32) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 static_cast<uint32_t>(DetailCode::INVALID_IDENTIFIER));
    }
    if (manifest.project_revision < device_.project_revision) {
        return make_status_reply(type, request_id, StatusCode::WRONG_STATE,
                                 static_cast<uint32_t>(DetailCode::ROLLBACK_REVISION));
    }
    if (manifest.encoded_size == 0 ||
        manifest.encoded_size > static_cast<uint64_t>(device_.max_bundle_bytes) ||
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
    if (!staging_active_ || staging_ == nullptr) {
        return make_status_reply(type, request_id, StatusCode::WRONG_STATE,
                                 static_cast<uint32_t>(DetailCode::NO_TRANSACTION));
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

bool Dispatcher::staged_digest_matches(const Sha256& expected, std::size_t length) {
    if (digest_ == nullptr || staging_ == nullptr || expected.length() != 32) {
        return false;
    }
    digest_->reset();
    std::size_t offset = 0;
    while (offset < length) {
        uint8_t block[DIGEST_BLOCK_BYTES] = {};
        const std::size_t size =
            (length - offset < DIGEST_BLOCK_BYTES) ? (length - offset) : DIGEST_BLOCK_BYTES;
        if (!staging_->read(offset, block, size)) {
            return false;
        }
        digest_->update(block, size);
        offset += size;
    }
    uint8_t computed[32] = {};
    digest_->finish(computed);
    for (std::size_t index = 0; index < 32; ++index) {
        if (computed[index] != expected.data()[index]) {
            return false;
        }
    }
    return true;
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

    CommitProvisionResponse response;
    bool activated = false;

    if (!staging_active_) {
        // Commit of the already-active transaction/revision is idempotent.
        if (has_committed_transaction_ &&
            bounded_equal(committed_transaction_id_, request.transaction_id)) {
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
    } else if (request.encoded_size != staged_manifest_.encoded_size ||
               static_cast<uint64_t>(staged_next_offset_) != staged_manifest_.encoded_size) {
        return make_status_reply(type, request_id, StatusCode::WRONG_STATE,
                                 static_cast<uint32_t>(DetailCode::INCOMPLETE_BUNDLE));
    } else if (!bounded_equal(request.sha256, staged_manifest_.sha256)) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 static_cast<uint32_t>(DetailCode::DIGEST_MISMATCH));
    } else if (!staged_digest_matches(staged_manifest_.sha256,
                                      static_cast<std::size_t>(staged_next_offset_))) {
        // The staged bytes are not what the manifest declared. The active configuration is
        // untouched and staging is dropped rather than left looking committable.
        drop_staging();
        return make_refusal_reply(type, request_id, StatusCode::INTEGRITY_FAILED,
                                  static_cast<uint32_t>(DetailCode::DIGEST_MISMATCH),
                                  "STAGED_BYTES_MISMATCH");
    } else {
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

        // The transaction is over either way. A refused bundle does not become acceptable on
        // a retry, and after a storage failure only a reconnecting Hello can say what runs.
        drop_staging();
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
        ++device_.state_revision;
        committed_transaction_id_ = staged_transaction_id_;
        has_committed_transaction_ = true;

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
