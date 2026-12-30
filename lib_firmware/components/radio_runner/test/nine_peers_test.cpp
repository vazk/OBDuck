// Nine pairwise peers, a full table, on a Hub-shaped and on a Bridge-shaped device (V1-B1).
//
// In V1 the Hub pairs with the Bridge and up to eight Gauges, and the Bridge with the Hub and up
// to eight Gauges (D-032): nine peers each, radio_session::MAX_CTL_PEERS. Each test builds one
// such star over link_loopback. The centre holds nine peers; each peer holds the centre as its
// one peer; every device has its own session, ctl transport and radio runner, and its received
// frames reach the runner through a queue, as they do on a board. Peers are installed as the
// firmware installs them, through radio_runner::install_peer(), into a native table that allows
// as many encrypted peers as the centre's firmware gives ESP-NOW: the value its
// sdkconfig.defaults sets for CONFIG_ESP_WIFI_ESPNOW_MAX_ENCRYPT_NUM.
//
// The rules driven with nine peers at once: the table and its refusal of a tenth, a peer
// forgotten and installed again, D-109's open bound (8 streams per peer in any 2 s, each peer
// counted on its own), one frame in flight per link, and RT first (invariant 4).
//
// The keys are the committed test vectors' PUBLIC test pair root and device IDs, one byte
// changed per device and per edge. Nothing here is a provisioned key.

#include "obduck/radio_runner/radio_runner.hpp"

#include "obduck/link_loopback/link_loopback.hpp"
#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/json.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "obduck_test.hpp"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {

using obduck::crypto::AeadKey;
using obduck::ctl_transport::CloseCode;
using obduck::ctl_transport::Completion;
using obduck::ctl_transport::CtlTransport;
using obduck::ctl_transport::encode_data;
using obduck::ctl_transport::MAX_FRAGMENT_BYTES;
using obduck::ctl_transport::OpenStatus;
using obduck::ctl_transport::Reply;
using obduck::ctl_transport::Request;
using obduck::ctl_transport::Responder;
using obduck::ctl_transport::StreamSlot;
using obduck::link::Address;
using obduck::link::Frame;
using obduck::link::Received;
using obduck::link::Status;
using obduck::link_loopback::LoopbackLink;
using obduck::link_loopback::LoopbackNetwork;
using obduck::radio_runner::FrameSource;
using obduck::radio_runner::install_peer;
using obduck::radio_runner::InstallStatus;
using obduck::radio_runner::NativePeers;
using obduck::radio_runner::Publisher;
using obduck::radio_runner::RadioRunner;
using obduck::radio_runner::remove_peer;
using obduck::radio_session::MAX_CTL_PEERS;
using obduck::radio_session::PeerStatus;
using obduck::radio_session::RadioSession;
using obduck::radio_session::SendStatus;
using obduck::radio_session::SessionConfig;
using obduck::vectors::JsonValue;
using obduck::vectors::load_vector;
using obduck::wire::EpochLoad;
using obduck::wire::EpochStore;
using obduck::wire::NonceSequencer;

constexpr uint8_t HUB_ADDRESS = 0x01;
constexpr uint8_t BRIDGE_ADDRESS = 0x10;
constexpr uint8_t FIRST_GAUGE_ADDRESS = 0x20;
constexpr std::size_t GAUGES = 8;
// A tenth device, one Gauge past a full project.
constexpr uint8_t TENTH_ADDRESS = FIRST_GAUGE_ADDRESS + GAUGES;
// fw_hub's CTL_SLOTS: concurrent streams, every peer together.
constexpr std::size_t CENTRE_SLOTS = 4;
constexpr std::size_t PEER_SLOTS = 4;
constexpr uint64_t MS = 1000;
constexpr uint64_t RT_PERIOD_US = 16667;
constexpr uint8_t PLANE_RT = 0x01;
constexpr uint8_t PLANE_CTL = 0x02;
// ESP-IDF 5.5.5's own default: what a build whose sdkconfig.defaults sets nothing gets.
constexpr std::size_t IDF_DEFAULT_ENCRYPTED_PEERS = 7;
// A peer's own native table: never the limit under test.
constexpr std::size_t UNLIMITED = 1000;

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
    obduck::pair_keys::DeviceId device_id = {};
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
        loaded.device_id = fixed_from_hex<16>(kdf.at("inputs").at("low_id_hex").as_string());
        loaded.pair_root = fixed_from_hex<32>(kdf.at("inputs").at("pair_root_hex").as_string());
        done = true;
    }
    return loaded;
}

obduck::pair_keys::DeviceId device_id_for(uint8_t address) {
    obduck::pair_keys::DeviceId id = keys().device_id;
    id[15] = static_cast<uint8_t>(id[15] ^ address);
    return id;
}

// One root per edge, the same from either end.
obduck::pair_keys::PairRoot edge_root(uint8_t one, uint8_t other) {
    obduck::pair_keys::PairRoot root = keys().pair_root;
    root[0] = static_cast<uint8_t>(root[0] ^ (one < other ? one : other));
    root[1] = static_cast<uint8_t>(root[1] ^ (one < other ? other : one));
    return root;
}

Address mac_for(uint8_t address) {
    return Address{{0x02, 0x00, 0x00, 0x00, 0x5a, address}};
}

