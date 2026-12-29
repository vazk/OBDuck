// The ctl dispatcher end to end: two radio sessions and two ctl transports on link_loopback,
// with a dispatcher as the Hub's responder and another as the Gauge's.
//
// The Gauge asks with the client's helpers, the transport carries every fragment under the
// pair keys, and the answer is read back with the client: GetStatus, Echo at the bench's sizes
// (D-078's 210-byte response among them), a refused mutation, the echo rate, and the types a
// Gauge does not handle.
//
// The keys are the committed test vectors' PUBLIC test keys. Nothing here is a provisioned key.

#include "obduck/ctl_dispatch/client.hpp"
#include "obduck/ctl_dispatch/dispatcher.hpp"

#include "obduck/link_loopback/link_loopback.hpp"
#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/json.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "obduck_test.hpp"

#include "control.pb.h"

#include <array>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

using obduck::boot_identity::BootNonce;
using obduck::boot_identity::CommandTarget;
using obduck::boot_identity::ZERO_BOOT_NONCE;
using obduck::crypto::AeadKey;
using obduck::ctl_dispatch::AnswerStatus;
using obduck::ctl_dispatch::CommandAnswer;
using obduck::ctl_dispatch::CtlClient;
using obduck::ctl_dispatch::CtlDispatcher;
using obduck::ctl_dispatch::DetailCode;
using obduck::ctl_dispatch::ECHO_BUCKET_TOKENS;
using obduck::ctl_dispatch::StatusProvider;
using obduck::ctl_transport::CloseCode;
using obduck::ctl_transport::Completion;
using obduck::ctl_transport::CtlTransport;
using obduck::ctl_transport::MAX_MESSAGE_BYTES;
using obduck::ctl_transport::OpenStatus;
using obduck::ctl_transport::StreamSlot;
using obduck::link::Address;
using obduck::link_loopback::LoopbackLink;
using obduck::link_loopback::LoopbackNetwork;
using obduck::radio_session::Peer;
using obduck::radio_session::RadioSession;
using obduck::radio_session::Receiver;
using obduck::radio_session::RxMeta;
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

const BootNonce BOOT_NONCE = {{0x3c, 0x91, 0x02, 0x7e, 0x44, 0x05, 0xb6, 0x07, 0x18, 0x09, 0xfa,
                               0x0b, 0x2c, 0x0d, 0x6e, 0x0f}};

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

std::vector<uint8_t> pattern(std::size_t length, uint8_t seed) {
    std::vector<uint8_t> bytes(length);
    for (std::size_t index = 0; index < length; ++index) {
        bytes[index] = static_cast<uint8_t>(seed + 29 * index + (index >> 6));
    }
    return bytes;
}

struct Outcome {
    int calls = 0;
    uint16_t code = 0xFFFF;
    std::vector<uint8_t> response;

    bool done() const {
        return calls > 0;
    }

    bool completed() const {
        return calls == 1 && code == static_cast<uint16_t>(CloseCode::COMPLETE);
    }

    static void record(void* context, const Completion& completion) {
        Outcome* outcome = static_cast<Outcome*>(context);
        outcome->calls = outcome->calls + 1;
        outcome->code = completion.code;
        outcome->response.assign(completion.response,
                                 completion.response + completion.response_length);
    }
};

struct Endpoint : public Receiver {
    void on_ctl(const RxMeta& meta, const Peer& peer, const uint8_t* body,
                std::size_t length) override {
        transport->on_frame(meta, peer, body, length, *clock);
    }

    CtlTransport* transport = nullptr;
    const uint64_t* clock = nullptr;
};

// What the Hub reports. Nothing the dispatcher can reach changes it.
struct HubState : public StatusProvider {
    void fill_status(obduck_ctl_StatusReport& report) override {
        report.hub_device_id.size = 16;
        std::memcpy(report.hub_device_id.bytes, keys().hub_id.data(), 16);
        report.project_id.size = 16;
        std::memcpy(report.project_id.bytes, keys().project_id.data(), 16);
        report.project_revision = 2;
        report.state_revision = state_revision;
        report.streaming = streaming;
        report.can_mode = obduck_ctl_CanMode_CAN_MODE_LISTEN_ONLY;
    }

    bool streaming = true;
    uint32_t state_revision = 41;
};

