// The bench's own logic: what role A publishes, how faults reach the radio, the record
// format the host tool parses, the microbenchmarks and the console commands.

#include "obduck/bench/bench.hpp"
#include "obduck/bench/command.hpp"
#include "obduck/bench/fault_link.hpp"
#include "obduck/bench/microbench.hpp"
#include "obduck/bench/records.hpp"
#include "obduck/bench/ring.hpp"
#include "obduck/bench/vector_corpus.hpp"

#include "obduck/epoch_store/epoch_store.hpp"
#include "obduck/link_loopback/link_loopback.hpp"
#include "obduck/radio_session/radio_session.hpp"

#include "obduck_test.hpp"

#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace {

using obduck::bench::BenchCase;
using obduck::bench::BuiltFrame;
using obduck::bench::Command;
using obduck::bench::CommandKind;
using obduck::bench::FaultLink;
using obduck::bench::FaultMode;
using obduck::bench::ParseResult;
using obduck::bench::Record;
using obduck::bench::RecordKind;
using obduck::bench::Shape;
using obduck::radio_session::RadioSession;
using obduck::radio_session::RejectReason;

std::size_t frame_bytes_for(Shape shape, uint32_t index = 0) {
    BuiltFrame frame;
    obduck::bench::build_frame(shape, 4242000, index, frame);
    uint8_t body[obduck::wire::MAX_PLAINTEXT_BYTES] = {};
    std::size_t length = 0;
    if (!obduck::bench::encode_frame(frame, body, sizeof(body), length)) {
        return 0;
    }
    return obduck::wire::rt_frame_bytes(length);
}

uint32_t bits(float value) {
    uint32_t result = 0;
    std::memcpy(&result, &value, sizeof(result));
    return result;
}

// ---------------------------------------------------------------------------------------
// What role A publishes
// ---------------------------------------------------------------------------------------

OBDUCK_TEST(each_shape_has_the_protected_size_the_documents_state) {
    OBDUCK_CHECK_EQ(frame_bytes_for(Shape::ZERO), static_cast<std::size_t>(37));
    OBDUCK_CHECK_EQ(frame_bytes_for(Shape::ONE), static_cast<std::size_t>(45));
    OBDUCK_CHECK_EQ(frame_bytes_for(Shape::EIGHT), static_cast<std::size_t>(73));
    // docs/14: one group of sixteen is 105 bytes, three groups 113.
    OBDUCK_CHECK_EQ(frame_bytes_for(Shape::SIXTEEN), static_cast<std::size_t>(105));
    OBDUCK_CHECK_EQ(frame_bytes_for(Shape::SIXTEEN_THREE), static_cast<std::size_t>(113));
    OBDUCK_CHECK_EQ(frame_bytes_for(Shape::WORST), static_cast<std::size_t>(133));
    // ESP-NOW v1's ceiling, exactly.
    OBDUCK_CHECK_EQ(frame_bytes_for(Shape::MAX_FRAME), static_cast<std::size_t>(250));
}

OBDUCK_TEST(the_telemetry_stream_sends_each_group_at_its_own_rate) {
    // Frame 0 carries all three groups; frame 1 only the fast one; frame 3 fast and medium.
    OBDUCK_CHECK_EQ(frame_bytes_for(Shape::TELEMETRY, 0), static_cast<std::size_t>(113));
    OBDUCK_CHECK_EQ(frame_bytes_for(Shape::TELEMETRY, 1), static_cast<std::size_t>(65));
    OBDUCK_CHECK_EQ(frame_bytes_for(Shape::TELEMETRY, 3), static_cast<std::size_t>(93));

    BuiltFrame frame;
    obduck::bench::build_frame(Shape::TELEMETRY, 1000, 15, frame);
    OBDUCK_CHECK_EQ(frame.header.topic_id, obduck::bench::TOPIC_TELEMETRY);
    OBDUCK_CHECK_EQ(frame.group_count, static_cast<std::size_t>(3));
    for (std::size_t index = 0; index < frame.group_count; index = index + 1) {
        OBDUCK_CHECK_EQ(obduck::bench::declared_group_for(frame.groups[index].present),
                        static_cast<int>(index));
    }
}

OBDUCK_TEST(the_special_floats_land_on_their_slots_at_their_instants) {
    OBDUCK_CHECK(std::isnan(obduck::bench::expected_value(97000, 15)));
    OBDUCK_CHECK(std::isinf(obduck::bench::expected_value(89000, 14)));
    OBDUCK_CHECK_EQ(bits(obduck::bench::expected_value(83000, 13)), static_cast<uint32_t>(0x80000000u));
    // Elsewhere a ramp, exact in binary32.
    OBDUCK_CHECK_EQ(obduck::bench::expected_value(12345000, 3), 12345.75f);
    OBDUCK_CHECK(!std::isnan(obduck::bench::expected_value(97000, 14)));
}

