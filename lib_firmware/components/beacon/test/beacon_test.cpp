// Wire-format test vector class 8 - beacon bodies, protected packets, and the receive
// rules that make a beacon a discovery hint rather than an authority.
//
// Expected bytes come from schema/testvectors/radio_beacon_v1.json.

#include "obduck/beacon/beacon.hpp"

#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/json.hpp"
#include "obduck/vectors/vector_file.hpp"
#include "obduck/wire/frame.hpp"
#include "obduck/wire/net_header.hpp"

#include "obduck_test.hpp"

#include <array>
#include <string>
#include <vector>

using obduck::beacon::BeaconScheduler;
using obduck::beacon::DecodeStatus;
using obduck::beacon::HubPeerBinding;
using obduck::beacon::PeerBindingAction;
using obduck::beacon::ProjectBeacon;
using obduck::beacon::PROJECT_BEACON_BYTES;
using obduck::beacon::ProjectBeaconVerdict;
using obduck::beacon::ProjectExpectation;
using obduck::beacon::STATUS_BEACON_BYTES;
using obduck::beacon::StatusBeacon;
using obduck::vectors::hex_from_bytes;
using obduck::vectors::JsonValue;
using obduck::vectors::load_vector;
using obduck::wire::MAX_FRAME_BYTES;

namespace {

template <std::size_t Size>
std::array<uint8_t, Size> fixed_from_hex(const std::string& text) {
    const std::vector<uint8_t> bytes = obduck::vectors::require_bytes_from_hex(text);
    std::array<uint8_t, Size> value = {};
    for (std::size_t index = 0; index < Size && index < bytes.size(); index = index + 1) {
        value[index] = bytes[index];
    }
    return value;
}

ProjectBeaconVerdict verdict_from_name(const std::string& name) {
    if (name == "CANDIDATE_HUB") {
        return ProjectBeaconVerdict::CANDIDATE_HUB;
    }
    if (name == "FOREIGN_PROJECT") {
        return ProjectBeaconVerdict::FOREIGN_PROJECT;
    }
    if (name == "NOT_THE_PROVISIONED_HUB") {
        return ProjectBeaconVerdict::NOT_THE_PROVISIONED_HUB;
    }
    if (name == "STALE_REVISION") {
        return ProjectBeaconVerdict::STALE_REVISION;
    }
    if (name == "OUT_OF_SYNC") {
        return ProjectBeaconVerdict::OUT_OF_SYNC;
    }
    if (name == "WRONG_CHANNEL") {
        return ProjectBeaconVerdict::WRONG_CHANNEL;
    }
    return ProjectBeaconVerdict::FOREIGN_PROJECT;
}

DecodeStatus decode_status_from_name(const std::string& name) {
    if (name == "OK") {
        return DecodeStatus::OK;
    }
    if (name == "TOO_SHORT") {
        return DecodeStatus::TOO_SHORT;
    }
    return DecodeStatus::WRONG_KIND;
}

ProjectExpectation expectation_from(const JsonValue& document) {
    const JsonValue& fields = document.at("expectation");
    ProjectExpectation expectation;
    expectation.project_id = fixed_from_hex<16>(fields.at("project_id_hex").as_string());
    expectation.hub_device_id = fixed_from_hex<16>(fields.at("hub_device_id_hex").as_string());
    expectation.project_revision =
        static_cast<uint32_t>(fields.at("project_revision").as_uint64());
    expectation.signal_dictionary_sha256 =
        fixed_from_hex<32>(fields.at("signal_dictionary_sha256_hex").as_string());
    expectation.espnow_channel = static_cast<uint8_t>(fields.at("espnow_channel").as_uint64());
    return expectation;
}

obduck::link::Address mac_of(uint8_t last_byte) {
    obduck::link::Address address = {{0x24, 0x6f, 0x28, 0x00, 0x11, last_byte}};
    return address;
}

}  // namespace

