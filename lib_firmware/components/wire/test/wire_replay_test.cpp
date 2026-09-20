// Wire-format test vector class 6 - the replay window.
//
// Expected verdicts come from schema/testvectors/radio_replay_v1.json.

#include "obduck/wire/replay.hpp"

#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/json.hpp"
#include "obduck/vectors/vector_file.hpp"
#include "obduck/wire/frame.hpp"

#include "obduck_test.hpp"

#include <string>

using obduck::crypto::AeadKey;
using obduck::vectors::JsonValue;
using obduck::vectors::load_vector;
using obduck::wire::NetHeader;
using obduck::wire::open_frame;
using obduck::wire::OpenStatus;
using obduck::wire::protect_frame;
using obduck::wire::ProtectStatus;
using obduck::wire::REPLAY_WINDOW_BITS;
using obduck::wire::ReplayTable;
using obduck::wire::ReplayVerdict;
using obduck::wire::ReplayWindow;

namespace {

ReplayVerdict verdict_from_name(const std::string& name) {
    if (name == "ACCEPT") {
        return ReplayVerdict::ACCEPT;
    }
    if (name == "REJECT_STALE_EPOCH") {
        return ReplayVerdict::REJECT_STALE_EPOCH;
    }
    if (name == "REJECT_DUPLICATE") {
        return ReplayVerdict::REJECT_DUPLICATE;
    }
    if (name == "REJECT_BELOW_WINDOW") {
        return ReplayVerdict::REJECT_BELOW_WINDOW;
    }
    // An unknown verdict name in a vector file is a defect, and must not quietly become
    // "accept".
    return ReplayVerdict::REJECT_BELOW_WINDOW;
}

}  // namespace

OBDUCK_TEST(every_committed_replay_sequence_produces_the_recorded_verdicts) {
    const JsonValue document = load_vector("radio_replay_v1.json");
    const JsonValue& sequences = document.at("sequences");
    OBDUCK_CHECK(sequences.size() >= 10);

    for (std::size_t index = 0; index < sequences.size(); index = index + 1) {
        const JsonValue& sequence = sequences.at(index);
        const bool multi_sender = sequence.has("multi_sender");

        ReplayTable table;
        const uint8_t default_src =
            multi_sender ? 0x00 : sequence.at("src_hex").as_bytes_from_hex()[0];

        const JsonValue& steps = sequence.at("steps");
        for (std::size_t step = 0; step < steps.size(); step = step + 1) {
            const JsonValue& entry = steps.at(step);
            const uint8_t src =
                entry.has("src_hex") ? entry.at("src_hex").as_bytes_from_hex()[0] : default_src;
            const uint16_t epoch = static_cast<uint16_t>(entry.at("epoch").as_uint64());
            const uint32_t counter = static_cast<uint32_t>(entry.at("counter").as_uint64());
            const ReplayVerdict expected = verdict_from_name(entry.at("expected").as_string());

            // check() must agree with check_and_update(), so a caller may filter before
            // authenticating and get the same answer.
            OBDUCK_CHECK(table.check(src, epoch, counter) == expected);
            OBDUCK_CHECK(table.check_and_update(src, epoch, counter) == expected);
        }
    }
}

OBDUCK_TEST(the_first_frame_from_an_unknown_sender_is_accepted) {
    ReplayWindow window;
    OBDUCK_CHECK(!window.has_state());
    OBDUCK_CHECK(window.check_and_update(1, 0) == ReplayVerdict::ACCEPT);
    OBDUCK_CHECK(window.has_state());
    OBDUCK_CHECK_EQ(window.highest_epoch(), static_cast<uint16_t>(1));
    OBDUCK_CHECK_EQ(window.highest_counter(), static_cast<uint32_t>(0));
    OBDUCK_CHECK_EQ(window.bitmap(), static_cast<uint64_t>(0));

    // Including a first frame with an arbitrary counter: a receiver that joins mid-stream
    // has no basis to demand counter 0.
    ReplayWindow late_joiner;
    OBDUCK_CHECK(late_joiner.check_and_update(9, 123456) == ReplayVerdict::ACCEPT);
    OBDUCK_CHECK_EQ(late_joiner.highest_counter(), static_cast<uint32_t>(123456));
}

