// The Hub's simulated RT publication: cadence, ages, complete groups, the held group, and
// the beacons, over link_loopback.
//
// The keys here are arbitrary test bytes. A Hub uses only the keys in its provisioned bundle
// (D-060); nothing in this file can reach a product image.

#include "obduck/rt_publisher/rt_publisher.hpp"

#include "obduck/link_loopback/link_loopback.hpp"

#include "obduck_test.hpp"

#include <cmath>
#include <cstring>
#include <string>
#include <vector>

using namespace obduck;
using rt_publisher::GroupPlan;
using rt_publisher::HoldSchedule;
using rt_publisher::HubIdentity;
using rt_publisher::HubPublisher;
using rt_publisher::SimulatedTopic;
using rt_publisher::TopicPlan;

namespace {

const link::Address HUB_MAC = {{0x02, 0x11, 0x22, 0x33, 0x44, 0x01}};
const link::Address LISTENER_MAC = {{0x02, 0x11, 0x22, 0x33, 0x44, 0x10}};

// Three groups at 50, 20 and 5 Hz, shaped like the committed dictionary but not read from it.
TopicPlan three_groups() {
    TopicPlan plan;
    plan.topic_id = 1;
    plan.group_count = 3;
    plan.groups[0] = GroupPlan{0x0005, 20};
    plan.groups[1] = GroupPlan{0x0002, 50};
    plan.groups[2] = GroupPlan{0x00F8, 200};
    plan.boolean_slots = 0x0080;
    return plan;
}

class MemoryEpochStore : public wire::EpochStore {
public:
    wire::EpochLoad load_epoch(uint16_t& epoch_out) override {
        epoch_out = epoch;
        return wire::EpochLoad::FOUND;
    }
    bool store_epoch(uint16_t value) override {
        epoch = value;
        return true;
    }
    uint16_t epoch = 7;
};

radio_session::SessionConfig session_config(uint8_t address) {
    radio_session::SessionConfig config;
    config.own_address = address;
    for (std::size_t index = 0; index < config.project_id.size(); index = index + 1) {
        config.project_id[index] = static_cast<uint8_t>(0x10 + index);
        config.own_device_id[index] = static_cast<uint8_t>(address + index);
    }
    for (std::size_t index = 0; index < config.broadcast_key.size(); index = index + 1) {
        config.broadcast_key[index] = static_cast<uint8_t>(0x90 + index);
    }
    return config;
}

HubIdentity identity_for(const radio_session::SessionConfig& config) {
    HubIdentity identity;
    identity.project_id = config.project_id;
    identity.hub_device_id = config.own_device_id;
    identity.project_revision = 4;
    identity.dictionary_sha256.fill(0xd1);
    identity.espnow_channel = 6;
    identity.boot_nonce.fill(0x5e);
    return identity;
}

// What a listener on the same medium decoded.
class Listener : public radio_session::Receiver {
public:
    struct Frame {
        uint64_t t_us = 0;
        uint8_t dict_id = 0;
        uint8_t topic_id = 0;
        std::vector<wire::RtGroup> groups;
    };

    void on_rt(const radio_session::RxMeta& meta, const wire::RtReader& body) override {
        (void)meta;
        Frame frame;
        frame.t_us = body.header().t_us;
        frame.dict_id = body.header().dict_id;
        frame.topic_id = body.header().topic_id;
        for (std::size_t index = 0; index < body.group_count(); index = index + 1) {
            wire::RtGroup group;
            body.group_at(index, group);
            frame.groups.push_back(group);
        }
        frames.push_back(frame);
    }
    void on_project_beacon(const radio_session::RxMeta& meta, const beacon::ProjectBeacon& body) override {
        (void)meta;
        project_beacons.push_back(body);
    }
    void on_status_beacon(const radio_session::RxMeta& meta, const beacon::StatusBeacon& body) override {
        (void)meta;
        status_beacons.push_back(body);
    }

