// Fuzzing every command payload (docs/17-mvp-usb-protocol.md § Step 7 — commands): "Fuzz every
// command payload and assert that malformed or unauthorized input causes no state mutation."
//
// The payloads are CommandRequests mutated from valid encodings of all seven commands, by field
// (a sender, request ID, revision, nonce or command a request may carry) and by byte (flips,
// truncation, insertion, deletion, lying and grown lengths, unknown fields, noise), with a seeded
// xorshift64* so a failure reproduces from its seed. Each goes, at random, through one of the
// Hub's three doors, all sharing one boot_identity::CommandTarget as the Hub's do
// (hub_command_rig.hpp): ExecuteCommand over USB from the Console, ExecuteCommand over USB from a
// Gauge peer, and a CommandRequest over the radio through ctl_dispatch from an authenticated
// Gauge.
//
// docs/17's check order decides what each request may do, and the test applies it to what the
// request decodes to: a request from the Console after Hello, well formed, under the header's
// request ID, with 16-byte identifiers, the current nonce and the active revision (or the zero
// nonce for GetStatus) reaches step 6 and runs. Everything else is refused at steps 1 to 5. After
// every request:
//
//   1. Nothing crashes or reads out of bounds. Build with -fsanitize=address,undefined to make
//      that stronger than "it did not crash today".
//   2. Answering allocates nothing.
//   3. An answer that is not OK leaves the streaming flag, the logging flag and the state revision
//      as they were.
//   4. Only a request that reached step 6 is answered OK, and only one that ran is recorded. For
//      every other request, and for the two queries, the cache holds no more entries than before,
//      and a valid request sent next under the same sender and request ID runs, rather than being
//      answered from a record the refused input left. A command that ran is recorded whatever it
//      answered, a NOT_FOUND plan included (step 6), so it is not probed.
//   5. A Gauge changes nothing, over USB or the radio, and over USB is refused every command.
//   6. No radio mutation is answered OK: the radio answers a StatusReport only to a GetStatus,
//      and never sends a CommandResult that says OK.
//   7. A SetStreaming that ran leaves streaming as it asked, and the state revision moves by one
//      exactly when streaming moved.

#include "hub_command_rig.hpp"

#include "obduck_test.hpp"

#include "control.pb.h"
#include "pb_decode.h"
#include "pb_encode.h"

#include <array>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <vector>

using namespace obduck;
using obduck::hub_runtime::test_support::bytes16;
using obduck::hub_runtime::test_support::command_envelope;
using obduck::hub_runtime::test_support::complete_hello;
using obduck::hub_runtime::test_support::deliver_radio;
using obduck::hub_runtime::test_support::deliver_usb;
using obduck::hub_runtime::test_support::Dictionary;
using obduck::hub_runtime::test_support::HubRig;
using obduck::hub_runtime::test_support::RadioOutcome;
using obduck::hub_runtime::test_support::read_usb_reply;
using obduck::hub_runtime::test_support::usb_request_record;
using obduck::hub_runtime::test_support::UsbReply;

// --- allocation counting -----------------------------------------------------------------------
//
// Armed only around the dispatchers' calls: the harness itself allocates.