// What a firmware application's sdkconfig.defaults sets for ESP-NOW's encrypted peers, read
// from the file its build reads; ESP-IDF's default when it sets nothing.
std::size_t encrypted_peer_limit(const std::string& application) {
    const std::string path = std::string(obduck::vectors::testvectors_directory()) + "/../../" +
                             application + "/sdkconfig.defaults";
    std::ifstream file(path);
    if (!file) {
        std::abort();
    }
    const std::string key = "CONFIG_ESP_WIFI_ESPNOW_MAX_ENCRYPT_NUM=";
    std::string line;
    while (std::getline(file, line)) {
        if (line.compare(0, key.size(), key) == 0) {
            return static_cast<std::size_t>(std::strtoul(line.c_str() + key.size(), nullptr, 10));
        }
    }
    return IDF_DEFAULT_ENCRYPTED_PEERS;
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

uint32_t next_random(void* context) {
    uint32_t* state = static_cast<uint32_t*>(context);
    *state = *state * 1664525u + 1013904223u;
    return *state;
}

std::vector<uint8_t> pattern(std::size_t length, uint8_t seed) {
    std::vector<uint8_t> bytes(length);
    for (std::size_t index = 0; index < length; ++index) {
        bytes[index] = static_cast<uint8_t>(seed + 31 * index + (index >> 8));
    }
    return bytes;
}

// ESP-NOW's native peer table, refusing a new peer past its encrypted limit as the driver does.
class NativeTable : public NativePeers {
public:
    explicit NativeTable(std::size_t encrypted_limit) : limit(encrypted_limit) {
    }

    bool add_native_peer(const Address& mac, const uint8_t* lmk) override {
        if (table.count(mac) == 0 && table.size() >= limit) {
            refusals = refusals + 1;
            return false;
        }
        std::array<uint8_t, 16> copy = {};
        std::memcpy(copy.data(), lmk, copy.size());
        table[mac] = copy;
        return true;
    }

    void remove_native_peer(const Address& mac) override {
        table.erase(mac);
    }

    std::size_t limit;
    std::map<Address, std::array<uint8_t, 16>> table;
    int refusals = 0;
};

// A loopback link that notes every frame it is handed: its plane, how many of this link's
// frames were still in flight at that moment, and the runner cycle it left in.
class TappedLink : public obduck::link::Link {
public:
    struct Sent {
        uint8_t plane = 0;
        uint32_t in_flight_before = 0;
        uint32_t cycle = 0;
    };

    TappedLink(LoopbackNetwork& network, const Address& address) : inner_(network, address) {
    }

    const Address& local_address() const override {
        return inner_.local_address();
    }

    Status send(const Address& destination, const uint8_t* payload, std::size_t length) override {
        Sent sent;
        sent.plane = length > 5 ? payload[5] : 0;
        sent.in_flight_before = inner_.frames_in_flight();
        sent.cycle = cycle;
        log.push_back(sent);
        return inner_.send(destination, payload, length);
    }

    void set_receive_handler(obduck::link::ReceiveHandler handler, void* context) override {
        inner_.set_receive_handler(handler, context);
    }

    uint32_t frames_in_flight() const override {
        return inner_.frames_in_flight();
    }

    void forget_frame_in_flight() override {
        inner_.forget_frame_in_flight();
    }

    std::vector<Sent> log;
    uint32_t cycle = 0;

private:
    LoopbackLink inner_;
};

struct QueueSource : public FrameSource {
    bool take(Received& out) override {
        if (frames.empty()) {
            return false;
        }
        out = frames.front();
        frames.pop_front();
        return true;
    }

    std::deque<Received> frames;
};

// Answers with the request's own bytes, and notes who asked.
struct Echo : public Responder {
    void on_request(const Request& request, Reply& reply) override {
        requests = requests + 1;
        by_peer[request.peer->logical_address] += 1;
        std::memcpy(reply.buffer(), request.message, request.length);
        reply.respond(request.length);
    }

    int requests = 0;
    std::map<uint8_t, int> by_peer;
};

// The Hub's RT duty: one frame every 1/60 s, sent in the cycle it falls due.
struct RtEvery : public Publisher {
    bool publish_due(uint64_t now_us) override {
        if (now_us < next_us) {
            return false;
        }
        next_us = next_us + RT_PERIOD_US;
        due = due + 1;
        const uint8_t body[9] = {1, 1, 0, 0, 0, 0, 0, 0, 0};
        const bool sent = session->send_rt_body(body, sizeof(body)) == SendStatus::OK;
        sent_count = sent_count + (sent ? 1 : 0);
        return sent;
    }

    RadioSession* session = nullptr;
    uint64_t next_us = 0;
    uint32_t due = 0;
    uint32_t sent_count = 0;
};

// What an initiator was told, once per stream.
struct Outcome {
    int calls = 0;
    uint16_t code = 0xFFFF;
    std::vector<uint8_t> response;
    uint64_t closed_at_us = 0;

    bool done() const {
        return calls > 0;
    }

    bool complete() const {
        return calls == 1 && code == static_cast<uint16_t>(CloseCode::COMPLETE);
    }

    void reset() {
        *this = Outcome();
    }

    static void record(void* context, const Completion& completion) {
        Outcome* outcome = static_cast<Outcome*>(context);
        outcome->calls = outcome->calls + 1;
        outcome->code = completion.code;
        outcome->response.assign(completion.response,
                                 completion.response + completion.response_length);
        outcome->closed_at_us = completion.closed_at_us;
    }
};

uint16_t code_of(CloseCode code) {
    return static_cast<uint16_t>(code);
}

// One device: link, sequencer, session, transport and runner, as a board wires them.
struct Device {
    Device(LoopbackNetwork& network, uint8_t own_address, std::size_t slot_count,
           std::size_t native_limit)
        : address(own_address),
          link(network, mac_for(own_address)),
          slots(slot_count),
          ctl(session, slots.data(), slots.size()),
          native(native_limit),
          random(static_cast<uint32_t>(own_address) * 7919u + 1u) {
        SessionConfig config;
        config.own_address = own_address;
        config.project_id = keys().project_id;
        config.own_device_id = device_id_for(own_address);
        config.broadcast_key = keys().broadcast_key;
        session.configure(config);
        // configure() hands received frames straight to the session; a board queues them for
        // the radio task instead (D-080), and so does this.
        link.set_receive_handler(&Device::arrived, this);
        sequencer.begin_boot(store);
        ctl.set_random(&next_random, &random);
        ctl.set_responder(&echo);
        runner.set_transport(&ctl);
    }

    static void arrived(void* context, const Frame& frame) {
        Device* device = static_cast<Device*>(context);
        Received item;
        item.frame = frame;
        item.arrival_us = static_cast<int64_t>(device->now);
        device->source.frames.push_back(item);
    }

    InstallStatus install(uint8_t peer_address, PeerStatus* why = nullptr) {
        return install_peer(session, native, peer_address, mac_for(peer_address),
                            device_id_for(peer_address), edge_root(address, peer_address), why);
    }

    OpenStatus ask(uint8_t peer_address, const std::vector<uint8_t>& message, Outcome& outcome) {
        outcome.reset();
        return ctl.request(peer_address, message.data(), message.size(), false, &Outcome::record,
                           &outcome, now);
    }

    uint8_t address;
    TappedLink link;
    MemoryEpochStore store;
    NonceSequencer sequencer;
    RadioSession session{link, sequencer};
    std::vector<StreamSlot> slots;
    CtlTransport ctl;
    QueueSource source;
    RadioRunner runner{session, source};
    NativeTable native;
    Echo echo;
    uint32_t random;
    uint64_t now = 0;
};

enum class Shape { HUB, BRIDGE };

const char* shape_name(Shape shape) {
    return shape == Shape::HUB ? "Hub" : "Bridge";
}

// A centre with nine peers, each of which has the centre as its one peer.
struct Star {
    explicit Star(Shape shape, std::size_t centre_slots = CENTRE_SLOTS)
        : centre(network, shape == Shape::HUB ? HUB_ADDRESS : BRIDGE_ADDRESS, centre_slots,
                 encrypted_peer_limit(shape == Shape::HUB ? "fw_hub" : "fw_bridge")) {
        std::vector<uint8_t> addresses;
        addresses.push_back(shape == Shape::HUB ? BRIDGE_ADDRESS : HUB_ADDRESS);
        for (std::size_t index = 0; index < GAUGES; ++index) {
            addresses.push_back(static_cast<uint8_t>(FIRST_GAUGE_ADDRESS + index));
        }
        for (const uint8_t address : addresses) {
            peers.push_back(std::make_unique<Device>(network, address, PEER_SLOTS, UNLIMITED));
        }
    }

    // Every edge from both ends. True when all eighteen installs succeeded.
    bool install_all() {
        bool all = true;
        for (const std::unique_ptr<Device>& peer : peers) {
            all = all && centre.install(peer->address) == InstallStatus::OK;
            all = all && peer->install(centre.address) == InstallStatus::OK;
        }
        return all;
    }

    Device& peer(std::size_t index) {
        return *peers[index];
    }

    // One millisecond: what the medium carried arrives, then every runner takes one cycle.
    void step() {
        now = now + MS;
        network.pump();
        cycle(centre);
        for (const std::unique_ptr<Device>& peer : peers) {
            cycle(*peer);
        }
    }

    void cycle(Device& device) {
        device.now = now;
        device.link.cycle = device.link.cycle + 1;
        device.runner.run_once(now);
    }

    void settle(uint64_t duration_us) {
        const uint64_t end = now + duration_us;
        while (now < end) {
            step();
        }
    }

    uint64_t now = 0;
    LoopbackNetwork network;
    Device centre;
    std::vector<std::unique_ptr<Device>> peers;
};

}  // namespace