    std::vector<Frame> frames;
    std::vector<beacon::ProjectBeacon> project_beacons;
    std::vector<beacon::StatusBeacon> status_beacons;
};

struct Air {
    link_loopback::LoopbackNetwork network;
    link_loopback::LoopbackLink hub_link{network, HUB_MAC};
    link_loopback::LoopbackLink listener_link{network, LISTENER_MAC};
    MemoryEpochStore hub_epochs;
    MemoryEpochStore listener_epochs;
    wire::NonceSequencer hub_sequencer;
    wire::NonceSequencer listener_sequencer;
    radio_session::RadioSession hub{hub_link, hub_sequencer};
    radio_session::RadioSession listener_session{listener_link, listener_sequencer};
    Listener listener;
    SimulatedTopic source;
    HubPublisher publisher{hub, source};

    explicit Air(bool start_sequencer = true) {
        hub.configure(session_config(rt_publisher::HUB_ADDRESS));
        listener_session.configure(session_config(0x10));
        listener_session.set_receiver(&listener);
        if (start_sequencer) {
            hub_sequencer.begin_boot(hub_epochs);
        }
        source.attach(three_groups());
    }

    void run(uint64_t from_ms, uint64_t to_ms, uint64_t step_ms) {
        for (uint64_t now = from_ms; now <= to_ms; now = now + step_ms) {
            publisher.tick(now * 1000u);
            network.pump();
        }
    }
};

std::size_t groups_emitted(SimulatedTopic& source, uint64_t now_ms, wire::RtGroup* out) {
    return source.sample(now_ms, out, rt_publisher::MAX_GROUPS);
}

void set_unit(TopicPlan& plan, uint8_t slot, const char* unit) {
    std::memset(plan.units[slot], 0, sizeof(plan.units[slot]));
    std::memcpy(plan.units[slot], unit, std::strlen(unit));
}

// The three groups with the committed dictionary's units on their slots.
TopicPlan three_groups_with_units() {
    TopicPlan plan = three_groups();
    const char* const units[] = {"rpm", "kph", "pct", "degC", "degC", "kPa", "V", "bool"};
    for (uint8_t slot = 0; slot < 8; slot = slot + 1) {
        set_unit(plan, slot, units[slot]);
    }
    return plan;
}

struct Span {
    float low = INFINITY;
    float high = -INFINITY;
};

// The lowest and highest value a slot takes over a minute, every slot's period several times.
Span span_of(const SimulatedTopic& source, uint8_t slot) {
    Span span;
    for (uint64_t now = 0; now < 60000; now = now + 7) {
        const float value = source.value_for_slot(slot, now);
        span.low = value < span.low ? value : span.low;
        span.high = value > span.high ? value : span.high;
    }
    return span;
}

// Within [low, high], and reaching within 1% of the span of both ends.
bool sweeps(const Span& span, float low, float high) {
    const float margin = (high - low) * 0.01f;
    return span.low >= low && span.high <= high && span.low <= low + margin &&
           span.high >= high - margin;
}

}  // namespace

// --- the plan --------------------------------------------------------------------------------

OBDUCK_TEST(a_plan_needs_groups_with_members_periods_and_no_shared_slot) {
    OBDUCK_CHECK(rt_publisher::plan_is_valid(three_groups()));

    TopicPlan empty;
    OBDUCK_CHECK(!rt_publisher::plan_is_valid(empty));

    TopicPlan shared = three_groups();
    shared.groups[1].members = 0x0003;  // slot 0 is in group 0 already
    OBDUCK_CHECK(!rt_publisher::plan_is_valid(shared));

    TopicPlan no_members = three_groups();
    no_members.groups[2].members = 0;
    OBDUCK_CHECK(!rt_publisher::plan_is_valid(no_members));

    TopicPlan no_period = three_groups();
    no_period.groups[0].period_ms = 0;
    OBDUCK_CHECK(!rt_publisher::plan_is_valid(no_period));

    TopicPlan too_many = three_groups();
    too_many.group_count = rt_publisher::MAX_GROUPS + 1;
    OBDUCK_CHECK(!rt_publisher::plan_is_valid(too_many));

    SimulatedTopic source;
    OBDUCK_CHECK(!source.attach(shared));
    OBDUCK_CHECK(!source.is_attached());
}

