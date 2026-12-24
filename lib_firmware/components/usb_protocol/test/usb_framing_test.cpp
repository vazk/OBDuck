// Record framing against the committed vectors.
//
// The vector files are read, never copied into this file. docs/17-mvp-usb-protocol.md makes
// them the specification, and a firmware test that carries its own copy of the expected
// bytes stops testing the committed vector the moment one of the two is edited.

#include "obduck/usb_protocol/framing.hpp"
#include "obduck/usb_protocol/message_types.hpp"

#include "usb_test_support.hpp"

#include "obduck_test.hpp"

#include <string>
#include <vector>

using obduck::usb_protocol::cobs_decode;
using obduck::usb_protocol::cobs_encode;
using obduck::usb_protocol::crc16_ccitt_false;
using obduck::usb_protocol::DiscardReason;
using obduck::usb_protocol::encode_record;
using obduck::usb_protocol::MAX_COBS_RECORD_SIZE;
using obduck::usb_protocol::MAX_DECODED_RECORD_SIZE;
using obduck::usb_protocol::MAX_PAYLOAD_SIZE;
using obduck::usb_protocol::MAX_WIRE_RECORD_SIZE;
using obduck::usb_protocol::MIN_DECODED_RECORD_SIZE;
using obduck::usb_protocol::ReceiveStatus;
using obduck::usb_protocol::RecordError;
using obduck::usb_protocol::RecordReceiver;
using obduck::usb_protocol::UsbHeader;
using obduck::usb_protocol::validate_record;
using obduck::usb_protocol::ValidationResult;
using obduck::usb_protocol::test_support::error_name;
using obduck::usb_protocol::test_support::feed_stream;
using obduck::usb_protocol::test_support::hex_bytes;
using obduck::usb_protocol::test_support::hex_text;
using obduck::usb_protocol::test_support::reason_name;
using obduck::vectors::JsonValue;
using obduck::vectors::load_vector;

namespace {

std::vector<uint8_t> build_wire_record(const UsbHeader& header,
                                       const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> output(MAX_WIRE_RECORD_SIZE, 0);
    const std::size_t written = encode_record(header, payload.empty() ? nullptr : payload.data(),
                                              payload.size(), output.data(), output.size());
    output.resize(written);
    return output;
}

}  // namespace

// --- the single vector quoted in the specification text ---------------------

OBDUCK_TEST(the_committed_framing_vector_reproduces_exactly) {
    const JsonValue vector = load_vector("usb_framing_v1.json").at("vector");
    const std::vector<uint8_t> header_bytes = hex_bytes(vector.at("header_hex"));
    const std::vector<uint8_t> expected_record = hex_bytes(vector.at("decoded_record_hex"));
    const std::vector<uint8_t> expected_wire = hex_bytes(vector.at("cobs_wire_record_hex"));

    const uint16_t crc = crc16_ccitt_false(header_bytes.data(), header_bytes.size());
    OBDUCK_CHECK_EQ(static_cast<unsigned>(crc), 0x7e01u);

    UsbHeader header;
    header.message_type = static_cast<uint16_t>(obduck::usb_protocol::MessageType::HELLO);
    header.flags = obduck::usb_protocol::FLAG_REQUEST;
    header.request_id = 1;
    header.payload_length = 0;

    const std::vector<uint8_t> wire = build_wire_record(header, {});
    OBDUCK_CHECK_EQ(hex_text(wire), hex_text(expected_wire));

    RecordReceiver receiver;
    const auto fed = feed_stream(receiver, wire);
    OBDUCK_CHECK_EQ(fed.records.size(), static_cast<std::size_t>(1));
    OBDUCK_CHECK_EQ(hex_text(fed.records.at(0)), hex_text(expected_record));
}

// --- the positive corpus ----------------------------------------------------

OBDUCK_TEST(every_framing_case_encodes_to_its_committed_wire_bytes) {
    const JsonValue file = load_vector("usb_framing_cases_v1.json");
    const JsonValue cases = file.at("cases");
    OBDUCK_CHECK(cases.size() > 0);

    for (std::size_t index = 0; index < cases.size(); ++index) {
        const JsonValue& entry = cases.at(index);
        const std::string name = entry.at("name").as_string();
        const JsonValue& expected_header = entry.at("header");
        const std::vector<uint8_t> payload = hex_bytes(entry.at("payload_hex"));

        UsbHeader header;
        header.message_type =
            static_cast<uint16_t>(expected_header.at("message_type").as_uint64());
        header.flags = static_cast<uint16_t>(expected_header.at("flags").as_uint64());
        header.request_id = static_cast<uint32_t>(expected_header.at("request_id").as_uint64());
        header.major = static_cast<uint8_t>(expected_header.at("major").as_uint64());
        header.minor = static_cast<uint8_t>(expected_header.at("minor").as_uint64());
        header.payload_length = static_cast<uint32_t>(payload.size());

        const std::vector<uint8_t> wire = build_wire_record(header, payload);
        OBDUCK_CHECK_EQ(name + ": " + hex_text(wire),
                        name + ": " + entry.at("cobs_wire_record_hex").as_string());
    }
}

