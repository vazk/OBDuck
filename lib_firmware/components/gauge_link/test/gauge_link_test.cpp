// The Gauge's receive path, step 5, over link_loopback: the Hub's real publisher, roster and
// ctl GetStatus on one radio runner, and a Gauge's rt_receiver, join and interpreter on
// another. Each device runs on a bundle validate_bundle() accepted.
//
// What is proved: the beacon binds the dictionary and offers the Hub's MAC; the Gauge installs
// the Hub as a peer with the LMK the Hub installed for it; a pairwise GetStatus naming the
// provisioned Hub proves it; RT reaches the snapshot the interpreter renders; a held group goes
// blank whole while the others update (D-084); a silent Hub shows no data within the group's
// maximum age and everything blank by 500 ms; and the refusals: another dictionary, a lower
// revision, a pair root that does not match, a report naming another Hub. And what a bound
// Gauge does when things change: a candidate at another MAC never evicts the verified Hub, a
// pending candidate is replaced, OUT_OF_SYNC blanks at once, and a Hub restart blanks until
// the new boot's beacon binds again (D-086).

#include "radio_rig.hpp"

#include "obduck_test.hpp"

#include <cmath>
#include <string>

using namespace obduck;
using namespace obduck::radio_rig;
using gauge_link::JoinState;
using gauge_ui::WidgetState;

namespace {

constexpr uint8_t PASSIVE_ENGINE = 0;
constexpr uint8_t POLLED_OBD = 2;

struct World {
    explicit World(const Project& project = Project(), const GaugeOptions& options = GaugeOptions(),
                   bool status_names_another_hub = false)
        : hub(network), gauge(network, options.second ? GAUGE_B_MAC : GAUGE_A_MAC) {
        now_ms_ref() = 0;
        std::unique_ptr<provisioning::Bundle> hub_config = validated(*hub_bundle(project));
        std::unique_ptr<provisioning::Bundle> gauge_config = validated(*gauge_bundle(project, options));
        hub_started = hub_config != nullptr && hub.start(*hub_config, status_names_another_hub);
        gauge_started = gauge_config != nullptr && gauge.start(*gauge_config);
    }

    // One instant: the Hub's cycle, the medium, the Gauge's cycle, the medium.
    void step(uint32_t now_ms, bool hub_on = true) {
        now_ms_ref() = now_ms;
        if (hub_on) {
            hub.cycle();
        }
        network.pump();
        gauge.cycle();
        network.pump();
    }

    void run(uint32_t from_ms, uint32_t to_ms, uint32_t step_ms = 5, bool hub_on = true) {
        for (uint32_t now = from_ms; now <= to_ms; now = now + step_ms) {
            step(now, hub_on);
        }
    }

    // A number widget per name, each converting from the unit signals.yaml gives that signal.
    void view(std::initializer_list<const char*> names) {
        gauge_ui::View layout;
        for (const char* name : names) {
            gauge_ui::add_widget(layout, gauge_ui::make_widget(name, source_unit(name),
                                                               gauge_ui::WidgetKind::NUMBER,
                                                               -100.0f, 10000.0f));
        }
        gauge.interpreter.set_view(layout);
    }

    static const char* source_unit(const char* name) {
        const std::string signal(name);
        if (signal == "engine_rpm") return "rpm";
        if (signal == "vehicle_speed") return "kph";
        if (signal == "coolant_c" || signal == "intake_air_c") return "degC";
        return "kPa";
    }

    link_loopback::LoopbackNetwork network;
    HubDevice hub;
    GaugeDevice gauge;
    bool hub_started = false;
    bool gauge_started = false;
};

std::string state_of(const gauge_ui::RenderPlan& plan, std::size_t index) {
    return gauge_ui::widget_state_name(plan.widgets[index].state);
}

}  // namespace

