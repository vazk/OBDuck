// Host fuzzing of the decoded-record parser and every G2 bounded payload.
//
// docs/17-mvp-usb-protocol.md: "Malformed input must fail closed without reset, leak,
// active-configuration mutation, or unbounded allocation."
//
// A fuzzer that only feeds valid input proves nothing, so the corpus here is deliberately
// hostile: uniform noise, bit flips and truncations of the committed vectors, streams that
// never delimit, COBS blocks whose code bytes lie, protobuf payloads whose lengths lie, and
// whole records replayed into a dispatcher out of order. Four properties are asserted on
// every iteration:
//
//   1. Nothing crashes and nothing reads out of bounds. Run under -fsanitize=address to make
//      that stronger than "it did not segfault today".
//   2. The parser allocates nothing at all. Global operator new is counted, so a future
//      change that sizes a buffer from a declared length fails this test rather than a bench.
//   3. The receiver's buffer never exceeds the frozen encoded limit.
//   4. After any amount of garbage, a known-good record still parses. A parser that cannot
//      resynchronise turns one corrupt byte into a dead link.

#include "obduck/usb_protocol/dispatcher.hpp"
#include "obduck/usb_protocol/framing.hpp"
#include "obduck/usb_protocol/messages.hpp"

#include "usb_test_support.hpp"

#include "obduck_test.hpp"

#include <cstdlib>
#include <cstddef>
#include <new>
#include <string>
#include <vector>

using namespace obduck::usb_protocol;  // NOLINT: a test of one component's whole surface

using obduck::usb_protocol::test_support::hex_bytes;
using obduck::vectors::JsonValue;
using obduck::vectors::load_vector;

// --- allocation counting -----------------------------------------------------
//
// Replacing global operator new is a blunt instrument, which is why it is armed only around
// the parse loops: the harness itself uses std::string and would otherwise be counted.

namespace {

std::size_t g_allocation_count = 0;
bool g_counting_allocations = false;

void* counted_allocate(std::size_t size) {
    if (g_counting_allocations) {
        ++g_allocation_count;
    }
    void* memory = std::malloc(size == 0 ? 1 : size);
    if (memory == nullptr) {
        std::abort();
    }
    return memory;
}

class AllocationGuard {
public:
    AllocationGuard() {
        g_allocation_count = 0;
        g_counting_allocations = true;
    }

    ~AllocationGuard() {
        g_counting_allocations = false;
    }

    AllocationGuard(const AllocationGuard&) = delete;
    AllocationGuard& operator=(const AllocationGuard&) = delete;

    std::size_t count() const {
        return g_allocation_count;
    }
};

// xorshift64*, so a failure reproduces from its seed rather than from "it happened once".
class Random {
public:
    explicit Random(uint64_t seed) : state_(seed == 0 ? 0x9e3779b97f4a7c15ull : seed) {
    }

    uint64_t next() {
        state_ ^= state_ >> 12;
        state_ ^= state_ << 25;
        state_ ^= state_ >> 27;
        return state_ * 2685821657736338717ull;
    }

    uint32_t below(uint32_t bound) {
        return static_cast<uint32_t>(next() % bound);
    }