OBDUCK_TEST(the_window_bitmap_records_exactly_the_counters_below_the_highest) {
    ReplayWindow window;
    OBDUCK_CHECK(window.check_and_update(1, 100) == ReplayVerdict::ACCEPT);
    OBDUCK_CHECK_EQ(window.bitmap(), static_cast<uint64_t>(0));

    // 99 is one below the highest, so bit 0.
    OBDUCK_CHECK(window.check_and_update(1, 99) == ReplayVerdict::ACCEPT);
    OBDUCK_CHECK_EQ(window.bitmap(), static_cast<uint64_t>(1));

    // 98 is two below, so bit 1 as well.
    OBDUCK_CHECK(window.check_and_update(1, 98) == ReplayVerdict::ACCEPT);
    OBDUCK_CHECK_EQ(window.bitmap(), static_cast<uint64_t>(3));

    // Advancing by one shifts everything up and records the old highest at bit 0.
    OBDUCK_CHECK(window.check_and_update(1, 101) == ReplayVerdict::ACCEPT);
    OBDUCK_CHECK_EQ(window.highest_counter(), static_cast<uint32_t>(101));
    OBDUCK_CHECK_EQ(window.bitmap(), static_cast<uint64_t>(7));
}

OBDUCK_TEST(a_jump_of_exactly_the_window_width_keeps_only_the_previous_highest) {
    // The shift-by-64 case. A naive implementation writes `bitmap <<= 64`, which is
    // undefined behaviour on a 64-bit type and in practice leaves the bitmap unchanged -
    // silently re-rejecting frames that were never seen, or accepting ones that were.
    ReplayWindow window;
    OBDUCK_CHECK(window.check_and_update(1, 500) == ReplayVerdict::ACCEPT);
    OBDUCK_CHECK(window.check_and_update(1, 499) == ReplayVerdict::ACCEPT);
    OBDUCK_CHECK(window.check_and_update(1, static_cast<uint32_t>(500 + REPLAY_WINDOW_BITS)) == ReplayVerdict::ACCEPT);

    OBDUCK_CHECK_EQ(window.bitmap(), static_cast<uint64_t>(1) << (REPLAY_WINDOW_BITS - 1));
    OBDUCK_CHECK(window.check_and_update(1, 500) == ReplayVerdict::REJECT_DUPLICATE);
    OBDUCK_CHECK(window.check_and_update(1, 499) == ReplayVerdict::REJECT_BELOW_WINDOW);
}

OBDUCK_TEST(a_jump_beyond_the_window_width_clears_the_bitmap_entirely) {
    ReplayWindow window;
    OBDUCK_CHECK(window.check_and_update(1, 10) == ReplayVerdict::ACCEPT);
    OBDUCK_CHECK(window.check_and_update(1, 9) == ReplayVerdict::ACCEPT);
    OBDUCK_CHECK(window.check_and_update(1, static_cast<uint32_t>(10 + REPLAY_WINDOW_BITS + 1)) == ReplayVerdict::ACCEPT);
    OBDUCK_CHECK_EQ(window.bitmap(), static_cast<uint64_t>(0));
}

OBDUCK_TEST(a_rejected_frame_leaves_the_window_byte_for_byte_unchanged) {
    ReplayWindow window;
    OBDUCK_CHECK(window.check_and_update(5, 1000) == ReplayVerdict::ACCEPT);
    OBDUCK_CHECK(window.check_and_update(5, 999) == ReplayVerdict::ACCEPT);

    const uint16_t epoch_before = window.highest_epoch();
    const uint32_t counter_before = window.highest_counter();
    const uint64_t bitmap_before = window.bitmap();

    OBDUCK_CHECK(window.check_and_update(4, 0xFFFFFFFFu) == ReplayVerdict::REJECT_STALE_EPOCH);
    OBDUCK_CHECK(window.check_and_update(5, 999) == ReplayVerdict::REJECT_DUPLICATE);
    OBDUCK_CHECK(window.check_and_update(5, 1) == ReplayVerdict::REJECT_BELOW_WINDOW);

    OBDUCK_CHECK_EQ(window.highest_epoch(), epoch_before);
    OBDUCK_CHECK_EQ(window.highest_counter(), counter_before);
    OBDUCK_CHECK_EQ(window.bitmap(), bitmap_before);
}

OBDUCK_TEST(check_never_mutates_the_window) {
    ReplayWindow window;
    OBDUCK_CHECK(window.check_and_update(1, 50) == ReplayVerdict::ACCEPT);

    for (int repeat = 0; repeat < 5; repeat = repeat + 1) {
        OBDUCK_CHECK(window.check(1, 51) == ReplayVerdict::ACCEPT);
    }
    OBDUCK_CHECK_EQ(window.highest_counter(), static_cast<uint32_t>(50));

    // Only the updating call records it, and then the same value is a duplicate.
    OBDUCK_CHECK(window.check_and_update(1, 51) == ReplayVerdict::ACCEPT);
    OBDUCK_CHECK(window.check(1, 51) == ReplayVerdict::REJECT_DUPLICATE);
}

