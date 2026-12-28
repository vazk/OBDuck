#pragma once

// The object transfer's payload messages from schema/usb.proto (D-094, types 0x0060 to 0x0065)
// and IdentifyGauge's (0x0023), typed as messages.hpp types the G2 messages: every field fixed
// size, nothing allocated, and a bounded field over its bound a decode failure, never a
// truncation.
//
// They are a header of their own because they carry the typed ObjectManifest from
// object_service.hpp, which itself includes messages.hpp. The codec underneath is nanopb, as
// for every other payload; object_messages.cpp converts. The wire bytes in
// schema/testvectors/usb_object_exchanges_v1.json come from protoc, and usb_messages_test
// re-encodes every one of them.

#include "obduck/usb_protocol/messages.hpp"
#include "obduck/usb_protocol/object_service.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace usb_protocol {

struct BeginObjectTransferRequest {
    TransactionId transaction_id;
    bool has_manifest = false;
    ObjectManifest manifest;
};

struct BeginObjectTransferResponse {
    ResponseStatus status;
    TransactionId transaction_id;
    uint32_t next_offset = 0;
    uint32_t max_chunk_bytes = 0;
    bool resumed = false;
};

struct WriteObjectChunkRequest {
    TransactionId transaction_id;
    uint32_t offset = 0;
    ChunkData data;
};

struct WriteObjectChunkResponse {
    ResponseStatus status;
    uint32_t next_offset = 0;
    bool duplicate_accepted = false;
};

struct GetObjectTransferStatusRequest {
};

struct GetObjectTransferStatusResponse {
    ResponseStatus status;
    bool transaction_active = false;
    TransactionId transaction_id;
    uint32_t object_type = OBJECT_TYPE_UNSPECIFIED;
    Sha256 manifest_sha256;
    uint32_t next_offset = 0;
    uint64_t declared_size = 0;
};

struct CommitObjectTransferRequest {
    TransactionId transaction_id;
    Sha256 sha256;
    uint64_t encoded_size = 0;
};

struct CommitObjectTransferResponse {
    ResponseStatus status;
    uint32_t object_type = OBJECT_TYPE_UNSPECIFIED;
    Sha256 active_sha256;
    bool reboot_required = false;
    bool already_active = false;
};

struct AbortObjectTransferRequest {
    TransactionId transaction_id;
};

struct AbortObjectTransferResponse {
    ResponseStatus status;
    bool staging_cleared = false;
};

struct GetObjectStatusRequest {
    uint32_t object_type = OBJECT_TYPE_UNSPECIFIED;
};

// `active` and `previous` are absent unless `present`; `display` is absent unless
// `has_display`. The remaining fields are ObjectStatus's, plus the staged transaction.
struct GetObjectStatusResponse {
    ResponseStatus status;
    uint32_t object_type = OBJECT_TYPE_UNSPECIFIED;
    uint32_t supported_formats[MAX_SUPPORTED_OBJECT_FORMATS] = {};
    std::size_t supported_format_count = 0;
    uint32_t max_encoded_bytes = 0;
    StoredObjectStatus active;
    StoredObjectStatus previous;
    uint32_t boot_outcome = OBJECT_BOOT_OUTCOME_UNSPECIFIED;
    BootDetail boot_detail;
    bool has_display = false;
    uint32_t display_profile = DISPLAY_PROFILE_UNSPECIFIED;
    bool dictionary_current = false;
    bool built_in_layout = false;
    DisplaySupport display_support;
    TransactionId pending_transaction_id;
};

struct IdentifyGaugeRequest {
    uint32_t duration_ms = 0;
};

struct IdentifyGaugeResponse {
    ResponseStatus status;
    uint32_t duration_ms = 0;
};

// Encoded-size budgets, each at least nanopb's bound for the messages it covers (checked in
// object_messages.cpp). The largest request is a chunk at 1,051 bytes; the largest response,
// GetObjectStatusResponse, is 472 with its display lists full and is never cached. Every cached
// response (Begin, Write, Commit, Abort) fits the dispatcher's 256-byte cache record with its
// header and framing.
constexpr std::size_t MAX_OBJECT_REQUEST_ENCODED = MAX_OBJECT_CHUNK_BYTES + 64;
constexpr std::size_t MAX_OBJECT_RESPONSE_ENCODED = 192;
constexpr std::size_t MAX_GET_OBJECT_STATUS_RESPONSE_ENCODED = 512;
// obduck.ctl.ObjectManifest at its bounds.
constexpr std::size_t MAX_OBJECT_MANIFEST_ENCODED = 150;

// --- encode ----------------------------------------------------------------
//
// As in messages.hpp: false when the message does not fit or a field is inconsistent, proto3
// defaults are not emitted, submessages are emitted whenever present, and the output is
// byte-identical to `protoc --encode`.

