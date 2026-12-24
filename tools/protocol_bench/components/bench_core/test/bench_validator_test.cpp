// Role B's validator: every check rollout/PROTOCOL-BENCH.md names for broadcast streaming,
// driven with frames role A's own code builds.

#include "obduck/bench/validator.hpp"

#include "obduck/bench/bench.hpp"
#include "obduck/bench/vector_corpus.hpp"

#include "obduck_test.hpp"

#include <cstring>
#include <string>
#include <vector>

namespace {

using obduck::bench::BuiltFrame;
using obduck::bench::ChannelTally;
using obduck::bench::Record;
using obduck::bench::RecordKind;
using obduck::bench::RecordSink;
using obduck::bench::Shape;
using obduck::bench::Validator;
using obduck::radio_session::RejectInfo;
using obduck::radio_session::RejectReason;
using obduck::radio_session::RxMeta;
using obduck::wire::RtReader;

struct Collected : public RecordSink {
    void emit(const Record& record) override {
        records.push_back(record);
    }
    std::size_t count(RecordKind kind) const {
        std::size_t total = 0;
        for (const Record& record : records) {
            if (record.kind == kind) {
                total = total + 1;
            }
        }
        return total;
    }
    std::vector<Record> records;
};

obduck::beacon::ProjectExpectation expectation() {
    namespace corpus = obduck::bench::corpus;
    obduck::beacon::ProjectExpectation result;
    std::memcpy(result.project_id.data(), corpus::IDENTITY_PROJECT_ID, 16);
    std::memcpy(result.hub_device_id.data(), corpus::IDENTITY_HUB_DEVICE_ID, 16);
    result.project_revision = corpus::IDENTITY_PROJECT_REVISION;
    std::memcpy(result.signal_dictionary_sha256.data(), corpus::IDENTITY_DICTIONARY_SHA256, 32);
    result.espnow_channel = corpus::IDENTITY_CHANNEL;
    return result;
}

obduck::beacon::ProjectBeacon reference_project_beacon() {
    const auto& item = obduck::bench::corpus::BEACON_CASES[0];
    obduck::beacon::ProjectBeacon body;
    obduck::beacon::decode_project_beacon(item.body.data, item.body.length, body);
    return body;
}

obduck::beacon::StatusBeacon reference_status_beacon() {
    const auto& item = obduck::bench::corpus::BEACON_CASES[1];
    obduck::beacon::StatusBeacon body;
    obduck::beacon::decode_status_beacon(item.body.data, item.body.length, body);
    return body;
}

// A validator wired the way role B wires it.
struct Rig {
    Collected sink;
    Validator validator{sink, expectation()};
    uint8_t body[obduck::wire::MAX_PLAINTEXT_BYTES] = {};
    std::size_t body_length = 0;

    Rig() {
        const auto& project = obduck::bench::corpus::BEACON_CASES[0];
        validator.set_project_reference(project.body.data, project.body.length);
        validator.set_status_reference(reference_status_beacon());
    }

    RxMeta meta(uint32_t counter, uint16_t epoch = 1) const {
        RxMeta result;
        result.header.src = obduck::bench::ADDRESS_A;
        result.header.plane = static_cast<uint8_t>(obduck::wire::Plane::RT);
        result.header.epoch = epoch;
        result.header.counter = counter;
        result.frame_bytes = obduck::wire::rt_frame_bytes(body_length);
        return result;
    }

    // Builds role A's frame, lets a test damage it, and hands it to the validator.
    template <typename Damage>
    void deliver(Shape shape, uint64_t t_us, uint32_t index, int64_t rx_us, uint32_t counter,
                 Damage damage, uint16_t epoch = 1) {
        BuiltFrame frame;
        obduck::bench::build_frame(shape, t_us, index, frame);
        obduck::bench::encode_frame(frame, body, sizeof(body), body_length);
        damage(body, body_length);
        RtReader reader;
        if (reader.parse(body, body_length) != obduck::wire::RtDecodeStatus::OK) {
            return;
        }
        validator.on_rt(rx_us, -40, meta(counter, epoch), reader);
    }

