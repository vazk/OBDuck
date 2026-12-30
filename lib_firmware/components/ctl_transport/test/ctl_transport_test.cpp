// The ctl transport over two real radio sessions on link_loopback.
//
// Every rule of docs/14-wire-format.md section "CTL plane" that a stream depends on is driven
// here with the clock in the test's hand: retransmission at 60, 180 and 420 ms, the deadlines,
// the attempt bound, ACK and NACK, the closed-stream memory, the ID halves, the budget, and
// D-078's empty closing fragment. Frames are dropped on purpose by a filter in front of a
// transport, which is where a radio loses them, after authentication.
//
// The keys are the committed test vectors' PUBLIC test keys. Nothing here is a provisioned key.

#include "obduck/ctl_transport/ctl_transport.hpp"

#include "obduck/link_loopback/link_loopback.hpp"
#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/json.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "obduck_test.hpp"

#include <array>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------------------
// Allocation counting, as radio_session's test does it: the steady-state test switches it on
// around the transport and nothing else.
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

using obduck::crypto::AeadKey;
using obduck::ctl_transport::CloseCode;
using obduck::ctl_transport::CloseRecord;
using obduck::ctl_transport::Completion;
using obduck::ctl_transport::CtlTransport;
using obduck::ctl_transport::encode_data;
using obduck::ctl_transport::encode_data_close;
using obduck::ctl_transport::encode_ack;
using obduck::ctl_transport::encode_close;
using obduck::ctl_transport::encode_nack;
using obduck::ctl_transport::Fragment;
using obduck::ctl_transport::FRAGMENT_PAYLOAD_BYTES;
using obduck::ctl_transport::FrameKind;
using obduck::ctl_transport::MAX_FRAGMENT_BYTES;
using obduck::ctl_transport::MAX_MESSAGE_BYTES;
using obduck::ctl_transport::OpenStatus;
using obduck::ctl_transport::parse_fragment;
using obduck::ctl_transport::Reply;
using obduck::ctl_transport::Request;
using obduck::ctl_transport::Responder;
using obduck::ctl_transport::StreamPhase;
using obduck::ctl_transport::StreamSlot;
using obduck::link::Address;
using obduck::link::Frame;
using obduck::link_loopback::FAULT_PPM_ALWAYS;
using obduck::link_loopback::FaultConfig;
using obduck::link_loopback::LoopbackLink;
using obduck::link_loopback::LoopbackNetwork;
using obduck::radio_session::MAX_CTL_PEERS;
using obduck::radio_session::Peer;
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
constexpr uint64_t MS = 1000;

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

// A linear congruential generator: deterministic stream IDs.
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

// What an initiator was told, once.
struct Outcome {
    int calls = 0;
    uint16_t code = 0xFFFF;
    std::vector<uint8_t> response;
    uint64_t opened_at_us = 0;
    uint64_t closed_at_us = 0;
    uint32_t retransmissions = 0;

    bool done() const {
        return calls > 0;
    }

    static void record(void* context, const Completion& completion) {
        Outcome* outcome = static_cast<Outcome*>(context);
        outcome->calls = outcome->calls + 1;
        outcome->code = completion.code;
        outcome->response.assign(completion.response,
                                 completion.response + completion.response_length);
        outcome->opened_at_us = completion.opened_at_us;
        outcome->closed_at_us = completion.closed_at_us;
        outcome->retransmissions = completion.retransmissions;
    }
};

// Answers with the request's own bytes, or with fixed bytes, or refuses.
struct EchoResponder : public Responder {
    void on_request(const Request& request, Reply& reply) override {
        requests = requests + 1;
        last_critical = request.critical;
        last_peer = request.peer == nullptr ? 0 : request.peer->logical_address;
        if (refuse) {
            reply.refuse(refusal);
            return;
        }
        const uint8_t* source = use_fixed ? fixed.data() : request.message;
        const std::size_t length = use_fixed ? fixed.size() : request.length;
        if (length <= reply.capacity() && length != 0) {
            std::memcpy(reply.buffer(), source, length);
        }
        reply.respond(length);
    }

    int requests = 0;
    bool last_critical = false;
    uint8_t last_peer = 0;
    bool refuse = false;
    CloseCode refusal = CloseCode::UNSUPPORTED;
    bool use_fixed = false;
    std::vector<uint8_t> fixed;
};

// Drops chosen frames in front of a transport, after authentication, where a radio loses them.
struct Dropper {
    // A FrameKind to match, or -1 for any.
    int kind = -1;
    // A fragment index to match, or -1 for any.
    int frag_index = -1;
    // How many matching frames to drop per fragment index; -1 drops all.
    int limit = 0;
    int dropped_by_index[8] = {};
    int dropped = 0;

    bool drop(const Fragment& fragment) {
        if (kind >= 0 && static_cast<int>(fragment.kind) != kind) {
            return false;
        }
        if (frag_index >= 0 && static_cast<int>(fragment.frag_index) != frag_index) {
            return false;
        }
        const std::size_t slot = fragment.frag_index < 8 ? fragment.frag_index : 7;
        if (limit >= 0 && dropped_by_index[slot] >= limit) {
            return false;
        }
        dropped_by_index[slot] = dropped_by_index[slot] + 1;
        dropped = dropped + 1;
        return true;
    }
};

// Hands authenticated ctl frames to a transport, through a Dropper, and remembers what came.
struct Endpoint : public Receiver {
    void on_ctl(const RxMeta& meta, const Peer& peer, const uint8_t* body,
                std::size_t length) override {
        Fragment fragment;
        if (parse_fragment(body, length, fragment)) {
            kinds.push_back(fragment.kind);
            if (fragment.kind == FrameKind::CLOSE) {
                close_codes.push_back(fragment.close.code);
            }
            if (dropper.drop(fragment)) {
                return;
            }
        }
        transport->on_frame(meta, peer, body, length, *clock);
    }

    CtlTransport* transport = nullptr;
    const uint64_t* clock = nullptr;
    Dropper dropper;
    std::vector<FrameKind> kinds;
    std::vector<uint16_t> close_codes;
};

// A Hub at 0x01 and a Gauge at 0x20, paired, each with a transport and an echo responder.
struct Rig {
    // `hub_counter_ceiling` below the frozen maximum makes the Hub's epoch roll over within one
    // boot after that many frames, as a real one does near 0xFFFF0000.
    explicit Rig(std::size_t hub_slot_count = SLOTS,
                 uint32_t hub_counter_ceiling = obduck::wire::COUNTER_MAX)
        : hub_slot_count_(hub_slot_count), hub_counter_ceiling_(hub_counter_ceiling) {
        hub.configure(config_for(HUB_ADDRESS, keys().hub_id));
        gauge.configure(config_for(GAUGE_ADDRESS, keys().gauge_id));
        hub.add_peer(GAUGE_ADDRESS, GAUGE_MAC, keys().gauge_id, keys().pair_root);
        gauge.add_peer(HUB_ADDRESS, HUB_MAC, keys().hub_id, keys().pair_root);
        hub_sequencer.begin_boot(hub_store);
        gauge_sequencer.begin_boot(gauge_store);
        hub_end.transport = &hub_ctl;
        hub_end.clock = &now;
        gauge_end.transport = &gauge_ctl;
        gauge_end.clock = &now;
        hub.set_receiver(&hub_end);
        gauge.set_receiver(&gauge_end);
        hub_ctl.set_random(&next_random, &hub_random);
        gauge_ctl.set_random(&next_random, &gauge_random);
        hub_ctl.set_responder(&hub_responder);
        gauge_ctl.set_responder(&gauge_responder);
        hub_ctl.poll(now);
        gauge_ctl.poll(now);
    }

    void step(uint64_t delta_us = MS) {
        now = now + delta_us;
        hub_ctl.poll(now);
        gauge_ctl.poll(now);
        network.pump();
    }

    bool run_until_done(const Outcome& outcome, uint64_t limit_us) {
        const uint64_t start = now;
        while (!outcome.done() && now - start < limit_us) {
            step();
        }
        return outcome.done();
    }

    void settle(uint64_t duration_us) {
        const uint64_t end = now + duration_us;
        while (now < end) {
            step();
        }
    }

    // A request, then the poll that sends it in the same cycle, as the radio runner does.
    OpenStatus gauge_asks(const std::vector<uint8_t>& message, Outcome& outcome,
                          bool critical = false, uint16_t* stream_id_out = nullptr) {
        const OpenStatus status =
            gauge_ctl.request(HUB_ADDRESS, message.data(), message.size(), critical,
                              &Outcome::record, &outcome, now, stream_id_out);
        gauge_ctl.poll(now);
        return status;
    }

    // gauge_asks(), once the open bound allows another stream (D-109): a test that opens one
    // stream after another waits its turn, as a caller does.
    OpenStatus gauge_asks_in_turn(const std::vector<uint8_t>& message, Outcome& outcome) {
        OpenStatus status = gauge_asks(message, outcome);
        const uint64_t start = now;
        while (status == OpenStatus::RATE_LIMITED && now - start < 2100 * MS) {
            step();
            status = gauge_asks(message, outcome);
        }
        return status;
    }

    OpenStatus hub_asks(const std::vector<uint8_t>& message, Outcome& outcome,
                        uint16_t* stream_id_out = nullptr) {
        const OpenStatus status =
            hub_ctl.request(GAUGE_ADDRESS, message.data(), message.size(), false,
                            &Outcome::record, &outcome, now, stream_id_out);
        hub_ctl.poll(now);
        return status;
    }

    // A raw ctl frame from one session, as a misbehaving peer would send it.
    SendStatus inject(RadioSession& from, uint8_t to, const uint8_t* bytes, std::size_t length) {
        return from.send_ctl_frame(to, bytes, length);
    }

    // Hand-written frames from the Hub's session to the Gauge, and the other way.
    void hub_sends_data(uint16_t stream_id, uint32_t index, uint32_t total, bool open,
                        std::size_t length) {
        uint8_t frame[MAX_FRAGMENT_BYTES] = {};
        const std::vector<uint8_t> data = pattern(length, 21);
        inject(hub, GAUGE_ADDRESS, frame,
               encode_data(frame, sizeof(frame), stream_id, index, total, open, false,
                           data.data(), length));
    }

    void gauge_sends_data(uint16_t stream_id, uint32_t index, uint32_t total, bool open,
                          std::size_t length) {
        uint8_t frame[MAX_FRAGMENT_BYTES] = {};
        const std::vector<uint8_t> data = pattern(length, 22);
        inject(gauge, HUB_ADDRESS, frame,
               encode_data(frame, sizeof(frame), stream_id, index, total, open, false,
                           data.data(), length));
    }

    void sends_close(RadioSession& from, uint8_t to, uint16_t stream_id, CloseCode code) {
        uint8_t frame[MAX_FRAGMENT_BYTES] = {};
        CloseRecord close;
        close.code = static_cast<uint16_t>(code);
        inject(from, to, frame, encode_close(frame, sizeof(frame), stream_id, close));
    }

    void sends_ack(RadioSession& from, uint8_t to, uint16_t stream_id, uint32_t contiguous) {
        uint8_t frame[MAX_FRAGMENT_BYTES] = {};
        obduck::ctl_transport::AckRecord ack;
        ack.contiguous = contiguous;
        inject(from, to, frame, encode_ack(frame, sizeof(frame), stream_id, ack));
    }

    void sends_nack(RadioSession& from, uint8_t to, uint16_t stream_id, uint32_t index) {
        uint8_t frame[MAX_FRAGMENT_BYTES] = {};
        inject(from, to, frame, encode_nack(frame, sizeof(frame), stream_id, &index, 1));
    }

    StreamSlot* hub_stream() {
        for (StreamSlot& slot : hub_slots) {
            if (slot.phase != StreamPhase::FREE) {
                return &slot;
            }
        }
        return nullptr;
    }

    StreamSlot* gauge_stream() {
        for (StreamSlot& slot : gauge_slots) {
            if (slot.phase != StreamPhase::FREE) {
                return &slot;
            }
        }
        return nullptr;
    }