OBDUCK_TEST(ages_stay_inside_a_quarter_of_the_bound_except_the_unknown_sentinel) {
    for (uint64_t ms = 0; ms < 5000; ms = ms + 7) {
        for (std::size_t group = 0; group < obduck::bench::TELEMETRY_GROUP_COUNT; group = group + 1) {
            const auto& declared = obduck::bench::TELEMETRY_GROUPS[group];
            const uint16_t age = obduck::bench::expected_age(
                ms * 1000, obduck::bench::lowest_slot(declared.members), declared.max_age_ms);
            if (age == obduck::wire::RT_AGE_STALE_UNKNOWN) {
                OBDUCK_CHECK_EQ(group, static_cast<std::size_t>(2));
                OBDUCK_CHECK_EQ(ms % 101, static_cast<uint64_t>(0));
                continue;
            }
            OBDUCK_CHECK(age <= declared.max_age_ms / 4);
        }
    }
}

OBDUCK_TEST(a_group_belongs_to_the_declared_group_that_contains_all_its_slots) {
    OBDUCK_CHECK_EQ(obduck::bench::declared_group_for(0x003F), 0);
    OBDUCK_CHECK_EQ(obduck::bench::declared_group_for(0x0005), 0);
    OBDUCK_CHECK_EQ(obduck::bench::declared_group_for(0x0FC0), 1);
    OBDUCK_CHECK_EQ(obduck::bench::declared_group_for(0xC000), 2);
    OBDUCK_CHECK_EQ(obduck::bench::declared_group_for(0x0040 | 0x0020), -1);
    OBDUCK_CHECK_EQ(obduck::bench::declared_group_for(0x0000), -1);
}

OBDUCK_TEST(shape_names_round_trip) {
    for (uint8_t index = 0; index < obduck::bench::SHAPE_COUNT; index = index + 1) {
        const Shape shape = static_cast<Shape>(index);
        Shape parsed = Shape::TELEMETRY;
        OBDUCK_CHECK(obduck::bench::shape_from_name(obduck::bench::shape_name(shape), parsed));
        OBDUCK_CHECK(parsed == shape);
    }
    Shape ignored = Shape::TELEMETRY;
    OBDUCK_CHECK(!obduck::bench::shape_from_name("seventeen", ignored));
}

// ---------------------------------------------------------------------------------------
// Records: the format bench.py parses
// ---------------------------------------------------------------------------------------

std::string formatted(const Record& record) {
    char line[obduck::bench::RECORD_LINE_BYTES] = {};
    const std::size_t length = obduck::bench::format_record(record, line, sizeof(line));
    return std::string(line, length);
}

OBDUCK_TEST(a_tx_record_has_its_pinned_text) {
    Record record;
    record.kind = RecordKind::TX;
    record.time_us = 1234567;
    record.plane = 1;
    record.epoch = 3;
    record.counter = 99;
    record.frame_bytes = 113;
    record.stage_ns[0] = 4100;
    record.stage_ns[1] = 52000;
    record.stage_ns[2] = 9000;
    record.code = static_cast<uint8_t>(obduck::radio_session::SendStatus::OK);
    OBDUCK_CHECK_EQ(formatted(record),
                    std::string("OBB1 tx t=1234567 plane=rt e=3 c=99 sz=113 enc=4100 seal=52000 "
                                "link=9000 st=OK\n"));
}

OBDUCK_TEST(an_rx_record_has_its_pinned_text) {
    Record record;
    record.kind = RecordKind::RX;
    record.time_us = 77;
    record.epoch = 2;
    record.counter = 5;
    record.frame_bytes = 65;
    record.topic = 1;
    record.groups = 1;
    record.sender_t_us = 281474976710655ull;
    record.stage_ns[0] = 30000;
    record.stage_ns[1] = 2000;
    record.stage_ns[2] = 1500;
    record.rssi = -47;
    record.flag = 1;
    OBDUCK_CHECK_EQ(formatted(record),
                    std::string("OBB1 rx t=77 e=2 c=5 sz=65 topic=1 g=1 tus=281474976710655 "
                                "open=30000 dec=2000 val=1500 rssi=-47 ok=1\n"));
}

OBDUCK_TEST(reject_beacon_stale_and_fresh_records_name_their_codes) {
    Record reject;
    reject.kind = RecordKind::REJECT;
    reject.time_us = 5;
    reject.code = static_cast<uint8_t>(RejectReason::STALE_EPOCH);
    reject.flag = 1;
    reject.plane = 1;
    reject.epoch = 4;
    reject.counter = 6;
    reject.frame_bytes = 65;
    OBDUCK_CHECK_EQ(formatted(reject),
                    std::string("OBB1 rej t=5 reason=STALE_EPOCH hdr=1 plane=rt e=4 c=6 sz=65\n"));

    Record noise = reject;
    noise.code = static_cast<uint8_t>(RejectReason::NOT_OURS);
    noise.flag = 0;
    OBDUCK_CHECK_EQ(formatted(noise), std::string("OBB1 rej t=5 reason=NOT_OURS hdr=0 sz=65\n"));

    Record beacon;
    beacon.kind = RecordKind::BEACON;
    beacon.time_us = 9;
    beacon.code = obduck::beacon::KIND_PROJECT_BEACON;
    beacon.detail = static_cast<uint16_t>(obduck::beacon::ProjectBeaconVerdict::CANDIDATE_HUB);
    beacon.flag = 1;
    beacon.rssi = -50;
    OBDUCK_CHECK_EQ(formatted(beacon), std::string("OBB1 bcn t=9 e=0 c=0 kind=project "
                                                   "verdict=CANDIDATE_HUB exact=1 rssi=-50\n"));

    Record stale;
    stale.kind = RecordKind::STALE;
    stale.time_us = 10;
    stale.code = 2;
    stale.span_ms[0] = 2001;
    stale.span_ms[1] = 3;
    OBDUCK_CHECK_EQ(formatted(stale), std::string("OBB1 stale t=10 group=2 cause=expired "
                                                  "silence_ms=2001 late_ms=3\n"));

    Record fresh;
    fresh.kind = RecordKind::FRESH;
    fresh.time_us = 11;
    fresh.code = 0;
    OBDUCK_CHECK_EQ(formatted(fresh), std::string("OBB1 fresh t=11 group=0\n"));
}