OBDUCK_TEST(every_framing_case_decodes_back_to_its_header_and_payload) {
    const JsonValue cases = load_vector("usb_framing_cases_v1.json").at("cases");

    for (std::size_t index = 0; index < cases.size(); ++index) {
        const JsonValue& entry = cases.at(index);
        const std::string name = entry.at("name").as_string();
        const std::vector<uint8_t> wire = hex_bytes(entry.at("cobs_wire_record_hex"));
        const std::vector<uint8_t> payload = hex_bytes(entry.at("payload_hex"));

        RecordReceiver receiver;
        const auto fed = feed_stream(receiver, wire);
        // The counts carry the case's name, so a failure says which case.
        OBDUCK_CHECK_EQ(name + " records: " + std::to_string(fed.records.size()),
                        name + " records: 1");
        OBDUCK_CHECK_EQ(name + " outcomes: " + std::to_string(fed.outcomes.size()),
                        name + " outcomes: 1");

        const ValidationResult& validation = fed.outcomes.at(0).validation;
        OBDUCK_CHECK_EQ(std::string(name) + ":" + error_name(validation.error),
                        std::string(name) + ":none");
        OBDUCK_CHECK_EQ(hex_text(fed.records.at(0)), entry.at("decoded_record_hex").as_string());
        OBDUCK_CHECK_EQ(validation.payload_length, payload.size());

        const JsonValue& expected_header = entry.at("header");
        OBDUCK_CHECK_EQ(static_cast<uint64_t>(validation.header.message_type),
                        expected_header.at("message_type").as_uint64());
        OBDUCK_CHECK_EQ(static_cast<uint64_t>(validation.header.flags),
                        expected_header.at("flags").as_uint64());
        OBDUCK_CHECK_EQ(static_cast<uint64_t>(validation.header.request_id),
                        expected_header.at("request_id").as_uint64());
        OBDUCK_CHECK_EQ(static_cast<uint64_t>(validation.header.payload_length),
                        static_cast<uint64_t>(payload.size()));

        std::vector<uint8_t> decoded_payload(
            validation.payload, validation.payload + validation.payload_length);
        OBDUCK_CHECK_EQ(hex_text(decoded_payload), entry.at("payload_hex").as_string());
    }
}

OBDUCK_TEST(the_largest_legal_record_is_exactly_the_frozen_limits) {
    const JsonValue cases = load_vector("usb_framing_cases_v1.json").at("cases");
    bool found = false;
    for (std::size_t index = 0; index < cases.size(); ++index) {
        const JsonValue& entry = cases.at(index);
        if (entry.at("name").as_string() != "max_payload_2048_no_zeros") {
            continue;
        }
        found = true;
        const std::vector<uint8_t> decoded = hex_bytes(entry.at("decoded_record_hex"));
        const std::vector<uint8_t> wire = hex_bytes(entry.at("cobs_wire_record_hex"));
        OBDUCK_CHECK_EQ(decoded.size(), MAX_DECODED_RECORD_SIZE);
        OBDUCK_CHECK_EQ(wire.size(), MAX_WIRE_RECORD_SIZE);
        OBDUCK_CHECK_EQ(wire.size() - 1, MAX_COBS_RECORD_SIZE);
    }
    OBDUCK_CHECK(found);
}

// --- the failure corpus -----------------------------------------------------

OBDUCK_TEST(every_failure_case_is_discarded_for_the_specified_reason) {
    const JsonValue file = load_vector("usb_framing_failures_v1.json");
    const JsonValue cases = file.at("cases");
    OBDUCK_CHECK(cases.size() > 0);

    for (std::size_t index = 0; index < cases.size(); ++index) {
        const JsonValue& entry = cases.at(index);
        const std::string name = entry.at("name").as_string();
        const JsonValue& expect = entry.at("expect");

        if (entry.has("validate_only") && entry.at("validate_only").as_boolean()) {
            const std::vector<uint8_t> record = hex_bytes(entry.at("decoded_record_hex"));
            const ValidationResult validation =
                validate_record(record.data(), record.size());
            OBDUCK_CHECK_EQ(name + ":" + error_name(validation.error),
                            name + ":" + expect.at("error").as_string());
            continue;
        }

        RecordReceiver receiver;
        const std::vector<uint8_t> stream = hex_bytes(entry.at("wire_stream_hex"));
        const auto fed = feed_stream(receiver, stream);

        OBDUCK_CHECK_EQ(name + " produced no record",
                        name + (fed.records.empty() ? " produced no record"
                                                    : " produced a record"));
        OBDUCK_CHECK_EQ(fed.outcomes.size(), static_cast<std::size_t>(1));

        const auto& outcome = fed.outcomes.at(0);
        OBDUCK_CHECK_EQ(name + ":" + reason_name(outcome.reason),
                        name + ":" + expect.at("reason").as_string());
        if (expect.has("error")) {
            OBDUCK_CHECK_EQ(name + ":" + error_name(outcome.validation.error),
                            name + ":" + expect.at("error").as_string());
        }
        const bool expected_reply = expect.at("version_reply_allowed").as_boolean();
        OBDUCK_CHECK_EQ(name + (outcome.validation.version_reply_allowed ? ":reply" : ":none"),
                        name + (expected_reply ? ":reply" : ":none"));
    }
}

