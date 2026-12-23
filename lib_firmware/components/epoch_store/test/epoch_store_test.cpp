// The persisted epoch: the tri-state load, durable stores, and the reset boundaries the
// protocol bench exercises on hardware (rollout/PROTOCOL-BENCH.md, "Reset and persistence").

#include "obduck/epoch_store/epoch_store.hpp"

#include "obduck/link_loopback/link_loopback.hpp"
#include "obduck/radio_session/radio_session.hpp"
#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/json.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "obduck_test.hpp"

#include <cstring>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

using obduck::epoch_store::CellEpochStore;
using obduck::epoch_store::CellRead;
using obduck::epoch_store::EpochCell;
using obduck::epoch_store::StoreRefusal;
using obduck::wire::EpochLoad;
using obduck::wire::NonceSequencer;
using obduck::wire::SequencerStatus;

// A cell that behaves like flash a test can break: unreadable, unwritable, or one that
// claims a write it did not make, or makes a write it reports as failed.
class FlashCell : public EpochCell {
public:
    CellRead read(uint16_t& value_out) override {
        reads = reads + 1;
        if (read_fails) {
            return CellRead::FAILED;
        }
        if (!has_value) {
            return CellRead::ABSENT;
        }
        value_out = value;
        return CellRead::VALUE;
    }

    bool write(uint16_t new_value) override {
        write_attempts = write_attempts + 1;
        if (write_lies) {
            // Reports success and keeps the old value: a write that never reached flash.
            return true;
        }
        if (write_lands_then_fails) {
            // The value reached flash, and the commit's status was lost: power failed
            // between the write and its acknowledgement.
            value = new_value;
            has_value = true;
            return false;
        }
        if (write_fails) {
            return false;
        }
        value = new_value;
        has_value = true;
        return true;
    }

    bool has_value = false;
    uint16_t value = 0;
    bool read_fails = false;
    bool write_fails = false;
    bool write_lies = false;
    bool write_lands_then_fails = false;
    std::size_t reads = 0;
    std::size_t write_attempts = 0;
};

OBDUCK_TEST(a_cell_never_written_loads_as_not_found) {
    FlashCell cell;
    CellEpochStore store(cell);
    uint16_t epoch = 77;
    OBDUCK_CHECK(store.load_epoch(epoch) == EpochLoad::NOT_FOUND);
    OBDUCK_CHECK_EQ(epoch, static_cast<uint16_t>(77));
}

OBDUCK_TEST(a_stored_value_loads_as_found) {
    FlashCell cell;
    cell.has_value = true;
    cell.value = 41;
    CellEpochStore store(cell);
    uint16_t epoch = 0;
    OBDUCK_CHECK(store.load_epoch(epoch) == EpochLoad::FOUND);
    OBDUCK_CHECK_EQ(epoch, static_cast<uint16_t>(41));
}

OBDUCK_TEST(an_unreadable_cell_loads_as_an_error_not_as_a_fresh_device) {
    FlashCell cell;
    cell.has_value = true;
    cell.value = 41;
    cell.read_fails = true;
    CellEpochStore store(cell);
    uint16_t epoch = 0;
    OBDUCK_CHECK(store.load_epoch(epoch) == EpochLoad::ERROR);

    // And through the sequencer: nothing is issued and nothing is written.
    NonceSequencer sequencer;
    OBDUCK_CHECK(sequencer.begin_boot(store) == SequencerStatus::LOAD_FAILED);
    OBDUCK_CHECK_EQ(cell.write_attempts, static_cast<std::size_t>(0));
    uint32_t counter = 0;
    OBDUCK_CHECK(sequencer.next(epoch, counter) == SequencerStatus::LOAD_FAILED);
}

OBDUCK_TEST(a_fresh_device_persists_epoch_one_before_its_first_nonce) {
    FlashCell cell;
    CellEpochStore store(cell);
    NonceSequencer sequencer;
    OBDUCK_CHECK(sequencer.begin_boot(store) == SequencerStatus::OK);

    // Persisted already, before anything asked for a nonce.
    OBDUCK_CHECK(cell.has_value);
    OBDUCK_CHECK_EQ(cell.value, static_cast<uint16_t>(1));

    uint16_t epoch = 0;
    uint32_t counter = 0;
    OBDUCK_CHECK(sequencer.next(epoch, counter) == SequencerStatus::OK);
    OBDUCK_CHECK_EQ(epoch, static_cast<uint16_t>(1));
    OBDUCK_CHECK_EQ(counter, static_cast<uint32_t>(0));
}