// --- The table ------------------------------------------------------------------------------

namespace {

void check_nine_installed_and_a_tenth_refused(Shape shape) {
    std::fprintf(stderr, "  %s\n", shape_name(shape));
    Star star(shape);
    // All nine install, in the session and in a native table as large as the firmware gives
    // ESP-NOW.
    OBDUCK_CHECK(star.install_all());
    OBDUCK_CHECK_EQ(star.centre.native.refusals, 0);
    OBDUCK_CHECK_EQ(star.peers.size(), MAX_CTL_PEERS);
    OBDUCK_CHECK_EQ(star.centre.native.table.size(), MAX_CTL_PEERS);
    OBDUCK_CHECK(star.centre.native.limit >= MAX_CTL_PEERS);

    // Each edge has keys of its own (D-032: a different LMK per edge).
    std::set<std::array<uint8_t, 16>> lmks;
    std::set<AeadKey> tx_keys;
    for (const std::unique_ptr<Device>& peer : star.peers) {
        const obduck::radio_session::Peer* held = star.centre.session.find_peer(peer->address);
        OBDUCK_CHECK(held != nullptr);
        OBDUCK_CHECK(held->mac == mac_for(peer->address));
        OBDUCK_CHECK(star.centre.native.table.at(held->mac) == held->lmk);
        lmks.insert(held->lmk);
        tx_keys.insert(held->tx_key);
    }
    OBDUCK_CHECK_EQ(lmks.size(), MAX_CTL_PEERS);
    OBDUCK_CHECK_EQ(tx_keys.size(), MAX_CTL_PEERS);

    // A tenth is refused by the session, and the native table is left as it was.
    PeerStatus why = PeerStatus::OK;
    OBDUCK_CHECK(star.centre.install(TENTH_ADDRESS, &why) == InstallStatus::REFUSED_BY_SESSION);
    OBDUCK_CHECK(why == PeerStatus::TABLE_FULL);
    OBDUCK_CHECK(star.centre.session.find_peer(TENTH_ADDRESS) == nullptr);
    OBDUCK_CHECK_EQ(star.centre.native.table.size(), MAX_CTL_PEERS);
    OBDUCK_CHECK_EQ(star.centre.native.table.count(mac_for(TENTH_ADDRESS)),
                    static_cast<std::size_t>(0));
}

}  // namespace

