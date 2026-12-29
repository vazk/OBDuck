// The radio runner's order (received frames, RT, then ctl) and the transactional peer install.
//
// Each side sends into a recording link, so a test sees the exact order frames would leave in.
// The keys are the committed test vectors' PUBLIC test keys. Nothing here is a provisioned key.

#include "obduck/radio_runner/radio_runner.hpp"

#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/json.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "obduck_test.hpp"

#include <array>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <string>
#include <vector>

namespace {

using obduck::crypto::AeadKey;
using obduck::ctl_transport::CtlTransport;
using obduck::ctl_transport::encode_data;
using obduck::ctl_transport::MAX_FRAGMENT_BYTES;
using obduck::ctl_transport::Reply;
using obduck::ctl_transport::Request;
using obduck::ctl_transport::Responder;
using obduck::ctl_transport::StreamSlot;
using obduck::link::Address;
using obduck::link::Frame;
using obduck::link::Received;
using obduck::link::Status;
using obduck::radio_runner::FrameSource;
using obduck::radio_runner::install_peer;
using obduck::radio_runner::InstallStatus;
using obduck::radio_runner::MAX_FRAMES_PER_CYCLE;
using obduck::radio_runner::NativePeers;
using obduck::radio_runner::Publisher;
using obduck::radio_runner::RadioRunner;
using obduck::radio_runner::remove_peer;
using obduck::radio_session::Peer;
using obduck::radio_session::PeerStatus;
using obduck::radio_session::RadioSession;
using obduck::radio_session::Receiver;
using obduck::radio_session::RxMeta;
using obduck::radio_session::SendStatus;
using obduck::radio_session::SessionConfig;
using obduck::vectors::JsonValue;
using obduck::vectors::load_vector;
using obduck::wire::EpochLoad;
using obduck::wire::EpochStore;
using obduck::wire::NonceSequencer;

const Address HUB_MAC = {{0x44, 0xbd, 0x8d, 0x7c, 0x2e, 0x04}};
const Address GAUGE_MAC = {{0x28, 0x84, 0x85, 0xb0, 0x8a, 0xe4}};
constexpr uint8_t HUB_ADDRESS = 0x01;
constexpr uint8_t GAUGE_ADDRESS = 0x20;
constexpr std::size_t SLOTS = 4;
constexpr uint8_t PLANE_RT = 0x01;
constexpr uint8_t PLANE_CTL = 0x02;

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

struct TestKeys {
    AeadKey broadcast_key = {};
    obduck::beacon::ProjectId project_id = {};
    obduck::pair_keys::DeviceId hub_id = {};
    obduck::pair_keys::DeviceId gauge_id = {};
    obduck::pair_keys::PairRoot pair_root = {};
};

const TestKeys& keys() {
    static TestKeys loaded;
    static bool done = false;
    if (!done) {
        const JsonValue beacon = load_vector("radio_beacon_v1.json");
        const JsonValue kdf = load_vector("pair_root_kdf_v1.json");
        loaded.broadcast_key = fixed_from_hex<32>(beacon.at("broadcast_key_hex").as_string());
        loaded.project_id = fixed_from_hex<16>(
            beacon.at("project_beacon").at("fields").at("project_id_hex").as_string());
        loaded.hub_id = fixed_from_hex<16>(kdf.at("inputs").at("low_id_hex").as_string());
        loaded.gauge_id = fixed_from_hex<16>(kdf.at("inputs").at("high_id_hex").as_string());
        loaded.pair_root = fixed_from_hex<32>(kdf.at("inputs").at("pair_root_hex").as_string());
        done = true;
    }
    return loaded;
}

class MemoryEpochStore : public EpochStore {
public:
    EpochLoad load_epoch(uint16_t& epoch_out) override {
        if (!has_value) {
            return EpochLoad::NOT_FOUND;
        }
        epoch_out = stored;
        return EpochLoad::FOUND;
    }

    bool store_epoch(uint16_t epoch) override {
        stored = epoch;
        has_value = true;
        return true;
    }

