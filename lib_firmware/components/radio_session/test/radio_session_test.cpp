// The radio session over link_loopback: the frozen docs/14-wire-format.md rules assembled
// into a send path and a receive path, and every protocol-bench fault injected on the host
// before it is injected on two boards (rollout/PROTOCOL-BENCH.md).
//
// The keys are the committed test vectors' PUBLIC test keys. Nothing here is a provisioned
// key, and nothing here may become one.

#include "obduck/radio_session/radio_session.hpp"

#include "obduck/link_loopback/link_loopback.hpp"
#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/json.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "obduck_test.hpp"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------------------
// Allocation counting. Replaces the global C++ allocator for this test binary only; the
// steady-state test switches counting on around the paths that must not allocate.
// ---------------------------------------------------------------------------------------

namespace {
bool g_count_allocations = false;
std::size_t g_allocations = 0;
}  // namespace

void* operator new(std::size_t size) {
    if (g_count_allocations) {
        g_allocations = g_allocations + 1;
    }
    void* memory = std::malloc(size == 0 ? 1 : size);
    if (memory == nullptr) {
        throw std::bad_alloc();
    }
    return memory;
}

void* operator new[](std::size_t size) {
    return operator new(size);
}

void operator delete(void* memory) noexcept {
    std::free(memory);
}

void operator delete[](void* memory) noexcept {
    std::free(memory);
}

void operator delete(void* memory, std::size_t) noexcept {
    std::free(memory);
}

void operator delete[](void* memory, std::size_t) noexcept {
    std::free(memory);
}

namespace {

using obduck::beacon::ProjectBeacon;
using obduck::beacon::StatusBeacon;
using obduck::crypto::AeadKey;
using obduck::link::Address;
using obduck::link::Frame;
using obduck::link_loopback::FAULT_PPM_ALWAYS;
using obduck::link_loopback::FaultConfig;
using obduck::link_loopback::LoopbackLink;
using obduck::link_loopback::LoopbackNetwork;
using obduck::radio_session::Counters;
using obduck::radio_session::Peer;
using obduck::radio_session::PeerStatus;
using obduck::radio_session::RadioSession;
using obduck::radio_session::Receiver;
using obduck::radio_session::RejectInfo;
using obduck::radio_session::RejectReason;
using obduck::radio_session::RxMeta;
using obduck::radio_session::SendStatus;
using obduck::radio_session::SessionConfig;
using obduck::vectors::JsonValue;
using obduck::vectors::load_vector;
using obduck::wire::EpochLoad;
using obduck::wire::EpochStore;
using obduck::wire::NetHeader;
using obduck::wire::NonceSequencer;
using obduck::wire::RtBodyHeader;
using obduck::wire::RtGroup;
using obduck::wire::RtReader;

const Address HUB_MAC = {{0x44, 0xbd, 0x8d, 0x7c, 0x2e, 0x04}};
const Address PEER_MAC = {{0x28, 0x84, 0x85, 0xb0, 0x8a, 0xe4}};
const Address ATTACKER_MAC = {{0x02, 0x00, 0x00, 0x00, 0x00, 0x66}};
const Address FOREIGN_MAC = {{0x02, 0x00, 0x00, 0x00, 0x00, 0x77}};

constexpr uint8_t HUB_ADDRESS = 0x01;
constexpr uint8_t PEER_ADDRESS = 0x10;

template <std::size_t N>
std::array<uint8_t, N> fixed_from_hex(const std::string& text) {
    const std::vector<uint8_t> bytes = obduck::vectors::require_bytes_from_hex(text);
    std::array<uint8_t, N> out = {};
    if (bytes.size() != N) {
        std::abort();
    }
    std::memcpy(out.data(), bytes.data(), N);
    return out;
}

// The committed vectors' test-only material: the beacon vector's broadcast key, project
// and Hub IDs; the KDF vector's pair root and two device IDs; a different AEAD vector key
// standing in for another project's.
struct TestKeys {
    AeadKey broadcast_key = {};
    AeadKey foreign_key = {};
    obduck::beacon::ProjectId project_id = {};
    obduck::beacon::ProjectId foreign_project_id = {};
    obduck::pair_keys::DeviceId hub_id = {};
    obduck::pair_keys::DeviceId peer_id = {};
    obduck::pair_keys::PairRoot pair_root = {};
};

const TestKeys& keys() {
    static TestKeys loaded;
    static bool done = false;
    if (!done) {
        const JsonValue beacon = load_vector("radio_beacon_v1.json");
        const JsonValue kdf = load_vector("pair_root_kdf_v1.json");
        const JsonValue aead = load_vector("radio_aead_v1.json");
        loaded.broadcast_key = fixed_from_hex<32>(beacon.at("broadcast_key_hex").as_string());
        loaded.foreign_key = fixed_from_hex<32>(aead.at("frames").at(0).at("key_hex").as_string());
        const JsonValue& fields = beacon.at("project_beacon").at("fields");
        loaded.project_id = fixed_from_hex<16>(fields.at("project_id_hex").as_string());
        loaded.foreign_project_id = loaded.project_id;
        loaded.foreign_project_id[0] = static_cast<uint8_t>(loaded.foreign_project_id[0] ^ 0xff);
        loaded.hub_id = fixed_from_hex<16>(kdf.at("inputs").at("low_id_hex").as_string());
        loaded.peer_id = fixed_from_hex<16>(kdf.at("inputs").at("high_id_hex").as_string());
        loaded.pair_root = fixed_from_hex<32>(kdf.at("inputs").at("pair_root_hex").as_string());
        done = true;
    }
    return loaded;
}

// The epoch store a test controls: a stored value, a never-written state, or a failure.
class MemoryEpochStore : public EpochStore {
public:
    EpochLoad load_epoch(uint16_t& epoch_out) override {
        if (load_fails) {
            return EpochLoad::ERROR;
        }
        if (!has_value) {
            return EpochLoad::NOT_FOUND;
        }
        epoch_out = stored;
        return EpochLoad::FOUND;
    }

    bool store_epoch(uint16_t epoch) override {
        if (!store_succeeds) {
            return false;
        }
        stored = epoch;
        has_value = true;
        return true;
    }

    bool has_value = false;
    uint16_t stored = 0;
    bool load_fails = false;
    bool store_succeeds = true;
};

// Everything a receiver was handed, by kind.
struct Recorder : public Receiver {
    struct RtSeen {
        NetHeader header;
        RtBodyHeader body;
        std::vector<RtGroup> groups;
        Address source_mac = {};
        std::size_t trailing = 0;
    };

    void on_rt(const RxMeta& meta, const RtReader& body) override {
        RtSeen seen;
        seen.header = meta.header;
        seen.body = body.header();
        seen.source_mac = meta.source_mac;
        seen.trailing = body.trailing_bytes();
        for (std::size_t index = 0; index < body.group_count(); index = index + 1) {
            RtGroup group;
            body.group_at(index, group);
            seen.groups.push_back(group);
        }
        rt.push_back(seen);
        last_open_cycles = meta.open_cycles;
        last_decode_cycles = meta.decode_cycles;
    }

    void on_project_beacon(const RxMeta& meta, const ProjectBeacon& body) override {
        project_beacons.push_back(body);
        project_beacon_macs.push_back(meta.source_mac);
        headers.push_back(meta.header);
    }

    void on_status_beacon(const RxMeta& meta, const StatusBeacon& body) override {
        status_beacons.push_back(body);
        headers.push_back(meta.header);
    }

