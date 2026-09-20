// NetHeader layout and the permanently stable bootstrap prefix.
//
// The offsets asserted here are frozen in docs/14-wire-format.md. A test that only
// round-trips a struct through its own serializer would pass with every field in the wrong
// place, so these assertions are against literal byte positions and literal bytes.

#include "obduck/wire/net_header.hpp"

#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/json.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "obduck_test.hpp"

#include <cstring>
#include <string>
#include <vector>

using obduck::vectors::hex_from_bytes;
using obduck::vectors::JsonValue;
using obduck::vectors::load_vector;
using obduck::wire::check_version_prefix;
using obduck::wire::HeaderStatus;
using obduck::wire::NET_HEADER_BYTES;
using obduck::wire::NET_MAGIC;
using obduck::wire::NetHeader;
using obduck::wire::parse_net_header;
using obduck::wire::Plane;
using obduck::wire::PROTOCOL_MAJOR;
using obduck::wire::PROTOCOL_MINOR;
using obduck::wire::serialize_net_header;
using obduck::wire::VersionPrefix;
using obduck::wire::VersionVerdict;

OBDUCK_TEST(the_header_is_twelve_bytes_with_the_frozen_field_offsets) {
    NetHeader header;
    header.magic = NET_MAGIC;
    header.major = PROTOCOL_MAJOR;
    header.minor = PROTOCOL_MINOR;
    header.dst = 0x20;
    header.src = 0x01;
    header.plane = static_cast<uint8_t>(Plane::RT);
    header.epoch = 0x0102;
    header.counter = 0x03040506;

    uint8_t bytes[NET_HEADER_BYTES] = {};
    serialize_net_header(header, bytes);

    OBDUCK_CHECK_EQ(NET_HEADER_BYTES, static_cast<std::size_t>(12));
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[0]), 0xa7);
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[1]), 0x01);
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[2]), 0x00);
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[3]), 0x20);
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[4]), 0x01);
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[5]), 0x01);

    // Little-endian everywhere: no byte swapping on any of the three architectures.
    OBDUCK_CHECK_EQ(hex_from_bytes(bytes, sizeof(bytes)), std::string("a701002001010201060504"
                                                                     "03"));
}

OBDUCK_TEST(a_serialized_header_parses_back_to_the_same_fields) {
    NetHeader original;
    original.dst = 0x00;
    original.src = 0xfe;
    original.plane = static_cast<uint8_t>(Plane::BEACON);
    original.epoch = 0xffff;
    original.counter = 0xffff0000u;

    uint8_t bytes[NET_HEADER_BYTES] = {};
    serialize_net_header(original, bytes);

    NetHeader parsed;
    OBDUCK_CHECK(parse_net_header(bytes, sizeof(bytes), parsed) == HeaderStatus::OK);
    OBDUCK_CHECK_EQ(static_cast<int>(parsed.dst), static_cast<int>(original.dst));
    OBDUCK_CHECK_EQ(static_cast<int>(parsed.src), static_cast<int>(original.src));
    OBDUCK_CHECK_EQ(static_cast<int>(parsed.plane), static_cast<int>(original.plane));
    OBDUCK_CHECK_EQ(parsed.epoch, original.epoch);
    OBDUCK_CHECK_EQ(parsed.counter, original.counter);
}

OBDUCK_TEST(the_version_prefix_check_reads_three_bytes_and_no_more) {
    // The buffer is exactly three bytes long, so any read past the prefix would run off the
    // end. Under a sanitiser build that is a hard failure, which is the point: a receiver
    // must be able to decide compatibility from three bytes alone.
    const uint8_t only_three[3] = {NET_MAGIC, PROTOCOL_MAJOR, PROTOCOL_MINOR};

    VersionPrefix prefix;
    OBDUCK_CHECK(check_version_prefix(only_three, sizeof(only_three), prefix) ==
                 VersionVerdict::OK);
    OBDUCK_CHECK_EQ(static_cast<int>(prefix.magic), static_cast<int>(NET_MAGIC));
    OBDUCK_CHECK_EQ(static_cast<int>(prefix.major), static_cast<int>(PROTOCOL_MAJOR));
    OBDUCK_CHECK_EQ(static_cast<int>(prefix.minor), static_cast<int>(PROTOCOL_MINOR));
}

OBDUCK_TEST(a_wrong_magic_is_not_ours_and_is_dropped_silently) {
    const uint8_t foreign[3] = {0x00, PROTOCOL_MAJOR, PROTOCOL_MINOR};
    VersionPrefix prefix;
    OBDUCK_CHECK(check_version_prefix(foreign, sizeof(foreign), prefix) ==
                 VersionVerdict::NOT_OURS);

    // The magic is still reported, so a diagnostic can say what arrived, but nothing else
    // about the frame is claimed.
    OBDUCK_CHECK_EQ(static_cast<int>(prefix.magic), 0x00);
}