OBDUCK_TEST(ctl_open_and_end_records_have_the_fields_bench_py_reads) {
    Record open;
    open.kind = RecordKind::CTL_OPEN;
    open.time_us = 1000;
    open.ctl.peer = 1;
    open.ctl.stream_id = 32769;
    open.ctl.kind = obduck::bench::CtlKind::STATUS;
    open.ctl.bytes = 0;
    open.ctl.drop_ppm = 0;
    open.ctl.keys = obduck::bench::KeysLabel::GOOD;
    OBDUCK_CHECK_EQ(formatted(open),
                    std::string("OBB1 ctl_open t=1000 peer=1 sid=32769 kind=status bytes=0 drop=0 "
                                "keys=good\n"));

    Record end = open;
    end.kind = RecordKind::CTL_END;
    end.time_us = 5200;
    end.ctl.close = 0;
    end.ctl.latency_us = 4200;
    end.ctl.retransmissions = 1;
    end.ctl.app = 0;
    end.ctl.check = obduck::bench::CtlCheck::PASSED;
    OBDUCK_CHECK_EQ(formatted(end),
                    std::string("OBB1 ctl_end t=5200 peer=1 sid=32769 kind=status bytes=0 drop=0 "
                                "keys=good close=COMPLETE us=4200 rtx=1 app=OK check=1\n"));

    Record lost = end;
    lost.ctl.kind = obduck::bench::CtlKind::ECHO;
    lost.ctl.bytes = 1024;
    lost.ctl.drop_ppm = 200000;
    lost.ctl.keys = obduck::bench::KeysLabel::LMK_BAD;
    lost.ctl.close = 1;
    lost.ctl.latency_us = 500000;
    lost.ctl.retransmissions = 4;
    lost.ctl.app = obduck::bench::APP_NONE;
    lost.ctl.check = obduck::bench::CtlCheck::NONE;
    OBDUCK_CHECK_EQ(formatted(lost),
                    std::string("OBB1 ctl_end t=5200 peer=1 sid=32769 kind=echo bytes=1024 "
                                "drop=200000 keys=lmk_bad close=TIMEOUT us=500000 rtx=4 app=- "
                                "check=-\n"));

    Record refused = end;
    refused.ctl.kind = obduck::bench::CtlKind::MUTATE;
    refused.ctl.keys = obduck::bench::KeysLabel::PMK_BAD;
    refused.ctl.app = 4;
    refused.ctl.check = obduck::bench::CtlCheck::FAILED;
    OBDUCK_CHECK_EQ(formatted(refused),
                    std::string("OBB1 ctl_end t=5200 peer=1 sid=32769 kind=mutate bytes=0 drop=0 "
                                "keys=pmk_bad close=COMPLETE us=4200 rtx=1 app=PERMISSION_DENIED "
                                "check=0\n"));

    // Codes from a later minor print as numbers rather than as some other name.
    Record unknown = end;
    unknown.ctl.keys = obduck::bench::KeysLabel::UNPEER;
    unknown.ctl.close = 99;
    unknown.ctl.app = 42;
    OBDUCK_CHECK_EQ(formatted(unknown),
                    std::string("OBB1 ctl_end t=5200 peer=1 sid=32769 kind=status bytes=0 drop=0 "
                                "keys=unpeer close=99 us=4200 rtx=1 app=42 check=1\n"));
}

OBDUCK_TEST(status_codes_print_by_their_docs_17_names) {
    const char* names[] = {"OK",
                           "INVALID_ARGUMENT",
                           "UNSUPPORTED",
                           "WRONG_STATE",
                           "PERMISSION_DENIED",
                           "BUSY",
                           "NOT_FOUND",
                           "INTEGRITY_FAILED",
                           "OUT_OF_SPACE",
                           "REQUEST_ID_CONFLICT",
                           "UNSUPPORTED_MAJOR",
                           "INTERNAL_ERROR"};
    for (int32_t code = 0; code < 12; code = code + 1) {
        OBDUCK_CHECK(obduck::bench::status_code_name(code) != nullptr);
        OBDUCK_CHECK_EQ(std::string(obduck::bench::status_code_name(code)), std::string(names[code]));
    }
    OBDUCK_CHECK(obduck::bench::status_code_name(12) == nullptr);
    OBDUCK_CHECK(obduck::bench::status_code_name(-1) == nullptr);
}

