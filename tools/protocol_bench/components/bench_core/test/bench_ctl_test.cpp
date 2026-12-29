// The bench's ctl roles end to end: two boards' radio sessions, runners and transports on
// link_loopback, role A answering as the Hub and role B with echo only, each asking through
// the driver. What the driver prints is what bench.py reads, so the lines are what is checked.
//
// Below each session sits a model of ESP-NOW's native peer table. A unicast frame leaves only
// toward a MAC that has a native peer, as EspNowLink refuses any other, and arrives only when
// the receiver holds a native peer for the sender with the same LMK, which CCMP decryption
// needs. The PMK is not modelled: what a mismatch does is for the board run to observe (D-079).
//
// The keys are the committed test vectors' PUBLIC test keys, from the bench's corpus.

#include "obduck/bench/bench.hpp"
#include "obduck/bench/ctl_driver.hpp"
#include "obduck/bench/ctl_roles.hpp"
#include "obduck/bench/records.hpp"
#include "obduck/bench/vector_corpus.hpp"

#include "obduck/boot_identity/boot_identity.hpp"
#include "obduck/ctl_dispatch/client.hpp"
#include "obduck/ctl_dispatch/dispatcher.hpp"
#include "obduck/ctl_dispatch/envelope.hpp"
#include "obduck/link/lane_queues.hpp"
#include "obduck/link_loopback/link_loopback.hpp"
#include "obduck/radio_runner/radio_runner.hpp"
#include "obduck/radio_session/radio_session.hpp"

#include "obduck_test.hpp"

#include "control.pb.h"

#include <array>
#include <cstring>
#include <deque>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace bench = obduck::bench;
namespace corpus = obduck::bench::corpus;

using obduck::boot_identity::BootNonce;
using obduck::boot_identity::CommandTarget;
using obduck::ctl_dispatch::CtlClient;
using obduck::ctl_dispatch::CtlDispatcher;
using obduck::ctl_transport::CtlTransport;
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
using obduck::radio_runner::InstallStatus;
using obduck::radio_runner::Publisher;
using obduck::radio_runner::RadioRunner;
using obduck::radio_session::RadioSession;
using obduck::radio_session::Receiver;
using obduck::radio_session::RxMeta;
using obduck::radio_session::SendStatus;
using obduck::radio_session::SessionConfig;
using obduck::wire::EpochLoad;
using obduck::wire::EpochStore;
using obduck::wire::NonceSequencer;

using Fields = std::map<std::string, std::string>;

const Address A_MAC = {{0x44, 0xbd, 0x8d, 0x7c, 0x2e, 0x04}};
const Address B_MAC = {{0x28, 0x84, 0x85, 0xb0, 0x8a, 0xe4}};
const Address OTHER_MAC = {{0x28, 0x84, 0x85, 0x00, 0x00, 0x01}};

constexpr uint64_t MS = 1000;
constexpr std::size_t SLOTS = 4;
constexpr uint64_t RT_PERIOD_US = 16667;
const std::size_t ECHO_SIZES[] = {0, 64, 200, 211, 212, 600, 1024};

// bench.py's bound on any bench stream: 2 s + 100 ms for each of five fragments, and a margin.
constexpr uint64_t LONGEST_BOUND_US = 3000000;

