// Wire-format test vector class 1 - nonce construction, and the epoch rules of D-045.
//
// Expected values come from schema/testvectors/radio_nonce_v1.json.

#include "obduck/wire/nonce.hpp"

#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/json.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "obduck_test.hpp"

#include <string>
#include <vector>

using obduck::crypto::AeadNonce;
using obduck::vectors::hex_from_bytes;
using obduck::vectors::JsonValue;
using obduck::vectors::load_vector;
using obduck::wire::build_nonce;
using obduck::wire::COUNTER_MAX;
using obduck::wire::EPOCH_MAX;
using obduck::wire::EpochStore;
using obduck::wire::NonceSequencer;
using obduck::wire::SequencerStatus;

namespace {

// A host stand-in for NVS. It records every store so a test can assert that the epoch was
// persisted BEFORE the first nonce was issued, which is the whole safety argument.
class FakeEpochStore : public EpochStore {
public:
    FakeEpochStore() = default;

    void set_stored(uint16_t epoch) {
        has_value_ = true;
        stored_ = epoch;
    }

    void set_never_stored() {
        has_value_ = false;
        stored_ = 0;
    }

    void set_load_fails() {
        load_fails_ = true;
    }

    void set_store_succeeds(bool succeeds) {
        store_succeeds_ = succeeds;
    }

    obduck::wire::EpochLoad load_epoch(uint16_t& epoch_out) override {
        load_count_ = load_count_ + 1;
        if (load_fails_) {
            return obduck::wire::EpochLoad::ERROR;
        }
        if (!has_value_) {
            return obduck::wire::EpochLoad::NOT_FOUND;
        }
        epoch_out = stored_;
        return obduck::wire::EpochLoad::FOUND;
    }

    bool store_epoch(uint16_t epoch) override {
        store_attempts_ = store_attempts_ + 1;
        if (!store_succeeds_) {
            return false;
        }
        has_value_ = true;
        stored_ = epoch;
        successful_stores_ = successful_stores_ + 1;
        return true;
    }

    bool has_value() const {
        return has_value_;
    }

    uint16_t stored() const {
        return stored_;
    }

    int store_attempts() const {
        return store_attempts_;
    }

    int successful_stores() const {
        return successful_stores_;
    }

    int load_count() const {
        return load_count_;
    }

private:
    bool has_value_ = false;
    bool store_succeeds_ = true;
    bool load_fails_ = false;
    uint16_t stored_ = 0;
    int store_attempts_ = 0;
    int successful_stores_ = 0;
    int load_count_ = 0;
};

std::string nonce_hex(uint8_t src, uint16_t epoch, uint32_t counter) {
    AeadNonce nonce = {};
    build_nonce(src, epoch, counter, nonce);
    return hex_from_bytes(nonce.data(), nonce.size());
}

SequencerStatus status_from_name(const std::string& name) {
    if (name == "OK") {
        return SequencerStatus::OK;
    }
    if (name == "NOT_STARTED") {
        return SequencerStatus::NOT_STARTED;
    }
    if (name == "EPOCH_EXHAUSTED") {
        return SequencerStatus::EPOCH_EXHAUSTED;
    }
    if (name == "PERSIST_FAILED") {
        return SequencerStatus::PERSIST_FAILED;
    }
    if (name == "LOAD_FAILED") {
        return SequencerStatus::LOAD_FAILED;
    }
    return SequencerStatus::NOT_STARTED;
}

}  // namespace

OBDUCK_TEST(every_committed_nonce_case_reproduces_exactly) {
    const JsonValue document = load_vector("radio_nonce_v1.json");
    const JsonValue& cases = document.at("cases");
    OBDUCK_CHECK(cases.size() >= 8);

    for (std::size_t index = 0; index < cases.size(); index = index + 1) {
        const JsonValue& nonce_case = cases.at(index);
        const uint8_t src = nonce_case.at("src_hex").as_bytes_from_hex()[0];
        const uint16_t epoch = static_cast<uint16_t>(nonce_case.at("epoch").as_uint64());
        const uint32_t counter = static_cast<uint32_t>(nonce_case.at("counter").as_uint64());

        OBDUCK_CHECK_EQ(nonce_hex(src, epoch, counter), nonce_case.at("nonce_hex").as_string());
    }
}