OBDUCK_TEST(role_bs_hello_is_the_smallest_rt_frame_on_its_own_topic) {
    BuiltFrame hello;
    obduck::bench::build_hello(4242000, hello);
    OBDUCK_CHECK_EQ(hello.header.topic_id, obduck::bench::TOPIC_HELLO);
    OBDUCK_CHECK_EQ(hello.header.dict_id, obduck::bench::DICT_ID);
    OBDUCK_CHECK_EQ(hello.header.t_us, static_cast<uint64_t>(4242000));
    OBDUCK_CHECK_EQ(hello.group_count, static_cast<std::size_t>(0));
    uint8_t body[obduck::wire::MAX_PLAINTEXT_BYTES] = {};
    std::size_t length = 0;
    OBDUCK_CHECK(obduck::bench::encode_frame(hello, body, sizeof(body), length));
    OBDUCK_CHECK_EQ(obduck::wire::rt_frame_bytes(length), static_cast<std::size_t>(37));
}

OBDUCK_TEST(a_line_builder_writes_fixed_point_negatives_and_hex_and_never_overruns) {
    char line[96] = {};
    obduck::bench::LineBuilder builder(line, sizeof(line), "mb");
    const uint8_t mac[3] = {0x44, 0xbd, 0x0a};
    builder.add_fixed("us", 12345, 1000, 3).add_fixed("neg", -1500, 1000, 1).add("i", -7).add_hex(
        "mac", mac, sizeof(mac));
    builder.finish();
    OBDUCK_CHECK_EQ(std::string(line), std::string("OBB1 mb us=12.345 neg=-1.5 i=-7 mac=44bd0a\n"));
    OBDUCK_CHECK(!builder.truncated());

    char tiny[40] = {};
    obduck::bench::LineBuilder small(tiny, sizeof(tiny), "stat");
    small.add_unsigned("aaaaaaaaaa", 123456789);
    const std::size_t length = small.finish();
    OBDUCK_CHECK(small.truncated());
    OBDUCK_CHECK(length < sizeof(tiny));
    OBDUCK_CHECK_EQ(tiny[length - 1], '\n');
    OBDUCK_CHECK_EQ(std::string(tiny), std::string("OBB1 stat truncated=1\n"));
}

OBDUCK_TEST(the_longest_key_the_firmware_writes_leaves_the_board_whole) {
    // stat's refusal counters are `rej_` and a RejectReason's name; INCOMPATIBLE_MAJOR's is the
    // longest key any record carries, and bench.py asks for it by its full name.
    char line[obduck::bench::RECORD_LINE_BYTES] = {};
    obduck::bench::LineBuilder builder(line, sizeof(line), "stat");
    builder.add_unsigned("rej_INCOMPATIBLE_MAJOR", 3)
        .add("rej_INCOMPATIBLE_MAJOR", -3)
        .add_fixed("rej_INCOMPATIBLE_MAJOR", 1500, 1000, 1)
        .add_text("rej_INCOMPATIBLE_MAJOR", "x");
    builder.finish();
    OBDUCK_CHECK(!builder.truncated());
    OBDUCK_CHECK_EQ(std::string(line), std::string("OBB1 stat rej_INCOMPATIBLE_MAJOR=3 rej_INCOMPATIBLE_MAJOR=-3 "
                                                   "rej_INCOMPATIBLE_MAJOR=1.5 rej_INCOMPATIBLE_MAJOR=x\n"));
}

OBDUCK_TEST(every_refusal_counter_reaches_the_stat_record_under_its_full_name) {
    // Through the function print_stat_b calls, into a buffer the size of its line.
    obduck::radio_session::Counters counters;
    for (std::size_t reason = 0; reason < obduck::radio_session::REJECT_REASON_COUNT; reason = reason + 1) {
        counters.rejected[reason] = 4000000000u + static_cast<uint32_t>(reason);
    }
    char line[1024] = {};
    obduck::bench::LineBuilder builder(line, sizeof(line), "stat");
    obduck::bench::add_reject_counts(builder, counters);
    builder.add_unsigned("gaps", 0);
    builder.finish();
    OBDUCK_CHECK(!builder.truncated());
    const std::string text(line);
    for (std::size_t reason = 0; reason < obduck::radio_session::REJECT_REASON_COUNT; reason = reason + 1) {
        const std::string key =
            std::string("rej_") + obduck::radio_session::reject_reason_name(static_cast<RejectReason>(reason));
        OBDUCK_CHECK(key.size() <= obduck::bench::MAX_KEY_CHARS);
        const std::string pair = " " + key + "=" + std::to_string(4000000000u + reason) + " ";
        OBDUCK_CHECK(text.find(pair) != std::string::npos);
    }
    OBDUCK_CHECK(text.find(" rej_INCOMPATIBLE_MAJOR=4000000003 ") != std::string::npos);
}

OBDUCK_TEST(a_key_longer_than_the_bound_is_refused_whole_not_shortened) {
    // A shortened key names another field, or none: the line ends before it, and says so.
    const char* too_long = "a_key_of_thirty_three_characters_";
    OBDUCK_CHECK_EQ(std::strlen(too_long), obduck::bench::MAX_KEY_CHARS + 1);
    char line[obduck::bench::RECORD_LINE_BYTES] = {};
    obduck::bench::LineBuilder builder(line, sizeof(line), "stat");
    builder.add_unsigned("t", 5).add_unsigned(too_long, 1).add_unsigned("ok", 1);
    builder.finish();
    OBDUCK_CHECK(builder.truncated());
    OBDUCK_CHECK_EQ(std::string(line), std::string("OBB1 stat t=5 truncated=1\n"));
}