    bool has_value = false;
    uint16_t stored = 0;
};

SessionConfig config_for(uint8_t own_address, const obduck::pair_keys::DeviceId& own_id) {
    SessionConfig config;
    config.own_address = own_address;
    config.project_id = keys().project_id;
    config.own_device_id = own_id;
    config.broadcast_key = keys().broadcast_key;
    return config;
}

uint32_t next_random(void* context) {
    uint32_t* state = static_cast<uint32_t*>(context);
    *state = *state * 1664525u + 1013904223u;
    return *state;
}

// Records every frame in the order it would leave.
class RecordingLink : public obduck::link::Link {
public:
    explicit RecordingLink(const Address& address) : address_(address) {
    }

    const Address& local_address() const override {
        return address_;
    }

    Status send(const Address& destination, const uint8_t* payload, std::size_t length) override {
        Frame frame;
        frame.source = address_;
        frame.destination = destination;
        frame.length = length;
        std::memcpy(frame.payload.data(), payload, length);
        sent.push_back(frame);
        if (reports_completion) {
            in_flight = in_flight + 1;
        }
        return Status::OK;
    }

    void set_receive_handler(obduck::link::ReceiveHandler, void*) override {
    }

    // With reports_completion, a frame stays in flight until complete_all(), as ESP-NOW's send
    // callback reports it.
    uint32_t frames_in_flight() const override {
        return in_flight;
    }

    void complete_all() {
        in_flight = 0;
    }

    std::vector<Frame> sent;
    bool reports_completion = false;
    uint32_t in_flight = 0;

private:
    Address address_;
};

struct ListSource : public FrameSource {
    bool take(Received& out) override {
        if (frames.empty()) {
            return false;
        }
        out = frames.front();
        frames.pop_front();
        return true;
    }

    void push(const Frame& frame, int64_t arrival_us) {
        Received item;
        item.frame = frame;
        item.arrival_us = arrival_us;
        frames.push_back(item);
    }

    std::deque<Received> frames;
};

// Sends one RT frame when told RT is due.
struct StubPublisher : public Publisher {
    bool publish_due(uint64_t) override {
        calls = calls + 1;
        if (!due) {
            return false;
        }
        due = false;
        const uint8_t body[9] = {1, 1, 0, 0, 0, 0, 0, 0, 0};
        return session->send_rt_body(body, sizeof(body)) == SendStatus::OK;
    }

    RadioSession* session = nullptr;
    bool due = false;
    int calls = 0;
};

struct Echo : public Responder {
    void on_request(const Request& request, Reply& reply) override {
        requests = requests + 1;
        std::memcpy(reply.buffer(), request.message, request.length);
        reply.respond(request.length);
    }

    int requests = 0;
};

struct Recorder : public Receiver {
    void on_rt(const RxMeta&, const obduck::wire::RtReader&) override {
        rt = rt + 1;
    }

    void on_ctl(const RxMeta&, const Peer&, const uint8_t*, std::size_t) override {
        ctl = ctl + 1;
    }

    int rt = 0;
    int ctl = 0;
};

uint8_t plane_of(const Frame& frame) {
    return frame.payload[5];
}

struct Rig {
    Rig() {
        hub.configure(config_for(HUB_ADDRESS, keys().hub_id));
        gauge.configure(config_for(GAUGE_ADDRESS, keys().gauge_id));
        hub.add_peer(GAUGE_ADDRESS, GAUGE_MAC, keys().gauge_id, keys().pair_root);
        gauge.add_peer(HUB_ADDRESS, HUB_MAC, keys().hub_id, keys().pair_root);
        hub_sequencer.begin_boot(hub_store);
        gauge_sequencer.begin_boot(gauge_store);
        hub_ctl.set_random(&next_random, &hub_random);
        gauge_ctl.set_random(&next_random, &gauge_random);
        hub_ctl.set_responder(&echo);
        hub_runner.set_transport(&hub_ctl);
        hub_runner.set_publisher(&publisher);
        hub_runner.set_receiver(&hub_seen);
        gauge_runner.set_transport(&gauge_ctl);
        publisher.session = &hub;
    }

    // Everything each side sent goes to the other's source.
    void carry(int64_t arrival_us) {
        for (const Frame& frame : gauge_link.sent) {
            hub_source.push(frame, arrival_us);
        }
        gauge_link.sent.clear();
        for (const Frame& frame : hub_link.sent) {
            gauge_source.push(frame, arrival_us);
        }
        hub_link.sent.clear();
    }

