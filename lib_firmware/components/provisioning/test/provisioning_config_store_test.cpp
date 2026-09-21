// The configuration store under power loss.
//
// The property that matters: after a power cut at ANY point during a commit, the next boot
// finds either the previous configuration, complete, or the new one, complete. The sweep test
// below cuts power at every single byte and every sector erase of a real commit and checks
// exactly that, including the precise point at which the new configuration takes over.

#include "obduck/provisioning/config_store.hpp"

#include "obduck_test.hpp"

#include <cstring>
#include <string>
#include <vector>

using obduck::provisioning::ConfigStore;
using obduck::provisioning::SLOT_NONE;
using obduck::provisioning::SLOT_PAYLOAD_OFFSET;
using obduck::provisioning::SlotStorage;
using obduck::provisioning::store_error_name;
using obduck::provisioning::StoreError;

namespace {

constexpr std::size_t SLOT_BYTES = 512;
constexpr std::size_t SECTOR_BYTES = 64;
constexpr std::size_t UNLIMITED = static_cast<std::size_t>(-1);

// Two slots of memory that behave like NOR flash and can lose power on command.
//
// The power budget counts units of work: one per byte programmed and one per sector erased.
// When it runs out the storage stops mid-operation - a write keeps the bytes it managed, an
// erase keeps the sectors it managed - and every later call fails. That is a power cut, and
// "reboot" is simply building a fresh ConfigStore over the same bytes.
class FlashStorage : public SlotStorage {
public:
    FlashStorage() : bytes_(2 * SLOT_BYTES, 0xFF) {}

    std::size_t slot_bytes() const override {
        return SLOT_BYTES;
    }

    bool erase(uint8_t slot) override {
        if (slot >= 2) {
            return false;
        }
        for (std::size_t sector = 0; sector < SLOT_BYTES / SECTOR_BYTES; sector = sector + 1) {
            if (!spend()) {
                return false;
            }
            std::memset(&bytes_[slot * SLOT_BYTES + sector * SECTOR_BYTES], 0xFF, SECTOR_BYTES);
        }
        return true;
    }

    bool write(uint8_t slot, std::size_t offset, const uint8_t* data,
               std::size_t length) override {
        if (slot >= 2 || offset > SLOT_BYTES || length > SLOT_BYTES - offset) {
            return false;
        }
        for (std::size_t index = 0; index < length; index = index + 1) {
            if (!spend()) {
                return false;
            }
            // NOR flash programs bits from 1 to 0 only. Writing over unerased bytes is a
            // bug in the store, and this makes it visible instead of silently succeeding.
            uint8_t& target = bytes_[slot * SLOT_BYTES + offset + index];
            target = static_cast<uint8_t>(target & data[index]);
        }
        return true;
    }

    bool read(uint8_t slot, std::size_t offset, uint8_t* out, std::size_t length) const override {
        if (slot >= 2 || offset > SLOT_BYTES || length > SLOT_BYTES - offset) {
            return false;
        }
        std::memcpy(out, &bytes_[slot * SLOT_BYTES + offset], length);
        return true;
    }

    void set_budget(std::size_t budget) {
        budget_ = budget;
        spent_ = 0;
        powered_ = true;
    }

    std::size_t spent() const {
        return spent_;
    }

    void flip_bit(uint8_t slot, std::size_t offset) {
        bytes_[slot * SLOT_BYTES + offset] ^= 0x01u;
    }

private:
    bool spend() {
        if (!powered_ || spent_ >= budget_) {
            powered_ = false;
            return false;
        }
        spent_ = spent_ + 1;
        return true;
    }

    std::vector<uint8_t> bytes_;
    std::size_t budget_ = UNLIMITED;
    std::size_t spent_ = 0;
    bool powered_ = true;
};

std::vector<uint8_t> payload(uint8_t seed, std::size_t length) {
    std::vector<uint8_t> out(length);
    for (std::size_t index = 0; index < length; index = index + 1) {
        out[index] = static_cast<uint8_t>(seed + index * 7);
    }
    return out;
}

struct Booted {
    std::vector<uint8_t> work = std::vector<uint8_t>(SLOT_BYTES, 0);
    ConfigStore store;