OBDUCK_TEST(every_one_byte_source_address_has_its_own_independent_window) {
    ReplayTable table;

    for (int src = 0; src <= 255; src = src + 1) {
        OBDUCK_CHECK(table.check_and_update(static_cast<uint8_t>(src), 1, 7) ==
                     ReplayVerdict::ACCEPT);
    }
    for (int src = 0; src <= 255; src = src + 1) {
        OBDUCK_CHECK(table.check_and_update(static_cast<uint8_t>(src), 1, 7) ==
                     ReplayVerdict::REJECT_DUPLICATE);
    }

    OBDUCK_CHECK_EQ(ReplayTable::SENDER_CAPACITY, static_cast<std::size_t>(256));
}

OBDUCK_TEST(resetting_a_sender_forgets_only_that_sender) {
    ReplayTable table;
    OBDUCK_CHECK(table.check_and_update(0x01, 1, 10) == ReplayVerdict::ACCEPT);
    OBDUCK_CHECK(table.check_and_update(0x20, 1, 10) == ReplayVerdict::ACCEPT);

    table.reset(0x01);
    OBDUCK_CHECK(!table.window_for(0x01).has_state());
    OBDUCK_CHECK(table.window_for(0x20).has_state());

    OBDUCK_CHECK(table.check_and_update(0x01, 1, 10) == ReplayVerdict::ACCEPT);
    OBDUCK_CHECK(table.check_and_update(0x20, 1, 10) == ReplayVerdict::REJECT_DUPLICATE);

    table.reset();
    OBDUCK_CHECK(!table.window_for(0x20).has_state());
}

OBDUCK_TEST(a_counter_near_the_top_of_its_range_does_not_overflow_the_delta) {
    // highest - counter is computed in 32 bits. Counters this large are reachable: the
    // sender's ceiling is 0xFFFF0000.
    ReplayWindow window;
    OBDUCK_CHECK(window.check_and_update(1, 0xFFFF0000u) == ReplayVerdict::ACCEPT);
    OBDUCK_CHECK(window.check_and_update(1, 0xFFFF0000u - 1) == ReplayVerdict::ACCEPT);
    OBDUCK_CHECK(window.check_and_update(1, 0xFFFF0000u - 64) == ReplayVerdict::ACCEPT);
    OBDUCK_CHECK(window.check_and_update(1, 0xFFFF0000u - 65) == ReplayVerdict::REJECT_BELOW_WINDOW);
    OBDUCK_CHECK(window.check_and_update(1, 0) == ReplayVerdict::REJECT_BELOW_WINDOW);
}

OBDUCK_TEST(the_committed_corpus_still_carries_the_epoch_advance_cases) {
    // docs/14-wire-format.md widened vector class 6 to require an epoch advance: accepted,
    // window reset, and a counter already seen under the previous epoch accepted again
    // under the new one. A corpus that lost those sequences would still pass the loop above
    // with nothing to say about D-054, so the requirement is named here.
    const JsonValue document = load_vector("radio_replay_v1.json");
    const JsonValue& sequences = document.at("sequences");

    bool saw_reset = false;
    bool saw_unbounded_advance = false;
    bool saw_counter_reused_under_new_epoch = false;

    for (std::size_t index = 0; index < sequences.size(); index = index + 1) {
        const JsonValue& sequence = sequences.at(index);
        const JsonValue& steps = sequence.at("steps");

        uint16_t highest_epoch = 0;
        uint32_t counter_at_highest = 0;
        bool has_state = false;

        for (std::size_t step = 0; step < steps.size(); step = step + 1) {
            const JsonValue& entry = steps.at(step);
            const uint16_t epoch = static_cast<uint16_t>(entry.at("epoch").as_uint64());
            const uint32_t counter = static_cast<uint32_t>(entry.at("counter").as_uint64());
            const std::string expected = entry.at("expected").as_string();

            if (has_state && epoch > highest_epoch && expected == "ACCEPT") {
                saw_reset = true;
                if (epoch - highest_epoch > 1000) {
                    saw_unbounded_advance = true;
                }
                // A counter at or below the one the previous epoch had already recorded,
                // accepted again because the bitmap was cleared.
                if (counter <= counter_at_highest) {
                    saw_counter_reused_under_new_epoch = true;
                }
            }

            if (expected == "ACCEPT") {
                if (!has_state || epoch > highest_epoch || counter > counter_at_highest) {
                    highest_epoch = epoch;
                    counter_at_highest = counter;
                }
                has_state = true;
            }
        }
    }

    OBDUCK_CHECK(saw_reset);
    OBDUCK_CHECK(saw_unbounded_advance);
    OBDUCK_CHECK(saw_counter_reused_under_new_epoch);
}