    uint8_t byte() {
        return static_cast<uint8_t>(next() & 0xff);
    }

private:
    uint64_t state_;
};

std::vector<uint8_t> known_good_record() {
    const JsonValue vector = load_vector("usb_framing_v1.json").at("vector");
    return hex_bytes(vector.at("cobs_wire_record_hex"));
}

std::vector<std::vector<uint8_t>> seed_corpus() {
    std::vector<std::vector<uint8_t>> corpus;
    corpus.push_back(known_good_record());

    const JsonValue cases = load_vector("usb_framing_cases_v1.json").at("cases");
    for (std::size_t index = 0; index < cases.size(); ++index) {
        corpus.push_back(hex_bytes(cases.at(index).at("cobs_wire_record_hex")));
    }
    const JsonValue failures = load_vector("usb_framing_failures_v1.json").at("cases");
    for (std::size_t index = 0; index < failures.size(); ++index) {
        const JsonValue& entry = failures.at(index);
        if (entry.has("wire_stream_hex")) {
            corpus.push_back(hex_bytes(entry.at("wire_stream_hex")));
        }
    }
    return corpus;
}

// Mutates `input` in one of several deliberately nasty ways.
std::vector<uint8_t> mutate(const std::vector<uint8_t>& input, Random& random) {
    std::vector<uint8_t> output = input;
    switch (random.below(9)) {
        case 0: {  // flip bits
            if (output.empty()) {
                break;
            }
            const uint32_t flips = 1 + random.below(8);
            for (uint32_t index = 0; index < flips; ++index) {
                const std::size_t position = random.below(static_cast<uint32_t>(output.size()));
                output[position] = static_cast<uint8_t>(output[position] ^ (1u << random.below(8)));
            }
            break;
        }
        case 1: {  // truncate
            if (output.empty()) {
                break;
            }
            output.resize(random.below(static_cast<uint32_t>(output.size())));
            break;
        }
        case 2: {  // insert a delimiter in the middle, splitting one record into two
            if (output.empty()) {
                break;
            }
            output.insert(output.begin() + random.below(static_cast<uint32_t>(output.size())), 0x00);
            break;
        }
        case 3: {  // remove every delimiter, so the stream never ends a record
            std::vector<uint8_t> stripped;
            for (const uint8_t byte : output) {
                if (byte != 0x00) {
                    stripped.push_back(byte);
                }
            }
            output.swap(stripped);
            break;
        }
        case 4: {  // lie about a COBS block length
            if (output.empty()) {
                break;
            }
            output[0] = static_cast<uint8_t>(1 + random.below(255));
            break;
        }
        case 5: {  // append noise
            const uint32_t extra = random.below(64);
            for (uint32_t index = 0; index < extra; ++index) {
                output.push_back(random.byte());
            }
            break;
        }
        case 6: {  // splice two random positions
            if (output.size() < 4) {
                break;
            }
            const std::size_t cut = random.below(static_cast<uint32_t>(output.size()));
            output.erase(output.begin(), output.begin() + cut);
            break;
        }
        case 7: {  // a run longer than any legal record, with no delimiter
            output.assign(MAX_COBS_RECORD_SIZE + 1 + random.below(512), 0xff);
            break;
        }
        default: {  // uniform noise
            output.assign(random.below(4200), 0);
            for (uint8_t& byte : output) {
                byte = random.byte();
            }
            break;
        }
    }
    return output;
}

}  // namespace

void* operator new(std::size_t size) {
    return counted_allocate(size);
}