// A Hub at 0x01 and a Gauge at 0x20, paired, each with a transport and a dispatcher. The Hub's
// dispatcher is a command target; the Gauge's is not.
struct Rig {
    Rig() {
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
        hub_ctl.set_responder(&hub_dispatch);
        gauge_ctl.set_responder(&gauge_dispatch);
        target.begin_boot(BOOT_NONCE);
    }

    void step(uint64_t delta_us = MS) {
        now = now + delta_us;
        hub_ctl.poll(now);
        gauge_ctl.poll(now);
        network.pump();
    }

    // Runs until the stream ends, then long enough for the final CLOSE to reach the responder.
    bool run(const Outcome& outcome, uint64_t limit_us = 5000 * MS) {
        const uint64_t start = now;
        while (!outcome.done() && now - start < limit_us) {
            step();
        }
        step();
        step();
        return outcome.done();
    }

    // The Gauge asks the Hub and waits for the answer.
    Outcome gauge_asks(const uint8_t* message, std::size_t length, bool critical = false) {
        Outcome outcome;
        if (gauge_ctl.request(HUB_ADDRESS, message, length, critical, &Outcome::record, &outcome,
                              now) != OpenStatus::OK) {
            return outcome;
        }
        gauge_ctl.poll(now);
        run(outcome);
        return outcome;
    }

    Outcome hub_asks(const uint8_t* message, std::size_t length) {
        Outcome outcome;
        if (hub_ctl.request(GAUGE_ADDRESS, message, length, false, &Outcome::record, &outcome,
                            now) != OpenStatus::OK) {
            return outcome;
        }
        hub_ctl.poll(now);
        run(outcome);
        return outcome;
    }

    // GetStatus from the Gauge, with this nonce.
    Outcome get_status(uint32_t request_id, const BootNonce& nonce) {
        const std::size_t length =
            client.build_get_status(keys().gauge_id, request_id, nonce, out, sizeof(out));
        return gauge_asks(out, length);
    }

    uint64_t now = 0;
    LoopbackNetwork network;
    LoopbackLink hub_link{network, HUB_MAC};
    LoopbackLink gauge_link{network, GAUGE_MAC};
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
    Endpoint hub_end;
    Endpoint gauge_end;
    CommandTarget target;
    HubState state;
    CtlDispatcher hub_dispatch{target, state};
    CtlDispatcher gauge_dispatch;
    CtlClient client;
    uint8_t out[MAX_MESSAGE_BYTES] = {};
    uint32_t hub_random = 7;
    uint32_t gauge_random = 11;
};

uint16_t code_of(CloseCode code) {
    return static_cast<uint16_t>(code);
}

bool names_this_boot(const CommandAnswer& answer) {
    return answer.is_report() && answer.report.boot_nonce.size == 16 &&
           std::memcmp(answer.report.boot_nonce.bytes, BOOT_NONCE.data(), 16) == 0 &&
           answer.report.hub_device_id.size == 16 &&
           std::memcmp(answer.report.hub_device_id.bytes, keys().hub_id.data(), 16) == 0;
}

}  // namespace

OBDUCK_TEST(get_status_crosses_the_radio_and_names_the_hub_and_its_boot) {
    Rig rig;
    // A Gauge that does not know the nonce asks with the wildcard and learns it.
    const Outcome first = rig.get_status(0x1001, ZERO_BOOT_NONCE);
    OBDUCK_CHECK(first.completed());
    CommandAnswer answer;
    OBDUCK_CHECK(rig.client.read_get_status_answer(first.response.data(), first.response.size(),
                                                   0x1001, answer) == AnswerStatus::OK);
    OBDUCK_CHECK(names_this_boot(answer));
    OBDUCK_CHECK(answer.report.streaming);
    OBDUCK_CHECK_EQ(answer.report.state_revision, 41u);

    // Then asks with the nonce it learned.
    BootNonce learned = {};
    std::memcpy(learned.data(), answer.report.boot_nonce.bytes, 16);
    const Outcome second = rig.get_status(0x1002, learned);
    OBDUCK_CHECK(second.completed());
    OBDUCK_CHECK(rig.client.read_get_status_answer(second.response.data(), second.response.size(),
                                                   0x1002, answer) == AnswerStatus::OK);
    OBDUCK_CHECK(names_this_boot(answer));
    OBDUCK_CHECK_EQ(rig.hub_dispatch.counters().status_reports, 2u);
}

