// The G2 payload messages against schema/testvectors/usb_messages_v1.json.
//
// The expected bytes in that file come from `protoc --encode`, so this test checks the
// implementation against the protobuf compiler rather than against the Console. Every case
// is checked in both directions: protoc's bytes must decode into the expected fields, and
// the decoded message must re-encode to protoc's bytes exactly. Round-tripping alone would
// pass for a codec that is consistently wrong.

#include "obduck/usb_protocol/framing.hpp"
#include "obduck/usb_protocol/messages.hpp"
#include "obduck/usb_protocol/object_messages.hpp"

#include "usb_test_support.hpp"

#include "obduck_test.hpp"

#include <string>
#include <vector>

using namespace obduck::usb_protocol;  // NOLINT: a test of one component's whole surface

using obduck::usb_protocol::test_support::hex_bytes;
using obduck::usb_protocol::test_support::hex_text;
using obduck::vectors::JsonValue;
using obduck::vectors::load_vector;

namespace {

constexpr std::size_t WORK_BUFFER = MAX_PAYLOAD_SIZE;

std::string bytes_to_hex(const uint8_t* data, std::size_t length) {
    return obduck::vectors::hex_from_bytes(data, length);
}

template <std::size_t CAPACITY>
std::string field_hex(const pb::BoundedBytes<CAPACITY>& field) {
    return bytes_to_hex(field.data(), field.length());
}

template <std::size_t CAPACITY>
std::string field_text(const pb::BoundedString<CAPACITY>& field) {
    return std::string(field.data(), field.length());
}

// Decodes `encoded` as `message_name` and re-encodes it. Returns false when the message name
// is not one this test knows, which is itself a failure: a vector nobody executes is worse
// than no vector.
bool decode_then_encode(const std::string& message_name, const std::vector<uint8_t>& encoded,
                        std::vector<uint8_t>& out, bool& decoded_ok) {
    std::vector<uint8_t> buffer(WORK_BUFFER, 0);
    std::size_t length = 0;
    decoded_ok = false;

    const uint8_t* data = encoded.empty() ? nullptr : encoded.data();
    const std::size_t size = encoded.size();

#define OBDUCK_CASE(name, type, decoder, encoder)                        \
    if (message_name == name) {                                          \
        type message;                                                    \
        decoded_ok = decoder(data, size, message);                       \
        if (!decoded_ok) {                                               \
            return true;                                                 \
        }                                                                \
        if (!encoder(message, buffer.data(), buffer.size(), length)) {   \
            return true;                                                 \
        }                                                                \
        out.assign(buffer.begin(), buffer.begin() + length);             \
        return true;                                                     \
    }

    OBDUCK_CASE("obduck.usb.HelloRequest", HelloRequest, decode_hello_request,
                encode_hello_request)
    OBDUCK_CASE("obduck.usb.HelloResponse", HelloResponse, decode_hello_response,
                encode_hello_response)
    OBDUCK_CASE("obduck.usb.GetStatusRequest", GetStatusRequest, decode_get_status_request,
                encode_get_status_request)
    OBDUCK_CASE("obduck.usb.GetStatusResponse", GetStatusResponse, decode_get_status_response,
                encode_get_status_response)
    OBDUCK_CASE("obduck.usb.BeginProvisionRequest", BeginProvisionRequest,
                decode_begin_provision_request, encode_begin_provision_request)
    OBDUCK_CASE("obduck.usb.BeginProvisionResponse", BeginProvisionResponse,
                decode_begin_provision_response, encode_begin_provision_response)
    OBDUCK_CASE("obduck.usb.WriteProvisionChunkRequest", WriteProvisionChunkRequest,
                decode_write_provision_chunk_request, encode_write_provision_chunk_request)
    OBDUCK_CASE("obduck.usb.WriteProvisionChunkResponse", WriteProvisionChunkResponse,
                decode_write_provision_chunk_response, encode_write_provision_chunk_response)
    OBDUCK_CASE("obduck.usb.GetProvisionStatusRequest", GetProvisionStatusRequest,
                decode_get_provision_status_request, encode_get_provision_status_request)
    OBDUCK_CASE("obduck.usb.GetProvisionStatusResponse", GetProvisionStatusResponse,
                decode_get_provision_status_response, encode_get_provision_status_response)
    OBDUCK_CASE("obduck.usb.CommitProvisionRequest", CommitProvisionRequest,
                decode_commit_provision_request, encode_commit_provision_request)
    OBDUCK_CASE("obduck.usb.CommitProvisionResponse", CommitProvisionResponse,
                decode_commit_provision_response, encode_commit_provision_response)
    OBDUCK_CASE("obduck.usb.AbortProvisionRequest", AbortProvisionRequest,
                decode_abort_provision_request, encode_abort_provision_request)
    OBDUCK_CASE("obduck.usb.AbortProvisionResponse", AbortProvisionResponse,
                decode_abort_provision_response, encode_abort_provision_response)
    OBDUCK_CASE("obduck.usb.SubscribeTelemetryRequest", SubscribeTelemetryRequest,
                decode_subscribe_telemetry_request, encode_subscribe_telemetry_request)
    OBDUCK_CASE("obduck.usb.SubscribeTelemetryResponse", SubscribeTelemetryResponse,
                decode_subscribe_telemetry_response, encode_subscribe_telemetry_response)
    OBDUCK_CASE("obduck.usb.UnsubscribeTelemetryResponse", UnsubscribeTelemetryResponse,
                decode_unsubscribe_telemetry_response, encode_unsubscribe_telemetry_response)
    OBDUCK_CASE("obduck.usb.TelemetryEvent", TelemetryEvent, decode_telemetry_event,
                encode_telemetry_event)
    // The object transfer and IdentifyGauge (D-094).
    OBDUCK_CASE("obduck.ctl.ObjectManifest", ObjectManifest, decode_object_manifest,
                encode_object_manifest)
    OBDUCK_CASE("obduck.usb.BeginObjectTransferRequest", BeginObjectTransferRequest,
                decode_begin_object_transfer_request, encode_begin_object_transfer_request)
    OBDUCK_CASE("obduck.usb.BeginObjectTransferResponse", BeginObjectTransferResponse,
                decode_begin_object_transfer_response, encode_begin_object_transfer_response)
    OBDUCK_CASE("obduck.usb.WriteObjectChunkRequest", WriteObjectChunkRequest,
                decode_write_object_chunk_request, encode_write_object_chunk_request)
    OBDUCK_CASE("obduck.usb.WriteObjectChunkResponse", WriteObjectChunkResponse,
                decode_write_object_chunk_response, encode_write_object_chunk_response)
    OBDUCK_CASE("obduck.usb.GetObjectTransferStatusRequest", GetObjectTransferStatusRequest,
                decode_get_object_transfer_status_request,
                encode_get_object_transfer_status_request)
    OBDUCK_CASE("obduck.usb.GetObjectTransferStatusResponse", GetObjectTransferStatusResponse,
                decode_get_object_transfer_status_response,
                encode_get_object_transfer_status_response)
    OBDUCK_CASE("obduck.usb.CommitObjectTransferRequest", CommitObjectTransferRequest,
                decode_commit_object_transfer_request, encode_commit_object_transfer_request)
    OBDUCK_CASE("obduck.usb.CommitObjectTransferResponse", CommitObjectTransferResponse,
                decode_commit_object_transfer_response, encode_commit_object_transfer_response)
    OBDUCK_CASE("obduck.usb.AbortObjectTransferRequest", AbortObjectTransferRequest,
                decode_abort_object_transfer_request, encode_abort_object_transfer_request)
    OBDUCK_CASE("obduck.usb.AbortObjectTransferResponse", AbortObjectTransferResponse,
                decode_abort_object_transfer_response, encode_abort_object_transfer_response)
    OBDUCK_CASE("obduck.usb.GetObjectStatusRequest", GetObjectStatusRequest,
                decode_get_object_status_request, encode_get_object_status_request)
    OBDUCK_CASE("obduck.usb.GetObjectStatusResponse", GetObjectStatusResponse,
                decode_get_object_status_response, encode_get_object_status_response)
    OBDUCK_CASE("obduck.usb.IdentifyGaugeRequest", IdentifyGaugeRequest,
                decode_identify_gauge_request, encode_identify_gauge_request)
    OBDUCK_CASE("obduck.usb.IdentifyGaugeResponse", IdentifyGaugeResponse,
                decode_identify_gauge_response, encode_identify_gauge_response)

#undef OBDUCK_CASE

    if (message_name == "obduck.usb.ResponseStatus") {
        // Only ever seen nested. The corpus encodes it on its own, so nest it here as field 1
        // of a response payload and read it back through the preamble decoder: the decision
        // under test is then the status's own bounds, not the absence of a preamble.
        std::vector<uint8_t> payload;
        payload.push_back((1u << 3) | 2u);
        std::size_t remaining = size;
        do {
            const uint8_t low = static_cast<uint8_t>(remaining & 0x7f);
            remaining >>= 7;
            payload.push_back(remaining != 0 ? static_cast<uint8_t>(low | 0x80) : low);
        } while (remaining != 0);
        payload.insert(payload.end(), data, data + size);
        ResponseStatus message;
        decoded_ok = decode_response_preamble(payload.data(), payload.size(), message);
        return true;
    }
    return false;
}

// Returns a pointer, not a reference, into `cases`.
//
// The pointer is what keeps GCC quiet. A function that returns a reference derived from its
// own argument trips -Wdangling-reference, which GCC cannot prove is safe here even though
// `cases` always outlives the result. The warning is a false positive, but the host build is
// -Werror and CI builds on GCC as well as clang, so the choice is to suppress a real
// diagnostic or to stop producing it. A pointer states the aliasing outright and costs
// nothing at the call site.
const JsonValue* find_case(const JsonValue& cases, const std::string& name) {
    for (std::size_t index = 0; index < cases.size(); ++index) {
        if (cases.at(index).at("name").as_string() == name) {
            return &cases.at(index);
        }
    }
    return &cases.at(cases.size());  // aborts: a test naming a missing case is a defect
}

}  // namespace