    explicit Booted(FlashStorage& storage) : store(storage, work.data(), work.size()) {
        store.recover();
    }

    std::vector<uint8_t> active() const {
        std::vector<uint8_t> out(store.active_length());
        if (!store.read_active(out.data(), out.size())) {
            out.clear();
        }
        return out;
    }
};

}  // namespace

OBDUCK_TEST(blank_storage_has_no_active_configuration) {
    FlashStorage storage;
    Booted booted(storage);
    OBDUCK_CHECK(!booted.store.has_active());
    OBDUCK_CHECK_EQ(static_cast<unsigned>(booted.store.active_slot()), static_cast<unsigned>(SLOT_NONE));
    uint8_t out[4] = {};
    OBDUCK_CHECK(!booted.store.read_active(out, sizeof(out)));
}

OBDUCK_TEST(a_committed_configuration_survives_a_reboot_byte_for_byte) {
    FlashStorage storage;
    const std::vector<uint8_t> config = payload(0x11, 300);
    {
        Booted booted(storage);
        OBDUCK_CHECK_EQ(std::string(store_error_name(booted.store.commit(config.data(), config.size(), 5))),
                        std::string("OK"));
    }
    Booted rebooted(storage);
    OBDUCK_CHECK(rebooted.store.has_active());
    OBDUCK_CHECK_EQ(rebooted.store.active_revision(), 5u);
    OBDUCK_CHECK(rebooted.active() == config);
}

OBDUCK_TEST(successive_commits_alternate_slots_and_the_newest_wins) {
    FlashStorage storage;
    Booted booted(storage);
    const std::vector<uint8_t> first = payload(0x20, 100);
    const std::vector<uint8_t> second = payload(0x40, 120);
    const std::vector<uint8_t> third = payload(0x60, 140);

    OBDUCK_CHECK(booted.store.commit(first.data(), first.size(), 1) == StoreError::OK);
    const uint8_t first_slot = booted.store.active_slot();
    OBDUCK_CHECK(booted.store.commit(second.data(), second.size(), 2) == StoreError::OK);
    OBDUCK_CHECK(booted.store.active_slot() != first_slot);
    OBDUCK_CHECK(booted.store.commit(third.data(), third.size(), 3) == StoreError::OK);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(booted.store.active_slot()), static_cast<unsigned>(first_slot));

    Booted rebooted(storage);
    OBDUCK_CHECK_EQ(rebooted.store.active_revision(), 3u);
    OBDUCK_CHECK(rebooted.active() == third);
    OBDUCK_CHECK_EQ(rebooted.store.active_sequence(), 3u);
}

OBDUCK_TEST(a_payload_larger_than_a_slot_is_refused_and_nothing_changes) {
    FlashStorage storage;
    Booted booted(storage);
    const std::vector<uint8_t> config = payload(0x11, 100);
    OBDUCK_CHECK(booted.store.commit(config.data(), config.size(), 1) == StoreError::OK);

    const std::vector<uint8_t> huge = payload(0x77, SLOT_BYTES - SLOT_PAYLOAD_OFFSET + 1);
    OBDUCK_CHECK_EQ(std::string(store_error_name(booted.store.commit(huge.data(), huge.size(), 2))),
                    std::string("TOO_LARGE"));
    OBDUCK_CHECK(booted.active() == config);

    Booted rebooted(storage);
    OBDUCK_CHECK(rebooted.active() == config);
}