OBDUCK_TEST(get_status_with_a_stale_nonce_crosses_as_a_command_result) {
    Rig rig;
    BootNonce stale = BOOT_NONCE;
    stale[0] = static_cast<uint8_t>(stale[0] ^ 0xff);
    const Outcome outcome = rig.get_status(0x2001, stale);
    OBDUCK_CHECK(outcome.completed());
    CommandAnswer answer;
    OBDUCK_CHECK(rig.client.read_get_status_answer(outcome.response.data(),
                                                   outcome.response.size(), 0x2001,
                                                   answer) == AnswerStatus::OK);
    OBDUCK_CHECK(answer.is_result());
    OBDUCK_CHECK_EQ(answer.result.status, obduck_ctl_StatusCode_STATUS_CODE_WRONG_STATE);
}

OBDUCK_TEST(echo_comes_back_byte_identical_at_every_bench_size) {
    Rig rig;
    const std::size_t sizes[] = {0, 64, 200, 211, 212, 600, 1024};
    uint32_t sequence = 1;
    for (const std::size_t size : sizes) {
        const std::vector<uint8_t> payload = pattern(size, static_cast<uint8_t>(size + 3));
        const std::size_t length =
            rig.client.build_echo(sequence, payload.data(), payload.size(), rig.out,
                                  sizeof(rig.out));
        OBDUCK_CHECK(length > 0);
        const Outcome outcome = rig.gauge_asks(rig.out, length);
        OBDUCK_CHECK(outcome.completed());
        static obduck_ctl_EchoResponse response;
        OBDUCK_CHECK(rig.client.read_echo_answer(outcome.response.data(), outcome.response.size(),
                                                 sequence, response) == AnswerStatus::OK);
        OBDUCK_CHECK_EQ(static_cast<std::size_t>(response.payload.size), size);
        OBDUCK_CHECK(size == 0 || std::memcmp(response.payload.bytes, payload.data(), size) == 0);
        if (size == 200) {
            // A 200-byte echo's response is a 210-byte envelope: D-078's short fragment and
            // empty closing DATA|CLOSE carried it.
            OBDUCK_CHECK_EQ(outcome.response.size(), static_cast<std::size_t>(210));
        }
        sequence = sequence + 1;
    }
    OBDUCK_CHECK_EQ(rig.hub_dispatch.counters().echoes, 7u);
    OBDUCK_CHECK_EQ(rig.hub_dispatch.counters().echoes_rate_limited, 0u);
}

OBDUCK_TEST(a_mutation_over_the_radio_is_refused_and_changes_nothing) {
    Rig rig;
    // Everything a mutation could need is valid: the pair keys, the Gauge's own sender ID, a
    // nonzero request ID, and the nonce a GetStatus has just reported.
    const Outcome status = rig.get_status(0x3001, ZERO_BOOT_NONCE);
    CommandAnswer answer;
    OBDUCK_CHECK(rig.client.read_get_status_answer(status.response.data(), status.response.size(),
                                                   0x3001, answer) == AnswerStatus::OK);
    OBDUCK_CHECK(names_this_boot(answer));

    obduck_ctl_CommandRequest command = obduck_ctl_CommandRequest_init_zero;
    command.sender_id.size = 16;
    std::memcpy(command.sender_id.bytes, keys().gauge_id.data(), 16);
    command.request_id = 0x3002;
    command.boot_nonce.size = 16;
    std::memcpy(command.boot_nonce.bytes, answer.report.boot_nonce.bytes, 16);
    command.which_command = obduck_ctl_CommandRequest_set_streaming_tag;
    command.command.set_streaming.enabled = false;
    const std::size_t length = rig.client.build_command(command, rig.out, sizeof(rig.out));
    OBDUCK_CHECK(length > 0);
    const Outcome refused = rig.gauge_asks(rig.out, length);
    OBDUCK_CHECK(refused.completed());
    OBDUCK_CHECK(rig.client.read_command_answer(refused.response.data(), refused.response.size(),
                                                obduck_ctl_CommandRequest_set_streaming_tag,
                                                0x3002, answer) == AnswerStatus::OK);
    OBDUCK_CHECK(answer.is_result());
    OBDUCK_CHECK_EQ(answer.result.status, obduck_ctl_StatusCode_STATUS_CODE_PERMISSION_DENIED);
    OBDUCK_CHECK_EQ(answer.result.detail_code, static_cast<uint32_t>(DetailCode::LOCAL_USB_ONLY));

    OBDUCK_CHECK(rig.state.streaming);
    OBDUCK_CHECK_EQ(rig.state.state_revision, 41u);
    OBDUCK_CHECK_EQ(rig.target.cached_entry_count(), static_cast<std::size_t>(0));
    // And the Hub still says so.
    const Outcome after = rig.get_status(0x3003, ZERO_BOOT_NONCE);
    OBDUCK_CHECK(rig.client.read_get_status_answer(after.response.data(), after.response.size(),
                                                   0x3003, answer) == AnswerStatus::OK);
    OBDUCK_CHECK(answer.report.streaming);
    OBDUCK_CHECK_EQ(answer.report.state_revision, 41u);
}