OBDUCK_TEST(a_higher_epoch_resets_the_window_and_clears_the_counter_bitmap) {
    // D-054. A higher epoch means the sender rebooted, and telling a reboot apart from a
    // replayed recording is the entire reason the receiver tracks the epoch. Rejecting the
    // advance would keep the cost - a flash write per boot, two bytes per frame - and
    // discard the benefit, producing a system where a Hub is never heard again after a
    // power cycle.
    ReplayWindow window;
    OBDUCK_CHECK(window.check_and_update(5, 100) == ReplayVerdict::ACCEPT);
    OBDUCK_CHECK(window.check_and_update(5, 99) == ReplayVerdict::ACCEPT);
    OBDUCK_CHECK(window.check_and_update(5, 98) == ReplayVerdict::ACCEPT);
    OBDUCK_CHECK(window.bitmap() != 0);

    OBDUCK_CHECK(window.check_and_update(6, 98) == ReplayVerdict::ACCEPT);
    OBDUCK_CHECK_EQ(window.highest_epoch(), static_cast<uint16_t>(6));
    OBDUCK_CHECK_EQ(window.highest_counter(), static_cast<uint32_t>(98));

    // Cleared, not shifted. A bitmap carried across the epoch would reject exactly the
    // frames a rebooted sender emits first.
    OBDUCK_CHECK_EQ(window.bitmap(), static_cast<uint64_t>(0));

    // And 99, a duplicate a moment ago, is now simply the next frame.
    OBDUCK_CHECK(window.check_and_update(6, 99) == ReplayVerdict::ACCEPT);
}

OBDUCK_TEST(no_bound_is_placed_on_how_far_the_epoch_may_advance) {
    // A bound was considered and rejected: the threshold would be chosen without field
    // data, and it creates a certain failure - a Gauge left unpowered while the Hub boots
    // daily returns more epochs ahead than any sensible bound and goes permanently deaf.
    const uint16_t jumps[5] = {1, 2, 100, 30000, 65534};

    for (std::size_t index = 0; index < 5; index = index + 1) {
        ReplayWindow window;
        OBDUCK_CHECK(window.check_and_update(1, 4242) == ReplayVerdict::ACCEPT);

        const uint16_t next_epoch = static_cast<uint16_t>(1 + jumps[index]);
        OBDUCK_CHECK(window.check(next_epoch, 0) == ReplayVerdict::ACCEPT);
        OBDUCK_CHECK(window.check_and_update(next_epoch, 0) == ReplayVerdict::ACCEPT);
        OBDUCK_CHECK_EQ(window.highest_epoch(), next_epoch);
        OBDUCK_CHECK_EQ(window.highest_counter(), static_cast<uint32_t>(0));
        OBDUCK_CHECK_EQ(window.bitmap(), static_cast<uint64_t>(0));
    }
}

OBDUCK_TEST(the_first_frame_of_a_new_epoch_is_accepted_with_no_re_proof_before_it) {
    // "No separate re-proof is required first." The advance is accepted on the strength of
    // the frame's own tag; there is no intermediate state in which the sender is known-new
    // but not yet heard, so the very first frame at the new epoch carries data.
    ReplayWindow window;
    OBDUCK_CHECK(window.check_and_update(9, 77) == ReplayVerdict::ACCEPT);

    OBDUCK_CHECK(window.check_and_update(10, 0xFFFF0000u) == ReplayVerdict::ACCEPT);
    OBDUCK_CHECK_EQ(window.highest_counter(), static_cast<uint32_t>(0xFFFF0000u));

    // The fresh window is a whole window, not an unbounded memory.
    OBDUCK_CHECK(window.check_and_update(10, 0xFFFF0000u - REPLAY_WINDOW_BITS) ==
                 ReplayVerdict::ACCEPT);
    OBDUCK_CHECK(window.check_and_update(10, 0xFFFF0000u - REPLAY_WINDOW_BITS - 1) ==
                 ReplayVerdict::REJECT_BELOW_WINDOW);
}