    uint64_t now = 0;
    std::size_t hub_slot_count_ = SLOTS;
    uint32_t hub_counter_ceiling_ = obduck::wire::COUNTER_MAX;
    LoopbackNetwork network;
    LoopbackLink hub_link{network, HUB_MAC};
    LoopbackLink gauge_link{network, GAUGE_MAC};
    MemoryEpochStore hub_store;
    MemoryEpochStore gauge_store;
    NonceSequencer hub_sequencer{hub_counter_ceiling_};
    NonceSequencer gauge_sequencer;
    RadioSession hub{hub_link, hub_sequencer};
    RadioSession gauge{gauge_link, gauge_sequencer};
    StreamSlot hub_slots[SLOTS];
    StreamSlot gauge_slots[SLOTS];
    CtlTransport hub_ctl{hub, hub_slots, hub_slot_count_};
    CtlTransport gauge_ctl{gauge, gauge_slots, SLOTS};
    Endpoint hub_end;
    Endpoint gauge_end;
    EchoResponder hub_responder;
    EchoResponder gauge_responder;
    uint32_t hub_random = 7;
    uint32_t gauge_random = 11;
};

uint16_t code_of(CloseCode code) {
    return static_cast<uint16_t>(code);
}

}  // namespace

// --- One fragment each way -----------------------------------------------------------------

OBDUCK_TEST(a_single_fragment_exchange_is_three_frames_and_nothing_else) {
    Rig rig;
    Outcome outcome;
    const std::vector<uint8_t> message = pattern(40, 3);
    OBDUCK_CHECK(rig.gauge_asks(message, outcome) == OpenStatus::OK);
    OBDUCK_CHECK(rig.run_until_done(outcome, 100 * MS));
    rig.settle(300 * MS);

    OBDUCK_CHECK_EQ(outcome.calls, 1);
    OBDUCK_CHECK_EQ(outcome.code, code_of(CloseCode::COMPLETE));
    OBDUCK_CHECK(outcome.response == message);
    // OPEN|DATA, DATA|CLOSE, and the CLOSE COMPLETE that acknowledges the response (D-079).
    OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().frames_sent, 2u);
    OBDUCK_CHECK_EQ(rig.hub_ctl.counters().frames_sent, 1u);
    OBDUCK_CHECK_EQ(rig.hub_responder.requests, 1);
    OBDUCK_CHECK_EQ(static_cast<int>(rig.hub_responder.last_peer), static_cast<int>(GAUGE_ADDRESS));
    OBDUCK_CHECK_EQ(rig.hub_ctl.counters().closed_with(CloseCode::COMPLETE), 1u);
    OBDUCK_CHECK_EQ(rig.gauge_ctl.open_streams(), static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(rig.hub_ctl.open_streams(), static_cast<std::size_t>(0));
}

OBDUCK_TEST(a_lost_response_is_sent_again_and_the_request_runs_once) {
    Rig rig;
    Outcome outcome;
    rig.gauge_end.dropper.kind = static_cast<int>(FrameKind::DATA_CLOSE);
    rig.gauge_end.dropper.limit = 1;
    OBDUCK_CHECK(rig.gauge_asks(pattern(20, 1), outcome) == OpenStatus::OK);
    OBDUCK_CHECK(rig.run_until_done(outcome, 600 * MS));
    rig.settle(300 * MS);

    OBDUCK_CHECK_EQ(outcome.code, code_of(CloseCode::COMPLETE));
    OBDUCK_CHECK_EQ(rig.hub_responder.requests, 1);
    OBDUCK_CHECK(outcome.closed_at_us - outcome.opened_at_us >= 60 * MS);
    OBDUCK_CHECK(outcome.closed_at_us - outcome.opened_at_us < 70 * MS);
    OBDUCK_CHECK_EQ(rig.hub_ctl.counters().closed_with(CloseCode::COMPLETE), 1u);
    OBDUCK_CHECK_EQ(rig.hub_ctl.open_streams(), static_cast<std::size_t>(0));
}

OBDUCK_TEST(every_frame_lost_times_out_at_500_ms_after_sends_at_0_60_180_and_420) {
    Rig rig;
    FaultConfig faults;
    faults.loss_ppm = FAULT_PPM_ALWAYS;
    rig.network.set_faults(faults);
    Outcome outcome;
    OBDUCK_CHECK(rig.gauge_asks(pattern(20, 1), outcome) == OpenStatus::OK);
    OBDUCK_CHECK(rig.run_until_done(outcome, 2000 * MS));

    // D-077 rule 9: the deadline comes before the attempt bound, so TIMEOUT, never
    // RETRY_EXHAUSTED.
    OBDUCK_CHECK_EQ(outcome.code, code_of(CloseCode::TIMEOUT));
    OBDUCK_CHECK_EQ(outcome.closed_at_us - outcome.opened_at_us, 500 * MS);
    OBDUCK_CHECK_EQ(outcome.retransmissions, 3u);
    // Four sends and the bare CLOSE TIMEOUT that tells the peer.
    OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().frames_sent, 5u);
    OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().closed_with(CloseCode::RETRY_EXHAUSTED), 0u);
}

OBDUCK_TEST(nothing_is_sent_outside_poll) {
    Rig rig;
    Outcome outcome;
    const std::vector<uint8_t> message = pattern(1000, 3);
    uint16_t stream_id = 0;
    OBDUCK_CHECK(rig.gauge_ctl.request(HUB_ADDRESS, message.data(), message.size(), false,
                                       &Outcome::record, &outcome, rig.now,
                                       &stream_id) == OpenStatus::OK);
    OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().frames_sent, 0u);
    rig.gauge_ctl.on_rt_sent(rig.now);
    OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().frames_sent, 0u);
    rig.gauge_ctl.poll(rig.now);
    OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().frames_sent, 1u);

    // The Hub hears the OPEN and owes an ACK, but sends it only from poll().
    rig.network.pump();
    OBDUCK_CHECK_EQ(rig.hub_ctl.open_streams(), static_cast<std::size_t>(1));
    OBDUCK_CHECK_EQ(rig.hub_ctl.counters().frames_sent, 0u);
    rig.hub_ctl.on_rt_sent(rig.now);
    OBDUCK_CHECK_EQ(rig.hub_ctl.counters().frames_sent, 0u);
    rig.hub_ctl.poll(rig.now);
    OBDUCK_CHECK_EQ(rig.hub_ctl.counters().frames_sent, 1u);

    // A cancel queues its CLOSE for the next poll too.
    const uint32_t before = rig.gauge_ctl.counters().frames_sent;
    OBDUCK_CHECK(rig.gauge_ctl.cancel(HUB_ADDRESS, stream_id, rig.now));
    OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().frames_sent, before);
    rig.gauge_ctl.poll(rig.now);
    OBDUCK_CHECK(rig.gauge_ctl.counters().frames_sent > before);
}

// --- Longer messages -------------------------------------------------------------------------

OBDUCK_TEST(every_length_up_to_the_maximum_crosses_both_ways_intact) {
    // The boundaries of 211-byte fragments, of 207 bytes after a close record, and of D-078's
    // 208 to 210, in a request and in its response.
    const std::size_t lengths[] = {0,   1,   206, 207, 208, 209, 210, 211, 212, 417, 418,
                                   419, 420, 421, 422, 628, 629, 630, 632, 633, 840, 841,
                                   843, 844, 1000, 1024, MAX_MESSAGE_BYTES};
    for (const std::size_t length : lengths) {
        Rig rig;
        Outcome from_gauge;
        Outcome from_hub;
        const std::vector<uint8_t> up = pattern(length, 5);
        const std::vector<uint8_t> down = pattern(length, 9);
        OBDUCK_CHECK(rig.gauge_asks(up, from_gauge) == OpenStatus::OK);
        OBDUCK_CHECK(rig.hub_asks(down, from_hub) == OpenStatus::OK);
        rig.settle(400 * MS);
        if (from_gauge.code != code_of(CloseCode::COMPLETE) || from_gauge.response != up ||
            from_hub.code != code_of(CloseCode::COMPLETE) || from_hub.response != down) {
            std::fprintf(stderr, "  length %zu: gauge %u hub %u\n", length, from_gauge.code,
                         from_hub.code);
        }
        OBDUCK_CHECK_EQ(from_gauge.code, code_of(CloseCode::COMPLETE));
        OBDUCK_CHECK(from_gauge.response == up);
        OBDUCK_CHECK_EQ(from_hub.code, code_of(CloseCode::COMPLETE));
        OBDUCK_CHECK(from_hub.response == down);
        OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().retransmissions, 0u);
        OBDUCK_CHECK_EQ(rig.hub_ctl.counters().retransmissions, 0u);
        OBDUCK_CHECK_EQ(rig.gauge_ctl.open_streams(), static_cast<std::size_t>(0));
        OBDUCK_CHECK_EQ(rig.hub_ctl.open_streams(), static_cast<std::size_t>(0));
    }
}

OBDUCK_TEST(a_210_byte_response_ends_with_an_empty_close_after_a_short_data) {
    Rig rig;
    rig.hub_responder.use_fixed = true;
    rig.hub_responder.fixed = pattern(210, 4);
    Outcome outcome;
    OBDUCK_CHECK(rig.gauge_asks(pattern(10, 1), outcome) == OpenStatus::OK);
    OBDUCK_CHECK(rig.run_until_done(outcome, 100 * MS));
    rig.settle(100 * MS);

    OBDUCK_CHECK_EQ(outcome.code, code_of(CloseCode::COMPLETE));
    OBDUCK_CHECK(outcome.response == rig.hub_responder.fixed);
    // D-078: DATA 0/2 with 210 bytes, then an empty DATA|CLOSE 1/2.
    OBDUCK_CHECK_EQ(rig.hub_ctl.counters().frames_sent, 2u);
    std::size_t closing = 0;
    for (const FrameKind kind : rig.gauge_end.kinds) {
        closing = closing + (kind == FrameKind::DATA_CLOSE ? 1 : 0);
    }
    OBDUCK_CHECK_EQ(closing, static_cast<std::size_t>(1));
}

OBDUCK_TEST(a_short_fragment_without_an_empty_close_after_it_is_malformed) {
    Rig rig;
    // The Hub's transport never sees the request; frames are written by hand instead.
    rig.hub_end.dropper.limit = -1;
    Outcome outcome;
    uint16_t stream_id = 0;
    OBDUCK_CHECK(rig.gauge_asks(pattern(10, 1), outcome, false, &stream_id) == OpenStatus::OK);
    rig.step();

    uint8_t frame[MAX_FRAGMENT_BYTES] = {};
    const std::vector<uint8_t> data = pattern(210, 2);
    std::size_t length =
        encode_data(frame, sizeof(frame), stream_id, 0, 2, false, false, data.data(), 210);
    OBDUCK_CHECK(rig.inject(rig.hub, GAUGE_ADDRESS, frame, length) == SendStatus::OK);
    CloseRecord close;
    length = encode_data_close(frame, sizeof(frame), stream_id, 1, 2, close, data.data(), 5);
    OBDUCK_CHECK(rig.inject(rig.hub, GAUGE_ADDRESS, frame, length) == SendStatus::OK);
    OBDUCK_CHECK(rig.run_until_done(outcome, 100 * MS));
    OBDUCK_CHECK_EQ(outcome.code, code_of(CloseCode::MALFORMED));
}

