// The Hub's own RT as the Console's TelemetryEvent, against the Hub's real publisher over
// link_loopback (gate G2, D-081).
//
// The plan and the layout are read from the committed dictionary by product_stack's canonical
// parser, as they are on the Hub. A listener on the same loopback medium decodes what the radio
// carried, so an event's values can be checked against the frames the Gauges would receive.
//
// The keys are arbitrary test bytes. A Hub uses only the keys in its provisioned bundle
// (D-060).

#include "obduck/hub_runtime/telemetry_view.hpp"

#include "obduck/link_loopback/link_loopback.hpp"
#include "obduck/product_stack/telemetry_layout.hpp"
#include "obduck/product_stack/topic_plan.hpp"
#include "obduck/rt_publisher/rt_publisher.hpp"
#include "obduck/usb_protocol/telemetry.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "obduck_test.hpp"

#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace obduck;
using hub_runtime::HubTelemetry;
using hub_runtime::TelemetryLayout;
using usb_protocol::TelemetryEvent;

namespace {

const link::Address HUB_MAC = {{0x02, 0xaa, 0x00, 0x00, 0x00, 0x01}};
const link::Address LISTENER_MAC = {{0x02, 0xcc, 0x00, 0x00, 0x00, 0x20}};

constexpr uint16_t AGE_UNKNOWN = 0xFFFF;

std::string committed_dictionary() {
    const std::string path =
        std::string(vectors::testvectors_directory()) + "/../generated/sigdict_canonical_v1.txt";
    std::ifstream file(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
}

// Retiring slot 1, the only member of passive_vehicle, leaves that group declared but with
// nothing to publish: the plan has two groups where the dictionary declares three.
std::string dictionary_without_slot_1() {
    std::string text = committed_dictionary();
    const std::size_t begin = text.find("slot.001.status=active\n");
    const std::size_t end = text.find("slot.002.status=");
    if (begin == std::string::npos || end == std::string::npos) {
        std::abort();
    }
    text.replace(begin, end - begin,
                 "slot.001.status=retired\nslot.001.name=vehicle_speed\nslot.001.unit=kph\nslot.001.type=f32\n");
    return text;
}

const uint8_t* bytes_of(const std::string& text) {
    return reinterpret_cast<const uint8_t*>(text.data());
}

usb_protocol::Sha256 dictionary_hash() {
    usb_protocol::Sha256 hash;
    uint8_t bytes[32];
    for (std::size_t index = 0; index < sizeof(bytes); index = index + 1) {
        bytes[index] = static_cast<uint8_t>(0xd0 + index);
    }
    hash.assign(bytes, sizeof(bytes));
    return hash;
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
    uint16_t epoch = 9;
};

radio_session::SessionConfig session_config(uint8_t address) {
    radio_session::SessionConfig config;
    config.own_address = address;
    for (std::size_t index = 0; index < config.project_id.size(); index = index + 1) {
        config.project_id[index] = static_cast<uint8_t>(0x40 + index);
        config.own_device_id[index] = static_cast<uint8_t>(address + index);
    }
    for (std::size_t index = 0; index < config.broadcast_key.size(); index = index + 1) {
        config.broadcast_key[index] = static_cast<uint8_t>(0x70 + index);
    }
    return config;
}

// Records what a Console would be sent. `hz` is the subscription; zero is none.
class RecordingOutlet : public hub_runtime::TelemetryOutlet {
public:
    uint32_t granted_hz() const override {
        return hz;
    }
    void publish(const TelemetryEvent& event) override {
        events.push_back(event);
    }

    uint32_t hz = 0;
    std::vector<TelemetryEvent> events;
};

// The device's arrangement: the product stack's lock-free single-slot publisher, which only
// the Console's reader ever empties.
class PublisherOutlet : public hub_runtime::TelemetryOutlet {
public:
    uint32_t granted_hz() const override {
        return hz;
    }
    void publish(const TelemetryEvent& event) override {
        publisher.publish(event);
    }

    uint32_t hz = 0;
    usb_protocol::TelemetryPublisher publisher;
};

// What the Gauges would receive: each RT frame's groups, by slot.
class Listener : public radio_session::Receiver {
public:
    void on_rt(const radio_session::RxMeta& meta, const wire::RtReader& body) override {
        (void)meta;
        frames = frames + 1;
        wire::RtGroup group;
        for (std::size_t index = 0; index < body.group_count(); index = index + 1) {
            if (!body.group_at(index, group)) {
                continue;
            }
            for (std::size_t slot = 0; slot < wire::MAX_SLOTS_PER_TOPIC; slot = slot + 1) {
                if ((group.present & (1u << slot)) != 0) {
                    last_value[slot] = group.values[slot];
                    heard[slot] = true;
                }
            }
        }
    }
    void on_project_beacon(const radio_session::RxMeta& meta, const beacon::ProjectBeacon& body) override {
        (void)meta;
        (void)body;
    }
    void on_status_beacon(const radio_session::RxMeta& meta, const beacon::StatusBeacon& body) override {
        (void)meta;
        (void)body;
    }

    std::size_t frames = 0;
    float last_value[wire::MAX_SLOTS_PER_TOPIC] = {};
    bool heard[wire::MAX_SLOTS_PER_TOPIC] = {};
};

// The Hub's publisher on a loopback medium, its plan and the view's layout read from one
// dictionary text.
struct Hub {
    link_loopback::LoopbackNetwork network;
    link_loopback::LoopbackLink hub_link{network, HUB_MAC};
    link_loopback::LoopbackLink listener_link{network, LISTENER_MAC};
    MemoryEpochStore hub_epochs;
    MemoryEpochStore listener_epochs;
    wire::NonceSequencer hub_sequencer;
    wire::NonceSequencer listener_sequencer;
    radio_session::RadioSession session{hub_link, hub_sequencer};
    radio_session::RadioSession listener_session{listener_link, listener_sequencer};
    Listener listener;
    rt_publisher::SimulatedTopic source;
    rt_publisher::HubPublisher publisher{session, source};
    rt_publisher::TopicPlan plan;
    TelemetryLayout layout;
    // The plan and the layout both read, and the source attached. Every test checks it first.
    bool ready = false;

    explicit Hub(const std::string& dictionary) {
        session.configure(session_config(rt_publisher::HUB_ADDRESS));
        listener_session.configure(session_config(0x20));
        listener_session.set_receiver(&listener);
        hub_sequencer.begin_boot(hub_epochs);
        const product_stack::PlanStatus plan_status =
            product_stack::topic_plan_from_dictionary(bytes_of(dictionary), dictionary.size(), plan);
        const product_stack::PlanStatus layout_status = product_stack::telemetry_layout_from_dictionary(
            bytes_of(dictionary), dictionary.size(), layout);
        ready = plan_status == product_stack::PlanStatus::OK &&
                layout_status == product_stack::PlanStatus::OK && source.attach(plan);
    }

    bool start(rt_publisher::RtObserver* observer) {
        publisher.set_observer(observer);
        rt_publisher::HubIdentity identity;
        identity.project_id = session.config().project_id;
        identity.hub_device_id = session.config().own_device_id;
        identity.project_revision = 2;
        identity.espnow_channel = 6;
        identity.boot_nonce.fill(0x33);
        return publisher.start(identity, 0);
    }

    // The publisher's 5 ms tick, as hub_radio.cpp runs it.
    void run(uint64_t from_ms, uint64_t to_ms) {
        for (uint64_t now = from_ms; now <= to_ms; now = now + 5) {
            publisher.tick(now * 1000u);
            network.pump();
        }
    }
};

const usb_protocol::TelemetrySignal* signal_for(const TelemetryEvent& event, uint32_t slot) {
    for (std::size_t index = 0; index < event.signal_count; index = index + 1) {
        if (event.signals[index].slot == slot) {
            return &event.signals[index];
        }
    }
    return nullptr;
}

// A one-group layout for driving the view by hand: slots 0 and 1 in group 0, slot 2 in group 1.
TelemetryLayout two_groups() {
    TelemetryLayout layout;
    layout.group_count = 2;
    layout.active_slots = 0x0007;
    layout.slot_group[0] = 0;
    layout.slot_group[1] = 0;
    layout.slot_group[2] = 1;
    layout.slot_max_age_ms[0] = 100;
    layout.slot_max_age_ms[1] = 300;
    layout.slot_max_age_ms[2] = 100;
    return layout;
}

wire::RtGroup group_of(uint16_t present, uint16_t age_ms, float value) {
    wire::RtGroup group;
    group.present = present;
    group.age_ms = age_ms;
    for (std::size_t slot = 0; slot < wire::MAX_SLOTS_PER_TOPIC; slot = slot + 1) {
        group.values[slot] = value + static_cast<float>(slot);
    }
    return group;
}

}  // namespace

// --- the layout ------------------------------------------------------------------------------

OBDUCK_TEST(the_committed_dictionary_gives_every_group_and_every_active_slot) {
    const std::string text = committed_dictionary();
    TelemetryLayout layout;
    OBDUCK_CHECK(product_stack::telemetry_layout_from_dictionary(bytes_of(text), text.size(), layout) ==
                 product_stack::PlanStatus::OK);

    // Groups in the dictionary's order: passive_engine, passive_vehicle, polled_obd.
    OBDUCK_CHECK_EQ(layout.group_count, std::size_t{3});
    OBDUCK_CHECK_EQ(layout.active_slots, uint16_t{0x00FF});
    OBDUCK_CHECK_EQ(layout.slot_group[0], uint8_t{0});
    OBDUCK_CHECK_EQ(layout.slot_group[1], uint8_t{1});
    OBDUCK_CHECK_EQ(layout.slot_group[2], uint8_t{0});
    for (uint8_t slot = 3; slot < 8; slot = slot + 1) {
        OBDUCK_CHECK_EQ(layout.slot_group[slot], uint8_t{2});
    }
    OBDUCK_CHECK_EQ(layout.slot_max_age_ms[0], uint16_t{200});
    OBDUCK_CHECK_EQ(layout.slot_max_age_ms[5], uint16_t{1500});
    OBDUCK_CHECK_EQ(layout.slot_max_age_ms[7], uint16_t{5000});
    OBDUCK_CHECK(hub_runtime::layout_is_valid(layout));
}

OBDUCK_TEST(a_retired_slot_is_left_out_and_its_group_is_still_declared) {
    const std::string text = dictionary_without_slot_1();
    TelemetryLayout layout;
    OBDUCK_CHECK(product_stack::telemetry_layout_from_dictionary(bytes_of(text), text.size(), layout) ==
                 product_stack::PlanStatus::OK);
    OBDUCK_CHECK_EQ(layout.group_count, std::size_t{3});
    OBDUCK_CHECK_EQ(layout.active_slots, uint16_t{0x00FD});
}

OBDUCK_TEST(text_that_is_not_a_dictionary_gives_no_layout) {
    TelemetryLayout layout;
    const std::string junk = "not a dictionary\n";
    OBDUCK_CHECK(product_stack::telemetry_layout_from_dictionary(bytes_of(junk), junk.size(), layout) ==
                 product_stack::PlanStatus::NOT_CANONICAL);
    OBDUCK_CHECK_EQ(layout.active_slots, uint16_t{0});
}

OBDUCK_TEST(a_layout_needs_groups_active_slots_and_legal_ages) {
    OBDUCK_CHECK(hub_runtime::layout_is_valid(two_groups()));

    TelemetryLayout no_groups = two_groups();
    no_groups.group_count = 0;
    OBDUCK_CHECK(!hub_runtime::layout_is_valid(no_groups));

    TelemetryLayout too_many = two_groups();
    too_many.group_count = hub_runtime::MAX_GROUPS + 1;
    OBDUCK_CHECK(!hub_runtime::layout_is_valid(too_many));

    TelemetryLayout no_slots = two_groups();
    no_slots.active_slots = 0;
    OBDUCK_CHECK(!hub_runtime::layout_is_valid(no_slots));

    TelemetryLayout undeclared = two_groups();
    undeclared.slot_group[2] = 2;
    OBDUCK_CHECK(!hub_runtime::layout_is_valid(undeclared));

    TelemetryLayout never_fresh = two_groups();
    never_fresh.slot_max_age_ms[1] = 0;
    OBDUCK_CHECK(!hub_runtime::layout_is_valid(never_fresh));

    TelemetryLayout sentinel = two_groups();
    sentinel.slot_max_age_ms[1] = AGE_UNKNOWN;
    OBDUCK_CHECK(!hub_runtime::layout_is_valid(sentinel));

    RecordingOutlet outlet;
    HubTelemetry view(outlet);
    OBDUCK_CHECK(!view.attach(no_slots, dictionary_hash()));
    OBDUCK_CHECK(!view.attach(two_groups(), usb_protocol::Sha256()));
    OBDUCK_CHECK(!view.is_attached());
    outlet.hz = 50;
    view.on_tick(1000, nullptr, 0);
    OBDUCK_CHECK(outlet.events.empty());
}

// --- the Hub's own values --------------------------------------------------------------------

OBDUCK_TEST(an_event_carries_the_values_the_radio_carried_with_the_hubs_time_and_ages) {
    Hub hub(committed_dictionary());
    OBDUCK_CHECK(hub.ready);
    RecordingOutlet outlet;
    HubTelemetry view(outlet);
    OBDUCK_CHECK(view.attach(hub.layout, dictionary_hash()));
    outlet.hz = 50;
    OBDUCK_CHECK(hub.start(&view));
    hub.run(0, 1003);

    OBDUCK_CHECK(!outlet.events.empty());
    const TelemetryEvent& event = outlet.events.back();
    OBDUCK_CHECK(event.dictionary_sha256.equals(dictionary_hash()));
    // The Hub's clock at the tick the event describes.
    OBDUCK_CHECK_EQ(event.monotonic_us % 5000u, uint64_t{0});
    OBDUCK_CHECK(event.monotonic_us >= 980000u && event.monotonic_us <= 1003000u);

    // Every declared group, numbered as the dictionary numbers them, each within its period.
    OBDUCK_CHECK_EQ(event.age_count, std::size_t{3});
    const uint32_t periods[3] = {20, 50, 200};
    for (std::size_t group = 0; group < event.age_count; group = group + 1) {
        OBDUCK_CHECK_EQ(event.ages[group].acquisition_group, static_cast<uint32_t>(group));
        OBDUCK_CHECK(event.ages[group].age_ms < periods[group]);
        OBDUCK_CHECK(!event.ages[group].stale);
    }

    // Every active slot once, valid, carrying exactly what the last RT frame carried for it:
    // the Console sees the Gauges' values, not a second sampling of the source.
    OBDUCK_CHECK_EQ(event.signal_count, std::size_t{8});
    for (uint32_t slot = 0; slot < 8; slot = slot + 1) {
        const usb_protocol::TelemetrySignal* signal = signal_for(event, slot);
        OBDUCK_CHECK(signal != nullptr);
        if (signal == nullptr) {
            continue;
        }
        OBDUCK_CHECK(signal->valid);
        OBDUCK_CHECK_EQ(signal->acquisition_group, static_cast<uint32_t>(hub.layout.slot_group[slot]));
        OBDUCK_CHECK(hub.listener.heard[slot]);
        OBDUCK_CHECK(signal->value == hub.listener.last_value[slot]);
    }
    OBDUCK_CHECK_EQ(view.counters().groups_refused, 0u);
}

OBDUCK_TEST(groups_are_numbered_as_the_dictionary_numbers_them_not_as_the_plan_does) {
    // passive_vehicle has no active member: the plan leaves it out and has two groups, and
    // polled_obd is the plan's second. The Console names groups by the dictionary's index, so
    // polled_obd must stay group 2 and group 1 must say it was never acquired.
    Hub hub(dictionary_without_slot_1());
    OBDUCK_CHECK(hub.ready);
    OBDUCK_CHECK_EQ(hub.plan.group_count, std::size_t{2});
    RecordingOutlet outlet;
    HubTelemetry view(outlet);
    OBDUCK_CHECK(view.attach(hub.layout, dictionary_hash()));
    outlet.hz = 20;
    OBDUCK_CHECK(hub.start(&view));
    hub.run(0, 500);

    OBDUCK_CHECK(!outlet.events.empty());
    const TelemetryEvent& event = outlet.events.back();
    OBDUCK_CHECK_EQ(event.age_count, std::size_t{3});
    OBDUCK_CHECK_EQ(event.ages[1].age_ms, uint32_t{AGE_UNKNOWN});
    OBDUCK_CHECK(event.ages[1].stale);
    OBDUCK_CHECK(!event.ages[2].stale);
    OBDUCK_CHECK(signal_for(event, 1) == nullptr);
    const usb_protocol::TelemetrySignal* coolant = signal_for(event, 3);
    OBDUCK_CHECK(coolant != nullptr && coolant->acquisition_group == 2 && coolant->valid);
    OBDUCK_CHECK_EQ(view.counters().groups_refused, 0u);
}

OBDUCK_TEST(a_held_group_goes_stale_and_blank_while_the_others_stay_fresh) {
    Hub hub(committed_dictionary());
    OBDUCK_CHECK(hub.ready);
    // polled_obd, plan group 2, held from 4 s to 10 s of every 10 s. Its strictest member
    // allows 1500 ms, its most lenient 5000 ms.
    rt_publisher::HoldSchedule hold;
    hold.enabled = true;
    hold.group = 2;
    hold.period_ms = 10000;
    hold.hold_ms = 6000;
    hub.source.set_hold(hold);
    RecordingOutlet outlet;
    HubTelemetry view(outlet);
    OBDUCK_CHECK(view.attach(hub.layout, dictionary_hash()));
    outlet.hz = 10;
    OBDUCK_CHECK(hub.start(&view));

    // The group was last acquired at 3800 ms. At 5700 it is 1900 ms old: older than 1500,
    // younger than 2000.
    hub.run(0, 5700);
    OBDUCK_CHECK(!outlet.events.empty());
    TelemetryEvent event = outlet.events.back();
    OBDUCK_CHECK_EQ(event.monotonic_us, uint64_t{5700000});
    OBDUCK_CHECK(event.ages[2].stale);
    OBDUCK_CHECK_EQ(event.ages[2].age_ms, uint32_t{1900});
    // D-084, as the Bridge reports it: the group is one acquisition event, so once it is stale
    // every member is invalid together, coolant's longer 2000 ms included.
    for (uint32_t slot = 3; slot < 8; slot = slot + 1) {
        const usb_protocol::TelemetrySignal* signal = signal_for(event, slot);
        OBDUCK_CHECK(signal != nullptr && !signal->valid && signal->value == 0.0f);
    }
    // The other groups carry on.
    OBDUCK_CHECK(!event.ages[0].stale);
    OBDUCK_CHECK(!event.ages[1].stale);
    const usb_protocol::TelemetrySignal* rpm = signal_for(event, 0);
    OBDUCK_CHECK(rpm != nullptr && rpm->valid);

    // 5.7 s old, past every member's age: the whole group shows no data, never a last value.
    hub.run(5705, 9500);
    event = outlet.events.back();
    OBDUCK_CHECK(event.ages[2].stale);
    for (uint32_t slot = 3; slot < 8; slot = slot + 1) {
        const usb_protocol::TelemetrySignal* signal = signal_for(event, slot);
        OBDUCK_CHECK(signal != nullptr && !signal->valid && signal->value == 0.0f);
    }

    // The hold ends and the group comes back.
    hub.run(9505, 10300);
    event = outlet.events.back();
    OBDUCK_CHECK(!event.ages[2].stale);
    const usb_protocol::TelemetrySignal* back = signal_for(event, 5);
    OBDUCK_CHECK(back != nullptr && back->valid);
}

// --- the rate and the backpressure -----------------------------------------------------------

OBDUCK_TEST(events_follow_the_subscribed_rate_and_stop_without_a_subscriber) {
    Hub hub(committed_dictionary());
    OBDUCK_CHECK(hub.ready);
    RecordingOutlet outlet;
    HubTelemetry view(outlet);
    OBDUCK_CHECK(view.attach(hub.layout, dictionary_hash()));
    OBDUCK_CHECK(hub.start(&view));

    // No subscriber: nothing is built.
    hub.run(0, 995);
    OBDUCK_CHECK(outlet.events.empty());

    // 10 Hz for one second: the first at once, then every 100 ms.
    outlet.hz = 10;
    hub.run(1000, 1995);
    OBDUCK_CHECK_EQ(outlet.events.size(), std::size_t{10});
    OBDUCK_CHECK_EQ(outlet.events.front().monotonic_us, uint64_t{1000000});
    for (std::size_t index = 1; index < outlet.events.size(); index = index + 1) {
        OBDUCK_CHECK_EQ(outlet.events[index].monotonic_us - outlet.events[index - 1].monotonic_us,
                        uint64_t{100000});
    }

    // Unsubscribed: nothing more. Subscribed again at 50 Hz: the first event at once.
    outlet.hz = 0;
    hub.run(2000, 2995);
    OBDUCK_CHECK_EQ(outlet.events.size(), std::size_t{10});
    outlet.hz = 50;
    hub.run(3000, 3995);
    OBDUCK_CHECK_EQ(outlet.events.size(), std::size_t{60});
    OBDUCK_CHECK_EQ(outlet.events[10].monotonic_us, uint64_t{3000000});
    OBDUCK_CHECK_EQ(view.counters().events_published, 60u);
}

OBDUCK_TEST(a_console_that_never_reads_costs_dropped_events_and_never_a_frame) {
    // The same second of RT with no view, and with a subscribed view whose events nobody
    // collects. The radio must carry exactly the same frames either way.
    std::size_t frames_without_view = 0;
    {
        Hub hub(committed_dictionary());
        OBDUCK_CHECK(hub.ready);
        OBDUCK_CHECK(hub.start(nullptr));
        hub.run(0, 1000);
        frames_without_view = hub.listener.frames;
    }

    Hub hub(committed_dictionary());
    OBDUCK_CHECK(hub.ready);
    PublisherOutlet outlet;
    outlet.hz = 50;
    HubTelemetry view(outlet);
    OBDUCK_CHECK(view.attach(hub.layout, dictionary_hash()));
    OBDUCK_CHECK(hub.start(&view));
    hub.run(0, 1000);

    OBDUCK_CHECK(frames_without_view > 0);
    OBDUCK_CHECK_EQ(hub.listener.frames, frames_without_view);
    OBDUCK_CHECK_EQ(hub.publisher.counters().send_failures, 0u);
    // Every event was handed over and all but the newest overwritten: latest wins.
    OBDUCK_CHECK_EQ(outlet.publisher.published_total(), view.counters().events_published);
    OBDUCK_CHECK_EQ(outlet.publisher.dropped_total(), view.counters().events_published - 1);

    // A Console that reads now gets current state, and is told how much it missed.
    TelemetryEvent taken;
    OBDUCK_CHECK(outlet.publisher.take(taken));
    OBDUCK_CHECK_EQ(taken.monotonic_us, uint64_t{1000000});
    OBDUCK_CHECK_EQ(taken.dropped_since_last, view.counters().events_published - 1);
}

// --- the view's rules, by hand ---------------------------------------------------------------

OBDUCK_TEST(a_member_left_out_of_its_group_shows_no_data_while_its_sibling_updates) {
    RecordingOutlet outlet;
    HubTelemetry view(outlet);
    OBDUCK_CHECK(view.attach(two_groups(), dictionary_hash()));

    const wire::RtGroup whole = group_of(0x0003, 0, 10.0f);
    view.on_tick(1000000, &whole, 1);
    // D-063: an emitted group is complete, so slot 1 missing was dropped by the sender.
    const wire::RtGroup partial = group_of(0x0001, 0, 20.0f);
    view.on_tick(1010000, &partial, 1);

    TelemetryEvent event;
    view.build_event(1010000, event);
    const usb_protocol::TelemetrySignal* kept = signal_for(event, 0);
    const usb_protocol::TelemetrySignal* dropped = signal_for(event, 1);
    OBDUCK_CHECK(kept != nullptr && kept->valid && kept->value == 20.0f);
    OBDUCK_CHECK(dropped != nullptr && !dropped->valid && dropped->value == 0.0f);
    // Slot 2's group was never acquired.
    const usb_protocol::TelemetrySignal* never = signal_for(event, 2);
    OBDUCK_CHECK(never != nullptr && !never->valid);
    OBDUCK_CHECK_EQ(event.ages[1].age_ms, uint32_t{AGE_UNKNOWN});
    OBDUCK_CHECK(event.ages[1].stale);
}

OBDUCK_TEST(a_group_that_is_not_one_declared_groups_members_is_refused_whole) {
    RecordingOutlet outlet;
    HubTelemetry view(outlet);
    OBDUCK_CHECK(view.attach(two_groups(), dictionary_hash()));

    const wire::RtGroup mixed = group_of(0x0005, 0, 1.0f);      // slots of groups 0 and 1
    const wire::RtGroup unknown = group_of(0x0009, 0, 1.0f);    // slot 3 is not active
    const wire::RtGroup empty = group_of(0x0000, 0, 1.0f);
    view.on_tick(1000000, &mixed, 1);
    view.on_tick(1000000, &unknown, 1);
    view.on_tick(1000000, &empty, 1);
    OBDUCK_CHECK_EQ(view.counters().groups_refused, 3u);
    OBDUCK_CHECK_EQ(view.counters().groups_applied, 0u);

    TelemetryEvent event;
    view.build_event(1000000, event);
    for (std::size_t index = 0; index < event.signal_count; index = index + 1) {
        OBDUCK_CHECK(!event.signals[index].valid);
    }
}

OBDUCK_TEST(an_age_is_measured_from_the_acquisition_and_a_stale_group_blanks_every_member) {
    RecordingOutlet outlet;
    HubTelemetry view(outlet);
    OBDUCK_CHECK(view.attach(two_groups(), dictionary_hash()));

    // Sent 30 ms after it was acquired.
    const wire::RtGroup late = group_of(0x0003, 30, 5.0f);
    view.on_tick(2000000, &late, 1);

    TelemetryEvent event;
    view.build_event(2050000, event);
    OBDUCK_CHECK_EQ(event.monotonic_us, uint64_t{2050000});
    OBDUCK_CHECK_EQ(event.ages[0].age_ms, uint32_t{80});
    OBDUCK_CHECK(!event.ages[0].stale);
    OBDUCK_CHECK(signal_for(event, 0)->valid);
    OBDUCK_CHECK(signal_for(event, 1)->valid && signal_for(event, 1)->value == 6.0f);

    // At 150 ms the group is older than slot 0's 100 ms but not slot 1's 300 ms. The group is
    // stale on its strictest member, and it is one acquisition event: both members are invalid
    // together and carry zero (D-084).
    view.build_event(2120000, event);
    OBDUCK_CHECK_EQ(event.ages[0].age_ms, uint32_t{150});
    OBDUCK_CHECK(event.ages[0].stale);
    const usb_protocol::TelemetrySignal* strict = signal_for(event, 0);
    const usb_protocol::TelemetrySignal* lenient = signal_for(event, 1);
    OBDUCK_CHECK(strict != nullptr && !strict->valid && strict->value == 0.0f);
    OBDUCK_CHECK(lenient != nullptr && !lenient->valid && lenient->value == 0.0f);

    // An age that has run for longer than the field can say saturates one below "unknown".
    view.build_event(2000000u + 70000000u, event);
    OBDUCK_CHECK_EQ(event.ages[0].age_ms, uint32_t{0xFFFE});
    OBDUCK_CHECK(event.ages[0].stale);
}

OBDUCK_TEST(an_age_the_source_does_not_know_is_stale_and_a_nan_is_no_data) {
    RecordingOutlet outlet;
    HubTelemetry view(outlet);
    OBDUCK_CHECK(view.attach(two_groups(), dictionary_hash()));

    const wire::RtGroup fresh = group_of(0x0003, 0, 1.0f);
    view.on_tick(1000000, &fresh, 1);
    // The stale sentinel: the source cannot say how old this is. Not fresh at age zero.
    const wire::RtGroup unknown = group_of(0x0003, AGE_UNKNOWN, 2.0f);
    view.on_tick(1005000, &unknown, 1);
    TelemetryEvent event;
    view.build_event(1005000, event);
    OBDUCK_CHECK(event.ages[0].stale);
    OBDUCK_CHECK_EQ(event.ages[0].age_ms, uint32_t{AGE_UNKNOWN});
    OBDUCK_CHECK(!signal_for(event, 0)->valid);

    wire::RtGroup not_a_number = group_of(0x0003, 0, 3.0f);
    not_a_number.values[1] = std::nanf("");
    view.on_tick(1010000, &not_a_number, 1);
    view.build_event(1010000, event);
    OBDUCK_CHECK(signal_for(event, 0)->valid);
    OBDUCK_CHECK(!signal_for(event, 1)->valid);
    OBDUCK_CHECK(signal_for(event, 1)->value == 0.0f);
}