OBDUCK_TEST(every_boot_persists_a_higher_epoch) {
    FlashCell cell;
    for (uint16_t boot = 1; boot <= 5; boot = static_cast<uint16_t>(boot + 1)) {
        CellEpochStore store(cell);
        NonceSequencer sequencer;
        OBDUCK_CHECK(sequencer.begin_boot(store) == SequencerStatus::OK);
        OBDUCK_CHECK_EQ(cell.value, boot);
        OBDUCK_CHECK_EQ(sequencer.epoch(), boot);
    }
}

OBDUCK_TEST(a_failed_write_halts_the_sequencer_before_anything_is_sent) {
    FlashCell cell;
    cell.write_fails = true;
    CellEpochStore store(cell);
    NonceSequencer sequencer;
    OBDUCK_CHECK(sequencer.begin_boot(store) == SequencerStatus::PERSIST_FAILED);
    OBDUCK_CHECK(store.last_refusal() == StoreRefusal::WRITE_FAILED);
    uint16_t epoch = 0;
    uint32_t counter = 0;
    OBDUCK_CHECK(sequencer.next(epoch, counter) == SequencerStatus::PERSIST_FAILED);
}

OBDUCK_TEST(a_write_that_reports_success_but_reads_back_old_is_a_failure) {
    FlashCell cell;
    cell.has_value = true;
    cell.value = 9;
    cell.write_lies = true;
    CellEpochStore store(cell);
    NonceSequencer sequencer;
    OBDUCK_CHECK(sequencer.begin_boot(store) == SequencerStatus::PERSIST_FAILED);
    OBDUCK_CHECK(store.last_refusal() == StoreRefusal::READ_BACK_MISMATCH);
}

OBDUCK_TEST(a_write_whose_read_back_fails_is_a_failure) {
    FlashCell cell;
    CellEpochStore store(cell);
    uint16_t epoch = 0;
    OBDUCK_CHECK(store.load_epoch(epoch) == EpochLoad::NOT_FOUND);
    cell.read_fails = true;
    OBDUCK_CHECK(!store.store_epoch(1));
    OBDUCK_CHECK(store.last_refusal() == StoreRefusal::READ_BACK_FAILED);
}

OBDUCK_TEST(an_epoch_is_never_stored_at_or_below_the_last_one) {
    FlashCell cell;
    cell.has_value = true;
    cell.value = 20;
    CellEpochStore store(cell);
    uint16_t epoch = 0;
    OBDUCK_CHECK(store.load_epoch(epoch) == EpochLoad::FOUND);

    OBDUCK_CHECK(!store.store_epoch(20));
    OBDUCK_CHECK(store.last_refusal() == StoreRefusal::NOT_FORWARD);
    OBDUCK_CHECK(!store.store_epoch(3));
    OBDUCK_CHECK_EQ(cell.write_attempts, static_cast<std::size_t>(0));

    OBDUCK_CHECK(store.store_epoch(21));
    OBDUCK_CHECK(!store.store_epoch(21));
    OBDUCK_CHECK(store.store_epoch(22));
    OBDUCK_CHECK_EQ(cell.value, static_cast<uint16_t>(22));
    OBDUCK_CHECK_EQ(store.writes(), static_cast<uint32_t>(2));
}

OBDUCK_TEST(nothing_is_stored_before_the_cell_has_been_read) {
    FlashCell cell;
    cell.has_value = true;
    cell.value = 300;
    CellEpochStore store(cell);
    OBDUCK_CHECK(!store.store_epoch(5));
    OBDUCK_CHECK(store.last_refusal() == StoreRefusal::NOT_LOADED);
    OBDUCK_CHECK_EQ(cell.value, static_cast<uint16_t>(300));
}