OBDUCK_TEST(a_gauge_reads_its_radio_configuration_from_its_bundle) {
    const Project project;
    GaugeOptions options;
    options.second = true;
    std::unique_ptr<provisioning::Bundle> bundle = validated(*gauge_bundle(project, options));
    OBDUCK_CHECK(bundle != nullptr);
    gauge_ui::SignalDictionary dictionary;
    gauge_link::RadioConfig config;
    OBDUCK_CHECK(gauge_link::radio_config_from_bundle(*bundle, dictionary, config) ==
                 gauge_link::ConfigStatus::OK);
    OBDUCK_CHECK_EQ(config.session.own_address, GAUGE_B_ADDRESS);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(config.channel), CHANNEL);
    OBDUCK_CHECK(std::memcmp(config.hub_device_id.data(), bundle->hub_device_id.bytes, 16) == 0);
    OBDUCK_CHECK(std::memcmp(config.hub_pair_root.data(), bundle->hub_pair_root.bytes, 32) == 0);
    OBDUCK_CHECK(std::memcmp(config.session.broadcast_key.data(), bundle->broadcast_key.bytes, 32) == 0);
    OBDUCK_CHECK(config.expectation.hub_device_id == config.hub_device_id);
    OBDUCK_CHECK_EQ(config.expectation.project_revision, REVISION);
    // Parsed and not bound: only the Hub's beacon binds it (invariant 1).
    OBDUCK_CHECK(dictionary.is_parsed());
    OBDUCK_CHECK(!dictionary.is_renderable());
    OBDUCK_CHECK(std::memcmp(config.expectation.signal_dictionary_sha256.data(),
                             dictionary.identity().data(), 32) == 0);

    // A Hub's bundle is not a Gauge's.
    std::unique_ptr<provisioning::Bundle> hub = validated(*hub_bundle(project));
    OBDUCK_CHECK(gauge_link::radio_config_from_bundle(*hub, dictionary, config) ==
                 gauge_link::ConfigStatus::NOT_A_GAUGE);
    OBDUCK_CHECK(!dictionary.is_parsed());
}

OBDUCK_TEST(the_beacon_installs_the_hub_as_a_peer_and_a_pairwise_get_status_proves_it) {
    World world;
    OBDUCK_CHECK(world.hub_started);
    OBDUCK_CHECK(world.gauge_started);
    OBDUCK_CHECK(world.gauge.join->state() == JoinState::LISTENING);

    // The first ProjectBeacon goes out at once; the GetStatus round trip takes a few cycles.
    world.run(0, 200);
    OBDUCK_CHECK(world.gauge.receiver.binding() == rt_receiver::Binding::BOUND);
    OBDUCK_CHECK_EQ(world.gauge.join->counters().installs, 1u);
    OBDUCK_CHECK_EQ(std::string(gauge_link::join_state_name(world.gauge.join->state())),
                    std::string("VERIFIED"));
    OBDUCK_CHECK(world.gauge.join->binding().has_verified_peer());
    OBDUCK_CHECK(world.gauge.join->binding().verified_mac() == HUB_MAC);

    // The session's peer at 0x01 and the native peer at the Hub's MAC, with one LMK, and the
    // same LMK the Hub installed for this Gauge: both ends derived one edge.
    const radio_session::Peer* hub_peer = world.gauge.session.find_peer(gauge_link::HUB_ADDRESS);
    OBDUCK_CHECK(hub_peer != nullptr);
    OBDUCK_CHECK(hub_peer != nullptr && hub_peer->mac == HUB_MAC);
    OBDUCK_CHECK_EQ(world.gauge.native.table.size(), std::size_t{1});
    OBDUCK_CHECK(hub_peer != nullptr && world.gauge.native.table[HUB_MAC] == hub_peer->lmk);
    OBDUCK_CHECK(world.hub.native.table.count(GAUGE_A_MAC) == 1);
    OBDUCK_CHECK(world.hub.native.table[GAUGE_A_MAC] == world.gauge.native.table[HUB_MAC]);

    // What the proof said is the Hub's real state.
    OBDUCK_CHECK(world.gauge.join->hub_status().known);
    OBDUCK_CHECK(world.gauge.join->hub_status().streaming);
    OBDUCK_CHECK(world.gauge.join->hub_status().boot_nonce == HUB_BOOT_NONCE);
    OBDUCK_CHECK_EQ(world.gauge.join->hub_status().project_revision, REVISION);
    // The transport knows the Hub's boot from the proof, so a later answer naming another boot
    // is a restart (D-109).
    ctl_transport::PeerBootNonce hub_boot = {};
    OBDUCK_CHECK(world.gauge.transport.peer_boot_nonce(gauge_link::HUB_ADDRESS, hub_boot));
    OBDUCK_CHECK(hub_boot == HUB_BOOT_NONCE);
    OBDUCK_CHECK_EQ(world.hub.dispatch.counters().status_reports, 1u);

    // Beacons keep arriving; nothing is installed twice and nothing is asked again.
    world.run(205, 3000);
    OBDUCK_CHECK_EQ(world.gauge.join->counters().installs, 1u);
    OBDUCK_CHECK_EQ(world.gauge.join->counters().get_status_sent, 1u);
    OBDUCK_CHECK(world.gauge.join->counters().candidates >= 3);
    OBDUCK_CHECK_EQ(world.gauge.native.adds, 1);
}