OBDUCK_TEST(a_line_that_does_not_fit_ends_at_a_whole_pair_and_says_it_was_cut) {
    // The per-second stat lines are the widest. One that outgrows its buffer keeps every pair
    // that fitted whole and ends with `truncated=1`, so bench.py never takes it for complete.
    char line[64] = {};
    obduck::bench::LineBuilder builder(line, sizeof(line), "stat");
    builder.add_unsigned("link_rx", 123456).add_text("role", "B").add_unsigned("heap_largest", 4294967295u);
    const std::size_t length = builder.finish();
    OBDUCK_CHECK(builder.truncated());
    OBDUCK_CHECK_EQ(std::string(line, length), std::string("OBB1 stat link_rx=123456 role=B truncated=1\n"));
}

OBDUCK_TEST(a_pair_that_does_not_fit_leaves_no_part_of_itself_and_nothing_after_it) {
    // Not `first=` with its value missing, and no shorter pair slipped in after the gap.
    char line[48] = {};
    obduck::bench::LineBuilder builder(line, sizeof(line), "vec");
    builder.add_unsigned("class", 3).add_text("first", "radio_rt_body_v1_sixteen_values_full").add_unsigned("fail", 0);
    builder.finish();
    OBDUCK_CHECK(builder.truncated());
    OBDUCK_CHECK_EQ(std::string(line), std::string("OBB1 vec class=3 truncated=1\n"));
}

OBDUCK_TEST(the_ring_keeps_order_and_counts_what_it_drops) {
    obduck::bench::SpscRing<int, 4> ring;
    for (int value = 0; value < 6; value = value + 1) {
        ring.push(value);
    }
    OBDUCK_CHECK_EQ(ring.size(), static_cast<std::size_t>(4));
    OBDUCK_CHECK_EQ(ring.dropped(), static_cast<uint32_t>(2));
    int value = -1;
    for (int expected = 0; expected < 4; expected = expected + 1) {
        OBDUCK_CHECK(ring.pop(value));
        OBDUCK_CHECK_EQ(value, expected);
    }
    OBDUCK_CHECK(!ring.pop(value));
    // It wraps.
    for (int round = 0; round < 10; round = round + 1) {
        OBDUCK_CHECK(ring.push(round));
        OBDUCK_CHECK(ring.pop(value));
        OBDUCK_CHECK_EQ(value, round);
    }
}

// ---------------------------------------------------------------------------------------
// Faults, end to end over the product session and loopback
// ---------------------------------------------------------------------------------------

class Cell : public obduck::epoch_store::EpochCell {
public:
    obduck::epoch_store::CellRead read(uint16_t& value_out) override {
        if (!has_value) {
            return obduck::epoch_store::CellRead::ABSENT;
        }
        value_out = value;
        return obduck::epoch_store::CellRead::VALUE;
    }
    bool write(uint16_t new_value) override {
        value = new_value;
        has_value = true;
        return true;
    }
    bool has_value = false;
    uint16_t value = 0;
};

obduck::radio_session::SessionConfig bench_config(uint8_t address) {
    namespace corpus = obduck::bench::corpus;
    obduck::radio_session::SessionConfig config;
    config.own_address = address;
    std::memcpy(config.project_id.data(), corpus::IDENTITY_PROJECT_ID, 16);
    std::memcpy(config.broadcast_key.data(), corpus::IDENTITY_BROADCAST_KEY, 32);
    return config;
}

struct FaultRig {
    obduck::link_loopback::LoopbackNetwork network;
    obduck::link_loopback::LoopbackLink a_link{network, {{0x44, 0xbd, 0x8d, 0x7c, 0x2e, 0x04}}};
    obduck::link_loopback::LoopbackLink b_link{network, {{0x28, 0x84, 0x85, 0xb0, 0x8a, 0xe4}}};
    FaultLink faulty{a_link};
    Cell a_cell;
    Cell b_cell;
    obduck::epoch_store::CellEpochStore a_store{a_cell};
    obduck::epoch_store::CellEpochStore b_store{b_cell};
    obduck::wire::NonceSequencer a_sequencer;
    obduck::wire::NonceSequencer b_sequencer;
    RadioSession a{faulty, a_sequencer};
    RadioSession b{b_link, b_sequencer};

    FaultRig() {
        a_sequencer.begin_boot(a_store);
        b_sequencer.begin_boot(b_store);
        a.configure(bench_config(obduck::bench::ADDRESS_A));
        b.configure(bench_config(obduck::bench::ADDRESS_B));
    }

    void publish(std::size_t frames) {
        for (std::size_t index = 0; index < frames; index = index + 1) {
            BuiltFrame frame;
            obduck::bench::build_frame(Shape::SIXTEEN, 1000 * index, static_cast<uint32_t>(index), frame);
            a.send_rt(frame.header, frame.groups, frame.group_count);
            network.pump();
        }
    }
};

