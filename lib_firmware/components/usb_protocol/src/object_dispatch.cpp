// The dispatcher's object-transfer handlers, 0x0060 to 0x0065, and IdentifyGauge (D-094).
//
// docs/17 § Object transfer and layout install is the specification, and each handler follows
// its tables in their stated order. The transaction has provisioning's shape - contiguous,
// resumable chunks into a staging slot, then a commit that verifies the whole-object SHA-256
// before anything judges the bytes - and D-085's rule on what a refused commit keeps:
//
//   * a commit refused before the staged bytes are examined leaves staging as it was, whether
//     the dispatcher refused it or the activator did on the device's state, which it says with
//     ObjectActivationResult::bytes_examined;
//   * staged bytes that fail verification drop it (their SHA-256, a content rule, the store);
//   * every refusal leaves the active object as it was, because only the activator touches it
//     and it does so only when it reports activated.
//
// What an object means is never decided here. The ObjectStatusSource says which types and
// formats the device takes and what it holds; the ObjectActivator judges and keeps the bytes.
// So this file names no display type, no flash and no nanopb struct.
//
// Kept in its own file, beside dispatcher.cpp's handlers rather than among them: authority,
// the Hello gate and the result cache are dispatcher.cpp's handle(), which reaches these only
// for a family this build serves.

#include "obduck/usb_protocol/dispatcher.hpp"

#include <cstring>