OBDUCK_TEST(rt_reaches_the_snapshot_the_interpreter_renders) {
    World world;
    world.view({"engine_rpm", "vehicle_speed", "coolant_c", "oil_pressure_kpa"});
    // Before the beacon, the dictionary is not renderable: nothing is drawn (invariant 1).
    gauge_ui::RenderPlan before = world.gauge.render();
    OBDUCK_CHECK(before.screen == gauge_ui::ScreenState::DICTIONARY_UPDATING);
    OBDUCK_CHECK_EQ(state_of(before, 0), std::string("BLOCKED"));

    world.run(0, 1500);
    gauge_ui::RenderPlan plan = world.gauge.render();
    OBDUCK_CHECK_EQ(state_of(plan, 0), std::string("VALUE"));
    OBDUCK_CHECK_EQ(state_of(plan, 1), std::string("VALUE"));
    OBDUCK_CHECK_EQ(state_of(plan, 2), std::string("VALUE"));
    // Not in the dictionary: unavailable, and the rest of the view does not care.
    OBDUCK_CHECK_EQ(state_of(plan, 3), std::string("UNAVAILABLE"));
    OBDUCK_CHECK(plan.screen == gauge_ui::ScreenState::DEGRADED);

    // The value shown is the Hub's, for the slot the name resolved to.
    const uint8_t rpm = world.gauge.dictionary.slot_for_name("engine_rpm");
    OBDUCK_CHECK(plan.widgets[0].value == world.gauge.receiver.slot_value(rpm));
    OBDUCK_CHECK(world.gauge.receiver.slot_valid(rpm, 1500));
    OBDUCK_CHECK(world.gauge.receiver.counters().rt_frames > 50);
    OBDUCK_CHECK(world.gauge.dictionary.identity() ==
                 [&]() {
                     crypto::Sha256Digest digest = {};
                     crypto::sha256(reinterpret_cast<const uint8_t*>(Project().hub_dictionary.data()),
                                    Project().hub_dictionary.size(), digest);
                     return digest;
                 }());
}