OBDUCK_TEST(dropped_frames_leave_gaps_and_nothing_to_refuse) {
    FaultRig rig;
    rig.faulty.set_mode(FaultMode::DROP, 4);
    rig.publish(40);
    OBDUCK_CHECK_EQ(rig.faulty.counters().dropped, static_cast<uint32_t>(10));
    OBDUCK_CHECK_EQ(rig.b.counters().accepted_rt, static_cast<uint32_t>(30));
    OBDUCK_CHECK_EQ(rig.b.counters().rejected_total(), static_cast<uint32_t>(0));
}

OBDUCK_TEST(corrupted_frames_are_all_refused_whichever_byte_is_hit) {
    FaultRig rig;
    rig.faulty.set_mode(FaultMode::CORRUPT, 1);
    rig.publish(105);
    OBDUCK_CHECK_EQ(rig.faulty.counters().corrupted, static_cast<uint32_t>(105));
    OBDUCK_CHECK_EQ(rig.b.counters().accepted_rt, static_cast<uint32_t>(0));
    OBDUCK_CHECK_EQ(rig.b.counters().rejected_total(), static_cast<uint32_t>(105));
    // The walk crossed the header: magic, major, dst and plane each have their own refusal.
    OBDUCK_CHECK(rig.b.counters().rejected_for(RejectReason::NOT_OURS) > 0);
    OBDUCK_CHECK(rig.b.counters().rejected_for(RejectReason::BAD_TAG) > 50);
}

OBDUCK_TEST(duplicates_and_replays_are_refused_as_replays) {
    FaultRig rig;
    rig.faulty.set_mode(FaultMode::DUPLICATE, 5);
    rig.publish(50);
    OBDUCK_CHECK_EQ(rig.faulty.counters().duplicated, static_cast<uint32_t>(10));
    OBDUCK_CHECK_EQ(rig.b.counters().accepted_rt, static_cast<uint32_t>(50));
    OBDUCK_CHECK_EQ(rig.b.counters().rejected_for(RejectReason::REPLAY), static_cast<uint32_t>(10));

    FaultRig replay;
    replay.faulty.set_mode(FaultMode::REPLAY, 10);
    replay.publish(300);
    const uint32_t replays = replay.faulty.counters().replayed_recent + replay.faulty.counters().replayed_old;
    OBDUCK_CHECK(replay.faulty.counters().replayed_old > 0);
    OBDUCK_CHECK_EQ(replay.b.counters().accepted_rt, static_cast<uint32_t>(300));
    OBDUCK_CHECK_EQ(replay.b.counters().rejected_for(RejectReason::REPLAY), replays);
}

OBDUCK_TEST(a_frame_from_before_an_epoch_advance_is_refused_as_stale) {
    FaultRig rig;
    rig.publish(3);
    rig.faulty.arm_stale_capture();
    rig.publish(1);
    OBDUCK_CHECK(rig.faulty.has_stale_frame());
    // The simulated reboot: a new epoch, persisted, on the same store.
    OBDUCK_CHECK(rig.a_sequencer.begin_boot(rig.a_store) == obduck::wire::SequencerStatus::OK);
    rig.faulty.set_mode(FaultMode::STALE, 2);
    rig.publish(10);
    OBDUCK_CHECK_EQ(rig.faulty.counters().stale_sent, static_cast<uint32_t>(5));
    OBDUCK_CHECK_EQ(rig.b.counters().rejected_for(RejectReason::STALE_EPOCH), static_cast<uint32_t>(5));
    OBDUCK_CHECK_EQ(rig.b.counters().accepted_rt, static_cast<uint32_t>(14));
}

OBDUCK_TEST(fault_mode_names_round_trip) {
    const FaultMode modes[] = {FaultMode::NONE, FaultMode::DROP, FaultMode::CORRUPT,
                               FaultMode::DUPLICATE, FaultMode::REPLAY, FaultMode::STALE};
    for (const FaultMode mode : modes) {
        FaultMode parsed = FaultMode::NONE;
        OBDUCK_CHECK(obduck::bench::fault_mode_from_name(obduck::bench::fault_mode_name(mode), parsed));
        OBDUCK_CHECK(parsed == mode);
    }
}

// ---------------------------------------------------------------------------------------
// Microbenchmarks
// ---------------------------------------------------------------------------------------

uint32_t g_ticks = 0;

uint32_t ticking_clock() {
    g_ticks = g_ticks + 3;
    return g_ticks;
}

OBDUCK_TEST(nearest_rank_percentiles_are_the_textbook_values) {
    uint32_t samples[100];
    for (uint32_t index = 0; index < 100; index = index + 1) {
        samples[index] = 100 - index;
    }
    const obduck::bench::Summary summary = obduck::bench::summarize(samples, 100);
    OBDUCK_CHECK_EQ(summary.count, static_cast<uint32_t>(100));
    OBDUCK_CHECK_EQ(summary.minimum, static_cast<uint32_t>(1));
    OBDUCK_CHECK_EQ(summary.p50, static_cast<uint32_t>(50));
    OBDUCK_CHECK_EQ(summary.p95, static_cast<uint32_t>(95));
    OBDUCK_CHECK_EQ(summary.p99, static_cast<uint32_t>(99));
    OBDUCK_CHECK_EQ(summary.maximum, static_cast<uint32_t>(100));
    OBDUCK_CHECK_EQ(summary.sum, static_cast<uint64_t>(5050));

    uint32_t one[1] = {7};
    const obduck::bench::Summary single = obduck::bench::summarize(one, 1);
    OBDUCK_CHECK_EQ(single.p99, static_cast<uint32_t>(7));
    OBDUCK_CHECK_EQ(single.p50, static_cast<uint32_t>(7));
}