OBDUCK_TEST(at_ten_percent_loss_with_reorder_and_duplication_every_stream_ends_explicitly) {
  const uint64_t seeds[] = {20261223, 1, 7, 99, 12345};
  for (const uint64_t seed : seeds) {
    Rig rig;
    FaultConfig faults;
    faults.seed = seed;
    faults.loss_ppm = 100000;
    faults.duplicate_ppm = 50000;
    faults.reorder_ppm = 50000;
    rig.network.set_faults(faults);

    const std::size_t lengths[] = {0, 40, 207, 208, 210, 211, 400, 600, 843, 1024, 1051};
    int complete = 0;
    int total = 0;
    for (int round = 0; round < 4; ++round) {
        for (const std::size_t length : lengths) {
            Outcome outcome;
            const std::vector<uint8_t> message = pattern(length, static_cast<uint8_t>(round));
            OBDUCK_CHECK(rig.gauge_asks_in_turn(message, outcome) == OpenStatus::OK);
            // Every stream ends, explicitly, inside its own deadline.
            OBDUCK_CHECK(rig.run_until_done(outcome, 3000 * MS));
            OBDUCK_CHECK_EQ(outcome.calls, 1);
            total = total + 1;
            if (outcome.code == code_of(CloseCode::COMPLETE)) {
                complete = complete + 1;
                OBDUCK_CHECK(outcome.response == message);
            } else {
                // BUSY when the Hub still holds two earlier responses whose acknowledgements
                // were lost, each until its own CLOSE or deadline.
                OBDUCK_CHECK(outcome.code == code_of(CloseCode::TIMEOUT) ||
                             outcome.code == code_of(CloseCode::RETRY_EXHAUSTED) ||
                             outcome.code == code_of(CloseCode::BUSY));
            }
            rig.settle(30 * MS);
        }
    }
    std::fprintf(stderr, "  seed %llu: %d of %d complete at 10%% loss\n",
                 static_cast<unsigned long long>(seed), complete, total);
    OBDUCK_CHECK(complete * 10 >= total * 9);
    OBDUCK_CHECK(rig.network.fault_counters().reordered > 0);
    OBDUCK_CHECK(rig.network.fault_counters().duplicated > 0);
    // Every responder stream ends too: nothing is left open once the deadlines have passed.
    rig.network.clear_faults();
    rig.settle(3000 * MS);
    OBDUCK_CHECK_EQ(rig.hub_ctl.open_streams(), static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(rig.gauge_ctl.open_streams(), static_cast<std::size_t>(0));
  }
}

OBDUCK_TEST(a_gap_is_answered_by_a_nack_before_any_timeout_fires) {
    Rig rig;
    rig.hub_end.dropper.kind = static_cast<int>(FrameKind::DATA);
    rig.hub_end.dropper.frag_index = 1;
    rig.hub_end.dropper.limit = 1;
    Outcome outcome;
    OBDUCK_CHECK(rig.gauge_asks(pattern(800, 6), outcome) == OpenStatus::OK);
    OBDUCK_CHECK(rig.run_until_done(outcome, 1000 * MS));

    OBDUCK_CHECK_EQ(outcome.code, code_of(CloseCode::COMPLETE));
    OBDUCK_CHECK(rig.hub_ctl.counters().nacks_sent >= 1u);
    OBDUCK_CHECK_EQ(outcome.retransmissions, 1u);
    // Before the first 60 ms retransmission timer could have fired, with every frame waiting
    // for the last one's send report.
    OBDUCK_CHECK(outcome.closed_at_us - outcome.opened_at_us < 50 * MS);
}

OBDUCK_TEST(the_initiator_sends_only_its_open_until_it_is_acknowledged) {
    Rig rig;
    rig.hub_end.dropper.kind = static_cast<int>(FrameKind::OPEN_DATA);
    rig.hub_end.dropper.limit = 2;
    Outcome outcome;
    OBDUCK_CHECK(rig.gauge_asks(pattern(1000, 6), outcome) == OpenStatus::OK);
    rig.settle(100 * MS);
    // Two OPENs lost, at 0 and 60 ms: nothing after them went out.
    OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().frames_sent, 2u);
    OBDUCK_CHECK(rig.run_until_done(outcome, 1000 * MS));
    OBDUCK_CHECK_EQ(outcome.code, code_of(CloseCode::COMPLETE));
    OBDUCK_CHECK_EQ(rig.hub_ctl.counters().unknown_stream_frames, 0u);
}

// --- Bounds ------------------------------------------------------------------------------------

OBDUCK_TEST(a_fragment_sent_five_times_without_an_answer_closes_retry_exhausted) {
    Rig rig;
    FaultConfig faults;
    faults.loss_ppm = FAULT_PPM_ALWAYS;
    rig.network.set_faults(faults);
    Outcome outcome;
    OBDUCK_CHECK(rig.gauge_asks(pattern(1000, 1), outcome) == OpenStatus::OK);
    OBDUCK_CHECK(rig.run_until_done(outcome, 5000 * MS));
    // The OPEN at 0, 60, 180, 420 and 660 ms, then 240 ms more: 900 ms, inside the 2.5 s
    // deadline of a five-fragment stream.
    OBDUCK_CHECK_EQ(outcome.code, code_of(CloseCode::RETRY_EXHAUSTED));
    OBDUCK_CHECK_EQ(outcome.closed_at_us - outcome.opened_at_us, 900 * MS);
    OBDUCK_CHECK_EQ(outcome.retransmissions, 4u);
}

OBDUCK_TEST(the_total_attempt_bound_closes_retry_exhausted_before_any_one_fragment_runs_out) {
    Rig rig;
    // Every data fragment lost three times: each needs four sends, 20 in all, and a
    // five-fragment stream allows 2 x 5 + 8 = 18.
    rig.hub_end.dropper.limit = 3;
    rig.hub_end.dropper.kind = -1;
    Outcome outcome;
    OBDUCK_CHECK(rig.gauge_asks(pattern(1051, 2), outcome) == OpenStatus::OK);
    OBDUCK_CHECK(rig.run_until_done(outcome, 5000 * MS));
    OBDUCK_CHECK_EQ(outcome.code, code_of(CloseCode::RETRY_EXHAUSTED));
    OBDUCK_CHECK(outcome.retransmissions < 15u);
}

OBDUCK_TEST(a_long_response_moves_the_initiators_deadline_out) {
    Rig rig;
    rig.hub_responder.use_fixed = true;
    rig.hub_responder.fixed = pattern(1000, 8);
    // Hold the response's fragments 1 to 4 back for a while, so the stream is still receiving
    // past the request's own 500 ms.
    Outcome outcome;
    OBDUCK_CHECK(rig.gauge_asks(pattern(10, 1), outcome) == OpenStatus::OK);
    StreamSlot* slot = nullptr;
    while (slot == nullptr && rig.now < 100 * MS) {
        rig.step();
        for (StreamSlot& candidate : rig.gauge_slots) {
            if (candidate.phase == StreamPhase::RECEIVING_RESPONSE) {
                slot = &candidate;
            }
        }
        if (outcome.done()) {
            break;
        }
    }
    // The 1000-byte response arrived in one batch, so it completed at once; what matters is
    // that it was not held to 500 ms. Check the rule directly on a stream caught mid-response.
    if (slot != nullptr) {
        OBDUCK_CHECK(slot->deadline_us > slot->opened_at_us + 500 * MS);
    }
    OBDUCK_CHECK(rig.run_until_done(outcome, 1000 * MS));
    OBDUCK_CHECK_EQ(outcome.code, code_of(CloseCode::COMPLETE));

    // Now drop fragment 1 of the response four times; its fifth send comes after 500 ms.
    Rig slow;
    slow.hub_responder.use_fixed = true;
    slow.hub_responder.fixed = pattern(1000, 8);
    slow.gauge_end.dropper.kind = static_cast<int>(FrameKind::DATA);
    slow.gauge_end.dropper.frag_index = 1;
    slow.gauge_end.dropper.limit = 4;
    // Lose the NACKs too, so only the timer resends fragment 1.
    slow.hub_end.dropper.kind = static_cast<int>(FrameKind::NACK);
    slow.hub_end.dropper.limit = -1;
    Outcome late;
    OBDUCK_CHECK(slow.gauge_asks(pattern(10, 1), late) == OpenStatus::OK);
    OBDUCK_CHECK(slow.run_until_done(late, 3000 * MS));
    OBDUCK_CHECK_EQ(late.code, code_of(CloseCode::COMPLETE));
    OBDUCK_CHECK(late.closed_at_us - late.opened_at_us > 500 * MS);
}

OBDUCK_TEST(a_request_that_waits_for_budget_still_ends_500_ms_after_it_was_queued) {
    // D-109 part 2: the initiator's deadline runs from the request, when it is queued, so a
    // request held back by the budget gets no more than 500 ms in all.
    Rig rig;
    // RT is running, and four bare CLOSEs owed to the Gauge take the whole bucket.
    rig.hub_ctl.on_rt_sent(rig.now);
    for (uint16_t stream = 0; stream < 4; ++stream) {
        rig.gauge_sends_data(static_cast<uint16_t>(0x8100 + stream), 1, 2, false, 10);
    }
    // One frame in flight at a time: each poll sends one, and each pump reports it sent.
    for (int frame = 0; frame < 6; ++frame) {
        rig.network.pump();
        rig.hub_ctl.poll(rig.now);
    }
    OBDUCK_CHECK_EQ(rig.hub_ctl.counters().frames_sent, 4u);

    FaultConfig faults;
    faults.loss_ppm = FAULT_PPM_ALWAYS;
    rig.network.set_faults(faults);
    Outcome outcome;
    const uint64_t queued = rig.now;
    OBDUCK_CHECK(rig.hub_asks(pattern(20, 1), outcome) == OpenStatus::OK);
    // No RT for 100 ms: the bucket stays empty and the request waits.
    while (rig.now < queued + 100 * MS) {
        rig.now = rig.now + MS;
        rig.hub_ctl.poll(rig.now);
        rig.network.pump();
    }
    OBDUCK_CHECK_EQ(rig.hub_ctl.counters().frames_sent, 4u);
    uint64_t next_rt = rig.now;
    while (!outcome.done() && rig.now < queued + 2000 * MS) {
        if (rig.now >= next_rt) {
            rig.hub_ctl.on_rt_sent(rig.now);
            next_rt = next_rt + 16667;
        }
        rig.hub_ctl.poll(rig.now);
        rig.network.pump();
        rig.now = rig.now + MS;
    }
    OBDUCK_CHECK(rig.hub_ctl.counters().frames_sent > 4u);
    OBDUCK_CHECK_EQ(outcome.code, code_of(CloseCode::TIMEOUT));
    OBDUCK_CHECK_EQ(outcome.opened_at_us, queued);
    OBDUCK_CHECK_EQ(outcome.closed_at_us, queued + 500 * MS);
}

// --- Streams -------------------------------------------------------------------------------

OBDUCK_TEST(a_frame_for_an_unknown_stream_draws_unknown_stream_and_that_close_is_never_answered) {
    Rig rig;
    uint8_t frame[MAX_FRAGMENT_BYTES] = {};
    const std::vector<uint8_t> data = pattern(10, 1);
    const std::size_t length =
        encode_data(frame, sizeof(frame), 0x9234, 1, 2, false, false, data.data(), data.size());
    OBDUCK_CHECK(rig.inject(rig.gauge, HUB_ADDRESS, frame, length) == SendStatus::OK);
    rig.settle(200 * MS);

    OBDUCK_CHECK_EQ(rig.hub_ctl.counters().unknown_stream_frames, 1u);
    OBDUCK_CHECK_EQ(rig.hub_ctl.counters().closes_sent, 1u);
    OBDUCK_CHECK_EQ(rig.gauge_end.close_codes.size(), static_cast<std::size_t>(1));
    OBDUCK_CHECK_EQ(rig.gauge_end.close_codes[0], code_of(CloseCode::UNKNOWN_STREAM));
    OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().unknown_stream_frames, 1u);
    OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().frames_sent, 0u);
}