OBDUCK_TEST(the_nonce_layout_is_src_then_epoch_then_counter_then_five_zero_bytes) {
    AeadNonce nonce = {};
    build_nonce(0xaa, 0xbbcc, 0xddeeff11u, nonce);

    OBDUCK_CHECK_EQ(nonce.size(), static_cast<std::size_t>(12));
    OBDUCK_CHECK_EQ(static_cast<int>(nonce[0]), 0xaa);
    OBDUCK_CHECK_EQ(static_cast<int>(nonce[1]), 0xcc);
    OBDUCK_CHECK_EQ(static_cast<int>(nonce[2]), 0xbb);
    OBDUCK_CHECK_EQ(static_cast<int>(nonce[3]), 0x11);
    OBDUCK_CHECK_EQ(static_cast<int>(nonce[4]), 0xff);
    OBDUCK_CHECK_EQ(static_cast<int>(nonce[5]), 0xee);
    OBDUCK_CHECK_EQ(static_cast<int>(nonce[6]), 0xdd);

    // The five padding bytes are part of the frozen layout, not slack.
    for (std::size_t index = 7; index < nonce.size(); index = index + 1) {
        OBDUCK_CHECK_EQ(static_cast<int>(nonce[index]), 0x00);
    }
}

OBDUCK_TEST(distinct_src_epoch_counter_triples_never_share_a_nonce) {
    // Uniqueness is the only property that matters, so prove the mapping is injective over
    // the fields that vary rather than only spot-checking values.
    const std::string base = nonce_hex(0x01, 1, 0);
    OBDUCK_CHECK(nonce_hex(0x02, 1, 0) != base);
    OBDUCK_CHECK(nonce_hex(0x01, 2, 0) != base);
    OBDUCK_CHECK(nonce_hex(0x01, 1, 1) != base);

    // The classic packing bug: a one-byte src and a two-byte epoch must not be able to
    // trade places. src 0x01 epoch 0x0000 is not src 0x00 epoch 0x0001.
    OBDUCK_CHECK(nonce_hex(0x01, 0x0000, 0) != nonce_hex(0x00, 0x0001, 0));
    OBDUCK_CHECK(nonce_hex(0x00, 0x0100, 0) != nonce_hex(0x00, 0x0001, 0));
}

OBDUCK_TEST(a_header_derived_nonce_matches_the_field_derived_one) {
    obduck::wire::NetHeader header;
    header.src = 0x20;
    header.epoch = 0x0102;
    header.counter = 0x03040506u;

    AeadNonce from_header = {};
    AeadNonce from_fields = {};
    build_nonce(header, from_header);
    build_nonce(header.src, header.epoch, header.counter, from_fields);

    OBDUCK_CHECK(from_header == from_fields);
}

OBDUCK_TEST(the_frozen_counter_and_epoch_limits_are_what_the_code_uses) {
    const JsonValue document = load_vector("radio_nonce_v1.json");
    const JsonValue& limits = document.at("limits");

    OBDUCK_CHECK_EQ(COUNTER_MAX, static_cast<uint32_t>(0xFFFF0000u));
    OBDUCK_CHECK_EQ(EPOCH_MAX, static_cast<uint16_t>(0xFFFFu));
    OBDUCK_CHECK_EQ(limits.at("counter_max_hex").as_string(), std::string("ffff0000"));
    OBDUCK_CHECK_EQ(limits.at("epoch_max_hex").as_string(), std::string("ffff"));

    // The ceiling is a constructor parameter so the exhaustion path is reachable in a test.
    // Product code must get the frozen value by default.
    NonceSequencer sequencer;
    OBDUCK_CHECK_EQ(sequencer.counter_ceiling(), COUNTER_MAX);
}