namespace obduck {
namespace usb_protocol {
namespace {

constexpr std::size_t OBJECT_COMPARE_BLOCK_BYTES = 64;
constexpr std::size_t OBJECT_DIGEST_BLOCK_BYTES = 64;
constexpr std::size_t IDENTIFIER_BYTES = 16;
constexpr std::size_t SHA256_BYTES = 32;

// The types an ObjectStatusSource may accept, in registry order.
constexpr uint32_t KNOWN_OBJECT_TYPES[] = {
    OBJECT_TYPE_SIGNAL_DICTIONARY, OBJECT_TYPE_VEHICLE_PROFILE, OBJECT_TYPE_DISPLAY_BUNDLE,
    OBJECT_TYPE_RUN_LOG,           OBJECT_TYPE_FIRMWARE_IMAGE,  OBJECT_TYPE_ECU_PACKAGE};

uint32_t detail(DetailCode code) {
    return static_cast<uint32_t>(code);
}

// The manifest's target hardware against the device's own string. Two bounds, one meaning.
bool same_hardware(const HardwareString& target, const HardwareRevision& own) {
    return target.length() == own.length() &&
           std::memcmp(target.data(), own.data(), own.length()) == 0;
}

// The same manifest, field for field: what lets a Begin resume rather than collide.
bool same_manifest(const ObjectManifest& left, const ObjectManifest& right) {
    return left.object_id.equals(right.object_id) && left.object_type == right.object_type &&
           left.target_device_id.equals(right.target_device_id) &&
           left.target_hw.length() == right.target_hw.length() &&
           std::memcmp(left.target_hw.data(), right.target_hw.data(), left.target_hw.length()) ==
               0 &&
           left.format_version == right.format_version &&
           left.encoded_size == right.encoded_size &&
           left.decoded_size_limit == right.decoded_size_limit && left.sha256.equals(right.sha256);
}

bool supports_format(const ObjectStatus& status, uint32_t format_version) {
    const std::size_t count = status.supported_format_count < MAX_SUPPORTED_OBJECT_FORMATS
                                  ? status.supported_format_count
                                  : MAX_SUPPORTED_OBJECT_FORMATS;
    for (std::size_t index = 0; index < count; ++index) {
        if (status.supported_formats[index] == format_version) {
            return true;
        }
    }
    return false;
}

}  // namespace

bool Dispatcher::serves_object_family(uint16_t message_type) const {
    if (is_object_transfer_type(message_type)) {
        return objects_.available();
    }
    if (message_type == static_cast<uint16_t>(MessageType::IDENTIFY_GAUGE)) {
        return objects_.identify != nullptr;
    }
    return false;
}

uint32_t Dispatcher::accepted_object_type() const {
    if (objects_.status == nullptr) {
        return OBJECT_TYPE_UNSPECIFIED;
    }
    for (const uint32_t type : KNOWN_OBJECT_TYPES) {
        if (objects_.status->accepts(type)) {
            return type;
        }
    }
    return OBJECT_TYPE_UNSPECIFIED;
}

void Dispatcher::recover_object_transaction() {
    if (max_object_chunk_bytes_ == 0 ||
        max_object_chunk_bytes_ > static_cast<uint32_t>(MAX_OBJECT_CHUNK_BYTES)) {
        max_object_chunk_bytes_ = static_cast<uint32_t>(MAX_OBJECT_CHUNK_BYTES);
    }
    if (!objects_.available()) {
        return;
    }
    // docs/17: object staging has no expiry, and a restart - a provisioning commit's included -
    // leaves it staged. The duplicate-chunk window does not survive; the Console resumes
    // through GetObjectTransferStatus.
    StagedObjectTransaction recovered;
    if (objects_.staging->recover_transaction(recovered) &&
        static_cast<uint64_t>(recovered.next_offset) <= recovered.manifest.encoded_size) {
        object_transaction_id_ = recovered.transaction_id;
        object_manifest_ = recovered.manifest;
        object_next_offset_ = recovered.next_offset;
        object_staging_active_ = true;
    }
}

void Dispatcher::drop_object_staging() {
    object_staging_fault_ = !objects_.staging->clear();
    if (object_staging_fault_) {
        // Over in this boot either way. GetStatus reports the fault until the next boot has
        // looked at what the flash really holds.
        device_.storage_fault = true;
    }
    object_staging_active_ = false;
    object_next_offset_ = 0;
    object_last_chunk_offset_ = 0;
    object_last_chunk_length_ = 0;
}

Dispatcher::StagedDigest Dispatcher::check_staged_object_digest(const Sha256& expected,
                                                                std::size_t length) {
    // The commit answers a missing digest before it asks, and Begin refused a manifest SHA-256
    // of any other length; neither reaches here in a build that runs.
    if (digest_ == nullptr || expected.length() != SHA256_BYTES) {
        return StagedDigest::MISMATCH;
    }
    digest_->reset();
    std::size_t offset = 0;
    while (offset < length) {
        uint8_t block[OBJECT_DIGEST_BLOCK_BYTES] = {};
        const std::size_t size = (length - offset < OBJECT_DIGEST_BLOCK_BYTES)
                                     ? (length - offset)
                                     : OBJECT_DIGEST_BLOCK_BYTES;
        if (!objects_.staging->read(offset, block, size)) {
            return StagedDigest::READ_FAILED;
        }
        digest_->update(block, size);
        offset += size;
    }
    uint8_t computed[SHA256_BYTES] = {};
    digest_->finish(computed);
    return std::memcmp(computed, expected.data(), SHA256_BYTES) == 0 ? StagedDigest::MATCH
                                                                      : StagedDigest::MISMATCH;
}

// --- BeginObjectTransfer ----------------------------------------------------------------------

Dispatcher::Reply Dispatcher::handle_begin_object(const ValidationResult& validation) {
    const uint16_t type = static_cast<uint16_t>(MessageType::BEGIN_OBJECT_TRANSFER);
    const uint32_t request_id = validation.header.request_id;

    // docs/17 § BeginObjectTransfer refusals, checked in this order. Nothing is written to
    // staging before every check has passed.

    // 1. The payload.
    BeginObjectTransferRequest request;
    if (!decode_begin_object_transfer_request(validation.payload, validation.payload_length,
                                              request)) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 detail(DetailCode::MALFORMED_PAYLOAD));
    }
    const ObjectManifest& manifest = request.manifest;