    // A ctl DATA frame from the Gauge for a stream the Hub has never heard of.
    void gauge_sends_unknown_stream(uint16_t stream_id) {
        uint8_t frame[MAX_FRAGMENT_BYTES] = {};
        const uint8_t data[4] = {1, 2, 3, 4};
        gauge.send_ctl_frame(HUB_ADDRESS, frame,
                             encode_data(frame, sizeof(frame), stream_id, 1, 2, false, false, data,
                                         sizeof(data)));
    }

    RecordingLink hub_link{HUB_MAC};
    RecordingLink gauge_link{GAUGE_MAC};
    MemoryEpochStore hub_store;
    MemoryEpochStore gauge_store;
    NonceSequencer hub_sequencer;
    NonceSequencer gauge_sequencer;
    RadioSession hub{hub_link, hub_sequencer};
    RadioSession gauge{gauge_link, gauge_sequencer};
    StreamSlot hub_slots[SLOTS];
    StreamSlot gauge_slots[SLOTS];
    CtlTransport hub_ctl{hub, hub_slots, SLOTS};
    CtlTransport gauge_ctl{gauge, gauge_slots, SLOTS};
    ListSource hub_source;
    ListSource gauge_source;
    RadioRunner hub_runner{hub, hub_source};
    RadioRunner gauge_runner{gauge, gauge_source};
    StubPublisher publisher;
    Echo echo;
    Recorder hub_seen;
    uint32_t hub_random = 7;
    uint32_t gauge_random = 11;
};

void ignore(void*, const obduck::ctl_transport::Completion&) {
}

}  // namespace

OBDUCK_TEST(rt_leaves_before_any_ctl_queued_for_the_same_cycle) {
    Rig rig;
    const uint8_t message[20] = {};
    OBDUCK_CHECK(rig.hub_ctl.request(GAUGE_ADDRESS, message, sizeof(message), false, &ignore,
                                     nullptr, 0) == obduck::ctl_transport::OpenStatus::OK);
    OBDUCK_CHECK(rig.hub_link.sent.empty());
    rig.publisher.due = true;
    rig.hub_runner.run_once(0);

    OBDUCK_CHECK_EQ(rig.hub_link.sent.size(), static_cast<std::size_t>(2));
    OBDUCK_CHECK_EQ(static_cast<int>(plane_of(rig.hub_link.sent[0])), static_cast<int>(PLANE_RT));
    OBDUCK_CHECK_EQ(static_cast<int>(plane_of(rig.hub_link.sent[1])), static_cast<int>(PLANE_CTL));
    OBDUCK_CHECK_EQ(rig.hub_runner.counters().rt_sent, 1u);
}

OBDUCK_TEST(a_reply_owed_to_a_frame_received_this_cycle_still_waits_for_rt) {
    Rig rig;
    const uint8_t message[20] = {9};
    rig.gauge_ctl.request(HUB_ADDRESS, message, sizeof(message), false, &ignore, nullptr, 0);
    rig.gauge_runner.run_once(0);
    rig.carry(500);

    rig.publisher.due = true;
    rig.hub_runner.run_once(1000);
    OBDUCK_CHECK_EQ(rig.echo.requests, 1);
    OBDUCK_CHECK_EQ(rig.hub_link.sent.size(), static_cast<std::size_t>(2));
    OBDUCK_CHECK_EQ(static_cast<int>(plane_of(rig.hub_link.sent[0])), static_cast<int>(PLANE_RT));
    OBDUCK_CHECK_EQ(static_cast<int>(plane_of(rig.hub_link.sent[1])), static_cast<int>(PLANE_CTL));
}

OBDUCK_TEST(with_no_rt_due_only_ctl_leaves) {
    Rig rig;
    const uint8_t message[20] = {};
    rig.hub_ctl.request(GAUGE_ADDRESS, message, sizeof(message), false, &ignore, nullptr, 0);
    rig.hub_runner.run_once(0);
    OBDUCK_CHECK_EQ(rig.publisher.calls, 1);
    OBDUCK_CHECK_EQ(rig.hub_link.sent.size(), static_cast<std::size_t>(1));
    OBDUCK_CHECK_EQ(static_cast<int>(plane_of(rig.hub_link.sent[0])), static_cast<int>(PLANE_CTL));
}

