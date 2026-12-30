#pragma once

// The one-use challenges a roster or management request binds (docs/14-wire-format.md section
// "V1 end-to-end envelopes - frozen", Challenges; D-097):
//
//   * A target holds at most 4 outstanding challenges, in RAM only; a fifth evicts the oldest.
//   * Each lives 60 s on the target's uptime clock: one is good while uptime <= its expiry.
//   * A target issues at most 4 in any second and drops further challenge requests.
//   * Every boot clears the table. A challenge names the boot that issued it, so a request
//     captured before a reboot finds nothing.
//
// redeem() is a request's first three checks after its envelope opens, in order, as the Hub's
// roster and a Gauge's management requests share them:
//
//   1. challenge_id is outstanding              WRONG_STATE  CHALLENGE_UNKNOWN
//      From here the challenge is consumed, whatever the outcome.
//   2. boot_nonce is the target's current one   WRONG_STATE  NONE
//   3. uptime is at most the challenge's expiry WRONG_STATE  CHALLENGE_EXPIRED
//
// Challenge IDs come from a RandomSource of their own, the device's CSPRNG, so a test can draw
// them in the order its vector file fixes. A failed draw issues nothing.
//
// No allocation.

#include "obduck/e2e_envelope/envelope.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace obduck {
namespace e2e_envelope {

constexpr std::size_t CHALLENGE_ID_BYTES = 16;
constexpr std::size_t BOOT_NONCE_BYTES = 16;
constexpr std::size_t MAX_OUTSTANDING_CHALLENGES = 4;
constexpr std::size_t CHALLENGES_PER_SECOND = 4;
constexpr uint64_t CHALLENGE_RATE_WINDOW_US = 1000000;
constexpr uint64_t CHALLENGE_LIFETIME_US = 60000000;

using ChallengeId = std::array<uint8_t, CHALLENGE_ID_BYTES>;
using BootNonce = std::array<uint8_t, BOOT_NONCE_BYTES>;

enum class IssueResult : uint8_t {
    ISSUED = 0,
    // A fifth request within one second: dropped, answered with nothing.
    RATE_LIMITED = 1,
    // The random source failed: nothing is issued or sent.
    RANDOM_FAILED = 2
};

class ChallengeTable {
public:
    explicit ChallengeTable(RandomSource& random) : random_(random) {
    }

    ChallengeTable(const ChallengeTable& other) = delete;
    ChallengeTable& operator=(const ChallengeTable& other) = delete;

    // A new boot: no challenge and no issue time survives.
    void clear();

    // Issues one challenge at uptime `now_us`, evicting the oldest when four are outstanding.
    IssueResult issue(uint64_t now_us, ChallengeId& id_out, uint64_t& expires_uptime_us_out);

    // The three checks above, consuming the challenge from the first that passes. OK when the
    // request may go on.
    Outcome redeem(const uint8_t* challenge_id, std::size_t challenge_id_length,
                   const uint8_t* boot_nonce, std::size_t boot_nonce_length,
                   const BootNonce& current_boot_nonce, uint64_t now_us);

    std::size_t outstanding() const;

private:
    struct Slot {
        bool used = false;
        ChallengeId id = {};
        uint64_t expires_uptime_us = 0;
        uint64_t sequence = 0;
    };

    bool consume(const uint8_t* challenge_id, std::size_t length, uint64_t& expires_uptime_us_out);

    RandomSource& random_;
    Slot slots_[MAX_OUTSTANDING_CHALLENGES];
    uint64_t next_sequence_ = 1;
    // The uptimes of the last CHALLENGES_PER_SECOND issues, oldest overwritten first.
    uint64_t issued_at_[CHALLENGES_PER_SECOND] = {};
    std::size_t issued_count_ = 0;
    std::size_t next_issue_slot_ = 0;
};

}  // namespace e2e_envelope
}  // namespace obduck