    // 2. The identifiers. object_id is the content identity, which for every type this family
    //    carries in MVP is the SHA-256 itself.
    if (request.transaction_id.length() != IDENTIFIER_BYTES || !request.has_manifest ||
        manifest.sha256.length() != SHA256_BYTES || !manifest.object_id.equals(manifest.sha256) ||
        manifest.target_device_id.length() != IDENTIFIER_BYTES) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 detail(DetailCode::INVALID_IDENTIFIER));
    }

    // 3. An active, valid configuration: not FACTORY, not FAULTED (D-087). Before provisioning a
    //    device has no stable ID to be targeted by and no dictionary to check against.
    if (device_.project_id.empty() || device_.configuration_fault) {
        return make_status_reply(type, request_id, StatusCode::WRONG_STATE,
                                 detail(DetailCode::NOT_PROVISIONED));
    }

    // 4. A type this device accepts.
    if (!objects_.status->accepts(manifest.object_type)) {
        return make_status_reply(type, request_id, StatusCode::UNSUPPORTED,
                                 detail(DetailCode::OBJECT_TYPE_UNSUPPORTED));
    }
    ObjectStatus status;
    objects_.status->object_status(manifest.object_type, status);

    // 5. A format it supports.
    if (!supports_format(status, manifest.format_version)) {
        return make_status_reply(type, request_id, StatusCode::UNSUPPORTED,
                                 detail(DetailCode::UNSUPPORTED_BUNDLE_FORMAT));
    }

    // 6. This device: its stable ID and its hardware string.
    if (!manifest.target_device_id.equals(device_.device_id) ||
        !same_hardware(manifest.target_hw, device_.hardware_revision)) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 detail(DetailCode::WRONG_TARGET));
    }

    // 7. A display bundle needs a panel that identified: its profile is the compile target.
    if (manifest.object_type == OBJECT_TYPE_DISPLAY_BUNDLE &&
        status.display_profile == DISPLAY_PROFILE_UNSPECIFIED) {
        return make_status_reply(type, request_id, StatusCode::WRONG_STATE,
                                 detail(DetailCode::DISPLAY_UNAVAILABLE));
    }

    // 8. The size: a manifest declaring no bytes is malformed (D-090), then the advertised
    //    maximum and the slot that will hold it.
    if (manifest.encoded_size == 0) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 detail(DetailCode::MALFORMED_PAYLOAD));
    }
    if (manifest.encoded_size > static_cast<uint64_t>(status.max_encoded_bytes) ||
        manifest.encoded_size > static_cast<uint64_t>(objects_.staging->capacity())) {
        return make_status_reply(type, request_id, StatusCode::OUT_OF_SPACE,
                                 detail(DetailCode::BUNDLE_TOO_LARGE));
    }

    // 9. No compression in any format this family carries yet.
    if (manifest.decoded_size_limit != manifest.encoded_size) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 detail(DetailCode::DECLARED_SIZE_MISMATCH));
    }

    // 10. The one staging slot. The same transaction with the same manifest resumes; anything
    //     else is busy. The device never replaces a pending transaction itself: the Console
    //     aborts one it does not know (D-088).
    bool resumed = false;
    if (object_staging_active_) {
        if (!object_transaction_id_.equals(request.transaction_id) ||
            !same_manifest(object_manifest_, manifest)) {
            return make_status_reply(type, request_id, StatusCode::BUSY,
                                     detail(DetailCode::TRANSACTION_BUSY));
        }
        resumed = true;
    }

    if (!resumed) {
        if (!objects_.staging->open_transaction(request.transaction_id, manifest)) {
            object_staging_active_ = false;
            object_next_offset_ = 0;
            return make_refusal_reply(type, request_id, StatusCode::INTERNAL_ERROR, 0,
                                      "STAGING_OPEN_FAILED");
        }
        object_transaction_id_ = request.transaction_id;
        object_manifest_ = manifest;
        object_next_offset_ = 0;
        object_last_chunk_offset_ = 0;
        object_last_chunk_length_ = 0;
        object_staging_active_ = true;
    }

    BeginObjectTransferResponse response;
    response.status.status = static_cast<uint32_t>(StatusCode::OK);
    response.transaction_id = object_transaction_id_;
    response.next_offset = object_next_offset_;
    response.max_chunk_bytes = max_object_chunk_bytes_;
    response.resumed = resumed;

    uint8_t payload[MAX_OBJECT_RESPONSE_ENCODED] = {};
    std::size_t payload_length = 0;
    if (!encode_begin_object_transfer_response(response, payload, sizeof(payload),
                                               payload_length)) {
        return make_status_reply(type, request_id, StatusCode::INTERNAL_ERROR, 0);
    }
    Reply reply = make_reply(type, request_id, payload, payload_length);
    reply.status = static_cast<uint32_t>(StatusCode::OK);
    return reply;
}