OBDUCK_TEST(a_held_group_blanks_every_member_while_the_others_keep_updating) {
    World world;
    world.view({"engine_rpm", "coolant_c", "map_kpa", "intake_air_c"});
    rt_publisher::HoldSchedule hold;
    hold.enabled = true;
    hold.group = POLLED_OBD;
    hold.period_ms = 10000;
    hold.hold_ms = 5000;
    world.hub.topic.set_hold(hold);
    world.run(0, 5000);
    OBDUCK_CHECK_EQ(state_of(world.gauge.render(), 1), std::string("VALUE"));

    // 1.8 s into the hold: past MAP's 1500, inside coolant's and intake air's 2000. The group is
    // one acquisition event, so all three are blank, never some of them (D-084).
    world.run(5005, 6800);
    gauge_ui::RenderPlan plan = world.gauge.render();
    OBDUCK_CHECK_EQ(state_of(plan, 0), std::string("VALUE"));
    OBDUCK_CHECK_EQ(state_of(plan, 1), std::string("NO_DATA"));
    OBDUCK_CHECK_EQ(state_of(plan, 2), std::string("NO_DATA"));
    OBDUCK_CHECK_EQ(state_of(plan, 3), std::string("NO_DATA"));
    OBDUCK_CHECK(std::isnan(plan.widgets[1].value));
    OBDUCK_CHECK(world.gauge.receiver.group_stale(POLLED_OBD, 6800));
    OBDUCK_CHECK(!world.gauge.receiver.group_stale(PASSIVE_ENGINE, 6800));
    // Frames kept arriving: the frame-level badge did not fire.
    OBDUCK_CHECK(plan.screen != gauge_ui::ScreenState::NO_SIGNAL);

    // The hold ends and the group comes back.
    world.run(6805, 10600);
    OBDUCK_CHECK_EQ(state_of(world.gauge.render(), 3), std::string("VALUE"));
}

OBDUCK_TEST(a_silent_hub_shows_no_data_within_the_groups_maximum_age) {
    World world;
    world.view({"engine_rpm", "vehicle_speed", "coolant_c"});
    world.run(0, 3000);
    gauge_ui::RenderPlan live = world.gauge.render();
    OBDUCK_CHECK_EQ(state_of(live, 0), std::string("VALUE"));
    OBDUCK_CHECK_EQ(state_of(live, 2), std::string("VALUE"));

    // The Hub goes dark after its frame at 3000.
    world.run(3005, 3200, 5, false);
    gauge_ui::RenderPlan engine_gone = world.gauge.render();
    // engine_rpm's group declares 200 ms: gone within it. Coolant's (1500) is not yet.
    OBDUCK_CHECK_EQ(state_of(engine_gone, 0), std::string("VALUE"));
    world.run(3205, 3250, 5, false);
    OBDUCK_CHECK_EQ(state_of(world.gauge.render(), 0), std::string("NO_DATA"));
    OBDUCK_CHECK_EQ(state_of(world.gauge.render(), 2), std::string("VALUE"));

    // And by 500 ms of silence, everything: no frozen reading of a slow group either.
    world.run(3255, 3505, 5, false);
    gauge_ui::RenderPlan dark = world.gauge.render();
    for (std::size_t index = 0; index < dark.widget_count; index = index + 1) {
        OBDUCK_CHECK_EQ(state_of(dark, index), std::string("NO_DATA"));
        OBDUCK_CHECK(std::isnan(dark.widgets[index].value));
    }
    OBDUCK_CHECK(dark.screen == gauge_ui::ScreenState::NO_SIGNAL);
    OBDUCK_CHECK(!world.gauge.receiver.receiving(3505));
}

OBDUCK_TEST(a_gauge_with_another_dictionary_renders_nothing_and_installs_no_peer) {
    // Invariant 1: one changed max age is another dictionary. The beacon says OUT_OF_SYNC.
    GaugeOptions options;
    options.dictionary = replaced(committed_dictionary(), "slot.000.max_age_ms=200",
                                  "slot.000.max_age_ms=250");
    World world(Project(), options);
    OBDUCK_CHECK(world.gauge_started);
    world.view({"engine_rpm"});
    world.run(0, 3000);
    OBDUCK_CHECK(world.gauge.receiver.binding() == rt_receiver::Binding::DICTIONARY_MISMATCH);
    OBDUCK_CHECK(world.gauge.receiver.last_verdict() == beacon::ProjectBeaconVerdict::OUT_OF_SYNC);
    OBDUCK_CHECK(world.gauge.join->state() == JoinState::LISTENING);
    OBDUCK_CHECK(world.gauge.native.table.empty());
    OBDUCK_CHECK_EQ(state_of(world.gauge.render(), 0), std::string("BLOCKED"));
}

