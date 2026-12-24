// The receive-only Bridge against the Hub's real publisher, over link_loopback.
//
// Every frame here is built by rt_publisher from the committed dictionary, protected and
// authenticated by radio_session, and carried by link_loopback with its seeded faults. The
// Bridge's dictionary is the committed one too, parsed by gauge_ui. Only the radio is missing.
//
// The keys are arbitrary test bytes. A Hub and a Bridge use only the keys in their
// provisioned bundles (D-060).

#include "obduck/bridge_rx/bridge_rx.hpp"

#include "obduck/crypto/crypto.hpp"
#include "obduck/link_loopback/link_loopback.hpp"
#include "obduck/product_stack/topic_plan.hpp"
#include "obduck/rt_publisher/rt_publisher.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "obduck_test.hpp"

#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

using namespace obduck;
using bridge_rx::Binding;
using bridge_rx::BridgeReceiver;
using usb_protocol::TelemetryEvent;

namespace {

const link::Address HUB_MAC = {{0x02, 0xaa, 0x00, 0x00, 0x00, 0x01}};
const link::Address BRIDGE_MAC = {{0x02, 0xbb, 0x00, 0x00, 0x00, 0x10}};

// The Hub booted earlier than the Bridge, so its clock reads ahead. An event that carried the
// Bridge's clock instead of the Hub's would be off by exactly this.
constexpr uint64_t HUB_CLOCK_AHEAD_MS = 123456;

uint32_t g_now_ms = 0;
uint32_t bridge_clock() {
    return g_now_ms;
}

std::string committed_dictionary() {
    const std::string path =
        std::string(vectors::testvectors_directory()) + "/../generated/sigdict_canonical_v1.txt";
    std::ifstream file(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
}

std::string replaced(std::string text, const std::string& from, const std::string& to) {
    const std::size_t at = text.find(from);
    if (at == std::string::npos) {
        std::abort();
    }
    text.replace(at, from.size(), to);
    return text;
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
    uint16_t epoch = 3;
};

// The Bridge's link, counting every attempt to transmit. A receive-only device makes none.
class CountingLink final : public link::Link {
public:
    explicit CountingLink(link::Link& inner) : inner_(inner) {}
    const link::Address& local_address() const override {
        return inner_.local_address();
    }
    link::Status send(const link::Address& destination, const uint8_t* payload,
                      std::size_t length) override {
        sends = sends + 1;
        return inner_.send(destination, payload, length);
    }
    void set_receive_handler(link::ReceiveHandler handler, void* context) override {
        inner_.set_receive_handler(handler, context);
    }
    std::size_t sends = 0;

private:
    link::Link& inner_;
};

struct Keys {
    beacon::ProjectId project = {};
    crypto::AeadKey broadcast = {};
    Keys() {
        for (std::size_t index = 0; index < project.size(); index = index + 1) {
            project[index] = static_cast<uint8_t>(0x30 + index);
        }
        for (std::size_t index = 0; index < broadcast.size(); index = index + 1) {
            broadcast[index] = static_cast<uint8_t>(0xb0 ^ index);
        }
    }
};

struct RigOptions {
    std::string bridge_dictionary = committed_dictionary();
    uint8_t hub_address = rt_publisher::HUB_ADDRESS;
    bool hub_uses_another_key = false;
};

// One Hub publishing from the committed dictionary, one Bridge receiving.
struct Rig {
    Keys keys;
    link_loopback::LoopbackNetwork network;
    link_loopback::LoopbackLink hub_link{network, HUB_MAC};
    link_loopback::LoopbackLink bridge_inner{network, BRIDGE_MAC};
    CountingLink bridge_link{bridge_inner};
    MemoryEpochStore hub_epochs;
    wire::NonceSequencer hub_sequencer;
    wire::NonceSequencer bridge_sequencer;  // never started: the Bridge has nothing to send
    radio_session::RadioSession hub{hub_link, hub_sequencer};
    radio_session::RadioSession bridge{bridge_link, bridge_sequencer};
    rt_publisher::TopicPlan plan;
    rt_publisher::SimulatedTopic source;
    // The same plan, sampled at the same instants: what the Hub sent, independently of how
    // the Bridge received it.
    rt_publisher::SimulatedTopic oracle;
    std::unique_ptr<rt_publisher::HubPublisher> publisher;
    gauge_ui::SignalDictionary dictionary;
    BridgeReceiver receiver{dictionary, &bridge_clock};
    crypto::Sha256Digest hub_dictionary_identity = {};
    std::string hub_text = committed_dictionary();

    struct Sent {
        uint64_t hub_ms;
        wire::RtGroup group;
    };
    std::vector<Sent> sent;

    explicit Rig(const RigOptions& options = RigOptions()) {
        OBDUCK_CHECK(product_stack::topic_plan_from_dictionary(
                         reinterpret_cast<const uint8_t*>(hub_text.data()), hub_text.size(), plan) ==
                     product_stack::PlanStatus::OK);
        source.attach(plan);
        oracle.attach(plan);
        crypto::sha256(reinterpret_cast<const uint8_t*>(hub_text.data()), hub_text.size(),
                       hub_dictionary_identity);

        radio_session::SessionConfig hub_config;
        hub_config.own_address = options.hub_address;
        hub_config.project_id = keys.project;
        hub_config.own_device_id.fill(0x41);
        hub_config.broadcast_key = keys.broadcast;
        if (options.hub_uses_another_key) {
            hub_config.broadcast_key[0] = static_cast<uint8_t>(hub_config.broadcast_key[0] ^ 0xff);
        }
        hub.configure(hub_config);
        hub_sequencer.begin_boot(hub_epochs);

        radio_session::SessionConfig bridge_config;
        bridge_config.own_address = bridge_rx::BRIDGE_ADDRESS;
        bridge_config.project_id = keys.project;
        bridge_config.own_device_id.fill(0xc1);
        bridge_config.broadcast_key = keys.broadcast;
        bridge.configure(bridge_config);
        bridge.set_receiver(&receiver);

        OBDUCK_CHECK(dictionary.parse(reinterpret_cast<const uint8_t*>(options.bridge_dictionary.data()),
                                      options.bridge_dictionary.size()) == gauge_ui::ParseStatus::OK);
        publisher.reset(new rt_publisher::HubPublisher(hub, source));
    }

    rt_publisher::HubIdentity identity() const {
        rt_publisher::HubIdentity id;
        id.project_id = keys.project;
        id.hub_device_id.fill(0x41);
        id.project_revision = 2;
        std::memcpy(id.dictionary_sha256.data(), hub_dictionary_identity.data(), 32);
        id.espnow_channel = 6;
        id.boot_nonce.fill(0x77);
        return id;
    }

    void start(uint32_t now_ms) {
        g_now_ms = now_ms;
        publisher->start(identity(), now_ms + HUB_CLOCK_AHEAD_MS);
    }

    void set_hold(const rt_publisher::HoldSchedule& hold) {
        source.set_hold(hold);
        oracle.set_hold(hold);
    }

    // One instant on both clocks: the Hub publishes, the medium delivers. Without a pump the
    // frame waits on the medium with whatever comes next, which is where reordering happens.
    void step(uint32_t now_ms, bool pump = true) {
        g_now_ms = now_ms;
        const uint64_t hub_ms = now_ms + HUB_CLOCK_AHEAD_MS;
        wire::RtGroup groups[rt_publisher::MAX_GROUPS];
        const std::size_t count = oracle.sample(hub_ms, groups, rt_publisher::MAX_GROUPS);
        for (std::size_t index = 0; index < count; index = index + 1) {
            sent.push_back(Sent{hub_ms, groups[index]});
        }
        publisher->tick(hub_ms * 1000u);
        if (pump) {
            network.pump();
        }
    }

    void run(uint32_t from_ms, uint32_t to_ms, uint32_t step_ms) {
        for (uint32_t now = from_ms; now <= to_ms; now = now + step_ms) {
            step(now);
        }
    }

    // Advances the Bridge's clock with the Hub silent.
    void silence(uint32_t now_ms) {
        g_now_ms = now_ms;
        network.pump();
    }

    TelemetryEvent event(uint32_t now_ms) const {
        TelemetryEvent out;
        receiver.build_event(now_ms, out);
        return out;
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

const usb_protocol::AcquisitionAge* age_for(const TelemetryEvent& event, uint32_t group) {
    for (std::size_t index = 0; index < event.age_count; index = index + 1) {
        if (event.ages[index].acquisition_group == group) {
            return &event.ages[index];
        }
    }
    return nullptr;
}

std::size_t valid_count(const TelemetryEvent& event) {
    std::size_t count = 0;
    for (std::size_t index = 0; index < event.signal_count; index = index + 1) {
        count = count + (event.signals[index].valid ? 1 : 0);
    }
    return count;
}

// Group indices in the committed dictionary, as its canonical order assigns them.
constexpr uint32_t PASSIVE_ENGINE = 0;
constexpr uint32_t PASSIVE_VEHICLE = 1;
constexpr uint32_t POLLED_OBD = 2;

}  // namespace

OBDUCK_TEST(the_bridge_and_the_hub_agree_on_the_fixed_mvp_constants) {
    OBDUCK_CHECK_EQ(bridge_rx::HUB_ADDRESS, rt_publisher::HUB_ADDRESS);
    OBDUCK_CHECK_EQ(bridge_rx::MVP_DICT_ID, rt_publisher::MVP_DICT_ID);
}

OBDUCK_TEST(nothing_is_shown_until_the_hubs_beacon_binds_the_dictionary) {
    Rig rig;
    rig.bridge.set_receiver(nullptr);  // the Bridge is not listening yet
    rig.start(0);
    rig.step(0);  // the first beacons go by unheard
    rig.bridge.set_receiver(&rig.receiver);
    rig.run(1, 990, 3);

    OBDUCK_CHECK(rig.receiver.binding() == Binding::WAITING_FOR_HUB);
    OBDUCK_CHECK(rig.receiver.counters().dropped_unbound > 40);
    OBDUCK_CHECK(!rig.receiver.receiving(990));
    TelemetryEvent before = rig.event(990);
    OBDUCK_CHECK_EQ(valid_count(before), std::size_t{0});
    OBDUCK_CHECK_EQ(before.signal_count, std::size_t{8});
    for (std::size_t index = 0; index < before.age_count; index = index + 1) {
        OBDUCK_CHECK(before.ages[index].stale);
    }

    // The next ProjectBeacon, at 1 s, names the Bridge's dictionary.
    rig.run(993, 1200, 3);
    OBDUCK_CHECK(rig.receiver.binding() == Binding::BOUND);
    OBDUCK_CHECK(rig.receiver.receiving(1200));
    OBDUCK_CHECK(valid_count(rig.event(1200)) > 0);
    OBDUCK_CHECK(rig.event(1200).dictionary_sha256.equals(rig.event(0).dictionary_sha256));
    OBDUCK_CHECK_EQ(rig.event(1200).dictionary_sha256.length(), std::size_t{32});
}

OBDUCK_TEST(values_times_and_ages_are_the_hubs_unchanged) {
    Rig rig;
    rig.start(0);
    rig.run(0, 3000, 7);  // a 7 ms step makes every group a little late, so ages vary
    const TelemetryEvent event = rig.event(3000);

    // The newest frame's time, on the Hub's clock.
    uint64_t newest_hub_ms = 0;
    for (const Rig::Sent& sent : rig.sent) {
        newest_hub_ms = sent.hub_ms;
    }
    OBDUCK_CHECK_EQ(event.monotonic_us, newest_hub_ms * 1000u);

    for (uint32_t group = 0; group < 3; group = group + 1) {
        // The last time the Hub sent this group, and what it said.
        const Rig::Sent* last = nullptr;
        for (const Rig::Sent& sent : rig.sent) {
            if (sent.group.present == rig.plan.groups[group].members) {
                last = &sent;
            }
        }
        OBDUCK_CHECK(last != nullptr);
        const usb_protocol::AcquisitionAge* age = age_for(event, group);
        OBDUCK_CHECK(age != nullptr);
        if (last == nullptr || age == nullptr) {
            continue;
        }
        const uint32_t expected_age =
            last->group.age_ms + static_cast<uint32_t>(newest_hub_ms - last->hub_ms);
        OBDUCK_CHECK_EQ(age->age_ms, expected_age);
        for (uint32_t slot = 0; slot < 16; slot = slot + 1) {
            if ((last->group.present & (1u << slot)) == 0) {
                continue;
            }
            const usb_protocol::TelemetrySignal* signal = signal_for(event, slot);
            OBDUCK_CHECK(signal != nullptr);
            if (signal != nullptr && signal->valid) {
                OBDUCK_CHECK(signal->value == last->group.values[slot]);
                OBDUCK_CHECK_EQ(signal->acquisition_group, group);
            }
        }
    }
    OBDUCK_CHECK_EQ(valid_count(event), std::size_t{8});
}

OBDUCK_TEST(a_held_group_shows_no_data_while_the_others_keep_updating) {
    Rig rig;
    rt_publisher::HoldSchedule hold;
    hold.enabled = true;
    hold.group = static_cast<uint8_t>(POLLED_OBD);
    hold.period_ms = 30000;
    hold.hold_ms = 10000;
    rig.set_hold(hold);
    // The hold is on the Hub's clock, open for the last 10 s of each 30 s. Start the Bridge's
    // clock where the Hub's reads 10 s into a period, so the hold opens 10 s into the run.
    const uint32_t start = static_cast<uint32_t>((40000 - (HUB_CLOCK_AHEAD_MS % 30000)) % 30000);
    rig.start(start);
    rig.run(start, start + 10000, 5);

    // 1.6 s into the hold: map_kpa (max age 1500) has gone, and so has every other member of
    // its group, coolant (2000) and the MIL (5000) included. A group is one acquisition event,
    // so it is never shown half fresh (D-084).
    rig.run(start + 10005, start + 11600, 5);
    TelemetryEvent early = rig.event(start + 11600);
    OBDUCK_CHECK(age_for(early, POLLED_OBD)->stale);
    for (uint32_t slot = 3; slot <= 7; slot = slot + 1) {
        OBDUCK_CHECK(!signal_for(early, slot)->valid);
        OBDUCK_CHECK(signal_for(early, slot)->value == 0.0f);
    }
    OBDUCK_CHECK(!age_for(early, PASSIVE_ENGINE)->stale);
    for (uint32_t slot = 0; slot <= 2; slot = slot + 1) {
        OBDUCK_CHECK(signal_for(early, slot)->valid);
    }

    // 1.2 s into the hold the group is still inside its strictest member's age, and every
    // member shows its value. Checked on a second rig, the same run stopped earlier.
    Rig before;
    before.set_hold(hold);
    before.start(start);
    before.run(start, start + 11200, 5);
    TelemetryEvent inside = before.event(start + 11200);
    OBDUCK_CHECK(!age_for(inside, POLLED_OBD)->stale);
    for (uint32_t slot = 3; slot <= 7; slot = slot + 1) {
        OBDUCK_CHECK(signal_for(inside, slot)->valid);
    }

    // 6 s in: every member of the held group shows no data, and no last value either.
    rig.run(start + 11605, start + 16000, 5);
    TelemetryEvent held = rig.event(start + 16000);
    for (uint32_t slot = 3; slot <= 7; slot = slot + 1) {
        OBDUCK_CHECK(!signal_for(held, slot)->valid);
        OBDUCK_CHECK(signal_for(held, slot)->value == 0.0f);
    }
    OBDUCK_CHECK(age_for(held, POLLED_OBD)->stale);
    // The others keep updating, with fresh values.
    for (uint32_t slot = 0; slot <= 2; slot = slot + 1) {
        OBDUCK_CHECK(signal_for(held, slot)->valid);
    }
    OBDUCK_CHECK(!age_for(held, PASSIVE_ENGINE)->stale);
    OBDUCK_CHECK(!age_for(held, PASSIVE_VEHICLE)->stale);
    OBDUCK_CHECK(rig.receiver.receiving(start + 16000));

    // When the hold ends the group comes back.
    rig.run(start + 16005, start + 21000, 5);
    TelemetryEvent back = rig.event(start + 21000);
    OBDUCK_CHECK_EQ(valid_count(back), std::size_t{8});
}

OBDUCK_TEST(a_switched_off_hub_shows_no_data_within_500_ms) {
    Rig rig;
    rig.start(0);
    rig.run(0, 5000, 5);
    OBDUCK_CHECK_EQ(valid_count(rig.event(5000)), std::size_t{8});

    // The Hub goes dark after its frame at 5000.
    rig.silence(5300);
    OBDUCK_CHECK(!signal_for(rig.event(5300), 0)->valid);  // 200 ms engine signals already gone
    rig.silence(5500);
    OBDUCK_CHECK(rig.receiver.receiving(5500));
    rig.silence(5501);
    const TelemetryEvent dark = rig.event(5501);
    OBDUCK_CHECK(!rig.receiver.receiving(5501));
    OBDUCK_CHECK_EQ(valid_count(dark), std::size_t{0});
    for (std::size_t index = 0; index < dark.age_count; index = index + 1) {
        OBDUCK_CHECK(dark.ages[index].stale);
        // Stale, but heard: the age is the Hub's last one, not the never-heard sentinel.
        OBDUCK_CHECK(dark.ages[index].age_ms < gauge_ui::AGE_MS_SATURATED);
    }
    for (std::size_t index = 0; index < dark.signal_count; index = index + 1) {
        OBDUCK_CHECK(dark.signals[index].value == 0.0f);
    }
}

OBDUCK_TEST(through_loss_duplication_and_corruption_no_stale_value_is_ever_shown) {
    Rig rig;
    link_loopback::FaultConfig faults;
    faults.seed = 42;
    faults.loss_ppm = 300000;
    faults.duplicate_ppm = 100000;
    faults.corrupt_ppm = 50000;
    rig.network.set_faults(faults);
    rt_publisher::HoldSchedule hold;
    hold.enabled = true;
    hold.group = static_cast<uint8_t>(POLLED_OBD);
    hold.period_ms = 9000;
    hold.hold_ms = 4000;
    rig.set_hold(hold);
    rig.start(0);

    std::size_t valid_seen = 0;
    std::size_t violations = 0;
    for (uint32_t now = 0; now <= 30000; now = now + 3) {
        rig.step(now);
        const TelemetryEvent event = rig.event(now);
        const uint64_t hub_now = now + HUB_CLOCK_AHEAD_MS;
        for (std::size_t index = 0; index < event.signal_count; index = index + 1) {
            const usb_protocol::TelemetrySignal& signal = event.signals[index];
            if (!signal.valid) {
                continue;
            }
            valid_seen = valid_seen + 1;
            // Some sample the Hub actually sent carried this value, acquired within this
            // signal's max_age_ms of now.
            const gauge_ui::SignalDescriptor* descriptor =
                rig.dictionary.descriptor_for_slot(static_cast<uint8_t>(signal.slot));
            bool justified = false;
            for (auto sent = rig.sent.rbegin(); sent != rig.sent.rend() && !justified; ++sent) {
                const uint64_t acquired = sent->hub_ms - sent->group.age_ms;
                if (hub_now - acquired > descriptor->max_age_ms) {
                    break;
                }
                justified = (sent->group.present & (1u << signal.slot)) != 0 &&
                            sent->group.values[signal.slot] == signal.value;
            }
            violations = violations + (justified ? 0 : 1);
        }
    }
    OBDUCK_CHECK_EQ(violations, std::size_t{0});
    OBDUCK_CHECK(valid_seen > 10000);
    OBDUCK_CHECK(rig.network.fault_counters().lost > 100);
    OBDUCK_CHECK(rig.network.fault_counters().corrupted > 10);
    OBDUCK_CHECK(rig.bridge.counters().rejected_for(radio_session::RejectReason::BAD_TAG) > 0);
    OBDUCK_CHECK(rig.bridge.counters().rejected_for(radio_session::RejectReason::REPLAY) > 0);
}

OBDUCK_TEST(a_reordered_older_frame_is_dropped_and_time_never_runs_backwards) {
    Rig rig;
    link_loopback::FaultConfig faults;
    faults.seed = 7;
    faults.reorder_ppm = 300000;
    rig.network.set_faults(faults);
    rig.start(0);
    uint64_t previous = 0;
    bool backwards = false;
    for (uint32_t now = 0; now <= 10000; now = now + 2) {
        rig.step(now, (now % 60) == 0);
        const TelemetryEvent event = rig.event(now);
        backwards = backwards || event.monotonic_us < previous;
        previous = event.monotonic_us;
    }
    OBDUCK_CHECK(!backwards);
    OBDUCK_CHECK(rig.network.fault_counters().reordered > 10);
    OBDUCK_CHECK(rig.receiver.counters().dropped_out_of_order > 0);
}

OBDUCK_TEST(a_dictionary_other_than_the_hubs_yields_no_values) {
    // Invariant 1: well formed is not enough. One changed max age is another dictionary.
    RigOptions options;
    options.bridge_dictionary = replaced(committed_dictionary(), "slot.000.max_age_ms=200",
                                         "slot.000.max_age_ms=250");
    Rig rig(options);
    rig.start(0);
    rig.run(0, 3000, 5);
    OBDUCK_CHECK(rig.receiver.binding() == Binding::DICTIONARY_MISMATCH);
    OBDUCK_CHECK(rig.receiver.counters().dictionary_mismatches >= 1);
    OBDUCK_CHECK(rig.receiver.counters().dropped_unbound > 100);
    OBDUCK_CHECK(!rig.receiver.receiving(3000));
    OBDUCK_CHECK_EQ(valid_count(rig.event(3000)), std::size_t{0});
}

OBDUCK_TEST(a_hub_under_another_key_is_never_heard) {
    RigOptions options;
    options.hub_uses_another_key = true;
    Rig rig(options);
    rig.start(0);
    rig.run(0, 2500, 5);
    OBDUCK_CHECK(rig.receiver.binding() == Binding::WAITING_FOR_HUB);
    OBDUCK_CHECK_EQ(rig.receiver.counters().rt_frames, 0u);
    OBDUCK_CHECK(rig.bridge.counters().rejected_for(radio_session::RejectReason::BAD_TAG) > 100);
    OBDUCK_CHECK_EQ(valid_count(rig.event(2500)), std::size_t{0});
}

OBDUCK_TEST(rt_from_an_address_other_than_the_hubs_is_not_the_hubs) {
    RigOptions options;
    options.hub_address = 0x02;
    Rig rig(options);
    rig.start(0);
    rig.run(0, 2500, 5);
    OBDUCK_CHECK(rig.receiver.binding() == Binding::WAITING_FOR_HUB);
    OBDUCK_CHECK(rig.receiver.counters().dropped_not_hub > 100);
    OBDUCK_CHECK_EQ(valid_count(rig.event(2500)), std::size_t{0});
}

OBDUCK_TEST(a_hub_restart_forgets_what_the_hub_said_before) {
    Rig rig;
    rig.start(0);
    rig.run(0, 3000, 5);
    OBDUCK_CHECK_EQ(valid_count(rig.event(3000)), std::size_t{8});

    // The Hub reboots: a new persisted epoch, a clock starting again near zero, a new
    // publisher. Its first frames carry a t_us far below the last one.
    rig.hub_sequencer.begin_boot(rig.hub_epochs);
    rig.source.attach(rig.plan);
    rig.publisher.reset(new rt_publisher::HubPublisher(rig.hub, rig.source));
    g_now_ms = 3100;
    rig.publisher->start(rig.identity(), 50);
    rig.publisher->tick(50 * 1000u);
    rig.network.pump();
    OBDUCK_CHECK_EQ(rig.receiver.counters().hub_restarts, 1u);
    // The new boot's beacon came first: the binding ended with the old epoch and began again
    // under the new one, and the interpreter is told twice.
    OBDUCK_CHECK(rig.receiver.binding() == Binding::BOUND);
    OBDUCK_CHECK_EQ(rig.receiver.binding_generation(), 3u);
    const TelemetryEvent after = rig.event(3100);
    OBDUCK_CHECK_EQ(after.monotonic_us, uint64_t{50000});
    OBDUCK_CHECK_EQ(valid_count(after), std::size_t{8});
}

OBDUCK_TEST(rt_from_a_restarted_hub_waits_for_the_new_boots_beacon) {
    // D-086: a binding is scoped to the Hub's epoch, because dict_id is unique only within
    // (src, epoch) (docs/14). The new boot's RT can arrive before its beacon; it is not rendered
    // under the old boot's dictionary.
    Rig rig;
    rig.start(0);
    rig.run(0, 3000, 5);
    OBDUCK_CHECK_EQ(valid_count(rig.event(3000)), std::size_t{8});
    const uint32_t bound_generation = rig.receiver.binding_generation();

    rig.hub_sequencer.begin_boot(rig.hub_epochs);
    g_now_ms = 3100;
    // What the new boot's acquisition says first, from a topic that starts again too.
    rt_publisher::SimulatedTopic restarted;
    restarted.attach(rig.plan);
    wire::RtGroup groups[rt_publisher::MAX_GROUPS];
    const std::size_t count = restarted.sample(50, groups, rt_publisher::MAX_GROUPS);
    OBDUCK_CHECK(count > 0);
    wire::RtBodyHeader header;
    header.dict_id = rig.plan.dict_id;
    header.topic_id = rig.plan.topic_id;
    header.t_us = 50 * 1000u;
    header.group_count = static_cast<uint8_t>(count);
    OBDUCK_CHECK(rig.hub.send_rt(header, groups, count) == radio_session::SendStatus::OK);
    rig.network.pump();

    OBDUCK_CHECK_EQ(rig.receiver.counters().hub_restarts, 1u);
    OBDUCK_CHECK(rig.receiver.binding() == Binding::WAITING_FOR_HUB);
    OBDUCK_CHECK(rig.receiver.binding_generation() != bound_generation);
    OBDUCK_CHECK(!rig.receiver.receiving(3100));
    OBDUCK_CHECK_EQ(rig.receiver.newest_t_us(), uint64_t{0});
    const TelemetryEvent waiting = rig.event(3100);
    OBDUCK_CHECK_EQ(valid_count(waiting), std::size_t{0});
    for (std::size_t index = 0; index < waiting.age_count; index = index + 1) {
        OBDUCK_CHECK(waiting.ages[index].stale);
    }

    // More of the new boot's RT changes nothing until its beacon names the dictionary.
    header.t_us = 60 * 1000u;
    OBDUCK_CHECK(rig.hub.send_rt(header, groups, count) == radio_session::SendStatus::OK);
    rig.network.pump();
    OBDUCK_CHECK(rig.receiver.binding() == Binding::WAITING_FOR_HUB);
    OBDUCK_CHECK_EQ(valid_count(rig.event(3100)), std::size_t{0});
    OBDUCK_CHECK_EQ(rig.receiver.counters().hub_restarts, 1u);

    rig.source.attach(rig.plan);
    rig.publisher.reset(new rt_publisher::HubPublisher(rig.hub, rig.source));
    g_now_ms = 3200;
    rig.publisher->start(rig.identity(), 150);
    rig.publisher->tick(150 * 1000u);
    rig.network.pump();
    OBDUCK_CHECK(rig.receiver.binding() == Binding::BOUND);
    OBDUCK_CHECK_EQ(valid_count(rig.event(3200)), std::size_t{8});
    OBDUCK_CHECK_EQ(rig.receiver.counters().hub_restarts, 1u);
}

OBDUCK_TEST(the_bridge_never_transmits) {
    Rig rig;
    rig.start(0);
    rig.run(0, 5000, 5);
    OBDUCK_CHECK(rig.receiver.counters().rt_frames > 200);
    OBDUCK_CHECK_EQ(rig.bridge_link.sends, std::size_t{0});
    OBDUCK_CHECK_EQ(rig.bridge.counters().sent_rt + rig.bridge.counters().sent_beacons +
                        rig.bridge.counters().sent_ctl,
                    0u);
    OBDUCK_CHECK(!rig.bridge_sequencer.is_started());
}