// --- WriteObjectChunk -------------------------------------------------------------------------

Dispatcher::Reply Dispatcher::handle_write_object_chunk(const ValidationResult& validation) {
    const uint16_t type = static_cast<uint16_t>(MessageType::WRITE_OBJECT_CHUNK);
    const uint32_t request_id = validation.header.request_id;

    // docs/17 § WriteObjectChunk refusals: provisioning's rules, codes and order (D-090 rows C1
    // to C3). A refused chunk leaves staging as it was.
    WriteObjectChunkRequest request;
    if (!decode_write_object_chunk_request(validation.payload, validation.payload_length,
                                           request)) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 detail(DetailCode::MALFORMED_PAYLOAD));
    }
    // Nothing staged is NOT_FOUND, as a commit answers it.
    if (!object_staging_active_) {
        return make_status_reply(type, request_id, StatusCode::NOT_FOUND,
                                 detail(DetailCode::NO_TRANSACTION));
    }
    if (request.transaction_id.length() != IDENTIFIER_BYTES) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 detail(DetailCode::INVALID_IDENTIFIER));
    }
    if (!object_transaction_id_.equals(request.transaction_id)) {
        return make_status_reply(type, request_id, StatusCode::NOT_FOUND,
                                 detail(DetailCode::TRANSACTION_MISMATCH));
    }

    // The advertised size binds the Console, not only the 1024 the codec allows.
    const std::size_t length = request.data.length();
    if (length == 0 || length > static_cast<std::size_t>(max_object_chunk_bytes_)) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 detail(DetailCode::MALFORMED_PAYLOAD));
    }

    bool duplicate = false;
    if (request.offset == object_next_offset_) {
        if (static_cast<uint64_t>(request.offset) + length > object_manifest_.encoded_size) {
            return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                     detail(DetailCode::DECLARED_SIZE_MISMATCH));
        }
        if (!objects_.staging->write(request.offset, request.data.data(), length)) {
            return make_refusal_reply(type, request_id, StatusCode::INTERNAL_ERROR, 0,
                                      "STAGING_WRITE_FAILED");
        }
        const uint32_t advanced = request.offset + static_cast<uint32_t>(length);
        // The bytes reached the slot before the progress that claims them.
        if (!objects_.staging->record_progress(advanced)) {
            return make_refusal_reply(type, request_id, StatusCode::INTERNAL_ERROR, 0,
                                      "STAGING_PROGRESS_FAILED");
        }
        object_last_chunk_offset_ = request.offset;
        object_last_chunk_length_ = static_cast<uint32_t>(length);
        object_next_offset_ = advanced;
    } else if (request.offset == object_last_chunk_offset_ && object_last_chunk_length_ != 0) {
        // The immediately previous chunk again: identical bytes are a retry, anything else an
        // overlap conflict.
        if (length != object_last_chunk_length_) {
            return make_status_reply(type, request_id, StatusCode::INTEGRITY_FAILED,
                                     detail(DetailCode::OVERLAP_CONFLICT));
        }
        std::size_t compared = 0;
        while (compared < length) {
            uint8_t staged[OBJECT_COMPARE_BLOCK_BYTES] = {};
            const std::size_t block = (length - compared < OBJECT_COMPARE_BLOCK_BYTES)
                                          ? (length - compared)
                                          : OBJECT_COMPARE_BLOCK_BYTES;
            if (!objects_.staging->read(request.offset + compared, staged, block)) {
                return make_refusal_reply(type, request_id, StatusCode::INTERNAL_ERROR, 0,
                                          "STAGING_READ_FAILED");
            }
            if (std::memcmp(staged, request.data.data() + compared, block) != 0) {
                return make_status_reply(type, request_id, StatusCode::INTEGRITY_FAILED,
                                         detail(DetailCode::OVERLAP_CONFLICT));
            }
            compared += block;
        }
        duplicate = true;
    } else {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 detail(DetailCode::NON_CONTIGUOUS_CHUNK));
    }

    WriteObjectChunkResponse response;
    response.status.status = static_cast<uint32_t>(StatusCode::OK);
    response.next_offset = object_next_offset_;
    response.duplicate_accepted = duplicate;

    uint8_t payload[MAX_OBJECT_RESPONSE_ENCODED] = {};
    std::size_t payload_length = 0;
    if (!encode_write_object_chunk_response(response, payload, sizeof(payload),
                                            payload_length)) {
        return make_status_reply(type, request_id, StatusCode::INTERNAL_ERROR, 0);
    }
    Reply reply = make_reply(type, request_id, payload, payload_length);
    reply.status = static_cast<uint32_t>(StatusCode::OK);
    return reply;
}

