#include "obduck/wire/frame.hpp"

#include "obduck/wire/nonce.hpp"

namespace obduck {
namespace wire {

const char* protect_status_name(ProtectStatus status) {
    switch (status) {
        case ProtectStatus::OK:
            return "OK";
        case ProtectStatus::PLAINTEXT_TOO_LARGE:
            return "PLAINTEXT_TOO_LARGE";
        case ProtectStatus::OUTPUT_TOO_SMALL:
            return "OUTPUT_TOO_SMALL";
        case ProtectStatus::INVALID_ARGUMENT:
            return "INVALID_ARGUMENT";
        case ProtectStatus::CRYPTO_FAILED:
            return "CRYPTO_FAILED";
    }
    return "UNKNOWN";
}

const char* open_status_name(OpenStatus status) {
    switch (status) {
        case OpenStatus::OK:
            return "OK";
        case OpenStatus::TOO_SHORT:
            return "TOO_SHORT";
        case OpenStatus::NOT_OURS:
            return "NOT_OURS";
        case OpenStatus::INCOMPATIBLE_MAJOR:
            return "INCOMPATIBLE_MAJOR";
        case OpenStatus::FRAME_TOO_LARGE:
            return "FRAME_TOO_LARGE";
        case OpenStatus::OUTPUT_TOO_SMALL:
            return "OUTPUT_TOO_SMALL";
        case OpenStatus::INVALID_ARGUMENT:
            return "INVALID_ARGUMENT";
        case OpenStatus::AUTH_FAILED:
            return "AUTH_FAILED";
    }
    return "UNKNOWN";
}

ProtectStatus protect_frame(const crypto::AeadKey& key, const NetHeader& header,
                            const uint8_t* plaintext, std::size_t plaintext_length,
                            uint8_t* frame_out, std::size_t frame_capacity,
                            std::size_t& frame_length_out) {
    frame_length_out = 0;

    if (frame_out == nullptr) {
        return ProtectStatus::INVALID_ARGUMENT;
    }
    if (plaintext_length > 0 && plaintext == nullptr) {
        return ProtectStatus::INVALID_ARGUMENT;
    }
    if (plaintext_length > MAX_PLAINTEXT_BYTES) {
        return ProtectStatus::PLAINTEXT_TOO_LARGE;
    }

    const std::size_t frame_length =
        NET_HEADER_BYTES + plaintext_length + crypto::AEAD_TAG_BYTES;
    if (frame_capacity < frame_length) {
        return ProtectStatus::OUTPUT_TOO_SMALL;
    }

    // The header is written first and then used, unchanged, as the AEAD associated data.
    // Building the AAD from the serialized bytes rather than from the struct means a
    // receiver authenticates exactly what it read off the wire.
    serialize_net_header(header, frame_out);

    crypto::AeadNonce nonce = {};
    build_nonce(header, nonce);

    uint8_t* ciphertext = frame_out + NET_HEADER_BYTES;
    uint8_t* tag = ciphertext + plaintext_length;

    if (!crypto::aead_seal(key, nonce, frame_out, NET_HEADER_BYTES, plaintext, plaintext_length,
                           ciphertext, tag)) {
        crypto::secure_zero(nonce.data(), nonce.size());
        return ProtectStatus::CRYPTO_FAILED;
    }

    crypto::secure_zero(nonce.data(), nonce.size());
    frame_length_out = frame_length;
    return ProtectStatus::OK;
}

OpenStatus open_frame(const crypto::AeadKey& key, const uint8_t* frame, std::size_t frame_length,
                      NetHeader& header_out, uint8_t* plaintext_out,
                      std::size_t plaintext_capacity, std::size_t& plaintext_length_out) {
    header_out = NetHeader();
    plaintext_length_out = 0;

    // 1. The version gate, before anything else. parse_net_header() reads bytes 0-2 and
    //    returns without touching the rest unless magic and major both match.
    const HeaderStatus header_status = parse_net_header(frame, frame_length, header_out);
    switch (header_status) {
        case HeaderStatus::TOO_SHORT:
            return OpenStatus::TOO_SHORT;
        case HeaderStatus::NOT_OURS:
            return OpenStatus::NOT_OURS;
        case HeaderStatus::INCOMPATIBLE_MAJOR:
            return OpenStatus::INCOMPATIBLE_MAJOR;
        case HeaderStatus::OK:
            break;
    }

    // 2. Bounds. An oversized buffer cannot be one of ours: no link in this system carries
    //    more than MAX_FRAME_BYTES, so accepting a larger one would only ever process
    //    something a caller made up.
    if (frame_length > MAX_FRAME_BYTES) {
        return OpenStatus::FRAME_TOO_LARGE;
    }
    if (frame_length < MIN_FRAME_BYTES) {
        return OpenStatus::TOO_SHORT;
    }

    const std::size_t ciphertext_length =
        frame_length - NET_HEADER_BYTES - crypto::AEAD_TAG_BYTES;
    if (ciphertext_length > 0 && plaintext_out == nullptr) {
        return OpenStatus::INVALID_ARGUMENT;
    }
    if (plaintext_capacity < ciphertext_length) {
        return OpenStatus::OUTPUT_TOO_SMALL;
    }

    // 3. Authenticate. The AAD is the 12 header bytes exactly as received, so any change to
    //    dst, src, plane, epoch or counter fails the tag.
    crypto::AeadNonce nonce = {};
    build_nonce(header_out, nonce);

    const uint8_t* ciphertext = frame + NET_HEADER_BYTES;
    const uint8_t* tag = ciphertext + ciphertext_length;

    const bool authenticated = crypto::aead_open(key, nonce, frame, NET_HEADER_BYTES, ciphertext,
                                                 ciphertext_length, tag, plaintext_out);
    crypto::secure_zero(nonce.data(), nonce.size());

    if (!authenticated) {
        return OpenStatus::AUTH_FAILED;
    }

    plaintext_length_out = ciphertext_length;
    return OpenStatus::OK;
}

}  // namespace wire
}  // namespace obduck