OBDUCK_TEST(at_most_eight_received_frames_are_handled_per_cycle) {
    Rig rig;
    const uint8_t body[9] = {1, 1, 0, 0, 0, 0, 0, 0, 0};
    for (int index = 0; index < 12; ++index) {
        OBDUCK_CHECK(rig.gauge.send_rt_body(body, sizeof(body)) == SendStatus::OK);
    }
    rig.carry(100);
    rig.hub_runner.run_once(1000);
    OBDUCK_CHECK_EQ(rig.hub_runner.counters().frames, static_cast<uint32_t>(MAX_FRAMES_PER_CYCLE));
    OBDUCK_CHECK_EQ(rig.hub_runner.counters().cycles_cut_short, 1u);
    OBDUCK_CHECK_EQ(rig.hub_source.frames.size(), static_cast<std::size_t>(4));
    OBDUCK_CHECK_EQ(rig.hub_seen.rt, 8);
    rig.hub_runner.run_once(2000);
    OBDUCK_CHECK_EQ(rig.hub_runner.counters().frames, 12u);
    OBDUCK_CHECK_EQ(rig.hub_seen.rt, 12);
}

OBDUCK_TEST(ctl_goes_to_the_transport_and_everything_else_to_the_devices_receiver) {
    Rig rig;
    const uint8_t message[20] = {};
    rig.gauge_ctl.request(HUB_ADDRESS, message, sizeof(message), false, &ignore, nullptr, 0);
    rig.gauge_runner.run_once(0);
    const uint8_t body[9] = {1, 1, 0, 0, 0, 0, 0, 0, 0};
    rig.gauge.send_rt_body(body, sizeof(body));
    rig.carry(100);
    rig.hub_runner.run_once(1000);
    OBDUCK_CHECK_EQ(rig.hub_ctl.counters().frames_received, 1u);
    OBDUCK_CHECK_EQ(rig.hub_seen.ctl, 0);
    OBDUCK_CHECK_EQ(rig.hub_seen.rt, 1);

    // With no transport, ctl goes to the device's receiver instead.
    RecordingLink link(HUB_MAC);
    MemoryEpochStore store;
    NonceSequencer sequencer;
    RadioSession session(link, sequencer);
    session.configure(config_for(HUB_ADDRESS, keys().hub_id));
    session.add_peer(GAUGE_ADDRESS, GAUGE_MAC, keys().gauge_id, keys().pair_root);
    ListSource source;
    RadioRunner runner(session, source);
    Recorder seen;
    runner.set_receiver(&seen);
    const uint8_t opaque[3] = {1, 2, 3};
    rig.gauge.send_ctl_frame(HUB_ADDRESS, opaque, sizeof(opaque));
    source.push(rig.gauge_link.sent.back(), 200);
    runner.run_once(2000);
    OBDUCK_CHECK_EQ(seen.ctl, 1);
}

OBDUCK_TEST(an_rt_send_adds_one_ctl_frame_to_the_budget_on_the_same_cycle) {
    for (int with_rt = 0; with_rt < 2; ++with_rt) {
        Rig rig;
        for (uint16_t stream = 0; stream < 8; ++stream) {
            rig.gauge_sends_unknown_stream(static_cast<uint16_t>(0x8100 + stream));
        }
        rig.carry(100);
        rig.hub_runner.run_once(0);
        // Eight bare CLOSE UNKNOWN_STREAM owed; the first budget lets four go.
        OBDUCK_CHECK_EQ(rig.hub_ctl.counters().frames_sent, 4u);
        rig.hub_link.sent.clear();

        rig.publisher.due = with_rt != 0;
        rig.hub_runner.run_once(5000);
        if (with_rt != 0) {
            // D-109: one ctl frame per RT frame while RT runs, never a fresh four.
            OBDUCK_CHECK_EQ(rig.hub_link.sent.size(), static_cast<std::size_t>(2));
            OBDUCK_CHECK_EQ(static_cast<int>(plane_of(rig.hub_link.sent[0])),
                            static_cast<int>(PLANE_RT));
            OBDUCK_CHECK_EQ(rig.hub_ctl.counters().frames_sent, 5u);
        } else {
            // 5 ms is too soon for the 1/60 s refill: nothing more leaves.
            OBDUCK_CHECK(rig.hub_link.sent.empty());
        }
    }
}