// --- GetObjectTransferStatus ------------------------------------------------------------------

Dispatcher::Reply Dispatcher::handle_object_transfer_status(const ValidationResult& validation) {
    const uint16_t type = static_cast<uint16_t>(MessageType::GET_OBJECT_TRANSFER_STATUS);
    const uint32_t request_id = validation.header.request_id;

    GetObjectTransferStatusRequest request;
    if (!decode_get_object_transfer_status_request(validation.payload, validation.payload_length,
                                                   request)) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 detail(DetailCode::MALFORMED_PAYLOAD));
    }

    // The staged identity, never an echo: the Console resumes only when the ID and the
    // manifest's SHA-256 are its own, and this is how it learns they are not.
    GetObjectTransferStatusResponse response;
    response.status.status = static_cast<uint32_t>(StatusCode::OK);
    if (object_staging_active_) {
        response.transaction_active = true;
        response.transaction_id = object_transaction_id_;
        response.object_type = object_manifest_.object_type;
        response.manifest_sha256 = object_manifest_.sha256;
        response.next_offset = object_next_offset_;
        response.declared_size = object_manifest_.encoded_size;
    }

    uint8_t payload[MAX_OBJECT_RESPONSE_ENCODED] = {};
    std::size_t payload_length = 0;
    if (!encode_get_object_transfer_status_response(response, payload, sizeof(payload),
                                                    payload_length)) {
        return make_status_reply(type, request_id, StatusCode::INTERNAL_ERROR, 0);
    }
    Reply reply = make_reply(type, request_id, payload, payload_length);
    reply.status = static_cast<uint32_t>(StatusCode::OK);
    return reply;
}

// --- CommitObjectTransfer ---------------------------------------------------------------------