OBDUCK_TEST(a_receiver_resynchronises_at_the_next_delimiter_after_garbage) {
    const JsonValue resync = load_vector("usb_framing_failures_v1.json").at("resync");
    const std::vector<uint8_t> stream = hex_bytes(resync.at("wire_stream_hex"));

    RecordReceiver receiver;
    const auto fed = feed_stream(receiver, stream);

    OBDUCK_CHECK_EQ(fed.records.size(),
                    static_cast<std::size_t>(resync.at("expect").at("records").as_uint64()));
    OBDUCK_CHECK_EQ(hex_text(fed.records.at(0)),
                    resync.at("expect").at("final_record_hex").as_string());
    OBDUCK_CHECK(receiver.high_water() <= MAX_COBS_RECORD_SIZE);
}

// --- the ordering of the checks is itself the specification ------------------

OBDUCK_TEST(validation_reports_the_earliest_failing_check_not_the_last) {
    // Bad magic AND bad flags AND a bad CRC in one record. Magic is checked second, so
    // that is what must be reported: a receiver that reports the CRC here would tell an
    // operator to suspect a cable when the peer is speaking another protocol entirely.
    std::vector<uint8_t> record(MIN_DECODED_RECORD_SIZE, 0);
    record[0] = 'X';
    record[1] = 'D';
    record[2] = 1;
    // flags stay zero, which is invalid, and the CRC bytes stay zero, which is wrong.
    const ValidationResult validation = validate_record(record.data(), record.size());
    OBDUCK_CHECK_EQ(std::string(error_name(validation.error)), std::string("bad_magic"));
}

OBDUCK_TEST(unsupported_major_outranks_a_later_flag_failure) {
    std::vector<uint8_t> record(MIN_DECODED_RECORD_SIZE, 0);
    record[0] = 0x4f;
    record[1] = 0x44;
    record[2] = 9;   // unsupported major
    // flags zero -> also a flags failure, which is checked after the major.
    const ValidationResult validation = validate_record(record.data(), record.size());
    OBDUCK_CHECK_EQ(std::string(error_name(validation.error)),
                    std::string("unsupported_major"));
    OBDUCK_CHECK(!validation.version_reply_allowed);
}

OBDUCK_TEST(a_record_one_byte_short_of_the_header_is_too_short_not_bad_magic) {
    std::vector<uint8_t> record(MIN_DECODED_RECORD_SIZE - 1, 0xff);
    const ValidationResult validation = validate_record(record.data(), record.size());
    OBDUCK_CHECK_EQ(std::string(error_name(validation.error)), std::string("too_short"));
    OBDUCK_CHECK(!validation.header_parsed);
}

// --- COBS and CRC properties -------------------------------------------------

OBDUCK_TEST(cobs_round_trips_every_length_up_to_the_record_limit) {
    // Steps through the 254-byte run boundary in both directions, which is where an
    // off-by-one lives and where nothing else would find it.
    const std::size_t interesting[] = {0,   1,   2,   253, 254, 255, 256, 507,
                                       508, 509, 510, 1024, 2065, 2066};
    for (const std::size_t length : interesting) {
        std::vector<uint8_t> input(length, 0);
        for (std::size_t index = 0; index < length; ++index) {
            input[index] = static_cast<uint8_t>((index % 7 == 3) ? 0 : (index % 255) + 1);
        }
        std::vector<uint8_t> encoded(MAX_COBS_RECORD_SIZE + 8, 0);
        const std::size_t encoded_length =
            cobs_encode(input.empty() ? nullptr : input.data(), input.size(), encoded.data(),
                        encoded.size());
        OBDUCK_CHECK(encoded_length > 0);
        OBDUCK_CHECK(encoded_length <= MAX_COBS_RECORD_SIZE);

        for (std::size_t index = 0; index < encoded_length; ++index) {
            OBDUCK_CHECK(encoded[index] != 0);  // no zero may survive into the wire form
        }

        std::vector<uint8_t> decoded(MAX_DECODED_RECORD_SIZE, 0);
        std::size_t decoded_length = 0;
        OBDUCK_CHECK(cobs_decode(encoded.data(), encoded_length, decoded.data(), decoded.size(),
                                 decoded_length));
        OBDUCK_CHECK_EQ(decoded_length, length);
        for (std::size_t index = 0; index < length; ++index) {
            OBDUCK_CHECK_EQ(static_cast<int>(decoded[index]), static_cast<int>(input[index]));
        }
    }
}