OBDUCK_TEST(a_hub_and_a_bridge_each_hold_nine_peers_and_refuse_a_tenth) {
    check_nine_installed_and_a_tenth_refused(Shape::HUB);
    check_nine_installed_and_a_tenth_refused(Shape::BRIDGE);
}

namespace {

// The two refusals a caller meets when nine peers crowd four slots, and asks again after: no
// slot (BUSY), and a peer's memory of the streams those refusals closed (RATE_LIMITED, D-109;
// a stream counts against the bound in both directions together).
bool retried(uint16_t code) {
    return code == code_of(CloseCode::BUSY) || code == code_of(CloseCode::RATE_LIMITED);
}

void check_nine_asking_at_once(Shape shape) {
    std::fprintf(stderr, "  %s\n", shape_name(shape));
    Star star(shape);
    OBDUCK_CHECK(star.install_all());

    // Every peer asks the centre at once, and the centre asks every peer. The centre has the
    // Hub's four slots, so some find none: told BUSY, explicitly, they ask again once their
    // open bound allows. Every stream ends COMPLETE or with one of those two refusals.
    Outcome to_centre[MAX_CTL_PEERS];
    Outcome from_centre[MAX_CTL_PEERS];
    bool up_open[MAX_CTL_PEERS] = {};
    bool down_open[MAX_CTL_PEERS] = {};
    int busy = 0;
    int other = 0;
    const uint64_t start = star.now;
    bool all_done = false;
    while (!all_done && star.now - start < 6000 * MS) {
        all_done = true;
        for (std::size_t index = 0; index < MAX_CTL_PEERS; ++index) {
            Device& peer = star.peer(index);
            if (up_open[index] && to_centre[index].done() && !to_centre[index].complete()) {
                up_open[index] = false;
                busy = busy + (to_centre[index].code == code_of(CloseCode::BUSY) ? 1 : 0);
                other = other + (retried(to_centre[index].code) ? 0 : 1);
            }
            if (down_open[index] && from_centre[index].done() && !from_centre[index].complete()) {
                down_open[index] = false;
                other = other + (retried(from_centre[index].code) ? 0 : 1);
            }
            if (!up_open[index]) {
                const OpenStatus status = peer.ask(star.centre.address,
                                                   pattern(20, static_cast<uint8_t>(index)),
                                                   to_centre[index]);
                OBDUCK_CHECK(status == OpenStatus::OK || status == OpenStatus::RATE_LIMITED);
                up_open[index] = status == OpenStatus::OK;
            }
            if (!down_open[index]) {
                const OpenStatus status =
                    star.centre.ask(peer.address, pattern(30, static_cast<uint8_t>(0x80 + index)),
                                    from_centre[index]);
                OBDUCK_CHECK(status == OpenStatus::OK || status == OpenStatus::BUSY ||
                             status == OpenStatus::RATE_LIMITED);
                down_open[index] = status == OpenStatus::OK;
            }
            all_done = all_done && to_centre[index].complete() && from_centre[index].complete();
        }
        star.step();
    }
    std::fprintf(stderr, "    %d told BUSY and asked again, in %llu ms\n", busy,
                 static_cast<unsigned long long>((star.now - start) / MS));
    for (std::size_t index = 0; index < MAX_CTL_PEERS; ++index) {
        // Each got its own answer: nothing crossed between edges.
        OBDUCK_CHECK(to_centre[index].complete());
        OBDUCK_CHECK(to_centre[index].response == pattern(20, static_cast<uint8_t>(index)));
        OBDUCK_CHECK(from_centre[index].complete());
        OBDUCK_CHECK(from_centre[index].response ==
                     pattern(30, static_cast<uint8_t>(0x80 + index)));
        OBDUCK_CHECK_EQ(star.centre.echo.by_peer[star.peer(index).address], 1);
        OBDUCK_CHECK_EQ(star.peer(index).echo.requests, 1);
    }
    OBDUCK_CHECK(busy > 0);
    OBDUCK_CHECK_EQ(other, 0);
    OBDUCK_CHECK_EQ(star.centre.ctl.peers_known(), MAX_CTL_PEERS);
    OBDUCK_CHECK_EQ(star.centre.session.counters().rejected_total(), 0u);
}

}  // namespace