OBDUCK_TEST(every_payload_vector_decodes_and_re_encodes_to_protocs_exact_bytes) {
    const JsonValue cases = load_vector("usb_messages_v1.json").at("cases");
    OBDUCK_CHECK(cases.size() > 0);

    for (std::size_t index = 0; index < cases.size(); ++index) {
        const JsonValue& entry = cases.at(index);
        const std::string name = entry.at("name").as_string();
        const std::string message_name = entry.at("message").as_string();
        const std::vector<uint8_t> encoded = hex_bytes(entry.at("encoded_hex"));

        std::vector<uint8_t> re_encoded;
        bool decoded_ok = false;
        const bool known = decode_then_encode(message_name, encoded, re_encoded, decoded_ok);
        OBDUCK_CHECK_EQ(name + (known ? " is executed" : " is NOT executed"),
                        name + " is executed");
        OBDUCK_CHECK_EQ(name + (decoded_ok ? " decodes" : " fails to decode"),
                        name + " decodes");
        OBDUCK_CHECK_EQ(name + ":" + hex_text(re_encoded), name + ":" + hex_text(encoded));
    }
}

OBDUCK_TEST(a_hello_response_decodes_into_the_fields_the_vector_names) {
    const JsonValue cases = load_vector("usb_messages_v1.json").at("cases");
    const JsonValue& entry = *find_case(cases, "hello_response_provisioned");
    const std::vector<uint8_t> encoded = hex_bytes(entry.at("encoded_hex"));
    const JsonValue& fields = entry.at("fields");

    HelloResponse message;
    OBDUCK_CHECK(decode_hello_response(encoded.data(), encoded.size(), message));

    OBDUCK_CHECK_EQ(static_cast<uint64_t>(message.status.status),
                    fields.at("status").at("status").as_uint64());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(message.device_kind),
                    fields.at("device_kind").as_uint64());
    OBDUCK_CHECK_EQ(field_text(message.hardware_revision),
                    fields.at("hardware_revision").as_string());
    OBDUCK_CHECK_EQ(field_text(message.firmware_version),
                    fields.at("firmware_version").as_string());
    OBDUCK_CHECK(message.has_supported);
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(message.supported.max_major),
                    fields.at("supported").at("max_major").as_uint64());
    OBDUCK_CHECK_EQ(field_hex(message.factory_wifi_mac),
                    fields.at("factory_wifi_mac_hex").as_string());
    OBDUCK_CHECK_EQ(field_hex(message.device_id), fields.at("device_id_hex").as_string());
    OBDUCK_CHECK_EQ(field_hex(message.project_id), fields.at("project_id_hex").as_string());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(message.project_revision),
                    fields.at("project_revision").as_uint64());
    OBDUCK_CHECK(message.has_limits);
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(message.limits.max_provision_chunk),
                    fields.at("limits").at("max_provision_chunk").as_uint64());
    // The device is provisioned and staging is clean, so the pending id is absent, not zero.
    OBDUCK_CHECK(message.pending_transaction_id.empty());
}

