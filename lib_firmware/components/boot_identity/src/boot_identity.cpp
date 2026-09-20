#include "obduck/boot_identity/boot_identity.hpp"

#include "obduck/crypto/crypto.hpp"

namespace obduck {
namespace boot_identity {

bool is_zero_boot_nonce(const BootNonce& nonce) {
    return crypto::constant_time_equal(nonce.data(), ZERO_BOOT_NONCE.data(), BOOT_NONCE_BYTES);
}

const char* command_verdict_name(CommandVerdict verdict) {
    switch (verdict) {
        case CommandVerdict::ACCEPT_AND_EXECUTE:
            return "ACCEPT_AND_EXECUTE";
        case CommandVerdict::ACCEPT_CACHED_RESULT:
            return "ACCEPT_CACHED_RESULT";
        case CommandVerdict::REJECT_TARGET_FAULT:
            return "REJECT_TARGET_FAULT";
        case CommandVerdict::REJECT_ZERO_NONCE:
            return "REJECT_ZERO_NONCE";
        case CommandVerdict::REJECT_STALE_BOOT_NONCE:
            return "REJECT_STALE_BOOT_NONCE";
    }
    return "UNKNOWN";
}

void CommandTarget::clear_cache() {
    for (std::size_t index = 0; index < RESULT_CACHE_ENTRIES; index = index + 1) {
        cache_[index] = CacheEntry();
    }
    cache_count_ = 0;
    next_slot_ = 0;
}

bool CommandTarget::begin_boot(const BootNonce& nonce) {
    // "The duplicate-result cache ... is cleared at boot."
    clear_cache();

    if (is_zero_boot_nonce(nonce)) {
        // An all-zero identity would make the GetStatus wildcard indistinguishable from the
        // real value, so every command would look current. Treat it as the random failure
        // it almost certainly is.
        has_identity_ = false;
        faulted_ = true;
        boot_nonce_ = ZERO_BOOT_NONCE;
        return false;
    }

    boot_nonce_ = nonce;
    has_identity_ = true;
    faulted_ = false;
    return true;
}

void CommandTarget::report_random_fault() {
    faulted_ = true;
    has_identity_ = false;
    crypto::secure_zero(boot_nonce_.data(), boot_nonce_.size());
    clear_cache();
}

const CommandTarget::CacheEntry* CommandTarget::find_entry(const SenderId& sender_id,
                                                           uint32_t request_id) const {
    for (std::size_t index = 0; index < RESULT_CACHE_ENTRIES; index = index + 1) {
        const CacheEntry& entry = cache_[index];
        if (!entry.used || entry.request_id != request_id) {
            continue;
        }
        if (!crypto::constant_time_equal(entry.sender_id.data(), sender_id.data(),
                                         SENDER_ID_BYTES)) {
            continue;
        }
        // The boot nonce is part of the cache key as well as the gate. Belt and braces: the
        // cache is already cleared at boot, so an entry from a previous boot cannot be
        // here, but keying on it means a future change to the clearing rule cannot
        // resurrect one.
        if (!crypto::constant_time_equal(entry.boot_nonce.data(), boot_nonce_.data(),
                                         BOOT_NONCE_BYTES)) {
            continue;
        }
        return &entry;
    }
    return nullptr;
}

CommandVerdict CommandTarget::evaluate(CommandClass command_class, const SenderId& sender_id,
                                       const BootNonce& presented_nonce, uint32_t request_id,
                                       CommandResult& cached_result_out) {
    cached_result_out = CommandResult();

    // 1. Fault. "If secure random generation fails, the target reports a fault and accepts
    //    no state-changing command." GetStatus is refused too, because the value it exists
    //    to hand back does not exist - answering with zeros would look like a valid nonce.
    if (is_faulted()) {
        return CommandVerdict::REJECT_TARGET_FAULT;
    }

    const bool presented_zero = is_zero_boot_nonce(presented_nonce);

    if (command_class == CommandClass::GET_STATUS) {
        // 2. The bootstrap exception. Zero is accepted; so is the current value. A
        //    non-zero, non-current value is refused rather than treated as "close enough" -
        //    the specification grants GetStatus one wildcard, not a free pass.
        if (presented_zero) {
            return CommandVerdict::ACCEPT_AND_EXECUTE;
        }
        if (!crypto::constant_time_equal(presented_nonce.data(), boot_nonce_.data(),
                                         BOOT_NONCE_BYTES)) {
            return CommandVerdict::REJECT_STALE_BOOT_NONCE;
        }
        // Non-mutating, so the duplicate-result cache never applies.
        return CommandVerdict::ACCEPT_AND_EXECUTE;
    }

    // "No other command accepts the zero/wildcard value."
    if (presented_zero) {
        return CommandVerdict::REJECT_ZERO_NONCE;
    }

    // 3. "A state-changing command to the Hub carries the current boot_nonce; a mismatch is
    //    rejected BEFORE request-ID lookup or mutation."
    if (!crypto::constant_time_equal(presented_nonce.data(), boot_nonce_.data(),
                                     BOOT_NONCE_BYTES)) {
        return CommandVerdict::REJECT_STALE_BOOT_NONCE;
    }

    // 4. Only now is the request ID looked up.
    const CacheEntry* entry = find_entry(sender_id, request_id);
    if (entry != nullptr) {
        cached_result_out = entry->result;
        return CommandVerdict::ACCEPT_CACHED_RESULT;
    }

    return CommandVerdict::ACCEPT_AND_EXECUTE;
}

void CommandTarget::record_result(CommandClass command_class, const SenderId& sender_id,
                                  uint32_t request_id, const CommandResult& result) {
    if (command_class != CommandClass::STATE_CHANGING || is_faulted()) {
        return;
    }

    for (std::size_t index = 0; index < RESULT_CACHE_ENTRIES; index = index + 1) {
        CacheEntry& entry = cache_[index];
        if (entry.used && entry.request_id == request_id &&
            crypto::constant_time_equal(entry.sender_id.data(), sender_id.data(),
                                        SENDER_ID_BYTES) &&
            crypto::constant_time_equal(entry.boot_nonce.data(), boot_nonce_.data(),
                                        BOOT_NONCE_BYTES)) {
            entry.result = result;
            return;
        }
    }

    // Oldest-first replacement. A displaced entry costs a retry its cached answer; it never
    // causes a double apply, because acceptance still requires the current boot nonce and a
    // matching request ID.
    CacheEntry& slot = cache_[next_slot_];
    if (!slot.used) {
        cache_count_ = cache_count_ + 1;
    }
    slot.used = true;
    slot.sender_id = sender_id;
    slot.boot_nonce = boot_nonce_;
    slot.request_id = request_id;
    slot.result = result;

    next_slot_ = (next_slot_ + 1) % RESULT_CACHE_ENTRIES;
}

}  // namespace boot_identity
}  // namespace obduck