OBDUCK_TEST(a_higher_hub_revision_joins_and_a_lower_one_is_ignored) {
    // D-084: adding a Gauge bumps the project revision; a Gauge provisioned earlier still joins.
    Project newer;
    newer.hub_revision = REVISION + 1;
    World joins(newer);
    joins.run(0, 300);
    OBDUCK_CHECK(joins.gauge.receiver.binding() == rt_receiver::Binding::BOUND);
    OBDUCK_CHECK(joins.gauge.join->state() == JoinState::VERIFIED);

    Project older;
    older.hub_revision = REVISION - 1;
    World stale(older);
    stale.view({"engine_rpm"});
    stale.run(0, 2500);
    OBDUCK_CHECK(stale.gauge.receiver.last_verdict() == beacon::ProjectBeaconVerdict::STALE_REVISION);
    OBDUCK_CHECK(stale.gauge.receiver.binding() == rt_receiver::Binding::WAITING_FOR_HUB);
    OBDUCK_CHECK(stale.gauge.receiver.counters().beacons_ignored >= 2);
    OBDUCK_CHECK(stale.gauge.join->state() == JoinState::LISTENING);
    OBDUCK_CHECK(stale.gauge.native.table.empty());
    OBDUCK_CHECK_EQ(state_of(stale.gauge.render(), 0), std::string("BLOCKED"));
}

OBDUCK_TEST(a_pair_root_the_hub_does_not_share_never_proves_the_hub) {
    GaugeOptions options;
    options.wrong_pair_root = true;
    World world(Project(), options);
    world.view({"engine_rpm"});
    world.run(0, 4000);
    // The candidate is installed under the wrong keys, and its GetStatus never opens at the Hub,
    // so no answer comes and it is asked again each second.
    OBDUCK_CHECK(world.gauge.join->state() == JoinState::PROVING);
    OBDUCK_CHECK(!world.gauge.join->binding().has_verified_peer());
    OBDUCK_CHECK(world.gauge.join->counters().get_status_sent >= 2);
    OBDUCK_CHECK(world.gauge.join->counters().get_status_failed >= 2);
    OBDUCK_CHECK_EQ(world.gauge.join->counters().proofs, 0u);
    OBDUCK_CHECK(world.hub.session.counters().rejected_for(radio_session::RejectReason::BAD_TAG) > 0);
    OBDUCK_CHECK_EQ(world.hub.dispatch.counters().status_reports, 0u);
    // RT is group-authenticated and does not wait for the pairwise proof.
    OBDUCK_CHECK_EQ(state_of(world.gauge.render(), 0), std::string("VALUE"));
}

OBDUCK_TEST(a_report_naming_another_hub_does_not_prove_the_candidate) {
    World world(Project(), GaugeOptions(), true);
    world.run(0, 2500);
    OBDUCK_CHECK(world.hub.dispatch.counters().status_reports >= 2);
    OBDUCK_CHECK(world.gauge.join->counters().proofs_refused >= 2);
    OBDUCK_CHECK(world.gauge.join->state() == JoinState::PROVING);
    OBDUCK_CHECK(!world.gauge.join->binding().has_verified_peer());
}

OBDUCK_TEST(a_link_that_refuses_the_native_peer_leaves_the_gauge_listening) {
    World world;
    world.gauge.native.refuse = true;
    world.run(0, 2500);
    OBDUCK_CHECK(world.gauge.join->counters().install_refusals >= 2);
    OBDUCK_CHECK(world.gauge.join->last_install() == radio_runner::InstallStatus::REFUSED_BY_LINK);
    OBDUCK_CHECK(world.gauge.session.find_peer(gauge_link::HUB_ADDRESS) == nullptr);
    OBDUCK_CHECK(world.gauge.join->state() == JoinState::LISTENING);

    // Once the link takes it, the next beacon installs and proves the Hub.
    world.gauge.native.refuse = false;
    world.run(2505, 3700);
    OBDUCK_CHECK(world.gauge.join->state() == JoinState::VERIFIED);
}