OBDUCK_TEST(a_differing_major_is_refused_without_parsing_anything_further) {
    // An earlier draft negotiated the major at join, which is circular: the join exchange's
    // format may be exactly what differs. So the refusal must happen on three bytes, and
    // this test proves the rest of the buffer is never consulted by giving it only three.
    const uint8_t newer[3] = {NET_MAGIC, static_cast<uint8_t>(PROTOCOL_MAJOR + 1), 0x07};

    VersionPrefix prefix;
    OBDUCK_CHECK(check_version_prefix(newer, sizeof(newer), prefix) ==
                 VersionVerdict::INCOMPATIBLE_MAJOR);

    // "Report which versions": both sides' numbers are available to the report.
    OBDUCK_CHECK_EQ(static_cast<int>(prefix.major), static_cast<int>(PROTOCOL_MAJOR + 1));
    OBDUCK_CHECK_EQ(static_cast<int>(prefix.minor), 0x07);
}

OBDUCK_TEST(an_incompatible_major_reaches_the_header_parser_and_stops_there) {
    uint8_t frame[NET_HEADER_BYTES] = {};
    NetHeader header;
    header.major = static_cast<uint8_t>(PROTOCOL_MAJOR + 1);
    header.dst = 0x20;
    header.src = 0x01;
    header.plane = static_cast<uint8_t>(Plane::CTL);
    header.epoch = 0x1234;
    header.counter = 0x89abcdefu;
    serialize_net_header(header, frame);

    NetHeader parsed;
    OBDUCK_CHECK(parse_net_header(frame, sizeof(frame), parsed) ==
                 HeaderStatus::INCOMPATIBLE_MAJOR);

    // The version bytes are reported; nothing from offset 3 onward is, because across
    // majors those offsets have no agreed meaning.
    OBDUCK_CHECK_EQ(static_cast<int>(parsed.major), static_cast<int>(PROTOCOL_MAJOR + 1));
    OBDUCK_CHECK_EQ(static_cast<int>(parsed.dst), 0x00);
    OBDUCK_CHECK_EQ(static_cast<int>(parsed.src), 0x00);
    OBDUCK_CHECK_EQ(static_cast<int>(parsed.plane), 0x00);
    OBDUCK_CHECK_EQ(parsed.epoch, static_cast<uint16_t>(0));
    OBDUCK_CHECK_EQ(parsed.counter, static_cast<uint32_t>(0));
}

OBDUCK_TEST(a_differing_minor_is_compatible) {
    uint8_t frame[NET_HEADER_BYTES] = {};
    NetHeader header;
    header.minor = static_cast<uint8_t>(PROTOCOL_MINOR + 9);
    header.src = 0x01;
    header.plane = static_cast<uint8_t>(Plane::RT);
    serialize_net_header(header, frame);

    NetHeader parsed;
    OBDUCK_CHECK(parse_net_header(frame, sizeof(frame), parsed) == HeaderStatus::OK);
    OBDUCK_CHECK_EQ(static_cast<int>(parsed.minor), static_cast<int>(PROTOCOL_MINOR + 9));
}

OBDUCK_TEST(this_build_speaks_the_major_and_minor_the_decision_log_froze) {
    // D-053. The bootstrap prefix exists so a mismatch is detectable without a handshake,
    // and a prefix whose value is undefined cannot detect anything. Two independent
    // implementations of docs/14-wire-format.md could each pick a different major and then
    // correctly refuse to speak to each other, both behaving exactly as specified.
    OBDUCK_CHECK_EQ(static_cast<int>(NET_MAGIC), 0xA7);
    OBDUCK_CHECK_EQ(static_cast<int>(PROTOCOL_MAJOR), 1);
    OBDUCK_CHECK_EQ(static_cast<int>(PROTOCOL_MINOR), 0);
}

OBDUCK_TEST(every_minor_value_is_accepted_in_either_direction) {
    // D-053: "a receiver that sees a higher minor than it knows accepts the frame and
    // ignores fields it does not understand. A minor difference is never a reason to
    // refuse." Sweeping all 256 values is the executable form of "never": a build that
    // grew a minor ceiling, an equality check, or a "not higher than mine" rule fails here
    // rather than at the first compatible addition someone ships.
    for (int minor = 0; minor <= 0xFF; minor = minor + 1) {
        const uint8_t prefix_bytes[3] = {NET_MAGIC, PROTOCOL_MAJOR, static_cast<uint8_t>(minor)};

        VersionPrefix prefix;
        OBDUCK_CHECK(check_version_prefix(prefix_bytes, sizeof(prefix_bytes), prefix) ==
                     VersionVerdict::OK);
        OBDUCK_CHECK_EQ(static_cast<int>(prefix.minor), minor);

        uint8_t frame[NET_HEADER_BYTES] = {};
        NetHeader header;
        header.minor = static_cast<uint8_t>(minor);
        header.src = 0x01;
        header.plane = static_cast<uint8_t>(Plane::RT);
        serialize_net_header(header, frame);

        NetHeader parsed;
        OBDUCK_CHECK(parse_net_header(frame, sizeof(frame), parsed) == HeaderStatus::OK);

        // The minor is reported, never used as a verdict, and the rest of the header is
        // parsed exactly as it would be for our own minor.
        OBDUCK_CHECK_EQ(static_cast<int>(parsed.minor), minor);
        OBDUCK_CHECK_EQ(static_cast<int>(parsed.src), 0x01);
        OBDUCK_CHECK_EQ(static_cast<int>(parsed.plane), static_cast<int>(Plane::RT));
    }
}