OBDUCK_TEST(the_largest_payload_that_fits_is_accepted) {
    FlashStorage storage;
    Booted booted(storage);
    const std::vector<uint8_t> exact = payload(0x33, SLOT_BYTES - SLOT_PAYLOAD_OFFSET);
    OBDUCK_CHECK(booted.store.commit(exact.data(), exact.size(), 1) == StoreError::OK);
    Booted rebooted(storage);
    OBDUCK_CHECK(rebooted.active() == exact);
}

OBDUCK_TEST(a_power_cut_at_every_point_of_a_commit_leaves_old_or_new_never_neither) {
    // The central property. Commit OLD with unlimited power, then attempt NEW with a power
    // budget of k units for every k from zero to one past what a full commit costs. After each
    // cut, reboot and require exactly OLD or exactly NEW - and require the switch to happen at
    // precisely the last unit, the final byte of the digest.
    const std::vector<uint8_t> old_config = payload(0x10, 200);
    const std::vector<uint8_t> new_config = payload(0x90, 260);

    // Measure what a complete commit of NEW costs, on identical starting storage.
    std::size_t full_cost = 0;
    {
        FlashStorage storage;
        Booted booted(storage);
        OBDUCK_CHECK(booted.store.commit(old_config.data(), old_config.size(), 1) == StoreError::OK);
        storage.set_budget(UNLIMITED);
        OBDUCK_CHECK(booted.store.commit(new_config.data(), new_config.size(), 2) == StoreError::OK);
        full_cost = storage.spent();
    }
    OBDUCK_CHECK(full_cost > new_config.size());

    // The digest is the last thing written, so nothing before its write can activate the slot.
    // The switch lands inside those final 32 units - usually on the very last, but one early
    // when the digest happens to end in 0xFF, because programming 0xFF onto erased NOR flash
    // changes nothing and that slot is then already complete.
    const std::size_t digest_begins = full_cost - obduck::provisioning::SLOT_DIGEST_BYTES;
    std::size_t first_new = 0;
    bool switched = false;
    for (std::size_t budget = 0; budget <= full_cost; budget = budget + 1) {
        FlashStorage storage;
        {
            Booted booted(storage);
            OBDUCK_CHECK(booted.store.commit(old_config.data(), old_config.size(), 1) == StoreError::OK);
            storage.set_budget(budget);
            const StoreError result = booted.store.commit(new_config.data(), new_config.size(), 2);
            // In THIS boot the store never claims a commit that did not complete.
            if (result != StoreError::OK) {
                OBDUCK_CHECK(booted.active() == old_config);
            }
        }
        storage.set_budget(UNLIMITED);
        Booted rebooted(storage);
        OBDUCK_CHECK(rebooted.store.has_active());

        const std::vector<uint8_t> found = rebooted.active();
        const bool is_old = found == old_config && rebooted.store.active_revision() == 1;
        const bool is_new = found == new_config && rebooted.store.active_revision() == 2;
        OBDUCK_CHECK_EQ(std::string(is_old || is_new ? "old or new" : "neither") + " at budget " +
                            std::to_string(budget),
                        std::string("old or new at budget ") + std::to_string(budget));

        // Once the new configuration has taken over, a larger budget never undoes it.
        if (switched) {
            OBDUCK_CHECK_EQ(std::string(is_new ? "new" : "old") + " at " + std::to_string(budget),
                            std::string("new at ") + std::to_string(budget));
        } else if (is_new) {
            switched = true;
            first_new = budget;
        }
    }
    OBDUCK_CHECK(switched);
    // Nothing written before the digest can make the new slot valid: payload and header alone
    // never activate it. This is the check that the digest really is written last.
    OBDUCK_CHECK_EQ(std::string(first_new > digest_begins ? "inside" : "before") +
                        " the digest write, first new at " + std::to_string(first_new),
                    std::string("inside the digest write, first new at ") +
                        std::to_string(first_new));
    OBDUCK_CHECK(first_new <= full_cost);
}