OBDUCK_TEST(a_candidate_at_another_mac_never_evicts_the_verified_hub) {
    World world;
    world.run(0, 300);
    OBDUCK_CHECK(world.gauge.join->state() == JoinState::VERIFIED);
    const radio_session::Peer* before = world.gauge.session.find_peer(gauge_link::HUB_ADDRESS);
    OBDUCK_CHECK(before != nullptr);
    const std::array<uint8_t, 16> lmk = before == nullptr ? std::array<uint8_t, 16>() : before->lmk;

    // Any enrolled device holding the broadcast key can send a beacon that judges CANDIDATE_HUB.
    world.gauge.join->on_candidate(OTHER_MAC, 305000);
    world.run(305, 2500);
    OBDUCK_CHECK(world.gauge.join->counters().kept_verified >= 1);
    OBDUCK_CHECK(world.gauge.join->state() == JoinState::VERIFIED);
    OBDUCK_CHECK(world.gauge.join->binding().verified_mac() == HUB_MAC);
    const radio_session::Peer* after = world.gauge.session.find_peer(gauge_link::HUB_ADDRESS);
    OBDUCK_CHECK(after != nullptr && after->mac == HUB_MAC && after->lmk == lmk);
    OBDUCK_CHECK_EQ(world.gauge.native.table.size(), std::size_t{1});
    OBDUCK_CHECK_EQ(world.gauge.native.table.count(HUB_MAC), std::size_t{1});
    OBDUCK_CHECK_EQ(world.gauge.join->counters().installs, 1u);
}

OBDUCK_TEST(a_pending_candidate_is_replaced_by_the_next_one) {
    World world;
    // A candidate nobody answers for is installed and being proved when the Hub's own beacon
    // arrives. The Gauge's link holds one encrypted peer, so the old one must go first.
    world.gauge.join->on_candidate(OTHER_MAC, 0);
    OBDUCK_CHECK(world.gauge.join->state() == JoinState::PROVING);
    OBDUCK_CHECK_EQ(world.gauge.native.table.count(OTHER_MAC), std::size_t{1});

    world.run(0, 300);
    OBDUCK_CHECK_EQ(world.gauge.join->counters().installs, 2u);
    OBDUCK_CHECK_EQ(world.gauge.native.limit_refusals, 0);
    OBDUCK_CHECK(world.gauge.join->state() == JoinState::VERIFIED);
    OBDUCK_CHECK(world.gauge.join->binding().verified_mac() == HUB_MAC);
    OBDUCK_CHECK_EQ(world.gauge.native.table.size(), std::size_t{1});
    OBDUCK_CHECK_EQ(world.gauge.native.table.count(HUB_MAC), std::size_t{1});
    const radio_session::Peer* hub_peer = world.gauge.session.find_peer(gauge_link::HUB_ADDRESS);
    OBDUCK_CHECK(hub_peer != nullptr && hub_peer->mac == HUB_MAC);
}

