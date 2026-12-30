#pragma once

// The requester's refusals in the V1 provisioning bootstrap: the rules docs/14 gives the
// Console, the PAKE client and the only requester (D-096).
//
// The product requester is the Console's TypeScript. These are the same rules in C++, for the
// host tests and test equipment that play the Console against device C, pinned by the same
// "requester" cases of vector class 12. The SRP6a client math (a, A, x, S, K, M1) is not here:
// it is the Console's, and the vectors give its values.
//
//   * DISCOVERY of a major other than 1: refuse to start ("incompatible device firmware"). A
//     higher minor is accepted, and bytes after the known fields are ignored.
//   * PAKE_CHALLENGE: abort on a B outside [1, N - 1].
//   * PAKE_CONFIRM: abort unless M2 equals H(A || M1 || K), compared in constant time, and
//     derive no key then.
//   * Responses: accept frames only for the outstanding seq.

#include "obduck/bootstrap/frame.hpp"
#include "obduck/bootstrap/record.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace bootstrap {

enum class DiscoveryVerdict : uint8_t {
    ACCEPT = 0,
    INCOMPATIBLE_MAJOR = 1,  // refuse to start: incompatible device firmware
    MALFORMED = 2            // not a single-fragment DISCOVERY with a readable body
};

const char* discovery_verdict_name(DiscoveryVerdict verdict);

// One DISCOVERY frame as received. `discovery_out` is filled on ACCEPT.
DiscoveryVerdict check_discovery(const uint8_t* frame, std::size_t length, Discovery& discovery_out);

// A complete PAKE_CHALLENGE message: salt (16) || B (384), B in [1, N - 1].
bool challenge_acceptable(const uint8_t* message, std::size_t length);

// What the requester holds when PAKE_CONFIRM arrives: its own A, M1 and K, and the rest of
// the transcript.
struct RequesterAttempt {
    SessionId session_id = {};
    const uint8_t* salt = nullptr;      // SALT_BYTES, from the challenge
    const uint8_t* a = nullptr;         // GROUP_BYTES
    const uint8_t* b = nullptr;         // GROUP_BYTES, as the challenge carried it
    const uint8_t* m1 = nullptr;        // PROOF_BYTES
    const uint8_t* srp_key = nullptr;   // SRP_KEY_BYTES, K
};

// A complete PAKE_CONFIRM message. True when its M2 verifies; only then are `keys_out`
// derived. On false `keys_out` is not written.
bool accept_confirm(const RequesterAttempt& attempt, const uint8_t* message, std::size_t length,
                    SessionKeys& keys_out);

// True when `frame` is a well-formed response fragment for `outstanding_seq`.
bool response_for_outstanding(uint16_t outstanding_seq, const uint8_t* frame, std::size_t length);

}  // namespace bootstrap
}  // namespace obduck
