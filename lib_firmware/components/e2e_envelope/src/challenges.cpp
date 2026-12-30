#include "obduck/e2e_envelope/challenges.hpp"

#include "obduck/crypto/crypto.hpp"

namespace obduck {
namespace e2e_envelope {

void ChallengeTable::clear() {
    for (std::size_t index = 0; index < MAX_OUTSTANDING_CHALLENGES; index = index + 1) {
        crypto::secure_zero(slots_[index].id.data(), slots_[index].id.size());
        slots_[index] = Slot();
    }
    for (std::size_t index = 0; index < CHALLENGES_PER_SECOND; index = index + 1) {
        issued_at_[index] = 0;
    }
    issued_count_ = 0;
    next_issue_slot_ = 0;
    next_sequence_ = 1;
}

std::size_t ChallengeTable::outstanding() const {
    std::size_t count = 0;
    for (std::size_t index = 0; index < MAX_OUTSTANDING_CHALLENGES; index = index + 1) {
        if (slots_[index].used) {
            count = count + 1;
        }
    }
    return count;
}

IssueResult ChallengeTable::issue(uint64_t now_us, ChallengeId& id_out,
                                  uint64_t& expires_uptime_us_out) {
    // At most four in any one second. The table keeps the last four issue times; a fifth
    // request is dropped when all four fall inside the second before it.
    std::size_t recent = 0;
    for (std::size_t index = 0; index < issued_count_; index = index + 1) {
        if (now_us - issued_at_[index] < CHALLENGE_RATE_WINDOW_US) {
            recent = recent + 1;
        }
    }
    if (recent >= CHALLENGES_PER_SECOND) {
        return IssueResult::RATE_LIMITED;
    }

    ChallengeId id = {};
    if (!random_.fill(id.data(), id.size())) {
        return IssueResult::RANDOM_FAILED;
    }

    issued_at_[next_issue_slot_] = now_us;
    next_issue_slot_ = (next_issue_slot_ + 1) % CHALLENGES_PER_SECOND;
    if (issued_count_ < CHALLENGES_PER_SECOND) {
        issued_count_ = issued_count_ + 1;
    }

    // A free slot, or else the oldest outstanding challenge, which a fifth evicts.
    std::size_t chosen = 0;
    bool found_free = false;
    for (std::size_t index = 0; index < MAX_OUTSTANDING_CHALLENGES; index = index + 1) {
        if (!slots_[index].used) {
            chosen = index;
            found_free = true;
            break;
        }
    }
    if (!found_free) {
        for (std::size_t index = 1; index < MAX_OUTSTANDING_CHALLENGES; index = index + 1) {
            if (slots_[index].sequence < slots_[chosen].sequence) {
                chosen = index;
            }
        }
    }

    Slot& slot = slots_[chosen];
    slot.used = true;
    slot.id = id;
    slot.expires_uptime_us = now_us + CHALLENGE_LIFETIME_US;
    slot.sequence = next_sequence_;
    next_sequence_ = next_sequence_ + 1;

    id_out = id;
    expires_uptime_us_out = slot.expires_uptime_us;
    crypto::secure_zero(id.data(), id.size());
    return IssueResult::ISSUED;
}

bool ChallengeTable::consume(const uint8_t* challenge_id, std::size_t length,
                             uint64_t& expires_uptime_us_out) {
    expires_uptime_us_out = 0;
    // A challenge ID of another length names no challenge: it is never padded.
    if (challenge_id == nullptr || length != CHALLENGE_ID_BYTES) {
        return false;
    }
    bool found = false;
    std::size_t found_index = 0;
    // Every slot is compared, in constant time, whichever one matches.
    for (std::size_t index = 0; index < MAX_OUTSTANDING_CHALLENGES; index = index + 1) {
        const bool match = slots_[index].used &&
                           crypto::constant_time_equal(slots_[index].id.data(), challenge_id,
                                                       CHALLENGE_ID_BYTES);
        if (match && !found) {
            found = true;
            found_index = index;
        }
    }
    if (!found) {
        return false;
    }
    expires_uptime_us_out = slots_[found_index].expires_uptime_us;
    crypto::secure_zero(slots_[found_index].id.data(), slots_[found_index].id.size());
    slots_[found_index] = Slot();
    return true;
}

Outcome ChallengeTable::redeem(const uint8_t* challenge_id, std::size_t challenge_id_length,
                               const uint8_t* boot_nonce, std::size_t boot_nonce_length,
                               const BootNonce& current_boot_nonce, uint64_t now_us) {
    Outcome outcome;
    // 1. Outstanding. Consumed from here, whatever the outcome.
    uint64_t expires_uptime_us = 0;
    if (!consume(challenge_id, challenge_id_length, expires_uptime_us)) {
        outcome.status = obduck_ctl_StatusCode_STATUS_CODE_WRONG_STATE;
        outcome.detail = DetailCode::CHALLENGE_UNKNOWN;
        return outcome;
    }

    // 2. The boot that issued it is this one. A boot nonce of another length is not this one.
    if (boot_nonce == nullptr || boot_nonce_length != BOOT_NONCE_BYTES ||
        !crypto::constant_time_equal(boot_nonce, current_boot_nonce.data(), BOOT_NONCE_BYTES)) {
        outcome.status = obduck_ctl_StatusCode_STATUS_CODE_WRONG_STATE;
        outcome.detail = DetailCode::NONE;
        return outcome;
    }

    // 3. Within its life on this boot's uptime clock: good up to and including its expiry.
    if (now_us > expires_uptime_us) {
        outcome.status = obduck_ctl_StatusCode_STATUS_CODE_WRONG_STATE;
        outcome.detail = DetailCode::CHALLENGE_EXPIRED;
        return outcome;
    }
    return outcome;
}

}  // namespace e2e_envelope
}  // namespace obduck