OBDUCK_TEST(nine_peers_asking_at_once_are_each_answered_and_those_without_a_slot_told_busy) {
    check_nine_asking_at_once(Shape::HUB);
    check_nine_asking_at_once(Shape::BRIDGE);
}

namespace {

// The centre opens streams to `peer` until its open bound refuses one. Returns how many it
// opened, each run to its end; `first_closed_out` is when the first of them closed.
int open_until_refused(Star& star, Device& peer, uint64_t& first_closed_out) {
    int opened = 0;
    first_closed_out = 0;
    while (opened < 20 && star.now < 10000 * MS) {
        Outcome outcome;
        const OpenStatus status = star.centre.ask(peer.address, pattern(10, 1), outcome);
        if (status != OpenStatus::OK) {
            return status == OpenStatus::RATE_LIMITED ? opened : -1;
        }
        const uint64_t start = star.now;
        while (!outcome.done() && star.now - start < 600 * MS) {
            star.step();
        }
        if (!outcome.complete()) {
            return -1;
        }
        first_closed_out = opened == 0 ? outcome.closed_at_us : first_closed_out;
        opened = opened + 1;
    }
    return -1;
}

obduck::ctl_transport::PeerBootNonce boot_nonce(uint8_t fill) {
    obduck::ctl_transport::PeerBootNonce nonce = {};
    nonce.fill(fill);
    return nonce;
}

void check_forget_and_reinstall(Shape shape) {
    std::fprintf(stderr, "  %s\n", shape_name(shape));
    Star star(shape);
    OBDUCK_CHECK(star.install_all());
    const std::size_t leaving_index = 3;
    Device& leaving = star.peer(leaving_index);
    const uint8_t gone = leaving.address;
    for (const std::unique_ptr<Device>& peer : star.peers) {
        OBDUCK_CHECK(!star.centre.ctl.on_peer_boot_nonce(peer->address, boot_nonce(peer->address),
                                                         star.now, 0));
    }
    OBDUCK_CHECK_EQ(star.centre.ctl.peers_known(), MAX_CTL_PEERS);

    // A long exchange open with four peers, the leaving one among them.
    const std::size_t with[CENTRE_SLOTS] = {0, leaving_index, 5, 8};
    Outcome outcomes[CENTRE_SLOTS];
    for (std::size_t index = 0; index < CENTRE_SLOTS; ++index) {
        OBDUCK_CHECK(star.centre.ask(star.peer(with[index]).address, pattern(1000, 7),
                                     outcomes[index]) == OpenStatus::OK);
    }
    star.step();
    star.step();
    OBDUCK_CHECK_EQ(star.centre.ctl.open_streams(), CENTRE_SLOTS);

    // It leaves the roster: its stream ends CANCELLED, once, and its state goes with it. The
    // other eight keep theirs, and their streams run on.
    OBDUCK_CHECK(remove_peer(star.centre.session, star.centre.native, gone, &star.centre.ctl,
                             star.now));
    OBDUCK_CHECK_EQ(outcomes[1].calls, 1);
    OBDUCK_CHECK_EQ(outcomes[1].code, code_of(CloseCode::CANCELLED));
    OBDUCK_CHECK(star.centre.session.find_peer(gone) == nullptr);
    OBDUCK_CHECK_EQ(star.centre.native.table.size(), MAX_CTL_PEERS - 1);
    OBDUCK_CHECK_EQ(star.centre.ctl.peers_known(), MAX_CTL_PEERS - 1);
    obduck::ctl_transport::PeerBootNonce known = {};
    OBDUCK_CHECK(!star.centre.ctl.peer_boot_nonce(gone, known));
    for (const std::unique_ptr<Device>& peer : star.peers) {
        if (peer->address != gone) {
            OBDUCK_CHECK(star.centre.ctl.peer_boot_nonce(peer->address, known));
            OBDUCK_CHECK(known == boot_nonce(peer->address));
        }
    }
    Outcome refused;
    OBDUCK_CHECK(star.centre.ask(gone, pattern(10, 1), refused) == OpenStatus::UNKNOWN_PEER);
    star.settle(1000 * MS);
    for (std::size_t index = 0; index < CENTRE_SLOTS; ++index) {
        if (with[index] != leaving_index) {
            OBDUCK_CHECK(outcomes[index].complete());
            OBDUCK_CHECK(outcomes[index].response == pattern(1000, 7));
        }
    }
    OBDUCK_CHECK_EQ(outcomes[1].calls, 1);

    // The table holds nine peers, not the nine first named: a tenth now finds room, and the
    // one that left is then refused until the tenth goes.
    OBDUCK_CHECK(star.centre.install(TENTH_ADDRESS) == InstallStatus::OK);
    PeerStatus why = PeerStatus::OK;
    OBDUCK_CHECK(star.centre.install(gone, &why) == InstallStatus::REFUSED_BY_SESSION);
    OBDUCK_CHECK(why == PeerStatus::TABLE_FULL);
    OBDUCK_CHECK(remove_peer(star.centre.session, star.centre.native, TENTH_ADDRESS,
                             &star.centre.ctl, star.now));

    // Installed again, it is a fresh peer: its first boot nonce is learned, not a restart, and
    // it answers.
    OBDUCK_CHECK(star.centre.install(gone) == InstallStatus::OK);
    OBDUCK_CHECK_EQ(star.centre.native.table.size(), MAX_CTL_PEERS);
    OBDUCK_CHECK(!star.centre.ctl.on_peer_boot_nonce(gone, boot_nonce(0xEE), star.now, 0));
    OBDUCK_CHECK_EQ(star.centre.ctl.peers_known(), MAX_CTL_PEERS);
    Outcome back;
    OBDUCK_CHECK(star.centre.ask(gone, pattern(40, 2), back) == OpenStatus::OK);
    star.settle(100 * MS);
    OBDUCK_CHECK(back.complete());
    OBDUCK_CHECK(back.response == pattern(40, 2));

    // Forgetting frees its open bound too. Once the stream cancelled above has timed out at the
    // peer, 2.5 s after it opened, and passed from the peer's memory, the centre uses the whole
    // bound. 1.7 s later the centre's bound still holds (2 s), while the peer's own memory of
    // those streams has passed (1.5 s). Once the peer is forgotten and installed again, the
    // centre may open eight more streams with it at once.
    star.settle(3000 * MS);
    uint64_t first_closed = 0;
    OBDUCK_CHECK_EQ(open_until_refused(star, leaving, first_closed),
                    static_cast<int>(obduck::ctl_transport::CLOSED_MEMORY_PER_PEER));
    while (star.now < first_closed + 1700 * MS) {
        star.step();
    }
    OBDUCK_CHECK(star.centre.ask(gone, pattern(10, 1), refused) == OpenStatus::RATE_LIMITED);
    OBDUCK_CHECK(remove_peer(star.centre.session, star.centre.native, gone, &star.centre.ctl,
                             star.now));
    OBDUCK_CHECK(star.centre.install(gone) == InstallStatus::OK);
    uint64_t again_first_closed = 0;
    OBDUCK_CHECK_EQ(open_until_refused(star, leaving, again_first_closed),
                    static_cast<int>(obduck::ctl_transport::CLOSED_MEMORY_PER_PEER));
}

}  // namespace