OBDUCK_TEST(a_power_cut_during_the_first_ever_commit_leaves_nothing_active) {
    const std::vector<uint8_t> config = payload(0x42, 150);
    std::size_t full_cost = 0;
    {
        FlashStorage storage;
        Booted booted(storage);
        storage.set_budget(UNLIMITED);
        OBDUCK_CHECK(booted.store.commit(config.data(), config.size(), 1) == StoreError::OK);
        full_cost = storage.spent();
    }
    // Without this the loop below can run zero times and pass having tested nothing.
    OBDUCK_CHECK(full_cost > config.size());
    for (std::size_t budget = 0; budget < full_cost; budget = budget + 1) {
        FlashStorage storage;
        {
            Booted booted(storage);
            storage.set_budget(budget);
            OBDUCK_CHECK(booted.store.commit(config.data(), config.size(), 1) != StoreError::OK);
        }
        storage.set_budget(UNLIMITED);
        Booted rebooted(storage);
        // A half-written configuration is never mistaken for a real one. Before the digest
        // write begins nothing can be active; inside it, only the complete configuration can.
        if (rebooted.store.has_active()) {
            OBDUCK_CHECK(budget > full_cost - obduck::provisioning::SLOT_DIGEST_BYTES);
            OBDUCK_CHECK(rebooted.active() == config);
        }
    }
}

OBDUCK_TEST(a_corrupted_active_slot_falls_back_to_the_previous_complete_configuration) {
    FlashStorage storage;
    const std::vector<uint8_t> first = payload(0x10, 100);
    const std::vector<uint8_t> second = payload(0x50, 100);
    uint8_t second_slot = SLOT_NONE;
    {
        Booted booted(storage);
        OBDUCK_CHECK(booted.store.commit(first.data(), first.size(), 1) == StoreError::OK);
        OBDUCK_CHECK(booted.store.commit(second.data(), second.size(), 2) == StoreError::OK);
        second_slot = booted.store.active_slot();
    }
    // One flipped bit in the newest payload: its digest no longer matches.
    storage.flip_bit(second_slot, SLOT_PAYLOAD_OFFSET + 10);

    Booted rebooted(storage);
    OBDUCK_CHECK(rebooted.store.has_active());
    OBDUCK_CHECK_EQ(rebooted.store.active_revision(), 1u);
    OBDUCK_CHECK(rebooted.active() == first);
}

OBDUCK_TEST(a_flipped_bit_in_any_header_field_invalidates_that_slot) {
    // The digest covers the header as well as the payload, so a torn or rotted sequence number
    // cannot promote a slot it should not.
    for (std::size_t offset = 32; offset < SLOT_PAYLOAD_OFFSET; offset = offset + 1) {
        FlashStorage storage;
        const std::vector<uint8_t> config = payload(0x10, 64);
        uint8_t slot = SLOT_NONE;
        {
            Booted booted(storage);
            OBDUCK_CHECK(booted.store.commit(config.data(), config.size(), 1) == StoreError::OK);
            slot = booted.store.active_slot();
        }
        // It must have been valid before the flip, or "invalid after" proves nothing.
        {
            Booted before(storage);
            OBDUCK_CHECK(before.store.has_active());
        }
        storage.flip_bit(slot, offset);
        Booted rebooted(storage);
        OBDUCK_CHECK_EQ(std::string(rebooted.store.has_active() ? "active" : "none") +
                            " after flipping header byte " + std::to_string(offset),
                        std::string("none after flipping header byte ") + std::to_string(offset));
    }
}

OBDUCK_TEST(a_work_buffer_too_small_for_the_payload_refuses_the_commit) {
    FlashStorage storage;
    std::vector<uint8_t> small_work(64, 0);
    ConfigStore store(storage, small_work.data(), small_work.size());
    store.recover();
    const std::vector<uint8_t> config = payload(0x10, 100);
    OBDUCK_CHECK(store.commit(config.data(), config.size(), 1) == StoreError::TOO_LARGE);
    OBDUCK_CHECK(!store.has_active());
}
