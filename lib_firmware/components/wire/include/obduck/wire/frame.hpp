#pragma once

// Protecting and opening one radio frame.
//
// Normative: docs/14-wire-format.md section "Frame anatomy".
//
//   +---------------------+------------------------------+-----------+
//   | NetHeader  12 B     | ciphertext                   | tag 16 B  |
//   | cleartext, = AAD    | plane header + payload       | Poly1305  |
//   +---------------------+------------------------------+-----------+
//
// The NetHeader is fully covered as AEAD associated data, so it is authenticated but not
// encrypted, and everything after it is encrypted. The nonce comes from the header's own
// (src, epoch, counter), so a receiver never has to be told the nonce.
//
// Nothing here allocates. Buffers belong to the caller, which is what lets an RT frame be
// built in a static buffer owned by the publisher.

#include "obduck/crypto/crypto.hpp"
#include "obduck/link/link.hpp"
#include "obduck/wire/net_header.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace wire {

// The link's cap is the frame's cap. link::LINK_MAX_PAYLOAD_BYTES is 250 because that is
// ESP-NOW v1's limit, and it is the tightest link in the system.
constexpr std::size_t MAX_FRAME_BYTES = link::LINK_MAX_PAYLOAD_BYTES;

// 250 - 12 header - 16 tag = 222 bytes of plaintext.
constexpr std::size_t MAX_PLAINTEXT_BYTES =
    MAX_FRAME_BYTES - NET_HEADER_BYTES - crypto::AEAD_TAG_BYTES;

// The shortest frame that can possibly be valid: header plus tag, with no plaintext.
constexpr std::size_t MIN_FRAME_BYTES = NET_HEADER_BYTES + crypto::AEAD_TAG_BYTES;

enum class ProtectStatus : uint8_t {
    OK = 0,
    PLAINTEXT_TOO_LARGE = 1,
    OUTPUT_TOO_SMALL = 2,
    INVALID_ARGUMENT = 3,
    CRYPTO_FAILED = 4
};

const char* protect_status_name(ProtectStatus status);

enum class OpenStatus : uint8_t {
    OK = 0,
    // Fewer than three bytes, or fewer than MIN_FRAME_BYTES once the gate passed.
    TOO_SHORT = 1,
    // magic wrong. Drop silently.
    NOT_OURS = 2,
    // magic right, major differs. Refuse and report; nothing after byte 2 was read.
    INCOMPATIBLE_MAJOR = 3,
    // Longer than any link in this system can carry, so it cannot be one of ours.
    FRAME_TOO_LARGE = 4,
    OUTPUT_TOO_SMALL = 5,
    INVALID_ARGUMENT = 6,
    // The Poly1305 tag did not verify. Covers a wrong key, a foreign project, a tampered
    // header and a tampered body alike - the receiver cannot tell them apart, and must not
    // act on any of them.
    AUTH_FAILED = 7
};

const char* open_status_name(OpenStatus status);

// Serializes the header, encrypts the plaintext under the header-derived nonce with the
// header as AAD, and appends the tag.
//
// `frame_out` receives NET_HEADER_BYTES + plaintext_length + AEAD_TAG_BYTES bytes.
ProtectStatus protect_frame(const crypto::AeadKey& key, const NetHeader& header,
                            const uint8_t* plaintext, std::size_t plaintext_length,
                            uint8_t* frame_out, std::size_t frame_capacity,
                            std::size_t& frame_length_out);

// The receive path, in the order docs/14-wire-format.md requires:
//
//   1. version gate on bytes 0-2, before anything else;
//   2. bounds;
//   3. parse the rest of the header;
//   4. authenticate.
//
// `header_out` is filled once the header parses, so a caller can log which peer failed
// authentication. `plaintext_out` is written only when the tag verifies.
OpenStatus open_frame(const crypto::AeadKey& key, const uint8_t* frame, std::size_t frame_length,
                      NetHeader& header_out, uint8_t* plaintext_out,
                      std::size_t plaintext_capacity, std::size_t& plaintext_length_out);

}  // namespace wire
}  // namespace obduck