OBDUCK_TEST(the_beacon_bodies_are_the_frozen_sizes) {
    OBDUCK_CHECK_EQ(PROJECT_BEACON_BYTES, static_cast<std::size_t>(76));
    OBDUCK_CHECK_EQ(STATUS_BEACON_BYTES, static_cast<std::size_t>(32));

    const JsonValue document = load_vector("radio_beacon_v1.json");
    OBDUCK_CHECK_EQ(document.at("project_beacon").at("body_bytes").as_uint64(),
                    static_cast<uint64_t>(76));
    OBDUCK_CHECK_EQ(document.at("status_beacon").at("body_bytes").as_uint64(),
                    static_cast<uint64_t>(32));
    OBDUCK_CHECK_EQ(document.at("plane_hex").as_string(), std::string("03"));
    OBDUCK_CHECK_EQ(static_cast<int>(obduck::wire::Plane::BEACON), 0x03);
}

OBDUCK_TEST(the_committed_project_beacon_body_encodes_byte_for_byte) {
    const JsonValue document = load_vector("radio_beacon_v1.json");
    const JsonValue& fields = document.at("project_beacon").at("fields");

    ProjectBeacon beacon;
    beacon.flags = static_cast<uint8_t>(fields.at("flags").as_uint64());
    beacon.reserved_u16 = static_cast<uint16_t>(fields.at("reserved_u16").as_uint64());
    beacon.project_id = fixed_from_hex<16>(fields.at("project_id_hex").as_string());
    beacon.hub_device_id = fixed_from_hex<16>(fields.at("hub_device_id_hex").as_string());
    beacon.project_revision = static_cast<uint32_t>(fields.at("project_revision").as_uint64());
    beacon.signal_dictionary_sha256 =
        fixed_from_hex<32>(fields.at("signal_dictionary_sha256_hex").as_string());
    beacon.espnow_channel = static_cast<uint8_t>(fields.at("espnow_channel").as_uint64());
    beacon.reserved_3 = fixed_from_hex<3>(fields.at("reserved_3_hex").as_string());

    uint8_t body[PROJECT_BEACON_BYTES] = {};
    std::size_t length = 0;
    OBDUCK_CHECK(obduck::beacon::encode_project_beacon(beacon, body, sizeof(body), length));
    OBDUCK_CHECK_EQ(length, PROJECT_BEACON_BYTES);
    OBDUCK_CHECK_EQ(hex_from_bytes(body, length),
                    document.at("project_beacon").at("body_hex").as_string());

    ProjectBeacon decoded;
    OBDUCK_CHECK(obduck::beacon::decode_project_beacon(body, length, decoded) == DecodeStatus::OK);
    OBDUCK_CHECK(decoded.project_id == beacon.project_id);
    OBDUCK_CHECK(decoded.hub_device_id == beacon.hub_device_id);
    OBDUCK_CHECK_EQ(decoded.project_revision, beacon.project_revision);
    OBDUCK_CHECK(decoded.signal_dictionary_sha256 == beacon.signal_dictionary_sha256);
    OBDUCK_CHECK_EQ(static_cast<int>(decoded.espnow_channel),
                    static_cast<int>(beacon.espnow_channel));
}