OBDUCK_TEST(a_declared_rate_becomes_a_period_and_a_nonsense_rate_becomes_none) {
    OBDUCK_CHECK_EQ(rt_publisher::period_for_rate(50.0f), 20u);
    OBDUCK_CHECK_EQ(rt_publisher::period_for_rate(20.0f), 50u);
    OBDUCK_CHECK_EQ(rt_publisher::period_for_rate(5.0f), 200u);
    OBDUCK_CHECK_EQ(rt_publisher::period_for_rate(0.5f), 2000u);
    OBDUCK_CHECK_EQ(rt_publisher::period_for_rate(0.0f), 0u);
    OBDUCK_CHECK_EQ(rt_publisher::period_for_rate(-5.0f), 0u);
    OBDUCK_CHECK_EQ(rt_publisher::period_for_rate(5000.0f), 0u);
    OBDUCK_CHECK_EQ(rt_publisher::period_for_rate(std::nanf("")), 0u);
}

// --- the simulated source --------------------------------------------------------------------

OBDUCK_TEST(each_group_is_emitted_on_its_own_cadence_with_its_own_age) {
    SimulatedTopic source;
    OBDUCK_CHECK(source.attach(three_groups()));
    wire::RtGroup out[rt_publisher::MAX_GROUPS];

    // At start every group is due, acquired now.
    OBDUCK_CHECK_EQ(groups_emitted(source, 1000, out), std::size_t{3});
    OBDUCK_CHECK_EQ(out[0].age_ms, uint16_t{0});

    // Nothing is due 10 ms later.
    OBDUCK_CHECK_EQ(groups_emitted(source, 1010, out), std::size_t{0});

    // The 50 Hz group fell due at 1020; sampled 3 ms late, it says so.
    OBDUCK_CHECK_EQ(groups_emitted(source, 1023, out), std::size_t{1});
    OBDUCK_CHECK_EQ(out[0].present, uint16_t{0x0005});
    OBDUCK_CHECK_EQ(out[0].age_ms, uint16_t{3});

    // At 1050 the 50 Hz group (due 1040) and the 20 Hz group (due 1050) are both due.
    OBDUCK_CHECK_EQ(groups_emitted(source, 1050, out), std::size_t{2});
    OBDUCK_CHECK_EQ(out[0].present, uint16_t{0x0005});
    OBDUCK_CHECK_EQ(out[0].age_ms, uint16_t{10});
    OBDUCK_CHECK_EQ(out[1].present, uint16_t{0x0002});
    OBDUCK_CHECK_EQ(out[1].age_ms, uint16_t{0});

    // Over one second the three groups are emitted about 50, 20 and 5 times.
    std::size_t counts[3] = {0, 0, 0};
    for (uint64_t now = 2000; now < 3000; now = now + 1) {
        const std::size_t emitted = groups_emitted(source, now, out);
        for (std::size_t index = 0; index < emitted; index = index + 1) {
            for (std::size_t group = 0; group < 3; group = group + 1) {
                if (out[index].present == source.plan().groups[group].members) {
                    counts[group] = counts[group] + 1;
                }
            }
        }
    }
    OBDUCK_CHECK_EQ(counts[0], std::size_t{50});
    OBDUCK_CHECK_EQ(counts[1], std::size_t{20});
    OBDUCK_CHECK_EQ(counts[2], std::size_t{5});
}