Dispatcher::Reply Dispatcher::handle_commit_object(const ValidationResult& validation) {
    const uint16_t type = static_cast<uint16_t>(MessageType::COMMIT_OBJECT_TRANSFER);
    const uint32_t request_id = validation.header.request_id;

    // docs/17 § CommitObjectTransfer outcomes, in order.
    CommitObjectTransferRequest request;
    if (!decode_commit_object_transfer_request(validation.payload, validation.payload_length,
                                               request)) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 detail(DetailCode::MALFORMED_PAYLOAD));
    }

    // An identifier of the wrong length, wherever it appears (D-090 row K1).
    if (request.transaction_id.length() != IDENTIFIER_BYTES) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 detail(DetailCode::INVALID_IDENTIFIER));
    }

    CommitObjectTransferResponse response;
    response.status.status = static_cast<uint32_t>(StatusCode::OK);
    bool activated = false;

    if (!object_staging_active_) {
        // Nothing staged. A commit naming the active object's SHA-256 and size is the repeat of
        // one that already succeeded, before or after its restart: OK, no restart. The bytes
        // are named, not the transaction, which a restart forgets.
        if (!objects_.activator->matches_active(request.sha256, request.encoded_size)) {
            return make_status_reply(type, request_id, StatusCode::NOT_FOUND,
                                     detail(DetailCode::NO_TRANSACTION));
        }
        response.object_type = accepted_object_type();
        response.active_sha256 = request.sha256;
        response.already_active = true;
    } else if (!object_transaction_id_.equals(request.transaction_id)) {
        return make_status_reply(type, request_id, StatusCode::NOT_FOUND,
                                 detail(DetailCode::TRANSACTION_MISMATCH));
    } else if (request.encoded_size != object_manifest_.encoded_size) {
        // Before completeness (D-090): another size is wrong whatever was transferred, and
        // INCOMPLETE_BUNDLE would send the Console to resume a transfer that may be complete.
        // Refused before the staged bytes are examined: staging is kept (D-085).
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 detail(DetailCode::DECLARED_SIZE_MISMATCH));
    } else if (static_cast<uint64_t>(object_next_offset_) != object_manifest_.encoded_size) {
        // Kept, as above.
        return make_status_reply(type, request_id, StatusCode::WRONG_STATE,
                                 detail(DetailCode::INCOMPLETE_BUNDLE));
    } else if (!request.sha256.equals(object_manifest_.sha256)) {
        // A wrong request, not a wrong transfer: kept (D-085).
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 detail(DetailCode::DIGEST_MISMATCH));
    } else if (digest_ == nullptr) {
        // Nothing can verify the bytes, so nothing judges them; the transfer stays staged.
        return make_refusal_reply(type, request_id, StatusCode::INTERNAL_ERROR, 0,
                                  "DIGEST_UNAVAILABLE");
    } else {
        const StagedDigest staged = check_staged_object_digest(
            object_manifest_.sha256, static_cast<std::size_t>(object_next_offset_));
        if (staged == StagedDigest::READ_FAILED) {
            // The staging read failed, so the bytes were not examined: nothing says they are
            // wrong, and the transfer stays staged for a later commit or a resume (D-085). A
            // storage fault is INTERNAL_ERROR / NONE (D-090), named as a chunk's failed read is.
            return make_refusal_reply(type, request_id, StatusCode::INTERNAL_ERROR, 0,
                                      "STAGING_READ_FAILED");
        }
        if (staged == StagedDigest::MISMATCH) {
            // The staged bytes are not what the manifest declared. Worth nothing: dropped
            // (D-085).
            drop_object_staging();
            return make_refusal_reply(type, request_id, StatusCode::INTEGRITY_FAILED,
                                      detail(DetailCode::DIGEST_MISMATCH),
                                      "STAGED_BYTES_MISMATCH");
        }

        // Exactly the manifest's bytes. Whether they are an acceptable object, and keeping them,
        // is the activator's; it leaves the active object alone unless it activates.
        const ObjectActivationResult activation = objects_.activator->activate(
            *objects_.staging, static_cast<std::size_t>(object_next_offset_), object_manifest_);

        // D-085. The transaction is over when the bytes were judged: refused bytes do not become
        // acceptable on a retry, accepted ones are kept, and after a store failure only the
        // reconnect's GetObjectStatus can say what runs. An activator refusal made before it
        // examined the bytes - the device cannot take an object right now - keeps them, so the
        // same transfer commits once the device can. The activator says which; the detail code
        // does not decide it.
        const ObjectManifest committed = object_manifest_;
        if (activation.activated || activation.already_active || activation.bytes_examined) {
            drop_object_staging();
        }
        if (activation.already_active) {
            // The staged bytes are the active object: no slot written, no restart.
            response.object_type = committed.object_type;
            response.active_sha256 = committed.sha256;
            response.already_active = true;
        } else if (!activation.activated) {
            return make_refusal_reply(type, request_id, activation.status,
                                      activation.detail_code, activation.reason);
        } else {
            response.object_type = committed.object_type;
            response.active_sha256 = committed.sha256;
            // The device restarts once this answer is queued, which is how it starts using
            // what it just activated (sequence step 6).
            response.reboot_required = true;
            activated = true;
        }
    }

    uint8_t payload[MAX_OBJECT_RESPONSE_ENCODED] = {};
    std::size_t payload_length = 0;
    if (!encode_commit_object_transfer_response(response, payload, sizeof(payload),
                                                payload_length)) {
        return make_status_reply(type, request_id, StatusCode::INTERNAL_ERROR, 0);
    }
    Reply reply = make_reply(type, request_id, payload, payload_length);
    reply.status = static_cast<uint32_t>(StatusCode::OK);
    reply.configuration_activated = activated;
    reply.object_activated = activated;
    return reply;
}