void* operator new[](std::size_t size) {
    return counted_allocate(size);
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

// --- the fuzzers -------------------------------------------------------------

OBDUCK_TEST(the_allocation_counter_itself_works) {
    // A zero-allocation claim measured by a counter that never fires would be worthless.
    std::size_t observed = 0;
    {
        AllocationGuard guard;
        volatile int* leak = new int(7);
        observed = guard.count();
        delete leak;
    }
    OBDUCK_CHECK(observed >= 1);
}

OBDUCK_TEST(the_record_parser_survives_two_hundred_thousand_hostile_streams) {
    const std::vector<std::vector<uint8_t>> corpus = seed_corpus();
    OBDUCK_CHECK(corpus.size() > 5);

    Random random(0x0BD0C1234567ull);
    RecordReceiver receiver;

    std::size_t accepted = 0;
    std::size_t discarded = 0;
    std::size_t allocations = 0;
    std::size_t high_water = 0;
    bool payload_length_consistent = true;
    bool revalidates = true;

    for (uint32_t iteration = 0; iteration < 200000; ++iteration) {
        const std::vector<uint8_t>& seed = corpus[random.below(
            static_cast<uint32_t>(corpus.size()))];
        const std::vector<uint8_t> stream = mutate(seed, random);

        AllocationGuard guard;
        for (const uint8_t byte : stream) {
            const ReceiveOutcome outcome = receiver.push(byte);
            if (outcome.status == ReceiveStatus::RECORD) {
                ++accepted;
                // Anything accepted must still pass validation when checked again, and its
                // declared payload length must be the bytes actually present.
                const ValidationResult again =
                    validate_record(receiver.decoded(), receiver.decoded_length());
                if (!again.ok()) {
                    revalidates = false;
                }
                if (outcome.validation.payload_length !=
                    receiver.decoded_length() - MIN_DECODED_RECORD_SIZE) {
                    payload_length_consistent = false;
                }
                if (outcome.validation.payload_length > MAX_PAYLOAD_SIZE) {
                    payload_length_consistent = false;
                }
            } else if (outcome.status == ReceiveStatus::DISCARDED) {
                ++discarded;
            }
        }
        allocations += guard.count();
        if (receiver.high_water() > high_water) {
            high_water = receiver.high_water();
        }
    }

    OBDUCK_CHECK_EQ(allocations, static_cast<std::size_t>(0));
    OBDUCK_CHECK(revalidates);
    OBDUCK_CHECK(payload_length_consistent);
    OBDUCK_CHECK(high_water <= MAX_COBS_RECORD_SIZE);
    // The corpus must actually exercise both outcomes; a fuzzer that only ever produces
    // rejections is not testing the accept path and vice versa.
    OBDUCK_CHECK(accepted > 100);
    OBDUCK_CHECK(discarded > 10000);
}

OBDUCK_TEST(a_known_good_record_still_parses_after_every_kind_of_garbage) {
    const std::vector<uint8_t> good = known_good_record();
    const std::vector<std::vector<uint8_t>> corpus = seed_corpus();
    Random random(0xFEEDFACE1234ull);
    RecordReceiver receiver;

    for (uint32_t iteration = 0; iteration < 20000; ++iteration) {
        const std::vector<uint8_t>& seed = corpus[random.below(
            static_cast<uint32_t>(corpus.size()))];
        const std::vector<uint8_t> garbage = mutate(seed, random);
        for (const uint8_t byte : garbage) {
            receiver.push(byte);
        }

        bool recovered = false;
        for (const uint8_t byte : good) {
            const ReceiveOutcome outcome = receiver.push(byte);
            if (outcome.status == ReceiveStatus::RECORD) {
                recovered = true;
            }
        }
        if (!recovered) {
            // Garbage that did not end in a delimiter leaves a partial block in front of the
            // good record, so one extra delimiter is all the recovery that can be required.
            receiver.push(0x00);
            for (const uint8_t byte : good) {
                const ReceiveOutcome outcome = receiver.push(byte);
                if (outcome.status == ReceiveStatus::RECORD) {
                    recovered = true;
                }
            }
        }
        OBDUCK_CHECK(recovered);
    }
}

OBDUCK_TEST(every_bounded_payload_decoder_survives_random_bytes) {
    Random random(0xA5A5C0FFEEull);
    std::size_t allocations = 0;
    std::size_t decoded_ok = 0;
    bool bounds_held = true;

    for (uint32_t iteration = 0; iteration < 120000; ++iteration) {
        uint8_t payload[MAX_PAYLOAD_SIZE];
        const std::size_t length = random.below(300);
        for (std::size_t index = 0; index < length; ++index) {
            payload[index] = random.byte();
        }

        AllocationGuard guard;
        switch (random.below(8)) {
            case 0: {
                HelloRequest message;
                if (decode_hello_request(payload, length, message)) {
                    ++decoded_ok;
                    bounds_held = bounds_held && message.console_version.length() <= 32;
                }
                break;
            }
            case 1: {
                HelloResponse message;
                if (decode_hello_response(payload, length, message)) {
                    ++decoded_ok;
                    bounds_held = bounds_held && message.device_id.length() <= 16 &&
                                  message.project_id.length() <= 16 &&
                                  message.factory_wifi_mac.length() <= 6 &&
                                  message.status.human_detail.length() <= 96;
                }
                break;
            }
            case 2: {
                GetStatusResponse message;
                if (decode_get_status_response(payload, length, message)) {
                    ++decoded_ok;
                    bounds_held = bounds_held &&
                                  message.report.dictionary_sha256.length() <= 32 &&
                                  message.report.boot_nonce.length() <= 16;
                }
                break;
            }
            case 3: {
                BeginProvisionRequest message;
                if (decode_begin_provision_request(payload, length, message)) {
                    ++decoded_ok;
                    bounds_held = bounds_held && message.transaction_id.length() <= 16 &&
                                  message.manifest.sha256.length() <= 32;
                }
                break;
            }
            case 4: {
                WriteProvisionChunkRequest message;
                if (decode_write_provision_chunk_request(payload, length, message)) {
                    ++decoded_ok;
                    bounds_held = bounds_held &&
                                  message.data.length() <= MAX_PROVISION_CHUNK_BYTES;
                }
                break;
            }
            case 5: {
                CommitProvisionRequest message;
                if (decode_commit_provision_request(payload, length, message)) {
                    ++decoded_ok;
                    bounds_held = bounds_held && message.sha256.length() <= 32;
                }
                break;
            }
            case 6: {
                SubscribeTelemetryRequest message;
                if (decode_subscribe_telemetry_request(payload, length, message)) {
                    ++decoded_ok;
                    bounds_held = bounds_held &&
                                  message.expected_dictionary_sha256.length() <= 32;
                }
                break;
            }
            default: {
                TelemetryEvent message;
                if (decode_telemetry_event(payload, length, message)) {
                    ++decoded_ok;
                    bounds_held = bounds_held &&
                                  message.signal_count <= MAX_TELEMETRY_SIGNALS &&
                                  message.age_count <= MAX_ACQUISITION_GROUPS &&
                                  message.dictionary_sha256.length() <= 32;
                }
                break;
            }
        }
        allocations += guard.count();
    }

    OBDUCK_CHECK_EQ(allocations, static_cast<std::size_t>(0));
    OBDUCK_CHECK(bounds_held);
    // Random bytes are mostly rejected, which is correct; a handful decode because short
    // random inputs are occasionally valid protobuf. If none ever did, this fuzzer would be
    // measuring the rejection path only.
    OBDUCK_CHECK(decoded_ok > 0);
}

OBDUCK_TEST(fuzzed_records_never_mutate_a_dispatchers_active_configuration) {
    MemoryStagingStore<4096> staging;
    DispatcherConfig config;
    config.origin = TransportOrigin::LOCAL_USB;
    config.device.kind = DEVICE_ROLE_HUB;
    uint8_t device_id[16];
    for (std::size_t index = 0; index < 16; ++index) {
        device_id[index] = static_cast<uint8_t>(0x10 + index);
    }
    config.device.device_id.assign(device_id, sizeof(device_id));
    config.staging = &staging;
    Dispatcher dispatcher(config);

    PeerContext peer;
    peer.role = PeerRole::CONSOLE;
    peer.transport_authenticated = true;

    Random random(0xDEADBEEF0042ull);
    const std::vector<std::vector<uint8_t>> corpus = seed_corpus();
    RecordReceiver receiver;

    for (uint32_t iteration = 0; iteration < 60000; ++iteration) {
        const std::vector<uint8_t>& seed = corpus[random.below(
            static_cast<uint32_t>(corpus.size()))];
        const std::vector<uint8_t> stream = mutate(seed, random);
        for (const uint8_t byte : stream) {
            const ReceiveOutcome outcome = receiver.push(byte);
            if (outcome.status == ReceiveStatus::NEED_MORE) {
                continue;
            }
            dispatcher.handle(outcome, peer);
        }
    }

    // No fuzzed input can activate a configuration: commit is the only path that does, and
    // it requires a complete staged bundle whose digest matches a manifest the same stream
    // supplied. Random bytes do not produce that.
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(dispatcher.device().project_revision),
                    static_cast<uint64_t>(0));
    OBDUCK_CHECK(dispatcher.device().project_id.empty());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(dispatcher.device().state_revision),
                    static_cast<uint64_t>(0));
}