OBDUCK_TEST(an_emitted_group_carries_every_member_and_only_its_members) {
    SimulatedTopic source;
    source.attach(three_groups());
    wire::RtGroup out[rt_publisher::MAX_GROUPS];
    const std::size_t emitted = groups_emitted(source, 0, out);
    OBDUCK_CHECK_EQ(emitted, std::size_t{3});
    for (std::size_t index = 0; index < emitted; index = index + 1) {
        OBDUCK_CHECK_EQ(out[index].present, source.plan().groups[index].members);
        for (uint8_t slot = 0; slot < 16; slot = slot + 1) {
            if ((out[index].present & (1u << slot)) != 0) {
                OBDUCK_CHECK(out[index].values[slot] == source.value_for_slot(slot, 0));
            }
        }
    }
}

OBDUCK_TEST(values_are_anonymous_sweeps_and_booleans_are_zero_or_one) {
    SimulatedTopic source;
    source.attach(three_groups());
    bool moved = false;
    const float first = source.value_for_slot(0, 0);
    for (uint64_t now = 0; now < 60000; now = now + 37) {
        for (uint8_t slot = 0; slot < 8; slot = slot + 1) {
            const float value = source.value_for_slot(slot, now);
            OBDUCK_CHECK(value >= 0.0f && value <= 100.0f);
            if (slot == 7) {
                OBDUCK_CHECK(value == 0.0f || value == 1.0f);
            }
        }
        moved = moved || source.value_for_slot(0, now) != first;
    }
    OBDUCK_CHECK(moved);
    // Deterministic: the same instant gives the same value.
    OBDUCK_CHECK(source.value_for_slot(3, 12345) == source.value_for_slot(3, 12345));
}

OBDUCK_TEST(each_slot_sweeps_the_range_of_its_declared_unit) {
    SimulatedTopic source;
    OBDUCK_CHECK(source.attach(three_groups_with_units()));
    OBDUCK_CHECK(sweeps(span_of(source, 0), 0.0f, 8000.0f));     // rpm
    OBDUCK_CHECK(sweeps(span_of(source, 1), 0.0f, 200.0f));      // kph
    OBDUCK_CHECK(sweeps(span_of(source, 2), 0.0f, 100.0f));      // pct
    OBDUCK_CHECK(sweeps(span_of(source, 3), -10.0f, 110.0f));    // degC
    OBDUCK_CHECK(sweeps(span_of(source, 4), -10.0f, 110.0f));    // degC
    OBDUCK_CHECK(sweeps(span_of(source, 5), 20.0f, 250.0f));     // kPa
    OBDUCK_CHECK(sweeps(span_of(source, 6), 11.0f, 15.0f));      // V
    for (uint64_t now = 0; now < 60000; now = now + 37) {
        const float value = source.value_for_slot(7, now);
        OBDUCK_CHECK(value == 0.0f || value == 1.0f);
    }
}

OBDUCK_TEST(the_range_follows_the_unit_not_the_slot_and_an_unknown_unit_sweeps_zero_to_one_hundred) {
    TopicPlan plan = three_groups_with_units();
    set_unit(plan, 0, "furlong");
    set_unit(plan, 5, "rpm");
    plan.units[6][0] = '\0';
    SimulatedTopic source;
    OBDUCK_CHECK(source.attach(plan));
    OBDUCK_CHECK(sweeps(span_of(source, 0), 0.0f, 100.0f));
    OBDUCK_CHECK(sweeps(span_of(source, 5), 0.0f, 8000.0f));
    OBDUCK_CHECK(sweeps(span_of(source, 6), 0.0f, 100.0f));

    // A unit is matched whole: neither a prefix nor a different case is the same unit.
    set_unit(plan, 0, "rp");
    set_unit(plan, 5, "RPM");
    set_unit(plan, 6, "Volts");
    OBDUCK_CHECK(source.attach(plan));
    OBDUCK_CHECK(sweeps(span_of(source, 0), 0.0f, 100.0f));
    OBDUCK_CHECK(sweeps(span_of(source, 5), 0.0f, 100.0f));
    OBDUCK_CHECK(sweeps(span_of(source, 6), 0.0f, 100.0f));
}