OBDUCK_TEST(the_committed_status_beacon_body_encodes_byte_for_byte) {
    const JsonValue document = load_vector("radio_beacon_v1.json");
    const JsonValue& fields = document.at("status_beacon").at("fields");

    StatusBeacon beacon;
    beacon.can_mode = static_cast<uint8_t>(fields.at("can_mode").as_uint64());
    beacon.status_flags = static_cast<uint16_t>(fields.at("status_flags").as_uint64());
    beacon.project_revision = static_cast<uint32_t>(fields.at("project_revision").as_uint64());
    beacon.state_revision = static_cast<uint32_t>(fields.at("state_revision").as_uint64());
    beacon.boot_nonce = fixed_from_hex<16>(fields.at("boot_nonce_hex").as_string());
    beacon.last_error = static_cast<uint16_t>(fields.at("last_error").as_uint64());
    beacon.reserved_u16 = static_cast<uint16_t>(fields.at("reserved_u16").as_uint64());

    uint8_t body[STATUS_BEACON_BYTES] = {};
    std::size_t length = 0;
    OBDUCK_CHECK(obduck::beacon::encode_status_beacon(beacon, body, sizeof(body), length));
    OBDUCK_CHECK_EQ(length, STATUS_BEACON_BYTES);
    OBDUCK_CHECK_EQ(hex_from_bytes(body, length),
                    document.at("status_beacon").at("body_hex").as_string());

    StatusBeacon decoded;
    OBDUCK_CHECK(obduck::beacon::decode_status_beacon(body, length, decoded) == DecodeStatus::OK);
    OBDUCK_CHECK_EQ(static_cast<int>(decoded.can_mode), static_cast<int>(beacon.can_mode));
    OBDUCK_CHECK_EQ(decoded.status_flags, beacon.status_flags);
    OBDUCK_CHECK_EQ(decoded.state_revision, beacon.state_revision);
    OBDUCK_CHECK(decoded.boot_nonce == beacon.boot_nonce);
    OBDUCK_CHECK_EQ(decoded.last_error, beacon.last_error);

    // The flag bits are the ones the specification defines, in the order it defines them.
    OBDUCK_CHECK_EQ(obduck::beacon::STATUS_FLAG_STREAMING, static_cast<uint16_t>(1));
    OBDUCK_CHECK_EQ(obduck::beacon::STATUS_FLAG_LOGGING, static_cast<uint16_t>(2));
    OBDUCK_CHECK_EQ(obduck::beacon::STATUS_FLAG_STORAGE_FAULT, static_cast<uint16_t>(4));
    OBDUCK_CHECK_EQ(obduck::beacon::STATUS_FLAG_CONFIGURATION_FAULT, static_cast<uint16_t>(8));
}

OBDUCK_TEST(the_committed_protected_beacon_packets_reproduce_and_open) {
    const JsonValue document = load_vector("radio_beacon_v1.json");
    const obduck::crypto::AeadKey key =
        fixed_from_hex<32>(document.at("broadcast_key_hex").as_string());

    const char* const names[2] = {"project_beacon", "status_beacon"};
    for (std::size_t index = 0; index < 2; index = index + 1) {
        const JsonValue& section = document.at(names[index]);
        const std::vector<uint8_t> body = section.at("body_hex").as_bytes_from_hex();
        const std::vector<uint8_t> header_bytes =
            section.at("protected").at("header_hex").as_bytes_from_hex();

        obduck::wire::NetHeader header;
        OBDUCK_CHECK(obduck::wire::parse_net_header(header_bytes.data(), header_bytes.size(),
                                                    header) == obduck::wire::HeaderStatus::OK);

        // Every beacon uses plane 0x03, dst 0x00, and the sender's ordinary epoch/counter
        // sequence.
        OBDUCK_CHECK_EQ(static_cast<int>(header.plane),
                        static_cast<int>(obduck::wire::Plane::BEACON));
        OBDUCK_CHECK_EQ(static_cast<int>(header.dst),
                        static_cast<int>(obduck::wire::ADDRESS_BROADCAST));

        uint8_t frame[MAX_FRAME_BYTES] = {};
        std::size_t frame_length = 0;
        OBDUCK_CHECK(obduck::wire::protect_frame(key, header, body.data(), body.size(), frame,
                                                 sizeof(frame), frame_length) ==
                     obduck::wire::ProtectStatus::OK);
        OBDUCK_CHECK_EQ(hex_from_bytes(frame, frame_length),
                        section.at("protected").at("frame_hex").as_string());
        OBDUCK_CHECK_EQ(frame_length, static_cast<std::size_t>(
                                          section.at("protected").at("frame_length").as_uint64()));

        obduck::wire::NetHeader recovered_header;
        uint8_t plaintext[MAX_FRAME_BYTES] = {};
        std::size_t plaintext_length = 0;
        OBDUCK_CHECK(obduck::wire::open_frame(key, frame, frame_length, recovered_header,
                                              plaintext, sizeof(plaintext), plaintext_length) ==
                     obduck::wire::OpenStatus::OK);
        OBDUCK_CHECK_EQ(hex_from_bytes(plaintext, plaintext_length),
                        section.at("body_hex").as_string());

        // The kind byte is the first ENCRYPTED byte, so it is only readable after the
        // packet authenticates.
        OBDUCK_CHECK_EQ(static_cast<int>(obduck::beacon::beacon_kind(plaintext, plaintext_length)),
                        static_cast<int>(index == 0 ? 0x01 : 0x02));
    }
}

