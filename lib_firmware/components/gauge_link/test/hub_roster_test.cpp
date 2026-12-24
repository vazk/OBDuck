// The Hub's half of step 5's radio, over link_loopback: its roster, loaded from a bundle that
// validate_bundle() accepted, as pairwise peers at each Gauge's logical address (D-084), with
// the LMK each Gauge derives for the same edge; two Gauges joining one Hub; and the Hub's ctl
// GetStatus reporting what is true of it.

#include "radio_rig.hpp"

#include "obduck_test.hpp"

#include <string>

using namespace obduck;
using namespace obduck::radio_rig;
using gauge_link::JoinState;

namespace {

struct Fleet {
    explicit Fleet(const Project& project = Project())
        : hub(network), gauge_a(network, GAUGE_A_MAC), gauge_b(network, GAUGE_B_MAC) {
        now_ms_ref() = 0;
        GaugeOptions second;
        second.second = true;
        hub_config = validated(*hub_bundle(project));
        std::unique_ptr<provisioning::Bundle> a = validated(*gauge_bundle(project, GaugeOptions()));
        std::unique_ptr<provisioning::Bundle> b = validated(*gauge_bundle(project, second));
        gauges_started = a != nullptr && b != nullptr && gauge_a.start(*a) && gauge_b.start(*b);
    }

    void step(uint32_t now_ms) {
        now_ms_ref() = now_ms;
        hub.cycle();
        network.pump();
        gauge_a.cycle();
        gauge_b.cycle();
        network.pump();
    }

    void run(uint32_t from_ms, uint32_t to_ms) {
        for (uint32_t now = from_ms; now <= to_ms; now = now + 5) {
            step(now);
        }
    }

    link_loopback::LoopbackNetwork network;
    HubDevice hub;
    GaugeDevice gauge_a;
    GaugeDevice gauge_b;
    std::unique_ptr<provisioning::Bundle> hub_config;
    bool gauges_started = false;
};

struct Answer {
    int calls = 0;
    uint16_t code = 0xFFFF;
    std::vector<uint8_t> response;

    static void record(void* context, const ctl_transport::Completion& completion) {
        Answer* answer = static_cast<Answer*>(context);
        answer->calls = answer->calls + 1;
        answer->code = completion.code;
        answer->response.assign(completion.response, completion.response + completion.response_length);
    }
};

}  // namespace

OBDUCK_TEST(the_roster_is_copied_out_of_the_bundle_with_each_gauges_address) {
    Fleet fleet;
    OBDUCK_CHECK(fleet.hub_config != nullptr);
    hub_runtime::Roster roster;
    roster.load(*fleet.hub_config);
    OBDUCK_CHECK_EQ(roster.count(), std::size_t{2});
    OBDUCK_CHECK_EQ(roster.dropped(), std::size_t{0});
    OBDUCK_CHECK_EQ(roster.at(0).logical_address, GAUGE_A_ADDRESS);
    OBDUCK_CHECK_EQ(roster.at(1).logical_address, GAUGE_B_ADDRESS);
    OBDUCK_CHECK(roster.at(0).mac == GAUGE_A_MAC);
    OBDUCK_CHECK(roster.at(1).mac == GAUGE_B_MAC);
    OBDUCK_CHECK(std::memcmp(roster.at(1).device_id.data(), fleet.hub_config->roster[1].device_id.bytes, 16) == 0);
    OBDUCK_CHECK(std::memcmp(roster.at(1).pair_root.data(), fleet.hub_config->roster[1].pair_root.bytes, 32) == 0);

    roster.clear();
    OBDUCK_CHECK_EQ(roster.count(), std::size_t{0});
    OBDUCK_CHECK(roster.at(1).pair_root == pair_keys::PairRoot());
}

OBDUCK_TEST(the_hub_installs_every_gauge_as_a_peer_at_its_logical_address) {
    Fleet fleet;
    OBDUCK_CHECK(fleet.hub.start(*fleet.hub_config));
    OBDUCK_CHECK_EQ(fleet.hub.installed, std::size_t{2});
    for (std::size_t index = 0; index < 2; index = index + 1) {
        OBDUCK_CHECK(fleet.hub.results[index].install == radio_runner::InstallStatus::OK);
    }
    const radio_session::Peer* a = fleet.hub.session.find_peer(GAUGE_A_ADDRESS);
    const radio_session::Peer* b = fleet.hub.session.find_peer(GAUGE_B_ADDRESS);
    OBDUCK_CHECK(a != nullptr && a->mac == GAUGE_A_MAC);
    OBDUCK_CHECK(b != nullptr && b->mac == GAUGE_B_MAC);
    OBDUCK_CHECK_EQ(fleet.hub.native.table.size(), std::size_t{2});
    OBDUCK_CHECK(a != nullptr && fleet.hub.native.table[GAUGE_A_MAC] == a->lmk);
    OBDUCK_CHECK(b != nullptr && fleet.hub.native.table[GAUGE_B_MAC] == b->lmk);
    // Two edges, two pair roots: two different LMKs.
    OBDUCK_CHECK(a != nullptr && b != nullptr && !(a->lmk == b->lmk));
}

