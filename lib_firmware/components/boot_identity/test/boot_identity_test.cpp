// D-045: the command-target boot nonce, the GetStatus bootstrap exception, and the
// ordering of the duplicate-result cache.
//
// Vector class 9 (command authority and boot identity) is MVP-PLAN.md step 7 work and is
// not committed here. What G1 owns is the rule that boot_nonce and epoch are independent
// and the order in which the boot nonce is checked, and those are what these tests pin.

#include "obduck/boot_identity/boot_identity.hpp"

#include "obduck/wire/nonce.hpp"

#include "obduck_test.hpp"

#include <cstddef>

using obduck::boot_identity::BootNonce;
using obduck::boot_identity::CommandClass;
using obduck::boot_identity::CommandResult;
using obduck::boot_identity::CommandTarget;
using obduck::boot_identity::CommandVerdict;
using obduck::boot_identity::RESULT_CACHE_ENTRIES;
using obduck::boot_identity::SenderId;
using obduck::boot_identity::ZERO_BOOT_NONCE;

namespace {

BootNonce nonce_of(uint8_t seed) {
    BootNonce nonce = {};
    for (std::size_t index = 0; index < nonce.size(); index = index + 1) {
        nonce[index] = static_cast<uint8_t>(seed + index);
    }
    return nonce;
}

SenderId sender_of(uint8_t seed) {
    SenderId id = {};
    for (std::size_t index = 0; index < id.size(); index = index + 1) {
        id[index] = static_cast<uint8_t>((seed * 7) + index);
    }
    return id;
}

CommandResult result_of(uint8_t value) {
    CommandResult result;
    result.bytes[0] = value;
    result.length = 1;
    return result;
}

}  // namespace

OBDUCK_TEST(a_target_with_no_boot_identity_accepts_nothing) {
    CommandTarget target;
    OBDUCK_CHECK(target.is_faulted());
    OBDUCK_CHECK(!target.has_identity());

    CommandResult cached;
    OBDUCK_CHECK(target.evaluate(CommandClass::STATE_CHANGING, sender_of(1), nonce_of(1), 1,
                                 cached) == CommandVerdict::REJECT_TARGET_FAULT);
    OBDUCK_CHECK(target.evaluate(CommandClass::GET_STATUS, sender_of(1), ZERO_BOOT_NONCE, 1,
                                 cached) == CommandVerdict::REJECT_TARGET_FAULT);
}

OBDUCK_TEST(a_secure_random_failure_stops_every_state_changing_command) {
    CommandTarget target;
    OBDUCK_CHECK(target.begin_boot(nonce_of(0x40)));

    CommandResult cached;
    OBDUCK_CHECK(target.evaluate(CommandClass::STATE_CHANGING, sender_of(1), nonce_of(0x40), 7,
                                 cached) == CommandVerdict::ACCEPT_AND_EXECUTE);

    target.report_random_fault();
    OBDUCK_CHECK(target.is_faulted());
    OBDUCK_CHECK(target.evaluate(CommandClass::STATE_CHANGING, sender_of(1), nonce_of(0x40), 8,
                                 cached) == CommandVerdict::REJECT_TARGET_FAULT);
    OBDUCK_CHECK(target.evaluate(CommandClass::GET_STATUS, sender_of(1), ZERO_BOOT_NONCE, 9,
                                 cached) == CommandVerdict::REJECT_TARGET_FAULT);
}

OBDUCK_TEST(an_all_zero_boot_nonce_is_refused_as_an_identity) {
    // If the target's own nonce were zero, the GetStatus wildcard would match every
    // command and the whole mechanism would be off.
    CommandTarget target;
    OBDUCK_CHECK(!target.begin_boot(ZERO_BOOT_NONCE));
    OBDUCK_CHECK(target.is_faulted());
    OBDUCK_CHECK(!target.has_identity());

    CommandResult cached;
    OBDUCK_CHECK(target.evaluate(CommandClass::STATE_CHANGING, sender_of(1), ZERO_BOOT_NONCE, 1,
                                 cached) == CommandVerdict::REJECT_TARGET_FAULT);
}

