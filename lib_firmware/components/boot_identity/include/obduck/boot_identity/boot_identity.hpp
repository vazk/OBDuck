#pragma once

// The command target's boot identity - D-045, and normative in docs/14-wire-format.md
// section "`epoch` and `boot_nonce` are independent".
//
// epoch and boot_nonce close different replay windows and MUST NOT be derived from each
// other:
//
//   epoch       persisted u16 transport nonce epoch, belonging to the SENDER. With src and
//               counter it prevents AEAD nonce reuse. It lives in the `wire` component.
//   boot_nonce  a fresh 16-byte random command-TARGET identity generated on every boot
//               before that target accepts state-changing commands. Not persisted.
//
// The distinction matters because the header epoch belongs to the sender. A command sender
// can remain powered while the Hub reboots, so the sender's epoch says nothing about
// whether the command names the current Hub boot.
//
// The validation order is the specification's, and it is the reason this is a component
// rather than a field somewhere:
//
//   1. If secure random generation failed, the target reports a fault and accepts no
//      state-changing command.
//   2. GetStatus is the deliberate bootstrap exception: harmless, MAY carry sixteen zero
//      bytes when the caller does not yet know the current value, and returns the
//      authoritative nonce over pairwise CTL. No other command accepts the zero/wildcard
//      value.
//   3. A state-changing command carries the current boot_nonce; a mismatch is rejected
//      BEFORE request-ID lookup or mutation.
//   4. Only then is the duplicate-result cache consulted. It is scoped to
//      (sender_id, boot_nonce, request_id) and is cleared at boot.
//
// What is deliberately NOT here: permissions. Invariant 6 and D-048 say a Gauge is refused
// a Hub mutation even with valid pairwise authentication and the current nonce - that is
// wire-format vector class 9 and MVP-PLAN.md step 7, and pulling it forward into G1 would
// be inventing the authority model early. The seam is `CommandClass` plus the caller's own
// permission check, which must run alongside these rules, not instead of them.
//
// Fixed-size cache, no allocation.

#include <array>
#include <cstddef>
#include <cstdint>

namespace obduck {
namespace boot_identity {

constexpr std::size_t BOOT_NONCE_BYTES = 16;
constexpr std::size_t SENDER_ID_BYTES = 16;

using BootNonce = std::array<uint8_t, BOOT_NONCE_BYTES>;

// The sender's stable 16-byte device ID. docs/17-mvp-usb-protocol.md: "The direct Console
// uses its provisioned manager ID as sender_id." Never a logical address, which is roster
// routing and is reassignable.
using SenderId = std::array<uint8_t, SENDER_ID_BYTES>;

// The all-zero wildcard. Only GetStatus may present it.
constexpr BootNonce ZERO_BOOT_NONCE = {};

bool is_zero_boot_nonce(const BootNonce& nonce);

enum class CommandClass : uint8_t {
    // Non-mutating, and the only operation that may present the zero nonce.
    GET_STATUS = 0,
    // Everything that changes target state.
    STATE_CHANGING = 1
};

enum class CommandVerdict : uint8_t {
    // Run the command and record its result.
    ACCEPT_AND_EXECUTE = 0,
    // A previous identical request already ran. Return the recorded result; do not apply it
    // twice.
    ACCEPT_CACHED_RESULT = 1,
    // Secure random generation failed, or no boot identity exists yet. No state-changing
    // command is accepted. GetStatus is still refused here because the value it exists to
    // return does not exist.
    REJECT_TARGET_FAULT = 2,
    // A command other than GetStatus presented the zero/wildcard nonce.
    REJECT_ZERO_NONCE = 3,
    // The presented nonce is not this boot's. Typically a command captured before the
    // target rebooted.
    REJECT_STALE_BOOT_NONCE = 4
};

const char* command_verdict_name(CommandVerdict verdict);

// One recorded command result. Bounded and opaque: what a result contains is the command
// feature's business (MVP-PLAN.md step 7), not this component's.
constexpr std::size_t MAX_RESULT_BYTES = 32;

struct CommandResult {
    std::array<uint8_t, MAX_RESULT_BYTES> bytes = {};
    std::size_t length = 0;
};

// How many distinct in-flight (sender, request) results are remembered. MVP has one command
// authority - the Console over direct USB - so this is generous. A full cache evicts the
// oldest entry, and a retry of an evicted request EXECUTES AGAIN: the target cannot tell
// it from a new request. That is acceptable only because of D-064, which makes every
// state-changing command idempotent by domain state, so a second execution changes
// nothing. This cache is a best-effort optimisation that returns the recorded answer
// while it still has it; it is not the mechanism that prevents a double apply, and no
// caller may rely on it as one.
constexpr std::size_t RESULT_CACHE_ENTRIES = 16;

class CommandTarget {
public:
    CommandTarget() = default;

    // Installs this boot's identity and clears the cache. Refuses an all-zero nonce, which
    // would make the wildcard indistinguishable from the real value.
    bool begin_boot(const BootNonce& nonce);

    // "If secure random generation fails, the target reports a fault and accepts no
    // state-changing command."
    void report_random_fault();

    bool is_faulted() const {
        return faulted_ || !has_identity_;
    }

    bool has_identity() const {
        return has_identity_;
    }

    const BootNonce& boot_nonce() const {
        return boot_nonce_;
    }

    // Applies rules 1 to 4 in order. On ACCEPT_CACHED_RESULT, `cached_result_out` holds the
    // recorded result.
    CommandVerdict evaluate(CommandClass command_class, const SenderId& sender_id,
                            const BootNonce& presented_nonce, uint32_t request_id,
                            CommandResult& cached_result_out);

    // Records the result of a command that evaluate() accepted. Ignored for GetStatus,
    // which is non-mutating and therefore has nothing to make idempotent.
    void record_result(CommandClass command_class, const SenderId& sender_id, uint32_t request_id,
                       const CommandResult& result);

    std::size_t cached_entry_count() const {
        return cache_count_;
    }

private:
    struct CacheEntry {
        bool used = false;
        SenderId sender_id = {};
        BootNonce boot_nonce = {};
        uint32_t request_id = 0;
        CommandResult result;
    };

    const CacheEntry* find_entry(const SenderId& sender_id, uint32_t request_id) const;
    void clear_cache();

    bool has_identity_ = false;
    bool faulted_ = false;
    BootNonce boot_nonce_ = {};
    CacheEntry cache_[RESULT_CACHE_ENTRIES];
    std::size_t cache_count_ = 0;
    std::size_t next_slot_ = 0;
};

}  // namespace boot_identity
}  // namespace obduck