template <std::size_t N>
std::array<uint8_t, N> to_array(const uint8_t (&bytes)[N]) {
    std::array<uint8_t, N> out = {};
    std::memcpy(out.data(), bytes, N);
    return out;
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

// One board's native ESP-NOW peer table and PMK.
struct NativeTable : public bench::NativeRadio {
    bool add_native_peer(const Address& mac, const uint8_t* lmk) override {
        if (refuse_adds) {
            return false;
        }
        std::array<uint8_t, 16> key = {};
        std::memcpy(key.data(), lmk, key.size());
        entries[mac] = key;
        adds = adds + 1;
        return true;
    }

    void remove_native_peer(const Address& mac) override {
        entries.erase(mac);
        removes = removes + 1;
    }

    bool set_standard_pmk(bool standard) override {
        pmk_standard = standard;
        pmk_sets = pmk_sets + 1;
        return true;
    }

    const uint8_t* lmk_for(const Address& mac) const {
        const auto found = entries.find(mac);
        return found == entries.end() ? nullptr : found->second.data();
    }

    std::map<Address, std::array<uint8_t, 16>> entries;
    bool refuse_adds = false;
    bool pmk_standard = true;
    int pmk_sets = 0;
    int adds = 0;
    int removes = 0;
};

// The loopback link, with EspNowLink's refusal of a unicast frame to a MAC with no peer.
class NativeLink final : public obduck::link::Link {
public:
    NativeLink(LoopbackNetwork& network, const Address& mac, const NativeTable& table)
        : inner_(network, mac), table_(table) {
    }

    const Address& local_address() const override {
        return inner_.local_address();
    }

    Status send(const Address& destination, const uint8_t* payload, std::size_t length) override {
        if (!obduck::link::is_broadcast(destination) && table_.lmk_for(destination) == nullptr) {
            refused = refused + 1;
            return Status::UNKNOWN_PEER;
        }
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

    uint32_t refused = 0;

private:
    LoopbackLink inner_;
    const NativeTable& table_;
};

struct Lines : public bench::RecordSink {
    void emit(const bench::Record& record) override {
        char line[bench::RECORD_LINE_BYTES] = {};
        const std::size_t length = bench::format_record(record, line, sizeof(line));
        text.emplace_back(line, length);
    }

    std::vector<std::string> text;
};

// What role A publishes, at the bench's rates: RT at 60 Hz, a ProjectBeacon every second. Role
// B's: the hello every second. Neither is checked here; the RT keeps the transport's budget
// refilling as on the board, and the beacon and hello carry the MACs.
struct BoardPublisher : public Publisher {
    bool publish_due(uint64_t now_us) override {
        if (hub && now_us >= next_beacon_us) {
            next_beacon_us = now_us + 1000000;
            obduck::beacon::ProjectBeacon body;
            obduck::beacon::decode_project_beacon(corpus::BEACON_CASES[0].body.data,
                                                  corpus::BEACON_CASES[0].body.length, body);
            session->send_project_beacon(body);
        }
        if (!hub && now_us >= next_beacon_us) {
            next_beacon_us = now_us + bench::HELLO_PERIOD_US;
            bench::BuiltFrame hello;
            bench::build_hello(now_us, hello);
            session->send_rt(hello.header, hello.groups, hello.group_count);
        }
        if (!hub || !rt || now_us < next_rt_us) {
            return false;
        }
        next_rt_us = now_us + RT_PERIOD_US;
        bench::BuiltFrame frame;
        bench::build_frame(bench::Shape::ZERO, now_us, 0, frame);
        return session->send_rt(frame.header, frame.groups, frame.group_count) == SendStatus::OK;
    }

    RadioSession* session = nullptr;
    bool hub = false;
    bool rt = true;
    uint64_t next_rt_us = 0;
    uint64_t next_beacon_us = 0;
};

// The board's own receiver, behind the runner: it only listens for the other board's MAC.
struct Listener : public Receiver {
    explicit Listener(uint8_t peer_address) : learner(peer_address) {
    }

    void on_rt(const RxMeta& meta, const obduck::wire::RtReader& body) override {
        learner.on_rt(meta, body);
    }

    void on_project_beacon(const RxMeta& meta, const obduck::beacon::ProjectBeacon&) override {
        learner.on_project_beacon(meta);
    }

    bench::MacLearner learner;
};

// A responder that wraps the real dispatcher but applies a SetStreaming and answers it OK, as
// a Hub with a broken permission check would: the driver must then say the state changed.
struct ApplyingHub : public Responder {
    void on_request(const Request& request, Reply& reply) override {
        if (obduck::ctl_dispatch::decode_envelope(request.message, request.length, envelope) &&
            envelope.msg_type == obduck_ctl_CtlMessageType_CTL_MESSAGE_TYPE_COMMAND_REQUEST &&
            obduck::ctl_dispatch::decode_body(envelope, obduck_ctl_CommandRequest_fields,
                                              &command) &&
            command.which_command == obduck_ctl_CommandRequest_set_streaming_tag) {
            status->set_streaming(command.command.set_streaming.enabled);
            status->set_state_revision(status->state_revision() + 1);
            obduck_ctl_CommandResult result = obduck_ctl_CommandResult_init_zero;
            result.request_id = command.request_id;
            result.status = obduck_ctl_StatusCode_STATUS_CODE_OK;
            result.state_revision = status->state_revision();
            const std::size_t length = obduck::ctl_dispatch::encode_envelope(
                scratch, obduck_ctl_CtlMessageType_CTL_MESSAGE_TYPE_COMMAND_RESULT, false,
                obduck_ctl_CommandResult_fields, &result, reply.buffer(), reply.capacity());
            reply.respond(length);
            return;
        }
        inner->on_request(request, reply);
    }

    Responder* inner = nullptr;
    bench::BenchStatus* status = nullptr;
    obduck_ctl_CtlEnvelope envelope = obduck_ctl_CtlEnvelope_init_zero;
    obduck_ctl_CtlEnvelope scratch = obduck_ctl_CtlEnvelope_init_zero;
    obduck_ctl_CommandRequest command = obduck_ctl_CommandRequest_init_zero;
};

SessionConfig config_for(uint8_t own_address, const obduck::pair_keys::DeviceId& own_id) {
    SessionConfig config;
    config.own_address = own_address;
    config.project_id = to_array(corpus::IDENTITY_PROJECT_ID);
    config.own_device_id = own_id;
    config.broadcast_key = to_array(corpus::IDENTITY_BROADCAST_KEY);
    return config;
}

// One board: what the bench firmware assembles, minus the radio and the tasks.
struct Board {
    Board(LoopbackNetwork& network, bool is_hub, const uint64_t& now, uint32_t random_seed,
          uint64_t loss_seed)
        : hub(is_hub),
          clock(&now),
          mac(is_hub ? A_MAC : B_MAC),
          link(network, mac, native),
          session(link, sequencer),
          source(lanes),
          lossy(source, loss_seed),
          runner(session, lossy),
          ctl(session, slots, SLOTS),
          driver(ctl, client, sink),
          listener(is_hub ? bench::ADDRESS_B : bench::ADDRESS_A),
          peer(session, native, is_hub ? bench::ADDRESS_B : bench::ADDRESS_A,
               is_hub ? to_array(corpus::IDENTITY_PEER_DEVICE_ID)
                      : to_array(corpus::IDENTITY_HUB_DEVICE_ID),
               to_array(corpus::IDENTITY_PAIR_ROOT)),
          random_state(random_seed) {
        session.configure(config_for(is_hub ? bench::ADDRESS_A : bench::ADDRESS_B,
                                     is_hub ? to_array(corpus::IDENTITY_HUB_DEVICE_ID)
                                            : to_array(corpus::IDENTITY_PEER_DEVICE_ID)));
        sequencer.begin_boot(store);
        // The radio files frames into D-080's lanes, and the runner takes them, as on a board
        // whose link has no delivery task of its own.
        lanes.configure(obduck::radio_session::RECEIVE_LANES,
                        obduck::radio_session::RECEIVE_LANE_COUNT,
                        &obduck::radio_session::lane_for);
        link.set_receive_handler(&Board::on_frame, this);
        ctl.set_random(&next_random, &random_state);
        peer.set_transport(&ctl);
        runner.set_transport(&ctl);
        runner.set_receiver(&listener);
        publisher.session = &session;
        publisher.hub = is_hub;
        runner.set_publisher(&publisher);
        if (is_hub) {
            target.begin_boot(to_array(corpus::IDENTITY_STATUS_BOOT_NONCE));
            status.set_streaming(true);
            status.set_state_revision(41);
            ctl.set_responder(&hub_dispatch);
        } else {
            ctl.set_responder(&echo_dispatch);
        }

        bench::CtlDriverConfig config;
        config.own_device_id = is_hub ? to_array(corpus::IDENTITY_HUB_DEVICE_ID)
                                      : to_array(corpus::IDENTITY_PEER_DEVICE_ID);
        config.peer_address = is_hub ? bench::ADDRESS_B : bench::ADDRESS_A;
        config.expected_project_id = to_array(corpus::IDENTITY_PROJECT_ID);
        config.expected_hub_device_id = to_array(corpus::IDENTITY_HUB_DEVICE_ID);
        config.expected_boot_nonce = to_array(corpus::IDENTITY_STATUS_BOOT_NONCE);
        config.first_request_id = is_hub ? 0x0A000001u : 0x0B000001u;
        driver.configure(config);
    }

    static void on_frame(void* context, const Frame& frame) {
        static_cast<Board*>(context)->file(frame);
    }

    // The ESP-NOW receive callback: native decryption first, then the lane.
    void file(const Frame& frame) {
        if (!obduck::link::is_broadcast(frame.destination)) {
            const uint8_t* mine = native.lmk_for(frame.source);
            const uint8_t* theirs = (other == nullptr) ? nullptr : other->native.lmk_for(mac);
            if (mine == nullptr || theirs == nullptr || std::memcmp(mine, theirs, 16) != 0) {
                native_refused = native_refused + 1;
                return;
            }
        }
        Received item;
        item.frame = frame;
        item.arrival_us = static_cast<int64_t>(*clock);
        lanes.file(item);
    }

    // One cycle of the board's runner task. The keys label is the one in force as a stream
    // opens, so it is set before the driver polls.
    void cycle(uint64_t now_us) {
        driver.set_keys(peer.label());
        driver.poll(now_us);
        runner.run_once(now_us);
        Address heard = {};
        if (listener.learner.take(heard)) {
            peer.learn(heard, now_us);
        }
    }

    void set_drop(uint32_t ppm) {
        lossy.set_drop_ppm(ppm);
        driver.set_drop_ppm(ppm);
    }

    struct LaneSource : public FrameSource {
        explicit LaneSource(obduck::link::LaneQueues& queues) : lanes(queues) {
        }

        bool take(Received& out) override {
            return lanes.take(out);
        }

        obduck::link::LaneQueues& lanes;
    };

    bool hub = false;
    const uint64_t* clock = nullptr;
    Address mac = {};
    NativeTable native;
    NativeLink link;
    MemoryEpochStore store;
    NonceSequencer sequencer;
    RadioSession session;
    obduck::link::LaneQueues lanes;
    LaneSource source;
    bench::CtlLossSource lossy;
    RadioRunner runner;
    StreamSlot slots[SLOTS];
    CtlTransport ctl;
    CommandTarget target;
    bench::BenchStatus status;
    CtlDispatcher hub_dispatch{target, status};
    CtlDispatcher echo_dispatch;
    CtlClient client;
    Lines sink;
    bench::CtlDriver driver;
    BoardPublisher publisher;
    Listener listener;
    bench::PeerKeys peer;
    uint32_t random_state = 0;
    uint32_t native_refused = 0;
    Board* other = nullptr;
};

struct Rig {
    explicit Rig(uint64_t loss_seed = 1)
        : a(network, true, now, 7, loss_seed * 2 + 1), b(network, false, now, 11, loss_seed * 2 + 2) {
        a.other = &b;
        b.other = &a;
    }

    void step() {
        now = now + MS;
        a.cycle(now);
        b.cycle(now);
        network.pump();
    }

    void run_for(uint64_t us) {
        const uint64_t until = now + us;
        while (now < until) {
            step();
        }
    }

    // Until both drivers are idle, then long enough for any last CLOSE to land.
    void finish(uint64_t limit_us = 120000000) {
        const uint64_t until = now + limit_us;
        while ((a.driver.busy() || b.driver.busy()) && now < until) {
            step();
        }
        run_for(100 * MS);
    }

    // Long enough for B's hello and A's ProjectBeacon to give each board the other's MAC.
    void pair() {
        run_for(50 * MS);
    }

    uint64_t now = 0;
    LoopbackNetwork network;
    Board a;
    Board b;
};

std::string type_of(const std::string& line) {
    std::istringstream words(line);
    std::string prefix;
    std::string type;
    words >> prefix >> type;
    return type;
}

Fields fields_of(const std::string& line) {
    Fields fields;
    std::istringstream words(line);
    std::string word;
    words >> word >> word;
    while (words >> word) {
        const std::size_t equals = word.find('=');
        if (equals != std::string::npos) {
            fields[word.substr(0, equals)] = word.substr(equals + 1);
        }
    }
    return fields;
}

std::vector<Fields> records(const Lines& lines, const char* type) {
    std::vector<Fields> out;
    for (const std::string& line : lines.text) {
        if (type_of(line) == type) {
            out.push_back(fields_of(line));
        }
    }
    return out;
}

uint64_t number(const Fields& fields, const char* key) {
    const auto found = fields.find(key);
    return found == fields.end() ? UINT64_MAX : std::stoull(found->second);
}

std::string text(const Fields& fields, const char* key) {
    const auto found = fields.find(key);
    return found == fields.end() ? std::string("<missing>") : found->second;
}

const char* const CLOSE_NAMES[] = {"COMPLETE",    "TIMEOUT",        "RETRY_EXHAUSTED",
                                   "CANCELLED",   "MALFORMED",      "UNSUPPORTED",
                                   "UNSUPPORTED_CRITICAL",          "TOO_LARGE",
                                   "INTEGRITY_FAILED",              "BUSY",
                                   "PEER_RESTARTED",                "INTERNAL_ERROR",
                                   "UNKNOWN_STREAM",                "RATE_LIMITED"};

bool is_close_name(const std::string& value) {
    for (const char* name : CLOSE_NAMES) {
        if (value == name) {
            return true;
        }
    }
    return false;
}

// Every ctl_open has exactly one ctl_end for the same peer and stream, and nothing ends that
// did not open: bench.py's "every opened stream ends exactly once", on the host.
bool every_open_ends_once(const Lines& lines) {
    std::map<std::string, int> open;
    for (const std::string& line : lines.text) {
        const Fields fields = fields_of(line);
        const std::string key = text(fields, "peer") + "/" + text(fields, "sid");
        if (type_of(line) == "ctl_open") {
            if (open.count(key) != 0) {
                return false;
            }
            open[key] = 1;
        } else if (type_of(line) == "ctl_end") {
            if (open.count(key) == 0) {
                return false;
            }
            open.erase(key);
        }
    }
    return open.empty();
}

}  // namespace

// ---------------------------------------------------------------------------------------
// The MACs, the peers and the native keys
// ---------------------------------------------------------------------------------------

OBDUCK_TEST(each_board_learns_the_other_from_its_hello_or_beacon_and_pairs) {
    Rig rig;
    OBDUCK_CHECK(!rig.a.peer.installed());
    OBDUCK_CHECK(!rig.b.peer.installed());
    rig.pair();
    OBDUCK_CHECK(rig.a.peer.installed());
    OBDUCK_CHECK(rig.b.peer.installed());
    OBDUCK_CHECK(rig.a.peer.mac() == B_MAC);
    OBDUCK_CHECK(rig.b.peer.mac() == A_MAC);
    const obduck::radio_session::Peer* on_a = rig.a.session.find_peer(bench::ADDRESS_B);
    const obduck::radio_session::Peer* on_b = rig.b.session.find_peer(bench::ADDRESS_A);
    OBDUCK_CHECK(on_a != nullptr && on_b != nullptr);
    // One edge, one LMK, installed natively on both ends.
    OBDUCK_CHECK(std::memcmp(on_a->lmk.data(), on_b->lmk.data(), 16) == 0);
    OBDUCK_CHECK(rig.a.native.lmk_for(B_MAC) != nullptr);
    OBDUCK_CHECK(std::memcmp(rig.a.native.lmk_for(B_MAC), on_a->lmk.data(), 16) == 0);
    OBDUCK_CHECK(std::memcmp(rig.b.native.lmk_for(A_MAC), on_b->lmk.data(), 16) == 0);
    // Hearing the same MAC again installs nothing again.
    const int adds = rig.a.native.adds;
    rig.run_for(2100 * MS);
    OBDUCK_CHECK_EQ(rig.a.native.adds, adds);
    OBDUCK_CHECK(rig.a.peer.label() == bench::KeysLabel::GOOD);
}

OBDUCK_TEST(a_learner_takes_only_the_peers_hello_or_beacon_and_each_hearing_once) {
    bench::MacLearner learner(bench::ADDRESS_B);
    RxMeta meta;
    meta.source_mac = B_MAC;
    meta.header.src = bench::ADDRESS_B;
    uint8_t body[obduck::wire::MAX_PLAINTEXT_BYTES] = {};
    std::size_t length = 0;
    bench::BuiltFrame hello;
    bench::build_hello(5000, hello);
    OBDUCK_CHECK(bench::encode_frame(hello, body, sizeof(body), length));
    obduck::wire::RtReader reader;
    OBDUCK_CHECK(reader.parse(body, length) == obduck::wire::RtDecodeStatus::OK);

    Address heard = {};
    OBDUCK_CHECK(!learner.take(heard));
    learner.on_rt(meta, reader);
    OBDUCK_CHECK(learner.take(heard));
    OBDUCK_CHECK(heard == B_MAC);
    OBDUCK_CHECK(!learner.take(heard));

    // Another source address, or RT that is not a hello, names nothing.
    RxMeta stranger = meta;
    stranger.header.src = 0x20;
    learner.on_rt(stranger, reader);
    bench::BuiltFrame telemetry;
    bench::build_frame(bench::Shape::ZERO, 5000, 0, telemetry);
    OBDUCK_CHECK(bench::encode_frame(telemetry, body, sizeof(body), length));
    OBDUCK_CHECK(reader.parse(body, length) == obduck::wire::RtDecodeStatus::OK);
    learner.on_rt(meta, reader);
    learner.on_project_beacon(stranger);
    OBDUCK_CHECK(!learner.take(heard));

    bench::MacLearner of_a(bench::ADDRESS_A);
    RxMeta beacon;
    beacon.source_mac = A_MAC;
    beacon.header.src = bench::ADDRESS_A;
    of_a.on_project_beacon(beacon);
    OBDUCK_CHECK(of_a.take(heard));
    OBDUCK_CHECK(heard == A_MAC);
}

OBDUCK_TEST(peer_keys_install_once_replace_on_a_new_mac_and_roll_back_a_refusal) {
    Rig rig;
    bench::PeerKeys& peer = rig.b.peer;
    rig.b.native.refuse_adds = true;
    OBDUCK_CHECK(peer.learn(A_MAC, rig.now) == InstallStatus::REFUSED_BY_LINK);
    OBDUCK_CHECK(!peer.installed());
    OBDUCK_CHECK(rig.b.session.find_peer(bench::ADDRESS_A) == nullptr);

    rig.b.native.refuse_adds = false;
    OBDUCK_CHECK(peer.learn(A_MAC, rig.now) == InstallStatus::OK);
    OBDUCK_CHECK(peer.installed());
    OBDUCK_CHECK_EQ(rig.b.native.adds, 1);
    OBDUCK_CHECK(peer.learn(A_MAC, rig.now) == InstallStatus::OK);
    OBDUCK_CHECK_EQ(rig.b.native.adds, 1);

    // A board swapped in at another MAC replaces the peer in both tables.
    OBDUCK_CHECK(peer.learn(OTHER_MAC, rig.now) == InstallStatus::OK);
    OBDUCK_CHECK(peer.mac() == OTHER_MAC);
    OBDUCK_CHECK(rig.b.native.lmk_for(A_MAC) == nullptr);
    OBDUCK_CHECK(rig.b.native.lmk_for(OTHER_MAC) != nullptr);
    OBDUCK_CHECK(rig.b.session.find_peer(bench::ADDRESS_A)->mac == OTHER_MAC);
}

OBDUCK_TEST(the_key_commands_change_only_the_native_peer_and_the_label_says_which) {
    Rig rig;
    bench::PeerKeys& peer = rig.b.peer;
    OBDUCK_CHECK(!peer.set_lmk(false));
    OBDUCK_CHECK(!peer.unpeer());
    OBDUCK_CHECK(peer.learn(A_MAC, rig.now) == InstallStatus::OK);
    const uint8_t* right = rig.b.session.find_peer(bench::ADDRESS_A)->lmk.data();

    OBDUCK_CHECK(peer.set_lmk(false));
    OBDUCK_CHECK(peer.label() == bench::KeysLabel::LMK_BAD);
    OBDUCK_CHECK(std::memcmp(rig.b.native.lmk_for(A_MAC), right, 16) != 0);
    OBDUCK_CHECK(peer.set_lmk(true));
    OBDUCK_CHECK(peer.label() == bench::KeysLabel::GOOD);
    OBDUCK_CHECK(std::memcmp(rig.b.native.lmk_for(A_MAC), right, 16) == 0);

    // The PMK, then the native peer again, so its LMK is installed under the new PMK.
    const int adds = rig.b.native.adds;
    OBDUCK_CHECK(peer.set_pmk(false));
    OBDUCK_CHECK(!rig.b.native.pmk_standard);
    OBDUCK_CHECK_EQ(rig.b.native.adds, adds + 1);
    OBDUCK_CHECK(peer.label() == bench::KeysLabel::PMK_BAD);
    OBDUCK_CHECK(peer.set_lmk(false));
    OBDUCK_CHECK(peer.label() == bench::KeysLabel::LMK_BAD);

    // Unpeer removes the native peer and nothing else.
    OBDUCK_CHECK(peer.unpeer());
    OBDUCK_CHECK(peer.label() == bench::KeysLabel::UNPEER);
    OBDUCK_CHECK(rig.b.native.lmk_for(A_MAC) == nullptr);
    OBDUCK_CHECK(rig.b.session.find_peer(bench::ADDRESS_A) != nullptr);
    OBDUCK_CHECK(peer.installed());

    OBDUCK_CHECK(peer.set_lmk(true));
    OBDUCK_CHECK(peer.label() == bench::KeysLabel::PMK_BAD);
    OBDUCK_CHECK(peer.set_pmk(true));
    OBDUCK_CHECK(rig.b.native.pmk_standard);
    OBDUCK_CHECK(peer.label() == bench::KeysLabel::GOOD);
    OBDUCK_CHECK(std::memcmp(rig.b.native.lmk_for(A_MAC), right, 16) == 0);
}

// ---------------------------------------------------------------------------------------
// The receive-side loss of `ctl drop`
// ---------------------------------------------------------------------------------------

struct ListSource : public FrameSource {
    bool take(Received& out) override {
        if (frames.empty()) {
            return false;
        }
        out = frames.front();
        frames.pop_front();
        return true;
    }

    void push(uint8_t plane, uint8_t tag) {
        Received item;
        item.frame.length = 12;
        item.frame.payload[obduck::wire::OFFSET_MAGIC] = obduck::wire::NET_MAGIC;
        item.frame.payload[obduck::wire::OFFSET_PLANE] = plane;
        item.frame.payload[11] = tag;
        frames.push_back(item);
    }

    std::deque<Received> frames;
};

std::vector<int> survivors(uint32_t ppm, uint64_t seed, std::size_t count) {
    ListSource list;
    for (std::size_t index = 0; index < count; ++index) {
        list.push(static_cast<uint8_t>(obduck::wire::Plane::CTL), static_cast<uint8_t>(index));
    }
    bench::CtlLossSource lossy(list, seed);
    lossy.set_drop_ppm(ppm);
    std::vector<int> kept;
    Received out;
    while (lossy.take(out)) {
        kept.push_back(out.frame.payload[11]);
    }
    return kept;
}

OBDUCK_TEST(ctl_drop_loses_only_ctl_frames_at_its_rate_and_repeats_for_a_seed) {
    ListSource list;
    for (int round = 0; round < 50; ++round) {
        list.push(static_cast<uint8_t>(obduck::wire::Plane::RT), 1);
        list.push(static_cast<uint8_t>(obduck::wire::Plane::CTL), 2);
        list.push(static_cast<uint8_t>(obduck::wire::Plane::BEACON), 3);
    }
    bench::CtlLossSource lossy(list, 99);
    lossy.set_drop_ppm(bench::MAX_CTL_DROP_PPM);
    Received out;
    int rt = 0;
    int beacons = 0;
    int ctl = 0;
    while (lossy.take(out)) {
        const int lane = obduck::radio_session::lane_for(out.frame.payload.data(), out.frame.length);
        rt = rt + (lane == obduck::radio_session::LANE_RT ? 1 : 0);
        beacons = beacons + (lane == obduck::radio_session::LANE_BEACON ? 1 : 0);
        ctl = ctl + (lane == obduck::radio_session::LANE_CTL ? 1 : 0);
    }
    OBDUCK_CHECK_EQ(rt, 50);
    OBDUCK_CHECK_EQ(beacons, 50);
    OBDUCK_CHECK_EQ(ctl, 0);
    OBDUCK_CHECK_EQ(lossy.dropped(), 50u);

    OBDUCK_CHECK_EQ(survivors(0, 5, 200).size(), static_cast<std::size_t>(200));
    // A quarter, give or take what 4000 draws allow.
    const std::size_t kept = survivors(250000, 5, 4000).size();
    OBDUCK_CHECK(kept > 2850 && kept < 3150);
    OBDUCK_CHECK(survivors(250000, 5, 400) == survivors(250000, 5, 400));
    OBDUCK_CHECK(survivors(250000, 5, 400) != survivors(250000, 6, 400));
}

// ---------------------------------------------------------------------------------------
// Role A's GetStatus answer
// ---------------------------------------------------------------------------------------

OBDUCK_TEST(role_a_reports_the_corpus_identity_and_the_bench_state) {
    bench::BenchStatus status;
    status.set_streaming(true);
    status.set_state_revision(7);
    status.set_uptime_us(123456789);
    obduck_ctl_StatusReport report = obduck_ctl_StatusReport_init_zero;
    status.fill_status(report);
    OBDUCK_CHECK_EQ(static_cast<int>(report.project_id.size), 16);
    OBDUCK_CHECK(std::memcmp(report.project_id.bytes, corpus::IDENTITY_PROJECT_ID, 16) == 0);
    OBDUCK_CHECK_EQ(static_cast<int>(report.hub_device_id.size), 16);
    OBDUCK_CHECK(std::memcmp(report.hub_device_id.bytes, corpus::IDENTITY_HUB_DEVICE_ID, 16) == 0);
    OBDUCK_CHECK_EQ(report.project_revision, corpus::IDENTITY_PROJECT_REVISION);
    OBDUCK_CHECK_EQ(static_cast<int>(report.dictionary_sha256.size), 32);
    OBDUCK_CHECK(std::memcmp(report.dictionary_sha256.bytes, corpus::IDENTITY_DICTIONARY_SHA256, 32) ==
                 0);
    OBDUCK_CHECK(report.streaming);
    OBDUCK_CHECK_EQ(report.state_revision, 7u);
    OBDUCK_CHECK_EQ(report.uptime_us, static_cast<uint64_t>(123456789));
    OBDUCK_CHECK(report.can_mode == obduck_ctl_CanMode_CAN_MODE_LISTEN_ONLY);
    // The dispatcher writes the boot nonce from the CommandTarget, never the provider.
    OBDUCK_CHECK_EQ(static_cast<int>(report.boot_nonce.size), 0);
}

// ---------------------------------------------------------------------------------------
// The driver over the radio
// ---------------------------------------------------------------------------------------

OBDUCK_TEST(a_status_run_completes_every_request_matched_and_paced) {
    Rig rig;
    rig.pair();
    OBDUCK_CHECK(rig.b.driver.start_status(20, 20, rig.now) == bench::StartStatus::STARTED);
    rig.finish();
    const std::vector<Fields> opens = records(rig.b.sink, "ctl_open");
    const std::vector<Fields> ends = records(rig.b.sink, "ctl_end");
    OBDUCK_CHECK_EQ(opens.size(), static_cast<std::size_t>(20));
    OBDUCK_CHECK_EQ(ends.size(), static_cast<std::size_t>(20));
    OBDUCK_CHECK(every_open_ends_once(rig.b.sink));
    for (std::size_t index = 0; index < ends.size(); ++index) {
        const Fields& end = ends[index];
        OBDUCK_CHECK_EQ(text(end, "peer"), std::string("1"));
        OBDUCK_CHECK_EQ(text(end, "kind"), std::string("status"));
        OBDUCK_CHECK_EQ(text(end, "bytes"), std::string("0"));
        OBDUCK_CHECK_EQ(text(end, "drop"), std::string("0"));
        OBDUCK_CHECK_EQ(text(end, "keys"), std::string("good"));
        OBDUCK_CHECK_EQ(text(end, "close"), std::string("COMPLETE"));
        OBDUCK_CHECK_EQ(text(end, "app"), std::string("OK"));
        OBDUCK_CHECK_EQ(text(end, "check"), std::string("1"));
        OBDUCK_CHECK(number(end, "us") <= 500000);
        OBDUCK_CHECK_EQ(text(end, "rtx"), std::string("0"));
        if (index > 0) {
            // 20 Hz at most.
            OBDUCK_CHECK(number(opens[index], "t") - number(opens[index - 1], "t") >= 50000);
        }
    }
    OBDUCK_CHECK(rig.b.driver.knows_boot_nonce());
    OBDUCK_CHECK_EQ(rig.a.hub_dispatch.counters().status_reports, 20u);
    OBDUCK_CHECK(!rig.b.driver.busy());
}

OBDUCK_TEST(echo_comes_back_byte_identical_at_every_bench_size_both_ways) {
    Rig rig;
    rig.pair();
    for (const std::size_t size : ECHO_SIZES) {
        OBDUCK_CHECK(rig.b.driver.start_echo(static_cast<uint32_t>(size), 1, rig.now) ==
                     bench::StartStatus::STARTED);
        rig.finish();
        OBDUCK_CHECK(rig.a.driver.start_echo(static_cast<uint32_t>(size), 1, rig.now) ==
                     bench::StartStatus::STARTED);
        rig.finish();
    }
    const Board* boards[] = {&rig.a, &rig.b};
    for (const Board* board : boards) {
        const std::vector<Fields> ends = records(board->sink, "ctl_end");
        OBDUCK_CHECK_EQ(ends.size(), static_cast<std::size_t>(7));
        OBDUCK_CHECK(every_open_ends_once(board->sink));
        for (std::size_t index = 0; index < ends.size(); ++index) {
            OBDUCK_CHECK_EQ(text(ends[index], "kind"), std::string("echo"));
            OBDUCK_CHECK_EQ(number(ends[index], "bytes"), static_cast<uint64_t>(ECHO_SIZES[index]));
            OBDUCK_CHECK_EQ(text(ends[index], "close"), std::string("COMPLETE"));
            OBDUCK_CHECK_EQ(text(ends[index], "check"), std::string("1"));
            OBDUCK_CHECK_EQ(text(ends[index], "app"), std::string("-"));
        }
    }
    OBDUCK_CHECK_EQ(text(records(rig.a.sink, "ctl_end")[0], "peer"), std::string("16"));
}

OBDUCK_TEST(an_echo_whose_bytes_come_back_wrong_fails_its_check) {
    // The payload is a function of the sequence, so a responder that answers with the right
    // sequence and a changed byte is caught without the driver keeping what it sent.
    struct Corrupting : public Responder {
        void on_request(const Request& request, Reply& reply) override {
            inner->on_request(request, reply);
            if (reply.answered() && reply.length() > 20) {
                reply.buffer()[reply.length() - 1] ^= 0x01;
            }
        }
        Responder* inner = nullptr;
    };
    Rig rig;
    rig.pair();
    Corrupting corrupting;
    corrupting.inner = &rig.a.hub_dispatch;
    rig.a.ctl.set_responder(&corrupting);
    OBDUCK_CHECK(rig.b.driver.start_echo(64, 1, rig.now) == bench::StartStatus::STARTED);
    rig.finish();
    const std::vector<Fields> ends = records(rig.b.sink, "ctl_end");
    OBDUCK_CHECK_EQ(ends.size(), static_cast<std::size_t>(1));
    OBDUCK_CHECK_EQ(text(ends[0], "close"), std::string("COMPLETE"));
    OBDUCK_CHECK_EQ(text(ends[0], "check"), std::string("0"));
}

OBDUCK_TEST(echoes_are_paced_so_the_responders_bucket_never_runs_dry) {
    Rig rig;
    rig.pair();
    OBDUCK_CHECK(rig.b.driver.start_echo(64, 25, rig.now) == bench::StartStatus::STARTED);
    rig.finish();
    const std::vector<Fields> opens = records(rig.b.sink, "ctl_open");
    const std::vector<Fields> ends = records(rig.b.sink, "ctl_end");
    OBDUCK_CHECK_EQ(ends.size(), static_cast<std::size_t>(25));
    for (std::size_t index = 0; index < ends.size(); ++index) {
        OBDUCK_CHECK_EQ(text(ends[index], "close"), std::string("COMPLETE"));
        OBDUCK_CHECK_EQ(text(ends[index], "check"), std::string("1"));
        if (index > 0) {
            OBDUCK_CHECK(number(opens[index], "t") - number(opens[index - 1], "t") >=
                         bench::ECHO_INTERVAL_US);
        }
    }
    OBDUCK_CHECK_EQ(rig.a.hub_dispatch.counters().echoes_rate_limited, 0u);
}

OBDUCK_TEST(a_mutation_is_refused_permission_denied_and_changes_nothing) {
    Rig rig;
    rig.pair();
    OBDUCK_CHECK(rig.b.driver.start_mutate(rig.now) == bench::StartStatus::STARTED);
    rig.finish();
    // GetStatus, the mutation, GetStatus; the mutation's end waits for the second GetStatus.
    std::vector<std::string> order;
    for (const std::string& line : rig.b.sink.text) {
        order.push_back(type_of(line) + ":" + text(fields_of(line), "kind"));
    }
    const std::vector<std::string> expected = {"ctl_open:status", "ctl_end:status",
                                               "ctl_open:mutate", "ctl_open:status",
                                               "ctl_end:status",  "ctl_end:mutate"};
    OBDUCK_CHECK(order == expected);
    OBDUCK_CHECK(every_open_ends_once(rig.b.sink));
    const std::vector<Fields> ends = records(rig.b.sink, "ctl_end");
    const Fields& mutation = ends[2];
    OBDUCK_CHECK_EQ(text(mutation, "close"), std::string("COMPLETE"));
    OBDUCK_CHECK_EQ(text(mutation, "app"), std::string("PERMISSION_DENIED"));
    OBDUCK_CHECK_EQ(text(mutation, "check"), std::string("1"));
    OBDUCK_CHECK(number(mutation, "us") <= 500000);
    OBDUCK_CHECK_EQ(text(ends[0], "check"), std::string("1"));
    OBDUCK_CHECK_EQ(text(ends[1], "check"), std::string("1"));
    OBDUCK_CHECK(rig.a.status.streaming());
    OBDUCK_CHECK_EQ(rig.a.status.state_revision(), 41u);
    OBDUCK_CHECK_EQ(rig.a.hub_dispatch.counters().results_with(
                        obduck_ctl_StatusCode_STATUS_CODE_PERMISSION_DENIED),
                    1u);
}

OBDUCK_TEST(a_mutation_a_hub_applied_is_reported_as_a_change) {
    Rig rig;
    rig.pair();
    ApplyingHub applying;
    applying.inner = &rig.a.hub_dispatch;
    applying.status = &rig.a.status;
    rig.a.ctl.set_responder(&applying);
    OBDUCK_CHECK(rig.b.driver.start_mutate(rig.now) == bench::StartStatus::STARTED);
    rig.finish();
    const std::vector<Fields> ends = records(rig.b.sink, "ctl_end");
    OBDUCK_CHECK_EQ(ends.size(), static_cast<std::size_t>(3));
    OBDUCK_CHECK_EQ(text(ends[2], "kind"), std::string("mutate"));
    OBDUCK_CHECK_EQ(text(ends[2], "app"), std::string("OK"));
    OBDUCK_CHECK_EQ(text(ends[2], "check"), std::string("0"));
    // It asked for the opposite of what the Hub reported, so applying it was visible.
    OBDUCK_CHECK(!rig.a.status.streaming());
}

OBDUCK_TEST(a_status_report_naming_another_boot_fails_its_check_and_a_stale_nonce_is_forgotten) {
    Rig rig;
    rig.pair();
    BootNonce other = to_array(corpus::IDENTITY_STATUS_BOOT_NONCE);
    other[0] = static_cast<uint8_t>(other[0] ^ 0xff);
    OBDUCK_CHECK(rig.b.driver.start_status(1, 20, rig.now) == bench::StartStatus::STARTED);
    rig.finish();
    OBDUCK_CHECK(rig.b.driver.knows_boot_nonce());
    // Role A restarts with another boot nonce: the nonce B learned is stale.
    rig.a.target.begin_boot(other);
    OBDUCK_CHECK(rig.b.driver.start_status(2, 20, rig.now) == bench::StartStatus::STARTED);
    rig.finish();
    const std::vector<Fields> ends = records(rig.b.sink, "ctl_end");
    OBDUCK_CHECK_EQ(ends.size(), static_cast<std::size_t>(3));
    OBDUCK_CHECK_EQ(text(ends[0], "app"), std::string("OK"));
    OBDUCK_CHECK_EQ(text(ends[0], "check"), std::string("1"));
    // The stale nonce is refused WRONG_STATE, and the next request asks with the zero nonce.
    OBDUCK_CHECK_EQ(text(ends[1], "app"), std::string("WRONG_STATE"));
    OBDUCK_CHECK_EQ(text(ends[1], "check"), std::string("0"));
    // That one is answered, but it names a boot other than the one expected.
    OBDUCK_CHECK_EQ(text(ends[2], "app"), std::string("OK"));
    OBDUCK_CHECK_EQ(text(ends[2], "check"), std::string("0"));
    OBDUCK_CHECK(rig.b.driver.knows_boot_nonce());
}

OBDUCK_TEST(getstatus_to_the_echo_only_board_closes_unsupported_with_nothing_to_judge) {
    Rig rig;
    rig.pair();
    OBDUCK_CHECK(rig.a.driver.start_status(2, 20, rig.now) == bench::StartStatus::STARTED);
    rig.finish();
    const std::vector<Fields> ends = records(rig.a.sink, "ctl_end");
    OBDUCK_CHECK_EQ(ends.size(), static_cast<std::size_t>(2));
    for (const Fields& end : ends) {
        OBDUCK_CHECK_EQ(text(end, "close"), std::string("UNSUPPORTED"));
        OBDUCK_CHECK_EQ(text(end, "app"), std::string("-"));
        OBDUCK_CHECK_EQ(text(end, "check"), std::string("-"));
    }
    // And a mutation from A goes no further than its first GetStatus.
    OBDUCK_CHECK(rig.a.driver.start_mutate(rig.now) == bench::StartStatus::STARTED);
    rig.finish();
    OBDUCK_CHECK_EQ(records(rig.a.sink, "ctl_end").size(), static_cast<std::size_t>(3));
    OBDUCK_CHECK_EQ(rig.a.driver.counters().mutations_skipped, 1u);
    OBDUCK_CHECK(every_open_ends_once(rig.a.sink));
}

OBDUCK_TEST(a_run_refuses_another_while_it_goes_and_bad_arguments) {
    Rig rig;
    rig.pair();
    OBDUCK_CHECK(rig.b.driver.start_status(0, 20, rig.now) == bench::StartStatus::INVALID_ARGUMENT);
    OBDUCK_CHECK(rig.b.driver.start_status(3, 0, rig.now) == bench::StartStatus::INVALID_ARGUMENT);
    OBDUCK_CHECK(rig.b.driver.start_echo(1025, 1, rig.now) == bench::StartStatus::INVALID_ARGUMENT);
    OBDUCK_CHECK(rig.b.driver.start_echo(10, 0, rig.now) == bench::StartStatus::INVALID_ARGUMENT);
    OBDUCK_CHECK(!rig.b.driver.busy());
    OBDUCK_CHECK(rig.b.driver.start_status(3, 20, rig.now) == bench::StartStatus::STARTED);
    OBDUCK_CHECK(rig.b.driver.busy());
    OBDUCK_CHECK(rig.b.driver.start_echo(10, 1, rig.now) == bench::StartStatus::BUSY);
    OBDUCK_CHECK(rig.b.driver.start_mutate(rig.now) == bench::StartStatus::BUSY);
    rig.finish();
    OBDUCK_CHECK_EQ(records(rig.b.sink, "ctl_end").size(), static_cast<std::size_t>(3));
}

OBDUCK_TEST(under_receive_loss_every_stream_ends_once_with_a_close_code_in_bound) {
    uint32_t retransmissions = 0;
    uint32_t complete = 0;
    uint32_t failed = 0;
    for (uint64_t seed = 1; seed <= 4; ++seed) {
        Rig rig(seed);
        rig.pair();
        rig.a.set_drop(300000);
        rig.b.set_drop(300000);
        OBDUCK_CHECK(rig.b.driver.start_status(30, 20, rig.now) == bench::StartStatus::STARTED);
        OBDUCK_CHECK(rig.a.driver.start_echo(600, 6, rig.now) == bench::StartStatus::STARTED);
        rig.finish();
        OBDUCK_CHECK(rig.b.driver.start_echo(1024, 6, rig.now) == bench::StartStatus::STARTED);
        rig.finish();
        OBDUCK_CHECK(rig.b.driver.start_mutate(rig.now) == bench::StartStatus::STARTED);
        rig.finish();
        const Board* boards[] = {&rig.a, &rig.b};
        for (const Board* board : boards) {
            OBDUCK_CHECK(every_open_ends_once(board->sink));
            for (const Fields& end : records(board->sink, "ctl_end")) {
                OBDUCK_CHECK_EQ(text(end, "drop"), std::string("300000"));
                OBDUCK_CHECK(is_close_name(text(end, "close")));
                OBDUCK_CHECK(number(end, "us") <= LONGEST_BOUND_US);
                retransmissions = retransmissions + static_cast<uint32_t>(number(end, "rtx"));
                if (text(end, "close") == "COMPLETE") {
                    complete = complete + 1;
                } else {
                    failed = failed + 1;
                }
            }
        }
        OBDUCK_CHECK(rig.a.lossy.dropped() > 0 && rig.b.lossy.dropped() > 0);
    }
    // The loss was real, and the transport recovered most of it.
    OBDUCK_CHECK(retransmissions > 0);
    OBDUCK_CHECK(complete > failed);
}

OBDUCK_TEST(a_wrong_lmk_or_no_native_peer_delivers_nothing_and_good_keys_recover) {
    Rig rig;
    rig.pair();
    OBDUCK_CHECK(rig.b.peer.set_lmk(false));
    OBDUCK_CHECK(rig.b.driver.start_status(2, 10, rig.now + MS) == bench::StartStatus::STARTED);
    rig.finish();
    OBDUCK_CHECK(rig.a.native_refused > 0);
    OBDUCK_CHECK(rig.b.peer.set_lmk(true));
    OBDUCK_CHECK(rig.b.peer.unpeer());
    OBDUCK_CHECK(rig.b.driver.start_status(2, 10, rig.now + MS) == bench::StartStatus::STARTED);
    rig.finish();
    OBDUCK_CHECK(rig.b.link.refused > 0);
    OBDUCK_CHECK(rig.b.ctl.counters().send_failures > 0);
    OBDUCK_CHECK(rig.b.peer.set_lmk(true));
    OBDUCK_CHECK(rig.b.driver.start_status(2, 10, rig.now + MS) == bench::StartStatus::STARTED);
    rig.finish();

    const std::vector<Fields> ends = records(rig.b.sink, "ctl_end");
    OBDUCK_CHECK_EQ(ends.size(), static_cast<std::size_t>(6));
    OBDUCK_CHECK(every_open_ends_once(rig.b.sink));
    const char* labels[] = {"lmk_bad", "lmk_bad", "unpeer", "unpeer", "good", "good"};
    for (std::size_t index = 0; index < ends.size(); ++index) {
        OBDUCK_CHECK_EQ(text(ends[index], "keys"), std::string(labels[index]));
        OBDUCK_CHECK_EQ(text(ends[index], "drop"), std::string("0"));
        if (index < 4) {
            OBDUCK_CHECK(text(ends[index], "close") != "COMPLETE");
            OBDUCK_CHECK(is_close_name(text(ends[index], "close")));
            OBDUCK_CHECK_EQ(text(ends[index], "check"), std::string("-"));
        } else {
            OBDUCK_CHECK_EQ(text(ends[index], "close"), std::string("COMPLETE"));
            OBDUCK_CHECK_EQ(text(ends[index], "check"), std::string("1"));
        }
    }
}

// ---------------------------------------------------------------------------------------
// The transcript bench.py reads
// ---------------------------------------------------------------------------------------

namespace {

// Every case bench.py's ctl gates judge, as the boards would print them: GetStatus, echo at
// every size from each role, a mutation, a lossy run and the two key cases that must deliver
// nothing. tools/tests/test_protocol_bench.py feeds the result to bench.BenchLog and evaluates.
void run_transcript(Rig& rig) {
    rig.pair();
    rig.b.driver.start_status(10, 20, rig.now);
    rig.finish();
    for (const std::size_t size : ECHO_SIZES) {
        rig.b.driver.start_echo(static_cast<uint32_t>(size), 1, rig.now);
        rig.finish();
    }
    for (const std::size_t size : ECHO_SIZES) {
        rig.a.driver.start_echo(static_cast<uint32_t>(size), 1, rig.now);
        rig.finish();
    }
    rig.b.driver.start_mutate(rig.now);
    rig.finish();

    rig.a.set_drop(200000);
    rig.b.set_drop(200000);
    rig.b.driver.start_status(10, 20, rig.now);
    rig.finish();
    rig.b.driver.start_echo(1024, 3, rig.now);
    rig.a.driver.start_echo(600, 3, rig.now);
    rig.finish();
    rig.a.set_drop(0);
    rig.b.set_drop(0);

    rig.b.peer.set_lmk(false);
    rig.b.driver.start_status(2, 10, rig.now + MS);
    rig.finish();
    rig.b.peer.set_lmk(true);
    rig.b.peer.unpeer();
    rig.b.driver.start_status(2, 10, rig.now + MS);
    rig.finish();
    rig.b.peer.set_lmk(true);
    rig.run_for(100 * MS);
}

const char* const TRANSCRIPT_HEADER =
    "# Written by bench_ctl_test from the ctl driver over link_loopback. "
    "tools/tests/test_protocol_bench.py feeds it to bench.py.\n";

std::string transcript(const Lines& lines) {
    std::string out = TRANSCRIPT_HEADER;
    for (const std::string& line : lines.text) {
        out = out + line;
    }
    return out;
}

std::string read_file(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

// True when the committed transcript is what the driver prints now. Otherwise the new one is
// written to the build directory, to review and copy over the committed one.
bool matches_committed(const std::string& name, const std::string& actual) {
    const std::string committed = read_file(std::string(BENCH_CTL_TRANSCRIPT_DIR) + "/" + name);
    if (committed == actual) {
        return true;
    }
    const std::string written = std::string(BENCH_CTL_OUTPUT_DIR) + "/" + name;
    std::ofstream(written, std::ios::binary) << actual;
    obduck::test::report_failure(__FILE__, __LINE__,
                                 name + " differs from what the driver prints; review " + written +
                                     " and copy it to " + BENCH_CTL_TRANSCRIPT_DIR);
    return false;
}

}  // namespace

OBDUCK_TEST(the_records_are_the_committed_transcripts_bench_py_reads) {
    Rig rig;
    run_transcript(rig);
    OBDUCK_CHECK(every_open_ends_once(rig.a.sink));
    OBDUCK_CHECK(every_open_ends_once(rig.b.sink));
    OBDUCK_CHECK(!rig.a.sink.text.empty());
    OBDUCK_CHECK(!rig.b.sink.text.empty());
    const bool a_matches = matches_committed("ctl_records_a.txt", transcript(rig.a.sink));
    const bool b_matches = matches_committed("ctl_records_b.txt", transcript(rig.b.sink));
    OBDUCK_CHECK(a_matches && b_matches);
}