    void on_ctl(const RxMeta& meta, const Peer& peer, const uint8_t* body,
                std::size_t length) override {
        ctl.push_back(std::string(reinterpret_cast<const char*>(body), length));
        ctl_peers.push_back(peer.logical_address);
        headers.push_back(meta.header);
    }

    void on_reject(const RejectInfo& info) override {
        rejects.push_back(info.reason);
    }

    std::vector<RtSeen> rt;
    std::vector<ProjectBeacon> project_beacons;
    std::vector<Address> project_beacon_macs;
    std::vector<StatusBeacon> status_beacons;
    std::vector<std::string> ctl;
    std::vector<uint8_t> ctl_peers;
    std::vector<NetHeader> headers;
    std::vector<RejectReason> rejects;
    uint32_t last_open_cycles = 0;
    uint32_t last_decode_cycles = 0;
};

// Captures every frame on the medium without being part of the protocol: an attacker's
// radio, which can also transmit whatever bytes it likes.
struct Tap {
    std::vector<Frame> frames;

    static void on_frame(void* context, const Frame& frame) {
        static_cast<Tap*>(context)->frames.push_back(frame);
    }
};

SessionConfig config_for(uint8_t own_address, const obduck::pair_keys::DeviceId& own_id) {
    SessionConfig config;
    config.own_address = own_address;
    config.project_id = keys().project_id;
    config.own_device_id = own_id;
    config.broadcast_key = keys().broadcast_key;
    return config;
}

// A Hub, a peer, an attacker's radio, all on one loopback medium.
struct Rig {
    LoopbackNetwork network;
    LoopbackLink hub_link{network, HUB_MAC};
    LoopbackLink peer_link{network, PEER_MAC};
    LoopbackLink attacker_link{network, ATTACKER_MAC};

    MemoryEpochStore hub_store;
    MemoryEpochStore peer_store;
    NonceSequencer hub_sequencer;
    NonceSequencer peer_sequencer;

    RadioSession hub{hub_link, hub_sequencer};
    RadioSession peer{peer_link, peer_sequencer};

    Recorder hub_seen;
    Recorder peer_seen;
    Tap tap;

    Rig() {
        hub.configure(config_for(HUB_ADDRESS, keys().hub_id));
        peer.configure(config_for(PEER_ADDRESS, keys().peer_id));
        hub.set_receiver(&hub_seen);
        peer.set_receiver(&peer_seen);
        attacker_link.set_receive_handler(&Tap::on_frame, &tap);
        hub_sequencer.begin_boot(hub_store);
        peer_sequencer.begin_boot(peer_store);
    }

    void pair() {
        hub.add_peer(PEER_ADDRESS, PEER_MAC, keys().peer_id, keys().pair_root);
        peer.add_peer(HUB_ADDRESS, HUB_MAC, keys().hub_id, keys().pair_root);
    }