OBDUCK_TEST(a_bound_gauge_told_out_of_sync_blanks_at_once) {
    World world;
    world.view({"engine_rpm", "coolant_c"});
    world.run(0, 1500);
    OBDUCK_CHECK_EQ(state_of(world.gauge.render(), 0), std::string("VALUE"));
    OBDUCK_CHECK_EQ(state_of(world.gauge.render(), 1), std::string("VALUE"));
    const uint32_t bound_generation = world.gauge.receiver.binding_generation();

    // The same boot's next beacon names another dictionary: OUT_OF_SYNC, invariant 1. Nothing
    // the Hub said under the old one is shown, not even within the groups' maximum ages.
    crypto::Sha256Digest other = {};
    other.fill(0x5c);
    OBDUCK_CHECK(world.hub.announce_dictionary(other));
    world.step(1505);
    OBDUCK_CHECK(world.gauge.receiver.last_verdict() == beacon::ProjectBeaconVerdict::OUT_OF_SYNC);
    OBDUCK_CHECK(world.gauge.receiver.binding() == rt_receiver::Binding::DICTIONARY_MISMATCH);
    OBDUCK_CHECK(world.gauge.receiver.binding_generation() != bound_generation);
    gauge_ui::RenderPlan plan = world.gauge.render();
    for (std::size_t index = 0; index < plan.widget_count; index = index + 1) {
        OBDUCK_CHECK(state_of(plan, index) != std::string("VALUE"));
        OBDUCK_CHECK(std::isnan(plan.widgets[index].value));
    }

    // RT keeps arriving and is dropped.
    const uint32_t dropped = world.gauge.receiver.counters().dropped_unbound;
    world.run(1510, 1800);
    OBDUCK_CHECK(world.gauge.receiver.counters().dropped_unbound > dropped);
    OBDUCK_CHECK(state_of(world.gauge.render(), 0) != std::string("VALUE"));
}

OBDUCK_TEST(a_hub_restart_blanks_the_gauge_until_the_new_boots_beacon) {
    // D-086: the binding is scoped to the Hub's epoch. The new boot's RT is not rendered under
    // the old boot's dictionary, and what the old boot said is gone at once.
    World world;
    world.view({"engine_rpm", "coolant_c"});
    world.run(0, 1500);
    OBDUCK_CHECK_EQ(state_of(world.gauge.render(), 0), std::string("VALUE"));
    OBDUCK_CHECK_EQ(state_of(world.gauge.render(), 1), std::string("VALUE"));
    const uint32_t bound_generation = world.gauge.receiver.binding_generation();

    // The new boot's first RT frame, a few milliseconds on: well inside every group's age.
    OBDUCK_CHECK(world.hub.restart());
    const uint32_t frames = world.gauge.receiver.counters().rt_frames;
    uint32_t now = 1500;
    while (world.gauge.receiver.counters().rt_frames == frames && now < 1600) {
        now = now + 5;
        world.step(now);
    }
    OBDUCK_CHECK(now < 1550);
    OBDUCK_CHECK_EQ(world.gauge.receiver.counters().hub_restarts, 1u);
    OBDUCK_CHECK(world.gauge.receiver.counters().dropped_other_epoch >= 1);
    OBDUCK_CHECK(world.gauge.receiver.binding() == rt_receiver::Binding::WAITING_FOR_HUB);
    OBDUCK_CHECK(world.gauge.receiver.binding_generation() != bound_generation);
    gauge_ui::RenderPlan plan = world.gauge.render();
    for (std::size_t index = 0; index < plan.widget_count; index = index + 1) {
        OBDUCK_CHECK(state_of(plan, index) != std::string("VALUE"));
        OBDUCK_CHECK(std::isnan(plan.widgets[index].value));
    }

    // Until the new boot's beacon, its RT shows nothing.
    world.run(1510, 1950);
    OBDUCK_CHECK(world.gauge.receiver.binding() == rt_receiver::Binding::WAITING_FOR_HUB);
    OBDUCK_CHECK(state_of(world.gauge.render(), 0) != std::string("VALUE"));

    // The next beacon is the new boot's, and binds again.
    world.run(1955, 2600);
    OBDUCK_CHECK(world.gauge.receiver.binding() == rt_receiver::Binding::BOUND);
    OBDUCK_CHECK_EQ(state_of(world.gauge.render(), 0), std::string("VALUE"));
    OBDUCK_CHECK_EQ(world.gauge.receiver.counters().hub_restarts, 1u);
}