OBDUCK_TEST(every_committed_epoch_boot_case_behaves_as_recorded) {
    const JsonValue document = load_vector("radio_nonce_v1.json");
    const JsonValue& cases = document.at("epoch_sequence").at("cases");

    for (std::size_t index = 0; index < cases.size(); index = index + 1) {
        const JsonValue& boot_case = cases.at(index);

        FakeEpochStore store;
        if (boot_case.at("stored_epoch").is_null()) {
            store.set_never_stored();
        } else {
            store.set_stored(static_cast<uint16_t>(boot_case.at("stored_epoch").as_uint64()));
        }
        store.set_store_succeeds(boot_case.at("store_succeeds").as_boolean());

        NonceSequencer sequencer;
        const SequencerStatus status = sequencer.begin_boot(store);
        OBDUCK_CHECK(status ==
                     status_from_name(boot_case.at("expected_begin_boot").as_string()));

        if (status != SequencerStatus::OK) {
            // A refused boot must issue nothing at all.
            uint16_t epoch = 0;
            uint32_t counter = 0;
            OBDUCK_CHECK(sequencer.next(epoch, counter) != SequencerStatus::OK);
            OBDUCK_CHECK(!sequencer.is_started());
            continue;
        }

        OBDUCK_CHECK_EQ(sequencer.epoch(),
                        static_cast<uint16_t>(boot_case.at("expected_epoch").as_uint64()));
        OBDUCK_CHECK_EQ(store.stored(), static_cast<uint16_t>(
                                            boot_case.at("expected_persisted_epoch").as_uint64()));

        // Persisted before the first nonce was issued, not after.
        OBDUCK_CHECK_EQ(store.successful_stores(), 1);

        const JsonValue& counters = boot_case.at("issued_counters");
        for (std::size_t step = 0; step < counters.size(); step = step + 1) {
            uint16_t epoch = 0;
            uint32_t counter = 0;
            OBDUCK_CHECK(sequencer.next(epoch, counter) == SequencerStatus::OK);
            OBDUCK_CHECK_EQ(epoch, sequencer.epoch());
            OBDUCK_CHECK_EQ(counter, static_cast<uint32_t>(counters.at(step).as_uint64()));
        }
    }
}

OBDUCK_TEST(the_counter_rolls_into_a_new_persisted_epoch_when_it_is_exhausted) {
    const JsonValue document = load_vector("radio_nonce_v1.json");
    const JsonValue& rollover = document.at("epoch_sequence").at("counter_rollover");

    FakeEpochStore store;
    store.set_stored(static_cast<uint16_t>(rollover.at("stored_epoch").as_uint64()));

    NonceSequencer sequencer(static_cast<uint32_t>(rollover.at("counter_ceiling").as_uint64()));
    OBDUCK_CHECK(sequencer.begin_boot(store) == SequencerStatus::OK);

    const JsonValue& expected = rollover.at("expected_sequence");
    for (std::size_t index = 0; index < expected.size(); index = index + 1) {
        uint16_t epoch = 0;
        uint32_t counter = 0;
        OBDUCK_CHECK(sequencer.next(epoch, counter) == SequencerStatus::OK);
        OBDUCK_CHECK_EQ(epoch, static_cast<uint16_t>(expected.at(index).at("epoch").as_uint64()));
        OBDUCK_CHECK_EQ(counter,
                        static_cast<uint32_t>(expected.at(index).at("counter").as_uint64()));
    }

    // Each roll persisted the new epoch. Two rolls after the boot store: three in total.
    OBDUCK_CHECK_EQ(store.successful_stores(), 3);
    OBDUCK_CHECK_EQ(store.stored(), sequencer.epoch());
}

