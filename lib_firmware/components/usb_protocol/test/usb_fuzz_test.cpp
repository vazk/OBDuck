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
//
// The payload decoders are fuzzed from the committed message vectors, all twenty G2 payloads,
// at lengths up to the 2048-byte payload cap. The dispatcher is fuzzed with mutated request
// payloads re-framed with a valid CRC, so they reach the handlers, against a rig in which a
// commit could activate: staging, SHA-256 and a counting activator are all present.
//
// The object transfer (D-094) gets the same two treatments: every object payload decoder from
// the exchange corpus's requests and responses, and a Gauge's dispatcher with object staging,
// SHA-256 and an activator that checks its own precondition on every call.

#include "obduck/crypto/crypto.hpp"
#include "obduck/usb_protocol/dispatcher.hpp"
#include "obduck/usb_protocol/framing.hpp"
#include "obduck/usb_protocol/messages.hpp"
#include "obduck/usb_protocol/object_messages.hpp"

#include "usb_test_support.hpp"

#include "obduck_test.hpp"

#include <cstdlib>
#include <cstddef>
#include <cstring>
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

    // A position in [0, bound). `bound` is never zero.
    std::size_t index_below(std::size_t bound) {
        return static_cast<std::size_t>(next() % bound);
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

// --- payload mutation --------------------------------------------------------------------------

// A payload under mutation. A fixed buffer, so mutating allocates nothing, and never longer
// than one record carries.
struct PayloadBuffer {
    uint8_t bytes[MAX_PAYLOAD_SIZE] = {};
    std::size_t length = 0;

    void load(const std::vector<uint8_t>& source) {
        length = source.size() < MAX_PAYLOAD_SIZE ? source.size() : MAX_PAYLOAD_SIZE;
        if (length != 0) {
            std::memcpy(bytes, source.data(), length);
        }
    }
};

// Bytes protobuf reads specially: field number zero, small varints, common keys, a lone
// continuation bit, all bits set.
const uint8_t INTERESTING_BYTES[] = {0x00, 0x01, 0x02, 0x08, 0x0a, 0x10, 0x12, 0x7f, 0x80, 0xff};

// One mutation of `buffer`, chosen at random. `donor` is another seed, for the splice.
void mutate_payload(PayloadBuffer& buffer, const std::vector<uint8_t>& donor, Random& random) {
    uint8_t* const bytes = buffer.bytes;
    std::size_t& length = buffer.length;
    switch (random.below(10)) {
        case 0: {  // flip one to eight bits
            if (length == 0) {
                break;
            }
            const uint32_t flips = 1 + random.below(8);
            for (uint32_t index = 0; index < flips; ++index) {
                const std::size_t position = random.index_below(length);
                bytes[position] = static_cast<uint8_t>(bytes[position] ^ (1u << random.below(8)));
            }
            break;
        }
        case 1: {  // truncate
            if (length != 0) {
                length = random.index_below(length);
            }
            break;
        }
        case 2: {  // insert up to sixteen random bytes anywhere
            std::size_t count = 1 + random.below(16);
            if (count > MAX_PAYLOAD_SIZE - length) {
                count = MAX_PAYLOAD_SIZE - length;
            }
            const std::size_t at = random.index_below(length + 1);
            std::memmove(bytes + at + count, bytes + at, length - at);
            for (std::size_t index = 0; index < count; ++index) {
                bytes[at + index] = random.byte();
            }
            length = length + count;
            break;
        }
        case 3: {  // delete a run
            if (length == 0) {
                break;
            }
            const std::size_t at = random.index_below(length);
            const std::size_t count = 1 + random.index_below(length - at);
            std::memmove(bytes + at, bytes + at + count, length - at - count);
            length = length - count;
            break;
        }
        case 4: {  // one byte protobuf reads specially
            if (length != 0) {
                bytes[random.index_below(length)] =
                    INTERESTING_BYTES[random.index_below(sizeof(INTERESTING_BYTES))];
            }
            break;
        }
        case 5: {  // a run of itself again at the end: a field sent twice, a repeated field grown
            if (length == 0) {
                break;
            }
            const std::size_t at = random.index_below(length);
            std::size_t count = 1 + random.index_below(length - at);
            if (count > MAX_PAYLOAD_SIZE - length) {
                count = MAX_PAYLOAD_SIZE - length;
            }
            std::memcpy(bytes + length, bytes + at, count);
            length = length + count;
            break;
        }
        case 6: {  // this payload's head and another's tail
            const std::size_t keep = random.index_below(length + 1);
            const std::size_t from = donor.empty() ? 0 : random.index_below(donor.size());
            std::size_t count = donor.size() - from;
            if (count > MAX_PAYLOAD_SIZE - keep) {
                count = MAX_PAYLOAD_SIZE - keep;
            }
            if (count != 0) {
                std::memcpy(bytes + keep, donor.data() + from, count);
            }
            length = keep + count;
            break;
        }
        case 7: {  // noise appended, to any length up to the payload cap
            const std::size_t target = length + random.index_below(MAX_PAYLOAD_SIZE - length + 1);
            for (std::size_t index = length; index < target; ++index) {
                bytes[index] = random.byte();
            }
            length = target;
            break;
        }
        case 8: {  // a length or a value that lies by one to three
            if (length == 0) {
                break;
            }
            const std::size_t at = random.index_below(length);
            const uint32_t delta = 1 + random.below(3);
            bytes[at] = static_cast<uint8_t>(random.below(2) == 0 ? bytes[at] + delta
                                                                  : bytes[at] - delta);
            break;
        }
        default: {  // noise, of any length up to the payload cap
            length = random.index_below(MAX_PAYLOAD_SIZE + 1);
            for (std::size_t index = 0; index < length; ++index) {
                bytes[index] = random.byte();
            }
            break;
        }
    }
}

// --- the G2 payloads ---------------------------------------------------------------------------

// The nineteen G2 messages and the preamble every response begins with.
enum class G2Payload : uint8_t {
    HELLO_REQUEST,
    HELLO_RESPONSE,
    GET_STATUS_REQUEST,
    GET_STATUS_RESPONSE,
    BEGIN_PROVISION_REQUEST,
    BEGIN_PROVISION_RESPONSE,
    WRITE_PROVISION_CHUNK_REQUEST,
    WRITE_PROVISION_CHUNK_RESPONSE,
    GET_PROVISION_STATUS_REQUEST,
    GET_PROVISION_STATUS_RESPONSE,
    COMMIT_PROVISION_REQUEST,
    COMMIT_PROVISION_RESPONSE,
    ABORT_PROVISION_REQUEST,
    ABORT_PROVISION_RESPONSE,
    SUBSCRIBE_TELEMETRY_REQUEST,
    SUBSCRIBE_TELEMETRY_RESPONSE,
    UNSUBSCRIBE_TELEMETRY_REQUEST,
    UNSUBSCRIBE_TELEMETRY_RESPONSE,
    TELEMETRY_EVENT,
    RESPONSE_PREAMBLE
};

constexpr std::size_t G2_PAYLOAD_COUNT = 20;

// Indexed by G2Payload; the names are the vectors' `message` field.
const char* const G2_PAYLOAD_NAMES[G2_PAYLOAD_COUNT] = {
    "obduck.usb.HelloRequest",
    "obduck.usb.HelloResponse",
    "obduck.usb.GetStatusRequest",
    "obduck.usb.GetStatusResponse",
    "obduck.usb.BeginProvisionRequest",
    "obduck.usb.BeginProvisionResponse",
    "obduck.usb.WriteProvisionChunkRequest",
    "obduck.usb.WriteProvisionChunkResponse",
    "obduck.usb.GetProvisionStatusRequest",
    "obduck.usb.GetProvisionStatusResponse",
    "obduck.usb.CommitProvisionRequest",
    "obduck.usb.CommitProvisionResponse",
    "obduck.usb.AbortProvisionRequest",
    "obduck.usb.AbortProvisionResponse",
    "obduck.usb.SubscribeTelemetryRequest",
    "obduck.usb.SubscribeTelemetryResponse",
    "obduck.usb.UnsubscribeTelemetryRequest",
    "obduck.usb.UnsubscribeTelemetryResponse",
    "obduck.usb.TelemetryEvent",
    "obduck.usb.ResponsePreamble",
};

std::size_t index_of(G2Payload payload) {
    return static_cast<std::size_t>(payload);
}

struct PayloadSeed {
    G2Payload payload = G2Payload::HELLO_REQUEST;
    std::vector<uint8_t> bytes;
    // A WriteProvisionChunk whose data is one byte over the 1024-byte bound.
    bool over_chunk_bound = false;
};

bool payload_named(const std::string& message, G2Payload& payload_out) {
    for (std::size_t index = 0; index < G2_PAYLOAD_COUNT; ++index) {
        if (message == G2_PAYLOAD_NAMES[index]) {
            payload_out = static_cast<G2Payload>(index);
            return true;
        }
    }
    return false;
}

bool is_response(G2Payload payload) {
    const std::string name = G2_PAYLOAD_NAMES[index_of(payload)];
    const std::string suffix = "Response";
    return name.size() > suffix.size() &&
           name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0;
}

const uint8_t TRANSACTION_BYTES[16] = {0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37,
                                       0x38, 0x39, 0x3a, 0x3b, 0x3c, 0x3d, 0x3e, 0x3f};

template <typename Message>
std::vector<uint8_t> encoded(const Message& message,
                             bool (*encoder)(const Message&, uint8_t*, std::size_t,
                                             std::size_t&)) {
    std::vector<uint8_t> out(MAX_PAYLOAD_SIZE, 0);
    std::size_t length = 0;
    if (!encoder(message, out.data(), out.size(), length)) {
        std::abort();
    }
    out.resize(length);
    return out;
}

void append_varint(std::vector<uint8_t>& out, uint64_t value) {
    while (value >= 0x80) {
        out.push_back(static_cast<uint8_t>(value | 0x80));
        value = value >> 7;
    }
    out.push_back(static_cast<uint8_t>(value));
}

// Every case in usb_messages_v1.json, accepted, tolerated and rejected, under the message it
// names. Any response is also a preamble: field 1 of every response is its status. And the
// three the vectors lack: GetProvisionStatusRequest, UnsubscribeTelemetryRequest, and a
// chunk one byte over its bound.
std::vector<PayloadSeed> g2_payload_seeds() {
    std::vector<PayloadSeed> seeds;
    const JsonValue vectors = load_vector("usb_messages_v1.json");
    const char* const groups[] = {"cases", "tolerated", "rejected"};
    for (const char* group : groups) {
        const JsonValue& cases = vectors.at(group);
        for (std::size_t index = 0; index < cases.size(); ++index) {
            const std::string message = cases.at(index).at("message").as_string();
            const std::vector<uint8_t> bytes = hex_bytes(cases.at(index).at("encoded_hex"));
            PayloadSeed seed;
            seed.bytes = bytes;
            if (message == "obduck.usb.ResponseStatus") {
                // A status on its own: as field 1 of a response it is a preamble.
                seed.payload = G2Payload::RESPONSE_PREAMBLE;
                seed.bytes.assign(1, 0x0a);
                append_varint(seed.bytes, bytes.size());
                seed.bytes.insert(seed.bytes.end(), bytes.begin(), bytes.end());
                seeds.push_back(seed);
                continue;
            }
            if (!payload_named(message, seed.payload)) {
                // The object transfer's and IdentifyGauge's cases (D-094) seed the object fuzz
                // below, whose object_payload_seeds() aborts on a name neither set knows.
                continue;
            }
            seeds.push_back(seed);
            if (is_response(seed.payload)) {
                seed.payload = G2Payload::RESPONSE_PREAMBLE;
                seeds.push_back(seed);
            }
        }
    }

    GetProvisionStatusRequest status_request;
    status_request.transaction_id.assign(TRANSACTION_BYTES, sizeof(TRANSACTION_BYTES));
    PayloadSeed status_seed;
    status_seed.payload = G2Payload::GET_PROVISION_STATUS_REQUEST;
    status_seed.bytes = encoded(status_request, encode_get_provision_status_request);
    seeds.push_back(status_seed);

    PayloadSeed unsubscribe_seed;
    unsubscribe_seed.payload = G2Payload::UNSUBSCRIBE_TELEMETRY_REQUEST;
    unsubscribe_seed.bytes = encoded(UnsubscribeTelemetryRequest(),
                                     encode_unsubscribe_telemetry_request);
    seeds.push_back(unsubscribe_seed);

    // Field 3, data, 1025 bytes long, after a valid transaction ID and offset.
    WriteProvisionChunkRequest chunk;
    chunk.transaction_id.assign(TRANSACTION_BYTES, sizeof(TRANSACTION_BYTES));
    chunk.offset = 1024;
    PayloadSeed over_bound;
    over_bound.payload = G2Payload::WRITE_PROVISION_CHUNK_REQUEST;
    over_bound.over_chunk_bound = true;
    over_bound.bytes = encoded(chunk, encode_write_provision_chunk_request);
    over_bound.bytes.push_back(0x1a);
    append_varint(over_bound.bytes, MAX_PROVISION_CHUNK_BYTES + 1);
    for (std::size_t index = 0; index <= MAX_PROVISION_CHUNK_BYTES; ++index) {
        over_bound.bytes.push_back(static_cast<uint8_t>(index * 13 + 1));
    }
    seeds.push_back(over_bound);
    return seeds;
}

struct DecodeCheck {
    bool decoded = false;
    bool bounds_held = true;
    // A decoded chunk's data length.
    std::size_t chunk_bytes = 0;
};

// The bounds are schema/usb.options' (a string's max_size less its terminator).
bool status_within(const ResponseStatus& status) {
    return status.human_detail.length() <= 96;
}

bool report_within(const StatusReport& report) {
    return report.project_id.length() <= 16 && report.hub_device_id.length() <= 16 &&
           report.boot_nonce.length() <= 16 && report.dictionary_sha256.length() <= 32 &&
           report.fw_version.length() <= 32;
}

// Decodes `data` as `payload` and checks every bounded field of what it decoded.
DecodeCheck decode_checked(G2Payload payload, const uint8_t* data, std::size_t length) {
    DecodeCheck check;
    switch (payload) {
        case G2Payload::HELLO_REQUEST: {
            HelloRequest message;
            check.decoded = decode_hello_request(data, length, message);
            check.bounds_held = message.console_version.length() <= 32;
            break;
        }
        case G2Payload::HELLO_RESPONSE: {
            HelloResponse message;
            check.decoded = decode_hello_response(data, length, message);
            check.bounds_held = status_within(message.status) &&
                                message.hardware_revision.length() <= 32 &&
                                message.firmware_version.length() <= 32 &&
                                message.factory_wifi_mac.length() <= 6 &&
                                message.device_id.length() <= 16 &&
                                message.project_id.length() <= 16 &&
                                message.pending_transaction_id.length() <= 16;
            break;
        }
        case G2Payload::GET_STATUS_REQUEST: {
            GetStatusRequest message;
            check.decoded = decode_get_status_request(data, length, message);
            break;
        }
        case G2Payload::GET_STATUS_RESPONSE: {
            GetStatusResponse message;
            check.decoded = decode_get_status_response(data, length, message);
            check.bounds_held = status_within(message.status) && report_within(message.report) &&
                                message.pending_transaction_id.length() <= 16;
            break;
        }
        case G2Payload::BEGIN_PROVISION_REQUEST: {
            BeginProvisionRequest message;
            check.decoded = decode_begin_provision_request(data, length, message);
            check.bounds_held = message.transaction_id.length() <= 16 &&
                                message.manifest.target_device_id.length() <= 16 &&
                                message.manifest.target_hardware.length() <= 32 &&
                                message.manifest.project_id.length() <= 16 &&
                                message.manifest.sha256.length() <= 32;
            break;
        }
        case G2Payload::BEGIN_PROVISION_RESPONSE: {
            BeginProvisionResponse message;
            check.decoded = decode_begin_provision_response(data, length, message);
            check.bounds_held =
                status_within(message.status) && message.transaction_id.length() <= 16;
            break;
        }
        case G2Payload::WRITE_PROVISION_CHUNK_REQUEST: {
            WriteProvisionChunkRequest message;
            check.decoded = decode_write_provision_chunk_request(data, length, message);
            check.bounds_held = message.transaction_id.length() <= 16 &&
                                message.data.length() <= MAX_PROVISION_CHUNK_BYTES;
            check.chunk_bytes = message.data.length();
            break;
        }
        case G2Payload::WRITE_PROVISION_CHUNK_RESPONSE: {
            WriteProvisionChunkResponse message;
            check.decoded = decode_write_provision_chunk_response(data, length, message);
            check.bounds_held = status_within(message.status);
            break;
        }
        case G2Payload::GET_PROVISION_STATUS_REQUEST: {
            GetProvisionStatusRequest message;
            check.decoded = decode_get_provision_status_request(data, length, message);
            check.bounds_held = message.transaction_id.length() <= 16;
            break;
        }
        case G2Payload::GET_PROVISION_STATUS_RESPONSE: {
            GetProvisionStatusResponse message;
            check.decoded = decode_get_provision_status_response(data, length, message);
            check.bounds_held = status_within(message.status) &&
                                message.transaction_id.length() <= 16 &&
                                message.manifest_sha256.length() <= 32;
            break;
        }
        case G2Payload::COMMIT_PROVISION_REQUEST: {
            CommitProvisionRequest message;
            check.decoded = decode_commit_provision_request(data, length, message);
            check.bounds_held =
                message.transaction_id.length() <= 16 && message.sha256.length() <= 32;
            break;
        }
        case G2Payload::COMMIT_PROVISION_RESPONSE: {
            CommitProvisionResponse message;
            check.decoded = decode_commit_provision_response(data, length, message);
            check.bounds_held = status_within(message.status);
            break;
        }
        case G2Payload::ABORT_PROVISION_REQUEST: {
            AbortProvisionRequest message;
            check.decoded = decode_abort_provision_request(data, length, message);
            check.bounds_held = message.transaction_id.length() <= 16;
            break;
        }
        case G2Payload::ABORT_PROVISION_RESPONSE: {
            AbortProvisionResponse message;
            check.decoded = decode_abort_provision_response(data, length, message);
            check.bounds_held = status_within(message.status);
            break;
        }
        case G2Payload::SUBSCRIBE_TELEMETRY_REQUEST: {
            SubscribeTelemetryRequest message;
            check.decoded = decode_subscribe_telemetry_request(data, length, message);
            check.bounds_held = message.expected_dictionary_sha256.length() <= 32;
            break;
        }
        case G2Payload::SUBSCRIBE_TELEMETRY_RESPONSE: {
            SubscribeTelemetryResponse message;
            check.decoded = decode_subscribe_telemetry_response(data, length, message);
            check.bounds_held =
                status_within(message.status) && message.dictionary_sha256.length() <= 32;
            break;
        }
        case G2Payload::UNSUBSCRIBE_TELEMETRY_REQUEST: {
            UnsubscribeTelemetryRequest message;
            check.decoded = decode_unsubscribe_telemetry_request(data, length, message);
            break;
        }
        case G2Payload::UNSUBSCRIBE_TELEMETRY_RESPONSE: {
            UnsubscribeTelemetryResponse message;
            check.decoded = decode_unsubscribe_telemetry_response(data, length, message);
            check.bounds_held = status_within(message.status);
            break;
        }
        case G2Payload::TELEMETRY_EVENT: {
            TelemetryEvent message;
            check.decoded = decode_telemetry_event(data, length, message);
            check.bounds_held = message.signal_count <= MAX_TELEMETRY_SIGNALS &&
                                message.age_count <= MAX_ACQUISITION_GROUPS &&
                                message.dictionary_sha256.length() <= 32;
            break;
        }
        case G2Payload::RESPONSE_PREAMBLE: {
            ResponseStatus message;
            check.decoded = decode_response_preamble(data, length, message);
            check.bounds_held = status_within(message);
            break;
        }
    }
    return check;
}

// --- a dispatcher in which a commit could activate ----------------------------------------------

constexpr std::size_t FUZZ_STAGING_CAPACITY = 4096;
// Two chunks: one at the 1024-byte cap and a 76-byte tail. Small, because every byte of a
// record is two CRC passes and the fuzz has a second to run in.
constexpr std::size_t FUZZ_BUNDLE_BYTES = 1100;

// A staging slot that records an access past its capacity, which MemoryStagingStore would
// refuse without saying so.
class WatchedStagingStore : public StagingStore {
public:
    std::size_t capacity() const override {
        return FUZZ_STAGING_CAPACITY;
    }

    bool clear() override {
        std::memset(bytes_, 0, sizeof(bytes_));
        return true;
    }

    bool write(std::size_t offset, const uint8_t* data, std::size_t length) override {
        if (!within(offset, length)) {
            return false;
        }
        if (length != 0) {
            std::memcpy(bytes_ + offset, data, length);
        }
        return true;
    }

    bool read(std::size_t offset, uint8_t* out, std::size_t length) const override {
        if (!within(offset, length)) {
            return false;
        }
        if (length != 0) {
            std::memcpy(out, bytes_ + offset, length);
        }
        return true;
    }

    bool accessed_out_of_bounds() const {
        return out_of_bounds_;
    }

private:
    bool within(std::size_t offset, std::size_t length) const {
        if (offset > FUZZ_STAGING_CAPACITY || length > FUZZ_STAGING_CAPACITY - offset) {
            out_of_bounds_ = true;
            return false;
        }
        return true;
    }

    uint8_t bytes_[FUZZ_STAGING_CAPACITY] = {};
    mutable bool out_of_bounds_ = false;
};

// SHA-256, as production computes it, of what the dispatcher reads back from staging. The
// dispatcher feeds blocks and crypto::sha256 is one-shot, so the bytes are held here.
class StagedSha256 : public Digest {
public:
    void reset() override {
        length_ = 0;
    }

    void update(const uint8_t* data, std::size_t length) override {
        if (length > sizeof(buffer_) - length_) {
            overflowed_ = true;
            return;
        }
        std::memcpy(buffer_ + length_, data, length);
        length_ = length_ + length;
    }

    void finish(uint8_t* out_32) override {
        finishes_ = finishes_ + 1;
        obduck::crypto::Sha256Digest digest = {};
        obduck::crypto::sha256(buffer_, length_, digest);
        std::memcpy(out_32, digest.data(), digest.size());
    }

    // How many commits got as far as the digest, the last check before the activator.
    uint32_t finishes() const {
        return finishes_;
    }

    bool overflowed() const {
        return overflowed_;
    }

private:
    uint8_t buffer_[FUZZ_STAGING_CAPACITY] = {};
    std::size_t length_ = 0;
    uint32_t finishes_ = 0;
    bool overflowed_ = false;
};

// Accepts every activation, so one the fuzz should never reach changes the device as a real
// one would, and counts them. Also counts the ones handed exactly the valid bundle, which is
// what a fully valid commit would stage.
class CountingActivator : public ConfigurationActivator {
public:
    explicit CountingActivator(const std::vector<uint8_t>& valid_bundle)
        : valid_bundle_(valid_bundle) {
    }

    ActivationResult activate(const StagingStore& staging, std::size_t length,
                              const BundleManifest& manifest) override {
        (void)manifest;
        calls = calls + 1;
        if (length == valid_bundle_.size() && length <= sizeof(staged_) &&
            staging.read(0, staged_, length) &&
            std::memcmp(staged_, valid_bundle_.data(), length) == 0) {
            calls_with_valid_bundle = calls_with_valid_bundle + 1;
        }
        ActivationResult result;
        result.activated = true;
        return result;
    }

    uint32_t calls = 0;
    uint32_t calls_with_valid_bundle = 0;

private:
    const std::vector<uint8_t>& valid_bundle_;
    uint8_t staged_[FUZZ_STAGING_CAPACITY] = {};
};

struct RequestSeed {
    MessageType type = MessageType::HELLO;
    std::vector<uint8_t> payload;
};

const MessageType G2_REQUESTS[] = {
    MessageType::HELLO,
    MessageType::GET_STATUS,
    MessageType::BEGIN_PROVISION,
    MessageType::WRITE_PROVISION_CHUNK,
    MessageType::GET_PROVISION_STATUS,
    MessageType::COMMIT_PROVISION,
    MessageType::ABORT_PROVISION,
    MessageType::SUBSCRIBE_TELEMETRY,
    MessageType::UNSUBSCRIBE_TELEMETRY,
};

constexpr std::size_t G2_REQUEST_COUNT = sizeof(G2_REQUESTS) / sizeof(G2_REQUESTS[0]);

// The type a G2 request payload travels under; false for a response, an event or the preamble.
bool request_type_of(G2Payload payload, MessageType& type_out) {
    switch (payload) {
        case G2Payload::HELLO_REQUEST:
            type_out = MessageType::HELLO;
            return true;
        case G2Payload::GET_STATUS_REQUEST:
            type_out = MessageType::GET_STATUS;
            return true;
        case G2Payload::BEGIN_PROVISION_REQUEST:
            type_out = MessageType::BEGIN_PROVISION;
            return true;
        case G2Payload::WRITE_PROVISION_CHUNK_REQUEST:
            type_out = MessageType::WRITE_PROVISION_CHUNK;
            return true;
        case G2Payload::GET_PROVISION_STATUS_REQUEST:
            type_out = MessageType::GET_PROVISION_STATUS;
            return true;
        case G2Payload::COMMIT_PROVISION_REQUEST:
            type_out = MessageType::COMMIT_PROVISION;
            return true;
        case G2Payload::ABORT_PROVISION_REQUEST:
            type_out = MessageType::ABORT_PROVISION;
            return true;
        case G2Payload::SUBSCRIBE_TELEMETRY_REQUEST:
            type_out = MessageType::SUBSCRIBE_TELEMETRY;
            return true;
        case G2Payload::UNSUBSCRIBE_TELEMETRY_REQUEST:
            type_out = MessageType::UNSUBSCRIBE_TELEMETRY;
            return true;
        default:
            return false;
    }
}

// Its position in G2_REQUESTS, or G2_REQUEST_COUNT for any other type.
std::size_t request_index(uint16_t type) {
    for (std::size_t index = 0; index < G2_REQUEST_COUNT; ++index) {
        if (static_cast<uint16_t>(G2_REQUESTS[index]) == type) {
            return index;
        }
    }
    return G2_REQUEST_COUNT;
}

// Frames a request as a decoded record, header, payload and a valid CRC, and validates it as
// the receiver does once COBS is undone. COBS and the receiver are the record parser fuzz's
// subject; leaving them out here halves the time per byte, which buys the dispatcher more
// iterations.
class RequestLink {
public:
    // The dispatcher's reply, and whether the record validated and reached it.
    Dispatcher::Reply send(Dispatcher& dispatcher, const PeerContext& peer, uint16_t type,
                           uint32_t request_id, const uint8_t* payload, std::size_t length,
                           bool& delivered) {
        UsbHeader header;
        header.message_type = type;
        header.flags = FLAG_REQUEST;
        header.request_id = request_id;
        header.payload_length = static_cast<uint32_t>(length);
        write_header(header, record_);
        if (length != 0) {
            std::memcpy(record_ + HEADER_SIZE, payload, length);
        }
        const std::size_t body_length = HEADER_SIZE + length;
        const uint16_t crc = crc16_ccitt_false(record_, body_length);
        record_[body_length] = static_cast<uint8_t>(crc & 0xff);
        record_[body_length + 1] = static_cast<uint8_t>(crc >> 8);

        ReceiveOutcome outcome;
        outcome.validation = validate_record(record_, body_length + CRC_SIZE);
        delivered = outcome.validation.ok();
        if (!delivered) {
            return Dispatcher::Reply();
        }
        outcome.status = ReceiveStatus::RECORD;
        return dispatcher.handle(outcome, peer);
    }

private:
    uint8_t record_[MAX_DECODED_RECORD_SIZE] = {};
};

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

OBDUCK_TEST(every_g2_payload_decoder_survives_mutations_of_the_committed_vectors) {
    const std::vector<PayloadSeed> seeds = g2_payload_seeds();
    std::size_t seeded[G2_PAYLOAD_COUNT] = {};
    for (const PayloadSeed& seed : seeds) {
        seeded[index_of(seed.payload)] = seeded[index_of(seed.payload)] + 1;
    }
    for (std::size_t index = 0; index < G2_PAYLOAD_COUNT; ++index) {
        const std::string name = G2_PAYLOAD_NAMES[index];
        OBDUCK_CHECK_EQ(name + (seeded[index] > 0 ? " seeded" : " unseeded"), name + " seeded");
    }

    Random random(0xA5A5C0FFEEull);
    PayloadBuffer buffer;
    std::size_t allocations = 0;
    std::size_t decoded[G2_PAYLOAD_COUNT] = {};
    std::size_t longest = 0;
    std::size_t chunks_at_bound = 0;
    std::size_t over_bound_refused = 0;
    std::size_t over_bound_decoded = 0;
    bool bounds_held = true;

    for (uint32_t iteration = 0; iteration < 60000; ++iteration) {
        const PayloadSeed& seed = seeds[random.index_below(seeds.size())];
        buffer.load(seed.bytes);
        // One in sixteen goes in as committed, so every accept path and both sides of the chunk
        // bound are reached exactly; the rest take one to three mutations.
        const bool mutated = random.below(16) != 0;
        if (mutated) {
            const uint32_t mutations = 1 + random.below(3);
            for (uint32_t index = 0; index < mutations; ++index) {
                mutate_payload(buffer, seeds[random.index_below(seeds.size())].bytes, random);
            }
        }
        // Mostly read as its own message; one in four as another, which is how a reply to the
        // wrong request, or a request under the wrong type, arrives.
        const G2Payload payload =
            random.below(4) == 0
                ? static_cast<G2Payload>(random.below(static_cast<uint32_t>(G2_PAYLOAD_COUNT)))
                : seed.payload;
        if (buffer.length > longest) {
            longest = buffer.length;
        }

        AllocationGuard guard;
        const DecodeCheck check = decode_checked(payload, buffer.bytes, buffer.length);
        allocations += guard.count();

        bounds_held = bounds_held && check.bounds_held;
        if (check.decoded) {
            decoded[index_of(payload)] = decoded[index_of(payload)] + 1;
            if (payload == G2Payload::WRITE_PROVISION_CHUNK_REQUEST &&
                check.chunk_bytes == MAX_PROVISION_CHUNK_BYTES) {
                ++chunks_at_bound;
            }
        }
        if (seed.over_chunk_bound && !mutated && payload == seed.payload) {
            if (check.decoded) {
                ++over_bound_decoded;
            } else {
                ++over_bound_refused;
            }
        }
    }

    OBDUCK_CHECK_EQ(allocations, static_cast<std::size_t>(0));
    OBDUCK_CHECK(bounds_held);
    // Every decoder's accept path ran, not only its refusals.
    for (std::size_t index = 0; index < G2_PAYLOAD_COUNT; ++index) {
        const std::string name = G2_PAYLOAD_NAMES[index];
        OBDUCK_CHECK_EQ(name + (decoded[index] > 0 ? " decoded" : " never decoded"),
                        name + " decoded");
    }
    // The 1024-byte chunk bound was met from both sides, and inputs reached the payload cap.
    OBDUCK_CHECK(chunks_at_bound > 0);
    OBDUCK_CHECK(over_bound_refused > 0);
    OBDUCK_CHECK_EQ(over_bound_decoded, static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(longest, MAX_PAYLOAD_SIZE);
}

OBDUCK_TEST(fuzzed_requests_never_activate_a_configuration_or_change_the_active_one) {
    // A device provisioned at revision 5 into one project, so a rollback, a wrong target and
    // another project (refused WRONG_TARGET on a provisioned device, D-086) are all checks a
    // commit could get wrong. The manifest names the device's own project at a higher revision,
    // so the transaction stages and the fuzz reaches the commit.
    uint8_t device_id[16];
    uint8_t project_id[16];
    for (std::size_t index = 0; index < 16; ++index) {
        device_id[index] = static_cast<uint8_t>(0x10 + index);
        project_id[index] = static_cast<uint8_t>(0xa0 + index);
    }
    uint8_t dictionary[32];
    for (std::size_t index = 0; index < 32; ++index) {
        dictionary[index] = static_cast<uint8_t>(index * 7 + 3);
    }

    // The bundle the manifest names, and the bundle the chunks carry. Each byte of one is the
    // other's XOR 0xa5, so every chunk seed differs from the valid bundle in every byte.
    std::vector<uint8_t> valid_bundle(FUZZ_BUNDLE_BYTES);
    std::vector<uint8_t> chunked_bundle(FUZZ_BUNDLE_BYTES);
    for (std::size_t index = 0; index < FUZZ_BUNDLE_BYTES; ++index) {
        valid_bundle[index] = static_cast<uint8_t>(index * 131 + (index >> 8) * 7 + 1);
        chunked_bundle[index] = static_cast<uint8_t>(valid_bundle[index] ^ 0xa5);
    }

    WatchedStagingStore staging;
    StagedSha256 digest;
    CountingActivator activator(valid_bundle);
    DispatcherConfig config;
    config.origin = TransportOrigin::LOCAL_USB;
    config.device.kind = DEVICE_ROLE_HUB;
    // The hardware string the manifest below names, as Hello reports it (D-093).
    config.device.hardware_revision.assign("obduck-hub");
    config.device.device_id.assign(device_id, sizeof(device_id));
    config.device.project_id.assign(project_id, sizeof(project_id));
    config.device.project_revision = 5;
    config.device.state_revision = 3;
    config.device.dictionary_sha256.assign(dictionary, sizeof(dictionary));
    config.staging = &staging;
    config.digest = &digest;
    config.activator = &activator;
    Dispatcher dispatcher(config);

    PeerContext console;
    console.role = PeerRole::CONSOLE;
    console.transport_authenticated = true;

    // What a Console sends to provision this device, valid in every field; only the staged
    // bytes are not the ones the manifest's SHA-256 names.
    BundleManifest manifest;
    manifest.bundle_format_version = SUPPORTED_BUNDLE_FORMAT_VERSION;
    manifest.target_device_id.assign(device_id, sizeof(device_id));
    manifest.target_hardware.assign("obduck-hub");
    manifest.project_id.assign(project_id, sizeof(project_id));
    manifest.project_revision = 6;
    manifest.encoded_size = FUZZ_BUNDLE_BYTES;
    manifest.decoded_size_limit = FUZZ_STAGING_CAPACITY;
    obduck::crypto::Sha256Digest valid_digest = {};
    obduck::crypto::sha256(valid_bundle.data(), valid_bundle.size(), valid_digest);
    manifest.sha256.assign(valid_digest.data(), valid_digest.size());

    std::vector<RequestSeed> seeds;
    HelloRequest hello;
    hello.console_protocol_major = PROTOCOL_MAJOR;
    hello.console_version.assign("fuzz");
    const std::size_t seed_hello = seeds.size();
    seeds.push_back({MessageType::HELLO, encoded(hello, encode_hello_request)});
    seeds.push_back(
        {MessageType::GET_STATUS, encoded(GetStatusRequest(), encode_get_status_request)});

    BeginProvisionRequest begin;
    begin.transaction_id.assign(TRANSACTION_BYTES, sizeof(TRANSACTION_BYTES));
    begin.has_manifest = true;
    begin.manifest = manifest;
    begin.replace_pending = true;
    const std::size_t seed_begin = seeds.size();
    seeds.push_back(
        {MessageType::BEGIN_PROVISION, encoded(begin, encode_begin_provision_request)});

    const std::size_t seed_first_chunk = seeds.size();
    for (std::size_t offset = 0; offset < FUZZ_BUNDLE_BYTES;
         offset += MAX_PROVISION_CHUNK_BYTES) {
        WriteProvisionChunkRequest chunk;
        chunk.transaction_id.assign(TRANSACTION_BYTES, sizeof(TRANSACTION_BYTES));
        chunk.offset = static_cast<uint32_t>(offset);
        const std::size_t left = FUZZ_BUNDLE_BYTES - offset;
        chunk.data.assign(chunked_bundle.data() + offset,
                          left < MAX_PROVISION_CHUNK_BYTES ? left : MAX_PROVISION_CHUNK_BYTES);
        seeds.push_back({MessageType::WRITE_PROVISION_CHUNK,
                         encoded(chunk, encode_write_provision_chunk_request)});
    }
    const std::size_t chunk_count = seeds.size() - seed_first_chunk;

    GetProvisionStatusRequest status;
    status.transaction_id.assign(TRANSACTION_BYTES, sizeof(TRANSACTION_BYTES));
    seeds.push_back({MessageType::GET_PROVISION_STATUS,
                     encoded(status, encode_get_provision_status_request)});

    CommitProvisionRequest commit;
    commit.transaction_id.assign(TRANSACTION_BYTES, sizeof(TRANSACTION_BYTES));
    commit.sha256 = manifest.sha256;
    commit.encoded_size = FUZZ_BUNDLE_BYTES;
    const std::size_t seed_commit = seeds.size();
    seeds.push_back(
        {MessageType::COMMIT_PROVISION, encoded(commit, encode_commit_provision_request)});

    AbortProvisionRequest abort_request;
    abort_request.transaction_id.assign(TRANSACTION_BYTES, sizeof(TRANSACTION_BYTES));
    const std::size_t seed_abort = seeds.size();
    seeds.push_back({MessageType::ABORT_PROVISION,
                     encoded(abort_request, encode_abort_provision_request)});

    SubscribeTelemetryRequest subscribe;
    subscribe.requested_hz = 20;
    subscribe.expected_dictionary_sha256.assign(dictionary, sizeof(dictionary));
    seeds.push_back({MessageType::SUBSCRIBE_TELEMETRY,
                     encoded(subscribe, encode_subscribe_telemetry_request)});
    seeds.push_back({MessageType::UNSUBSCRIBE_TELEMETRY,
                     encoded(UnsubscribeTelemetryRequest(), encode_unsubscribe_telemetry_request)});

    // And every request in the committed message vectors, under its own type.
    for (const PayloadSeed& vector_seed : g2_payload_seeds()) {
        MessageType type = MessageType::HELLO;
        if (request_type_of(vector_seed.payload, type)) {
            seeds.push_back({type, vector_seed.bytes});
        }
    }

    // The transaction, from a clean slot to its commit, that the fuzz keeps replaying between
    // mutated requests. Abort first, so the Begin opens at offset zero rather than resuming.
    std::vector<std::size_t> script = {seed_abort, seed_begin};
    for (std::size_t index = 0; index < chunk_count; ++index) {
        script.push_back(seed_first_chunk + index);
    }
    script.push_back(seed_commit);

    RequestLink link;
    PayloadBuffer buffer;
    uint32_t request_id = 0;
    bool delivered = false;

    // Hello, then the valid transaction, as the Console opens one.
    for (const std::size_t seed_index : {seed_hello, seed_begin}) {
        const RequestSeed& seed = seeds[seed_index];
        request_id = request_id + 1;
        link.send(dispatcher, console, static_cast<uint16_t>(seed.type), request_id,
                  seed.payload.data(), seed.payload.size(), delivered);
    }
    OBDUCK_CHECK(dispatcher.hello_completed());
    OBDUCK_CHECK(dispatcher.staging_active());

    // No fully valid commit is fed, by construction. The activator is reached only by a commit
    // whose staged bytes hash, under SHA-256, to its manifest's digest. The digests in the
    // corpus are valid_bundle's and the vectors' made-up byte patterns. valid_bundle is not in
    // the corpus: every chunk seed is part of chunked_bundle, which differs from it in every
    // byte, and no mutation here rewrites more than a few bytes except with noise. So staging
    // valid_bundle is out of reach, and any other match is a SHA-256 preimage. The activator
    // also counts calls handed exactly valid_bundle, so a failure says which of the two it was.
    Random random(0xDEADBEEF0042ull);
    std::size_t script_step = 0;
    std::size_t allocations = 0;
    std::size_t undelivered = 0;
    std::size_t accepted[G2_REQUEST_COUNT] = {};
    bool offset_within_capacity = true;

    for (uint32_t iteration = 0; iteration < 8000; ++iteration) {
        // Half the records are the script's next step, mostly as built; half are any seed,
        // mostly mutated.
        const RequestSeed* seed = nullptr;
        bool mutated = true;
        if (random.below(2) == 0) {
            seed = &seeds[script[script_step]];
            script_step = (script_step + 1) % script.size();
            mutated = random.below(4) == 0;
        } else {
            seed = &seeds[random.index_below(seeds.size())];
            mutated = random.below(8) != 0;
        }
        buffer.load(seed->payload);
        uint16_t type = static_cast<uint16_t>(seed->type);
        if (mutated) {
            const uint32_t mutations = 1 + random.below(3);
            for (uint32_t index = 0; index < mutations; ++index) {
                mutate_payload(buffer, seeds[random.index_below(seeds.size())].payload, random);
            }
            // Now and then under another request's type.
            if (random.below(8) == 0) {
                type = static_cast<uint16_t>(G2_REQUESTS[random.index_below(G2_REQUEST_COUNT)]);
            }
        }
        // A fresh request ID, or now and then the previous one again, which the idempotency
        // cache answers or refuses as a conflict.
        const bool fresh = random.below(16) != 0;
        if (fresh) {
            request_id = request_id + 1;
        }

        AllocationGuard guard;
        // A reconnect now and then: the transaction survives it and Hello is needed again.
        if (random.below(2000) == 0) {
            dispatcher.connection_reset();
            const RequestSeed& again = seeds[seed_hello];
            request_id = request_id + 1;
            link.send(dispatcher, console, static_cast<uint16_t>(again.type), request_id,
                      again.payload.data(), again.payload.size(), delivered);
            request_id = request_id + 1;
        }
        const Dispatcher::Reply reply = link.send(dispatcher, console, type, request_id,
                                                  buffer.bytes, buffer.length, delivered);
        allocations += guard.count();

        if (!delivered) {
            ++undelivered;
        }
        const std::size_t index = request_index(type);
        if (fresh && index < G2_REQUEST_COUNT && reply.has_record &&
            reply.status == static_cast<uint32_t>(StatusCode::OK)) {
            accepted[index] = accepted[index] + 1;
        }
        if (dispatcher.staged_next_offset() > staging.capacity()) {
            offset_within_capacity = false;
        }
    }

    OBDUCK_CHECK_EQ(allocations, static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(undelivered, static_cast<std::size_t>(0));
    if (activator.calls != 0) {
        obduck::test::report_failure(
            __FILE__, __LINE__,
            "the activator ran " + std::to_string(activator.calls) + " times, " +
                std::to_string(activator.calls_with_valid_bundle) +
                " of them on the valid bundle; no commit fed here is fully valid");
    }
    // The active configuration is the one the device booted with.
    const DeviceState& device = dispatcher.device();
    OBDUCK_CHECK_EQ(device.project_revision, 5u);
    OBDUCK_CHECK(device.project_id.equals(config.device.project_id));
    OBDUCK_CHECK(device.device_id.equals(config.device.device_id));
    OBDUCK_CHECK_EQ(device.state_revision, 3u);
    OBDUCK_CHECK(!device.storage_fault);
    // Staging stayed inside its slot.
    OBDUCK_CHECK(!staging.accessed_out_of_bounds());
    OBDUCK_CHECK(offset_within_capacity);
    OBDUCK_CHECK(!digest.overflowed());
    // And the fuzz could have failed: commits got as far as the digest, the last check before
    // the activator, and every handler accepted something.
    OBDUCK_CHECK(digest.finishes() > 100u);
    for (std::size_t index = 0; index < G2_REQUEST_COUNT; ++index) {
        // A commit is never accepted here; reaching the digest is how far it can get.
        if (G2_REQUESTS[index] == MessageType::COMMIT_PROVISION) {
            continue;
        }
        const std::string name = "type " + std::to_string(static_cast<int>(G2_REQUESTS[index]));
        OBDUCK_CHECK_EQ(name + (accepted[index] > 0 ? " accepted" : " never accepted"),
                        name + " accepted");
    }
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

// --- the object transfer (D-094; P1 § 5.6 items 2 and 3) ---------------------------------------

namespace {

enum class ObjectPayload : uint8_t {
    MANIFEST,
    BEGIN_REQUEST,
    BEGIN_RESPONSE,
    WRITE_REQUEST,
    WRITE_RESPONSE,
    TRANSFER_STATUS_REQUEST,
    TRANSFER_STATUS_RESPONSE,
    COMMIT_REQUEST,
    COMMIT_RESPONSE,
    ABORT_REQUEST,
    ABORT_RESPONSE,
    STATUS_REQUEST,
    STATUS_RESPONSE,
    IDENTIFY_REQUEST,
    IDENTIFY_RESPONSE,
};

const char* const OBJECT_PAYLOAD_NAMES[] = {
    "obduck.ctl.ObjectManifest",
    "obduck.usb.BeginObjectTransferRequest",
    "obduck.usb.BeginObjectTransferResponse",
    "obduck.usb.WriteObjectChunkRequest",
    "obduck.usb.WriteObjectChunkResponse",
    "obduck.usb.GetObjectTransferStatusRequest",
    "obduck.usb.GetObjectTransferStatusResponse",
    "obduck.usb.CommitObjectTransferRequest",
    "obduck.usb.CommitObjectTransferResponse",
    "obduck.usb.AbortObjectTransferRequest",
    "obduck.usb.AbortObjectTransferResponse",
    "obduck.usb.GetObjectStatusRequest",
    "obduck.usb.GetObjectStatusResponse",
    "obduck.usb.IdentifyGaugeRequest",
    "obduck.usb.IdentifyGaugeResponse",
};

constexpr std::size_t OBJECT_PAYLOAD_COUNT =
    sizeof(OBJECT_PAYLOAD_NAMES) / sizeof(OBJECT_PAYLOAD_NAMES[0]);

struct ObjectSeed {
    ObjectPayload payload = ObjectPayload::MANIFEST;
    std::vector<uint8_t> bytes;
};

bool object_payload_named(const std::string& name, ObjectPayload& out) {
    for (std::size_t index = 0; index < OBJECT_PAYLOAD_COUNT; ++index) {
        if (name == OBJECT_PAYLOAD_NAMES[index]) {
            out = static_cast<ObjectPayload>(index);
            return true;
        }
    }
    return false;
}

// Every request and response in usb_object_exchanges_v1.json under its own message, and each
// Begin's manifest on its own.
std::vector<ObjectSeed> object_payload_seeds() {
    std::vector<ObjectSeed> seeds;
    const JsonValue scenarios = load_vector("usb_object_exchanges_v1.json").at("scenarios");
    for (std::size_t scenario = 0; scenario < scenarios.size(); ++scenario) {
        const JsonValue& steps = scenarios.at(scenario).at("steps");
        for (std::size_t index = 0; index < steps.size(); ++index) {
            const JsonValue& step = steps.at(index);
            if (step.at("op").as_string() != "request") {
                continue;
            }
            const std::vector<uint8_t> request = hex_bytes(step.at("request").at("payload_hex"));
            ObjectPayload payload = ObjectPayload::MANIFEST;
            if (object_payload_named(step.at("request").at("message").as_string(), payload)) {
                seeds.push_back({payload, request});
                BeginObjectTransferRequest begin;
                if (payload == ObjectPayload::BEGIN_REQUEST &&
                    decode_begin_object_transfer_request(request.data(), request.size(), begin) &&
                    begin.has_manifest) {
                    seeds.push_back({ObjectPayload::MANIFEST,
                                     encoded(begin.manifest, encode_object_manifest)});
                }
            }
            if (object_payload_named(step.at("response").at("message").as_string(), payload)) {
                seeds.push_back({payload, hex_bytes(step.at("response").at("hex"))});
            }
        }
    }
    // And the object messages' cases in usb_messages_v1.json, accepted or not. Every case there
    // is a G2 payload or an object payload: a name neither knows is a vector nobody runs.
    const JsonValue vectors = load_vector("usb_messages_v1.json");
    const char* const groups[] = {"cases", "tolerated", "rejected"};
    for (const char* group : groups) {
        const JsonValue& cases = vectors.at(group);
        for (std::size_t index = 0; index < cases.size(); ++index) {
            const std::string message = cases.at(index).at("message").as_string();
            ObjectPayload payload = ObjectPayload::MANIFEST;
            G2Payload g2 = G2Payload::HELLO_REQUEST;
            if (object_payload_named(message, payload)) {
                seeds.push_back({payload, hex_bytes(cases.at(index).at("encoded_hex"))});
            } else if (!payload_named(message, g2) && message != "obduck.usb.ResponseStatus") {
                std::abort();
            }
        }
    }
    return seeds;
}

bool object_status_within(const ResponseStatus& status) {
    return status.human_detail.length() <= HumanDetail::MAX_CHARS;
}

bool manifest_within(const ObjectManifest& manifest) {
    return manifest.object_id.length() <= 32 && manifest.target_device_id.length() <= 16 &&
           manifest.target_hw.length() <= HardwareString::MAX_CHARS &&
           manifest.sha256.length() <= 32;
}

DecodeCheck decode_object_checked(ObjectPayload payload, const uint8_t* data, std::size_t length) {
    DecodeCheck check;
    switch (payload) {
        case ObjectPayload::MANIFEST: {
            ObjectManifest message;
            check.decoded = decode_object_manifest(data, length, message);
            check.bounds_held = manifest_within(message);
            break;
        }
        case ObjectPayload::BEGIN_REQUEST: {
            BeginObjectTransferRequest message;
            check.decoded = decode_begin_object_transfer_request(data, length, message);
            check.bounds_held =
                message.transaction_id.length() <= 16 && manifest_within(message.manifest);
            break;
        }
        case ObjectPayload::BEGIN_RESPONSE: {
            BeginObjectTransferResponse message;
            check.decoded = decode_begin_object_transfer_response(data, length, message);
            check.bounds_held =
                object_status_within(message.status) && message.transaction_id.length() <= 16;
            break;
        }
        case ObjectPayload::WRITE_REQUEST: {
            WriteObjectChunkRequest message;
            check.decoded = decode_write_object_chunk_request(data, length, message);
            check.bounds_held = message.transaction_id.length() <= 16 &&
                                message.data.length() <= MAX_OBJECT_CHUNK_BYTES;
            check.chunk_bytes = message.data.length();
            break;
        }
        case ObjectPayload::WRITE_RESPONSE: {
            WriteObjectChunkResponse message;
            check.decoded = decode_write_object_chunk_response(data, length, message);
            check.bounds_held = object_status_within(message.status);
            break;
        }
        case ObjectPayload::TRANSFER_STATUS_REQUEST: {
            GetObjectTransferStatusRequest message;
            check.decoded = decode_get_object_transfer_status_request(data, length, message);
            check.bounds_held = true;
            break;
        }
        case ObjectPayload::TRANSFER_STATUS_RESPONSE: {
            GetObjectTransferStatusResponse message;
            check.decoded = decode_get_object_transfer_status_response(data, length, message);
            check.bounds_held = object_status_within(message.status) &&
                                message.transaction_id.length() <= 16 &&
                                message.manifest_sha256.length() <= 32;
            break;
        }
        case ObjectPayload::COMMIT_REQUEST: {
            CommitObjectTransferRequest message;
            check.decoded = decode_commit_object_transfer_request(data, length, message);
            check.bounds_held =
                message.transaction_id.length() <= 16 && message.sha256.length() <= 32;
            break;
        }
        case ObjectPayload::COMMIT_RESPONSE: {
            CommitObjectTransferResponse message;
            check.decoded = decode_commit_object_transfer_response(data, length, message);
            check.bounds_held =
                object_status_within(message.status) && message.active_sha256.length() <= 32;
            break;
        }
        case ObjectPayload::ABORT_REQUEST: {
            AbortObjectTransferRequest message;
            check.decoded = decode_abort_object_transfer_request(data, length, message);
            check.bounds_held = message.transaction_id.length() <= 16;
            break;
        }
        case ObjectPayload::ABORT_RESPONSE: {
            AbortObjectTransferResponse message;
            check.decoded = decode_abort_object_transfer_response(data, length, message);
            check.bounds_held = object_status_within(message.status);
            break;
        }
        case ObjectPayload::STATUS_REQUEST: {
            GetObjectStatusRequest message;
            check.decoded = decode_get_object_status_request(data, length, message);
            check.bounds_held = true;
            break;
        }
        case ObjectPayload::STATUS_RESPONSE: {
            GetObjectStatusResponse message;
            check.decoded = decode_get_object_status_response(data, length, message);
            check.bounds_held = object_status_within(message.status) &&
                                message.supported_format_count <= MAX_SUPPORTED_OBJECT_FORMATS &&
                                message.active.sha256.length() <= 32 &&
                                message.previous.sha256.length() <= 32 &&
                                message.boot_detail.length() <= MAX_BOOT_DETAIL_CHARS &&
                                message.pending_transaction_id.length() <= 16;
            break;
        }
        case ObjectPayload::IDENTIFY_REQUEST: {
            IdentifyGaugeRequest message;
            check.decoded = decode_identify_gauge_request(data, length, message);
            check.bounds_held = true;
            break;
        }
        case ObjectPayload::IDENTIFY_RESPONSE: {
            IdentifyGaugeResponse message;
            check.decoded = decode_identify_gauge_response(data, length, message);
            check.bounds_held = object_status_within(message.status);
            break;
        }
    }
    return check;
}

// An object staging slot that records an access past its capacity.
class WatchedObjectStaging : public ObjectStagingStore {
public:
    std::size_t capacity() const override {
        return FUZZ_STAGING_CAPACITY;
    }

    bool clear() override {
        std::memset(bytes_, 0, sizeof(bytes_));
        return true;
    }

    bool write(std::size_t offset, const uint8_t* data, std::size_t length) override {
        if (!within(offset, length)) {
            return false;
        }
        if (length != 0) {
            std::memcpy(bytes_ + offset, data, length);
        }
        return true;
    }

    bool read(std::size_t offset, uint8_t* out, std::size_t length) const override {
        if (!within(offset, length)) {
            return false;
        }
        if (length != 0) {
            std::memcpy(out, bytes_ + offset, length);
        }
        return true;
    }

    bool open_transaction(const TransactionId& transaction_id,
                          const ObjectManifest& manifest) override {
        (void)transaction_id;
        (void)manifest;
        return clear();
    }

    bool record_progress(uint32_t next_offset) override {
        return next_offset <= FUZZ_STAGING_CAPACITY;
    }

    bool recover_transaction(StagedObjectTransaction& out) const override {
        (void)out;
        return false;
    }

    bool accessed_out_of_bounds() const {
        return out_of_bounds_;
    }

private:
    bool within(std::size_t offset, std::size_t length) const {
        if (offset > FUZZ_STAGING_CAPACITY || length > FUZZ_STAGING_CAPACITY - offset) {
            out_of_bounds_ = true;
            return false;
        }
        return true;
    }

    uint8_t bytes_[FUZZ_STAGING_CAPACITY] = {};
    mutable bool out_of_bounds_ = false;
};

class FuzzObjectStatus : public ObjectStatusSource {
public:
    bool accepts(uint32_t object_type) const override {
        return object_type == OBJECT_TYPE_DISPLAY_BUNDLE;
    }
    void object_status(uint32_t object_type, ObjectStatus& out) const override {
        (void)object_type;
        out = ObjectStatus();
        out.supported_formats[0] = SUPPORTED_DISPLAY_BUNDLE_FORMAT;
        out.supported_format_count = 1;
        out.max_encoded_bytes = FUZZ_STAGING_CAPACITY;
        out.has_display = true;
        out.display_profile = DISPLAY_PROFILE_WAVESHARE_143_CO5300;
    }
};

class FuzzIdentify : public IdentifyTarget {
public:
    bool identify(uint32_t duration_ms) override {
        longest = duration_ms > longest ? duration_ms : longest;
        return true;
    }
    uint32_t longest = 0;
};

// Checks the activator's precondition on every call - exactly `encoded_size` staged bytes whose
// SHA-256 is the manifest's - and answers in turn: activate, refuse, activate, already active.
class VerifyingActivator : public ObjectActivator {
public:
    ObjectActivationResult activate(const ObjectStagingStore& staging, std::size_t length,
                                    const ObjectManifest& manifest) override {
        calls = calls + 1;
        bool verified = length == manifest.encoded_size && length <= sizeof(staged_) &&
                        staging.read(0, staged_, length) && manifest.sha256.length() == 32;
        if (verified) {
            obduck::crypto::Sha256Digest digest = {};
            obduck::crypto::sha256(staged_, length, digest);
            verified = std::memcmp(digest.data(), manifest.sha256.data(), 32) == 0;
        }
        if (!verified) {
            unverified = unverified + 1;
        }
        ObjectActivationResult result;
        last_activated = false;
        switch (calls % 4) {
            case 1:
            case 3:
                result.activated = true;
                last_activated = true;
                activations = activations + 1;
                active = manifest.sha256;
                active_size = manifest.encoded_size;
                break;
            case 2:
                result.status = StatusCode::INVALID_ARGUMENT;
                result.detail_code = static_cast<uint32_t>(DetailCode::BUNDLE_CONTENT_INVALID);
                result.reason = "FUZZ_REFUSAL";
                break;
            default:
                result.already_active = true;
                break;
        }
        return result;
    }

    bool matches_active(const Sha256& sha256, uint64_t encoded_size) const override {
        return !active.empty() && sha256.equals(active) && encoded_size == active_size;
    }

    uint32_t calls = 0;
    uint32_t unverified = 0;
    uint32_t activations = 0;
    bool last_activated = false;
    Sha256 active;
    uint64_t active_size = 0;

private:
    uint8_t staged_[FUZZ_STAGING_CAPACITY] = {};
};

const MessageType OBJECT_REQUESTS[] = {
    MessageType::BEGIN_OBJECT_TRANSFER,      MessageType::WRITE_OBJECT_CHUNK,
    MessageType::GET_OBJECT_TRANSFER_STATUS, MessageType::COMMIT_OBJECT_TRANSFER,
    MessageType::ABORT_OBJECT_TRANSFER,      MessageType::GET_OBJECT_STATUS,
    MessageType::IDENTIFY_GAUGE,
};

constexpr std::size_t OBJECT_REQUEST_COUNT = sizeof(OBJECT_REQUESTS) / sizeof(OBJECT_REQUESTS[0]);

bool object_request_type(ObjectPayload payload, MessageType& out) {
    switch (payload) {
        case ObjectPayload::BEGIN_REQUEST:
            out = MessageType::BEGIN_OBJECT_TRANSFER;
            return true;
        case ObjectPayload::WRITE_REQUEST:
            out = MessageType::WRITE_OBJECT_CHUNK;
            return true;
        case ObjectPayload::TRANSFER_STATUS_REQUEST:
            out = MessageType::GET_OBJECT_TRANSFER_STATUS;
            return true;
        case ObjectPayload::COMMIT_REQUEST:
            out = MessageType::COMMIT_OBJECT_TRANSFER;
            return true;
        case ObjectPayload::ABORT_REQUEST:
            out = MessageType::ABORT_OBJECT_TRANSFER;
            return true;
        case ObjectPayload::STATUS_REQUEST:
            out = MessageType::GET_OBJECT_STATUS;
            return true;
        case ObjectPayload::IDENTIFY_REQUEST:
            out = MessageType::IDENTIFY_GAUGE;
            return true;
        default:
            return false;
    }
}

std::size_t object_request_index(uint16_t type) {
    for (std::size_t index = 0; index < OBJECT_REQUEST_COUNT; ++index) {
        if (static_cast<uint16_t>(OBJECT_REQUESTS[index]) == type) {
            return index;
        }
    }
    return OBJECT_REQUEST_COUNT;
}

}  // namespace

OBDUCK_TEST(every_object_payload_decoder_survives_mutations_of_the_exchange_corpus) {
    const std::vector<ObjectSeed> seeds = object_payload_seeds();
    std::size_t seeded[OBJECT_PAYLOAD_COUNT] = {};
    for (const ObjectSeed& seed : seeds) {
        seeded[static_cast<std::size_t>(seed.payload)] += 1;
    }
    for (std::size_t index = 0; index < OBJECT_PAYLOAD_COUNT; ++index) {
        const std::string name = OBJECT_PAYLOAD_NAMES[index];
        OBDUCK_CHECK_EQ(name + (seeded[index] > 0 ? " seeded" : " unseeded"), name + " seeded");
    }

    Random random(0x0B1EC7F022ull);
    PayloadBuffer buffer;
    std::size_t allocations = 0;
    std::size_t decoded[OBJECT_PAYLOAD_COUNT] = {};
    std::size_t chunks_at_bound = 0;
    std::size_t longest = 0;
    bool bounds_held = true;

    for (uint32_t iteration = 0; iteration < 60000; ++iteration) {
        const ObjectSeed& seed = seeds[random.index_below(seeds.size())];
        buffer.load(seed.bytes);
        if (random.below(16) != 0) {
            const uint32_t mutations = 1 + random.below(3);
            for (uint32_t index = 0; index < mutations; ++index) {
                mutate_payload(buffer, seeds[random.index_below(seeds.size())].bytes, random);
            }
        }
        // One in four read as another object message: a reply to the wrong request.
        const ObjectPayload payload =
            random.below(4) == 0 ? static_cast<ObjectPayload>(random.below(
                                       static_cast<uint32_t>(OBJECT_PAYLOAD_COUNT)))
                                 : seed.payload;
        if (buffer.length > longest) {
            longest = buffer.length;
        }

        AllocationGuard guard;
        const DecodeCheck check = decode_object_checked(payload, buffer.bytes, buffer.length);
        allocations += guard.count();

        bounds_held = bounds_held && check.bounds_held;
        if (check.decoded) {
            decoded[static_cast<std::size_t>(payload)] += 1;
            if (payload == ObjectPayload::WRITE_REQUEST &&
                check.chunk_bytes == MAX_OBJECT_CHUNK_BYTES) {
                ++chunks_at_bound;
            }
        }
    }

    OBDUCK_CHECK_EQ(allocations, static_cast<std::size_t>(0));
    OBDUCK_CHECK(bounds_held);
    for (std::size_t index = 0; index < OBJECT_PAYLOAD_COUNT; ++index) {
        const std::string name = OBJECT_PAYLOAD_NAMES[index];
        OBDUCK_CHECK_EQ(name + (decoded[index] > 0 ? " decoded" : " never decoded"),
                        name + " decoded");
    }
    OBDUCK_CHECK(chunks_at_bound > 0);
    OBDUCK_CHECK_EQ(longest, MAX_PAYLOAD_SIZE);
}

OBDUCK_TEST(fuzzed_object_requests_activate_only_verified_transfers_once_per_commit) {
    // A provisioned Gauge whose activator answers in turn activate, refuse, activate, already
    // active, so every outcome a commit has is reached. The transaction the fuzz replays is a
    // valid one - unlike the provisioning fuzz, activations here are expected - and the
    // properties are that each activation was handed a complete, verified transfer, that no
    // request ran the activator twice, and that a restart is asked for exactly when the
    // activator activated, never on a refusal.
    uint8_t device_id[16];
    uint8_t project_id[16];
    for (std::size_t index = 0; index < 16; ++index) {
        device_id[index] = static_cast<uint8_t>(0xc0 + index);
        project_id[index] = static_cast<uint8_t>(0xa0 + index);
    }
    constexpr std::size_t OBJECT_BYTES = 2100;
    std::vector<uint8_t> object(OBJECT_BYTES);
    for (std::size_t index = 0; index < OBJECT_BYTES; ++index) {
        object[index] = static_cast<uint8_t>(index * 29 + (index >> 8) * 3 + 5);
    }

    WatchedObjectStaging staging;
    StagedSha256 digest;
    VerifyingActivator activator;
    FuzzObjectStatus status;
    FuzzIdentify identify;
    DispatcherConfig config;
    config.origin = TransportOrigin::LOCAL_USB;
    config.device.kind = DEVICE_ROLE_GAUGE;
    config.device.hardware_revision.assign("waveshare-amoled-143");
    config.device.device_id.assign(device_id, sizeof(device_id));
    config.device.project_id.assign(project_id, sizeof(project_id));
    config.device.project_revision = 2;
    config.device.state_revision = 4;
    config.digest = &digest;
    config.objects.staging = &staging;
    config.objects.activator = &activator;
    config.objects.status = &status;
    config.objects.identify = &identify;
    Dispatcher dispatcher(config);

    PeerContext console;
    console.role = PeerRole::CONSOLE;
    console.transport_authenticated = true;

    ObjectManifest manifest;
    obduck::crypto::Sha256Digest object_digest = {};
    obduck::crypto::sha256(object.data(), object.size(), object_digest);
    manifest.sha256.assign(object_digest.data(), object_digest.size());
    manifest.object_id.assign(object_digest.data(), object_digest.size());
    manifest.object_type = OBJECT_TYPE_DISPLAY_BUNDLE;
    manifest.target_device_id.assign(device_id, sizeof(device_id));
    manifest.target_hw.assign("waveshare-amoled-143");
    manifest.format_version = SUPPORTED_DISPLAY_BUNDLE_FORMAT;
    manifest.encoded_size = OBJECT_BYTES;
    manifest.decoded_size_limit = OBJECT_BYTES;

    std::vector<RequestSeed> seeds;
    HelloRequest hello;
    hello.console_protocol_major = PROTOCOL_MAJOR;
    hello.console_version.assign("fuzz");
    const std::size_t seed_hello = seeds.size();
    seeds.push_back({MessageType::HELLO, encoded(hello, encode_hello_request)});

    BeginObjectTransferRequest begin;
    begin.transaction_id.assign(TRANSACTION_BYTES, sizeof(TRANSACTION_BYTES));
    begin.has_manifest = true;
    begin.manifest = manifest;
    const std::size_t seed_begin = seeds.size();
    seeds.push_back(
        {MessageType::BEGIN_OBJECT_TRANSFER, encoded(begin, encode_begin_object_transfer_request)});

    const std::size_t seed_first_chunk = seeds.size();
    for (std::size_t offset = 0; offset < OBJECT_BYTES; offset += MAX_OBJECT_CHUNK_BYTES) {
        WriteObjectChunkRequest chunk;
        chunk.transaction_id.assign(TRANSACTION_BYTES, sizeof(TRANSACTION_BYTES));
        chunk.offset = static_cast<uint32_t>(offset);
        const std::size_t left = OBJECT_BYTES - offset;
        chunk.data.assign(object.data() + offset,
                          left < MAX_OBJECT_CHUNK_BYTES ? left : MAX_OBJECT_CHUNK_BYTES);
        seeds.push_back(
            {MessageType::WRITE_OBJECT_CHUNK, encoded(chunk, encode_write_object_chunk_request)});
    }
    const std::size_t chunk_count = seeds.size() - seed_first_chunk;

    seeds.push_back({MessageType::GET_OBJECT_TRANSFER_STATUS,
                     encoded(GetObjectTransferStatusRequest(),
                             encode_get_object_transfer_status_request)});

    CommitObjectTransferRequest commit;
    commit.transaction_id.assign(TRANSACTION_BYTES, sizeof(TRANSACTION_BYTES));
    commit.sha256 = manifest.sha256;
    commit.encoded_size = OBJECT_BYTES;
    const std::size_t seed_commit = seeds.size();
    seeds.push_back({MessageType::COMMIT_OBJECT_TRANSFER,
                     encoded(commit, encode_commit_object_transfer_request)});

    AbortObjectTransferRequest abort_request;
    abort_request.transaction_id.assign(TRANSACTION_BYTES, sizeof(TRANSACTION_BYTES));
    const std::size_t seed_abort = seeds.size();
    seeds.push_back({MessageType::ABORT_OBJECT_TRANSFER,
                     encoded(abort_request, encode_abort_object_transfer_request)});

    GetObjectStatusRequest object_status;
    object_status.object_type = OBJECT_TYPE_DISPLAY_BUNDLE;
    seeds.push_back(
        {MessageType::GET_OBJECT_STATUS, encoded(object_status, encode_get_object_status_request)});
    IdentifyGaugeRequest identify_request;
    identify_request.duration_ms = 5000;
    seeds.push_back(
        {MessageType::IDENTIFY_GAUGE, encoded(identify_request, encode_identify_gauge_request)});

    for (const ObjectSeed& corpus_seed : object_payload_seeds()) {
        MessageType type = MessageType::HELLO;
        if (object_request_type(corpus_seed.payload, type)) {
            seeds.push_back({type, corpus_seed.bytes});
        }
    }

    std::vector<std::size_t> script = {seed_abort, seed_begin};
    for (std::size_t index = 0; index < chunk_count; ++index) {
        script.push_back(seed_first_chunk + index);
    }
    script.push_back(seed_commit);

    RequestLink link;
    PayloadBuffer buffer;
    uint32_t request_id = 0;
    bool delivered = false;
    request_id = request_id + 1;
    link.send(dispatcher, console, static_cast<uint16_t>(MessageType::HELLO), request_id,
              seeds[seed_hello].payload.data(), seeds[seed_hello].payload.size(), delivered);
    OBDUCK_CHECK(dispatcher.hello_completed());

    Random random(0x0B1EC7DEAD01ull);
    std::size_t script_step = 0;
    std::size_t allocations = 0;
    std::size_t undelivered = 0;
    std::size_t accepted[OBJECT_REQUEST_COUNT] = {};
    uint32_t twice = 0;
    uint32_t outside_commit = 0;
    uint32_t restart_without_activation = 0;
    uint32_t activation_without_restart = 0;
    uint32_t restarts = 0;
    bool offset_within_capacity = true;

    for (uint32_t iteration = 0; iteration < 12000; ++iteration) {
        const RequestSeed* seed = nullptr;
        bool mutated = true;
        RequestSeed scripted_abort;
        if (random.below(2) == 0) {
            seed = &seeds[script[script_step]];
            // The script's abort names whatever transaction is staged, as a Console does after
            // GetObjectTransferStatus. A fuzzed begin can stage one under another ID, and with
            // no replace_pending for objects nothing else would ever clear it: every later
            // scripted begin would be BUSY, and whether the activator is reached at all would
            // turn on the seed set's luck.
            if (script[script_step] == seed_abort &&
                !dispatcher.object_staged_transaction_id().empty()) {
                AbortObjectTransferRequest staged_abort;
                staged_abort.transaction_id = dispatcher.object_staged_transaction_id();
                scripted_abort = {MessageType::ABORT_OBJECT_TRANSFER,
                                  encoded(staged_abort, encode_abort_object_transfer_request)};
                seed = &scripted_abort;
            }
            script_step = (script_step + 1) % script.size();
            mutated = random.below(4) == 0;
        } else {
            seed = &seeds[random.index_below(seeds.size())];
            mutated = random.below(8) != 0;
        }
        buffer.load(seed->payload);
        uint16_t type = static_cast<uint16_t>(seed->type);
        if (mutated) {
            const uint32_t mutations = 1 + random.below(3);
            for (uint32_t index = 0; index < mutations; ++index) {
                mutate_payload(buffer, seeds[random.index_below(seeds.size())].payload, random);
            }
            if (random.below(8) == 0) {
                type = static_cast<uint16_t>(
                    OBJECT_REQUESTS[random.index_below(OBJECT_REQUEST_COUNT)]);
            }
        }
        const bool fresh = random.below(16) != 0;
        if (fresh) {
            request_id = request_id + 1;
        }

        AllocationGuard guard;
        if (random.below(2000) == 0) {
            dispatcher.connection_reset();
            request_id = request_id + 1;
            link.send(dispatcher, console, static_cast<uint16_t>(MessageType::HELLO), request_id,
                      seeds[seed_hello].payload.data(), seeds[seed_hello].payload.size(),
                      delivered);
            request_id = request_id + 1;
        }
        const uint32_t calls_before = activator.calls;
        const Dispatcher::Reply reply = link.send(dispatcher, console, type, request_id,
                                                  buffer.bytes, buffer.length, delivered);
        allocations += guard.count();

        const uint32_t ran = activator.calls - calls_before;
        if (ran > 1) {
            ++twice;
        }
        if (ran != 0 && type != static_cast<uint16_t>(MessageType::COMMIT_OBJECT_TRANSFER)) {
            ++outside_commit;
        }
        const bool activated_now = ran == 1 && activator.last_activated;
        if (reply.configuration_activated) {
            ++restarts;
            if (!activated_now || reply.status != static_cast<uint32_t>(StatusCode::OK)) {
                ++restart_without_activation;
            }
        } else if (activated_now) {
            ++activation_without_restart;
        }
        if (!delivered) {
            ++undelivered;
        }
        const std::size_t index = object_request_index(type);
        if (fresh && index < OBJECT_REQUEST_COUNT && reply.has_record &&
            reply.status == static_cast<uint32_t>(StatusCode::OK)) {
            accepted[index] = accepted[index] + 1;
        }
        if (dispatcher.object_staged_next_offset() > staging.capacity()) {
            offset_within_capacity = false;
        }
    }

    OBDUCK_CHECK_EQ(allocations, static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(undelivered, static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(activator.unverified, 0u);
    OBDUCK_CHECK_EQ(twice, 0u);
    OBDUCK_CHECK_EQ(outside_commit, 0u);
    OBDUCK_CHECK_EQ(restart_without_activation, 0u);
    OBDUCK_CHECK_EQ(activation_without_restart, 0u);
    OBDUCK_CHECK_EQ(restarts, activator.activations);
    OBDUCK_CHECK(!staging.accessed_out_of_bounds());
    OBDUCK_CHECK(offset_within_capacity);
    OBDUCK_CHECK(!digest.overflowed());
    OBDUCK_CHECK(identify.longest <= MAX_IDENTIFY_DURATION_MS);
    // The device's configuration is not the object family's to change.
    const DeviceState& device = dispatcher.device();
    OBDUCK_CHECK_EQ(device.project_revision, 2u);
    OBDUCK_CHECK_EQ(device.state_revision, 4u);
    OBDUCK_CHECK(device.project_id.equals(config.device.project_id));
    // And it could have failed: every outcome of the activator was reached, every handler
    // accepted something.
    OBDUCK_CHECK(activator.calls >= 8u);
    OBDUCK_CHECK(activator.activations >= 4u);
    for (std::size_t index = 0; index < OBJECT_REQUEST_COUNT; ++index) {
        const std::string name =
            "type " + std::to_string(static_cast<int>(OBJECT_REQUESTS[index]));
        OBDUCK_CHECK_EQ(name + (accepted[index] > 0 ? " accepted" : " never accepted"),
                        name + " accepted");
    }
}
