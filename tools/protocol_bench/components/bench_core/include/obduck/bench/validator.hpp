#pragma once

// Role B's checks on what role A sends, per rollout/PROTOCOL-BENCH.md "Broadcast streaming":
// project key, replay window, dictionary and topic binding, sequence gaps, acquisition ages,
// and stale-data timing.
//
// The session has already authenticated every frame handed in here and refused the rest; the
// refusals arrive through on_reject() so they are counted and recorded alongside the rest.
// What this adds is what only the bench can know: that every value and age is exactly what
// role A computed for that instant, that no frame was skipped, and when each declared group
// went stale once frames stopped.

#include "obduck/beacon/beacon.hpp"
#include "obduck/bench/bench.hpp"
#include "obduck/bench/records.hpp"
#include "obduck/radio_session/radio_session.hpp"
#include "obduck/wire/rt.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace bench {

// Converts the session's cycle counts to nanoseconds. Zero cycles-per-microsecond (the host)
// leaves every stage at zero.
uint32_t cycles_to_ns(uint32_t cycles, uint32_t cycles_per_us);

struct ValidatorTotals {
    uint32_t rt_frames = 0;
    uint32_t telemetry_frames = 0;
    uint32_t shape_frames = 0;
    uint32_t probe_frames = 0;

    // A dict_id other than the bench's, or a topic the bench dictionary does not declare.
    uint32_t binding_errors = 0;
    // Groups whose slots overlap within a frame, or a telemetry group outside every
    // declared group.
    uint32_t structure_errors = 0;
    uint32_t value_errors = 0;
    uint32_t age_errors = 0;

    // Over every authenticated frame from role A, all planes: the counter is one sequence.
    uint32_t sequence_gaps = 0;
    uint32_t missing_frames = 0;
    uint32_t largest_gap = 0;
    uint32_t reordered = 0;
    uint32_t epoch_changes = 0;

    int64_t max_interarrival_us = 0;
    uint32_t interarrival_over_100ms = 0;
    uint32_t interarrival_over_500ms = 0;

    uint32_t project_beacons = 0;
    uint32_t status_beacons = 0;
    // A ProjectBeacon whose body differs from the committed vector's.
    uint32_t project_not_exact = 0;
    // A ProjectBeacon whose verdict is not CANDIDATE_HUB.
    uint32_t project_not_candidate = 0;
    // StatusBeacons less than 900 ms after the previous one: the immediate beacons.
    uint32_t status_immediate = 0;
    // Seven or more StatusBeacons inside one second: more than one periodic plus five
    // immediate (docs/14).
    uint32_t status_rate_violations = 0;
    int64_t max_status_interval_us = 0;
    uint32_t status_interval_over_1500ms = 0;
    // Telemetry that arrived more than 100 ms after a StatusBeacon said streaming had
    // stopped.
    uint32_t rt_while_stopped = 0;

    uint32_t stale_events = 0;
    uint32_t fresh_events = 0;

    uint32_t rejected[radio_session::REJECT_REASON_COUNT] = {};
};

// Role B's tally of channel pre-screen probes on the channel it is dwelling on.
struct ChannelTally {
    uint8_t channel = 0;
    uint32_t received = 0;
    bool seen = false;
    uint32_t first_sequence = 0;
    uint32_t last_sequence = 0;
    // Probes that said they were sent on another channel: adjacent-channel leakage.
    uint32_t other_channel = 0;
    int32_t rssi_min = 0;
    int32_t rssi_max = 0;
    int64_t rssi_sum = 0;

    // Probes role A sent on this channel while role B was listening, inferred from the
    // sequence numbers seen. The ends of a dwell are partial visits, so this undercounts by
    // at most one visit's probes and never invents loss.
    uint32_t expected() const;
};

class Validator {
public:
    Validator(RecordSink& sink, const beacon::ProjectExpectation& expectation);

    // The committed StatusBeacon vector's body, against which role A's beacon is compared
    // field by field apart from status_flags and state_revision, which change at runtime.
    void set_status_reference(const beacon::StatusBeacon& reference) {
        status_reference_ = reference;
        has_status_reference_ = true;
    }

    // The committed ProjectBeacon vector's body bytes. Role A sends exactly these.
    void set_project_reference(const uint8_t* body, std::size_t length);

    void set_cycles_per_us(uint32_t cycles_per_us) {
        cycles_per_us_ = cycles_per_us;
    }

    // Times the validator's own checks into each RX record's third stage.
    void set_cycle_clock(radio_session::CycleClock clock) {
        clock_ = clock;
    }

    // Probes are tallied for `channel` from now on, and the previous tally is returned.
    ChannelTally begin_channel(uint8_t channel);

    void on_rt(int64_t rx_us, int32_t rssi, const radio_session::RxMeta& meta,
               const wire::RtReader& body);
    void on_project_beacon(int64_t rx_us, int32_t rssi, const radio_session::RxMeta& meta,
                           const beacon::ProjectBeacon& body);
    void on_status_beacon(int64_t rx_us, int32_t rssi, const radio_session::RxMeta& meta,
                          const beacon::StatusBeacon& body);
    void on_reject(int64_t rx_us, const radio_session::RejectInfo& info);

    // An authenticated ctl frame, which the ctl transport consumes. Role A's spend counters
    // from the one sequence its RT and beacons use, so the sequence must see them, or each
    // would count as a frame lost. Nothing else about it is checked here.
    void on_ctl(const radio_session::RxMeta& meta);

    // Freshness: a telemetry group whose age has passed its max_age_ms with no update is
    // reported stale once. Call often; the report says how late each detection was.
    void tick(int64_t now_us);

    const ValidatorTotals& totals() const {
        return totals_;
    }

    bool streaming() const {
        return streaming_;
    }

    void reset();

private:
    struct GroupState {
        bool seen = false;
        bool stale = false;
        int64_t fresh_until_us = 0;
    };

    void track_sequence(const wire::NetHeader& header);
    bool check_frame(const wire::RtReader& body, uint16_t& telemetry_groups_seen);

    RecordSink& sink_;
    beacon::ProjectExpectation expectation_;
    uint8_t project_reference_[beacon::PROJECT_BEACON_BYTES] = {};
    bool has_project_reference_ = false;
    beacon::StatusBeacon status_reference_;
    bool has_status_reference_ = false;
    uint32_t cycles_per_us_ = 0;
    radio_session::CycleClock clock_ = nullptr;

    ValidatorTotals totals_;

    bool have_sequence_ = false;
    uint16_t last_epoch_ = 0;
    uint32_t last_counter_ = 0;

    bool have_rt_ = false;
    int64_t last_rt_us_ = 0;
    int64_t last_telemetry_us_ = 0;

    GroupState groups_[TELEMETRY_GROUP_COUNT];

    bool streaming_ = true;
    int64_t streaming_changed_us_ = 0;
    bool have_status_ = false;
    int64_t last_status_us_ = 0;
    int64_t status_times_us_[7] = {};
    std::size_t status_time_count_ = 0;
    std::size_t status_time_next_ = 0;

    ChannelTally tally_;
};

}  // namespace bench
}  // namespace obduck
