// Vector class 13, the ctl fragment framing, run against the firmware codec.
//
// docs/14-wire-format.md makes radio classes firmware formats: this is the endpoint that has
// to pass schema/testvectors/radio_ctl_fragment_v1.json. The file was written by hand from
// docs/14's tables with struct.pack, not by this codec, so agreeing with it is evidence and
// not a round trip through the code under test.

#include "obduck/ctl_transport/fragment.hpp"

#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/json.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "obduck_test.hpp"

#include <cstdio>
#include <string>
#include <vector>

using obduck::ctl_transport::AckRecord;
using obduck::ctl_transport::ACK_RECORD_BYTES;
using obduck::ctl_transport::close_code_name;
using obduck::ctl_transport::CLOSE_CODE_COUNT;
using obduck::ctl_transport::CLOSE_RECORD_BYTES;
using obduck::ctl_transport::encode_ack;
using obduck::ctl_transport::encode_close;
using obduck::ctl_transport::encode_data;
using obduck::ctl_transport::encode_data_close;
using obduck::ctl_transport::encode_nack;
using obduck::ctl_transport::Fragment;
using obduck::ctl_transport::FRAGMENT_HEADER_BYTES;
using obduck::ctl_transport::FRAGMENT_PAYLOAD_BYTES;
using obduck::ctl_transport::frame_kind_name;
using obduck::ctl_transport::FrameKind;
using obduck::ctl_transport::FLAG_ACK;
using obduck::ctl_transport::FLAG_CLOSE;
using obduck::ctl_transport::FLAG_CRITICAL;
using obduck::ctl_transport::FLAG_DATA;
using obduck::ctl_transport::FLAG_NACK;
using obduck::ctl_transport::FLAG_OPEN;
using obduck::ctl_transport::FLAG_RESERVED_MASK;
using obduck::ctl_transport::MAX_FRAGMENT_BYTES;
using obduck::ctl_transport::parse_error_name;
using obduck::ctl_transport::parse_fragment;
using obduck::ctl_transport::ParseError;
using obduck::vectors::hex_from_bytes;
using obduck::vectors::JsonValue;
using obduck::vectors::load_vector;

namespace {

const JsonValue& vector_file() {
    static const JsonValue document = load_vector("radio_ctl_fragment_v1.json");
    return document;
}

uint32_t u32_at(const JsonValue& object, const char* key) {
    return static_cast<uint32_t>(object.at(key).as_uint64());
}

// The bytes this codec writes for a parsed fragment: reserved bits zero, nothing after a
// record. The vector's own bytes differ from these only where it tests that a receiver
// ignores reserved bits or trailing record bytes.
std::vector<uint8_t> canonical_bytes(const std::vector<uint8_t>& raw, const Fragment& fragment) {
    std::vector<uint8_t> bytes = raw;
    bytes[10] = static_cast<uint8_t>(bytes[10] & ~FLAG_RESERVED_MASK);
    std::size_t length = bytes.size();
    switch (fragment.kind) {
        case FrameKind::ACK:
            length = FRAGMENT_HEADER_BYTES + ACK_RECORD_BYTES;
            break;
        case FrameKind::NACK:
            length = FRAGMENT_HEADER_BYTES + 1 + 4u * fragment.nack.count;
            break;
        case FrameKind::CLOSE:
            length = FRAGMENT_HEADER_BYTES + CLOSE_RECORD_BYTES;
            break;
        default:
            break;
    }
    bytes.resize(length);
    return bytes;
}

std::vector<uint8_t> reencode(const Fragment& fragment) {
    std::vector<uint8_t> out(MAX_FRAGMENT_BYTES, 0);
    std::size_t length = 0;
    switch (fragment.kind) {
        case FrameKind::OPEN_DATA:
        case FrameKind::DATA:
            length = encode_data(out.data(), out.size(), fragment.stream_id, fragment.frag_index,
                                 fragment.frag_total, fragment.kind == FrameKind::OPEN_DATA,
                                 fragment.critical, fragment.data, fragment.data_length);
            break;
        case FrameKind::DATA_CLOSE:
            length = encode_data_close(out.data(), out.size(), fragment.stream_id,
                                       fragment.frag_index, fragment.frag_total, fragment.close,
                                       fragment.data, fragment.data_length);
            break;
        case FrameKind::ACK:
            length = encode_ack(out.data(), out.size(), fragment.stream_id, fragment.ack);
            break;
        case FrameKind::NACK:
            length = encode_nack(out.data(), out.size(), fragment.stream_id,
                                 fragment.nack.indices, fragment.nack.count);
            break;
        case FrameKind::CLOSE:
            length = encode_close(out.data(), out.size(), fragment.stream_id, fragment.close);
            break;
    }
    out.resize(length);
    return out;
}

}  // namespace