OBDUCK_TEST(a_held_group_is_not_emitted_while_the_others_keep_coming) {
    SimulatedTopic source;
    source.attach(three_groups());
    HoldSchedule hold;
    hold.enabled = true;
    hold.group = 2;
    hold.period_ms = 1000;
    hold.hold_ms = 400;
    source.set_hold(hold);

    OBDUCK_CHECK(!rt_publisher::hold_active(hold, 599));
    OBDUCK_CHECK(rt_publisher::hold_active(hold, 600));
    OBDUCK_CHECK(rt_publisher::hold_active(hold, 999));
    OBDUCK_CHECK(!rt_publisher::hold_active(hold, 1000));

    wire::RtGroup out[rt_publisher::MAX_GROUPS];
    std::size_t held_seen = 0;
    std::size_t fast_seen = 0;
    std::size_t held_seen_outside = 0;
    for (uint64_t now = 0; now < 3000; now = now + 1) {
        const std::size_t emitted = groups_emitted(source, now, out);
        for (std::size_t index = 0; index < emitted; index = index + 1) {
            if (out[index].present == 0x00F8) {
                if (rt_publisher::hold_active(hold, now)) {
                    held_seen = held_seen + 1;
                } else {
                    held_seen_outside = held_seen_outside + 1;
                }
            }
            if (out[index].present == 0x0005 && rt_publisher::hold_active(hold, now)) {
                fast_seen = fast_seen + 1;
            }
        }
    }
    OBDUCK_CHECK_EQ(held_seen, std::size_t{0});
    OBDUCK_CHECK(held_seen_outside > 0);
    OBDUCK_CHECK(fast_seen > 50);
}

// --- the publisher on the air ----------------------------------------------------------------

OBDUCK_TEST(start_sends_both_beacons_at_once_and_rt_follows) {
    Air air;
    OBDUCK_CHECK(air.publisher.start(identity_for(air.hub.config()), 0));
    air.run(0, 1000, 5);

    OBDUCK_CHECK(air.listener.project_beacons.size() >= 2);
    OBDUCK_CHECK(air.listener.status_beacons.size() >= 2);
    if (!air.listener.project_beacons.empty()) {
        const beacon::ProjectBeacon& beacon = air.listener.project_beacons.front();
        OBDUCK_CHECK(beacon.project_id == air.hub.config().project_id);
        OBDUCK_CHECK(beacon.hub_device_id == air.hub.config().own_device_id);
        OBDUCK_CHECK_EQ(beacon.project_revision, 4u);
        OBDUCK_CHECK_EQ(beacon.espnow_channel, uint8_t{6});
        OBDUCK_CHECK_EQ(beacon.signal_dictionary_sha256[0], uint8_t{0xd1});
    }
    if (!air.listener.status_beacons.empty()) {
        const beacon::StatusBeacon& status = air.listener.status_beacons.front();
        OBDUCK_CHECK((status.status_flags & beacon::STATUS_FLAG_STREAMING) != 0);
        OBDUCK_CHECK_EQ(status.can_mode, uint8_t{0});  // listen-only; nothing here changes it
        OBDUCK_CHECK_EQ(status.boot_nonce[0], uint8_t{0x5e});
    }

    // A frame whenever any group is due: every 20 ms for the 50 Hz group from 0 to 1000, plus
    // the ten instants (50, 150, ... 950) when only the 20 Hz group is. Each frame is stamped
    // with the Hub's own time.
    OBDUCK_CHECK_EQ(air.listener.frames.size(), std::size_t{61});
    uint64_t previous = 0;
    for (const Listener::Frame& frame : air.listener.frames) {
        OBDUCK_CHECK_EQ(frame.dict_id, rt_publisher::MVP_DICT_ID);
        OBDUCK_CHECK_EQ(frame.topic_id, uint8_t{1});
        OBDUCK_CHECK(frame.t_us >= previous);
        previous = frame.t_us;
        OBDUCK_CHECK(!frame.groups.empty());
    }
    OBDUCK_CHECK_EQ(air.publisher.counters().send_failures, 0u);
}