OBDUCK_TEST(a_telemetry_event_carries_per_group_ages_and_an_invalid_signal) {
    const JsonValue cases = load_vector("usb_messages_v1.json").at("cases");
    const JsonValue& entry = *find_case(cases, "telemetry_event");
    const std::vector<uint8_t> encoded = hex_bytes(entry.at("encoded_hex"));
    const JsonValue& fields = entry.at("fields");

    TelemetryEvent message;
    OBDUCK_CHECK(decode_telemetry_event(encoded.data(), encoded.size(), message));

    OBDUCK_CHECK_EQ(field_hex(message.dictionary_sha256),
                    fields.at("dictionary_sha256_hex").as_string());
    OBDUCK_CHECK_EQ(message.dictionary_sha256.length(), static_cast<std::size_t>(32));
    OBDUCK_CHECK_EQ(message.monotonic_us, fields.at("monotonic_us").as_uint64());
    OBDUCK_CHECK_EQ(message.signal_count, fields.at("signals").size());
    OBDUCK_CHECK_EQ(message.age_count, fields.at("ages").size());

    for (std::size_t index = 0; index < message.signal_count; ++index) {
        const JsonValue& expected = fields.at("signals").at(index);
        OBDUCK_CHECK_EQ(static_cast<uint64_t>(message.signals[index].slot),
                        expected.at("slot").as_uint64());
        OBDUCK_CHECK_EQ(static_cast<double>(message.signals[index].value),
                        expected.at("value").as_number());
        OBDUCK_CHECK_EQ(message.signals[index].valid, expected.at("valid").as_boolean());
    }
    // Invariant 2 on the wire: one group stale while the others are fresh.
    OBDUCK_CHECK(!message.ages[0].stale);
    OBDUCK_CHECK(message.ages[2].stale);
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(message.ages[2].age_ms), static_cast<uint64_t>(1800));
}