// --- AbortObjectTransfer ----------------------------------------------------------------------

Dispatcher::Reply Dispatcher::handle_abort_object(const ValidationResult& validation) {
    const uint16_t type = static_cast<uint16_t>(MessageType::ABORT_OBJECT_TRANSFER);
    const uint32_t request_id = validation.header.request_id;

    AbortObjectTransferRequest request;
    if (!decode_abort_object_transfer_request(validation.payload, validation.payload_length,
                                              request)) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 detail(DetailCode::MALFORMED_PAYLOAD));
    }

    // An identifier of the wrong length, wherever it appears (D-090).
    if (request.transaction_id.length() != IDENTIFIER_BYTES) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 detail(DetailCode::INVALID_IDENTIFIER));
    }

    // Otherwise OK. It erases only the transaction it names, and never touches the active
    // object.
    AbortObjectTransferResponse response;
    response.status.status = static_cast<uint32_t>(StatusCode::OK);
    if (object_staging_active_ && object_transaction_id_.equals(request.transaction_id)) {
        drop_object_staging();
        if (object_staging_fault_) {
            return make_refusal_reply(type, request_id, StatusCode::INTERNAL_ERROR, 0,
                                      "STAGING_CLEAR_FAILED");
        }
        response.staging_cleared = true;
    }

    uint8_t payload[MAX_OBJECT_RESPONSE_ENCODED] = {};
    std::size_t payload_length = 0;
    if (!encode_abort_object_transfer_response(response, payload, sizeof(payload),
                                               payload_length)) {
        return make_status_reply(type, request_id, StatusCode::INTERNAL_ERROR, 0);
    }
    Reply reply = make_reply(type, request_id, payload, payload_length);
    reply.status = static_cast<uint32_t>(StatusCode::OK);
    return reply;
}

// --- GetObjectStatus --------------------------------------------------------------------------