OBDUCK_TEST(counter_exhaustion_rolls_to_a_persisted_epoch_and_stops_at_the_last_one) {
    FlashCell cell;
    cell.has_value = true;
    cell.value = static_cast<uint16_t>(obduck::wire::EPOCH_MAX - 2);
    CellEpochStore store(cell);
    // A ceiling of 3 stands in for 0xFFFF0000 so exhaustion is reachable in a test.
    NonceSequencer sequencer(3);
    OBDUCK_CHECK(sequencer.begin_boot(store) == SequencerStatus::OK);
    OBDUCK_CHECK_EQ(cell.value, static_cast<uint16_t>(obduck::wire::EPOCH_MAX - 1));

    uint16_t epoch = 0;
    uint32_t counter = 0;
    for (int index = 0; index < 4; index = index + 1) {
        OBDUCK_CHECK(sequencer.next(epoch, counter) == SequencerStatus::OK);
    }
    // The fifth nonce needs a new epoch, which is persisted before it is issued.
    OBDUCK_CHECK(sequencer.next(epoch, counter) == SequencerStatus::OK);
    OBDUCK_CHECK_EQ(epoch, obduck::wire::EPOCH_MAX);
    OBDUCK_CHECK_EQ(counter, static_cast<uint32_t>(0));
    OBDUCK_CHECK_EQ(cell.value, obduck::wire::EPOCH_MAX);

    for (int index = 0; index < 3; index = index + 1) {
        OBDUCK_CHECK(sequencer.next(epoch, counter) == SequencerStatus::OK);
    }
    // The epoch space is spent: no wrap, ever.
    OBDUCK_CHECK(sequencer.next(epoch, counter) == SequencerStatus::EPOCH_EXHAUSTED);
    OBDUCK_CHECK_EQ(cell.value, obduck::wire::EPOCH_MAX);

    // And across a reboot it stays spent.
    CellEpochStore after(cell);
    NonceSequencer rebooted;
    OBDUCK_CHECK(rebooted.begin_boot(after) == SequencerStatus::EPOCH_EXHAUSTED);
}

// The heart of D-045: wherever a reset lands - before the epoch is persisted, between the
// write and its acknowledgement, after persisting but before sending, or mid-stream - no
// (epoch, counter) pair is ever issued twice.
OBDUCK_TEST(no_nonce_is_ever_issued_twice_whichever_boundary_a_reset_lands_on) {
    FlashCell cell;
    std::set<std::pair<uint16_t, uint32_t>> issued;
    std::size_t transmitted = 0;

    // Each boot does something different before it "loses power".
    for (std::size_t boot = 0; boot < 40; boot = boot + 1) {
        cell.write_fails = false;
        cell.write_lands_then_fails = false;
        switch (boot % 5) {
            case 0:
                // Power fails during the write, after the value reached flash.
                cell.write_lands_then_fails = true;
                break;
            case 1:
                // Power fails before the write reaches flash.
                cell.write_fails = true;
                break;
            default:
                break;
        }

        CellEpochStore store(cell);
        NonceSequencer sequencer;
        const SequencerStatus status = sequencer.begin_boot(store);
        if (status != SequencerStatus::OK) {
            // The boot halted: it may not transmit, and it does not.
            uint16_t epoch = 0;
            uint32_t counter = 0;
            OBDUCK_CHECK(sequencer.next(epoch, counter) != SequencerStatus::OK);
            continue;
        }

        // Persisted but nothing sent (boot % 5 == 2), or a few frames sent first.
        const std::size_t frames = (boot % 5 == 2) ? 0 : (boot % 7) + 1;
        for (std::size_t frame = 0; frame < frames; frame = frame + 1) {
            uint16_t epoch = 0;
            uint32_t counter = 0;
            OBDUCK_CHECK(sequencer.next(epoch, counter) == SequencerStatus::OK);
            const bool fresh = issued.insert(std::make_pair(epoch, counter)).second;
            OBDUCK_CHECK(fresh);
            transmitted = transmitted + 1;
        }
    }

    OBDUCK_CHECK(transmitted > 50);
}