OBDUCK_TEST(one_of_nine_forgotten_ends_only_its_streams_and_comes_back_as_a_fresh_peer) {
    check_forget_and_reinstall(Shape::HUB);
    check_forget_and_reinstall(Shape::BRIDGE);
}

// --- D-109's open bound, nine peers at once ---------------------------------------------------

namespace {

void check_initiator_bound_per_peer(Shape shape) {
    std::fprintf(stderr, "  %s\n", shape_name(shape));
    Star star(shape);
    OBDUCK_CHECK(star.install_all());
    const std::size_t bound = obduck::ctl_transport::CLOSED_MEMORY_PER_PEER;

    // The centre opens eight streams with each of its nine peers, as fast as its four slots
    // let it: 72 streams in well under 2 s, none refused, because each peer is counted alone.
    Outcome outcomes[MAX_CTL_PEERS][obduck::ctl_transport::CLOSED_MEMORY_PER_PEER];
    std::size_t opened[MAX_CTL_PEERS] = {};
    int rate_limited = 0;
    uint64_t first_closed = 0;
    std::size_t total = 0;
    while (total < MAX_CTL_PEERS * bound && star.now < 2000 * MS) {
        for (std::size_t index = 0; index < MAX_CTL_PEERS; ++index) {
            if (opened[index] == bound) {
                continue;
            }
            const OpenStatus status = star.centre.ask(
                star.peer(index).address, pattern(10, static_cast<uint8_t>(index)),
                outcomes[index][opened[index]]);
            if (status == OpenStatus::OK) {
                opened[index] = opened[index] + 1;
                total = total + 1;
            }
            rate_limited = rate_limited + (status == OpenStatus::RATE_LIMITED ? 1 : 0);
        }
        star.step();
    }
    star.settle(100 * MS);
    for (std::size_t index = 0; index < MAX_CTL_PEERS; ++index) {
        OBDUCK_CHECK_EQ(opened[index], bound);
        for (std::size_t stream = 0; stream < bound; ++stream) {
            OBDUCK_CHECK(outcomes[index][stream].complete());
            first_closed = first_closed == 0 || outcomes[index][stream].closed_at_us < first_closed
                               ? outcomes[index][stream].closed_at_us
                               : first_closed;
        }
        OBDUCK_CHECK_EQ(star.peer(index).echo.requests, static_cast<int>(bound));
    }
    OBDUCK_CHECK_EQ(rate_limited, 0);
    OBDUCK_CHECK_EQ(star.centre.ctl.counters().requests_rate_limited, 0u);
    std::fprintf(stderr, "    %zu streams, the last closed %llu ms after the first\n", total,
                 static_cast<unsigned long long>((star.now - 100 * MS - first_closed) / MS));

    // Inside 2 s of the first close, a ninth with any peer is refused on the spot, each once.
    OBDUCK_CHECK(star.now < first_closed + 2000 * MS);
    for (std::size_t index = 0; index < MAX_CTL_PEERS; ++index) {
        Outcome refused;
        OBDUCK_CHECK(star.centre.ask(star.peer(index).address, pattern(10, 1), refused) ==
                     OpenStatus::RATE_LIMITED);
        OBDUCK_CHECK_EQ(refused.calls, 0);
    }
    OBDUCK_CHECK_EQ(star.centre.ctl.counters().requests_rate_limited,
                    static_cast<uint32_t>(MAX_CTL_PEERS));
}

void check_responder_bound_per_peer(Shape shape) {
    std::fprintf(stderr, "  %s\n", shape_name(shape));
    // Slots for two streams from every peer, so no OPEN finds the centre BUSY and every peer can
    // reach its bound.
    Star star(shape, 2 * MAX_CTL_PEERS);
    OBDUCK_CHECK(star.install_all());
    const std::size_t bound = obduck::ctl_transport::CLOSED_MEMORY_PER_PEER;

    // All nine open eight streams each with the centre at once, each keeping its own bound.
    Outcome outcomes[MAX_CTL_PEERS][obduck::ctl_transport::CLOSED_MEMORY_PER_PEER];
    std::size_t opened[MAX_CTL_PEERS] = {};
    std::size_t total = 0;
    while (total < MAX_CTL_PEERS * bound && star.now < 2000 * MS) {
        for (std::size_t index = 0; index < MAX_CTL_PEERS; ++index) {
            Device& peer = star.peer(index);
            if (opened[index] == bound) {
                continue;
            }
            const OpenStatus status = peer.ask(star.centre.address,
                                               pattern(10, static_cast<uint8_t>(index)),
                                               outcomes[index][opened[index]]);
            OBDUCK_CHECK(status == OpenStatus::OK || status == OpenStatus::BUSY);
            if (status == OpenStatus::OK) {
                opened[index] = opened[index] + 1;
                total = total + 1;
            }
        }
        star.step();
    }
    star.settle(100 * MS);
    for (std::size_t index = 0; index < MAX_CTL_PEERS; ++index) {
        OBDUCK_CHECK_EQ(opened[index], bound);
        for (std::size_t stream = 0; stream < bound; ++stream) {
            OBDUCK_CHECK(outcomes[index][stream].complete());
        }
        OBDUCK_CHECK_EQ(star.centre.echo.by_peer[star.peer(index).address],
                        static_cast<int>(bound));
    }
    // A peer that keeps the bound is never refused, whatever the other eight do.
    OBDUCK_CHECK_EQ(star.centre.ctl.counters().opens_rate_limited, 0u);
    OBDUCK_CHECK_EQ(star.centre.ctl.counters().closed_with(CloseCode::RATE_LIMITED), 0u);

    // One that ignores it, with a hand-written ninth OPEN, is refused RATE_LIMITED, and only it.
    Device& rogue = star.peer(4);
    uint8_t frame[MAX_FRAGMENT_BYTES] = {};
    const std::vector<uint8_t> data = pattern(10, 9);
    const uint16_t stream_id = 0x8321;
    OBDUCK_CHECK(rogue.session.send_ctl_frame(
                     star.centre.address, frame,
                     encode_data(frame, sizeof(frame), stream_id, 0, 1, true, false, data.data(),
                                 data.size())) == SendStatus::OK);
    star.settle(20 * MS);
    OBDUCK_CHECK_EQ(star.centre.ctl.counters().opens_rate_limited, 1u);
    OBDUCK_CHECK_EQ(star.centre.echo.by_peer[rogue.address], static_cast<int>(bound));
    OBDUCK_CHECK_EQ(star.centre.echo.requests, static_cast<int>(MAX_CTL_PEERS * bound));
}

}  // namespace