OBDUCK_TEST(a_maximum_width_telemetry_event_fits_inside_one_record) {
    const JsonValue cases = load_vector("usb_messages_v1.json").at("cases");
    const JsonValue& entry = *find_case(cases, "telemetry_event_max_width");
    const std::vector<uint8_t> encoded = hex_bytes(entry.at("encoded_hex"));

    TelemetryEvent message;
    OBDUCK_CHECK(decode_telemetry_event(encoded.data(), encoded.size(), message));
    OBDUCK_CHECK_EQ(message.signal_count, MAX_TELEMETRY_SIGNALS);
    OBDUCK_CHECK_EQ(message.age_count, MAX_ACQUISITION_GROUPS);
    OBDUCK_CHECK(encoded.size() <= MAX_PAYLOAD_SIZE);
    OBDUCK_CHECK(encoded.size() <= MAX_TELEMETRY_EVENT_ENCODED);
}

OBDUCK_TEST(a_maximum_provisioning_chunk_is_exactly_the_frozen_cap) {
    const JsonValue cases = load_vector("usb_messages_v1.json").at("cases");
    const JsonValue& entry = *find_case(cases, "write_provision_chunk_request_max");
    const std::vector<uint8_t> encoded = hex_bytes(entry.at("encoded_hex"));

    WriteProvisionChunkRequest message;
    OBDUCK_CHECK(decode_write_provision_chunk_request(encoded.data(), encoded.size(), message));
    OBDUCK_CHECK_EQ(message.data.length(), MAX_PROVISION_CHUNK_BYTES);
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(message.offset),
                    entry.at("fields").at("offset").as_uint64());
}