OBDUCK_TEST(a_gauge_the_link_refuses_is_reported_and_the_others_keep_their_peers) {
    Fleet fleet;
    fleet.hub.native.refuse_one = true;
    fleet.hub.native.refused_mac = GAUGE_A_MAC;
    OBDUCK_CHECK(fleet.hub.start(*fleet.hub_config));
    OBDUCK_CHECK_EQ(fleet.hub.installed, std::size_t{1});
    OBDUCK_CHECK(fleet.hub.results[0].install == radio_runner::InstallStatus::REFUSED_BY_LINK);
    OBDUCK_CHECK_EQ(fleet.hub.results[0].logical_address, GAUGE_A_ADDRESS);
    OBDUCK_CHECK(fleet.hub.results[1].install == radio_runner::InstallStatus::OK);
    OBDUCK_CHECK(fleet.hub.session.find_peer(GAUGE_A_ADDRESS) == nullptr);
    OBDUCK_CHECK(fleet.hub.session.find_peer(GAUGE_B_ADDRESS) != nullptr);
}

OBDUCK_TEST(two_gauges_join_one_hub_each_proved_at_its_own_address) {
    Fleet fleet;
    OBDUCK_CHECK(fleet.gauges_started);
    OBDUCK_CHECK(fleet.hub.start(*fleet.hub_config));
    fleet.run(0, 400);
    OBDUCK_CHECK(fleet.gauge_a.join->state() == JoinState::VERIFIED);
    OBDUCK_CHECK(fleet.gauge_b.join->state() == JoinState::VERIFIED);
    OBDUCK_CHECK_EQ(fleet.hub.dispatch.counters().status_reports, 2u);
    // Each Gauge's LMK toward the Hub is the one the Hub holds for that Gauge.
    OBDUCK_CHECK(fleet.gauge_a.native.table[HUB_MAC] == fleet.hub.native.table[GAUGE_A_MAC]);
    OBDUCK_CHECK(fleet.gauge_b.native.table[HUB_MAC] == fleet.hub.native.table[GAUGE_B_MAC]);
    OBDUCK_CHECK_EQ(fleet.gauge_a.session.config().own_address, GAUGE_A_ADDRESS);
    OBDUCK_CHECK_EQ(fleet.gauge_b.session.config().own_address, GAUGE_B_ADDRESS);
}

OBDUCK_TEST(the_hubs_get_status_reports_what_is_true_of_it) {
    Fleet fleet;
    OBDUCK_CHECK(fleet.hub.start(*fleet.hub_config));
    fleet.run(0, 300);
    OBDUCK_CHECK(fleet.gauge_a.join->state() == JoinState::VERIFIED);

    // RT stopped for this boot, and the state revision moved, as SetStreaming over USB does.
    fleet.hub.publisher.set_streaming(false);
    fleet.hub.publisher.set_state_revision(4);

    boot_identity::SenderId sender = {};
    std::memcpy(sender.data(), fleet.gauge_a.config.session.own_device_id.data(), 16);
    uint8_t request[ctl_transport::MAX_MESSAGE_BYTES] = {};
    const std::size_t length = fleet.gauge_a.client.build_get_status(
        sender, 77, boot_identity::ZERO_BOOT_NONCE, request, sizeof(request));
    Answer answer;
    OBDUCK_CHECK(fleet.gauge_a.transport.request(gauge_link::HUB_ADDRESS, request, length, false,
                                                 &Answer::record, &answer, 305000) ==
                 ctl_transport::OpenStatus::OK);
    fleet.run(305, 400);
    OBDUCK_CHECK_EQ(answer.calls, 1);
    OBDUCK_CHECK_EQ(answer.code, static_cast<uint16_t>(ctl_transport::CloseCode::COMPLETE));
    ctl_dispatch::CommandAnswer read;
    OBDUCK_CHECK(fleet.gauge_a.client.read_get_status_answer(answer.response.data(), answer.response.size(),
                                                             77, read) == ctl_dispatch::AnswerStatus::OK);
    OBDUCK_CHECK(read.is_report());
    const obduck_ctl_StatusReport& report = read.report;
    OBDUCK_CHECK(!report.streaming);
    OBDUCK_CHECK_EQ(report.state_revision, 4u);
    OBDUCK_CHECK_EQ(report.project_revision, REVISION);
    OBDUCK_CHECK(report.can_mode == obduck_ctl_CanMode_CAN_MODE_LISTEN_ONLY);
    OBDUCK_CHECK_EQ(report.hub_device_id.size, pb_size_t{16});
    OBDUCK_CHECK(std::memcmp(report.hub_device_id.bytes, fleet.hub_config->device_id.bytes, 16) == 0);
    OBDUCK_CHECK(std::memcmp(report.boot_nonce.bytes, HUB_BOOT_NONCE.data(), 16) == 0);
    OBDUCK_CHECK_EQ(report.dictionary_sha256.size, pb_size_t{32});
    crypto::Sha256Digest dictionary = {};
    crypto::sha256(fleet.hub_config->signal_dictionary.bytes, fleet.hub_config->signal_dictionary.size,
                   dictionary);
    OBDUCK_CHECK(std::memcmp(report.dictionary_sha256.bytes, dictionary.data(), 32) == 0);
    OBDUCK_CHECK_EQ(std::string(report.fw_version), std::string("host-test"));
    OBDUCK_CHECK(report.uptime_us >= 305000u);
}