OBDUCK_TEST(the_open_bound_counts_each_of_nine_peers_alone_when_this_side_opens) {
    check_initiator_bound_per_peer(Shape::HUB);
    check_initiator_bound_per_peer(Shape::BRIDGE);
}

OBDUCK_TEST(the_open_bound_counts_each_of_nine_peers_alone_when_they_open) {
    check_responder_bound_per_peer(Shape::HUB);
    check_responder_bound_per_peer(Shape::BRIDGE);
}

// --- One frame in flight and RT first, nine peers busy --------------------------------------

namespace {

struct LinkFindings {
    uint32_t rt = 0;
    uint32_t ctl = 0;
    // ctl frames handed over while one of the link's frames was still in flight.
    uint32_t ctl_behind_a_frame = 0;
    uint32_t most_in_flight_under_rt = 0;
    // RT frames that left after a ctl frame in the same runner cycle.
    uint32_t rt_after_ctl = 0;
    uint32_t most_ctl_between_rt = 0;
};

LinkFindings read_link(const TappedLink& link) {
    LinkFindings found;
    uint32_t cycle = 0;
    bool ctl_this_cycle = false;
    uint32_t since_rt = 0;
    for (const TappedLink::Sent& sent : link.log) {
        if (sent.cycle != cycle) {
            cycle = sent.cycle;
            ctl_this_cycle = false;
        }
        if (sent.plane == PLANE_RT) {
            found.rt = found.rt + 1;
            found.rt_after_ctl = found.rt_after_ctl + (ctl_this_cycle ? 1 : 0);
            if (sent.in_flight_before > found.most_in_flight_under_rt) {
                found.most_in_flight_under_rt = sent.in_flight_before;
            }
            since_rt = 0;
        } else if (sent.plane == PLANE_CTL) {
            found.ctl = found.ctl + 1;
            found.ctl_behind_a_frame += sent.in_flight_before != 0 ? 1 : 0;
            ctl_this_cycle = true;
            since_rt = since_rt + 1;
            if (found.rt > 0 && since_rt > found.most_ctl_between_rt) {
                found.most_ctl_between_rt = since_rt;
            }
        }
    }
    return found;
}

}  // namespace