OBDUCK_TEST(a_refusal_payload_decodes_through_the_shared_response_preamble) {
    const JsonValue cases = load_vector("usb_messages_v1.json").at("cases");
    const JsonValue& entry = *find_case(cases, "refusal_preamble_permission_denied");
    const std::vector<uint8_t> encoded = hex_bytes(entry.at("encoded_hex"));

    // The same bytes read two ways: as the message the sender named, and as the preamble a
    // receiver that does not know that message can still read.
    HelloResponse as_hello;
    OBDUCK_CHECK(decode_hello_response(encoded.data(), encoded.size(), as_hello));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(as_hello.status.status), static_cast<uint64_t>(4));

    ResponseStatus preamble;
    OBDUCK_CHECK(decode_response_preamble(encoded.data(), encoded.size(), preamble));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(preamble.status), static_cast<uint64_t>(4));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(preamble.detail_code), static_cast<uint64_t>(1));
}

OBDUCK_TEST(a_field_a_newer_minor_added_is_skipped_and_the_rest_still_decodes) {
    const JsonValue tolerated = load_vector("usb_messages_v1.json").at("tolerated");
    OBDUCK_CHECK(tolerated.size() > 0);

    for (std::size_t index = 0; index < tolerated.size(); ++index) {
        const JsonValue& entry = tolerated.at(index);
        const std::string name = entry.at("name").as_string();
        const std::vector<uint8_t> encoded = hex_bytes(entry.at("encoded_hex"));

        if (entry.at("message").as_string() == "obduck.usb.GetStatusResponse") {
            // D-091: an enum value with no name is its unsigned number, never a known value.
            GetStatusResponse status;
            OBDUCK_CHECK_EQ(name + (decode_get_status_response(encoded.data(), encoded.size(),
                                                               status)
                                        ? " decodes"
                                        : " fails"),
                            name + " decodes");
            OBDUCK_CHECK_EQ(static_cast<uint64_t>(status.status.status),
                            entry.at("fields").at("status").at("status").as_uint64());
            OBDUCK_CHECK_EQ(static_cast<uint64_t>(status.status.detail_code),
                            entry.at("fields").at("status").at("detail_code").as_uint64());
            continue;
        }
        if (entry.has("reencoded_hex")) {
            // The object transfer and IdentifyGauge (D-094): an unknown field, an unpacked
            // repeated scalar or an enum value with no name. The canonical encoding is protoc's
            // of the case's fields, so re-encoding to it shows every known field survived.
            std::vector<uint8_t> re_encoded;
            bool decoded_ok = false;
            const bool known = decode_then_encode(entry.at("message").as_string(), encoded,
                                                  re_encoded, decoded_ok);
            OBDUCK_CHECK_EQ(name + (known ? " is executed" : " is NOT executed"),
                            name + " is executed");
            OBDUCK_CHECK_EQ(name + (decoded_ok ? " decodes" : " fails"), name + " decodes");
            OBDUCK_CHECK_EQ(name + ":" + hex_text(re_encoded),
                            name + ":" + entry.at("reencoded_hex").as_string());
            continue;
        }
        OBDUCK_CHECK_EQ(entry.at("message").as_string(), std::string("obduck.usb.HelloRequest"));
        HelloRequest message;
        OBDUCK_CHECK_EQ(name + (decode_hello_request(encoded.data(), encoded.size(), message)
                                    ? " decodes"
                                    : " fails"),
                        name + " decodes");
        OBDUCK_CHECK_EQ(static_cast<uint64_t>(message.console_protocol_major),
                        entry.at("fields").at("console_protocol_major").as_uint64());
        OBDUCK_CHECK_EQ(field_text(message.console_version),
                        entry.at("fields").at("console_version").as_string());
    }
}