OBDUCK_TEST(a_beacon_under_a_foreign_group_key_never_reaches_the_body_rules) {
    // Group authentication comes first. A device outside the project cannot make a Gauge
    // evaluate its project ID at all, because the packet does not open.
    const JsonValue document = load_vector("radio_beacon_v1.json");
    const std::vector<uint8_t> frame =
        document.at("project_beacon").at("protected").at("frame_hex").as_bytes_from_hex();

    obduck::crypto::AeadKey foreign_key = {};
    foreign_key.fill(0x5a);

    obduck::wire::NetHeader header;
    uint8_t plaintext[MAX_FRAME_BYTES] = {};
    std::size_t plaintext_length = 0;
    OBDUCK_CHECK(obduck::wire::open_frame(foreign_key, frame.data(), frame.size(), header,
                                          plaintext, sizeof(plaintext), plaintext_length) ==
                 obduck::wire::OpenStatus::AUTH_FAILED);
    OBDUCK_CHECK_EQ(plaintext_length, static_cast<std::size_t>(0));
}

OBDUCK_TEST(every_committed_project_beacon_verdict_matches) {
    const JsonValue document = load_vector("radio_beacon_v1.json");
    const ProjectExpectation expectation = expectation_from(document);
    const JsonValue& verdicts = document.at("project_beacon_verdicts");
    OBDUCK_CHECK(verdicts.size() >= 7);

    for (std::size_t index = 0; index < verdicts.size(); index = index + 1) {
        const JsonValue& verdict_case = verdicts.at(index);
        const std::vector<uint8_t> body = verdict_case.at("body_hex").as_bytes_from_hex();

        ProjectBeacon beacon;
        OBDUCK_CHECK(obduck::beacon::decode_project_beacon(body.data(), body.size(), beacon) ==
                     DecodeStatus::OK);
        OBDUCK_CHECK(obduck::beacon::evaluate_project_beacon(expectation, beacon) ==
                     verdict_from_name(verdict_case.at("expected").as_string()));
    }
}

OBDUCK_TEST(reserved_bits_are_carried_and_ignored_rather_than_rejected) {
    const JsonValue document = load_vector("radio_beacon_v1.json");
    const JsonValue& section = document.at("reserved_bits_are_ignored_on_receive");
    const std::vector<uint8_t> body = section.at("body_hex").as_bytes_from_hex();

    ProjectBeacon beacon;
    OBDUCK_CHECK(obduck::beacon::decode_project_beacon(body.data(), body.size(), beacon) ==
                 decode_status_from_name(section.at("expected_decode").as_string()));

    // Set, carried, and not acted on.
    OBDUCK_CHECK_EQ(beacon.reserved_u16, static_cast<uint16_t>(0xBEEF));
    OBDUCK_CHECK_EQ(static_cast<int>(beacon.reserved_3[0]), 0xaa);

    const ProjectExpectation expectation = expectation_from(document);
    OBDUCK_CHECK(obduck::beacon::evaluate_project_beacon(expectation, beacon) ==
                 verdict_from_name(section.at("expected_verdict").as_string()));
}

OBDUCK_TEST(every_committed_decode_failure_is_refused) {
    const JsonValue document = load_vector("radio_beacon_v1.json");
    const JsonValue& failures = document.at("decode_failures");

    for (std::size_t index = 0; index < failures.size(); index = index + 1) {
        const JsonValue& failure = failures.at(index);
        const std::vector<uint8_t> body = failure.at("body_hex").as_bytes_from_hex();
        const DecodeStatus expected = decode_status_from_name(failure.at("expected").as_string());
        const std::string kind = failure.at("kind").as_string();

        if (kind == "project") {
            ProjectBeacon beacon;
            OBDUCK_CHECK(obduck::beacon::decode_project_beacon(body.data(), body.size(),
                                                               beacon) == expected);
        } else {
            StatusBeacon beacon;
            OBDUCK_CHECK(obduck::beacon::decode_status_beacon(body.data(), body.size(), beacon) ==
                         expected);
        }
    }

    // A null body is refused rather than dereferenced.
    ProjectBeacon project;
    StatusBeacon status;
    OBDUCK_CHECK(obduck::beacon::decode_project_beacon(nullptr, 76, project) ==
                 DecodeStatus::TOO_SHORT);
    OBDUCK_CHECK(obduck::beacon::decode_status_beacon(nullptr, 32, status) ==
                 DecodeStatus::TOO_SHORT);
    OBDUCK_CHECK_EQ(static_cast<int>(obduck::beacon::beacon_kind(nullptr, 76)), 0);
}

