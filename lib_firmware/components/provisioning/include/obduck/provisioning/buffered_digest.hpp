#pragma once

// SHA-256 for the dispatcher's whole-object digest. The dispatcher feeds it the staged bytes
// in 64-byte blocks, and crypto::sha256 is one-shot, so this holds them in the caller's buffer
// and hashes once at the end. Fine for a bundle of a few kilobytes on a device; not a
// general-purpose incremental hash.
//
// A stream larger than the buffer can never equal the manifest's digest, so overflow fails
// closed by producing a digest nothing can match: never a silent truncation that happens to
// verify.

#include "obduck/usb_protocol/dispatcher.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace provisioning {

class BufferedSha256Digest : public usb_protocol::Digest {
public:
    BufferedSha256Digest(uint8_t* buffer, std::size_t buffer_bytes);
    void reset() override;
    void update(const uint8_t* data, std::size_t length) override;
    void finish(uint8_t* out_32) override;

private:
    uint8_t* buffer_;
    std::size_t capacity_;
    std::size_t length_ = 0;
    bool overflowed_ = false;
};

}  // namespace provisioning
}  // namespace obduck