Dispatcher::Reply Dispatcher::handle_object_status(const ValidationResult& validation) {
    const uint16_t type = static_cast<uint16_t>(MessageType::GET_OBJECT_STATUS);
    const uint32_t request_id = validation.header.request_id;

    GetObjectStatusRequest request;
    if (!decode_get_object_status_request(validation.payload, validation.payload_length,
                                          request)) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 detail(DetailCode::MALFORMED_PAYLOAD));
    }
    // A type the device does not accept is refused as BeginObjectTransfer's check 4.
    if (!objects_.status->accepts(request.object_type)) {
        return make_status_reply(type, request_id, StatusCode::UNSUPPORTED,
                                 detail(DetailCode::OBJECT_TYPE_UNSUPPORTED));
    }

    ObjectStatus status;
    objects_.status->object_status(request.object_type, status);

    GetObjectStatusResponse response;
    response.status.status = static_cast<uint32_t>(StatusCode::OK);
    response.object_type = request.object_type;
    response.supported_format_count = status.supported_format_count < MAX_SUPPORTED_OBJECT_FORMATS
                                          ? status.supported_format_count
                                          : MAX_SUPPORTED_OBJECT_FORMATS;
    for (std::size_t index = 0; index < response.supported_format_count; ++index) {
        response.supported_formats[index] = status.supported_formats[index];
    }
    response.max_encoded_bytes = status.max_encoded_bytes;
    response.active = status.active;
    response.previous = status.previous;
    response.boot_outcome = status.boot_outcome;
    response.boot_detail = status.boot_detail;
    response.has_display = status.has_display;
    response.display_profile = status.display_profile;
    response.dictionary_current = status.dictionary_current;
    response.built_in_layout = status.built_in_layout;
    response.display_support = status.display_support;
    // A staged transaction is never in use; this names it so the Console can resume or abort.
    if (object_staging_active_ && object_manifest_.object_type == request.object_type) {
        response.pending_transaction_id = object_transaction_id_;
    }

    uint8_t payload[MAX_GET_OBJECT_STATUS_RESPONSE_ENCODED] = {};
    std::size_t payload_length = 0;
    if (!encode_get_object_status_response(response, payload, sizeof(payload), payload_length)) {
        return make_status_reply(type, request_id, StatusCode::INTERNAL_ERROR, 0);
    }
    Reply reply = make_reply(type, request_id, payload, payload_length);
    reply.status = static_cast<uint32_t>(StatusCode::OK);
    return reply;
}

// --- IdentifyGauge ----------------------------------------------------------------------------

Dispatcher::Reply Dispatcher::handle_identify(const ValidationResult& validation) {
    const uint16_t type = static_cast<uint16_t>(MessageType::IDENTIFY_GAUGE);
    const uint32_t request_id = validation.header.request_id;

    IdentifyGaugeRequest request;
    if (!decode_identify_gauge_request(validation.payload, validation.payload_length, request)) {
        return make_status_reply(type, request_id, StatusCode::INVALID_ARGUMENT,
                                 detail(DetailCode::MALFORMED_PAYLOAD));
    }
    // Clamped, never refused: at most 30 seconds, and 0 ends the pattern.
    const uint32_t duration_ms = request.duration_ms < MAX_IDENTIFY_DURATION_MS
                                     ? request.duration_ms
                                     : MAX_IDENTIFY_DURATION_MS;
    if (!objects_.identify->identify(duration_ms)) {
        return make_status_reply(type, request_id, StatusCode::WRONG_STATE,
                                 detail(DetailCode::DISPLAY_UNAVAILABLE));
    }

    IdentifyGaugeResponse response;
    response.status.status = static_cast<uint32_t>(StatusCode::OK);
    response.duration_ms = duration_ms;

    uint8_t payload[MAX_OBJECT_RESPONSE_ENCODED] = {};
    std::size_t payload_length = 0;
    if (!encode_identify_gauge_response(response, payload, sizeof(payload), payload_length)) {
        return make_status_reply(type, request_id, StatusCode::INTERNAL_ERROR, 0);
    }
    Reply reply = make_reply(type, request_id, payload, payload_length);
    reply.status = static_cast<uint32_t>(StatusCode::OK);
    return reply;
}

}  // namespace usb_protocol
}  // namespace obduck