OBDUCK_TEST(echoes_over_the_open_bound_are_refused_rate_limited_before_the_echo_bucket) {
    // D-109 holds a peer to 8 streams in any 2 s, which is tighter than echo's bucket of ten,
    // one back per 100 ms (D-079 rule 6). So over the radio the transport refuses the ninth
    // echo, RATE_LIMITED, before the Hub's bucket can run dry; the bucket's own refusal is
    // ctl_dispatch_test's.
    Rig rig;
    const std::vector<uint8_t> payload = pattern(16, 5);
    for (uint32_t index = 0; index < 8; ++index) {
        const std::size_t length =
            rig.client.build_echo(index, payload.data(), payload.size(), rig.out, sizeof(rig.out));
        OBDUCK_CHECK(rig.gauge_asks(rig.out, length).completed());
    }
    const std::size_t length =
        rig.client.build_echo(8, payload.data(), payload.size(), rig.out, sizeof(rig.out));
    Outcome refused;
    OBDUCK_CHECK(rig.gauge_ctl.request(HUB_ADDRESS, rig.out, length, false, &Outcome::record,
                                       &refused, rig.now) == OpenStatus::RATE_LIMITED);
    OBDUCK_CHECK_EQ(rig.hub_dispatch.counters().echoes, 8u);
    OBDUCK_CHECK_EQ(rig.hub_dispatch.counters().echoes_rate_limited, 0u);
    OBDUCK_CHECK(ECHO_BUCKET_TOKENS > 8u);
    // Two seconds on, the next goes.
    const uint64_t start = rig.now;
    while (rig.now - start < 2000 * MS) {
        rig.step();
    }
    OBDUCK_CHECK(rig.gauge_asks(rig.out, length).completed());
    OBDUCK_CHECK_EQ(rig.hub_dispatch.counters().echoes, 9u);
}

OBDUCK_TEST(the_gauge_answers_echo_and_closes_a_command_request_unsupported) {
    Rig rig;
    const std::vector<uint8_t> payload = pattern(300, 6);
    std::size_t length =
        rig.client.build_echo(77, payload.data(), payload.size(), rig.out, sizeof(rig.out));
    const Outcome echo = rig.hub_asks(rig.out, length);
    OBDUCK_CHECK(echo.completed());
    static obduck_ctl_EchoResponse response;
    OBDUCK_CHECK(rig.client.read_echo_answer(echo.response.data(), echo.response.size(), 77,
                                             response) == AnswerStatus::OK);
    OBDUCK_CHECK(std::memcmp(response.payload.bytes, payload.data(), payload.size()) == 0);

    length = rig.client.build_get_status(keys().hub_id, 0x4001, ZERO_BOOT_NONCE, rig.out,
                                         sizeof(rig.out));
    const Outcome command = rig.hub_asks(rig.out, length);
    OBDUCK_CHECK_EQ(command.calls, 1);
    OBDUCK_CHECK_EQ(command.code, code_of(CloseCode::UNSUPPORTED));
    OBDUCK_CHECK_EQ(rig.gauge_dispatch.counters().unsupported, 1u);
}

OBDUCK_TEST(a_critical_flag_that_disagrees_with_the_envelope_reaches_the_initiator_malformed) {
    Rig rig;
    const std::size_t length = rig.client.build_get_status(keys().gauge_id, 0x5001,
                                                           ZERO_BOOT_NONCE, rig.out,
                                                           sizeof(rig.out));
    // The client's envelope is not critical; the OPEN says it is.
    const Outcome outcome = rig.gauge_asks(rig.out, length, true);
    OBDUCK_CHECK_EQ(outcome.calls, 1);
    OBDUCK_CHECK_EQ(outcome.code, code_of(CloseCode::MALFORMED));
    OBDUCK_CHECK_EQ(rig.hub_dispatch.counters().critical_mismatches, 1u);
    OBDUCK_CHECK_EQ(rig.hub_dispatch.counters().status_reports, 0u);
}