// The same boundary over the radio: a board that persisted its epoch and reset before
// sending comes back on a later epoch, its receiver accepts it, and a frame from before the
// reset is refused.
OBDUCK_TEST(a_reset_between_persisting_and_sending_costs_an_epoch_and_nothing_else) {
    using obduck::link_loopback::LoopbackLink;
    using obduck::link_loopback::LoopbackNetwork;
    using obduck::radio_session::RadioSession;
    using obduck::radio_session::RejectReason;
    using obduck::radio_session::SessionConfig;

    const obduck::vectors::JsonValue vector = obduck::vectors::load_vector("radio_beacon_v1.json");
    const std::vector<uint8_t> key_bytes =
        obduck::vectors::require_bytes_from_hex(vector.at("broadcast_key_hex").as_string());

    SessionConfig hub_config;
    hub_config.own_address = 0x01;
    std::memcpy(hub_config.broadcast_key.data(), key_bytes.data(), 32);
    SessionConfig peer_config = hub_config;
    peer_config.own_address = 0x10;

    LoopbackNetwork network;
    LoopbackLink hub_link(network, {{0x44, 0xbd, 0x8d, 0x7c, 0x2e, 0x04}});
    LoopbackLink peer_link(network, {{0x28, 0x84, 0x85, 0xb0, 0x8a, 0xe4}});
    LoopbackLink tap_link(network, {{0x02, 0, 0, 0, 0, 0x66}});
    std::vector<obduck::link::Frame> captured;
    tap_link.set_receive_handler(
        [](void* context, const obduck::link::Frame& frame) {
            static_cast<std::vector<obduck::link::Frame>*>(context)->push_back(frame);
        },
        &captured);

    NonceSequencer peer_sequencer;
    FlashCell peer_cell;
    CellEpochStore peer_store(peer_cell);
    peer_sequencer.begin_boot(peer_store);
    RadioSession peer(peer_link, peer_sequencer);
    peer.configure(peer_config);

    FlashCell hub_cell;
    obduck::wire::RtBodyHeader header;
    header.dict_id = 1;
    header.topic_id = 1;

    // Boot 1 sends one frame. Boot 2 persists its epoch and resets before sending.
    // Boot 3 sends.
    {
        CellEpochStore store(hub_cell);
        NonceSequencer sequencer;
        OBDUCK_CHECK(sequencer.begin_boot(store) == SequencerStatus::OK);
        RadioSession hub(hub_link, sequencer);
        hub.configure(hub_config);
        OBDUCK_CHECK(hub.send_rt(header, nullptr, 0) == obduck::radio_session::SendStatus::OK);
        network.pump();
    }
    {
        CellEpochStore store(hub_cell);
        NonceSequencer sequencer;
        OBDUCK_CHECK(sequencer.begin_boot(store) == SequencerStatus::OK);
    }
    {
        CellEpochStore store(hub_cell);
        NonceSequencer sequencer;
        OBDUCK_CHECK(sequencer.begin_boot(store) == SequencerStatus::OK);
        OBDUCK_CHECK_EQ(sequencer.epoch(), static_cast<uint16_t>(3));
        RadioSession hub(hub_link, sequencer);
        hub.configure(hub_config);
        OBDUCK_CHECK(hub.send_rt(header, nullptr, 0) == obduck::radio_session::SendStatus::OK);
        network.pump();
    }

    OBDUCK_CHECK_EQ(peer.counters().accepted_rt, static_cast<uint32_t>(2));
    OBDUCK_CHECK_EQ(captured.size(), static_cast<std::size_t>(2));

    // The boot-1 frame, replayed after boot 3, is from an old epoch.
    tap_link.send(obduck::link::ADDRESS_BROADCAST, captured[0].payload.data(), captured[0].length);
    network.pump();
    OBDUCK_CHECK_EQ(peer.counters().rejected_for(RejectReason::STALE_EPOCH), static_cast<uint32_t>(1));
    OBDUCK_CHECK_EQ(peer.counters().accepted_rt, static_cast<uint32_t>(2));
}

OBDUCK_TEST(every_state_has_a_stable_name) {
    OBDUCK_CHECK_EQ(std::string(obduck::epoch_store::cell_read_name(CellRead::VALUE)),
                    std::string("VALUE"));
    OBDUCK_CHECK_EQ(std::string(obduck::epoch_store::cell_read_name(CellRead::ABSENT)),
                    std::string("ABSENT"));
    OBDUCK_CHECK_EQ(std::string(obduck::epoch_store::cell_read_name(CellRead::FAILED)),
                    std::string("FAILED"));
    OBDUCK_CHECK_EQ(std::string(obduck::epoch_store::store_refusal_name(StoreRefusal::NOT_FORWARD)),
                    std::string("NOT_FORWARD"));
}

}  // namespace