OBDUCK_TEST(an_epoch_advance_that_fails_to_authenticate_never_reaches_the_window) {
    // "A frame whose epoch is higher ... is accepted IF IT AUTHENTICATES." That condition
    // is the whole defence against the residual risk D-054 names, because an unauthenticated
    // epoch jump that reset the window would let anyone deafen a receiver with one forged
    // packet. The component keeps check() and check_and_update() separate so the ordering
    // is the caller's to get right; this is that ordering, written out.
    AeadKey good_key = {};
    AeadKey foreign_key = {};
    for (std::size_t index = 0; index < good_key.size(); index = index + 1) {
        good_key[index] = static_cast<uint8_t>(0x10 + index);
        foreign_key[index] = static_cast<uint8_t>(0x90 + index);
    }

    ReplayTable table;

    // A receive path: open first, and only record the counter once the tag verified.
    // `verdict_out` is written only when the frame authenticated, so a caller cannot read a
    // replay verdict for a frame that never proved it was ours.
    const auto receive = [&table](const AeadKey& key, const uint8_t* frame,
                                  std::size_t frame_length, OpenStatus& status_out,
                                  ReplayVerdict& verdict_out) {
        NetHeader header;
        uint8_t plaintext[obduck::wire::MAX_PLAINTEXT_BYTES] = {};
        std::size_t plaintext_length = 0;
        status_out = open_frame(key, frame, frame_length, header, plaintext, sizeof(plaintext),
                                plaintext_length);
        if (status_out != OpenStatus::OK) {
            return false;
        }
        verdict_out = table.check_and_update(header.src, header.epoch, header.counter);
        return true;
    };

    const uint8_t body[8] = {1, 2, 3, 4, 5, 6, 7, 8};

    NetHeader genuine;
    genuine.src = 0x01;
    genuine.plane = static_cast<uint8_t>(obduck::wire::Plane::RT);
    genuine.epoch = 5;
    genuine.counter = 40;

    uint8_t frame[obduck::wire::MAX_FRAME_BYTES] = {};
    std::size_t frame_length = 0;
    OBDUCK_CHECK(protect_frame(good_key, genuine, body, sizeof(body), frame, sizeof(frame),
                               frame_length) == ProtectStatus::OK);

    OpenStatus status = OpenStatus::OK;
    ReplayVerdict verdict = ReplayVerdict::REJECT_DUPLICATE;
    OBDUCK_CHECK(receive(good_key, frame, frame_length, status, verdict));
    OBDUCK_CHECK(status == OpenStatus::OK);
    OBDUCK_CHECK(verdict == ReplayVerdict::ACCEPT);
    OBDUCK_CHECK_EQ(table.window_for(0x01).highest_epoch(), static_cast<uint16_t>(5));

    // A forged frame claiming a far higher epoch, sealed under a key the project does not
    // hold. It must not move the window one bit.
    NetHeader forged = genuine;
    forged.epoch = 60000;
    forged.counter = 0;

    uint8_t forged_frame[obduck::wire::MAX_FRAME_BYTES] = {};
    std::size_t forged_length = 0;
    OBDUCK_CHECK(protect_frame(foreign_key, forged, body, sizeof(body), forged_frame,
                               sizeof(forged_frame), forged_length) == ProtectStatus::OK);

    OBDUCK_CHECK(!receive(good_key, forged_frame, forged_length, status, verdict));
    OBDUCK_CHECK(status == OpenStatus::AUTH_FAILED);
    OBDUCK_CHECK_EQ(table.window_for(0x01).highest_epoch(), static_cast<uint16_t>(5));
    OBDUCK_CHECK_EQ(table.window_for(0x01).highest_counter(), static_cast<uint32_t>(40));

    // The genuine sender is still heard, at its own epoch and at a later one.
    NetHeader next = genuine;
    next.counter = 41;
    OBDUCK_CHECK(protect_frame(good_key, next, body, sizeof(body), frame, sizeof(frame),
                               frame_length) == ProtectStatus::OK);
    OBDUCK_CHECK(receive(good_key, frame, frame_length, status, verdict));
    OBDUCK_CHECK(verdict == ReplayVerdict::ACCEPT);

    NetHeader rebooted = genuine;
    rebooted.epoch = 6;
    rebooted.counter = 0;
    OBDUCK_CHECK(protect_frame(good_key, rebooted, body, sizeof(body), frame, sizeof(frame),
                               frame_length) == ProtectStatus::OK);
    OBDUCK_CHECK(receive(good_key, frame, frame_length, status, verdict));
    OBDUCK_CHECK(verdict == ReplayVerdict::ACCEPT);
    OBDUCK_CHECK_EQ(table.window_for(0x01).highest_epoch(), static_cast<uint16_t>(6));
    OBDUCK_CHECK_EQ(table.window_for(0x01).bitmap(), static_cast<uint64_t>(0));
}