OBDUCK_TEST(encoding_refuses_a_buffer_that_is_one_byte_short) {
    ProjectBeacon project;
    StatusBeacon status;
    uint8_t short_project[PROJECT_BEACON_BYTES - 1] = {};
    uint8_t short_status[STATUS_BEACON_BYTES - 1] = {};
    std::size_t length = 99;

    OBDUCK_CHECK(!obduck::beacon::encode_project_beacon(project, short_project,
                                                        sizeof(short_project), length));
    OBDUCK_CHECK_EQ(length, static_cast<std::size_t>(0));
    OBDUCK_CHECK(!obduck::beacon::encode_status_beacon(status, short_status,
                                                       sizeof(short_status), length));
    OBDUCK_CHECK_EQ(length, static_cast<std::size_t>(0));
    OBDUCK_CHECK(!obduck::beacon::encode_project_beacon(project, nullptr, 1024, length));
}

OBDUCK_TEST(a_candidate_hub_mac_comes_from_receive_metadata_and_is_installed_pending_proof) {
    HubPeerBinding binding;
    const obduck::link::Address hub_mac = mac_of(0x01);

    OBDUCK_CHECK(!binding.has_verified_peer());
    OBDUCK_CHECK(binding.observe_candidate(hub_mac) == PeerBindingAction::INSTALL_CANDIDATE);
    OBDUCK_CHECK(binding.has_candidate());
    OBDUCK_CHECK(binding.candidate_mac() == hub_mac);

    // Still not verified: a group-authenticated beacon proves membership of the project,
    // not that the sender is the Hub.
    OBDUCK_CHECK(!binding.has_verified_peer());

    OBDUCK_CHECK(binding.confirm_with_pairwise_proof(hub_mac));
    OBDUCK_CHECK(binding.has_verified_peer());
    OBDUCK_CHECK(binding.verified_mac() == hub_mac);
    OBDUCK_CHECK(!binding.has_candidate());

    // A repeat beacon from the proven peer changes nothing.
    OBDUCK_CHECK(binding.observe_candidate(hub_mac) == PeerBindingAction::IGNORE);
}

OBDUCK_TEST(a_pending_candidate_never_evicts_an_already_verified_peer) {
    // The insider case PROJECT.md names: every enrolled device holds the group key, so any
    // of them can broadcast a well-formed ProjectBeacon from its own MAC.
    HubPeerBinding binding;
    const obduck::link::Address real_hub = mac_of(0x01);
    const obduck::link::Address impostor = mac_of(0xee);

    OBDUCK_CHECK(binding.observe_candidate(real_hub) == PeerBindingAction::INSTALL_CANDIDATE);
    OBDUCK_CHECK(binding.confirm_with_pairwise_proof(real_hub));

    OBDUCK_CHECK(binding.observe_candidate(impostor) == PeerBindingAction::KEEP_VERIFIED_PEER);
    OBDUCK_CHECK(binding.has_verified_peer());
    OBDUCK_CHECK(binding.verified_mac() == real_hub);
    OBDUCK_CHECK(binding.candidate_mac() == impostor);

    // Only a pairwise proof moves it, and then the old binding is replaced outright.
    OBDUCK_CHECK(binding.confirm_with_pairwise_proof(impostor));
    OBDUCK_CHECK(binding.verified_mac() == impostor);
}

OBDUCK_TEST(the_project_beacon_cadence_is_one_per_second_starting_immediately) {
    BeaconScheduler scheduler;
    OBDUCK_CHECK(!scheduler.due_project_beacon(0));

    scheduler.on_project_active(5000);
    OBDUCK_CHECK(scheduler.due_project_beacon(5000));
    OBDUCK_CHECK(!scheduler.due_project_beacon(5000));
    OBDUCK_CHECK(!scheduler.due_project_beacon(5999));
    OBDUCK_CHECK(scheduler.due_project_beacon(6000));
    OBDUCK_CHECK(!scheduler.due_project_beacon(6500));
    OBDUCK_CHECK(scheduler.due_project_beacon(7000));

    // Activating a new project revision sends one immediately, off cycle.
    scheduler.on_project_active(7100);
    OBDUCK_CHECK(scheduler.due_project_beacon(7100));
    OBDUCK_CHECK(!scheduler.due_project_beacon(8099));
    OBDUCK_CHECK(scheduler.due_project_beacon(8100));
}