OBDUCK_TEST(nothing_reaches_the_air_before_the_epoch_is_persisted) {
    // D-045: a Hub whose sequencer did not start sends nothing, and counts every refusal.
    Air air(false);
    air.publisher.start(identity_for(air.hub.config()), 0);
    air.run(0, 500, 5);
    OBDUCK_CHECK(air.listener.frames.empty());
    OBDUCK_CHECK(air.listener.project_beacons.empty());
    OBDUCK_CHECK_EQ(air.network.delivered_count(), std::size_t{0});
    OBDUCK_CHECK(air.publisher.counters().send_failures > 0);
    OBDUCK_CHECK(air.publisher.counters().last_failure == radio_session::SendStatus::SEQUENCER_REFUSED);
}

OBDUCK_TEST(a_publisher_without_a_plan_does_not_start) {
    link_loopback::LoopbackNetwork network;
    link_loopback::LoopbackLink link(network, HUB_MAC);
    wire::NonceSequencer sequencer;
    radio_session::RadioSession session(link, sequencer);
    SimulatedTopic source;
    HubPublisher publisher(session, source);
    OBDUCK_CHECK(!publisher.start(HubIdentity(), 0));
    publisher.tick(1000);
    OBDUCK_CHECK_EQ(network.pending_count(), std::size_t{0});
}

// --- stopping and restarting RT for the current boot (D-049) --------------------------------

namespace {

// Counts the ticks at which the source acquired something, whether or not the radio carried
// it.
class CountingObserver : public rt_publisher::RtObserver {
public:
    void on_tick(uint64_t now_us, const wire::RtGroup* acquired, std::size_t count) override {
        (void)now_us;
        (void)acquired;
        if (count > 0) {
            acquisitions = acquisitions + 1;
        }
    }
    std::size_t acquisitions = 0;
};

bool says_streaming(const beacon::StatusBeacon& body) {
    return (body.status_flags & beacon::STATUS_FLAG_STREAMING) != 0;
}

}  // namespace

OBDUCK_TEST(stopping_rt_silences_the_frames_and_the_status_beacon_says_so_at_once) {
    Air air;
    OBDUCK_CHECK(air.publisher.start(identity_for(air.hub.config()), 0));
    air.run(0, 300, 5);
    OBDUCK_CHECK(air.publisher.streaming());
    const std::size_t frames = air.listener.frames.size();
    const std::size_t beacons = air.listener.status_beacons.size();
    OBDUCK_CHECK(frames > 0);

    air.publisher.set_streaming(false);
    OBDUCK_CHECK(!air.publisher.streaming_requested());
    OBDUCK_CHECK(!air.publisher.streaming());
    air.run(305, 305, 5);
    // The change goes out at once, not at the next one-second beacon.
    OBDUCK_CHECK_EQ(air.listener.status_beacons.size(), beacons + 1);
    OBDUCK_CHECK(!says_streaming(air.listener.status_beacons.back()));

    air.run(310, 3000, 5);
    OBDUCK_CHECK_EQ(air.listener.frames.size(), frames);
    // The beacons carry on, every second, all saying stopped.
    OBDUCK_CHECK(air.listener.status_beacons.size() >= beacons + 3);
    OBDUCK_CHECK(air.listener.project_beacons.size() >= 3);
    for (std::size_t index = beacons; index < air.listener.status_beacons.size(); index = index + 1) {
        OBDUCK_CHECK(!says_streaming(air.listener.status_beacons[index]));
        OBDUCK_CHECK_EQ(air.listener.status_beacons[index].can_mode, uint8_t{0});
    }
    OBDUCK_CHECK_EQ(air.publisher.counters().send_failures, 0u);
}