    void deliver(Shape shape, uint64_t t_us, uint32_t index, int64_t rx_us, uint32_t counter) {
        deliver(shape, t_us, index, rx_us, counter, [](uint8_t*, std::size_t) {});
    }
};

// 60 Hz in microseconds, the bench's rate of record.
constexpr int64_t PERIOD_60HZ_US = 16667;

OBDUCK_TEST(frames_built_by_role_a_pass_every_check) {
    Rig rig;
    for (uint32_t index = 0; index < 120; index = index + 1) {
        const int64_t now = 1000000 + static_cast<int64_t>(index) * PERIOD_60HZ_US;
        rig.deliver(Shape::TELEMETRY, static_cast<uint64_t>(now) - 3000, index, now, index);
    }
    const auto& totals = rig.validator.totals();
    OBDUCK_CHECK_EQ(totals.rt_frames, static_cast<uint32_t>(120));
    OBDUCK_CHECK_EQ(totals.telemetry_frames, static_cast<uint32_t>(120));
    OBDUCK_CHECK_EQ(totals.value_errors, static_cast<uint32_t>(0));
    OBDUCK_CHECK_EQ(totals.age_errors, static_cast<uint32_t>(0));
    OBDUCK_CHECK_EQ(totals.binding_errors, static_cast<uint32_t>(0));
    OBDUCK_CHECK_EQ(totals.structure_errors, static_cast<uint32_t>(0));
    OBDUCK_CHECK_EQ(totals.sequence_gaps, static_cast<uint32_t>(0));
    OBDUCK_CHECK_EQ(rig.sink.count(RecordKind::RX), static_cast<std::size_t>(120));
    for (const Record& record : rig.sink.records) {
        if (record.kind == RecordKind::RX) {
            OBDUCK_CHECK_EQ(record.flag, static_cast<uint8_t>(1));
        }
    }
}

OBDUCK_TEST(every_size_shape_passes_every_check) {
    Rig rig;
    const Shape shapes[] = {Shape::ZERO, Shape::ONE, Shape::EIGHT, Shape::SIXTEEN,
                            Shape::SIXTEEN_THREE, Shape::WORST, Shape::MAX_FRAME};
    uint32_t counter = 0;
    for (const Shape shape : shapes) {
        rig.deliver(shape, 5000000 + counter * 1000, counter, 5000000 + counter * 1000, counter);
        counter = counter + 1;
    }
    OBDUCK_CHECK_EQ(rig.validator.totals().shape_frames, static_cast<uint32_t>(7));
    OBDUCK_CHECK_EQ(rig.validator.totals().value_errors, static_cast<uint32_t>(0));
    OBDUCK_CHECK_EQ(rig.validator.totals().structure_errors, static_cast<uint32_t>(0));
}

OBDUCK_TEST(a_value_that_arrives_changed_is_counted_and_flagged) {
    Rig rig;
    rig.deliver(Shape::SIXTEEN, 2000000, 0, 2000000, 0, [](uint8_t* body, std::size_t) {
        // The first value's lowest mantissa byte.
        body[9 + 4] = static_cast<uint8_t>(body[9 + 4] ^ 0x01);
    });
    OBDUCK_CHECK_EQ(rig.validator.totals().value_errors, static_cast<uint32_t>(1));
    OBDUCK_CHECK_EQ(rig.sink.records.back().flag, static_cast<uint8_t>(0));
}

OBDUCK_TEST(an_age_that_arrives_changed_is_counted) {
    Rig rig;
    rig.deliver(Shape::ONE, 2000000, 0, 2000000, 0, [](uint8_t* body, std::size_t) {
        body[9] = static_cast<uint8_t>(body[9] + 1);
    });
    OBDUCK_CHECK_EQ(rig.validator.totals().age_errors, static_cast<uint32_t>(1));
}

OBDUCK_TEST(another_dictionary_or_an_undeclared_topic_is_a_binding_error) {
    Rig rig;
    rig.deliver(Shape::ONE, 2000000, 0, 2000000, 0, [](uint8_t* body, std::size_t) { body[0] = 9; });
    rig.deliver(Shape::ONE, 2001000, 1, 2001000, 1, [](uint8_t* body, std::size_t) { body[1] = 7; });
    OBDUCK_CHECK_EQ(rig.validator.totals().binding_errors, static_cast<uint32_t>(2));
    OBDUCK_CHECK_EQ(rig.validator.totals().value_errors, static_cast<uint32_t>(0));
}

OBDUCK_TEST(a_telemetry_group_outside_every_declared_group_is_a_structure_error) {
    Rig rig;
    // A well-formed frame whose first group reaches into the second declared group: D-063
    // identifies a group by membership, and this one has none.
    BuiltFrame frame;
    obduck::bench::build_frame(Shape::TELEMETRY, 3000000, 0, frame);
    frame.groups[0].present = static_cast<uint16_t>(frame.groups[0].present | 0x0040);
    frame.groups[0].values[6] = obduck::bench::expected_value(3000000, 6);
    frame.groups[1].present = static_cast<uint16_t>(frame.groups[1].present & ~0x0040);
    obduck::bench::encode_frame(frame, rig.body, sizeof(rig.body), rig.body_length);
    RtReader reader;
    OBDUCK_CHECK(reader.parse(rig.body, rig.body_length) == obduck::wire::RtDecodeStatus::OK);
    rig.validator.on_rt(3000000, -40, rig.meta(0), reader);

    OBDUCK_CHECK_EQ(rig.validator.totals().structure_errors, static_cast<uint32_t>(1));
    OBDUCK_CHECK_EQ(rig.sink.records.back().flag, static_cast<uint8_t>(0));

    // Two groups claiming the same slot.
    obduck::bench::build_frame(Shape::SIXTEEN_THREE, 3001000, 1, frame);
    frame.groups[1].present = static_cast<uint16_t>(frame.groups[1].present | 0x0001);
    frame.groups[1].values[0] = obduck::bench::expected_value(3001000, 0);
    obduck::bench::encode_frame(frame, rig.body, sizeof(rig.body), rig.body_length);
    OBDUCK_CHECK(reader.parse(rig.body, rig.body_length) == obduck::wire::RtDecodeStatus::OK);
    rig.validator.on_rt(3001000, -40, rig.meta(1), reader);
    OBDUCK_CHECK_EQ(rig.validator.totals().structure_errors, static_cast<uint32_t>(2));
}

OBDUCK_TEST(the_counter_is_one_sequence_and_its_gaps_reorders_and_epoch_changes_are_counted) {
    Rig rig;
    rig.deliver(Shape::ONE, 1000, 0, 1000, 0);
    rig.deliver(Shape::ONE, 2000, 1, 2000, 1);
    obduck::radio_session::RxMeta beacon_meta = rig.meta(2);
    beacon_meta.header.plane = static_cast<uint8_t>(obduck::wire::Plane::BEACON);
    rig.validator.on_project_beacon(2500, -40, beacon_meta, reference_project_beacon());
    rig.deliver(Shape::ONE, 3000, 2, 3000, 6);
    rig.deliver(Shape::ONE, 4000, 3, 4000, 5);
    rig.deliver(Shape::ONE, 5000, 4, 5000, 9);
    rig.deliver(Shape::ONE, 6000, 5, 6000, 0, [](uint8_t*, std::size_t) {}, 2);

    const auto& totals = rig.validator.totals();
    // 2 -> 6 skips 3, 4, 5; 5 arrives late; 6 -> 9 skips 7, 8.
    OBDUCK_CHECK_EQ(totals.sequence_gaps, static_cast<uint32_t>(2));
    OBDUCK_CHECK_EQ(totals.missing_frames, static_cast<uint32_t>(5));
    OBDUCK_CHECK_EQ(totals.largest_gap, static_cast<uint32_t>(3));
    OBDUCK_CHECK_EQ(totals.reordered, static_cast<uint32_t>(1));
    OBDUCK_CHECK_EQ(totals.epoch_changes, static_cast<uint32_t>(1));
}

OBDUCK_TEST(role_as_ctl_frames_take_their_place_in_the_sequence_and_are_not_counted_lost) {
    // Role A's ctl answers to role B spend counters from the same sequence as its RT. Told of
    // them, the validator sees no gap; a ctl frame from another sender changes nothing.
    Rig rig;
    rig.deliver(Shape::ONE, 1000, 0, 1000, 0);
    obduck::radio_session::RxMeta ctl = rig.meta(1);
    ctl.header.plane = static_cast<uint8_t>(obduck::wire::Plane::CTL);
    ctl.header.dst = obduck::bench::ADDRESS_B;
    rig.validator.on_ctl(ctl);
    ctl.header.counter = 2;
    rig.validator.on_ctl(ctl);
    obduck::radio_session::RxMeta stranger = ctl;
    stranger.header.src = 0x20;
    stranger.header.counter = 40;
    rig.validator.on_ctl(stranger);
    rig.deliver(Shape::ONE, 4000, 1, 4000, 3);
    // A ctl frame lost on the way is a gap like any other.
    rig.deliver(Shape::ONE, 5000, 2, 5000, 5);

    const auto& totals = rig.validator.totals();
    OBDUCK_CHECK_EQ(totals.sequence_gaps, static_cast<uint32_t>(1));
    OBDUCK_CHECK_EQ(totals.missing_frames, static_cast<uint32_t>(1));
    OBDUCK_CHECK_EQ(totals.reordered, static_cast<uint32_t>(0));
    // Nothing about a ctl frame is a per-frame record of its own.
    OBDUCK_CHECK_EQ(rig.sink.count(RecordKind::RX), static_cast<std::size_t>(3));
    OBDUCK_CHECK_EQ(rig.sink.records.size(), static_cast<std::size_t>(3));
}

OBDUCK_TEST(inter_arrival_maximum_and_long_gaps_are_tracked) {
    Rig rig;
    rig.deliver(Shape::ONE, 0, 0, 1000000, 0);
    rig.deliver(Shape::ONE, 0, 1, 1016667, 1);
    rig.deliver(Shape::ONE, 0, 2, 1150000, 2);
    rig.deliver(Shape::ONE, 0, 3, 1750000, 3);
    const auto& totals = rig.validator.totals();
    OBDUCK_CHECK_EQ(totals.max_interarrival_us, static_cast<int64_t>(600000));
    OBDUCK_CHECK_EQ(totals.interarrival_over_100ms, static_cast<uint32_t>(2));
    OBDUCK_CHECK_EQ(totals.interarrival_over_500ms, static_cast<uint32_t>(1));
}

OBDUCK_TEST(each_declared_group_goes_stale_on_its_own_max_age_once_frames_stop) {
    Rig rig;
    int64_t now = 10000000;
    uint32_t index = 0;
    for (; index < 60; index = index + 1) {
        now = 10000000 + static_cast<int64_t>(index) * PERIOD_60HZ_US;
        rig.deliver(Shape::TELEMETRY, static_cast<uint64_t>(now), index, now, index);
        rig.validator.tick(now);
    }
    OBDUCK_CHECK_EQ(rig.sink.count(RecordKind::STALE), static_cast<std::size_t>(0));
    const int64_t last_frame = now;

    // Frames stop. Tick every 5 ms for three seconds.
    for (int64_t tick = last_frame; tick < last_frame + 3000000; tick = tick + 5000) {
        rig.validator.tick(tick);
    }

    std::vector<Record> stale;
    for (const Record& record : rig.sink.records) {
        if (record.kind == RecordKind::STALE) {
            stale.push_back(record);
        }
    }
    OBDUCK_CHECK_EQ(stale.size(), static_cast<std::size_t>(3));
    OBDUCK_CHECK_EQ(rig.validator.totals().stale_events, static_cast<uint32_t>(3));
    // The fast group first, within its 100 ms bound of the last frame; the slow group last,
    // within 2000 ms. Each detection is at most one tick late.
    OBDUCK_CHECK_EQ(stale[0].code, static_cast<uint8_t>(0));
    OBDUCK_CHECK(stale[0].span_ms[0] <= 100);
    OBDUCK_CHECK_EQ(stale[2].code, static_cast<uint8_t>(2));
    OBDUCK_CHECK(stale[2].span_ms[0] <= 2000);
    for (const Record& record : stale) {
        OBDUCK_CHECK(record.span_ms[1] <= 5);
    }

    // Frames resume: every group that went stale is reported fresh once its group arrives.
    now = last_frame + 3000000;
    rig.deliver(Shape::TELEMETRY, static_cast<uint64_t>(now), 0, now, index);
    rig.validator.tick(now);
    OBDUCK_CHECK_EQ(rig.sink.count(RecordKind::FRESH), static_cast<std::size_t>(3));
}

OBDUCK_TEST(a_group_reported_with_the_unknown_age_is_stale_at_once) {
    Rig rig;
    // An instant where the slow group's age is 0xFFFF.
    const uint64_t t_us = 101ull * 1000ull * 7ull;
    rig.deliver(Shape::TELEMETRY, t_us, 0, 5000000, 0);
    rig.validator.tick(5000001);
    bool slow_stale = false;
    for (const Record& record : rig.sink.records) {
        if (record.kind == RecordKind::STALE && record.code == 2) {
            slow_stale = true;
        }
    }
    OBDUCK_CHECK(slow_stale);
}

OBDUCK_TEST(the_project_beacon_is_byte_exact_and_a_candidate) {
    Rig rig;
    obduck::radio_session::RxMeta beacon_meta = rig.meta(0);
    rig.validator.on_project_beacon(1000, -40, beacon_meta, reference_project_beacon());
    OBDUCK_CHECK_EQ(rig.validator.totals().project_beacons, static_cast<uint32_t>(1));
    OBDUCK_CHECK_EQ(rig.validator.totals().project_not_exact, static_cast<uint32_t>(0));
    OBDUCK_CHECK_EQ(rig.validator.totals().project_not_candidate, static_cast<uint32_t>(0));
    OBDUCK_CHECK_EQ(rig.sink.records.back().flag, static_cast<uint8_t>(1));

    obduck::beacon::ProjectBeacon other = reference_project_beacon();
    other.hub_device_id[0] = static_cast<uint8_t>(other.hub_device_id[0] ^ 0x01);
    rig.validator.on_project_beacon(2000, -40, rig.meta(1), other);
    OBDUCK_CHECK_EQ(rig.validator.totals().project_not_exact, static_cast<uint32_t>(1));
    OBDUCK_CHECK_EQ(rig.validator.totals().project_not_candidate, static_cast<uint32_t>(1));
}

OBDUCK_TEST(status_beacons_are_timed_and_a_burst_beyond_the_limit_is_counted) {
    Rig rig;
    obduck::beacon::StatusBeacon status = reference_status_beacon();
    uint32_t counter = 0;
    // Periodic at 1 s.
    for (int64_t second = 0; second < 3; second = second + 1) {
        rig.validator.on_status_beacon(second * 1000000, -40, rig.meta(counter++), status);
    }
    OBDUCK_CHECK_EQ(rig.validator.totals().status_immediate, static_cast<uint32_t>(0));
    OBDUCK_CHECK_EQ(rig.validator.totals().status_rate_violations, static_cast<uint32_t>(0));

    // One periodic and five immediate inside a second is the limit; a sixth immediate
    // breaks it.
    const int64_t base = 3000000;
    for (int64_t index = 0; index < 7; index = index + 1) {
        rig.validator.on_status_beacon(base + index * 100000, -40, rig.meta(counter++), status);
    }
    OBDUCK_CHECK_EQ(rig.validator.totals().status_immediate, static_cast<uint32_t>(6));
    OBDUCK_CHECK_EQ(rig.validator.totals().status_rate_violations, static_cast<uint32_t>(1));

    // A two-second silence is a missed periodic beacon.
    rig.validator.on_status_beacon(base + 600000 + 2000000, -40, rig.meta(counter++), status);
    OBDUCK_CHECK_EQ(rig.validator.totals().status_interval_over_1500ms, static_cast<uint32_t>(1));
}

OBDUCK_TEST(telemetry_after_the_status_beacon_says_streaming_stopped_is_counted) {
    Rig rig;
    obduck::beacon::StatusBeacon status = reference_status_beacon();
    status.status_flags = 0;
    rig.validator.on_status_beacon(1000000, -40, rig.meta(0), status);
    OBDUCK_CHECK(!rig.validator.streaming());

    // In flight when it stopped: tolerated.
    rig.deliver(Shape::TELEMETRY, 1050000, 0, 1050000, 1);
    OBDUCK_CHECK_EQ(rig.validator.totals().rt_while_stopped, static_cast<uint32_t>(0));
    // Long after: counted.
    rig.deliver(Shape::TELEMETRY, 1300000, 1, 1300000, 2);
    OBDUCK_CHECK_EQ(rig.validator.totals().rt_while_stopped, static_cast<uint32_t>(1));
}

OBDUCK_TEST(every_refusal_is_counted_by_reason_and_recorded) {
    Rig rig;
    RejectInfo info;
    info.reason = RejectReason::BAD_TAG;
    info.header_parsed = true;
    info.header.counter = 44;
    rig.validator.on_reject(100, info);
    info.reason = RejectReason::REPLAY;
    rig.validator.on_reject(200, info);
    rig.validator.on_reject(300, info);

    const auto& totals = rig.validator.totals();
    OBDUCK_CHECK_EQ(totals.rejected[static_cast<std::size_t>(RejectReason::BAD_TAG)],
                    static_cast<uint32_t>(1));
    OBDUCK_CHECK_EQ(totals.rejected[static_cast<std::size_t>(RejectReason::REPLAY)],
                    static_cast<uint32_t>(2));
    OBDUCK_CHECK_EQ(rig.sink.count(RecordKind::REJECT), static_cast<std::size_t>(3));
    OBDUCK_CHECK_EQ(rig.sink.records[0].counter, static_cast<uint32_t>(44));
}

OBDUCK_TEST(probes_are_tallied_for_the_channel_being_dwelt_on) {
    Rig rig;
    rig.validator.begin_channel(3);
    uint32_t counter = 0;
    const uint32_t sequences[] = {10, 11, 13, 14};
    for (const uint32_t sequence : sequences) {
        BuiltFrame frame;
        obduck::bench::build_probe(3, sequence, 1000, frame);
        obduck::bench::encode_frame(frame, rig.body, sizeof(rig.body), rig.body_length);
        RtReader reader;
        reader.parse(rig.body, rig.body_length);
        rig.validator.on_rt(1000 + counter, -30 - static_cast<int32_t>(counter), rig.meta(counter), reader);
        counter = counter + 1;
    }
    // A probe sent on channel 4 that leaked into channel 3.
    BuiltFrame leaked;
    obduck::bench::build_probe(4, 99, 1000, leaked);
    obduck::bench::encode_frame(leaked, rig.body, sizeof(rig.body), rig.body_length);
    RtReader reader;
    reader.parse(rig.body, rig.body_length);
    rig.validator.on_rt(2000, -80, rig.meta(counter), reader);

    const ChannelTally tally = rig.validator.begin_channel(4);
    OBDUCK_CHECK_EQ(tally.channel, static_cast<uint8_t>(3));
    OBDUCK_CHECK_EQ(tally.received, static_cast<uint32_t>(4));
    OBDUCK_CHECK_EQ(tally.expected(), static_cast<uint32_t>(5));
    OBDUCK_CHECK_EQ(tally.other_channel, static_cast<uint32_t>(1));
    OBDUCK_CHECK_EQ(tally.rssi_max, static_cast<int32_t>(-30));
    OBDUCK_CHECK_EQ(tally.rssi_min, static_cast<int32_t>(-33));
    OBDUCK_CHECK_EQ(rig.validator.totals().probe_frames, static_cast<uint32_t>(5));
}

uint32_t g_cycles = 0;

uint32_t stepping_clock() {
    g_cycles = g_cycles + 160;
    return g_cycles;
}

OBDUCK_TEST(an_installed_clock_times_the_validators_own_checks) {
    Rig rig;
    rig.validator.set_cycles_per_us(160);
    rig.validator.set_cycle_clock(&stepping_clock);
    rig.deliver(Shape::SIXTEEN, 1000, 0, 1000, 0);
    OBDUCK_CHECK_EQ(rig.sink.records.back().stage_ns[2], static_cast<uint32_t>(1000));
}

OBDUCK_TEST(cycles_convert_to_nanoseconds) {
    OBDUCK_CHECK_EQ(obduck::bench::cycles_to_ns(160, 160), static_cast<uint32_t>(1000));
    OBDUCK_CHECK_EQ(obduck::bench::cycles_to_ns(240, 240), static_cast<uint32_t>(1000));
    OBDUCK_CHECK_EQ(obduck::bench::cycles_to_ns(1, 160), static_cast<uint32_t>(6));
    OBDUCK_CHECK_EQ(obduck::bench::cycles_to_ns(1000, 0), static_cast<uint32_t>(0));
}

}  // namespace