OBDUCK_TEST(the_vector_is_class_13_and_states_this_codecs_sizes_and_flags) {
    const JsonValue& document = vector_file();
    OBDUCK_CHECK_EQ(document.at("wire_format_class").as_uint64(), static_cast<uint64_t>(13));
    OBDUCK_CHECK_EQ(document.at("fragment_payload_bytes").as_uint64(),
                    static_cast<uint64_t>(FRAGMENT_PAYLOAD_BYTES));
    OBDUCK_CHECK_EQ(document.at("max_plaintext_bytes").as_uint64(),
                    static_cast<uint64_t>(MAX_FRAGMENT_BYTES));
    const JsonValue& flags = document.at("flags");
    OBDUCK_CHECK_EQ(flags.at("OPEN").as_uint64(), static_cast<uint64_t>(FLAG_OPEN));
    OBDUCK_CHECK_EQ(flags.at("DATA").as_uint64(), static_cast<uint64_t>(FLAG_DATA));
    OBDUCK_CHECK_EQ(flags.at("ACK").as_uint64(), static_cast<uint64_t>(FLAG_ACK));
    OBDUCK_CHECK_EQ(flags.at("NACK").as_uint64(), static_cast<uint64_t>(FLAG_NACK));
    OBDUCK_CHECK_EQ(flags.at("CLOSE").as_uint64(), static_cast<uint64_t>(FLAG_CLOSE));
    OBDUCK_CHECK_EQ(flags.at("CRITICAL").as_uint64(), static_cast<uint64_t>(FLAG_CRITICAL));
}

OBDUCK_TEST(the_close_code_registry_matches_the_vector_name_for_name) {
    const JsonValue& codes = vector_file().at("close_codes");
    OBDUCK_CHECK_EQ(codes.size(), static_cast<std::size_t>(CLOSE_CODE_COUNT));
    for (std::size_t i = 0; i < codes.size(); ++i) {
        const uint16_t code = static_cast<uint16_t>(codes.at(i).at("code").as_uint64());
        OBDUCK_CHECK_EQ(static_cast<std::size_t>(code), i);
        const char* name = close_code_name(code);
        OBDUCK_CHECK(name != nullptr);
        OBDUCK_CHECK_EQ(std::string(name == nullptr ? "" : name),
                        codes.at(i).at("name").as_string());
    }
    OBDUCK_CHECK(close_code_name(CLOSE_CODE_COUNT) == nullptr);
}

OBDUCK_TEST(every_valid_frame_parses_to_its_stated_fields_and_reencodes_canonically) {
    const JsonValue& frames = vector_file().at("frames");
    OBDUCK_CHECK(frames.size() > 0);
    for (std::size_t i = 0; i < frames.size(); ++i) {
        const JsonValue& entry = frames.at(i);
        const std::string& name = entry.at("name").as_string();
        const std::vector<uint8_t> raw = entry.at("hex").as_bytes_from_hex();
        const JsonValue& expected = entry.at("expected");

        Fragment fragment;
        ParseError error = ParseError::NONE;
        const bool parsed = parse_fragment(raw.data(), raw.size(), fragment, &error);
        if (!parsed) {
            std::fprintf(stderr, "  case %s refused: %s\n", name.c_str(), parse_error_name(error));
        }
        OBDUCK_CHECK(parsed);
        if (!parsed) {
            continue;
        }
        OBDUCK_CHECK_EQ(static_cast<uint32_t>(fragment.stream_id), u32_at(expected, "stream_id"));
        OBDUCK_CHECK_EQ(fragment.frag_index, u32_at(expected, "frag_index"));
        OBDUCK_CHECK_EQ(fragment.frag_total, u32_at(expected, "frag_total"));
        OBDUCK_CHECK_EQ(static_cast<uint32_t>(fragment.flags), u32_at(expected, "flags"));
        OBDUCK_CHECK_EQ(std::string(frame_kind_name(fragment.kind)),
                        expected.at("kind").as_string());
        if (expected.has("data_hex")) {
            OBDUCK_CHECK_EQ(hex_from_bytes(fragment.data, fragment.data_length),
                            expected.at("data_hex").as_string());
            OBDUCK_CHECK_EQ(fragment.critical, expected.at("critical").as_boolean());
        }
        if (expected.has("close")) {
            OBDUCK_CHECK_EQ(static_cast<uint32_t>(fragment.close.code),
                            u32_at(expected.at("close"), "code"));
            OBDUCK_CHECK_EQ(static_cast<uint32_t>(fragment.close.detail),
                            u32_at(expected.at("close"), "detail"));
        }
        if (expected.has("ack")) {
            OBDUCK_CHECK_EQ(fragment.ack.contiguous, u32_at(expected.at("ack"), "contiguous"));
            OBDUCK_CHECK_EQ(fragment.ack.selective, u32_at(expected.at("ack"), "selective"));
        }
        if (expected.has("nack")) {
            const JsonValue& indices = expected.at("nack");
            OBDUCK_CHECK_EQ(static_cast<std::size_t>(fragment.nack.count), indices.size());
            for (std::size_t k = 0; k < indices.size() && k < fragment.nack.count; ++k) {
                OBDUCK_CHECK_EQ(fragment.nack.indices[k],
                                static_cast<uint32_t>(indices.at(k).as_uint64()));
            }
        }

        const std::vector<uint8_t> again = reencode(fragment);
        if (again != canonical_bytes(raw, fragment)) {
            std::fprintf(stderr, "  case %s re-encoded as %s\n", name.c_str(),
                         hex_from_bytes(again).c_str());
        }
        OBDUCK_CHECK(again == canonical_bytes(raw, fragment));
    }
}