OBDUCK_TEST(every_microbenchmark_case_round_trips_and_reports_its_sizes) {
    const std::size_t expected_frames[obduck::bench::BENCH_CASE_COUNT] = {37,  45,  73,  105, 113,
                                                                          133, 250, 105, 105};
    for (uint8_t index = 0; index < obduck::bench::BENCH_CASE_COUNT; index = index + 1) {
        const obduck::bench::MicrobenchResult result =
            obduck::bench::run_microbench(static_cast<BenchCase>(index), 50, &ticking_clock);
        OBDUCK_CHECK_EQ(result.mismatches, static_cast<uint32_t>(0));
        OBDUCK_CHECK_EQ(result.iterations, static_cast<uint32_t>(50));
        OBDUCK_CHECK_EQ(result.frame_bytes, expected_frames[index]);
        OBDUCK_CHECK_EQ(result.body_bytes + 28, result.frame_bytes);
        OBDUCK_CHECK(result.seal.p50 > 0);
        OBDUCK_CHECK_EQ(result.seal.count, static_cast<uint32_t>(50));
    }
}

// ---------------------------------------------------------------------------------------
// Console commands
// ---------------------------------------------------------------------------------------

OBDUCK_TEST(every_command_parses) {
    Command command;
    OBDUCK_CHECK(obduck::bench::parse_command("rate 60\r\n", command) == ParseResult::OK);
    OBDUCK_CHECK(command.kind == CommandKind::RATE);
    OBDUCK_CHECK_EQ(command.number, static_cast<uint32_t>(60));

    OBDUCK_CHECK(obduck::bench::parse_command("shape sixteen3", command) == ParseResult::OK);
    OBDUCK_CHECK(command.shape == Shape::SIXTEEN_THREE);

    OBDUCK_CHECK(obduck::bench::parse_command("  stream   off ", command) == ParseResult::OK);
    OBDUCK_CHECK(command.kind == CommandKind::STREAM);
    OBDUCK_CHECK(!command.enabled);

    OBDUCK_CHECK(obduck::bench::parse_command("fault corrupt 7", command) == ParseResult::OK);
    OBDUCK_CHECK(command.fault == FaultMode::CORRUPT);
    OBDUCK_CHECK_EQ(command.number, static_cast<uint32_t>(7));

    OBDUCK_CHECK(obduck::bench::parse_command("fault foreign", command) == ParseResult::OK);
    OBDUCK_CHECK(command.foreign);
    OBDUCK_CHECK_EQ(command.number, obduck::bench::DEFAULT_FAULT_EVERY);

    OBDUCK_CHECK(obduck::bench::parse_command("bench", command) == ParseResult::OK);
    OBDUCK_CHECK_EQ(command.number, obduck::bench::DEFAULT_BENCH_ITERATIONS);

    OBDUCK_CHECK(obduck::bench::parse_command("heap", command) == ParseResult::OK);
    OBDUCK_CHECK(command.kind == CommandKind::HEAP);
    OBDUCK_CHECK_EQ(command.number, obduck::bench::DEFAULT_HEAP_SECONDS);
    OBDUCK_CHECK(obduck::bench::parse_command("heap 30", command) == ParseResult::OK);
    OBDUCK_CHECK_EQ(command.number, static_cast<uint32_t>(30));

    const char* bare[] = {"vectors", "scan", "sweep", "reset-after-persist", "reboot", "status", "help"};
    for (const char* line : bare) {
        OBDUCK_CHECK(obduck::bench::parse_command(line, command) == ParseResult::OK);
    }
}

OBDUCK_TEST(a_capture_marker_carries_its_token) {
    // bench.py's capture sends `mark <token>` on opening a port and drops every line before the
    // board's echo of it.
    Command command;
    OBDUCK_CHECK(obduck::bench::parse_command("mark 0123456789abcdef\n", command) == ParseResult::OK);
    OBDUCK_CHECK(command.kind == CommandKind::MARK);
    OBDUCK_CHECK_EQ(std::string(command.token), std::string("0123456789abcdef"));

    OBDUCK_CHECK(obduck::bench::parse_command("mark", command) == ParseResult::BAD_ARGUMENT);
    OBDUCK_CHECK(obduck::bench::parse_command("mark ab cd", command) == ParseResult::BAD_ARGUMENT);
    OBDUCK_CHECK(obduck::bench::parse_command("mark ab=cd", command) == ParseResult::BAD_ARGUMENT);
    OBDUCK_CHECK(obduck::bench::parse_command("mark 0123456789abcdef0", command) == ParseResult::BAD_ARGUMENT);
}