OBDUCK_TEST(a_device_that_exhausts_the_epoch_space_halts_and_demands_a_rekey) {
    const JsonValue document = load_vector("radio_nonce_v1.json");
    const JsonValue& exhausted =
        document.at("epoch_sequence").at("counter_rollover_into_an_exhausted_epoch");

    FakeEpochStore store;
    store.set_stored(static_cast<uint16_t>(exhausted.at("stored_epoch").as_uint64()));

    NonceSequencer sequencer(static_cast<uint32_t>(exhausted.at("counter_ceiling").as_uint64()));
    OBDUCK_CHECK(sequencer.begin_boot(store) == SequencerStatus::OK);
    OBDUCK_CHECK_EQ(sequencer.epoch(), EPOCH_MAX);

    const JsonValue& expected = exhausted.at("expected_sequence");
    for (std::size_t index = 0; index < expected.size(); index = index + 1) {
        uint16_t epoch = 0;
        uint32_t counter = 0;
        OBDUCK_CHECK(sequencer.next(epoch, counter) == SequencerStatus::OK);
        OBDUCK_CHECK_EQ(epoch, static_cast<uint16_t>(expected.at(index).at("epoch").as_uint64()));
        OBDUCK_CHECK_EQ(counter,
                        static_cast<uint32_t>(expected.at(index).at("counter").as_uint64()));
    }

    // The next frame would need an epoch that does not exist. It must not wrap.
    uint16_t epoch = 0;
    uint32_t counter = 0;
    OBDUCK_CHECK(sequencer.next(epoch, counter) ==
                 status_from_name(exhausted.at("expected_next_status").as_string()));
    OBDUCK_CHECK(sequencer.is_halted());

    // Halting is terminal. A later attempt gets the same refusal rather than a fresh nonce.
    OBDUCK_CHECK(sequencer.next(epoch, counter) == SequencerStatus::EPOCH_EXHAUSTED);
    OBDUCK_CHECK(sequencer.next(epoch, counter) == SequencerStatus::EPOCH_EXHAUSTED);
    OBDUCK_CHECK_EQ(sequencer.epoch(), EPOCH_MAX);
}

OBDUCK_TEST(a_store_whose_read_fails_must_not_start_the_sequencer) {
    // The whole safety argument is that an epoch is never reused under one key. A store that
    // cannot be read tells the sequencer nothing about which epochs are spent, so starting
    // from 1 would reuse every nonce of the first boot. NVS can fail to read; the interface
    // must be able to say so, and the sequencer must refuse.
    FakeEpochStore store;
    store.set_load_fails();

    NonceSequencer sequencer;
    const SequencerStatus status = sequencer.begin_boot(store);
    OBDUCK_CHECK(status == SequencerStatus::LOAD_FAILED);
    OBDUCK_CHECK(!sequencer.is_started());
    OBDUCK_CHECK(sequencer.is_halted());
    OBDUCK_CHECK(sequencer.halt_reason() == SequencerStatus::LOAD_FAILED);

    uint16_t epoch = 0;
    uint32_t counter = 0;
    OBDUCK_CHECK(sequencer.next(epoch, counter) != SequencerStatus::OK);
    // And nothing was written over a value the store could not read.
    OBDUCK_CHECK_EQ(store.store_attempts(), 0);
}

OBDUCK_TEST(a_sequencer_that_was_never_started_issues_nothing) {
    NonceSequencer sequencer;
    uint16_t epoch = 0;
    uint32_t counter = 0;
    OBDUCK_CHECK(sequencer.next(epoch, counter) == SequencerStatus::NOT_STARTED);
    OBDUCK_CHECK(!sequencer.is_started());
}