OBDUCK_TEST(an_address_is_the_bundles_never_a_roster_position) {
    // D-084: the Console assigns each Gauge its address. Here A, at 0x20, is the roster's second
    // entry and B, at 0x2A, its first: an address made from the position, 0x20 + index, puts
    // neither Gauge where its own bundle says it is.
    Project project;
    project.roster_reversed = true;
    Fleet fleet(project);
    OBDUCK_CHECK(fleet.gauges_started);
    OBDUCK_CHECK(fleet.hub_config != nullptr);
    OBDUCK_CHECK(fleet.hub.start(*fleet.hub_config));
    const radio_session::Peer* a = fleet.hub.session.find_peer(GAUGE_A_ADDRESS);
    const radio_session::Peer* b = fleet.hub.session.find_peer(GAUGE_B_ADDRESS);
    OBDUCK_CHECK(a != nullptr && a->mac == GAUGE_A_MAC);
    OBDUCK_CHECK(b != nullptr && b->mac == GAUGE_B_MAC);
    fleet.run(0, 400);
    OBDUCK_CHECK(fleet.gauge_a.join->state() == JoinState::VERIFIED);
    OBDUCK_CHECK(fleet.gauge_b.join->state() == JoinState::VERIFIED);
    OBDUCK_CHECK_EQ(fleet.hub.dispatch.counters().status_reports, 2u);
}

OBDUCK_TEST(a_full_roster_and_a_courier_fit_the_hubs_encrypted_peer_limit) {
    // Every roster entry is an encrypted ESP-NOW peer. fw_hub's sdkconfig.defaults sets the limit
    // for the eight Gauges of a full roster and a future Bridge courier: nine.
    OBDUCK_CHECK(hub_encrypted_peer_limit() >= hub_runtime::MAX_ROSTER + 1);
    Project project;
    project.more_gauges = hub_runtime::MAX_ROSTER - 2;
    Fleet fleet(project);
    OBDUCK_CHECK(fleet.hub_config != nullptr);
    OBDUCK_CHECK(fleet.hub.start(*fleet.hub_config));
    OBDUCK_CHECK_EQ(fleet.hub.installed, hub_runtime::MAX_ROSTER);
    OBDUCK_CHECK_EQ(fleet.hub.native.table.size(), hub_runtime::MAX_ROSTER);
    OBDUCK_CHECK_EQ(fleet.hub.native.limit_refusals, 0);
    const uint8_t courier_lmk[16] = {0x11};
    OBDUCK_CHECK(fleet.hub.native.add_native_peer(OTHER_MAC, courier_lmk));
    OBDUCK_CHECK_EQ(fleet.hub.native.table.size(), hub_runtime::MAX_ROSTER + 1);
    fleet.run(0, 400);
    OBDUCK_CHECK(fleet.gauge_a.join->state() == JoinState::VERIFIED);
    OBDUCK_CHECK(fleet.gauge_b.join->state() == JoinState::VERIFIED);
}

OBDUCK_TEST(under_esp_idfs_default_limit_the_eighth_gauge_is_refused_by_the_link) {
    // What a stale sdkconfig built: seven encrypted peers. The link refuses the eighth, which is
    // reported, and the seven before it keep their peers.
    Project project;
    project.more_gauges = hub_runtime::MAX_ROSTER - 2;
    Fleet fleet(project);
    fleet.hub.native.encrypted_limit = IDF_DEFAULT_ENCRYPTED_PEERS;
    OBDUCK_CHECK(fleet.hub.start(*fleet.hub_config));
    OBDUCK_CHECK_EQ(fleet.hub.installed, IDF_DEFAULT_ENCRYPTED_PEERS);
    OBDUCK_CHECK(fleet.hub.results[hub_runtime::MAX_ROSTER - 1].install ==
                 radio_runner::InstallStatus::REFUSED_BY_LINK);
    OBDUCK_CHECK(fleet.hub.session.find_peer(0x30 + hub_runtime::MAX_ROSTER - 3) == nullptr);
    OBDUCK_CHECK(fleet.hub.session.find_peer(GAUGE_A_ADDRESS) != nullptr);
}