OBDUCK_TEST(the_status_beacon_keeps_running_while_streaming_is_stopped) {
    // The beacon's whole job when RT is off: it is how the Console and Gauges still see Hub
    // state and command freshness. The scheduler has no streaming input at all, which is
    // the structural version of that guarantee.
    BeaconScheduler scheduler;
    scheduler.on_boot_identity_ready(0);
    OBDUCK_CHECK(scheduler.due_status_beacon(0));

    for (uint64_t second = 1; second <= 10; second = second + 1) {
        OBDUCK_CHECK(!scheduler.due_status_beacon((second * 1000) - 1));
        OBDUCK_CHECK(scheduler.due_status_beacon(second * 1000));
    }
}

OBDUCK_TEST(an_immediate_status_beacon_follows_a_state_change_within_the_rate_limit) {
    BeaconScheduler scheduler;
    scheduler.on_boot_identity_ready(0);
    OBDUCK_CHECK(scheduler.due_status_beacon(0));

    // Five immediate beacons in the same second are allowed.
    for (uint64_t index = 0; index < 5; index = index + 1) {
        scheduler.on_state_change(100 + (index * 10));
        OBDUCK_CHECK(scheduler.due_status_beacon(100 + (index * 10)));
    }

    // The sixth inside the same second is refused. Nothing is queued: a refused immediate
    // beacon is dropped, and the next periodic one carries the state anyway.
    scheduler.on_state_change(160);
    OBDUCK_CHECK(!scheduler.due_status_beacon(160));
    OBDUCK_CHECK(!scheduler.due_status_beacon(300));

    // Once the oldest of the five ages out, the budget is available again.
    scheduler.on_state_change(1101);
    OBDUCK_CHECK(scheduler.due_status_beacon(1101));
}

OBDUCK_TEST(a_periodic_status_beacon_satisfies_a_pending_state_change_without_spending_budget) {
    BeaconScheduler scheduler;
    scheduler.on_boot_identity_ready(0);
    OBDUCK_CHECK(scheduler.due_status_beacon(0));

    // The state changes just before the periodic beacon is due. The periodic beacon carries
    // it, so no immediate beacon is sent and the rate-limit budget is untouched.
    scheduler.on_state_change(999);
    OBDUCK_CHECK(scheduler.due_status_beacon(1000));
    OBDUCK_CHECK(!scheduler.due_status_beacon(1001));

    for (uint64_t index = 0; index < 5; index = index + 1) {
        scheduler.on_state_change(1100 + (index * 10));
        OBDUCK_CHECK(scheduler.due_status_beacon(1100 + (index * 10)));
    }
}

OBDUCK_TEST(a_state_change_before_boot_identity_is_ready_sends_nothing) {
    // Until the boot nonce exists there is no state worth announcing, and no beacon may be
    // sent claiming one.
    BeaconScheduler scheduler;
    scheduler.on_state_change(10);
    OBDUCK_CHECK(!scheduler.due_status_beacon(10));
    OBDUCK_CHECK(!scheduler.due_status_beacon(5000));

    scheduler.on_boot_identity_ready(6000);
    OBDUCK_CHECK(scheduler.due_status_beacon(6000));
}

OBDUCK_TEST(stopping_the_scheduler_stops_both_beacons) {
    BeaconScheduler scheduler;
    scheduler.on_project_active(0);
    scheduler.on_boot_identity_ready(0);
    OBDUCK_CHECK(scheduler.is_active());

    scheduler.stop();
    OBDUCK_CHECK(!scheduler.is_active());
    OBDUCK_CHECK(!scheduler.due_project_beacon(0));
    OBDUCK_CHECK(!scheduler.due_status_beacon(0));
    OBDUCK_CHECK(!scheduler.due_status_beacon(100000));
}