OBDUCK_TEST(a_closed_stream_is_remembered_for_2_s_and_then_forgotten) {
    Rig rig;
    Outcome outcome;
    uint16_t stream_id = 0;
    OBDUCK_CHECK(rig.gauge_asks(pattern(10, 1), outcome, false, &stream_id) == OpenStatus::OK);
    OBDUCK_CHECK(rig.run_until_done(outcome, 100 * MS));

    uint8_t frame[MAX_FRAGMENT_BYTES] = {};
    obduck::ctl_transport::AckRecord ack;
    const std::size_t length = encode_ack(frame, sizeof(frame), stream_id, ack);
    rig.settle(1000 * MS);
    // One CLOSE so far: the acknowledgement of the response. A late ACK is not a data frame, so
    // it draws nothing.
    OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().closes_sent, 1u);
    OBDUCK_CHECK(rig.inject(rig.hub, GAUGE_ADDRESS, frame, length) == SendStatus::OK);
    rig.settle(50 * MS);
    OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().closed_stream_frames, 1u);
    OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().closes_sent, 1u);

    rig.settle(1500 * MS);
    OBDUCK_CHECK(rig.inject(rig.hub, GAUGE_ADDRESS, frame, length) == SendStatus::OK);
    rig.settle(50 * MS);
    OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().unknown_stream_frames, 1u);
    OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().closes_sent, 2u);
}

OBDUCK_TEST(a_lost_final_close_is_drawn_again_by_the_repeated_last_fragment) {
    Rig rig;
    rig.hub_responder.use_fixed = true;
    rig.hub_responder.fixed = pattern(600, 3);
    rig.hub_end.dropper.kind = static_cast<int>(FrameKind::CLOSE);
    rig.hub_end.dropper.limit = 1;
    Outcome outcome;
    OBDUCK_CHECK(rig.gauge_asks(pattern(10, 1), outcome) == OpenStatus::OK);
    OBDUCK_CHECK(rig.run_until_done(outcome, 100 * MS));
    rig.settle(1000 * MS);

    OBDUCK_CHECK_EQ(outcome.code, code_of(CloseCode::COMPLETE));
    OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().closes_sent, 2u);
    OBDUCK_CHECK_EQ(rig.hub_ctl.counters().closed_with(CloseCode::TIMEOUT), 0u);
    OBDUCK_CHECK_EQ(rig.hub_ctl.counters().closed_with(CloseCode::COMPLETE), 1u);
    OBDUCK_CHECK_EQ(rig.hub_ctl.open_streams(), static_cast<std::size_t>(0));
}

OBDUCK_TEST(two_peers_opening_at_once_never_pick_the_same_stream_id) {
    Rig rig;
    rig.hub_random = 99;
    rig.gauge_random = 99;
    Outcome from_gauge;
    Outcome from_hub;
    uint16_t gauge_id = 0;
    uint16_t hub_id = 0;
    const std::vector<uint8_t> message = pattern(30, 2);
    OBDUCK_CHECK(rig.gauge_asks(message, from_gauge, false, &gauge_id) == OpenStatus::OK);
    OBDUCK_CHECK(rig.hub_asks(message, from_hub, &hub_id) == OpenStatus::OK);
    // The same random draw on both sides; the high bit by logical address tells them apart.
    OBDUCK_CHECK_EQ(gauge_id & 0x7FFF, hub_id & 0x7FFF);
    OBDUCK_CHECK_EQ(hub_id & 0x8000, 0);
    OBDUCK_CHECK_EQ(gauge_id & 0x8000, 0x8000);
    rig.settle(100 * MS);
    OBDUCK_CHECK_EQ(from_gauge.code, code_of(CloseCode::COMPLETE));
    OBDUCK_CHECK_EQ(from_hub.code, code_of(CloseCode::COMPLETE));
}

OBDUCK_TEST(an_open_from_the_wrong_half_of_the_id_space_is_malformed) {
    Rig rig;
    uint8_t frame[MAX_FRAGMENT_BYTES] = {};
    const std::vector<uint8_t> data = pattern(10, 1);
    // The Gauge is above the Hub, so its streams carry the high bit; this one does not.
    const std::size_t length =
        encode_data(frame, sizeof(frame), 0x1234, 0, 1, true, false, data.data(), data.size());
    OBDUCK_CHECK(rig.inject(rig.gauge, HUB_ADDRESS, frame, length) == SendStatus::OK);
    rig.settle(100 * MS);
    OBDUCK_CHECK_EQ(rig.hub_responder.requests, 0);
    OBDUCK_CHECK_EQ(rig.gauge_end.close_codes.size(), static_cast<std::size_t>(1));
    OBDUCK_CHECK_EQ(rig.gauge_end.close_codes[0], code_of(CloseCode::MALFORMED));
}

OBDUCK_TEST(a_third_stream_to_one_peer_is_busy_on_either_side) {
    Rig rig(1);
    FaultConfig faults;
    faults.loss_ppm = FAULT_PPM_ALWAYS;
    rig.network.set_faults(faults);
    Outcome first;
    Outcome second;
    Outcome third;
    const std::vector<uint8_t> message = pattern(10, 1);
    OBDUCK_CHECK(rig.gauge_asks(message, first) == OpenStatus::OK);
    OBDUCK_CHECK(rig.gauge_asks(message, second) == OpenStatus::OK);
    OBDUCK_CHECK(rig.gauge_asks(message, third) == OpenStatus::BUSY);
    OBDUCK_CHECK(rig.run_until_done(second, 1000 * MS));
    rig.settle(100 * MS);

    // The Hub has one slot: two multi-fragment requests at once, and the second is refused.
    rig.network.clear_faults();
    Outcome a;
    Outcome b;
    const std::vector<uint8_t> big = pattern(600, 4);
    OBDUCK_CHECK(rig.gauge_asks(big, a) == OpenStatus::OK);
    OBDUCK_CHECK(rig.gauge_asks(big, b) == OpenStatus::OK);
    rig.settle(500 * MS);
    OBDUCK_CHECK_EQ(a.code, code_of(CloseCode::COMPLETE));
    OBDUCK_CHECK_EQ(b.code, code_of(CloseCode::BUSY));
}

// --- Peer restarts (D-109 part 3) -------------------------------------------------------------

namespace {

using obduck::ctl_transport::PeerBootNonce;

PeerBootNonce boot_nonce(uint8_t fill) {
    PeerBootNonce nonce = {};
    nonce.fill(fill);
    return nonce;
}

// Keeps every frame a link at `mac` hears on `network`, as a radio recording the air would.
struct Recorder {
    Recorder(LoopbackNetwork& network, const Address& mac) : link(network, mac) {
        link.set_receive_handler(&Recorder::keep, this);
    }

    static void keep(void* context, const Frame& frame) {
        static_cast<Recorder*>(context)->frames.push_back(frame);
    }

    LoopbackLink link;
    std::vector<Frame> frames;
};

}  // namespace

OBDUCK_TEST(a_new_boot_nonce_closes_the_peers_streams_peer_restarted) {
    Rig rig;
    // The first nonce heard from a peer is learned, and hearing it again changes nothing.
    OBDUCK_CHECK(!rig.gauge_ctl.on_peer_boot_nonce(HUB_ADDRESS, boot_nonce(0xA1), rig.now, 0));
    OBDUCK_CHECK(!rig.gauge_ctl.on_peer_boot_nonce(HUB_ADDRESS, boot_nonce(0xA1), rig.now, 0));
    PeerBootNonce known = {};
    OBDUCK_CHECK(rig.gauge_ctl.peer_boot_nonce(HUB_ADDRESS, known));
    OBDUCK_CHECK(known == boot_nonce(0xA1));
    OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().peer_restarts, 0u);

    Outcome outcome;
    OBDUCK_CHECK(rig.gauge_asks(pattern(1000, 1), outcome) == OpenStatus::OK);
    rig.step();
    rig.step();
    OBDUCK_CHECK(!outcome.done());
    // An authenticated answer reports another boot: the Hub restarted, and its half of the
    // stream is gone.
    const uint32_t sent = rig.gauge_ctl.counters().frames_sent;
    OBDUCK_CHECK(rig.gauge_ctl.on_peer_boot_nonce(HUB_ADDRESS, boot_nonce(0xB2), rig.now, 0));
    OBDUCK_CHECK_EQ(outcome.calls, 1);
    OBDUCK_CHECK_EQ(outcome.code, code_of(CloseCode::PEER_RESTARTED));
    OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().peer_restarts, 1u);
    OBDUCK_CHECK_EQ(rig.gauge_ctl.open_streams(), static_cast<std::size_t>(0));
    // Nothing is sent to a boot that never knew the stream.
    rig.gauge_ctl.poll(rig.now);
    OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().frames_sent, sent);
    OBDUCK_CHECK(rig.gauge_ctl.peer_boot_nonce(HUB_ADDRESS, known));
    OBDUCK_CHECK(known == boot_nonce(0xB2));
}

OBDUCK_TEST(an_epoch_roll_over_within_one_boot_does_not_close_streams) {
    // The Hub's epoch rolls over every three frames, as it does within one boot when its
    // counter nears 0xFFFF0000. That is no restart: the stream runs on and completes.
    Rig rig(SLOTS, 3);
    rig.hub_responder.use_fixed = true;
    rig.hub_responder.fixed = pattern(1000, 8);
    const uint16_t epoch_before = rig.hub_sequencer.epoch();
    Outcome outcome;
    OBDUCK_CHECK(rig.gauge_asks(pattern(1000, 1), outcome) == OpenStatus::OK);
    OBDUCK_CHECK(rig.run_until_done(outcome, 1000 * MS));
    OBDUCK_CHECK(rig.hub_sequencer.epoch() > epoch_before);
    OBDUCK_CHECK_EQ(outcome.code, code_of(CloseCode::COMPLETE));
    OBDUCK_CHECK(outcome.response == rig.hub_responder.fixed);
    OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().peer_restarts, 0u);
}

OBDUCK_TEST(a_replayed_old_frame_after_a_receiver_reboot_does_not_close_streams) {
    // A frame the Hub sent in an earlier boot, recorded off the air.
    std::vector<Frame> recorded;
    {
        Rig before;
        Recorder recorder(before.network, GAUGE_MAC);
        before.sends_close(before.hub, GAUGE_ADDRESS, 0x1234, CloseCode::UNKNOWN_STREAM);
        before.network.pump();
        recorded = recorder.frames;
    }
    OBDUCK_CHECK_EQ(recorded.size(), static_cast<std::size_t>(1));

    // The Hub has booted again since, and the Gauge has just booted with empty replay windows,
    // so the old frame authenticates and is accepted under its older epoch.
    Rig rig;
    OBDUCK_CHECK(rig.hub_sequencer.begin_boot(rig.hub_store) == obduck::wire::SequencerStatus::OK);
    Outcome outcome;
    OBDUCK_CHECK(rig.gauge_asks(pattern(1000, 1), outcome) == OpenStatus::OK);
    rig.gauge_link.accept(recorded[0]);
    OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().frames_received, 1u);
    // Then the Hub's own frames, under its current epoch. Neither epoch says the Hub restarted.
    OBDUCK_CHECK(rig.run_until_done(outcome, 1000 * MS));
    OBDUCK_CHECK_EQ(outcome.code, code_of(CloseCode::COMPLETE));
    OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().peer_restarts, 0u);
}

OBDUCK_TEST(a_one_way_message_is_unsupported_in_this_build) {
    Rig rig;
    uint8_t frame[MAX_FRAGMENT_BYTES] = {};
    const std::vector<uint8_t> data = pattern(FRAGMENT_PAYLOAD_BYTES, 1);
    std::size_t length = encode_data(frame, sizeof(frame), 0x8123, 0, 2, true, false, data.data(),
                                     data.size());
    OBDUCK_CHECK(rig.inject(rig.gauge, HUB_ADDRESS, frame, length) == SendStatus::OK);
    CloseRecord close;
    length = encode_data_close(frame, sizeof(frame), 0x8123, 1, 2, close, data.data(), 10);
    OBDUCK_CHECK(rig.inject(rig.gauge, HUB_ADDRESS, frame, length) == SendStatus::OK);
    rig.settle(100 * MS);
    OBDUCK_CHECK_EQ(rig.hub_responder.requests, 0);
    OBDUCK_CHECK(!rig.gauge_end.close_codes.empty());
    OBDUCK_CHECK_EQ(rig.gauge_end.close_codes.back(), code_of(CloseCode::UNSUPPORTED));
}