    void inject(const Frame& frame) {
        attacker_link.send(obduck::link::ADDRESS_BROADCAST, frame.payload.data(), frame.length);
    }
};

// A full topic: 16 values over three acquisition groups, each with its own age.
struct Sample {
    RtBodyHeader header;
    RtGroup groups[3];
};

Sample full_sample(uint64_t t_us) {
    Sample sample;
    sample.header.dict_id = 1;
    sample.header.topic_id = 1;
    sample.header.t_us = t_us;
    sample.groups[0].age_ms = 2;
    sample.groups[0].present = 0x003F;
    sample.groups[1].age_ms = 40;
    sample.groups[1].present = 0x0FC0;
    sample.groups[2].age_ms = 900;
    sample.groups[2].present = 0xF000;
    for (std::size_t slot = 0; slot < 16; slot = slot + 1) {
        RtGroup& group = sample.groups[slot < 6 ? 0 : (slot < 12 ? 1 : 2)];
        group.values[slot] = static_cast<float>(t_us % 1000) + static_cast<float>(slot) * 0.5f;
    }
    return sample;
}

SendStatus send_sample(RadioSession& session, uint64_t t_us) {
    const Sample sample = full_sample(t_us);
    return session.send_rt(sample.header, sample.groups, 3);
}

bool same_values(const RtGroup& left, const RtGroup& right) {
    if (left.present != right.present || left.age_ms != right.age_ms) {
        return false;
    }
    for (std::size_t slot = 0; slot < 16; slot = slot + 1) {
        if (!obduck::wire::rt_slot_present(left.present, slot)) {
            continue;
        }
        if (std::memcmp(&left.values[slot], &right.values[slot], sizeof(float)) != 0) {
            return false;
        }
    }
    return true;
}

// A frame built by hand under any key, for the inputs no honest sender produces.
Frame forge(const AeadKey& key, const NetHeader& header, const uint8_t* body, std::size_t length) {
    Frame frame;
    std::size_t frame_length = 0;
    obduck::wire::protect_frame(key, header, body, length, frame.payload.data(),
                                frame.payload.size(), frame_length);
    frame.length = frame_length;
    return frame;
}

ProjectBeacon project_beacon() {
    ProjectBeacon beacon;
    beacon.project_id = keys().project_id;
    beacon.hub_device_id = keys().hub_id;
    beacon.project_revision = 2;
    beacon.espnow_channel = 6;
    return beacon;
}

// ---------------------------------------------------------------------------------------
// The ordinary path
// ---------------------------------------------------------------------------------------

OBDUCK_TEST(rt_published_by_one_session_is_authenticated_and_decoded_by_another) {
    Rig rig;
    OBDUCK_CHECK(send_sample(rig.hub, 1234567) == SendStatus::OK);
    rig.network.pump();

    OBDUCK_CHECK_EQ(rig.peer_seen.rt.size(), static_cast<std::size_t>(1));
    const Recorder::RtSeen& seen = rig.peer_seen.rt[0];
    const Sample sent = full_sample(1234567);
    OBDUCK_CHECK_EQ(seen.body.t_us, static_cast<uint64_t>(1234567));
    OBDUCK_CHECK_EQ(seen.groups.size(), static_cast<std::size_t>(3));
    for (std::size_t index = 0; index < 3; index = index + 1) {
        OBDUCK_CHECK(same_values(seen.groups[index], sent.groups[index]));
    }
    OBDUCK_CHECK(seen.source_mac == HUB_MAC);
    OBDUCK_CHECK_EQ(seen.header.src, HUB_ADDRESS);
    OBDUCK_CHECK_EQ(seen.header.dst, obduck::wire::ADDRESS_BROADCAST);
    OBDUCK_CHECK_EQ(rig.peer.counters().accepted_rt, static_cast<uint32_t>(1));
    OBDUCK_CHECK_EQ(rig.peer.counters().rejected_total(), static_cast<uint32_t>(0));
    OBDUCK_CHECK_EQ(rig.hub.counters().sent_rt, static_cast<uint32_t>(1));
}

OBDUCK_TEST(the_protected_rt_frame_has_the_sizes_docs_14_states) {
    Rig rig;
    RtBodyHeader header;
    RtGroup one_group;
    one_group.present = 0xFFFF;
    OBDUCK_CHECK(rig.hub.send_rt(header, &one_group, 1) == SendStatus::OK);
    OBDUCK_CHECK_EQ(rig.hub.last_frame_bytes(), static_cast<std::size_t>(105));

    OBDUCK_CHECK(send_sample(rig.hub, 1) == SendStatus::OK);
    OBDUCK_CHECK_EQ(rig.hub.last_frame_bytes(), static_cast<std::size_t>(113));

    OBDUCK_CHECK(rig.hub.send_rt(header, nullptr, 0) == SendStatus::OK);
    OBDUCK_CHECK_EQ(rig.hub.last_frame_bytes(), static_cast<std::size_t>(37));
}

OBDUCK_TEST(both_beacons_round_trip_and_the_mac_comes_from_link_metadata) {
    Rig rig;
    StatusBeacon status;
    status.status_flags = obduck::beacon::STATUS_FLAG_STREAMING;
    status.state_revision = 9;
    status.boot_nonce[0] = 0x5a;

    OBDUCK_CHECK(rig.hub.send_project_beacon(project_beacon()) == SendStatus::OK);
    OBDUCK_CHECK(rig.hub.send_status_beacon(status) == SendStatus::OK);
    rig.network.pump();

    OBDUCK_CHECK_EQ(rig.peer_seen.project_beacons.size(), static_cast<std::size_t>(1));
    OBDUCK_CHECK_EQ(rig.peer_seen.status_beacons.size(), static_cast<std::size_t>(1));
    OBDUCK_CHECK(rig.peer_seen.project_beacons[0].hub_device_id == keys().hub_id);
    OBDUCK_CHECK(rig.peer_seen.project_beacon_macs[0] == HUB_MAC);
    OBDUCK_CHECK_EQ(rig.peer_seen.status_beacons[0].state_revision, static_cast<uint32_t>(9));
    OBDUCK_CHECK_EQ(rig.peer_seen.status_beacons[0].boot_nonce[0], static_cast<uint8_t>(0x5a));
    OBDUCK_CHECK_EQ(rig.peer.counters().accepted_project_beacons, static_cast<uint32_t>(1));
    OBDUCK_CHECK_EQ(rig.peer.counters().accepted_status_beacons, static_cast<uint32_t>(1));
    OBDUCK_CHECK_EQ(rig.hub.counters().sent_beacons, static_cast<uint32_t>(2));
}

OBDUCK_TEST(one_counter_sequence_runs_across_rt_beacon_and_ctl) {
    Rig rig;
    rig.pair();
    send_sample(rig.hub, 10);
    rig.hub.send_project_beacon(project_beacon());
    const uint8_t hello[] = {'h', 'i'};
    rig.hub.send_ctl_frame(PEER_ADDRESS, hello, sizeof(hello));
    send_sample(rig.hub, 20);
    rig.network.pump();

    OBDUCK_CHECK_EQ(rig.peer_seen.rt.size(), static_cast<std::size_t>(2));
    OBDUCK_CHECK_EQ(rig.peer_seen.headers.size(), static_cast<std::size_t>(2));
    OBDUCK_CHECK_EQ(rig.peer_seen.rt[0].header.counter, static_cast<uint32_t>(0));
    OBDUCK_CHECK_EQ(rig.peer_seen.headers[0].counter, static_cast<uint32_t>(1));
    OBDUCK_CHECK_EQ(rig.peer_seen.headers[1].counter, static_cast<uint32_t>(2));
    OBDUCK_CHECK_EQ(rig.peer_seen.rt[1].header.counter, static_cast<uint32_t>(3));
    OBDUCK_CHECK_EQ(rig.peer_seen.rt[1].header.epoch, rig.peer_seen.rt[0].header.epoch);
}

OBDUCK_TEST(nothing_is_sent_before_the_sequencer_has_persisted_an_epoch) {
    LoopbackNetwork network;
    LoopbackLink link(network, HUB_MAC);
    LoopbackLink other(network, PEER_MAC);
    NonceSequencer sequencer;
    RadioSession session(link, sequencer);
    session.configure(config_for(HUB_ADDRESS, keys().hub_id));

    OBDUCK_CHECK(send_sample(session, 1) == SendStatus::SEQUENCER_REFUSED);
    OBDUCK_CHECK(session.send_project_beacon(project_beacon()) == SendStatus::SEQUENCER_REFUSED);
    OBDUCK_CHECK_EQ(network.pending_count(), static_cast<std::size_t>(0));

    MemoryEpochStore store;
    store.store_succeeds = false;
    sequencer.begin_boot(store);
    OBDUCK_CHECK(send_sample(session, 1) == SendStatus::SEQUENCER_REFUSED);
    OBDUCK_CHECK(session.last_sequencer_status() == obduck::wire::SequencerStatus::PERSIST_FAILED);
    OBDUCK_CHECK_EQ(network.pending_count(), static_cast<std::size_t>(0));
}

OBDUCK_TEST(a_link_that_refuses_a_frame_is_reported_and_its_nonce_stays_spent) {
    Rig rig;
    for (std::size_t index = 0; index < obduck::link_loopback::LOOPBACK_QUEUE_CAPACITY;
         index = index + 1) {
        OBDUCK_CHECK(send_sample(rig.hub, index) == SendStatus::OK);
    }
    OBDUCK_CHECK(send_sample(rig.hub, 99) == SendStatus::LINK_REFUSED);
    OBDUCK_CHECK(rig.hub.last_link_status() == obduck::link::Status::QUEUE_FULL);
    OBDUCK_CHECK_EQ(rig.hub.counters().send_failures, static_cast<uint32_t>(1));

    // Counter 32 was spent on the refused frame and is never issued again.
    OBDUCK_CHECK_EQ(rig.hub_sequencer.next_counter(), static_cast<uint32_t>(33));
}

// ---------------------------------------------------------------------------------------
// Foreign projects, stale epochs, replays
// ---------------------------------------------------------------------------------------

OBDUCK_TEST(a_foreign_project_broadcast_from_the_same_source_reaches_the_link_and_fails_authentication) {
    Rig rig;
    LoopbackLink foreign_link(rig.network, FOREIGN_MAC);
    MemoryEpochStore foreign_store;
    foreign_store.has_value = true;
    foreign_store.stored = 5000;
    NonceSequencer foreign_sequencer;
    foreign_sequencer.begin_boot(foreign_store);
    RadioSession foreign(foreign_link, foreign_sequencer);
    SessionConfig foreign_config = config_for(HUB_ADDRESS, keys().hub_id);
    foreign_config.project_id = keys().foreign_project_id;
    foreign_config.broadcast_key = keys().foreign_key;
    foreign.configure(foreign_config);

    // Same logical source as the Hub, much higher epoch, another project's key.
    OBDUCK_CHECK(send_sample(foreign, 1) == SendStatus::OK);
    OBDUCK_CHECK(foreign.send_project_beacon(project_beacon()) == SendStatus::OK);
    rig.network.pump();

    OBDUCK_CHECK_EQ(rig.peer.counters().link_frames, static_cast<uint32_t>(2));
    OBDUCK_CHECK_EQ(rig.peer.counters().rejected_for(RejectReason::BAD_TAG), static_cast<uint32_t>(2));
    OBDUCK_CHECK_EQ(rig.peer.counters().accepted_rt, static_cast<uint32_t>(0));
    OBDUCK_CHECK_EQ(rig.peer_seen.project_beacons.size(), static_cast<std::size_t>(0));

    // It moved nothing: the Hub's next frame, at its own much lower epoch, is accepted.
    OBDUCK_CHECK(send_sample(rig.hub, 2) == SendStatus::OK);
    rig.network.pump();
    OBDUCK_CHECK_EQ(rig.peer.counters().accepted_rt, static_cast<uint32_t>(1));

    // With the bench's diagnostic key installed, the same frames are told apart from noise.
    rig.peer.set_diagnostic_foreign_key(keys().foreign_key);
    send_sample(foreign, 3);
    rig.network.pump();
    OBDUCK_CHECK_EQ(rig.peer.counters().rejected_for(RejectReason::FOREIGN_PROJECT),
                    static_cast<uint32_t>(1));
    OBDUCK_CHECK_EQ(rig.peer.counters().accepted_rt, static_cast<uint32_t>(1));
}

OBDUCK_TEST(a_project_beacon_naming_another_project_under_our_key_is_refused_as_foreign) {
    Rig rig;
    ProjectBeacon beacon = project_beacon();
    beacon.project_id = keys().foreign_project_id;
    OBDUCK_CHECK(rig.hub.send_project_beacon(beacon) == SendStatus::OK);
    rig.network.pump();

    OBDUCK_CHECK_EQ(rig.peer_seen.project_beacons.size(), static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(rig.peer.counters().rejected_for(RejectReason::FOREIGN_PROJECT),
                    static_cast<uint32_t>(1));
}

OBDUCK_TEST(an_old_epoch_frame_after_the_sender_reboots_is_refused_as_stale) {
    Rig rig;
    OBDUCK_CHECK(send_sample(rig.hub, 1) == SendStatus::OK);
    rig.network.pump();
    OBDUCK_CHECK_EQ(rig.tap.frames.size(), static_cast<std::size_t>(1));
    const Frame captured = rig.tap.frames[0];
    const uint16_t first_epoch = rig.peer_seen.rt[0].header.epoch;

    // The Hub reboots: a new sequencer over the same persisted store.
    NonceSequencer rebooted;
    OBDUCK_CHECK(rebooted.begin_boot(rig.hub_store) == obduck::wire::SequencerStatus::OK);
    RadioSession hub_after(rig.hub_link, rebooted);
    hub_after.configure(config_for(HUB_ADDRESS, keys().hub_id));
    OBDUCK_CHECK(send_sample(hub_after, 2) == SendStatus::OK);
    rig.network.pump();

    OBDUCK_CHECK_EQ(rig.peer_seen.rt.size(), static_cast<std::size_t>(2));
    OBDUCK_CHECK_EQ(rig.peer_seen.rt[1].header.epoch, static_cast<uint16_t>(first_epoch + 1));
    // D-054: counter 0 again, under the new epoch, is accepted.
    OBDUCK_CHECK_EQ(rig.peer_seen.rt[1].header.counter, static_cast<uint32_t>(0));

    rig.inject(captured);
    rig.network.pump();
    OBDUCK_CHECK_EQ(rig.peer_seen.rt.size(), static_cast<std::size_t>(2));
    OBDUCK_CHECK_EQ(rig.peer.counters().rejected_for(RejectReason::STALE_EPOCH),
                    static_cast<uint32_t>(1));
}

OBDUCK_TEST(a_replayed_frame_is_refused_and_never_reaches_the_receiver) {
    Rig rig;
    send_sample(rig.hub, 1);
    send_sample(rig.hub, 2);
    rig.network.pump();
    OBDUCK_CHECK_EQ(rig.tap.frames.size(), static_cast<std::size_t>(2));

    rig.inject(rig.tap.frames[0]);
    rig.inject(rig.tap.frames[1]);
    rig.network.pump();

    OBDUCK_CHECK_EQ(rig.peer_seen.rt.size(), static_cast<std::size_t>(2));
    OBDUCK_CHECK_EQ(rig.peer.counters().rejected_for(RejectReason::REPLAY), static_cast<uint32_t>(2));
}

OBDUCK_TEST(a_receiver_that_reboots_accepts_the_senders_current_epoch) {
    Rig rig;
    send_sample(rig.hub, 1);
    rig.network.pump();
    rig.peer.reset_replay();
    send_sample(rig.hub, 2);
    rig.network.pump();
    OBDUCK_CHECK_EQ(rig.peer_seen.rt.size(), static_cast<std::size_t>(2));
}

// ---------------------------------------------------------------------------------------
// Every link fault from link_loopback, failing closed
// ---------------------------------------------------------------------------------------

constexpr std::size_t FAULT_FRAMES = 600;

void publish(Rig& rig, std::size_t count) {
    for (std::size_t index = 0; index < count; index = index + 1) {
        if (rig.network.pending_count() == obduck::link_loopback::LOOPBACK_QUEUE_CAPACITY) {
            rig.network.pump();
        }
        send_sample(rig.hub, 1000 + index);
    }
    rig.network.pump();
}

// Whatever reached the receiver is exactly what was sent for that timestamp.
bool everything_delivered_is_genuine(const Recorder& seen) {
    for (const Recorder::RtSeen& rt : seen.rt) {
        const Sample sent = full_sample(rt.body.t_us);
        if (rt.groups.size() != 3) {
            return false;
        }
        for (std::size_t index = 0; index < 3; index = index + 1) {
            if (!same_values(rt.groups[index], sent.groups[index])) {
                return false;
            }
        }
    }
    return true;
}

OBDUCK_TEST(lost_frames_are_simply_missing_and_nothing_is_refused) {
    Rig rig;
    FaultConfig faults;
    faults.loss_ppm = 300000;
    rig.network.set_faults(faults);
    publish(rig, FAULT_FRAMES);

    // The attacker's radio also loses some; count the peer's own deliveries.
    const uint32_t lost_at_peer =
        static_cast<uint32_t>(FAULT_FRAMES) - rig.peer.counters().link_frames;
    OBDUCK_CHECK(lost_at_peer > 100);
    OBDUCK_CHECK(rig.peer.counters().accepted_rt > FAULT_FRAMES / 2);
    OBDUCK_CHECK_EQ(rig.peer.counters().accepted_rt, rig.peer.counters().link_frames);
    OBDUCK_CHECK_EQ(rig.peer.counters().rejected_total(), static_cast<uint32_t>(0));
    OBDUCK_CHECK(everything_delivered_is_genuine(rig.peer_seen));
}

OBDUCK_TEST(every_duplicate_is_refused_as_a_replay) {
    Rig rig;
    FaultConfig faults;
    faults.duplicate_ppm = FAULT_PPM_ALWAYS;
    rig.network.set_faults(faults);
    publish(rig, FAULT_FRAMES);

    OBDUCK_CHECK_EQ(rig.peer.counters().accepted_rt, static_cast<uint32_t>(FAULT_FRAMES));
    OBDUCK_CHECK_EQ(rig.peer.counters().rejected_for(RejectReason::REPLAY),
                    static_cast<uint32_t>(FAULT_FRAMES));
    OBDUCK_CHECK(everything_delivered_is_genuine(rig.peer_seen));
}

OBDUCK_TEST(every_corrupted_frame_is_refused_and_counted_and_none_reaches_the_receiver) {
    Rig rig;
    FaultConfig faults;
    faults.corrupt_ppm = FAULT_PPM_ALWAYS;
    rig.network.set_faults(faults);
    publish(rig, FAULT_FRAMES);

    const Counters& counters = rig.peer.counters();
    OBDUCK_CHECK_EQ(counters.accepted_rt, static_cast<uint32_t>(0));
    OBDUCK_CHECK_EQ(counters.rejected_total(), static_cast<uint32_t>(FAULT_FRAMES));
    OBDUCK_CHECK_EQ(rig.peer_seen.rejects.size(), FAULT_FRAMES);
    // Most flips land in ciphertext or tag. The rest hit the header, where magic, major,
    // plane and dst each have their own refusal before any crypto runs.
    OBDUCK_CHECK(counters.rejected_for(RejectReason::BAD_TAG) > FAULT_FRAMES / 2);
    OBDUCK_CHECK(counters.rejected_for(RejectReason::NOT_OURS) > 0);
    OBDUCK_CHECK(rig.peer_seen.rt.empty());
}

OBDUCK_TEST(reordered_frames_are_all_accepted_inside_the_window) {
    Rig rig;
    FaultConfig faults;
    faults.reorder_ppm = FAULT_PPM_ALWAYS;
    rig.network.set_faults(faults);
    publish(rig, FAULT_FRAMES);

    OBDUCK_CHECK_EQ(rig.peer.counters().accepted_rt, static_cast<uint32_t>(FAULT_FRAMES));
    OBDUCK_CHECK_EQ(rig.peer.counters().rejected_total(), static_cast<uint32_t>(0));
    OBDUCK_CHECK(rig.network.fault_counters().reordered > 0);
    bool saw_out_of_order = false;
    for (std::size_t index = 1; index < rig.peer_seen.rt.size(); index = index + 1) {
        if (rig.peer_seen.rt[index].header.counter < rig.peer_seen.rt[index - 1].header.counter) {
            saw_out_of_order = true;
        }
    }
    OBDUCK_CHECK(saw_out_of_order);
}

OBDUCK_TEST(all_four_faults_at_once_never_deliver_a_wrong_value) {
    Rig rig;
    FaultConfig faults;
    faults.seed = 4;
    faults.loss_ppm = 100000;
    faults.duplicate_ppm = 100000;
    faults.corrupt_ppm = 100000;
    faults.reorder_ppm = 100000;
    rig.network.set_faults(faults);
    publish(rig, FAULT_FRAMES);

    const Counters& counters = rig.peer.counters();
    OBDUCK_CHECK(counters.accepted_rt < FAULT_FRAMES);
    OBDUCK_CHECK(counters.accepted_rt > FAULT_FRAMES / 2);
    OBDUCK_CHECK_EQ(counters.accepted_rt + counters.rejected_total(), counters.link_frames);
    OBDUCK_CHECK(everything_delivered_is_genuine(rig.peer_seen));

    // Each accepted frame is a distinct counter: no duplicate got through.
    std::vector<uint32_t> seen_counters;
    for (const Recorder::RtSeen& rt : rig.peer_seen.rt) {
        for (const uint32_t earlier : seen_counters) {
            OBDUCK_CHECK(earlier != rt.header.counter);
        }
        seen_counters.push_back(rt.header.counter);
    }
}

// ---------------------------------------------------------------------------------------
// Inputs no honest sender produces
// ---------------------------------------------------------------------------------------

OBDUCK_TEST(wrong_magic_another_major_and_an_unknown_plane_are_each_counted_before_any_crypto) {
    Rig rig;
    const uint8_t body[4] = {1, 2, 3, 4};

    NetHeader header;
    header.src = HUB_ADDRESS;
    header.plane = static_cast<uint8_t>(obduck::wire::Plane::RT);
    header.epoch = 1;

    Frame not_ours = forge(keys().broadcast_key, header, body, sizeof(body));
    not_ours.payload[0] = 0x00;
    rig.inject(not_ours);

    NetHeader other_major = header;
    other_major.major = 2;
    other_major.counter = 1;
    rig.inject(forge(keys().broadcast_key, other_major, body, sizeof(body)));

    NetHeader unknown_plane = header;
    unknown_plane.plane = 0x07;
    unknown_plane.counter = 2;
    rig.inject(forge(keys().broadcast_key, unknown_plane, body, sizeof(body)));
    rig.network.pump();

    const Counters& counters = rig.peer.counters();
    OBDUCK_CHECK_EQ(counters.rejected_for(RejectReason::NOT_OURS), static_cast<uint32_t>(1));
    OBDUCK_CHECK_EQ(counters.rejected_for(RejectReason::INCOMPATIBLE_MAJOR), static_cast<uint32_t>(1));
    OBDUCK_CHECK_EQ(counters.rejected_for(RejectReason::UNKNOWN_PLANE), static_cast<uint32_t>(1));
}

OBDUCK_TEST(a_frame_too_short_or_too_long_is_refused_by_size) {
    Rig rig;
    Frame short_frame;
    short_frame.length = obduck::wire::MIN_FRAME_BYTES - 1;
    short_frame.payload[0] = obduck::wire::NET_MAGIC;
    short_frame.payload[1] = obduck::wire::PROTOCOL_MAJOR;
    short_frame.payload[5] = static_cast<uint8_t>(obduck::wire::Plane::RT);
    rig.peer.receive(short_frame);

    Frame long_frame;
    long_frame.length = obduck::wire::MAX_FRAME_BYTES + 1;
    rig.peer.receive(long_frame);

    OBDUCK_CHECK_EQ(rig.peer.counters().rejected_for(RejectReason::MALFORMED), static_cast<uint32_t>(1));
    OBDUCK_CHECK_EQ(rig.peer.counters().rejected_for(RejectReason::OVERSIZED), static_cast<uint32_t>(1));
}

OBDUCK_TEST(rt_or_a_beacon_addressed_to_one_device_is_refused) {
    Rig rig;
    const uint8_t body[9] = {1, 1, 0, 0, 0, 0, 0, 0, 0};
    NetHeader header;
    header.src = HUB_ADDRESS;
    header.dst = PEER_ADDRESS;
    header.plane = static_cast<uint8_t>(obduck::wire::Plane::RT);
    header.epoch = 1;
    rig.inject(forge(keys().broadcast_key, header, body, sizeof(body)));
    rig.network.pump();

    OBDUCK_CHECK_EQ(rig.peer.counters().rejected_for(RejectReason::NOT_ADDRESSED), static_cast<uint32_t>(1));
    OBDUCK_CHECK(rig.peer_seen.rt.empty());
}

OBDUCK_TEST(an_authenticated_body_that_does_not_decode_is_malformed) {
    Rig rig;
    // Declares two groups and carries one.
    uint8_t truncated[9 + 4 + 4] = {1, 1, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0x01, 0x00, 0, 0, 0x80, 0x3f};
    OBDUCK_CHECK(rig.hub.send_rt_body(truncated, sizeof(truncated)) == SendStatus::OK);

    // A ProjectBeacon kind byte with ten bytes of body.
    NetHeader header;
    header.src = HUB_ADDRESS;
    header.plane = static_cast<uint8_t>(obduck::wire::Plane::BEACON);
    header.epoch = 40;
    const uint8_t short_beacon[10] = {obduck::beacon::KIND_PROJECT_BEACON};
    rig.inject(forge(keys().broadcast_key, header, short_beacon, sizeof(short_beacon)));
    rig.network.pump();

    OBDUCK_CHECK_EQ(rig.peer.counters().rejected_for(RejectReason::MALFORMED), static_cast<uint32_t>(2));
    OBDUCK_CHECK(rig.peer_seen.rt.empty());
    OBDUCK_CHECK(rig.peer_seen.project_beacons.empty());
}

OBDUCK_TEST(an_unknown_beacon_kind_is_ignored_after_authentication_not_refused) {
    Rig rig;
    NetHeader header;
    header.src = HUB_ADDRESS;
    header.plane = static_cast<uint8_t>(obduck::wire::Plane::BEACON);
    header.epoch = 40;
    const uint8_t future_kind[8] = {0x7f, 1, 2, 3, 4, 5, 6, 7};
    rig.inject(forge(keys().broadcast_key, header, future_kind, sizeof(future_kind)));
    rig.network.pump();

    OBDUCK_CHECK_EQ(rig.peer.counters().ignored_beacon_kinds, static_cast<uint32_t>(1));
    OBDUCK_CHECK_EQ(rig.peer.counters().rejected_total(), static_cast<uint32_t>(0));
}

OBDUCK_TEST(bytes_after_the_last_group_are_accepted_and_reported) {
    Rig rig;
    uint8_t body[60] = {};
    std::size_t body_length = 0;
    const Sample sample = full_sample(5);
    obduck::wire::encode_rt_body(sample.header, sample.groups, 1, body, sizeof(body), body_length);
    OBDUCK_CHECK(body_length + 7 <= sizeof(body));
    OBDUCK_CHECK(rig.hub.send_rt_body(body, body_length + 7) == SendStatus::OK);
    rig.network.pump();

    OBDUCK_CHECK_EQ(rig.peer_seen.rt.size(), static_cast<std::size_t>(1));
    OBDUCK_CHECK_EQ(rig.peer_seen.rt[0].trailing, static_cast<std::size_t>(7));
}

OBDUCK_TEST(a_receiver_with_no_upcall_installed_still_counts) {
    Rig rig;
    rig.peer.set_receiver(nullptr);
    send_sample(rig.hub, 1);
    rig.network.pump();
    OBDUCK_CHECK_EQ(rig.peer.counters().accepted_rt, static_cast<uint32_t>(1));
}

// ---------------------------------------------------------------------------------------
// Pairwise ctl framing (the frozen half: keys, nonce, replay)
// ---------------------------------------------------------------------------------------

OBDUCK_TEST(peer_keys_reproduce_the_committed_kdf_vector) {
    Rig rig;
    rig.pair();
    const JsonValue kdf = load_vector("pair_root_kdf_v1.json");
    const JsonValue& expected = kdf.at("expected");

    const Peer* from_hub = rig.hub.find_peer(PEER_ADDRESS);
    OBDUCK_CHECK(from_hub != nullptr);
    // The Hub holds the low ID in this vector, so its transmit key is low -> high.
    OBDUCK_CHECK_EQ(obduck::vectors::hex_from_bytes(from_hub->tx_key.data(), 32),
                    expected.at("ctl_low_to_high_hex").as_string());
    OBDUCK_CHECK_EQ(obduck::vectors::hex_from_bytes(from_hub->rx_key.data(), 32),
                    expected.at("ctl_high_to_low_hex").as_string());
    OBDUCK_CHECK_EQ(obduck::vectors::hex_from_bytes(from_hub->lmk.data(), 16),
                    expected.at("espnow_lmk_hex").as_string());

    const Peer* from_peer = rig.peer.find_peer(HUB_ADDRESS);
    OBDUCK_CHECK(from_peer != nullptr);
    OBDUCK_CHECK(from_peer->tx_key == from_hub->rx_key);
    OBDUCK_CHECK(from_peer->rx_key == from_hub->tx_key);
    OBDUCK_CHECK(from_peer->lmk == from_hub->lmk);
}

OBDUCK_TEST(a_ctl_frame_opens_at_its_peer_under_the_senders_directional_key) {
    Rig rig;
    rig.pair();
    const std::string request = "GetStatus";
    OBDUCK_CHECK(rig.peer.send_ctl_frame(HUB_ADDRESS,
                                         reinterpret_cast<const uint8_t*>(request.data()),
                                         request.size()) == SendStatus::OK);
    rig.network.pump();

    OBDUCK_CHECK_EQ(rig.hub_seen.ctl.size(), static_cast<std::size_t>(1));
    OBDUCK_CHECK_EQ(rig.hub_seen.ctl[0], request);
    OBDUCK_CHECK_EQ(rig.hub_seen.ctl_peers[0], PEER_ADDRESS);
    OBDUCK_CHECK_EQ(rig.hub.counters().accepted_ctl, static_cast<uint32_t>(1));
    // Unicast: the attacker's radio never saw it.
    OBDUCK_CHECK(rig.tap.frames.empty());
}

OBDUCK_TEST(a_reflected_ctl_frame_does_not_authenticate) {
    Rig rig;
    rig.pair();
    // A frame claiming to come from the peer, sealed with the key the Hub itself sends
    // under. Directional keys are what make this fail.
    const Peer* peer = rig.hub.find_peer(PEER_ADDRESS);
    NetHeader header;
    header.src = PEER_ADDRESS;
    header.dst = HUB_ADDRESS;
    header.plane = static_cast<uint8_t>(obduck::wire::Plane::CTL);
    header.epoch = 7;
    const uint8_t body[3] = {1, 2, 3};
    rig.hub.receive(forge(peer->tx_key, header, body, sizeof(body)));

    OBDUCK_CHECK_EQ(rig.hub.counters().rejected_for(RejectReason::BAD_TAG), static_cast<uint32_t>(1));
    OBDUCK_CHECK(rig.hub_seen.ctl.empty());
}

OBDUCK_TEST(ctl_from_an_address_with_no_pair_key_is_refused_as_unknown) {
    Rig rig;
    rig.pair();
    NetHeader header;
    header.src = 0x22;
    header.dst = HUB_ADDRESS;
    header.plane = static_cast<uint8_t>(obduck::wire::Plane::CTL);
    header.epoch = 1;
    const uint8_t body[3] = {1, 2, 3};
    rig.hub.receive(forge(keys().broadcast_key, header, body, sizeof(body)));

    OBDUCK_CHECK_EQ(rig.hub.counters().rejected_for(RejectReason::UNKNOWN_SENDER), static_cast<uint32_t>(1));
}

OBDUCK_TEST(ctl_addressed_to_another_device_is_not_for_this_one) {
    Rig rig;
    rig.pair();
    const Peer* peer = rig.hub.find_peer(PEER_ADDRESS);
    NetHeader header;
    header.src = PEER_ADDRESS;
    header.dst = 0x21;
    header.plane = static_cast<uint8_t>(obduck::wire::Plane::CTL);
    header.epoch = 1;
    const uint8_t body[3] = {1, 2, 3};
    rig.hub.receive(forge(peer->rx_key, header, body, sizeof(body)));

    OBDUCK_CHECK_EQ(rig.hub.counters().rejected_for(RejectReason::NOT_ADDRESSED), static_cast<uint32_t>(1));
}

OBDUCK_TEST(a_replayed_ctl_frame_is_refused) {
    Rig rig;
    rig.pair();
    const Peer* peer = rig.hub.find_peer(PEER_ADDRESS);
    NetHeader header;
    header.src = PEER_ADDRESS;
    header.dst = HUB_ADDRESS;
    header.plane = static_cast<uint8_t>(obduck::wire::Plane::CTL);
    header.epoch = 3;
    const uint8_t body[3] = {1, 2, 3};
    const Frame frame = forge(peer->rx_key, header, body, sizeof(body));
    rig.hub.receive(frame);
    rig.hub.receive(frame);

    OBDUCK_CHECK_EQ(rig.hub.counters().accepted_ctl, static_cast<uint32_t>(1));
    OBDUCK_CHECK_EQ(rig.hub.counters().rejected_for(RejectReason::REPLAY), static_cast<uint32_t>(1));
}

OBDUCK_TEST(a_group_key_forgery_cannot_move_the_pairwise_replay_window) {
    Rig rig;
    rig.pair();

    // An enrolled insider holds the broadcast key and forges RT as the peer, at an epoch far
    // ahead of the peer's real one. On RT that is the documented insider limitation.
    NetHeader forged;
    forged.src = PEER_ADDRESS;
    forged.plane = static_cast<uint8_t>(obduck::wire::Plane::RT);
    forged.epoch = 60000;
    const uint8_t body[9] = {1, 1, 0, 0, 0, 0, 0, 0, 0};
    rig.hub.receive(forge(keys().broadcast_key, forged, body, sizeof(body)));
    OBDUCK_CHECK_EQ(rig.hub.counters().accepted_rt, static_cast<uint32_t>(1));

    // The peer's genuine ctl, at its genuine low epoch, still gets through.
    const uint8_t request[2] = {'o', 'k'};
    OBDUCK_CHECK(rig.peer.send_ctl_frame(HUB_ADDRESS, request, sizeof(request)) == SendStatus::OK);
    rig.network.pump();
    OBDUCK_CHECK_EQ(rig.hub.counters().accepted_ctl, static_cast<uint32_t>(1));
    OBDUCK_CHECK_EQ(rig.hub.counters().rejected_for(RejectReason::STALE_EPOCH), static_cast<uint32_t>(0));
}

OBDUCK_TEST(add_peer_refuses_bad_addresses_duplicates_and_a_full_table) {
    Rig rig;
    OBDUCK_CHECK(rig.hub.add_peer(obduck::wire::ADDRESS_BROADCAST, PEER_MAC, keys().peer_id,
                                  keys().pair_root) == PeerStatus::INVALID_ADDRESS);
    OBDUCK_CHECK(rig.hub.add_peer(obduck::wire::ADDRESS_INVALID, PEER_MAC, keys().peer_id,
                                  keys().pair_root) == PeerStatus::INVALID_ADDRESS);
    OBDUCK_CHECK(rig.hub.add_peer(HUB_ADDRESS, PEER_MAC, keys().peer_id, keys().pair_root) ==
                 PeerStatus::INVALID_ADDRESS);
    OBDUCK_CHECK(rig.hub.add_peer(PEER_ADDRESS, PEER_MAC, keys().hub_id, keys().pair_root) ==
                 PeerStatus::DERIVATION_FAILED);
    OBDUCK_CHECK(rig.hub.find_peer(PEER_ADDRESS) == nullptr);

    for (uint8_t index = 0; index < obduck::radio_session::MAX_CTL_PEERS; index = index + 1) {
        OBDUCK_CHECK(rig.hub.add_peer(static_cast<uint8_t>(0x20 + index), PEER_MAC,
                                      keys().peer_id, keys().pair_root) == PeerStatus::OK);
    }
    OBDUCK_CHECK(rig.hub.add_peer(0x20, PEER_MAC, keys().peer_id, keys().pair_root) ==
                 PeerStatus::DUPLICATE);
    OBDUCK_CHECK(rig.hub.add_peer(0x30, PEER_MAC, keys().peer_id, keys().pair_root) ==
                 PeerStatus::TABLE_FULL);
}

OBDUCK_TEST(derive_peer_installs_nothing_and_install_peer_commits_what_it_derived) {
    Rig rig;
    Peer derived;
    OBDUCK_CHECK(rig.hub.derive_peer(PEER_ADDRESS, PEER_MAC, keys().peer_id, keys().pair_root,
                                     derived) == PeerStatus::OK);
    OBDUCK_CHECK(rig.hub.find_peer(PEER_ADDRESS) == nullptr);
    OBDUCK_CHECK(rig.hub.derive_peer(HUB_ADDRESS, PEER_MAC, keys().peer_id, keys().pair_root,
                                     derived) == PeerStatus::INVALID_ADDRESS);

    Peer again;
    OBDUCK_CHECK(rig.hub.derive_peer(PEER_ADDRESS, PEER_MAC, keys().peer_id, keys().pair_root,
                                     again) == PeerStatus::OK);
    OBDUCK_CHECK(rig.hub.install_peer(again) == PeerStatus::OK);
    const Peer* installed = rig.hub.find_peer(PEER_ADDRESS);
    OBDUCK_CHECK(installed != nullptr);
    OBDUCK_CHECK(installed != nullptr && installed->lmk == again.lmk);
    OBDUCK_CHECK(rig.hub.install_peer(again) == PeerStatus::DUPLICATE);
    OBDUCK_CHECK(rig.hub.derive_peer(PEER_ADDRESS, PEER_MAC, keys().peer_id, keys().pair_root,
                                     derived) == PeerStatus::DUPLICATE);
}

OBDUCK_TEST(a_removed_peer_is_forgotten_and_its_reinstalled_edge_has_no_replay_history) {
    Rig rig;
    rig.pair();
    const AeadKey rx_key = rig.hub.find_peer(PEER_ADDRESS)->rx_key;
    NetHeader header;
    header.src = PEER_ADDRESS;
    header.dst = HUB_ADDRESS;
    header.plane = static_cast<uint8_t>(obduck::wire::Plane::CTL);
    header.epoch = 3;
    const uint8_t body[3] = {1, 2, 3};
    const Frame frame = forge(rx_key, header, body, sizeof(body));
    rig.hub.receive(frame);
    OBDUCK_CHECK_EQ(rig.hub.counters().accepted_ctl, static_cast<uint32_t>(1));

    OBDUCK_CHECK(rig.hub.remove_peer(PEER_ADDRESS));
    OBDUCK_CHECK(rig.hub.find_peer(PEER_ADDRESS) == nullptr);
    OBDUCK_CHECK(!rig.hub.remove_peer(PEER_ADDRESS));
    rig.hub.receive(frame);
    OBDUCK_CHECK_EQ(rig.hub.counters().rejected_for(RejectReason::UNKNOWN_SENDER),
                    static_cast<uint32_t>(1));

    OBDUCK_CHECK(rig.hub.add_peer(PEER_ADDRESS, PEER_MAC, keys().peer_id, keys().pair_root) ==
                 PeerStatus::OK);
    rig.hub.receive(frame);
    OBDUCK_CHECK_EQ(rig.hub.counters().accepted_ctl, static_cast<uint32_t>(2));
}

OBDUCK_TEST(lane_for_files_a_frame_by_its_magic_and_plane_and_reads_nothing_else) {
    using obduck::radio_session::lane_for;
    uint8_t bytes[12] = {0xA7, 0x01, 0x00, 0x00, 0x01, 0x01, 0, 0, 0, 0, 0, 0};
    OBDUCK_CHECK_EQ(lane_for(bytes, sizeof(bytes)), obduck::radio_session::LANE_RT);
    bytes[5] = 0x02;
    OBDUCK_CHECK_EQ(lane_for(bytes, sizeof(bytes)), obduck::radio_session::LANE_CTL);
    bytes[5] = 0x03;
    OBDUCK_CHECK_EQ(lane_for(bytes, sizeof(bytes)), obduck::radio_session::LANE_BEACON);
    // Another major is still filed: the version gate is receive()'s, after the queue.
    bytes[1] = 0x09;
    OBDUCK_CHECK_EQ(lane_for(bytes, sizeof(bytes)), obduck::radio_session::LANE_BEACON);
    OBDUCK_CHECK_EQ(lane_for(bytes, 6), obduck::radio_session::LANE_BEACON);
    OBDUCK_CHECK_EQ(lane_for(bytes, 5), -1);
    bytes[5] = 0x04;
    OBDUCK_CHECK_EQ(lane_for(bytes, sizeof(bytes)), -1);
    bytes[5] = 0x01;
    bytes[0] = 0xA6;
    OBDUCK_CHECK_EQ(lane_for(bytes, sizeof(bytes)), -1);
    OBDUCK_CHECK_EQ(lane_for(nullptr, 12), -1);
}

OBDUCK_TEST(the_receive_lanes_are_d_080s_and_fit_a_lane_queue) {
    using obduck::radio_session::RECEIVE_LANES;
    OBDUCK_CHECK_EQ(RECEIVE_LANES[obduck::radio_session::LANE_RT].depth, static_cast<std::size_t>(4));
    OBDUCK_CHECK(RECEIVE_LANES[obduck::radio_session::LANE_RT].when_full ==
                 obduck::link::WhenFull::DROP_OLDEST);
    OBDUCK_CHECK_EQ(RECEIVE_LANES[obduck::radio_session::LANE_CTL].depth, static_cast<std::size_t>(16));
    OBDUCK_CHECK(RECEIVE_LANES[obduck::radio_session::LANE_CTL].when_full ==
                 obduck::link::WhenFull::REFUSE_NEWEST);
    OBDUCK_CHECK_EQ(RECEIVE_LANES[obduck::radio_session::LANE_BEACON].depth,
                    static_cast<std::size_t>(4));
    OBDUCK_CHECK(RECEIVE_LANES[obduck::radio_session::LANE_BEACON].when_full ==
                 obduck::link::WhenFull::DROP_OLDEST);
    obduck::link::LaneQueues queues;
    OBDUCK_CHECK(queues.configure(RECEIVE_LANES, obduck::radio_session::RECEIVE_LANE_COUNT,
                                  &obduck::radio_session::lane_for));
}

OBDUCK_TEST(ctl_to_a_peer_with_no_key_is_refused_before_a_nonce_is_spent) {
    Rig rig;
    const uint8_t body[1] = {1};
    const uint32_t before = rig.hub_sequencer.next_counter();
    OBDUCK_CHECK(rig.hub.send_ctl_frame(PEER_ADDRESS, body, sizeof(body)) == SendStatus::UNKNOWN_PEER);
    OBDUCK_CHECK_EQ(rig.hub_sequencer.next_counter(), before);
}

// ---------------------------------------------------------------------------------------
// Steady state: no allocation, and the timing hooks
// ---------------------------------------------------------------------------------------

// A link that keeps the last frame in fixed storage, so the loop below measures the
// session and nothing else.
class CaptureLink : public obduck::link::Link {
public:
    const Address& local_address() const override {
        return address;
    }
    obduck::link::Status send(const Address& destination, const uint8_t* payload,
                              std::size_t length) override {
        last.source = address;
        last.destination = destination;
        last.length = length;
        std::memcpy(last.payload.data(), payload, length);
        return obduck::link::Status::OK;
    }
    void set_receive_handler(obduck::link::ReceiveHandler, void*) override {
    }

    Address address = HUB_MAC;
    Frame last;
};

OBDUCK_TEST(the_steady_state_send_and_receive_paths_allocate_nothing) {
    CaptureLink hub_link;
    CaptureLink peer_link;
    peer_link.address = PEER_MAC;
    MemoryEpochStore hub_store;
    MemoryEpochStore peer_store;
    NonceSequencer hub_sequencer;
    NonceSequencer peer_sequencer;
    hub_sequencer.begin_boot(hub_store);
    peer_sequencer.begin_boot(peer_store);

    // Configuration, including every key derivation, happens first.
    RadioSession hub(hub_link, hub_sequencer);
    RadioSession peer(peer_link, peer_sequencer);
    hub.configure(config_for(HUB_ADDRESS, keys().hub_id));
    peer.configure(config_for(PEER_ADDRESS, keys().peer_id));
    hub.add_peer(PEER_ADDRESS, PEER_MAC, keys().peer_id, keys().pair_root);
    peer.add_peer(HUB_ADDRESS, HUB_MAC, keys().hub_id, keys().pair_root);
    peer.set_diagnostic_foreign_key(keys().foreign_key);

    struct Counting : public Receiver {
        void on_rt(const RxMeta&, const RtReader& body) override {
            RtGroup group;
            body.group_at(0, group);
            values = values + group.values[0];
        }
        float values = 0.0f;
    };
    Counting counting;
    peer.set_receiver(&counting);

    const Sample sample = full_sample(77);
    const uint8_t request[16] = {1};

    g_allocations = 0;
    g_count_allocations = true;
    for (std::size_t index = 0; index < 500; index = index + 1) {
        hub.send_rt(sample.header, sample.groups, 3);
        peer.receive(hub_link.last);
        peer.receive(hub_link.last);
        Frame corrupted = hub_link.last;
        corrupted.payload[20] = static_cast<uint8_t>(corrupted.payload[20] ^ 0x01);
        peer.receive(corrupted);
        hub.send_project_beacon(project_beacon());
        peer.receive(hub_link.last);
        hub.send_ctl_frame(PEER_ADDRESS, request, sizeof(request));
        peer.receive(hub_link.last);
    }
    g_count_allocations = false;

    OBDUCK_CHECK_EQ(g_allocations, static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(peer.counters().accepted_rt, static_cast<uint32_t>(500));
    OBDUCK_CHECK_EQ(peer.counters().accepted_ctl, static_cast<uint32_t>(500));
    OBDUCK_CHECK_EQ(peer.counters().rejected_for(RejectReason::REPLAY), static_cast<uint32_t>(500));
    OBDUCK_CHECK_EQ(peer.counters().rejected_for(RejectReason::BAD_TAG), static_cast<uint32_t>(500));
}

uint32_t g_fake_cycles = 0;

uint32_t fake_clock() {
    g_fake_cycles = g_fake_cycles + 10;
    return g_fake_cycles;
}

OBDUCK_TEST(an_installed_cycle_clock_times_each_stage_of_send_and_receive) {
    Rig rig;
    rig.hub.set_cycle_clock(&fake_clock);
    rig.peer.set_cycle_clock(&fake_clock);
    send_sample(rig.hub, 1);
    rig.network.pump();

    OBDUCK_CHECK(rig.hub.last_tx_timing().encode_cycles > 0);
    OBDUCK_CHECK(rig.hub.last_tx_timing().protect_cycles > 0);
    OBDUCK_CHECK(rig.hub.last_tx_timing().link_cycles > 0);
    OBDUCK_CHECK(rig.peer_seen.last_open_cycles > 0);
    OBDUCK_CHECK(rig.peer_seen.last_decode_cycles > 0);
}

OBDUCK_TEST(every_reject_reason_has_a_distinct_stable_name) {
    std::vector<std::string> names;
    for (std::size_t index = 0; index < obduck::radio_session::REJECT_REASON_COUNT;
         index = index + 1) {
        const std::string name =
            obduck::radio_session::reject_reason_name(static_cast<RejectReason>(index));
        OBDUCK_CHECK(name != "UNKNOWN");
        for (const std::string& earlier : names) {
            OBDUCK_CHECK(earlier != name);
        }
        names.push_back(name);
    }
    OBDUCK_CHECK_EQ(std::string(obduck::radio_session::reject_reason_name(RejectReason::BAD_TAG)),
                    std::string("BAD_TAG"));
}

}  // namespace
