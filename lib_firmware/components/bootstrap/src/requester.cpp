#include "obduck/bootstrap/requester.hpp"

#include "obduck/srp6a/srp_server.hpp"

#include "obduck/crypto/crypto.hpp"

namespace obduck {
namespace bootstrap {

const char* discovery_verdict_name(DiscoveryVerdict verdict) {
    switch (verdict) {
        case DiscoveryVerdict::ACCEPT:
            return "ACCEPT";
        case DiscoveryVerdict::INCOMPATIBLE_MAJOR:
            return "INCOMPATIBLE_MAJOR";
        case DiscoveryVerdict::MALFORMED:
            return "MALFORMED";
    }
    return "?";
}

DiscoveryVerdict check_discovery(const uint8_t* frame, std::size_t length, Discovery& discovery_out) {
    FrameHeader header;
    if (parse_frame(frame, length, header) != FrameError::NONE ||
        header.kind != static_cast<uint8_t>(Kind::DISCOVERY) || header.frag_total != 1) {
        return DiscoveryVerdict::MALFORMED;
    }
    // The major's offset and meaning are frozen forever, so it is read before the body, whose
    // layout a later major may change.
    if (header.major != MAJOR) {
        return DiscoveryVerdict::INCOMPATIBLE_MAJOR;
    }
    if (!parse_discovery(frame + HEADER_BYTES, length - HEADER_BYTES, discovery_out)) {
        return DiscoveryVerdict::MALFORMED;
    }
    return DiscoveryVerdict::ACCEPT;
}

bool challenge_acceptable(const uint8_t* message, std::size_t length) {
    if (message == nullptr || length < PAKE_CHALLENGE_BYTES) {
        return false;
    }
    return srp6a::public_value_in_group(message + SALT_BYTES, GROUP_BYTES);
}

bool accept_confirm(const RequesterAttempt& attempt, const uint8_t* message, std::size_t length,
                    SessionKeys& keys_out) {
    if (message == nullptr || length < PROOF_BYTES || attempt.a == nullptr || attempt.m1 == nullptr ||
        attempt.srp_key == nullptr || attempt.salt == nullptr || attempt.b == nullptr) {
        return false;
    }
    uint8_t expected[PROOF_BYTES] = {};
    if (!srp6a::compute_m2(attempt.a, attempt.m1, attempt.srp_key, expected)) {
        return false;
    }
    const bool verified = crypto::constant_time_equal(expected, message, PROOF_BYTES);
    if (!verified) {
        crypto::secure_zero(expected, sizeof(expected));
        return false;
    }

    Transcript transcript;
    transcript.session_id = attempt.session_id;
    transcript.suite = SUITE_SRP6A_3072_SHA512;
    transcript.salt = attempt.salt;
    transcript.a = attempt.a;
    transcript.b = attempt.b;
    transcript.m1 = attempt.m1;
    transcript.m2 = expected;
    crypto::Sha256Digest th;
    transcript_hash(transcript, th);
    SessionKeys keys;
    const bool keyed = derive_session_keys(th, attempt.srp_key, keys, nullptr);
    crypto::secure_zero(expected, sizeof(expected));
    if (keyed) {
        keys_out = keys;
    }
    keys.wipe();
    return keyed;
}

bool response_for_outstanding(uint16_t outstanding_seq, const uint8_t* frame, std::size_t length) {
    FrameHeader header;
    return parse_frame(frame, length, header) == FrameError::NONE && header.seq == outstanding_seq;
}

}  // namespace bootstrap
}  // namespace obduck