OBDUCK_TEST(rt_is_never_held_for_the_link_and_ctl_waits_for_its_last_frame) {
    // D-109: one frame in flight per link. A ctl frame goes only once the link has reported the
    // last frame done; RT goes when due whatever is in flight, so it waits behind one ctl frame
    // at most, and ctl never queues behind RT.
    Rig rig;
    rig.hub_link.reports_completion = true;
    for (uint16_t stream = 0; stream < 8; ++stream) {
        rig.gauge_sends_unknown_stream(static_cast<uint16_t>(0x8100 + stream));
    }
    rig.carry(100);
    rig.hub_runner.run_once(0);
    // Eight bare CLOSEs owed and budget for four: one leaves.
    OBDUCK_CHECK_EQ(rig.hub_link.sent.size(), static_cast<std::size_t>(1));
    rig.hub_runner.run_once(1000);
    OBDUCK_CHECK_EQ(rig.hub_link.sent.size(), static_cast<std::size_t>(1));

    rig.publisher.due = true;
    rig.hub_runner.run_once(2000);
    OBDUCK_CHECK_EQ(rig.hub_link.sent.size(), static_cast<std::size_t>(2));
    OBDUCK_CHECK_EQ(static_cast<int>(plane_of(rig.hub_link.sent[1])), static_cast<int>(PLANE_RT));

    // The ctl frame's report, but not RT's: ctl still waits.
    rig.hub_link.in_flight = 1;
    rig.hub_runner.run_once(3000);
    OBDUCK_CHECK_EQ(rig.hub_link.sent.size(), static_cast<std::size_t>(2));
    rig.hub_link.complete_all();
    rig.hub_runner.run_once(4000);
    OBDUCK_CHECK_EQ(rig.hub_link.sent.size(), static_cast<std::size_t>(3));
    OBDUCK_CHECK_EQ(static_cast<int>(plane_of(rig.hub_link.sent[2])), static_cast<int>(PLANE_CTL));
    OBDUCK_CHECK(rig.hub_ctl.counters().link_waits > 0u);
}

// --- Installing a peer in the session and the link together -------------------------------

namespace {

struct FakeNative : public NativePeers {
    bool add_native_peer(const Address& mac, const uint8_t* lmk) override {
        adds = adds + 1;
        if (refuse) {
            return false;
        }
        std::array<uint8_t, 16> copy = {};
        std::memcpy(copy.data(), lmk, copy.size());
        table[mac] = copy;
        if (sabotage != nullptr) {
            // Another installer gets there first, between the native add and the commit.
            sabotage->add_peer(GAUGE_ADDRESS, GAUGE_MAC, keys().gauge_id, keys().pair_root);
        }
        return true;
    }

    void remove_native_peer(const Address& mac) override {
        removes = removes + 1;
        table.erase(mac);
    }

    std::map<Address, std::array<uint8_t, 16>> table;
    bool refuse = false;
    RadioSession* sabotage = nullptr;
    int adds = 0;
    int removes = 0;
};

struct Lone {
    Lone() {
        session.configure(config_for(HUB_ADDRESS, keys().hub_id));
    }

    RecordingLink link{HUB_MAC};
    NonceSequencer sequencer;
    RadioSession session{link, sequencer};
};

}  // namespace

OBDUCK_TEST(a_link_that_refuses_the_native_peer_leaves_the_session_untouched) {
    Lone lone;
    FakeNative native;
    native.refuse = true;
    OBDUCK_CHECK(install_peer(lone.session, native, GAUGE_ADDRESS, GAUGE_MAC, keys().gauge_id,
                              keys().pair_root) == InstallStatus::REFUSED_BY_LINK);
    OBDUCK_CHECK(lone.session.find_peer(GAUGE_ADDRESS) == nullptr);
    OBDUCK_CHECK(native.table.empty());

    native.refuse = false;
    OBDUCK_CHECK(install_peer(lone.session, native, GAUGE_ADDRESS, GAUGE_MAC, keys().gauge_id,
                              keys().pair_root) == InstallStatus::OK);
    const Peer* peer = lone.session.find_peer(GAUGE_ADDRESS);
    OBDUCK_CHECK(peer != nullptr);
    OBDUCK_CHECK(native.table.count(GAUGE_MAC) == 1);
    OBDUCK_CHECK(peer != nullptr && native.table[GAUGE_MAC] == peer->lmk);
}