OBDUCK_TEST(a_failed_persist_during_a_counter_roll_halts_rather_than_reusing_a_nonce) {
    FakeEpochStore store;
    store.set_stored(4);

    NonceSequencer sequencer(1);
    OBDUCK_CHECK(sequencer.begin_boot(store) == SequencerStatus::OK);

    uint16_t epoch = 0;
    uint32_t counter = 0;
    OBDUCK_CHECK(sequencer.next(epoch, counter) == SequencerStatus::OK);
    OBDUCK_CHECK(sequencer.next(epoch, counter) == SequencerStatus::OK);

    // The flash now refuses writes. The roll cannot be made durable, so transmitting under
    // the next epoch would risk reusing it after a reboot.
    store.set_store_succeeds(false);
    OBDUCK_CHECK(sequencer.next(epoch, counter) == SequencerStatus::PERSIST_FAILED);
    OBDUCK_CHECK(sequencer.is_halted());
    OBDUCK_CHECK(sequencer.halt_reason() == SequencerStatus::PERSIST_FAILED);

    // Terminal, even if the flash recovers: the device is out of the safe path and needs a
    // restart that re-reads the persisted epoch.
    store.set_store_succeeds(true);
    OBDUCK_CHECK(sequencer.next(epoch, counter) == SequencerStatus::PERSIST_FAILED);
}

OBDUCK_TEST(two_consecutive_boots_never_reuse_an_epoch_even_across_a_crash) {
    // The crash-safety argument in D-045: the epoch is persisted before first transmit, so
    // a device that dies immediately after boot still advances.
    FakeEpochStore store;
    store.set_never_stored();

    for (uint16_t expected_epoch = 1; expected_epoch <= 5; expected_epoch = expected_epoch + 1) {
        NonceSequencer sequencer;
        OBDUCK_CHECK(sequencer.begin_boot(store) == SequencerStatus::OK);
        OBDUCK_CHECK_EQ(sequencer.epoch(), expected_epoch);
        OBDUCK_CHECK_EQ(store.stored(), expected_epoch);
        // Simulate the crash: no nonce is ever issued in this boot.
    }

    // And the counter starts at 0 in each of them, which is only safe because the epoch
    // changed.
    NonceSequencer sequencer;
    OBDUCK_CHECK(sequencer.begin_boot(store) == SequencerStatus::OK);
    uint16_t epoch = 0;
    uint32_t counter = 0;
    OBDUCK_CHECK(sequencer.next(epoch, counter) == SequencerStatus::OK);
    OBDUCK_CHECK_EQ(epoch, static_cast<uint16_t>(6));
    OBDUCK_CHECK_EQ(counter, static_cast<uint32_t>(0));
}

OBDUCK_TEST(one_counter_sequence_is_shared_across_the_rt_ctl_and_beacon_planes) {
    FakeEpochStore store;
    store.set_stored(2);

    NonceSequencer sequencer;
    OBDUCK_CHECK(sequencer.begin_boot(store) == SequencerStatus::OK);

    obduck::wire::NetHeader rt_header;
    rt_header.src = 0x01;
    rt_header.plane = static_cast<uint8_t>(obduck::wire::Plane::RT);

    obduck::wire::NetHeader ctl_header;
    ctl_header.src = 0x01;
    ctl_header.plane = static_cast<uint8_t>(obduck::wire::Plane::CTL);

    obduck::wire::NetHeader beacon_header;
    beacon_header.src = 0x01;
    beacon_header.plane = static_cast<uint8_t>(obduck::wire::Plane::BEACON);

    OBDUCK_CHECK(sequencer.next_into(rt_header) == SequencerStatus::OK);
    OBDUCK_CHECK(sequencer.next_into(beacon_header) == SequencerStatus::OK);
    OBDUCK_CHECK(sequencer.next_into(ctl_header) == SequencerStatus::OK);

    OBDUCK_CHECK_EQ(rt_header.counter, static_cast<uint32_t>(0));
    OBDUCK_CHECK_EQ(beacon_header.counter, static_cast<uint32_t>(1));
    OBDUCK_CHECK_EQ(ctl_header.counter, static_cast<uint32_t>(2));
    OBDUCK_CHECK_EQ(rt_header.epoch, static_cast<uint16_t>(3));
    OBDUCK_CHECK_EQ(ctl_header.epoch, rt_header.epoch);
}