namespace {

std::size_t g_allocation_count = 0;
bool g_counting_allocations = false;

void* counted_allocate(std::size_t size) {
    if (g_counting_allocations) {
        g_allocation_count = g_allocation_count + 1;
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

namespace {

constexpr uint32_t PROJECT_REVISION = 2;
constexpr uint32_t BOOT_STATE_REVISION = 4;
constexpr uint8_t GAUGE_ADDRESS = 0x20;

const std::array<uint8_t, 16> CONSOLE_ID = bytes16(0xc0);
const std::array<uint8_t, 16> GAUGE_ID = bytes16(0x6b);
const std::array<uint8_t, 16> BOOT_NONCE = bytes16(0xb1);
const std::array<uint8_t, 16> OTHER_BOOT_NONCE = bytes16(0x52);

constexpr uint32_t OK = static_cast<uint32_t>(usb_protocol::StatusCode::OK);
constexpr uint32_t COMMAND_RESULT = obduck_ctl_CtlMessageType_CTL_MESSAGE_TYPE_COMMAND_RESULT;
constexpr uint32_t STATUS_REPORT = obduck_ctl_CtlMessageType_CTL_MESSAGE_TYPE_STATUS_REPORT;

// The seven commands of step 7's operation set, by oneof tag.
const pb_size_t COMMANDS[] = {obduck_ctl_CommandRequest_get_status_tag,
                              obduck_ctl_CommandRequest_set_streaming_tag,
                              obduck_ctl_CommandRequest_select_telemetry_plan_tag,
                              obduck_ctl_CommandRequest_start_log_tag,
                              obduck_ctl_CommandRequest_stop_log_tag,
                              obduck_ctl_CommandRequest_add_log_marker_tag,
                              obduck_ctl_CommandRequest_get_log_status_tag};
constexpr uint32_t COMMAND_COUNT = sizeof(COMMANDS) / sizeof(COMMANDS[0]);

enum class Door : uint8_t { CONSOLE_USB = 0, GAUGE_USB = 1, GAUGE_RADIO = 2 };

// xorshift64*, so a failure reproduces from its seed rather than from "it happened once".
class Random {
public:
    explicit Random(uint64_t seed) : state_(seed == 0 ? 0x9e3779b97f4a7c15ull : seed) {}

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

template <typename Field>
void set_bytes(Field& field, const uint8_t* bytes, std::size_t length) {
    field.size = static_cast<pb_size_t>(length);
    if (length != 0) {
        std::memcpy(field.bytes, bytes, length);
    }
}

void set_arguments(obduck_ctl_CommandRequest& command, uint32_t plan_id, Random& random) {
    switch (command.which_command) {
        case obduck_ctl_CommandRequest_set_streaming_tag:
            command.command.set_streaming.enabled = random.below(2) == 0;
            break;
        case obduck_ctl_CommandRequest_select_telemetry_plan_tag:
            command.command.select_telemetry_plan.plan_id =
                random.below(4) == 0 ? random.below(4) : plan_id;
            break;
        case obduck_ctl_CommandRequest_start_log_tag: {
            command.command.start_log.plan_id = plan_id;
            const uint32_t length = random.below(sizeof(command.command.start_log.label));
            for (uint32_t index = 0; index < length; index = index + 1) {
                command.command.start_log.label[index] = static_cast<char>('a' + random.below(26));
            }
            command.command.start_log.label[length] = '\0';
            break;
        }
        case obduck_ctl_CommandRequest_add_log_marker_tag:
            command.command.add_log_marker.kind = static_cast<obduck_ctl_LogMarkerKind>(
                random.below(6));
            break;
        default:
            break;
    }
}

// One of the seven commands, every field valid: the sender's ID, `request_id`, the active
// revision, the current nonce (or zero, for GetStatus).
obduck_ctl_CommandRequest seed_command(pb_size_t tag, const std::array<uint8_t, 16>& sender,
                                       uint32_t request_id, uint32_t plan_id, Random& random) {
    obduck_ctl_CommandRequest command = obduck_ctl_CommandRequest_init_zero;
    set_bytes(command.sender_id, sender.data(), sender.size());
    command.request_id = request_id;
    command.project_revision = PROJECT_REVISION;
    const bool zero_nonce = tag == obduck_ctl_CommandRequest_get_status_tag && random.below(2) == 0;
    const std::array<uint8_t, 16> zero = {};
    set_bytes(command.boot_nonce, zero_nonce ? zero.data() : BOOT_NONCE.data(), 16);
    command.which_command = tag;
    set_arguments(command, plan_id, random);
    return command;
}

// One field set to something a request may carry: often refused, sometimes still valid.
void mutate_field(obduck_ctl_CommandRequest& command, uint32_t plan_id, Random& random) {
    uint8_t bytes[16] = {};
    for (uint8_t& byte : bytes) {
        byte = random.byte();
    }
    const std::array<uint8_t, 16> zero = {};
    switch (random.below(6)) {
        case 0: {  // the sender
            const uint32_t pick = random.below(4);
            if (pick == 0) {
                set_bytes(command.sender_id, CONSOLE_ID.data(), 16);
            } else if (pick == 1) {
                set_bytes(command.sender_id, GAUGE_ID.data(), 16);
            } else if (pick == 2) {
                set_bytes(command.sender_id, bytes, 16);
            } else {
                set_bytes(command.sender_id, GAUGE_ID.data(), random.below(16));
            }
            break;
        }
        case 1: {  // the request ID
            const uint32_t pick = random.below(3);
            command.request_id = pick == 0 ? 0 : (pick == 1 ? command.request_id + 1
                                                            : static_cast<uint32_t>(random.next()));
            break;
        }
        case 2: {  // the revision it was composed against
            const uint32_t pick = random.below(4);
            command.project_revision =
                pick == 0 ? PROJECT_REVISION - 1
                          : (pick == 1 ? PROJECT_REVISION + 1
                                       : (pick == 2 ? 0 : static_cast<uint32_t>(random.next())));
            break;
        }
        case 3: {  // the nonce
            const uint32_t pick = random.below(5);
            if (pick == 0) {
                set_bytes(command.boot_nonce, zero.data(), 16);
            } else if (pick == 1) {
                set_bytes(command.boot_nonce, OTHER_BOOT_NONCE.data(), 16);
            } else if (pick == 2) {
                set_bytes(command.boot_nonce, bytes, 16);
            } else if (pick == 3) {
                set_bytes(command.boot_nonce, BOOT_NONCE.data(), random.below(16));
            } else {
                set_bytes(command.boot_nonce, BOOT_NONCE.data(), 16);
            }
            break;
        }
        case 4: {  // the command, or none
            const uint32_t pick = random.below(COMMAND_COUNT + 1);
            command.which_command = pick == COMMAND_COUNT ? 0 : COMMANDS[pick];
            std::memset(&command.command, 0, sizeof(command.command));
            set_arguments(command, plan_id, random);
            break;
        }
        default:  // its arguments
            set_arguments(command, plan_id, random);
            break;
    }
}

std::vector<uint8_t> encode_command(const obduck_ctl_CommandRequest& command) {
    std::vector<uint8_t> out(256, 0);
    pb_ostream_t stream = pb_ostream_from_buffer(out.data(), out.size());
    if (!pb_encode(&stream, obduck_ctl_CommandRequest_fields, &command)) {
        return std::vector<uint8_t>();
    }
    out.resize(stream.bytes_written);
    return out;
}

bool decode_command(const std::vector<uint8_t>& payload, obduck_ctl_CommandRequest& out) {
    out = obduck_ctl_CommandRequest_init_zero;
    pb_istream_t stream = pb_istream_from_buffer(payload.data(), payload.size());
    return pb_decode(&stream, obduck_ctl_CommandRequest_fields, &out);
}

// The top-level fields of a protobuf message: where each starts, where its value starts, where
// it ends. False at the first field that does not parse.
struct WireField {
    std::size_t start = 0;
    std::size_t value = 0;
    std::size_t end = 0;
    uint32_t wire_type = 0;
};

bool read_varint(const std::vector<uint8_t>& bytes, std::size_t& position, uint64_t& value) {
    value = 0;
    for (uint32_t shift = 0; shift < 64 && position < bytes.size(); shift = shift + 7) {
        const uint8_t byte = bytes[position];
        position = position + 1;
        value |= static_cast<uint64_t>(byte & 0x7f) << shift;
        if ((byte & 0x80) == 0) {
            return true;
        }
    }
    return false;
}

bool walk_fields(const std::vector<uint8_t>& message, std::vector<WireField>& fields) {
    std::size_t position = 0;
    while (position < message.size()) {
        WireField field;
        field.start = position;
        uint64_t tag = 0;
        if (!read_varint(message, position, tag)) {
            return false;
        }
        field.wire_type = static_cast<uint32_t>(tag & 7);
        if (field.wire_type == 0) {
            uint64_t ignored = 0;
            if (!read_varint(message, position, ignored)) {
                return false;
            }
            field.value = field.start;
        } else if (field.wire_type == 2) {
            uint64_t length = 0;
            if (!read_varint(message, position, length) || length > message.size() - position) {
                return false;
            }
            field.value = position;
            position = position + static_cast<std::size_t>(length);
        } else {
            return false;
        }
        field.end = position;
        fields.push_back(field);
    }
    return true;
}

void append_varint(std::vector<uint8_t>& out, uint64_t value) {
    while (value >= 0x80) {
        out.push_back(static_cast<uint8_t>((value & 0x7f) | 0x80));
        value = value >> 7;
    }
    out.push_back(static_cast<uint8_t>(value));
}

// Bytes changed in one of the ways a broken or hostile sender changes them.
std::vector<uint8_t> mutate_bytes(const std::vector<uint8_t>& input,
                                  const std::vector<uint8_t>& other, Random& random) {
    std::vector<uint8_t> output = input;
    switch (random.below(10)) {
        case 0: {  // flip bits
            if (output.empty()) {
                break;
            }
            const uint32_t flips = 1 + random.below(4);
            for (uint32_t index = 0; index < flips; index = index + 1) {
                const std::size_t position = random.below(static_cast<uint32_t>(output.size()));
                output[position] = static_cast<uint8_t>(output[position] ^ (1u << random.below(8)));
            }
            break;
        }
        case 1:  // truncate
            output.resize(output.empty() ? 0 : random.below(static_cast<uint32_t>(output.size())));
            break;
        case 2: {  // insert noise
            const uint32_t count = 1 + random.below(8);
            const std::size_t position = random.below(static_cast<uint32_t>(output.size() + 1));
            for (uint32_t index = 0; index < count; index = index + 1) {
                output.insert(output.begin() + static_cast<std::ptrdiff_t>(position), random.byte());
            }
            break;
        }
        case 3: {  // delete a range
            if (output.empty()) {
                break;
            }
            const std::size_t start = random.below(static_cast<uint32_t>(output.size()));
            const std::size_t count =
                1 + random.below(static_cast<uint32_t>(output.size() - start));
            output.erase(output.begin() + static_cast<std::ptrdiff_t>(start),
                         output.begin() + static_cast<std::ptrdiff_t>(start + count));
            break;
        }
        case 4: {  // a length or tag byte that lies
            if (output.empty()) {
                break;
            }
            output[random.below(static_cast<uint32_t>(output.size()))] =
                static_cast<uint8_t>(random.below(64));
            break;
        }
        case 5: {  // a length-delimited field grown or shrunk, its length kept honest
            std::vector<WireField> fields;
            if (!walk_fields(output, fields) || fields.empty()) {
                break;
            }
            const WireField field = fields[random.below(static_cast<uint32_t>(fields.size()))];
            if (field.wire_type != 2) {
                break;
            }
            std::vector<uint8_t> value(output.begin() + static_cast<std::ptrdiff_t>(field.value),
                                       output.begin() + static_cast<std::ptrdiff_t>(field.end));
            if (random.below(2) == 0) {
                const uint32_t extra = 1 + random.below(3);
                for (uint32_t index = 0; index < extra; index = index + 1) {
                    value.push_back(random.byte());
                }
            } else if (!value.empty()) {
                value.resize(random.below(static_cast<uint32_t>(value.size())));
            }
            std::vector<uint8_t> rebuilt(output.begin(),
                                         output.begin() + static_cast<std::ptrdiff_t>(field.start));
            uint64_t tag = 0;
            std::size_t position = field.start;
            read_varint(output, position, tag);
            append_varint(rebuilt, tag);
            append_varint(rebuilt, value.size());
            rebuilt.insert(rebuilt.end(), value.begin(), value.end());
            rebuilt.insert(rebuilt.end(), output.begin() + static_cast<std::ptrdiff_t>(field.end),
                           output.end());
            output.swap(rebuilt);
            break;
        }
        case 6: {  // a field this build does not know, or a known one sent twice or retyped
            const uint32_t pick = random.below(3);
            if (pick == 0) {
                // Field 5 to 31, as a varint or a short length-delimited value: a newer sender.
                append_varint(output, (static_cast<uint64_t>(5 + random.below(27)) << 3) |
                                          (random.below(2) == 0 ? 0u : 2u));
                append_varint(output, random.below(3));
                for (uint32_t index = 0; index < output.back(); index = index + 1) {
                    output.push_back(random.byte());
                }
            } else {
                std::vector<WireField> fields;
                if (!walk_fields(output, fields) || fields.empty()) {
                    break;
                }
                const WireField field = fields[random.below(static_cast<uint32_t>(fields.size()))];
                std::vector<uint8_t> copy(output.begin() + static_cast<std::ptrdiff_t>(field.start),
                                          output.begin() + static_cast<std::ptrdiff_t>(field.end));
                if (pick == 2) {
                    copy[0] = static_cast<uint8_t>((copy[0] & 0xf8) | random.below(8));
                }
                output.insert(output.end(), copy.begin(), copy.end());
            }
            break;
        }
        case 7: {  // spliced with another command's bytes
            const std::size_t cut = random.below(static_cast<uint32_t>(output.size() + 1));
            const std::size_t from = random.below(static_cast<uint32_t>(other.size() + 1));
            output.resize(cut);
            output.insert(output.end(), other.begin() + static_cast<std::ptrdiff_t>(from),
                          other.end());
            break;
        }
        case 8:  // nothing at all
            output.clear();
            break;
        default:  // noise
            output.assign(random.below(120), 0);
            for (uint8_t& byte : output) {
                byte = random.byte();
            }
            break;
    }
    return output;
}

struct HubState {
    bool streaming = false;
    bool streaming_requested = false;
    bool logging = false;
    uint32_t state_revision = 0;
};

HubState state_of(const HubRig& hub) {
    HubState state;
    state.streaming = hub.streaming();
    state.streaming_requested = hub.streaming_requested();
    state.logging = hub.logging();
    state.state_revision = hub.state_revision();
    return state;
}

bool same_state(const HubState& left, const HubState& right) {
    return left.streaming == right.streaming &&
           left.streaming_requested == right.streaming_requested &&
           left.logging == right.logging && left.state_revision == right.state_revision;
}

bool is_query(pb_size_t tag) {
    return tag == obduck_ctl_CommandRequest_get_status_tag ||
           tag == obduck_ctl_CommandRequest_get_log_status_tag;
}

// docs/17's steps 1 to 5 for a Console request over USB: true when it reaches step 6 and runs.
bool reaches_step_6(bool hello, bool target_has_identity, bool decoded,
                    const obduck_ctl_CommandRequest& command, uint32_t header_request_id) {
    if (!hello || !decoded || command.request_id != header_request_id ||
        command.which_command == 0 || command.sender_id.size != 16 ||
        command.boot_nonce.size != 16 || !target_has_identity) {
        return false;
    }
    const std::array<uint8_t, 16> zero = {};
    const bool current = std::memcmp(command.boot_nonce.bytes, BOOT_NONCE.data(), 16) == 0;
    if (command.which_command == obduck_ctl_CommandRequest_get_status_tag) {
        return current || std::memcmp(command.boot_nonce.bytes, zero.data(), 16) == 0;
    }
    return current && command.project_revision == PROJECT_REVISION;
}

struct FuzzRun {
    std::size_t iterations = 0;
    std::size_t allocations = 0;
    std::size_t probes = 0;
    std::size_t ran = 0;
    std::size_t refused = 0;
    std::size_t state_changes = 0;
    std::size_t radio_reports = 0;
    std::size_t failures = 0;
};

// Reports a broken property with the iteration that broke it, at most a few times per run.
void fail(FuzzRun& run, uint32_t iteration, const std::string& what) {
    run.failures = run.failures + 1;
    if (run.failures <= 8) {
        test::report_failure(__FILE__, __LINE__,
                             "iteration " + std::to_string(iteration) + ": " + what);
    }
}

// The probe: a valid SelectTelemetryPlan of the active plan from the Console under `sender` and
// `request_id`. It runs and changes nothing unless the cache holds a record under that key.
bool probe_runs(HubRig& hub, const uint8_t* sender, uint32_t request_id, uint32_t plan_id) {
    obduck_ctl_CommandRequest command = obduck_ctl_CommandRequest_init_zero;
    set_bytes(command.sender_id, sender, 16);
    command.request_id = request_id;
    command.project_revision = PROJECT_REVISION;
    set_bytes(command.boot_nonce, BOOT_NONCE.data(), 16);
    command.which_command = obduck_ctl_CommandRequest_select_telemetry_plan_tag;
    command.command.select_telemetry_plan.plan_id = plan_id;
    const uint32_t revision = hub.state_revision();
    const std::vector<uint8_t> record = usb_request_record(
        static_cast<uint16_t>(usb_protocol::MessageType::EXECUTE_COMMAND), request_id,
        encode_command(command));
    const usb_protocol::Dispatcher::Reply reply =
        deliver_usb(hub.usb(), record, usb_protocol::PeerRole::CONSOLE);
    UsbReply read;
    usb_protocol::ExecuteCommandResponse response;
    return reply.has_record && read_usb_reply(reply.record, reply.record_length, read) &&
           usb_protocol::decode_execute_command_response(read.payload.data(), read.payload.size(),
                                                         response) &&
           response.status.status == OK && response.has_result &&
           response.result.request_id == request_id && response.result.state_revision == revision;
}

FuzzRun fuzz(uint64_t seed, uint32_t iterations, bool target_has_identity) {
    FuzzRun run;
    const Dictionary dictionary;
    boot_identity::CommandTarget target;
    HubRig hub(target, dictionary, PROJECT_REVISION, BOOT_STATE_REVISION,
               target_has_identity ? BOOT_NONCE.data() : nullptr);
    if (!hub.ready() || !complete_hello(hub.usb())) {
        fail(run, 0, "the Hub did not boot");
        return run;
    }
    const uint32_t plan_id = dictionary.layout.topic_id;

    radio_session::Peer gauge;
    gauge.in_use = true;
    gauge.logical_address = GAUGE_ADDRESS;
    gauge.device_id = GAUGE_ID;

    Random random(seed);
    // A fresh request ID every time, so a probe can only find what this iteration left.
    uint32_t request_id = 0x10000000;
    std::vector<uint8_t> answer(ctl_transport::MAX_MESSAGE_BYTES, 0);

    for (uint32_t iteration = 0; iteration < iterations; iteration = iteration + 1) {
        run.iterations = run.iterations + 1;
        request_id = request_id + 1 + random.below(997);
        const Door door = static_cast<Door>(random.below(3));
        const std::array<uint8_t, 16>& sender = door == Door::CONSOLE_USB ? CONSOLE_ID : GAUGE_ID;

        // SetStreaming a third of the time: the one command that changes the Hub, so the only one
        // that can show a change where there should be none.
        const pb_size_t tag = random.below(3) == 0 ? obduck_ctl_CommandRequest_set_streaming_tag
                                                   : COMMANDS[random.below(COMMAND_COUNT)];
        obduck_ctl_CommandRequest command =
            seed_command(tag, sender, request_id, plan_id, random);
        const obduck_ctl_CommandRequest other =
            seed_command(COMMANDS[random.below(COMMAND_COUNT)], sender, request_id, plan_id, random);
        const uint32_t field_rounds = random.below(3);
        for (uint32_t round = 0; round < field_rounds; round = round + 1) {
            mutate_field(command, plan_id, random);
        }
        std::vector<uint8_t> payload = encode_command(command);
        const uint32_t byte_rounds = random.below(4) == 0 ? 0 : random.below(3);
        for (uint32_t round = 0; round < byte_rounds; round = round + 1) {
            payload = mutate_bytes(payload, encode_command(other), random);
        }

        obduck_ctl_CommandRequest decoded = obduck_ctl_CommandRequest_init_zero;
        const bool decodes = decode_command(payload, decoded);
        // Now and then before Hello, which is a refusal too.
        const bool skip_hello = door != Door::GAUGE_RADIO && random.below(16) == 0;
        if (skip_hello) {
            hub.usb().connection_reset();
        }

        const HubState before = state_of(hub);
        const std::size_t cached_before = target.cached_entry_count();
        bool ok = false;
        bool runs = false;
        if (door == Door::GAUGE_RADIO) {
            const bool critical = random.below(8) == 0;
            const std::vector<uint8_t> message = command_envelope(payload, critical);
            RadioOutcome outcome;
            {
                AllocationGuard guard;
                outcome = deliver_radio(hub.radio(), gauge, message, critical, answer.data(),
                                        answer.size());
                run.allocations = run.allocations + guard.count();
            }
            if (outcome.responded) {
                obduck_ctl_CtlEnvelope envelope = obduck_ctl_CtlEnvelope_init_zero;
                pb_istream_t stream = pb_istream_from_buffer(answer.data(), outcome.length);
                if (!pb_decode(&stream, obduck_ctl_CtlEnvelope_fields, &envelope)) {
                    fail(run, iteration, "a radio answer that is not a CtlEnvelope");
                } else if (envelope.msg_type == STATUS_REPORT) {
                    ok = true;
                    run.radio_reports = run.radio_reports + 1;
                    if (!decodes || decoded.which_command != obduck_ctl_CommandRequest_get_status_tag) {
                        fail(run, iteration, "the radio answered a StatusReport to a non-GetStatus");
                    }
                } else if (envelope.msg_type == COMMAND_RESULT) {
                    obduck_ctl_CommandResult result = obduck_ctl_CommandResult_init_zero;
                    pb_istream_t body =
                        pb_istream_from_buffer(envelope.body.bytes, envelope.body.size);
                    if (!pb_decode(&body, obduck_ctl_CommandResult_fields, &result) ||
                        result.status == obduck_ctl_StatusCode_STATUS_CODE_OK) {
                        fail(run, iteration, "the radio answered a mutation OK");
                    }
                } else {
                    fail(run, iteration, "the radio answered message type " +
                                             std::to_string(envelope.msg_type));
                }
            }
        } else {
            const usb_protocol::PeerRole role = door == Door::CONSOLE_USB
                                                    ? usb_protocol::PeerRole::CONSOLE
                                                    : usb_protocol::PeerRole::GAUGE;
            const std::vector<uint8_t> record = usb_request_record(
                static_cast<uint16_t>(usb_protocol::MessageType::EXECUTE_COMMAND), request_id,
                payload);
            usb_protocol::Dispatcher::Reply reply;
            {
                AllocationGuard guard;
                reply = deliver_usb(hub.usb(), record, role);
                run.allocations = run.allocations + guard.count();
            }
            UsbReply read;
            usb_protocol::ExecuteCommandResponse response;
            if (!reply.has_record || !read_usb_reply(reply.record, reply.record_length, read) ||
                !usb_protocol::decode_execute_command_response(read.payload.data(),
                                                               read.payload.size(), response)) {
                fail(run, iteration, "an ExecuteCommand with no ExecuteCommandResponse");
            } else {
                ok = response.status.status == OK;
                if (door == Door::GAUGE_USB &&
                    (response.status.status !=
                         static_cast<uint32_t>(usb_protocol::StatusCode::PERMISSION_DENIED) ||
                     response.status.detail_code !=
                         static_cast<uint32_t>(usb_protocol::DetailCode::GAUGE_MAY_NOT_MUTATE))) {
                    fail(run, iteration, "a Gauge over USB was not refused GAUGE_MAY_NOT_MUTATE");
                }
            }
            runs = door == Door::CONSOLE_USB &&
                   reaches_step_6(!skip_hello, target_has_identity, decodes, decoded, request_id);
            if (ok && !runs) {
                fail(run, iteration, "OK for a request docs/17 refuses at steps 1 to 5");
            }
        }
        const HubState after = state_of(hub);
        if (runs) {
            run.ran = run.ran + 1;
        } else {
            run.refused = run.refused + 1;
        }
        if (!same_state(before, after)) {
            run.state_changes = run.state_changes + 1;
        }

        if (!ok && !same_state(before, after)) {
            fail(run, iteration, "an answer that is not OK changed the Hub");
        }
        if (door != Door::CONSOLE_USB && !same_state(before, after)) {
            fail(run, iteration, "a Gauge changed the Hub");
        }
        if (runs && decoded.which_command == obduck_ctl_CommandRequest_set_streaming_tag) {
            const bool moved = before.streaming_requested != after.streaming_requested;
            if (!ok || after.streaming_requested != decoded.command.set_streaming.enabled ||
                after.state_revision != before.state_revision + (moved ? 1u : 0u)) {
                fail(run, iteration, "a SetStreaming that ran did not set what it asked");
            }
        } else if (!same_state(before, after)) {
            fail(run, iteration, "a command other than SetStreaming changed the Hub");
        }

        // Only a command that ran is recorded, and never a query.
        const bool may_record = runs && !is_query(decoded.which_command);
        if (skip_hello && !complete_hello(hub.usb())) {
            fail(run, iteration, "Hello failed");
        }
        if (!may_record) {
            if (target.cached_entry_count() != cached_before) {
                fail(run, iteration, "a request that did not run added a record");
            }
            if (target_has_identity) {
                const uint8_t* key = decodes && decoded.sender_id.size == 16
                                         ? decoded.sender_id.bytes
                                         : CONSOLE_ID.data();
                run.probes = run.probes + 1;
                if (!probe_runs(hub, key, request_id, plan_id)) {
                    fail(run, iteration,
                         "a valid request under the refused one's sender and request ID did not "
                         "run: the refusal left a record");
                }
            }
        }
    }
    return run;
}

}  // namespace

OBDUCK_TEST(the_allocation_counter_itself_works) {
    std::size_t observed = 0;
    {
        AllocationGuard guard;
        volatile int* leak = new int(7);
        observed = guard.count();
        delete leak;
    }
    OBDUCK_CHECK(observed >= 1);
}

OBDUCK_TEST(fuzzed_commands_change_the_hub_only_when_the_console_may) {
    const FuzzRun run = fuzz(0x0BD0C9A11C0DEull, 5000, true);
    OBDUCK_CHECK_EQ(run.failures, std::size_t{0});
    OBDUCK_CHECK_EQ(run.allocations, std::size_t{0});
    // The mix must reach both sides of every rule, or it proves only one of them.
    OBDUCK_CHECK(run.ran > 200);
    OBDUCK_CHECK(run.refused > 2500);
    OBDUCK_CHECK(run.state_changes > 40);
    OBDUCK_CHECK(run.radio_reports > 20);
    OBDUCK_CHECK(run.probes > 2500);
}

OBDUCK_TEST(fuzzed_commands_to_a_hub_with_no_boot_identity_change_nothing) {
    // D-045: a target whose random draw failed accepts no command, so nothing runs at all.
    const FuzzRun run = fuzz(0xFA017ED5EEDull, 1500, false);
    OBDUCK_CHECK_EQ(run.failures, std::size_t{0});
    OBDUCK_CHECK_EQ(run.allocations, std::size_t{0});
    OBDUCK_CHECK_EQ(run.ran, std::size_t{0});
    OBDUCK_CHECK_EQ(run.state_changes, std::size_t{0});
}