OBDUCK_TEST(restarting_rt_resumes_the_frames_and_the_streaming_flag) {
    Air air;
    OBDUCK_CHECK(air.publisher.start(identity_for(air.hub.config()), 0));
    air.publisher.set_streaming(false);
    air.run(0, 1000, 5);
    OBDUCK_CHECK(air.listener.frames.empty());
    const std::size_t beacons = air.listener.status_beacons.size();

    air.publisher.set_streaming(true);
    OBDUCK_CHECK(air.publisher.streaming());
    air.run(1005, 2000, 5);
    OBDUCK_CHECK(air.listener.frames.size() > 40);
    OBDUCK_CHECK(air.listener.status_beacons.size() > beacons);
    OBDUCK_CHECK(says_streaming(air.listener.status_beacons[beacons]));
    // Each group comes back acquired on its cadence, not as a burst of old acquisitions.
    for (const Listener::Frame& frame : air.listener.frames) {
        for (const wire::RtGroup& group : frame.groups) {
            OBDUCK_CHECK(group.age_ms < 200);
        }
    }
}

OBDUCK_TEST(acquisition_carries_on_while_rt_is_stopped) {
    // The Console's view of the Hub's values is acquisition, not RT.
    Air air;
    CountingObserver observer;
    air.publisher.set_observer(&observer);
    OBDUCK_CHECK(air.publisher.start(identity_for(air.hub.config()), 0));
    air.run(0, 995, 5);
    const std::size_t streaming = observer.acquisitions;
    OBDUCK_CHECK(streaming > 0);
    air.publisher.set_streaming(false);
    air.run(1000, 1995, 5);
    OBDUCK_CHECK_EQ(observer.acquisitions - streaming, streaming);
    OBDUCK_CHECK_EQ(air.listener.frames.size(), streaming);
}

OBDUCK_TEST(the_state_revision_rides_the_status_beacon_and_a_change_sends_one_at_once) {
    Air air;
    OBDUCK_CHECK(air.publisher.start(identity_for(air.hub.config()), 0));
    air.run(0, 300, 5);
    const std::size_t beacons = air.listener.status_beacons.size();
    OBDUCK_CHECK(beacons > 0);
    OBDUCK_CHECK_EQ(air.listener.status_beacons.back().state_revision, 0u);

    air.publisher.set_state_revision(4);
    air.run(305, 305, 5);
    OBDUCK_CHECK_EQ(air.listener.status_beacons.size(), beacons + 1);
    OBDUCK_CHECK_EQ(air.listener.status_beacons.back().state_revision, 4u);
    OBDUCK_CHECK(says_streaming(air.listener.status_beacons.back()));

    // Asking for what is already so sends nothing extra.
    air.publisher.set_state_revision(4);
    air.publisher.set_streaming(true);
    air.run(310, 900, 5);
    OBDUCK_CHECK_EQ(air.listener.status_beacons.size(), beacons + 1);
}

OBDUCK_TEST(a_stop_asked_for_before_start_holds_and_nothing_streams_after_start) {
    Air air;
    OBDUCK_CHECK(air.publisher.streaming_requested());
    OBDUCK_CHECK(!air.publisher.streaming());
    air.publisher.set_streaming(false);
    OBDUCK_CHECK(air.publisher.start(identity_for(air.hub.config()), 0));
    OBDUCK_CHECK(!air.publisher.streaming());
    air.run(0, 500, 5);
    OBDUCK_CHECK(air.listener.frames.empty());
    OBDUCK_CHECK(!air.listener.status_beacons.empty());
    OBDUCK_CHECK(!says_streaming(air.listener.status_beacons.front()));
}