OBDUCK_TEST(get_status_is_the_only_command_that_may_present_the_zero_nonce) {
    CommandTarget target;
    const BootNonce current = nonce_of(0x11);
    OBDUCK_CHECK(target.begin_boot(current));

    CommandResult cached;
    // The bootstrap case: a caller that does not yet know the value.
    OBDUCK_CHECK(target.evaluate(CommandClass::GET_STATUS, sender_of(1), ZERO_BOOT_NONCE, 1,
                                 cached) == CommandVerdict::ACCEPT_AND_EXECUTE);
    // And with the real value, which is the normal case once it is known.
    OBDUCK_CHECK(target.evaluate(CommandClass::GET_STATUS, sender_of(1), current, 2, cached) ==
                 CommandVerdict::ACCEPT_AND_EXECUTE);

    // "No other command accepts the zero/wildcard value."
    OBDUCK_CHECK(target.evaluate(CommandClass::STATE_CHANGING, sender_of(1), ZERO_BOOT_NONCE, 3,
                                 cached) == CommandVerdict::REJECT_ZERO_NONCE);
}

OBDUCK_TEST(get_status_with_a_wrong_non_zero_nonce_is_still_refused) {
    // The specification grants GetStatus one wildcard, not a free pass. A stale non-zero
    // value is a caller that thinks it knows the boot and is wrong, which is exactly the
    // condition worth reporting.
    CommandTarget target;
    OBDUCK_CHECK(target.begin_boot(nonce_of(0x11)));

    CommandResult cached;
    OBDUCK_CHECK(target.evaluate(CommandClass::GET_STATUS, sender_of(1), nonce_of(0x22), 1,
                                 cached) == CommandVerdict::REJECT_STALE_BOOT_NONCE);
}

OBDUCK_TEST(a_command_captured_before_a_reboot_is_rejected_afterwards) {
    CommandTarget target;
    const BootNonce first_boot = nonce_of(0x30);
    OBDUCK_CHECK(target.begin_boot(first_boot));

    const SenderId console = sender_of(2);
    CommandResult cached;
    OBDUCK_CHECK(target.evaluate(CommandClass::STATE_CHANGING, console, first_boot, 55, cached) ==
                 CommandVerdict::ACCEPT_AND_EXECUTE);
    target.record_result(CommandClass::STATE_CHANGING, console, 55, result_of(0xaa));

    // The Hub reboots. The Console is still powered and still holds the captured command,
    // whose own transport epoch and counter may be perfectly fresh - which is precisely why
    // the sender's epoch cannot answer this question.
    const BootNonce second_boot = nonce_of(0x70);
    OBDUCK_CHECK(target.begin_boot(second_boot));

    OBDUCK_CHECK(target.evaluate(CommandClass::STATE_CHANGING, console, first_boot, 55, cached) ==
                 CommandVerdict::REJECT_STALE_BOOT_NONCE);

    // And the cache was cleared at boot, so the same request ID under the new boot is a new
    // command rather than a cached answer.
    OBDUCK_CHECK(target.evaluate(CommandClass::STATE_CHANGING, console, second_boot, 55,
                                 cached) == CommandVerdict::ACCEPT_AND_EXECUTE);
    OBDUCK_CHECK_EQ(target.cached_entry_count(), static_cast<std::size_t>(0));
}