OBDUCK_TEST(cobs_decode_refuses_to_write_past_a_fixed_buffer) {
    // 2075 encoded bytes is the largest legal COBS form and decodes to at most 2066, so a
    // buffer sized from the frozen limit cannot be overrun by a legal record. This checks
    // the defensive path anyway, because "cannot happen" is not a bounds check.
    std::vector<uint8_t> encoded(300, 0x01);
    encoded[0] = 0xff;
    std::vector<uint8_t> small(4, 0);
    std::size_t decoded_length = 0;
    OBDUCK_CHECK(!cobs_decode(encoded.data(), encoded.size(), small.data(), small.size(),
                              decoded_length));
    OBDUCK_CHECK_EQ(decoded_length, static_cast<std::size_t>(0));
}

OBDUCK_TEST(crc_matches_the_known_answer_and_catches_every_single_bit_flip) {
    const JsonValue vector = load_vector("usb_framing_v1.json").at("vector");
    const std::vector<uint8_t> header = hex_bytes(vector.at("header_hex"));
    const uint16_t expected = crc16_ccitt_false(header.data(), header.size());
    OBDUCK_CHECK_EQ(static_cast<unsigned>(expected), 0x7e01u);

    for (std::size_t byte_index = 0; byte_index < header.size(); ++byte_index) {
        for (int bit = 0; bit < 8; ++bit) {
            std::vector<uint8_t> corrupt = header;
            corrupt[byte_index] = static_cast<uint8_t>(corrupt[byte_index] ^ (1u << bit));
            OBDUCK_CHECK(crc16_ccitt_false(corrupt.data(), corrupt.size()) != expected);
        }
    }
}

// --- transmit-side refusals --------------------------------------------------

OBDUCK_TEST(encode_refuses_an_oversized_payload_rather_than_truncating_it) {
    UsbHeader header;
    header.message_type = 0x0011;
    header.flags = obduck::usb_protocol::FLAG_REQUEST;
    header.request_id = 1;
    header.payload_length = static_cast<uint32_t>(MAX_PAYLOAD_SIZE + 1);

    std::vector<uint8_t> payload(MAX_PAYLOAD_SIZE + 1, 0x41);
    std::vector<uint8_t> output(MAX_WIRE_RECORD_SIZE, 0);
    OBDUCK_CHECK_EQ(encode_record(header, payload.data(), payload.size(), output.data(),
                                  output.size()),
                    static_cast<std::size_t>(0));
}

OBDUCK_TEST(encode_refuses_a_header_whose_declared_length_disagrees_with_the_payload) {
    // A transmitter that quietly corrects its caller hides the bug on the receiving end.
    UsbHeader header;
    header.message_type = 0x0002;
    header.flags = obduck::usb_protocol::FLAG_REQUEST;
    header.request_id = 5;
    header.payload_length = 4;

    const std::vector<uint8_t> payload = {0x01, 0x02};
    std::vector<uint8_t> output(MAX_WIRE_RECORD_SIZE, 0);
    OBDUCK_CHECK_EQ(encode_record(header, payload.data(), payload.size(), output.data(),
                                  output.size()),
                    static_cast<std::size_t>(0));
}

OBDUCK_TEST(a_receiver_never_stores_more_than_the_frozen_encoded_limit) {
    RecordReceiver receiver;
    std::vector<uint8_t> flood(MAX_COBS_RECORD_SIZE * 4, 0x7f);
    const auto fed = feed_stream(receiver, flood);
    OBDUCK_CHECK(fed.records.empty());
    OBDUCK_CHECK(fed.outcomes.empty());  // no delimiter yet, so nothing has been decided
    OBDUCK_CHECK_EQ(receiver.high_water(), MAX_COBS_RECORD_SIZE);

    const auto tail = feed_stream(receiver, {0x00});
    OBDUCK_CHECK_EQ(tail.outcomes.size(), static_cast<std::size_t>(1));
    OBDUCK_CHECK_EQ(std::string(reason_name(tail.outcomes.at(0).reason)),
                    std::string("oversize"));
}