// --- What the responder decides --------------------------------------------------------------

OBDUCK_TEST(the_critical_flag_reaches_the_responder) {
    Rig rig;
    Outcome outcome;
    OBDUCK_CHECK(rig.gauge_asks(pattern(10, 1), outcome, true) == OpenStatus::OK);
    OBDUCK_CHECK(rig.run_until_done(outcome, 100 * MS));
    OBDUCK_CHECK(rig.hub_responder.last_critical);
}

OBDUCK_TEST(a_refusal_reaches_the_initiator_as_its_close_code) {
    Rig rig;
    rig.hub_responder.refuse = true;
    rig.hub_responder.refusal = CloseCode::RATE_LIMITED;
    Outcome outcome;
    OBDUCK_CHECK(rig.gauge_asks(pattern(10, 1), outcome) == OpenStatus::OK);
    OBDUCK_CHECK(rig.run_until_done(outcome, 100 * MS));
    OBDUCK_CHECK_EQ(outcome.code, code_of(CloseCode::RATE_LIMITED));
    OBDUCK_CHECK(outcome.response.empty());
}

OBDUCK_TEST(sizes_beyond_the_bound_are_refused_before_anything_is_sent) {
    Rig rig;
    Outcome outcome;
    OBDUCK_CHECK(rig.gauge_asks(pattern(MAX_MESSAGE_BYTES + 1, 1), outcome) ==
                 OpenStatus::TOO_LARGE);
    OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().frames_sent, 0u);
    OBDUCK_CHECK(rig.gauge_ctl.request(0x33, nullptr, 0, false, &Outcome::record, &outcome,
                                       rig.now) == OpenStatus::UNKNOWN_PEER);

    rig.hub_responder.use_fixed = true;
    rig.hub_responder.fixed = pattern(MAX_MESSAGE_BYTES + 1, 1);
    OBDUCK_CHECK(rig.gauge_asks(pattern(10, 1), outcome) == OpenStatus::OK);
    OBDUCK_CHECK(rig.run_until_done(outcome, 100 * MS));
    OBDUCK_CHECK_EQ(outcome.code, code_of(CloseCode::INTERNAL_ERROR));
}

OBDUCK_TEST(a_cancelled_stream_tells_the_peer_and_runs_the_handler_once) {
    Rig rig;
    Outcome outcome;
    uint16_t stream_id = 0;
    OBDUCK_CHECK(rig.gauge_asks(pattern(1000, 1), outcome, false, &stream_id) == OpenStatus::OK);
    rig.step();
    OBDUCK_CHECK(rig.gauge_ctl.cancel(HUB_ADDRESS, stream_id, rig.now));
    rig.settle(100 * MS);
    OBDUCK_CHECK_EQ(outcome.calls, 1);
    OBDUCK_CHECK_EQ(outcome.code, code_of(CloseCode::CANCELLED));
    OBDUCK_CHECK_EQ(rig.hub_ctl.counters().closed_with(CloseCode::CANCELLED), 1u);
    OBDUCK_CHECK_EQ(rig.hub_ctl.open_streams(), static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(rig.hub_responder.requests, 0);
}

// --- Every response acknowledged, closed streams answered again (D-079) ----------------------

OBDUCK_TEST(a_lost_single_fragment_response_to_a_multi_fragment_request_is_sent_again) {
    // The review's P0: the initiator resends the request's last plain DATA, not its OPEN, so a
    // responder that had dropped the stream could never answer again.
    Rig rig;
    rig.hub_responder.use_fixed = true;
    rig.hub_responder.fixed = pattern(30, 4);
    rig.gauge_end.dropper.kind = static_cast<int>(FrameKind::DATA_CLOSE);
    rig.gauge_end.dropper.limit = 1;
    Outcome outcome;
    OBDUCK_CHECK(rig.gauge_asks(pattern(400, 2), outcome) == OpenStatus::OK);
    OBDUCK_CHECK(rig.run_until_done(outcome, 1000 * MS));
    rig.settle(300 * MS);

    OBDUCK_CHECK_EQ(outcome.code, code_of(CloseCode::COMPLETE));
    OBDUCK_CHECK(outcome.response == rig.hub_responder.fixed);
    OBDUCK_CHECK_EQ(rig.hub_responder.requests, 1);
    OBDUCK_CHECK_EQ(rig.hub_ctl.counters().closed_with(CloseCode::COMPLETE), 1u);
    OBDUCK_CHECK_EQ(rig.hub_ctl.open_streams(), static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(rig.gauge_ctl.open_streams(), static_cast<std::size_t>(0));
}

OBDUCK_TEST(a_response_lost_every_time_ends_in_a_bounded_explicit_failure) {
    Rig rig;
    rig.hub_responder.use_fixed = true;
    rig.hub_responder.fixed = pattern(30, 4);
    rig.gauge_end.dropper.kind = static_cast<int>(FrameKind::DATA_CLOSE);
    rig.gauge_end.dropper.limit = -1;
    Outcome outcome;
    OBDUCK_CHECK(rig.gauge_asks(pattern(400, 2), outcome) == OpenStatus::OK);
    OBDUCK_CHECK(rig.run_until_done(outcome, 5000 * MS));
    OBDUCK_CHECK(outcome.code == code_of(CloseCode::TIMEOUT) ||
                 outcome.code == code_of(CloseCode::RETRY_EXHAUSTED));
    OBDUCK_CHECK_EQ(rig.hub_responder.requests, 1);
    rig.settle(3000 * MS);
    OBDUCK_CHECK_EQ(rig.hub_ctl.open_streams(), static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(rig.gauge_ctl.open_streams(), static_cast<std::size_t>(0));
}

OBDUCK_TEST(a_lost_acknowledgement_of_a_single_fragment_response_is_drawn_again) {
    Rig rig;
    rig.hub_end.dropper.kind = static_cast<int>(FrameKind::CLOSE);
    rig.hub_end.dropper.limit = 1;
    Outcome outcome;
    OBDUCK_CHECK(rig.gauge_asks(pattern(20, 1), outcome) == OpenStatus::OK);
    OBDUCK_CHECK(rig.run_until_done(outcome, 100 * MS));
    rig.settle(1000 * MS);

    OBDUCK_CHECK_EQ(outcome.code, code_of(CloseCode::COMPLETE));
    // The Hub resent its response at 60 ms; the Gauge, closed, sent its CLOSE again.
    OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().closes_sent, 2u);
    OBDUCK_CHECK_EQ(rig.hub_ctl.counters().closed_with(CloseCode::COMPLETE), 1u);
    OBDUCK_CHECK_EQ(rig.hub_ctl.counters().closed_with(CloseCode::TIMEOUT), 0u);
    OBDUCK_CHECK_EQ(rig.hub_responder.requests, 1);
    OBDUCK_CHECK_EQ(rig.hub_ctl.open_streams(), static_cast<std::size_t>(0));
}

OBDUCK_TEST(a_lost_refusal_is_drawn_again_by_the_repeated_open_and_runs_nothing_twice) {
    Rig rig;
    rig.hub_responder.refuse = true;
    rig.hub_responder.refusal = CloseCode::RATE_LIMITED;
    rig.gauge_end.dropper.kind = static_cast<int>(FrameKind::CLOSE);
    rig.gauge_end.dropper.limit = 1;
    Outcome outcome;
    OBDUCK_CHECK(rig.gauge_asks(pattern(20, 1), outcome) == OpenStatus::OK);
    OBDUCK_CHECK(rig.run_until_done(outcome, 600 * MS));
    OBDUCK_CHECK_EQ(outcome.code, code_of(CloseCode::RATE_LIMITED));
    OBDUCK_CHECK_EQ(rig.hub_responder.requests, 1);
    std::size_t refusals = 0;
    for (const uint16_t code : rig.gauge_end.close_codes) {
        refusals = refusals + (code == code_of(CloseCode::RATE_LIMITED) ? 1 : 0);
    }
    OBDUCK_CHECK_EQ(refusals, static_cast<std::size_t>(2));
}

OBDUCK_TEST(each_fragment_lost_once_either_way_still_completes_with_one_run) {
    for (int index = 0; index < 5; ++index) {
        Rig up;
        up.hub_responder.use_fixed = true;
        up.hub_responder.fixed = pattern(1000, 6);
        up.hub_end.dropper.kind =
            static_cast<int>(index == 0 ? FrameKind::OPEN_DATA : FrameKind::DATA);
        up.hub_end.dropper.frag_index = index;
        up.hub_end.dropper.limit = 1;
        Outcome sent_up;
        OBDUCK_CHECK(up.gauge_asks(pattern(1051, 5), sent_up) == OpenStatus::OK);
        OBDUCK_CHECK(up.run_until_done(sent_up, 3000 * MS));
        OBDUCK_CHECK_EQ(sent_up.code, code_of(CloseCode::COMPLETE));
        OBDUCK_CHECK_EQ(up.hub_end.dropper.dropped, 1);
        OBDUCK_CHECK_EQ(up.hub_responder.requests, 1);

        Rig down;
        down.hub_responder.use_fixed = true;
        down.hub_responder.fixed = pattern(1000, 6);
        down.gauge_end.dropper.kind =
            static_cast<int>(index == 4 ? FrameKind::DATA_CLOSE : FrameKind::DATA);
        down.gauge_end.dropper.frag_index = index;
        down.gauge_end.dropper.limit = 1;
        Outcome sent_down;
        OBDUCK_CHECK(down.gauge_asks(pattern(10, 5), sent_down) == OpenStatus::OK);
        OBDUCK_CHECK(down.run_until_done(sent_down, 3000 * MS));
        OBDUCK_CHECK_EQ(sent_down.code, code_of(CloseCode::COMPLETE));
        OBDUCK_CHECK(sent_down.response == down.hub_responder.fixed);
        OBDUCK_CHECK_EQ(down.gauge_end.dropper.dropped, 1);
        OBDUCK_CHECK_EQ(down.hub_responder.requests, 1);
    }
}

OBDUCK_TEST(a_lost_ack_and_a_short_burst_still_complete) {
    Rig acked;
    acked.gauge_end.dropper.kind = static_cast<int>(FrameKind::ACK);
    acked.gauge_end.dropper.limit = 1;
    Outcome first;
    OBDUCK_CHECK(acked.gauge_asks(pattern(1051, 1), first) == OpenStatus::OK);
    OBDUCK_CHECK(acked.run_until_done(first, 3000 * MS));
    OBDUCK_CHECK_EQ(first.code, code_of(CloseCode::COMPLETE));
    OBDUCK_CHECK_EQ(acked.gauge_end.dropper.dropped, 1);

    Rig burst;
    burst.hub_responder.use_fixed = true;
    burst.hub_responder.fixed = pattern(1000, 2);
    Outcome second;
    OBDUCK_CHECK(burst.gauge_asks(pattern(1051, 1), second) == OpenStatus::OK);
    burst.step();
    burst.step();
    FaultConfig faults;
    faults.loss_ppm = FAULT_PPM_ALWAYS;
    burst.network.set_faults(faults);
    burst.settle(30 * MS);
    burst.network.clear_faults();
    OBDUCK_CHECK(burst.run_until_done(second, 3000 * MS));
    OBDUCK_CHECK_EQ(second.code, code_of(CloseCode::COMPLETE));
    OBDUCK_CHECK_EQ(burst.hub_responder.requests, 1);
}

OBDUCK_TEST(a_repeated_frame_that_still_shows_a_gap_draws_another_nack) {
    Rig rig;
    rig.gauge_end.dropper.limit = -1;
    const uint16_t stream_id = 0x8101;
    rig.gauge_sends_data(stream_id, 0, 3, true, FRAGMENT_PAYLOAD_BYTES);
    rig.step();
    rig.gauge_sends_data(stream_id, 2, 3, false, 50);
    rig.step();
    rig.step();
    OBDUCK_CHECK_EQ(rig.hub_ctl.counters().nacks_sent, 1u);
    // The NACK was lost, and fragment 2 comes again: the gap still shows.
    rig.gauge_sends_data(stream_id, 2, 3, false, 50);
    rig.step();
    rig.step();
    OBDUCK_CHECK_EQ(rig.hub_ctl.counters().nacks_sent, 2u);
}

OBDUCK_TEST(a_fragment_nacked_again_and_again_closes_after_four_resends) {
    Rig rig;
    rig.hub_end.dropper.limit = -1;
    Outcome outcome;
    uint16_t stream_id = 0;
    OBDUCK_CHECK(rig.gauge_asks(pattern(800, 1), outcome, false, &stream_id) == OpenStatus::OK);
    rig.network.pump();
    rig.sends_ack(rig.hub, GAUGE_ADDRESS, stream_id, 1);
    rig.network.pump();
    // The clock never moves, so no timer resends anything: only the NACKs do.
    for (int round = 0; round < 6 && !outcome.done(); ++round) {
        rig.gauge_ctl.on_rt_sent(rig.now);
        rig.gauge_ctl.poll(rig.now);
        rig.network.pump();
        rig.sends_nack(rig.hub, GAUGE_ADDRESS, stream_id, 1);
        rig.network.pump();
    }
    rig.gauge_ctl.on_rt_sent(rig.now);
    rig.gauge_ctl.poll(rig.now);
    OBDUCK_CHECK(outcome.done());
    OBDUCK_CHECK_EQ(outcome.code, code_of(CloseCode::RETRY_EXHAUSTED));
    OBDUCK_CHECK_EQ(outcome.retransmissions, 4u);
    OBDUCK_CHECK_EQ(rig.now, static_cast<uint64_t>(0));
}

OBDUCK_TEST(a_malformed_close_is_never_answered_to_a_known_stream_or_an_unknown_one) {
    // A CLOSE with a short record, and ACK|CLOSE, which is no valid combination.
    const uint8_t short_record[] = {0x11, 0x91, 0, 0, 0, 0, 0, 0, 0, 0, 0x10, 0x01, 0x00};
    const uint8_t ack_close[] = {0x11, 0x91, 0, 0, 0, 0, 0, 0, 0, 0, 0x14, 0, 0, 0, 0};

    Rig unknown;
    unknown.inject(unknown.hub, GAUGE_ADDRESS, short_record, sizeof(short_record));
    unknown.inject(unknown.hub, GAUGE_ADDRESS, ack_close, sizeof(ack_close));
    unknown.settle(100 * MS);
    OBDUCK_CHECK_EQ(unknown.gauge_ctl.counters().frames_malformed, 2u);
    OBDUCK_CHECK_EQ(unknown.gauge_ctl.counters().frames_sent, 0u);

    Rig known;
    known.hub_end.dropper.limit = -1;
    Outcome outcome;
    uint16_t stream_id = 0;
    OBDUCK_CHECK(known.gauge_asks(pattern(20, 1), outcome, false, &stream_id) == OpenStatus::OK);
    uint8_t frame[sizeof(short_record)] = {};
    std::memcpy(frame, short_record, sizeof(frame));
    frame[0] = static_cast<uint8_t>(stream_id);
    frame[1] = static_cast<uint8_t>(stream_id >> 8);
    known.inject(known.hub, GAUGE_ADDRESS, frame, sizeof(frame));
    known.step();
    known.step();
    OBDUCK_CHECK_EQ(outcome.code, code_of(CloseCode::MALFORMED));
    OBDUCK_CHECK_EQ(known.gauge_ctl.counters().closes_sent, 0u);
}

// --- What each side does with each frame (01-ctl-transport.md section 1.1) ------------------

OBDUCK_TEST(an_open_to_an_initiator_is_malformed_and_answered) {
    for (int receiving = 0; receiving < 2; ++receiving) {
        Rig rig;
        rig.hub_end.dropper.limit = -1;
        Outcome outcome;
        uint16_t stream_id = 0;
        OBDUCK_CHECK(rig.gauge_asks(pattern(20, 1), outcome, false, &stream_id) ==
                     OpenStatus::OK);
        rig.step();
        if (receiving != 0) {
            rig.hub_sends_data(stream_id, 0, 3, false, FRAGMENT_PAYLOAD_BYTES);
            rig.step();
            OBDUCK_CHECK(rig.gauge_stream() != nullptr &&
                         rig.gauge_stream()->phase == StreamPhase::RECEIVING_RESPONSE);
        }
        rig.hub_sends_data(stream_id, 0, 1, true, 10);
        rig.step();
        rig.step();
        OBDUCK_CHECK_EQ(outcome.code, code_of(CloseCode::MALFORMED));
        OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().closes_sent, 1u);
    }
}

OBDUCK_TEST(a_close_complete_is_never_an_answer_and_is_not_answered) {
    for (int receiving = 0; receiving < 2; ++receiving) {
        Rig rig;
        rig.hub_end.dropper.limit = -1;
        Outcome outcome;
        uint16_t stream_id = 0;
        OBDUCK_CHECK(rig.gauge_asks(pattern(20, 1), outcome, false, &stream_id) ==
                     OpenStatus::OK);
        rig.step();
        if (receiving != 0) {
            rig.hub_sends_data(stream_id, 0, 3, false, FRAGMENT_PAYLOAD_BYTES);
            rig.step();
        }
        rig.sends_close(rig.hub, GAUGE_ADDRESS, stream_id, CloseCode::COMPLETE);
        rig.step();
        rig.step();
        OBDUCK_CHECK_EQ(outcome.code, code_of(CloseCode::MALFORMED));
        OBDUCK_CHECK(outcome.response.empty());
        OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().closes_sent, 0u);
    }

    // To a responder still collecting its request, likewise.
    Rig rig;
    rig.gauge_end.dropper.limit = -1;
    rig.gauge_sends_data(0x8101, 0, 3, true, FRAGMENT_PAYLOAD_BYTES);
    rig.step();
    rig.sends_close(rig.gauge, HUB_ADDRESS, 0x8101, CloseCode::COMPLETE);
    rig.step();
    rig.step();
    OBDUCK_CHECK_EQ(rig.hub_ctl.counters().closed_with(CloseCode::MALFORMED), 1u);
    OBDUCK_CHECK_EQ(rig.hub_ctl.counters().closes_sent, 0u);
    OBDUCK_CHECK_EQ(rig.hub_responder.requests, 0);
}