OBDUCK_TEST(every_ctl_command_parses) {
    Command command;
    OBDUCK_CHECK(obduck::bench::parse_command("ctl status 600 10", command) == ParseResult::OK);
    OBDUCK_CHECK(command.kind == CommandKind::CTL_STATUS);
    OBDUCK_CHECK_EQ(command.number, static_cast<uint32_t>(600));
    OBDUCK_CHECK_EQ(command.second, static_cast<uint32_t>(10));

    OBDUCK_CHECK(obduck::bench::parse_command("ctl echo 1024 20", command) == ParseResult::OK);
    OBDUCK_CHECK(command.kind == CommandKind::CTL_ECHO);
    OBDUCK_CHECK_EQ(command.number, static_cast<uint32_t>(1024));
    OBDUCK_CHECK_EQ(command.second, static_cast<uint32_t>(20));
    OBDUCK_CHECK(obduck::bench::parse_command("ctl echo 0 1", command) == ParseResult::OK);
    OBDUCK_CHECK_EQ(command.number, static_cast<uint32_t>(0));

    OBDUCK_CHECK(obduck::bench::parse_command("ctl mutate", command) == ParseResult::OK);
    OBDUCK_CHECK(command.kind == CommandKind::CTL_MUTATE);
    OBDUCK_CHECK(obduck::bench::parse_command("ctl unpeer", command) == ParseResult::OK);
    OBDUCK_CHECK(command.kind == CommandKind::CTL_UNPEER);

    OBDUCK_CHECK(obduck::bench::parse_command("ctl lmk bad", command) == ParseResult::OK);
    OBDUCK_CHECK(command.kind == CommandKind::CTL_LMK);
    OBDUCK_CHECK(!command.enabled);
    OBDUCK_CHECK(obduck::bench::parse_command("ctl pmk good", command) == ParseResult::OK);
    OBDUCK_CHECK(command.kind == CommandKind::CTL_PMK);
    OBDUCK_CHECK(command.enabled);

    OBDUCK_CHECK(obduck::bench::parse_command("ctl drop 100000", command) == ParseResult::OK);
    OBDUCK_CHECK(command.kind == CommandKind::CTL_DROP);
    OBDUCK_CHECK_EQ(command.number, static_cast<uint32_t>(100000));
}

OBDUCK_TEST(malformed_ctl_commands_are_refused_not_guessed_at) {
    Command command;
    const char* refused[] = {"ctl", "ctl status", "ctl status 0 10", "ctl status 10 0",
                             "ctl status 10 21", "ctl status 10001 1", "ctl echo 1025 1",
                             "ctl echo 10 0", "ctl echo 10", "ctl mutate now", "ctl lmk",
                             "ctl lmk maybe", "ctl pmk good bad", "ctl drop", "ctl drop 1000001",
                             "ctl unpeer all"};
    for (const char* line : refused) {
        if (obduck::bench::parse_command(line, command) != ParseResult::BAD_ARGUMENT) {
            std::fprintf(stderr, "  accepted: %s\n", line);
        }
        OBDUCK_CHECK(obduck::bench::parse_command(line, command) == ParseResult::BAD_ARGUMENT);
    }
    OBDUCK_CHECK(obduck::bench::parse_command("ctl launch", command) == ParseResult::UNKNOWN_COMMAND);
}

OBDUCK_TEST(malformed_commands_are_refused_not_guessed_at) {
    Command command;
    OBDUCK_CHECK(obduck::bench::parse_command("", command) == ParseResult::EMPTY);
    OBDUCK_CHECK(obduck::bench::parse_command("   \r\n", command) == ParseResult::EMPTY);
    OBDUCK_CHECK(obduck::bench::parse_command("launch", command) == ParseResult::UNKNOWN_COMMAND);
    OBDUCK_CHECK(obduck::bench::parse_command("rate", command) == ParseResult::BAD_ARGUMENT);
    OBDUCK_CHECK(obduck::bench::parse_command("rate 0", command) == ParseResult::BAD_ARGUMENT);
    OBDUCK_CHECK(obduck::bench::parse_command("rate 101", command) == ParseResult::BAD_ARGUMENT);
    OBDUCK_CHECK(obduck::bench::parse_command("rate 6x", command) == ParseResult::BAD_ARGUMENT);
    OBDUCK_CHECK(obduck::bench::parse_command("rate 99999999999", command) == ParseResult::BAD_ARGUMENT);
    OBDUCK_CHECK(obduck::bench::parse_command("shape round", command) == ParseResult::BAD_ARGUMENT);
    OBDUCK_CHECK(obduck::bench::parse_command("stream maybe", command) == ParseResult::BAD_ARGUMENT);
    OBDUCK_CHECK(obduck::bench::parse_command("fault melt", command) == ParseResult::BAD_ARGUMENT);
    OBDUCK_CHECK(obduck::bench::parse_command("fault drop 0", command) == ParseResult::BAD_ARGUMENT);
    OBDUCK_CHECK(obduck::bench::parse_command("bench 1001", command) == ParseResult::BAD_ARGUMENT);
    OBDUCK_CHECK(obduck::bench::parse_command("heap 0", command) == ParseResult::BAD_ARGUMENT);
    OBDUCK_CHECK(obduck::bench::parse_command("heap 3601", command) == ParseResult::BAD_ARGUMENT);
    OBDUCK_CHECK(obduck::bench::parse_command("reboot now", command) == ParseResult::BAD_ARGUMENT);
    OBDUCK_CHECK(obduck::bench::parse_command("a b c d e", command) == ParseResult::BAD_ARGUMENT);
    OBDUCK_CHECK(obduck::bench::parse_command("shape aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", command) ==
                 ParseResult::BAD_ARGUMENT);
}

}  // namespace