OBDUCK_TEST(a_gauge_flooding_a_radio_dispatcher_changes_nothing) {
    // The authority boundary under load, not just under one polite request.
    MemoryStagingStore<4096> staging;
    DispatcherConfig config;
    config.origin = TransportOrigin::RADIO;
    config.device.kind = DEVICE_ROLE_HUB;
    config.staging = &staging;
    Dispatcher dispatcher(config);

    PeerContext gauge;
    gauge.role = PeerRole::GAUGE;
    gauge.transport_authenticated = true;

    Random random(0x1234ABCD5678ull);
    RecordReceiver receiver;
    std::size_t permission_denied = 0;
    std::size_t answered = 0;

    const uint16_t local_only[] = {0x0041, 0x0042, 0x0050, 0x0010, 0x0013};

    for (uint32_t iteration = 0; iteration < 20000; ++iteration) {
        UsbHeader header;
        header.message_type = local_only[random.below(5)];
        header.flags = FLAG_REQUEST;
        header.request_id = 1 + random.below(1000);

        std::vector<uint8_t> payload(random.below(64), 0);
        for (uint8_t& byte : payload) {
            byte = random.byte();
        }
        header.payload_length = static_cast<uint32_t>(payload.size());

        std::vector<uint8_t> wire(MAX_WIRE_RECORD_SIZE, 0);
        const std::size_t written =
            encode_record(header, payload.empty() ? nullptr : payload.data(), payload.size(),
                          wire.data(), wire.size());
        for (std::size_t index = 0; index < written; ++index) {
            const ReceiveOutcome outcome = receiver.push(wire[index]);
            if (outcome.status == ReceiveStatus::NEED_MORE) {
                continue;
            }
            const Dispatcher::Reply reply = dispatcher.handle(outcome, gauge);
            if (!reply.has_record) {
                continue;
            }
            ++answered;
            ResponseStatus preamble;
            RecordReceiver reply_receiver;
            ReceiveOutcome reply_outcome;
            for (std::size_t offset = 0; offset < reply.record_length; ++offset) {
                const ReceiveOutcome pushed = reply_receiver.push(reply.record[offset]);
                if (pushed.status != ReceiveStatus::NEED_MORE) {
                    reply_outcome = pushed;
                }
            }
            if (reply_outcome.status == ReceiveStatus::RECORD &&
                decode_response_preamble(reply_outcome.validation.payload,
                                         reply_outcome.validation.payload_length, preamble) &&
                preamble.status == static_cast<uint32_t>(StatusCode::PERMISSION_DENIED)) {
                ++permission_denied;
            }
        }
    }

    OBDUCK_CHECK_EQ(answered, permission_denied);
    OBDUCK_CHECK(permission_denied > 19000);
    OBDUCK_CHECK(!dispatcher.staging_active());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(dispatcher.device().state_revision),
                    static_cast<uint64_t>(0));
}