OBDUCK_TEST(acks_and_nacks_to_a_side_that_is_sending_nothing_are_ignored) {
    Rig initiator;
    initiator.hub_end.dropper.limit = -1;
    Outcome outcome;
    uint16_t stream_id = 0;
    OBDUCK_CHECK(initiator.gauge_asks(pattern(20, 1), outcome, false, &stream_id) ==
                 OpenStatus::OK);
    initiator.step();
    initiator.hub_sends_data(stream_id, 0, 3, false, FRAGMENT_PAYLOAD_BYTES);
    initiator.step();
    initiator.sends_ack(initiator.hub, GAUGE_ADDRESS, stream_id, 3);
    initiator.sends_nack(initiator.hub, GAUGE_ADDRESS, stream_id, 0);
    initiator.step();
    initiator.step();
    OBDUCK_CHECK(!outcome.done());
    OBDUCK_CHECK(initiator.gauge_stream() != nullptr &&
                 initiator.gauge_stream()->phase == StreamPhase::RECEIVING_RESPONSE);

    Rig responder;
    responder.gauge_end.dropper.limit = -1;
    responder.gauge_sends_data(0x8101, 0, 3, true, FRAGMENT_PAYLOAD_BYTES);
    responder.step();
    responder.sends_ack(responder.gauge, HUB_ADDRESS, 0x8101, 3);
    responder.sends_nack(responder.gauge, HUB_ADDRESS, 0x8101, 0);
    responder.step();
    responder.step();
    OBDUCK_CHECK(responder.hub_stream() != nullptr &&
                 responder.hub_stream()->phase == StreamPhase::COLLECTING);
    OBDUCK_CHECK_EQ(responder.hub_ctl.counters().closes_sent, 0u);
}

OBDUCK_TEST(an_ack_covering_a_whole_response_does_not_close_the_responder) {
    Rig rig;
    rig.hub_responder.use_fixed = true;
    rig.hub_responder.fixed = pattern(600, 3);
    rig.gauge_end.dropper.limit = -1;
    Outcome outcome;
    uint16_t stream_id = 0;
    OBDUCK_CHECK(rig.gauge_asks(pattern(20, 1), outcome, false, &stream_id) == OpenStatus::OK);
    rig.step();
    rig.step();
    OBDUCK_CHECK(rig.hub_stream() != nullptr &&
                 rig.hub_stream()->phase == StreamPhase::RESPONDING);
    rig.sends_ack(rig.gauge, HUB_ADDRESS, stream_id, 3);
    rig.step();
    rig.step();
    // Only the CLOSE acknowledges a response's last fragment.
    OBDUCK_CHECK(rig.hub_stream() != nullptr &&
                 rig.hub_stream()->phase == StreamPhase::RESPONDING);
}

OBDUCK_TEST(fragment_zero_of_a_request_as_plain_data_is_malformed_and_answered) {
    Rig rig;
    rig.gauge_end.dropper.limit = -1;
    rig.gauge_sends_data(0x8101, 0, 3, true, FRAGMENT_PAYLOAD_BYTES);
    rig.step();
    rig.gauge_sends_data(0x8101, 0, 3, false, FRAGMENT_PAYLOAD_BYTES);
    rig.step();
    rig.step();
    OBDUCK_CHECK_EQ(rig.hub_ctl.counters().closed_with(CloseCode::MALFORMED), 1u);
    OBDUCK_CHECK_EQ(rig.hub_ctl.counters().closes_sent, 1u);
}

OBDUCK_TEST(a_failure_close_ends_a_responding_stream_with_that_code) {
    Rig rig;
    rig.hub_responder.use_fixed = true;
    rig.hub_responder.fixed = pattern(600, 3);
    rig.gauge_end.dropper.limit = -1;
    Outcome outcome;
    uint16_t stream_id = 0;
    OBDUCK_CHECK(rig.gauge_asks(pattern(20, 1), outcome, false, &stream_id) == OpenStatus::OK);
    rig.step();
    rig.step();
    rig.sends_close(rig.gauge, HUB_ADDRESS, stream_id, CloseCode::TIMEOUT);
    rig.step();
    OBDUCK_CHECK_EQ(rig.hub_ctl.counters().closed_with(CloseCode::TIMEOUT), 1u);
    OBDUCK_CHECK_EQ(rig.hub_ctl.open_streams(), static_cast<std::size_t>(0));
}

OBDUCK_TEST(the_budget_holds_while_replies_and_retransmissions_queue_up) {
    Rig rig;
    rig.hub_responder.use_fixed = true;
    rig.hub_responder.fixed = pattern(1000, 1);
    rig.gauge_responder.use_fixed = true;
    rig.gauge_responder.fixed = pattern(1000, 2);
    FaultConfig faults;
    faults.seed = 5;
    faults.loss_ppm = 100000;
    rig.network.set_faults(faults);
    Outcome outcomes[4];
    OBDUCK_CHECK(rig.gauge_asks(pattern(1051, 1), outcomes[0]) == OpenStatus::OK);
    OBDUCK_CHECK(rig.gauge_asks(pattern(1051, 2), outcomes[1]) == OpenStatus::OK);
    OBDUCK_CHECK(rig.hub_asks(pattern(1051, 3), outcomes[2]) == OpenStatus::OK);
    OBDUCK_CHECK(rig.hub_asks(pattern(1051, 4), outcomes[3]) == OpenStatus::OK);
    uint32_t most_hub = 0;
    uint32_t most_gauge = 0;
    for (int tick = 0; tick < 5000; ++tick) {
        const uint32_t hub_before = rig.hub_ctl.counters().frames_sent;
        const uint32_t gauge_before = rig.gauge_ctl.counters().frames_sent;
        rig.step();
        const uint32_t hub_sent = rig.hub_ctl.counters().frames_sent - hub_before;
        const uint32_t gauge_sent = rig.gauge_ctl.counters().frames_sent - gauge_before;
        most_hub = hub_sent > most_hub ? hub_sent : most_hub;
        most_gauge = gauge_sent > most_gauge ? gauge_sent : most_gauge;
    }
    for (const Outcome& outcome : outcomes) {
        OBDUCK_CHECK(outcome.done());
    }
    OBDUCK_CHECK(most_hub <= 4u);
    OBDUCK_CHECK(most_gauge <= 4u);
    OBDUCK_CHECK(rig.hub_ctl.counters().budget_waits + rig.gauge_ctl.counters().budget_waits > 0u);
}