OBDUCK_TEST(every_rejected_payload_fails_to_decode_rather_than_truncating) {
    const JsonValue rejected = load_vector("usb_messages_v1.json").at("rejected");
    OBDUCK_CHECK(rejected.size() > 0);

    for (std::size_t index = 0; index < rejected.size(); ++index) {
        const JsonValue& entry = rejected.at(index);
        const std::string name = entry.at("name").as_string();
        const std::string message_name = entry.at("message").as_string();
        const std::vector<uint8_t> encoded = hex_bytes(entry.at("encoded_hex"));

        std::vector<uint8_t> re_encoded;
        bool decoded_ok = true;
        const bool known = decode_then_encode(message_name, encoded, re_encoded, decoded_ok);
        OBDUCK_CHECK_EQ(name + (known ? " is executed" : " is NOT executed"),
                        name + " is executed");
        OBDUCK_CHECK_EQ(name + (decoded_ok ? " decoded" : " was rejected"),
                        name + " was rejected");
    }
}

OBDUCK_TEST(a_bounded_field_one_byte_over_its_limit_is_refused_not_shortened) {
    // The same shape as the committed rejected case, written out here so the intent is
    // visible next to the assertion: 17 bytes into a 16-byte device id.
    std::vector<uint8_t> encoded;
    encoded.push_back(static_cast<uint8_t>((8u << 3) | 2u));
    encoded.push_back(17);
    for (int index = 0; index < 17; ++index) {
        encoded.push_back(static_cast<uint8_t>(index + 1));
    }

    HelloResponse message;
    OBDUCK_CHECK(!decode_hello_response(encoded.data(), encoded.size(), message));
    OBDUCK_CHECK(message.device_id.empty());

    encoded[1] = 16;
    encoded.pop_back();
    OBDUCK_CHECK(decode_hello_response(encoded.data(), encoded.size(), message));
    OBDUCK_CHECK_EQ(message.device_id.length(), static_cast<std::size_t>(16));
}