OBDUCK_TEST(the_boot_nonce_is_checked_before_the_request_id_is_looked_up) {
    // The ordering the specification states explicitly: "a mismatch is rejected before
    // request-ID lookup or mutation." A cached entry for that request ID exists, so an
    // implementation that looked the ID up first would return ACCEPT_CACHED_RESULT and tell
    // a pre-reboot attacker that their request had run.
    CommandTarget target;
    const BootNonce current = nonce_of(0x30);
    const SenderId console = sender_of(2);
    OBDUCK_CHECK(target.begin_boot(current));

    CommandResult cached;
    OBDUCK_CHECK(target.evaluate(CommandClass::STATE_CHANGING, console, current, 900, cached) ==
                 CommandVerdict::ACCEPT_AND_EXECUTE);
    target.record_result(CommandClass::STATE_CHANGING, console, 900, result_of(0x5a));

    OBDUCK_CHECK(target.evaluate(CommandClass::STATE_CHANGING, console, current, 900, cached) ==
                 CommandVerdict::ACCEPT_CACHED_RESULT);
    OBDUCK_CHECK_EQ(static_cast<int>(cached.bytes[0]), 0x5a);

    // Same sender, same request ID, wrong nonce: the nonce decides, and nothing from the
    // cache leaks.
    OBDUCK_CHECK(target.evaluate(CommandClass::STATE_CHANGING, console, nonce_of(0x99), 900,
                                 cached) == CommandVerdict::REJECT_STALE_BOOT_NONCE);
    OBDUCK_CHECK_EQ(cached.length, static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(static_cast<int>(cached.bytes[0]), 0x00);

    // And the zero wildcard does not reach the cache either.
    OBDUCK_CHECK(target.evaluate(CommandClass::STATE_CHANGING, console, ZERO_BOOT_NONCE, 900,
                                 cached) == CommandVerdict::REJECT_ZERO_NONCE);
    OBDUCK_CHECK_EQ(cached.length, static_cast<std::size_t>(0));
}

OBDUCK_TEST(the_cache_is_keyed_on_the_sender_as_well_as_the_request_id) {
    CommandTarget target;
    const BootNonce current = nonce_of(0x12);
    OBDUCK_CHECK(target.begin_boot(current));

    const SenderId console = sender_of(3);
    const SenderId other = sender_of(4);

    CommandResult cached;
    OBDUCK_CHECK(target.evaluate(CommandClass::STATE_CHANGING, console, current, 1, cached) ==
                 CommandVerdict::ACCEPT_AND_EXECUTE);
    target.record_result(CommandClass::STATE_CHANGING, console, 1, result_of(0x01));

    // A different sender's request 1 is a different command, not a duplicate.
    OBDUCK_CHECK(target.evaluate(CommandClass::STATE_CHANGING, other, current, 1, cached) ==
                 CommandVerdict::ACCEPT_AND_EXECUTE);
    target.record_result(CommandClass::STATE_CHANGING, other, 1, result_of(0x02));

    OBDUCK_CHECK(target.evaluate(CommandClass::STATE_CHANGING, console, current, 1, cached) ==
                 CommandVerdict::ACCEPT_CACHED_RESULT);
    OBDUCK_CHECK_EQ(static_cast<int>(cached.bytes[0]), 0x01);

    OBDUCK_CHECK(target.evaluate(CommandClass::STATE_CHANGING, other, current, 1, cached) ==
                 CommandVerdict::ACCEPT_CACHED_RESULT);
    OBDUCK_CHECK_EQ(static_cast<int>(cached.bytes[0]), 0x02);
}

OBDUCK_TEST(a_get_status_never_enters_the_duplicate_result_cache) {
    CommandTarget target;
    const BootNonce current = nonce_of(0x13);
    OBDUCK_CHECK(target.begin_boot(current));

    CommandResult cached;
    OBDUCK_CHECK(target.evaluate(CommandClass::GET_STATUS, sender_of(5), current, 77, cached) ==
                 CommandVerdict::ACCEPT_AND_EXECUTE);
    target.record_result(CommandClass::GET_STATUS, sender_of(5), 77, result_of(0x77));

    OBDUCK_CHECK_EQ(target.cached_entry_count(), static_cast<std::size_t>(0));
    OBDUCK_CHECK(target.evaluate(CommandClass::GET_STATUS, sender_of(5), current, 77, cached) ==
                 CommandVerdict::ACCEPT_AND_EXECUTE);
}

OBDUCK_TEST(the_cache_is_bounded_and_a_retry_of_an_evicted_request_executes_again) {
    // Named for what the cache actually guarantees. An earlier name claimed it never
    // double applied while the assertions below showed the evicted retry executing; D-064
    // makes that execution harmless by making every command idempotent by domain state,
    // and this cache is only an optimisation on top of that.
    CommandTarget target;
    const BootNonce current = nonce_of(0x14);
    const SenderId console = sender_of(6);
    OBDUCK_CHECK(target.begin_boot(current));

    CommandResult cached;
    for (std::size_t index = 0; index < RESULT_CACHE_ENTRIES; index = index + 1) {
        const uint32_t request_id = static_cast<uint32_t>(100 + index);
        OBDUCK_CHECK(target.evaluate(CommandClass::STATE_CHANGING, console, current, request_id,
                                     cached) == CommandVerdict::ACCEPT_AND_EXECUTE);
        target.record_result(CommandClass::STATE_CHANGING, console, request_id,
                             result_of(static_cast<uint8_t>(index)));
    }
    OBDUCK_CHECK_EQ(target.cached_entry_count(), RESULT_CACHE_ENTRIES);

    // Every one of them still returns its own recorded answer.
    for (std::size_t index = 0; index < RESULT_CACHE_ENTRIES; index = index + 1) {
        OBDUCK_CHECK(target.evaluate(CommandClass::STATE_CHANGING, console, current,
                                     static_cast<uint32_t>(100 + index), cached) ==
                     CommandVerdict::ACCEPT_CACHED_RESULT);
        OBDUCK_CHECK_EQ(static_cast<int>(cached.bytes[0]), static_cast<int>(index));
    }

    // One more evicts the oldest. Its retry re-executes (harmless under D-064) rather than
    // returning a wrong cached value, and the cache never grows.
    OBDUCK_CHECK(target.evaluate(CommandClass::STATE_CHANGING, console, current, 999, cached) ==
                 CommandVerdict::ACCEPT_AND_EXECUTE);
    target.record_result(CommandClass::STATE_CHANGING, console, 999, result_of(0xff));
    OBDUCK_CHECK_EQ(target.cached_entry_count(), RESULT_CACHE_ENTRIES);

    OBDUCK_CHECK(target.evaluate(CommandClass::STATE_CHANGING, console, current, 100, cached) ==
                 CommandVerdict::ACCEPT_AND_EXECUTE);
    OBDUCK_CHECK(target.evaluate(CommandClass::STATE_CHANGING, console, current, 999, cached) ==
                 CommandVerdict::ACCEPT_CACHED_RESULT);
    OBDUCK_CHECK_EQ(static_cast<int>(cached.bytes[0]), 0xff);
}

OBDUCK_TEST(recording_the_same_request_twice_updates_rather_than_duplicates_the_entry) {
    CommandTarget target;
    const BootNonce current = nonce_of(0x15);
    const SenderId console = sender_of(7);
    OBDUCK_CHECK(target.begin_boot(current));

    CommandResult cached;
    OBDUCK_CHECK(target.evaluate(CommandClass::STATE_CHANGING, console, current, 5, cached) ==
                 CommandVerdict::ACCEPT_AND_EXECUTE);
    target.record_result(CommandClass::STATE_CHANGING, console, 5, result_of(0x01));
    target.record_result(CommandClass::STATE_CHANGING, console, 5, result_of(0x02));

    OBDUCK_CHECK_EQ(target.cached_entry_count(), static_cast<std::size_t>(1));
    OBDUCK_CHECK(target.evaluate(CommandClass::STATE_CHANGING, console, current, 5, cached) ==
                 CommandVerdict::ACCEPT_CACHED_RESULT);
    OBDUCK_CHECK_EQ(static_cast<int>(cached.bytes[0]), 0x02);
}

OBDUCK_TEST(the_boot_nonce_is_not_derived_from_the_transport_epoch) {
    // D-045's central claim, made executable: the two mechanisms share no state. A sender
    // whose epoch and counter advance perfectly still cannot manufacture a current boot
    // nonce, and a target reboot does not touch anybody's epoch.
    //
    // A derivation would show up as the boot nonce changing when the epoch does. It does
    // not: the sequencer below advances through several epochs while the target's identity
    // is untouched, and the target reboots while the sequencer keeps counting.
    class FakeStore : public obduck::wire::EpochStore {
    public:
        obduck::wire::EpochLoad load_epoch(uint16_t& epoch_out) override {
            epoch_out = stored_;
            return obduck::wire::EpochLoad::FOUND;
        }
        bool store_epoch(uint16_t epoch) override {
            stored_ = epoch;
            return true;
        }
        uint16_t stored_ = 10;
    };

    FakeStore store;
    obduck::wire::NonceSequencer sequencer;
    OBDUCK_CHECK(sequencer.begin_boot(store) == obduck::wire::SequencerStatus::OK);

    CommandTarget target;
    const BootNonce first = nonce_of(0x21);
    OBDUCK_CHECK(target.begin_boot(first));
    const BootNonce after_sender_reboots = target.boot_nonce();

    // The sender reboots repeatedly. Its epoch climbs; the target's identity does not move.
    for (int reboot = 0; reboot < 3; reboot = reboot + 1) {
        obduck::wire::NonceSequencer rebooted;
        OBDUCK_CHECK(rebooted.begin_boot(store) == obduck::wire::SequencerStatus::OK);
    }
    OBDUCK_CHECK(target.boot_nonce() == after_sender_reboots);
    OBDUCK_CHECK_EQ(store.stored_, static_cast<uint16_t>(14));

    // Now the TARGET reboots. Its identity changes; the sender's epoch does not.
    const uint16_t sender_epoch_before = sequencer.epoch();
    OBDUCK_CHECK(target.begin_boot(nonce_of(0x77)));
    OBDUCK_CHECK(!(target.boot_nonce() == after_sender_reboots));
    OBDUCK_CHECK_EQ(sequencer.epoch(), sender_epoch_before);

    // And the sender's next frame is still perfectly fresh at the transport layer while its
    // command is stale at the application layer. That gap is the whole reason the two exist.
    uint16_t epoch = 0;
    uint32_t counter = 0;
    OBDUCK_CHECK(sequencer.next(epoch, counter) == obduck::wire::SequencerStatus::OK);

    CommandResult cached;
    OBDUCK_CHECK(target.evaluate(CommandClass::STATE_CHANGING, sender_of(8), first, 1, cached) ==
                 CommandVerdict::REJECT_STALE_BOOT_NONCE);
}