// --- The budget ------------------------------------------------------------------------------

OBDUCK_TEST(never_more_than_four_ctl_frames_between_two_rt_sends) {
    Rig rig;
    rig.hub_responder.use_fixed = true;
    rig.hub_responder.fixed = pattern(1024, 3);
    uint64_t next_rt = 0;
    uint32_t frames_at_last_rt = 0;
    uint32_t most_between = 0;
    int completed = 0;
    for (int round = 0; round < 10; ++round) {
        Outcome outcome;
        OBDUCK_CHECK(rig.gauge_asks_in_turn(pattern(10, 1), outcome) == OpenStatus::OK);
        const uint64_t start = rig.now;
        while (!outcome.done() && rig.now - start < 2000 * MS) {
            rig.now = rig.now + MS;
            if (rig.now >= next_rt) {
                const uint32_t sent = rig.hub_ctl.counters().frames_sent;
                if (sent - frames_at_last_rt > most_between) {
                    most_between = sent - frames_at_last_rt;
                }
                rig.hub_ctl.on_rt_sent(rig.now);
                frames_at_last_rt = rig.hub_ctl.counters().frames_sent;
                next_rt = next_rt + 16667;
            }
            rig.hub_ctl.poll(rig.now);
            rig.gauge_ctl.poll(rig.now);
            rig.network.pump();
        }
        completed = completed + (outcome.code == code_of(CloseCode::COMPLETE) ? 1 : 0);
    }
    OBDUCK_CHECK_EQ(completed, 10);
    OBDUCK_CHECK_EQ(most_between, 4u);
    OBDUCK_CHECK(rig.hub_ctl.counters().budget_waits > 0u);
}

namespace {

// Keeps the Hub owing more ctl frames than it may send, for `duration_us`: every millisecond the
// Gauge names a stream the Hub has never heard of, and each draws a bare CLOSE UNKNOWN_STREAM.
// No stream opens, so the open bound plays no part. The Hub sends RT every `rt_period_us` until
// `rt_until_us` (0: no RT). Returns how many ctl frames the Hub sent, and the RT frames.
struct Load {
    uint32_t hub_frames = 0;
    uint32_t rt_frames = 0;
    uint32_t most_between_rt = 0;
};

Load drive_load(Rig& rig, uint16_t& next_stream, uint64_t duration_us, uint64_t rt_period_us,
                uint64_t rt_until_us) {
    Load load;
    uint64_t next_rt = rig.now;
    uint32_t frames_at_last_rt = rig.hub_ctl.counters().frames_sent;
    const uint32_t frames_at_start = rig.hub_ctl.counters().frames_sent;
    const uint64_t end = rig.now + duration_us;
    while (rig.now < end) {
        next_stream = static_cast<uint16_t>(next_stream == 0xFFFF ? 0x8001 : next_stream + 1);
        rig.gauge_sends_data(next_stream, 1, 2, false, 10);
        rig.now = rig.now + MS;
        if (rt_period_us != 0 && rig.now < rt_until_us && rig.now >= next_rt) {
            const uint32_t sent = rig.hub_ctl.counters().frames_sent;
            if (load.rt_frames > 0 && sent - frames_at_last_rt > load.most_between_rt) {
                load.most_between_rt = sent - frames_at_last_rt;
            }
            rig.hub_ctl.on_rt_sent(rig.now);
            load.rt_frames = load.rt_frames + 1;
            frames_at_last_rt = rig.hub_ctl.counters().frames_sent;
            next_rt = next_rt + rt_period_us;
        }
        rig.hub_ctl.poll(rig.now);
        rig.gauge_ctl.poll(rig.now);
        rig.network.pump();
    }
    load.hub_frames = rig.hub_ctl.counters().frames_sent - frames_at_start;
    return load;
}

}  // namespace

OBDUCK_TEST(while_rt_runs_ctl_sustains_one_frame_per_rt_frame_after_a_burst_of_four) {
    // D-109: at 60 Hz RT the Hub's ctl is held to about 60 frames a second, however much it
    // owes, where a bucket refilled to 4 on every RT send allowed 240.
    Rig rig;
    uint16_t stream = 0x8000;
    const Load load = drive_load(rig, stream, 3000 * MS, 16667, 3000 * MS + 1);
    std::fprintf(stderr, "  %u ctl frames beside %u RT frames\n", load.hub_frames, load.rt_frames);
    OBDUCK_CHECK(load.rt_frames >= 179u);
    OBDUCK_CHECK(load.hub_frames <= load.rt_frames + 4u);
    // There was more to send than the cap let out.
    OBDUCK_CHECK(load.hub_frames >= load.rt_frames - 2u);
    OBDUCK_CHECK(rig.hub_ctl.counters().budget_waits > 0u);
    OBDUCK_CHECK(load.most_between_rt <= 4u);
}

OBDUCK_TEST(once_rt_stops_the_budget_refills_to_four_every_sixtieth_again) {
    // RT for one second, then none: from 250 ms after the last RT frame the bucket is back to
    // 4 every 1/60 s, so a transfer runs at the full rate when RT is stopped.
    Rig rig;
    uint16_t stream = 0x8000;
    const Load during = drive_load(rig, stream, 1000 * MS, 16667, 1000 * MS);
    OBDUCK_CHECK(during.hub_frames <= during.rt_frames + 4u);
    const Load gap = drive_load(rig, stream, 250 * MS, 0, 0);
    const Load after = drive_load(rig, stream, 1000 * MS, 0, 0);
    const uint32_t windows = static_cast<uint32_t>(1000 * MS / 16667) + 1;
    std::fprintf(stderr, "  %u ctl frames in %u sixtieths with no RT, %u in the gap\n",
                 after.hub_frames, windows, gap.hub_frames);
    OBDUCK_CHECK(after.hub_frames > 2 * windows);
    OBDUCK_CHECK(after.hub_frames <= 4 * windows);
}

OBDUCK_TEST(with_no_rt_the_budget_refills_every_sixtieth_of_a_second) {
    Rig rig;
    Outcome outcome;
    const uint64_t start = rig.now;
    OBDUCK_CHECK(rig.gauge_asks(pattern(1051, 1), outcome) == OpenStatus::OK);
    OBDUCK_CHECK(rig.run_until_done(outcome, 2000 * MS));
    OBDUCK_CHECK_EQ(outcome.code, code_of(CloseCode::COMPLETE));
    const uint64_t windows = (rig.now - start) / 16667 + 1;
    OBDUCK_CHECK(rig.gauge_ctl.counters().frames_sent <= 4 * windows);
    OBDUCK_CHECK(rig.hub_ctl.counters().frames_sent <= 4 * windows);
}

// --- How fast a peer may open streams (D-109) --------------------------------------------------

OBDUCK_TEST(a_peer_opening_faster_than_its_closed_stream_memory_is_refused_rate_limited) {
    // Hand-written OPENs from the Gauge's session, as a peer that ignores the bound would send
    // them. Each is answered; the Gauge's transport, which never opened them, closes each
    // answer UNKNOWN_STREAM, so the Hub remembers each closed stream.
    Rig rig;
    uint16_t first = 0;
    for (uint16_t index = 0; index < 9; ++index) {
        const uint16_t stream_id = static_cast<uint16_t>(0x8200 + index);
        first = index == 0 ? stream_id : first;
        rig.gauge_sends_data(stream_id, 0, 1, true, 10);
        rig.settle(10 * MS);
    }
    // Eight fill the memory; the ninth would push out a stream closed 80 ms ago, so it is
    // refused, explicitly.
    OBDUCK_CHECK_EQ(rig.hub_responder.requests, 8);
    OBDUCK_CHECK_EQ(rig.hub_ctl.counters().opens_rate_limited, 1u);
    OBDUCK_CHECK_EQ(rig.hub_ctl.counters().closed_with(CloseCode::RATE_LIMITED), 1u);
    OBDUCK_CHECK(!rig.gauge_end.close_codes.empty());
    OBDUCK_CHECK_EQ(rig.gauge_end.close_codes.back(), code_of(CloseCode::RATE_LIMITED));

    // The first stream is still remembered, so its OPEN repeated now runs nothing twice.
    rig.gauge_sends_data(first, 0, 1, true, 10);
    rig.settle(10 * MS);
    OBDUCK_CHECK_EQ(rig.hub_responder.requests, 8);

    // Once the first closed 1.5 s ago, the responder has room for one more: it counts its own
    // closes over 1.5 s, not 2, because it closes each stream a little after the initiator.
    rig.settle(1500 * MS);
    rig.gauge_sends_data(0x8300, 0, 1, true, 10);
    rig.settle(10 * MS);
    OBDUCK_CHECK_EQ(rig.hub_responder.requests, 9);
}

OBDUCK_TEST(requests_beyond_the_closed_stream_memory_are_refused_rate_limited_and_never_silently) {
    Rig rig;
    uint64_t first_closed = 0;
    for (int index = 0; index < 8; ++index) {
        Outcome outcome;
        OBDUCK_CHECK(rig.gauge_asks(pattern(20, 1), outcome) == OpenStatus::OK);
        OBDUCK_CHECK(rig.run_until_done(outcome, 100 * MS));
        OBDUCK_CHECK_EQ(outcome.code, code_of(CloseCode::COMPLETE));
        first_closed = index == 0 ? outcome.closed_at_us : first_closed;
    }
    // The ninth within 2 s: refused at once, and no handler is left to run.
    Outcome refused;
    OBDUCK_CHECK(rig.gauge_asks(pattern(20, 1), refused) == OpenStatus::RATE_LIMITED);
    OBDUCK_CHECK_EQ(std::string(obduck::ctl_transport::open_status_name(OpenStatus::RATE_LIMITED)),
                    std::string("RATE_LIMITED"));
    OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().requests_rate_limited, 1u);
    rig.settle(50 * MS);
    OBDUCK_CHECK_EQ(refused.calls, 0);
    // Once the first is 2 s closed, the next goes.
    while (rig.now < first_closed + 2000 * MS) {
        rig.step();
    }
    Outcome later;
    OBDUCK_CHECK(rig.gauge_asks(pattern(20, 1), later) == OpenStatus::OK);
    OBDUCK_CHECK(rig.run_until_done(later, 100 * MS));
    OBDUCK_CHECK_EQ(later.code, code_of(CloseCode::COMPLETE));
}

// --- A peer that leaves --------------------------------------------------------------------

