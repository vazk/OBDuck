#include "obduck/provisioning/buffered_digest.hpp"

#include "obduck/crypto/crypto.hpp"

#include <cstring>

namespace obduck {
namespace provisioning {

BufferedSha256Digest::BufferedSha256Digest(uint8_t* buffer, std::size_t buffer_bytes)
    : buffer_(buffer), capacity_(buffer == nullptr ? 0 : buffer_bytes) {}

void BufferedSha256Digest::reset() {
    length_ = 0;
    overflowed_ = false;
}

void BufferedSha256Digest::update(const uint8_t* data, std::size_t length) {
    if (length > capacity_ - length_) {
        overflowed_ = true;
        return;
    }
    std::memcpy(buffer_ + length_, data, length);
    length_ = length_ + length;
}

void BufferedSha256Digest::finish(uint8_t* out_32) {
    if (overflowed_) {
        // No SHA-256 output is all zero in practice, so this can only be a mismatch.
        std::memset(out_32, 0, crypto::SHA256_DIGEST_BYTES);
        return;
    }
    crypto::Sha256Digest digest{};
    crypto::sha256(buffer_, length_, digest);
    std::memcpy(out_32, digest.data(), digest.size());
}

}  // namespace provisioning
}  // namespace obduck