OBDUCK_TEST(no_minor_value_rescues_a_differing_major) {
    // The other half of the rule. A major difference is refused whatever the minor says,
    // because across majors the minor has no agreed meaning either.
    for (int major = 0; major <= 0xFF; major = major + 1) {
        if (major == PROTOCOL_MAJOR) {
            continue;
        }
        for (int minor = 0; minor <= 0xFF; minor = minor + 1) {
            const uint8_t prefix_bytes[3] = {NET_MAGIC, static_cast<uint8_t>(major),
                                             static_cast<uint8_t>(minor)};
            VersionPrefix prefix;
            OBDUCK_CHECK(check_version_prefix(prefix_bytes, sizeof(prefix_bytes), prefix) ==
                         VersionVerdict::INCOMPATIBLE_MAJOR);
        }
    }
}

OBDUCK_TEST(short_and_null_buffers_are_refused_rather_than_read) {
    VersionPrefix prefix;
    OBDUCK_CHECK(check_version_prefix(nullptr, 12, prefix) == VersionVerdict::TOO_SHORT);

    const uint8_t two[2] = {NET_MAGIC, PROTOCOL_MAJOR};
    OBDUCK_CHECK(check_version_prefix(two, 0, prefix) == VersionVerdict::TOO_SHORT);
    OBDUCK_CHECK(check_version_prefix(two, 1, prefix) == VersionVerdict::TOO_SHORT);
    OBDUCK_CHECK(check_version_prefix(two, 2, prefix) == VersionVerdict::TOO_SHORT);

    NetHeader header;
    OBDUCK_CHECK(parse_net_header(nullptr, 12, header) == HeaderStatus::TOO_SHORT);

    // Version-correct but one byte short of a full header: the gate passes and the bounds
    // check then refuses.
    const uint8_t eleven[11] = {NET_MAGIC, PROTOCOL_MAJOR, PROTOCOL_MINOR};
    OBDUCK_CHECK(parse_net_header(eleven, sizeof(eleven), header) == HeaderStatus::TOO_SHORT);
}

OBDUCK_TEST(only_the_three_defined_planes_are_known) {
    OBDUCK_CHECK(obduck::wire::is_known_plane(0x01));
    OBDUCK_CHECK(obduck::wire::is_known_plane(0x02));
    OBDUCK_CHECK(obduck::wire::is_known_plane(0x03));
    OBDUCK_CHECK(!obduck::wire::is_known_plane(0x00));
    OBDUCK_CHECK(!obduck::wire::is_known_plane(0x04));
    OBDUCK_CHECK(!obduck::wire::is_known_plane(0xff));

    // An unknown plane still parses - the header is structurally fine - but a dispatcher
    // cannot interpret the body, so it must refuse rather than guess.
    uint8_t frame[NET_HEADER_BYTES] = {};
    NetHeader header;
    header.plane = 0x7f;
    header.src = 0x01;
    serialize_net_header(header, frame);

    NetHeader parsed;
    OBDUCK_CHECK(parse_net_header(frame, sizeof(frame), parsed) == HeaderStatus::OK);
    OBDUCK_CHECK(!obduck::wire::is_known_plane(parsed.plane));
}

OBDUCK_TEST(every_committed_aead_vector_header_serializes_to_its_recorded_bytes) {
    const JsonValue document = load_vector("radio_aead_v1.json");
    const JsonValue& frames = document.at("frames");

    for (std::size_t index = 0; index < frames.size(); index = index + 1) {
        const JsonValue& frame_case = frames.at(index);
        const JsonValue& fields = frame_case.at("header");

        NetHeader header;
        header.magic = fields.at("magic_hex").as_bytes_from_hex()[0];
        header.major = static_cast<uint8_t>(fields.at("major").as_uint64());
        header.minor = static_cast<uint8_t>(fields.at("minor").as_uint64());
        header.dst = fields.at("dst_hex").as_bytes_from_hex()[0];
        header.src = fields.at("src_hex").as_bytes_from_hex()[0];
        header.plane = fields.at("plane_hex").as_bytes_from_hex()[0];
        header.epoch = static_cast<uint16_t>(fields.at("epoch").as_uint64());
        header.counter = static_cast<uint32_t>(fields.at("counter").as_uint64());

        uint8_t bytes[NET_HEADER_BYTES] = {};
        serialize_net_header(header, bytes);

        OBDUCK_CHECK_EQ(hex_from_bytes(bytes, sizeof(bytes)),
                        frame_case.at("header_hex").as_string());

        // The header bytes are the associated data, byte for byte.
        OBDUCK_CHECK_EQ(frame_case.at("aad_hex").as_string(),
                        frame_case.at("header_hex").as_string());
    }
}