OBDUCK_TEST(forgetting_a_peer_ends_its_streams_once_and_frees_its_state) {
    Rig rig;
    OBDUCK_CHECK(!rig.gauge_ctl.on_peer_boot_nonce(HUB_ADDRESS, boot_nonce(0xA1), rig.now, 0));
    Outcome first;
    OBDUCK_CHECK(rig.gauge_asks(pattern(20, 1), first) == OpenStatus::OK);
    OBDUCK_CHECK(rig.run_until_done(first, 100 * MS));
    Outcome open;
    OBDUCK_CHECK(rig.gauge_asks(pattern(1000, 2), open) == OpenStatus::OK);
    rig.step();
    OBDUCK_CHECK_EQ(rig.gauge_ctl.peers_known(), static_cast<std::size_t>(1));
    OBDUCK_CHECK(!open.done());

    rig.gauge_ctl.forget_peer(HUB_ADDRESS, rig.now);
    OBDUCK_CHECK_EQ(open.calls, 1);
    OBDUCK_CHECK_EQ(open.code, code_of(CloseCode::CANCELLED));
    OBDUCK_CHECK_EQ(rig.gauge_ctl.open_streams(), static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(rig.gauge_ctl.peers_known(), static_cast<std::size_t>(0));
    PeerBootNonce known = {};
    OBDUCK_CHECK(!rig.gauge_ctl.peer_boot_nonce(HUB_ADDRESS, known));
    // Nothing more goes to the peer, the CLOSE the cancel would have sent included.
    const uint32_t sent = rig.gauge_ctl.counters().frames_sent;
    rig.settle(100 * MS);
    OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().frames_sent, sent);
    OBDUCK_CHECK_EQ(open.calls, 1);
}

OBDUCK_TEST(a_full_peer_table_reclaims_a_peer_the_session_no_longer_holds) {
    // As many peers as the table holds, in place of the Hub's Gauge.
    Rig rig;
    rig.hub.remove_peer(GAUGE_ADDRESS);
    for (uint8_t index = 0; index < MAX_CTL_PEERS; ++index) {
        Address mac = GAUGE_MAC;
        mac[5] = static_cast<uint8_t>(0x10 + index);
        OBDUCK_CHECK(rig.hub.add_peer(static_cast<uint8_t>(0x30 + index), mac, keys().gauge_id,
                                      keys().pair_root) == obduck::radio_session::PeerStatus::OK);
        rig.hub_ctl.on_peer_boot_nonce(static_cast<uint8_t>(0x30 + index), boot_nonce(index + 1),
                                       rig.now, 0);
    }
    OBDUCK_CHECK_EQ(rig.hub_ctl.peers_known(), MAX_CTL_PEERS);
    // One leaves the session without anyone telling the transport; another joins.
    OBDUCK_CHECK(rig.hub.remove_peer(0x33));
    OBDUCK_CHECK(rig.hub.add_peer(0x40, GAUGE_MAC, keys().gauge_id, keys().pair_root) ==
                 obduck::radio_session::PeerStatus::OK);
    rig.hub_ctl.on_peer_boot_nonce(0x40, boot_nonce(0x40), rig.now, 0);
    PeerBootNonce known = {};
    OBDUCK_CHECK(rig.hub_ctl.peer_boot_nonce(0x40, known));
    OBDUCK_CHECK(known == boot_nonce(0x40));
    OBDUCK_CHECK(!rig.hub_ctl.peer_boot_nonce(0x33, known));
    OBDUCK_CHECK_EQ(rig.hub_ctl.peers_known(), MAX_CTL_PEERS);
}

// --- One frame in flight (D-109 part 4) ------------------------------------------------------

OBDUCK_TEST(only_one_ctl_frame_is_in_flight_on_a_link_at_a_time) {
    // Five fragments each way with nothing lost. However often a side polls, it hands the link
    // its next frame only once the last has left.
    Rig rig;
    rig.hub_responder.use_fixed = true;
    rig.hub_responder.fixed = pattern(1024, 3);
    Outcome outcome;
    OBDUCK_CHECK(rig.gauge_asks(pattern(1051, 1), outcome) == OpenStatus::OK);
    uint32_t most_hub = 0;
    uint32_t most_gauge = 0;
    while (!outcome.done() && rig.now < 2000 * MS) {
        rig.now = rig.now + MS;
        for (int again = 0; again < 3; ++again) {
            rig.hub_ctl.poll(rig.now);
            rig.gauge_ctl.poll(rig.now);
        }
        const uint32_t hub_in_flight = rig.hub_link.frames_in_flight();
        const uint32_t gauge_in_flight = rig.gauge_link.frames_in_flight();
        most_hub = hub_in_flight > most_hub ? hub_in_flight : most_hub;
        most_gauge = gauge_in_flight > most_gauge ? gauge_in_flight : most_gauge;
        rig.network.pump();
    }
    OBDUCK_CHECK_EQ(outcome.code, code_of(CloseCode::COMPLETE));
    OBDUCK_CHECK(outcome.response == rig.hub_responder.fixed);
    OBDUCK_CHECK_EQ(most_hub, 1u);
    OBDUCK_CHECK_EQ(most_gauge, 1u);
    OBDUCK_CHECK(rig.hub_ctl.counters().link_waits > 0u);
    OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().send_reports_lost, 0u);
}

OBDUCK_TEST(a_send_report_that_never_comes_holds_the_link_50_ms_then_counts_a_failure) {
    // The Gauge's driver never reports a frame done. Nothing deadlocks: each frame holds the
    // link 50 ms, is counted a send failure, and the stream's own timers do the rest.
    Rig rig;
    rig.gauge_link.withhold_send_completion(true);
    Outcome outcome;
    OBDUCK_CHECK(rig.gauge_asks(pattern(20, 1), outcome) == OpenStatus::OK);
    OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().frames_sent, 1u);
    const uint64_t opened = rig.now;
    // The response arrives at once and completes the stream, but the CLOSE that acknowledges it
    // waits for the link.
    OBDUCK_CHECK(rig.run_until_done(outcome, 100 * MS));
    OBDUCK_CHECK_EQ(outcome.code, code_of(CloseCode::COMPLETE));
    while (rig.gauge_ctl.counters().frames_sent < 2u && rig.now < opened + 1000 * MS) {
        rig.step();
    }
    OBDUCK_CHECK(rig.now - opened >= 50 * MS);
    OBDUCK_CHECK(rig.now - opened < 60 * MS);
    OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().send_reports_lost, 1u);
    OBDUCK_CHECK_EQ(rig.gauge_ctl.counters().send_failures, 1u);
    rig.settle(1000 * MS);
    OBDUCK_CHECK_EQ(rig.hub_ctl.counters().closed_with(CloseCode::COMPLETE), 1u);
    OBDUCK_CHECK_EQ(rig.hub_ctl.open_streams(), static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(rig.gauge_ctl.open_streams(), static_cast<std::size_t>(0));

    // A request whose every send report is lost still ends inside its deadline.
    Outcome second;
    OBDUCK_CHECK(rig.gauge_asks(pattern(600, 2), second) == OpenStatus::OK);
    OBDUCK_CHECK(rig.run_until_done(second, 3000 * MS));
    OBDUCK_CHECK_EQ(second.code, code_of(CloseCode::COMPLETE));
    OBDUCK_CHECK(second.closed_at_us - second.opened_at_us < 2300 * MS);
}

// --- Allocation ------------------------------------------------------------------------------

namespace {

// A link with fixed storage: link_loopback's queue allocates, and this test must count only
// the transport.
class FixedLink : public obduck::link::Link {
public:
    explicit FixedLink(const Address& address) : address_(address) {
    }

    const Address& local_address() const override {
        return address_;
    }

    obduck::link::Status send(const Address& destination, const uint8_t* payload,
                              std::size_t length) override {
        if (count_ == CAPACITY || length > obduck::link::LINK_MAX_PAYLOAD_BYTES) {
            return obduck::link::Status::QUEUE_FULL;
        }
        Frame& frame = queue_[(head_ + count_) % CAPACITY];
        frame.source = address_;
        frame.destination = destination;
        frame.length = length;
        std::memcpy(frame.payload.data(), payload, length);
        count_ = count_ + 1;
        return obduck::link::Status::OK;
    }

    void set_receive_handler(obduck::link::ReceiveHandler handler, void* context) override {
        handler_ = handler;
        context_ = context;
    }

    void deliver_to(FixedLink& to) {
        std::size_t pending = count_;
        while (pending > 0) {
            const Frame frame = queue_[head_];
            head_ = (head_ + 1) % CAPACITY;
            count_ = count_ - 1;
            pending = pending - 1;
            if (to.handler_ != nullptr) {
                to.handler_(to.context_, frame);
            }
        }
    }

private:
    static constexpr std::size_t CAPACITY = 64;
    Address address_;
    Frame queue_[CAPACITY];
    std::size_t head_ = 0;
    std::size_t count_ = 0;
    obduck::link::ReceiveHandler handler_ = nullptr;
    void* context_ = nullptr;
};

struct Forwarder : public Receiver {
    void on_ctl(const RxMeta& meta, const Peer& peer, const uint8_t* body,
                std::size_t length) override {
        transport->on_frame(meta, peer, body, length, *clock);
    }

    CtlTransport* transport = nullptr;
    const uint64_t* clock = nullptr;
};

struct Tally {
    int complete = 0;
    int other = 0;

    static void record(void* context, const Completion& completion) {
        Tally* tally = static_cast<Tally*>(context);
        if (completion.code == static_cast<uint16_t>(CloseCode::COMPLETE)) {
            tally->complete = tally->complete + 1;
        } else {
            tally->other = tally->other + 1;
        }
    }
};

}  // namespace

OBDUCK_TEST(the_steady_state_allocates_nothing) {
    keys();
    FixedLink hub_link(HUB_MAC);
    FixedLink gauge_link(GAUGE_MAC);
    MemoryEpochStore hub_store;
    MemoryEpochStore gauge_store;
    NonceSequencer hub_sequencer;
    NonceSequencer gauge_sequencer;
    RadioSession hub(hub_link, hub_sequencer);
    RadioSession gauge(gauge_link, gauge_sequencer);
    hub.configure(config_for(HUB_ADDRESS, keys().hub_id));
    gauge.configure(config_for(GAUGE_ADDRESS, keys().gauge_id));
    hub.add_peer(GAUGE_ADDRESS, GAUGE_MAC, keys().gauge_id, keys().pair_root);
    gauge.add_peer(HUB_ADDRESS, HUB_MAC, keys().hub_id, keys().pair_root);
    hub_sequencer.begin_boot(hub_store);
    gauge_sequencer.begin_boot(gauge_store);

    static StreamSlot hub_slots[SLOTS];
    static StreamSlot gauge_slots[SLOTS];
    CtlTransport hub_ctl(hub, hub_slots, SLOTS);
    CtlTransport gauge_ctl(gauge, gauge_slots, SLOTS);
    uint64_t now = 0;
    uint32_t hub_random = 3;
    uint32_t gauge_random = 5;
    hub_ctl.set_random(&next_random, &hub_random);
    gauge_ctl.set_random(&next_random, &gauge_random);
    EchoResponder responder;
    hub_ctl.set_responder(&responder);
    Forwarder hub_forward;
    hub_forward.transport = &hub_ctl;
    hub_forward.clock = &now;
    Forwarder gauge_forward;
    gauge_forward.transport = &gauge_ctl;
    gauge_forward.clock = &now;
    hub.set_receiver(&hub_forward);
    gauge.set_receiver(&gauge_forward);

    static uint8_t message[MAX_MESSAGE_BYTES] = {};
    for (std::size_t index = 0; index < sizeof(message); ++index) {
        message[index] = static_cast<uint8_t>(index * 13);
    }
    const std::size_t lengths[] = {10, 210, 600, 1051};
    Tally tally;

    g_allocations = 0;
    g_count_allocations = true;
    for (int round = 0; round < 50; ++round) {
        const std::size_t length = lengths[round % 4];
        gauge_ctl.request(HUB_ADDRESS, message, length, false, &Tally::record, &tally, now);
        // 260 ms a round: no faster than the open bound's 8 streams in 2 s (D-109).
        for (int tick = 0; tick < 260; ++tick) {
            now = now + MS;
            hub_ctl.poll(now);
            gauge_ctl.poll(now);
            gauge_link.deliver_to(hub_link);
            hub_link.deliver_to(gauge_link);
        }
    }
    g_count_allocations = false;

    OBDUCK_CHECK_EQ(tally.complete, 50);
    OBDUCK_CHECK_EQ(tally.other, 0);
    OBDUCK_CHECK_EQ(g_allocations, static_cast<std::size_t>(0));
}