OBDUCK_TEST(a_duplicate_is_refused_before_the_link_is_touched) {
    Lone lone;
    FakeNative native;
    OBDUCK_CHECK(install_peer(lone.session, native, GAUGE_ADDRESS, GAUGE_MAC, keys().gauge_id,
                              keys().pair_root) == InstallStatus::OK);
    PeerStatus why = PeerStatus::OK;
    OBDUCK_CHECK(install_peer(lone.session, native, GAUGE_ADDRESS, GAUGE_MAC, keys().gauge_id,
                              keys().pair_root, &why) == InstallStatus::REFUSED_BY_SESSION);
    OBDUCK_CHECK(why == PeerStatus::DUPLICATE);
    OBDUCK_CHECK_EQ(native.adds, 1);
    OBDUCK_CHECK_EQ(native.table.size(), static_cast<std::size_t>(1));
}

OBDUCK_TEST(a_session_that_refuses_at_the_commit_has_the_native_peer_removed_again) {
    Lone lone;
    FakeNative native;
    native.sabotage = &lone.session;
    PeerStatus why = PeerStatus::OK;
    OBDUCK_CHECK(install_peer(lone.session, native, GAUGE_ADDRESS, GAUGE_MAC, keys().gauge_id,
                              keys().pair_root, &why) == InstallStatus::REFUSED_BY_SESSION);
    OBDUCK_CHECK(why == PeerStatus::DUPLICATE);
    OBDUCK_CHECK_EQ(native.adds, 1);
    OBDUCK_CHECK_EQ(native.removes, 1);
    OBDUCK_CHECK(native.table.empty());
}

namespace {

struct Ended {
    int calls = 0;
    uint16_t code = 0;

    static void record(void* context, const obduck::ctl_transport::Completion& completion) {
        Ended* ended = static_cast<Ended*>(context);
        ended->calls = ended->calls + 1;
        ended->code = completion.code;
    }
};

}  // namespace

OBDUCK_TEST(removing_a_peer_removes_it_from_the_session_the_link_and_the_transport) {
    Lone lone;
    FakeNative native;
    StreamSlot slots[2];
    CtlTransport transport(lone.session, slots, 2);
    uint32_t random_state = 3;
    transport.set_random(&next_random, &random_state);
    OBDUCK_CHECK(install_peer(lone.session, native, GAUGE_ADDRESS, GAUGE_MAC, keys().gauge_id,
                              keys().pair_root) == InstallStatus::OK);
    const uint8_t message[20] = {};
    Ended ended;
    OBDUCK_CHECK(transport.request(GAUGE_ADDRESS, message, sizeof(message), false, &Ended::record,
                                   &ended, 0) == obduck::ctl_transport::OpenStatus::OK);
    OBDUCK_CHECK_EQ(transport.peers_known(), static_cast<std::size_t>(1));

    OBDUCK_CHECK(remove_peer(lone.session, native, GAUGE_ADDRESS, &transport, 1000));
    OBDUCK_CHECK(lone.session.find_peer(GAUGE_ADDRESS) == nullptr);
    OBDUCK_CHECK(native.table.empty());
    // The transport's state for the peer goes too: its stream ends once, and nothing is kept.
    OBDUCK_CHECK_EQ(ended.calls, 1);
    OBDUCK_CHECK_EQ(ended.code, static_cast<uint16_t>(obduck::ctl_transport::CloseCode::CANCELLED));
    OBDUCK_CHECK_EQ(transport.open_streams(), static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(transport.peers_known(), static_cast<std::size_t>(0));
    OBDUCK_CHECK(!remove_peer(lone.session, native, GAUGE_ADDRESS, &transport, 2000));
    // A device with no transport passes none.
    OBDUCK_CHECK(install_peer(lone.session, native, GAUGE_ADDRESS, GAUGE_MAC, keys().gauge_id,
                              keys().pair_root) == InstallStatus::OK);
    OBDUCK_CHECK(remove_peer(lone.session, native, GAUGE_ADDRESS, nullptr, 3000));
}