OBDUCK_TEST(every_refusal_is_refused) {
    const JsonValue& refusals = vector_file().at("refusals");
    OBDUCK_CHECK(refusals.size() > 0);
    for (std::size_t i = 0; i < refusals.size(); ++i) {
        const JsonValue& entry = refusals.at(i);
        OBDUCK_CHECK_EQ(entry.at("expected").as_string(), std::string("MALFORMED"));
        const std::vector<uint8_t> raw = entry.at("hex").as_bytes_from_hex();
        Fragment fragment;
        const bool parsed = parse_fragment(raw.data(), raw.size(), fragment);
        if (parsed) {
            std::fprintf(stderr, "  refusal %s was accepted\n",
                         entry.at("name").as_string().c_str());
        }
        OBDUCK_CHECK(!parsed);
    }
}

OBDUCK_TEST(the_encoders_refuse_what_the_parser_refuses) {
    uint8_t out[MAX_FRAGMENT_BYTES] = {};
    uint8_t data[FRAGMENT_PAYLOAD_BYTES] = {};
    // A zero stream ID, CRITICAL without OPEN, OPEN past fragment 0, and DATA|CLOSE before the
    // last fragment.
    OBDUCK_CHECK_EQ(encode_data(out, sizeof(out), 0, 0, 1, true, false, data, 1),
                    static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(encode_data(out, sizeof(out), 7, 0, 1, false, true, data, 1),
                    static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(encode_data(out, sizeof(out), 7, 1, 2, true, false, data, 1),
                    static_cast<std::size_t>(0));
    // D-078: a short fragment only at frag_total - 2, and only 208 to 210 bytes.
    OBDUCK_CHECK_EQ(encode_data(out, sizeof(out), 7, 0, 2, false, false, data, 210),
                    FRAGMENT_HEADER_BYTES + 210);
    OBDUCK_CHECK_EQ(encode_data(out, sizeof(out), 7, 0, 2, false, false, data, 208),
                    FRAGMENT_HEADER_BYTES + 208);
    OBDUCK_CHECK_EQ(encode_data(out, sizeof(out), 7, 0, 2, false, false, data, 207),
                    static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(encode_data(out, sizeof(out), 7, 0, 3, false, false, data, 210),
                    static_cast<std::size_t>(0));
    obduck::ctl_transport::CloseRecord close;
    OBDUCK_CHECK_EQ(encode_data_close(out, sizeof(out), 7, 0, 2, close, data, 1),
                    static_cast<std::size_t>(0));
    // More than 207 bytes after a close record does not fit a frame.
    OBDUCK_CHECK_EQ(encode_data_close(out, sizeof(out), 7, 0, 1, close, data, 208),
                    static_cast<std::size_t>(0));
    // D-079: a DATA|CLOSE carries COMPLETE; a failure is a bare CLOSE.
    obduck::ctl_transport::CloseRecord failure;
    failure.code = static_cast<uint16_t>(obduck::ctl_transport::CloseCode::TIMEOUT);
    OBDUCK_CHECK_EQ(encode_data_close(out, sizeof(out), 7, 0, 1, failure, data, 1),
                    static_cast<std::size_t>(0));
    // An empty NACK, and one of seventeen.
    uint32_t indices[17] = {};
    OBDUCK_CHECK_EQ(encode_nack(out, sizeof(out), 7, indices, 0), static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(encode_nack(out, sizeof(out), 7, indices, 17), static_cast<std::size_t>(0));
    // And a buffer too small for the frame.
    OBDUCK_CHECK_EQ(encode_ack(out, FRAGMENT_HEADER_BYTES + 7, 7, AckRecord()),
                    static_cast<std::size_t>(0));
}
