#include "obduck/bench/validator.hpp"

#include <cstring>

namespace obduck {
namespace bench {

namespace {

// docs/14: a status beacon every 1000 ms; one sooner than this is an immediate one.
constexpr int64_t STATUS_IMMEDIATE_BELOW_US = 900000;
constexpr int64_t STATUS_MISSED_ABOVE_US = 1500000;
// One periodic plus five immediate may fall inside a second; a seventh may not.
constexpr std::size_t STATUS_WINDOW_LIMIT = 7;
constexpr int64_t STATUS_WINDOW_US = 1000000;
// Telemetry already in flight when streaming stopped is not a fault.
constexpr int64_t STOP_GRACE_US = 100000;

bool same_bits(float left, float right) {
    return std::memcmp(&left, &right, sizeof(float)) == 0;
}

}  // namespace

uint32_t cycles_to_ns(uint32_t cycles, uint32_t cycles_per_us) {
    if (cycles_per_us == 0) {
        return 0;
    }
    return static_cast<uint32_t>((static_cast<uint64_t>(cycles) * 1000u) / cycles_per_us);
}

uint32_t ChannelTally::expected() const {
    if (!seen || last_sequence < first_sequence) {
        return 0;
    }
    return last_sequence - first_sequence + 1;
}

Validator::Validator(RecordSink& sink, const beacon::ProjectExpectation& expectation)
    : sink_(sink), expectation_(expectation) {
}

void Validator::set_project_reference(const uint8_t* body, std::size_t length) {
    if (body == nullptr || length != beacon::PROJECT_BEACON_BYTES) {
        has_project_reference_ = false;
        return;
    }
    std::memcpy(project_reference_, body, length);
    has_project_reference_ = true;
}

void Validator::reset() {
    totals_ = ValidatorTotals();
    have_sequence_ = false;
    have_rt_ = false;
    for (GroupState& group : groups_) {
        group = GroupState();
    }
    streaming_ = true;
    have_status_ = false;
    status_time_count_ = 0;
    status_time_next_ = 0;
    tally_ = ChannelTally();
}

ChannelTally Validator::begin_channel(uint8_t channel) {
    const ChannelTally finished = tally_;
    tally_ = ChannelTally();
    tally_.channel = channel;
    return finished;
}

void Validator::track_sequence(const wire::NetHeader& header) {
    if (header.src != ADDRESS_A) {
        return;
    }
    if (!have_sequence_) {
        have_sequence_ = true;
        last_epoch_ = header.epoch;
        last_counter_ = header.counter;
        return;
    }
    if (header.epoch != last_epoch_) {
        // A reboot, or an epoch advanced on purpose. The counter starts again; that is the
        // mechanism working (D-054), not a gap.
        totals_.epoch_changes = totals_.epoch_changes + 1;
        last_epoch_ = header.epoch;
        last_counter_ = header.counter;
        return;
    }
    if (header.counter <= last_counter_) {
        // The session refuses an exact repeat, so anything at or below the last counter that
        // reaches here arrived out of order.
        totals_.reordered = totals_.reordered + 1;
        return;
    }
    const uint32_t missing = header.counter - last_counter_ - 1;
    if (missing > 0) {
        totals_.sequence_gaps = totals_.sequence_gaps + 1;
        totals_.missing_frames = totals_.missing_frames + missing;
        if (missing > totals_.largest_gap) {
            totals_.largest_gap = missing;
        }
    }
    last_counter_ = header.counter;
}

bool Validator::check_frame(const wire::RtReader& body, uint16_t& telemetry_groups_seen) {
    telemetry_groups_seen = 0;
    const uint8_t topic = body.header().topic_id;
    const uint64_t t_us = body.header().t_us;
    bool ok = true;
    uint16_t covered = 0;

    for (std::size_t index = 0; index < body.group_count(); index = index + 1) {
        wire::RtGroup group;
        body.group_at(index, group);

        if ((group.present & covered) != 0) {
            totals_.structure_errors = totals_.structure_errors + 1;
            ok = false;
        }
        covered = static_cast<uint16_t>(covered | group.present);

        uint16_t max_age = SHAPE_MAX_AGE_MS;
        if (topic == TOPIC_TELEMETRY) {
            const int declared = declared_group_for(group.present);
            if (declared < 0) {
                totals_.structure_errors = totals_.structure_errors + 1;
                ok = false;
                continue;
            }
            max_age = TELEMETRY_GROUPS[declared].max_age_ms;
            telemetry_groups_seen =
                static_cast<uint16_t>(telemetry_groups_seen | (1u << static_cast<unsigned>(declared)));
        }

        if (group.age_ms != expected_age(t_us, lowest_slot(group.present), max_age)) {
            totals_.age_errors = totals_.age_errors + 1;
            ok = false;
        }
        for (std::size_t slot = 0; slot < wire::MAX_SLOTS_PER_TOPIC; slot = slot + 1) {
            if (!wire::rt_slot_present(group.present, slot)) {
                continue;
            }
            if (!same_bits(group.values[slot], expected_value(t_us, slot))) {
                totals_.value_errors = totals_.value_errors + 1;
                ok = false;
                break;
            }
        }
    }
    return ok;
}

void Validator::on_rt(int64_t rx_us, int32_t rssi, const radio_session::RxMeta& meta,
                      const wire::RtReader& body) {
    const uint32_t started = (clock_ != nullptr) ? clock_() : 0;
    totals_.rt_frames = totals_.rt_frames + 1;
    track_sequence(meta.header);

    Record record;
    record.kind = RecordKind::RX;
    record.time_us = rx_us;
    record.epoch = meta.header.epoch;
    record.counter = meta.header.counter;
    record.frame_bytes = static_cast<uint16_t>(meta.frame_bytes);
    record.topic = body.header().topic_id;
    record.groups = static_cast<uint8_t>(body.group_count());
    record.sender_t_us = body.header().t_us;
    record.stage_ns[0] = cycles_to_ns(meta.open_cycles, cycles_per_us_);
    record.stage_ns[1] = cycles_to_ns(meta.decode_cycles, cycles_per_us_);
    record.rssi = rssi;

    // Binding first: values under another dictionary or an undeclared topic mean nothing
    // this receiver can check, which is invariant 1 seen from the bench.
    if (body.header().dict_id != DICT_ID || !is_bench_topic(body.header().topic_id)) {
        totals_.binding_errors = totals_.binding_errors + 1;
        record.flag = 0;
        sink_.emit(record);
        return;
    }

    if (body.header().topic_id == TOPIC_PROBE) {
        totals_.probe_frames = totals_.probe_frames + 1;
        wire::RtGroup group;
        if (body.group_count() == 1 && body.group_at(0, group) && group.present == 0x0003) {
            const uint8_t channel = static_cast<uint8_t>(group.values[0]);
            const uint32_t sequence = static_cast<uint32_t>(group.values[1]);
            if (channel != tally_.channel) {
                tally_.other_channel = tally_.other_channel + 1;
            } else {
                if (!tally_.seen || sequence < tally_.first_sequence) {
                    tally_.first_sequence = sequence;
                }
                if (!tally_.seen || sequence > tally_.last_sequence) {
                    tally_.last_sequence = sequence;
                }
                if (!tally_.seen || rssi < tally_.rssi_min) {
                    tally_.rssi_min = rssi;
                }
                if (!tally_.seen || rssi > tally_.rssi_max) {
                    tally_.rssi_max = rssi;
                }
                tally_.seen = true;
                tally_.received = tally_.received + 1;
                tally_.rssi_sum = tally_.rssi_sum + rssi;
            }
        }
        // Probes are not streamed per frame: the sweep record summarises them.
        return;
    }

    // Inter-arrival over RT frames, which is what the 100 ms and 500 ms gates measure.
    if (have_rt_) {
        const int64_t interval = rx_us - last_rt_us_;
        if (interval > totals_.max_interarrival_us) {
            totals_.max_interarrival_us = interval;
        }
        if (interval > 100000) {
            totals_.interarrival_over_100ms = totals_.interarrival_over_100ms + 1;
        }
        if (interval >= 500000) {
            totals_.interarrival_over_500ms = totals_.interarrival_over_500ms + 1;
        }
    }
    have_rt_ = true;
    last_rt_us_ = rx_us;

    uint16_t telemetry_groups = 0;
    const bool ok = check_frame(body, telemetry_groups);
    record.flag = ok ? 1 : 0;

    if (body.header().topic_id == TOPIC_TELEMETRY) {
        totals_.telemetry_frames = totals_.telemetry_frames + 1;
        last_telemetry_us_ = rx_us;
        if (!streaming_ && rx_us - streaming_changed_us_ > STOP_GRACE_US) {
            totals_.rt_while_stopped = totals_.rt_while_stopped + 1;
        }

        // Freshness per declared group, from each group's own age (invariant 2).
        for (std::size_t index = 0; index < body.group_count(); index = index + 1) {
            wire::RtGroup group;
            body.group_at(index, group);
            const int declared = declared_group_for(group.present);
            if (declared < 0) {
                continue;
            }
            GroupState& state = groups_[declared];
            const uint16_t max_age = TELEMETRY_GROUPS[declared].max_age_ms;
            const bool was_stale = state.seen && state.stale;
            state.seen = true;
            if (group.age_ms == wire::RT_AGE_STALE_UNKNOWN || group.age_ms >= max_age) {
                // The sender says the data is already too old, or does not know its age.
                state.fresh_until_us = rx_us;
                if (!state.stale) {
                    state.stale = true;
                    totals_.stale_events = totals_.stale_events + 1;
                    Record stale;
                    stale.kind = RecordKind::STALE;
                    stale.time_us = rx_us;
                    stale.code = static_cast<uint8_t>(declared);
                    stale.detail = 1;
                    stale.span_ms[0] = 0;
                    stale.span_ms[1] = 0;
                    sink_.emit(stale);
                }
                continue;
            }
            state.fresh_until_us = rx_us + static_cast<int64_t>(max_age - group.age_ms) * 1000;
            state.stale = false;
            if (was_stale) {
                totals_.fresh_events = totals_.fresh_events + 1;
                Record fresh;
                fresh.kind = RecordKind::FRESH;
                fresh.time_us = rx_us;
                fresh.code = static_cast<uint8_t>(declared);
                sink_.emit(fresh);
            }
        }
    } else {
        totals_.shape_frames = totals_.shape_frames + 1;
    }

    if (clock_ != nullptr) {
        record.stage_ns[2] = cycles_to_ns(clock_() - started, cycles_per_us_);
    }
    sink_.emit(record);
}

void Validator::tick(int64_t now_us) {
    for (std::size_t index = 0; index < TELEMETRY_GROUP_COUNT; index = index + 1) {
        GroupState& state = groups_[index];
        if (!state.seen || state.stale || now_us <= state.fresh_until_us) {
            continue;
        }
        state.stale = true;
        totals_.stale_events = totals_.stale_events + 1;
        Record stale;
        stale.kind = RecordKind::STALE;
        stale.time_us = now_us;
        stale.code = static_cast<uint8_t>(index);
        stale.detail = 0;
        const int64_t silence = now_us - last_telemetry_us_;
        const int64_t late = now_us - state.fresh_until_us;
        stale.span_ms[0] = static_cast<uint32_t>(silence > 0 ? silence / 1000 : 0);
        stale.span_ms[1] = static_cast<uint32_t>(late > 0 ? late / 1000 : 0);
        sink_.emit(stale);
    }
}

void Validator::on_project_beacon(int64_t rx_us, int32_t rssi, const radio_session::RxMeta& meta,
                                  const beacon::ProjectBeacon& body) {
    totals_.project_beacons = totals_.project_beacons + 1;
    track_sequence(meta.header);

    const beacon::ProjectBeaconVerdict verdict = beacon::evaluate_project_beacon(expectation_, body);
    if (verdict != beacon::ProjectBeaconVerdict::CANDIDATE_HUB) {
        totals_.project_not_candidate = totals_.project_not_candidate + 1;
    }

    // Byte-exact against the committed vector: re-encode what was decoded and compare. A
    // decode that dropped or moved a field shows up here even if the verdict passes.
    uint8_t encoded[beacon::PROJECT_BEACON_BYTES] = {};
    std::size_t length = 0;
    const bool exact = has_project_reference_ &&
                       beacon::encode_project_beacon(body, encoded, sizeof(encoded), length) &&
                       length == sizeof(project_reference_) &&
                       std::memcmp(encoded, project_reference_, length) == 0;
    if (!exact) {
        totals_.project_not_exact = totals_.project_not_exact + 1;
    }

    Record record;
    record.kind = RecordKind::BEACON;
    record.time_us = rx_us;
    record.epoch = meta.header.epoch;
    record.counter = meta.header.counter;
    record.frame_bytes = static_cast<uint16_t>(meta.frame_bytes);
    record.code = beacon::KIND_PROJECT_BEACON;
    record.detail = static_cast<uint16_t>(verdict);
    record.flag = exact ? 1 : 0;
    record.rssi = rssi;
    sink_.emit(record);
}

void Validator::on_status_beacon(int64_t rx_us, int32_t rssi, const radio_session::RxMeta& meta,
                                 const beacon::StatusBeacon& body) {
    totals_.status_beacons = totals_.status_beacons + 1;
    track_sequence(meta.header);

    if (have_status_) {
        const int64_t interval = rx_us - last_status_us_;
        if (interval < STATUS_IMMEDIATE_BELOW_US) {
            totals_.status_immediate = totals_.status_immediate + 1;
        }
        if (interval > totals_.max_status_interval_us) {
            totals_.max_status_interval_us = interval;
        }
        if (interval > STATUS_MISSED_ABOVE_US) {
            totals_.status_interval_over_1500ms = totals_.status_interval_over_1500ms + 1;
        }
    }
    have_status_ = true;
    last_status_us_ = rx_us;

    // The rate limit: the oldest of the last seven inside one second is a violation.
    status_times_us_[status_time_next_] = rx_us;
    status_time_next_ = (status_time_next_ + 1) % STATUS_WINDOW_LIMIT;
    if (status_time_count_ < STATUS_WINDOW_LIMIT) {
        status_time_count_ = status_time_count_ + 1;
    }
    if (status_time_count_ == STATUS_WINDOW_LIMIT) {
        const int64_t oldest = status_times_us_[status_time_next_];
        if (rx_us - oldest < STATUS_WINDOW_US) {
            totals_.status_rate_violations = totals_.status_rate_violations + 1;
        }
    }

    const bool now_streaming = (body.status_flags & beacon::STATUS_FLAG_STREAMING) != 0;
    if (now_streaming != streaming_) {
        streaming_ = now_streaming;
        streaming_changed_us_ = rx_us;
    }

    // Role A sends the committed StatusBeacon with only its live fields changed.
    bool exact = has_status_reference_;
    if (exact) {
        const beacon::StatusBeacon& reference = status_reference_;
        exact = body.can_mode == reference.can_mode &&
                body.project_revision == reference.project_revision &&
                body.boot_nonce == reference.boot_nonce && body.last_error == reference.last_error &&
                body.reserved_u16 == reference.reserved_u16 &&
                (body.status_flags & static_cast<uint16_t>(~beacon::STATUS_FLAGS_DEFINED_MASK)) == 0;
    }

    Record record;
    record.kind = RecordKind::BEACON;
    record.time_us = rx_us;
    record.epoch = meta.header.epoch;
    record.counter = meta.header.counter;
    record.frame_bytes = static_cast<uint16_t>(meta.frame_bytes);
    record.code = beacon::KIND_STATUS_BEACON;
    record.detail = body.status_flags;
    record.flag = exact ? 1 : 0;
    record.rssi = rssi;
    sink_.emit(record);
}

void Validator::on_reject(int64_t rx_us, const radio_session::RejectInfo& info) {
    const std::size_t reason = static_cast<std::size_t>(info.reason);
    if (reason < radio_session::REJECT_REASON_COUNT) {
        totals_.rejected[reason] = totals_.rejected[reason] + 1;
    }

    Record record;
    record.kind = RecordKind::REJECT;
    record.time_us = rx_us;
    record.code = static_cast<uint8_t>(info.reason);
    record.flag = info.header_parsed ? 1 : 0;
    record.plane = info.header.plane;
    record.epoch = info.header.epoch;
    record.counter = info.header.counter;
    record.frame_bytes = static_cast<uint16_t>(info.frame_bytes);
    sink_.emit(record);
}

void Validator::on_ctl(const radio_session::RxMeta& meta) {
    // track_sequence() looks only at role A's frames.
    track_sequence(meta.header);
}

}  // namespace bench
}  // namespace obduck