// usb_messages_v1.json has no object-transfer case yet (D-094 names them; the corpus has not
// caught up). Until it does, every request and response in usb_object_exchanges_v1.json -
// each protoc's encoding of the text beside it - is the protoc check for the new codecs: it
// decodes and re-encodes byte for byte, refusals included. A payload the corpus marks as
// written by hand is malformed on purpose and must not decode.
OBDUCK_TEST(every_object_exchange_payload_re_encodes_to_protocs_exact_bytes) {
    const JsonValue scenarios = load_vector("usb_object_exchanges_v1.json").at("scenarios");
    std::size_t checked = 0;
    std::size_t malformed = 0;
    for (std::size_t scenario = 0; scenario < scenarios.size(); ++scenario) {
        const JsonValue& steps = scenarios.at(scenario).at("steps");
        const std::string scenario_name = scenarios.at(scenario).at("name").as_string();
        for (std::size_t index = 0; index < steps.size(); ++index) {
            const JsonValue& step = steps.at(index);
            if (step.at("op").as_string() != "request") {
                continue;
            }
            const std::string name = scenario_name + "/" + step.at("name").as_string();
            const JsonValue& request = step.at("request");
            const std::vector<uint8_t> payload = hex_bytes(request.at("payload_hex"));
            std::vector<uint8_t> re_encoded;
            bool decoded_ok = false;
            const bool known = decode_then_encode(request.at("message").as_string(), payload,
                                                  re_encoded, decoded_ok);
            OBDUCK_CHECK_EQ(name + (known ? " request executed" : " request NOT executed"),
                            name + " request executed");
            if (request.has("payload_note")) {
                OBDUCK_CHECK_EQ(name + (decoded_ok ? " decoded" : " was rejected"),
                                name + " was rejected");
                malformed = malformed + 1;
            } else {
                OBDUCK_CHECK_EQ(name + ":" + hex_text(re_encoded),
                                name + ":" + hex_text(payload));
            }

            const JsonValue& response = step.at("response");
            const std::vector<uint8_t> answer = hex_bytes(response.at("hex"));
            re_encoded.clear();
            const bool response_known = decode_then_encode(response.at("message").as_string(),
                                                           answer, re_encoded, decoded_ok);
            OBDUCK_CHECK_EQ(
                name + (response_known ? " response executed" : " response NOT executed"),
                name + " response executed");
            OBDUCK_CHECK_EQ(name + ":" + hex_text(re_encoded), name + ":" + hex_text(answer));
            checked = checked + 1;
        }
    }
    OBDUCK_CHECK(checked > 100);
    OBDUCK_CHECK(malformed >= 2);
}

OBDUCK_TEST(an_object_payload_over_its_bounds_is_refused_not_shortened) {
    // A chunk of 1,025 bytes, then of 1,024.
    std::vector<uint8_t> chunk = {static_cast<uint8_t>((3u << 3) | 2u), 0x81, 0x08};
    chunk.insert(chunk.end(), 1025, 0x5a);
    WriteObjectChunkRequest request;
    OBDUCK_CHECK(!decode_write_object_chunk_request(chunk.data(), chunk.size(), request));
    chunk[1] = 0x80;
    chunk.pop_back();
    OBDUCK_CHECK(decode_write_object_chunk_request(chunk.data(), chunk.size(), request));
    OBDUCK_CHECK_EQ(request.data.length(), static_cast<std::size_t>(1024));

    // Five supported formats where the bound is four, then four.
    std::vector<uint8_t> formats = {static_cast<uint8_t>((3u << 3) | 2u), 5, 1, 2, 3, 4, 5};
    GetObjectStatusResponse status;
    OBDUCK_CHECK(!decode_get_object_status_response(formats.data(), formats.size(), status));
    formats[1] = 4;
    formats.pop_back();
    OBDUCK_CHECK(decode_get_object_status_response(formats.data(), formats.size(), status));
    OBDUCK_CHECK_EQ(status.supported_format_count, static_cast<std::size_t>(4));

    // A boot_detail of 33 characters where the bound is 32.
    std::vector<uint8_t> detail = {static_cast<uint8_t>((8u << 3) | 2u), 33};
    detail.insert(detail.end(), 33, 'A');
    OBDUCK_CHECK(!decode_get_object_status_response(detail.data(), detail.size(), status));

    // A 17-byte transaction ID.
    std::vector<uint8_t> abort = {static_cast<uint8_t>((1u << 3) | 2u), 17};
    abort.insert(abort.end(), 17, 0x11);
    AbortObjectTransferRequest abort_request;
    OBDUCK_CHECK(!decode_abort_object_transfer_request(abort.data(), abort.size(), abort_request));

    // An encoder refuses a count the bound cannot hold.
    GetObjectStatusResponse too_many;
    too_many.supported_format_count = MAX_SUPPORTED_OBJECT_FORMATS + 1;
    uint8_t buffer[MAX_GET_OBJECT_STATUS_RESPONSE_ENCODED] = {};
    std::size_t length = 0;
    OBDUCK_CHECK(!encode_get_object_status_response(too_many, buffer, sizeof(buffer), length));
}