// obduck.ctl.ObjectManifest on its own: what object_store persists in its staging record, so
// the record holds the manifest in the one encoding both endpoints already agree on.
bool encode_object_manifest(const ObjectManifest& message, uint8_t* out, std::size_t capacity,
                            std::size_t& length_out);

bool encode_begin_object_transfer_request(const BeginObjectTransferRequest& message,
                                          uint8_t* out, std::size_t capacity,
                                          std::size_t& length_out);
bool encode_begin_object_transfer_response(const BeginObjectTransferResponse& message,
                                           uint8_t* out, std::size_t capacity,
                                           std::size_t& length_out);
bool encode_write_object_chunk_request(const WriteObjectChunkRequest& message, uint8_t* out,
                                       std::size_t capacity, std::size_t& length_out);
bool encode_write_object_chunk_response(const WriteObjectChunkResponse& message, uint8_t* out,
                                        std::size_t capacity, std::size_t& length_out);
bool encode_get_object_transfer_status_request(const GetObjectTransferStatusRequest& message,
                                               uint8_t* out, std::size_t capacity,
                                               std::size_t& length_out);
bool encode_get_object_transfer_status_response(const GetObjectTransferStatusResponse& message,
                                                uint8_t* out, std::size_t capacity,
                                                std::size_t& length_out);
bool encode_commit_object_transfer_request(const CommitObjectTransferRequest& message,
                                           uint8_t* out, std::size_t capacity,
                                           std::size_t& length_out);
bool encode_commit_object_transfer_response(const CommitObjectTransferResponse& message,
                                            uint8_t* out, std::size_t capacity,
                                            std::size_t& length_out);
bool encode_abort_object_transfer_request(const AbortObjectTransferRequest& message,
                                          uint8_t* out, std::size_t capacity,
                                          std::size_t& length_out);
bool encode_abort_object_transfer_response(const AbortObjectTransferResponse& message,
                                           uint8_t* out, std::size_t capacity,
                                           std::size_t& length_out);
bool encode_get_object_status_request(const GetObjectStatusRequest& message, uint8_t* out,
                                      std::size_t capacity, std::size_t& length_out);
// Fails when supported_format_count exceeds MAX_SUPPORTED_OBJECT_FORMATS.
bool encode_get_object_status_response(const GetObjectStatusResponse& message, uint8_t* out,
                                       std::size_t capacity, std::size_t& length_out);
bool encode_identify_gauge_request(const IdentifyGaugeRequest& message, uint8_t* out,
                                   std::size_t capacity, std::size_t& length_out);
bool encode_identify_gauge_response(const IdentifyGaugeResponse& message, uint8_t* out,
                                    std::size_t capacity, std::size_t& length_out);

// --- decode ----------------------------------------------------------------
//
// As in messages.hpp: false on any malformed input or a bound exceeded, unknown fields
// skipped. An enum number this build does not name decodes as that number; the dispatcher
// refuses it as a type or format it does not accept.

bool decode_object_manifest(const uint8_t* data, std::size_t length, ObjectManifest& message_out);

bool decode_begin_object_transfer_request(const uint8_t* data, std::size_t length,
                                          BeginObjectTransferRequest& message_out);
bool decode_begin_object_transfer_response(const uint8_t* data, std::size_t length,
                                           BeginObjectTransferResponse& message_out);
bool decode_write_object_chunk_request(const uint8_t* data, std::size_t length,
                                       WriteObjectChunkRequest& message_out);
bool decode_write_object_chunk_response(const uint8_t* data, std::size_t length,
                                        WriteObjectChunkResponse& message_out);
bool decode_get_object_transfer_status_request(const uint8_t* data, std::size_t length,
                                               GetObjectTransferStatusRequest& message_out);
bool decode_get_object_transfer_status_response(const uint8_t* data, std::size_t length,
                                                GetObjectTransferStatusResponse& message_out);
bool decode_commit_object_transfer_request(const uint8_t* data, std::size_t length,
                                           CommitObjectTransferRequest& message_out);
bool decode_commit_object_transfer_response(const uint8_t* data, std::size_t length,
                                            CommitObjectTransferResponse& message_out);
bool decode_abort_object_transfer_request(const uint8_t* data, std::size_t length,
                                          AbortObjectTransferRequest& message_out);
bool decode_abort_object_transfer_response(const uint8_t* data, std::size_t length,
                                           AbortObjectTransferResponse& message_out);
bool decode_get_object_status_request(const uint8_t* data, std::size_t length,
                                      GetObjectStatusRequest& message_out);
bool decode_get_object_status_response(const uint8_t* data, std::size_t length,
                                       GetObjectStatusResponse& message_out);
bool decode_identify_gauge_request(const uint8_t* data, std::size_t length,
                                   IdentifyGaugeRequest& message_out);
bool decode_identify_gauge_response(const uint8_t* data, std::size_t length,
                                    IdentifyGaugeResponse& message_out);

}  // namespace usb_protocol
}  // namespace obduck