OBDUCK_TEST(with_nine_peers_busy_rt_leaves_first_and_each_link_has_one_frame_in_flight) {
    // The Hub publishes RT at 60 Hz for four seconds while all nine of its peers ask it, each
    // again 100 ms after its last answer, and it keeps two longer requests of its own going, to
    // each peer in turn: more ctl than D-109's cap lets out. (Asked with no pause, nine peers
    // crowd the Hub's four slots and some go unanswered for seconds: BUSY promises a peer no
    // turn, and nothing here does either.)
    constexpr uint64_t UP_PAUSE_US = 100 * MS;
    Star star(Shape::HUB);
    OBDUCK_CHECK(star.install_all());
    RtEvery rt;
    rt.session = &star.centre.session;
    star.centre.runner.set_publisher(&rt);

    Outcome up[MAX_CTL_PEERS];
    Outcome down[MAX_CTL_PEERS];
    bool up_open[MAX_CTL_PEERS] = {};
    bool down_open[MAX_CTL_PEERS] = {};
    int up_complete[MAX_CTL_PEERS] = {};
    int down_complete[MAX_CTL_PEERS] = {};
    uint64_t up_after[MAX_CTL_PEERS] = {};
    std::map<uint16_t, int> not_complete;
    std::size_t downs_open = 0;
    std::size_t next_down = 0;
    std::size_t most_open = 0;
    while (star.now < 4000 * MS) {
        for (std::size_t index = 0; index < MAX_CTL_PEERS; ++index) {
            if (up_open[index] && up[index].done()) {
                up_open[index] = false;
                up_after[index] = star.now + UP_PAUSE_US;
                up_complete[index] += up[index].complete() ? 1 : 0;
                not_complete[up[index].code] += up[index].complete() ? 0 : 1;
            }
            if (down_open[index] && down[index].done()) {
                down_open[index] = false;
                downs_open = downs_open - 1;
                down_complete[index] += down[index].complete() ? 1 : 0;
                not_complete[down[index].code] += down[index].complete() ? 0 : 1;
            }
            if (!up_open[index] && star.now >= up_after[index]) {
                up_open[index] = star.peer(index).ask(star.centre.address,
                                                      pattern(20, static_cast<uint8_t>(index)),
                                                      up[index]) == OpenStatus::OK;
            }
        }
        if (downs_open < 2 && !down_open[next_down]) {
            if (star.centre.ask(star.peer(next_down).address, pattern(600, 3), down[next_down]) ==
                OpenStatus::OK) {
                down_open[next_down] = true;
                downs_open = downs_open + 1;
            }
            next_down = (next_down + 1) % MAX_CTL_PEERS;
        } else if (downs_open < 2) {
            next_down = (next_down + 1) % MAX_CTL_PEERS;
        }
        star.step();
        most_open = star.centre.ctl.open_streams() > most_open ? star.centre.ctl.open_streams()
                                                               : most_open;
    }
    // Under that load a stream that does not complete is refused or times out, explicitly.
    for (const auto& entry : not_complete) {
        if (entry.second > 0) {
            std::fprintf(stderr, "  %d streams closed %s\n", entry.second,
                         obduck::ctl_transport::close_code_name(entry.first));
            OBDUCK_CHECK(retried(entry.first) || entry.first == code_of(CloseCode::TIMEOUT));
        }
    }

    const LinkFindings hub = read_link(star.centre.link);
    std::fprintf(stderr, "  Hub: %u RT, %u ctl; most ctl between two RT %u\n", hub.rt, hub.ctl,
                 hub.most_ctl_between_rt);
    for (std::size_t index = 0; index < MAX_CTL_PEERS; ++index) {
        std::fprintf(stderr, "  peer 0x%02x: %d asked of the Hub, %d asked by it\n",
                     star.peer(index).address, up_complete[index], down_complete[index]);
    }
    // Every due RT frame left in its own cycle, before any ctl of that cycle (invariant 4).
    OBDUCK_CHECK_EQ(rt.sent_count, rt.due);
    OBDUCK_CHECK(rt.due >= 239u);
    OBDUCK_CHECK_EQ(hub.rt, rt.sent_count);
    OBDUCK_CHECK_EQ(hub.rt_after_ctl, 0u);
    // RT waits behind one ctl frame at most; ctl never goes while any frame is in flight.
    OBDUCK_CHECK(hub.most_in_flight_under_rt <= 1u);
    OBDUCK_CHECK_EQ(hub.ctl_behind_a_frame, 0u);
    // D-109's cap: one ctl frame per RT frame after a burst of four.
    OBDUCK_CHECK(hub.ctl <= hub.rt + 4u);
    OBDUCK_CHECK(hub.most_ctl_between_rt <= 4u);
    OBDUCK_CHECK(star.centre.ctl.counters().budget_waits > 0u);
    OBDUCK_CHECK(star.centre.ctl.counters().link_waits > 0u);
    OBDUCK_CHECK_EQ(most_open, CENTRE_SLOTS);

    // Each peer's link likewise holds one frame in flight, and every one of the nine edges did
    // real work both ways.
    for (std::size_t index = 0; index < MAX_CTL_PEERS; ++index) {
        const LinkFindings peer = read_link(star.peer(index).link);
        OBDUCK_CHECK(peer.ctl > 0u);
        OBDUCK_CHECK_EQ(peer.ctl_behind_a_frame, 0u);
        OBDUCK_CHECK(up_complete[index] > 0);
        OBDUCK_CHECK(down_complete[index] > 0);
    }
    OBDUCK_CHECK_EQ(star.centre.session.counters().rejected_total(), 0u);
}
