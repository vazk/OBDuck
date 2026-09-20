// Wire-format test vector class 2 - AEAD over a whole frame, with the NetHeader as
// associated data.
//
// Expected bytes come from schema/testvectors/radio_aead_v1.json, which was generated from
// docs/14-wire-format.md by a separate implementation. Two independent readings of the
// specification agreeing is the point; a round trip through this code alone would not be.

#include "obduck/wire/frame.hpp"

#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/json.hpp"
#include "obduck/vectors/vector_file.hpp"
#include "obduck/wire/nonce.hpp"

#include "obduck_test.hpp"

#include <string>
#include <vector>

using obduck::crypto::AeadKey;
using obduck::crypto::AeadNonce;
using obduck::vectors::hex_from_bytes;
using obduck::vectors::JsonValue;
using obduck::vectors::load_vector;
using obduck::wire::MAX_FRAME_BYTES;
using obduck::wire::MAX_PLAINTEXT_BYTES;
using obduck::wire::MIN_FRAME_BYTES;
using obduck::wire::NET_HEADER_BYTES;
using obduck::wire::NetHeader;
using obduck::wire::open_frame;
using obduck::wire::OpenStatus;
using obduck::wire::protect_frame;
using obduck::wire::PROTOCOL_MAJOR;
using obduck::wire::ProtectStatus;

namespace {

AeadKey key_from_hex(const std::string& text) {
    const std::vector<uint8_t> bytes = obduck::vectors::require_bytes_from_hex(text);
    AeadKey key = {};
    for (std::size_t index = 0; index < key.size() && index < bytes.size(); index = index + 1) {
        key[index] = bytes[index];
    }
    return key;
}

NetHeader header_from_json(const JsonValue& fields) {
    NetHeader header;
    header.magic = fields.at("magic_hex").as_bytes_from_hex()[0];
    header.major = static_cast<uint8_t>(fields.at("major").as_uint64());
    header.minor = static_cast<uint8_t>(fields.at("minor").as_uint64());
    header.dst = fields.at("dst_hex").as_bytes_from_hex()[0];
    header.src = fields.at("src_hex").as_bytes_from_hex()[0];
    header.plane = fields.at("plane_hex").as_bytes_from_hex()[0];
    header.epoch = static_cast<uint16_t>(fields.at("epoch").as_uint64());
    header.counter = static_cast<uint32_t>(fields.at("counter").as_uint64());
    return header;
}

OpenStatus open_status_from_name(const std::string& name) {
    if (name == "OK") {
        return OpenStatus::OK;
    }
    if (name == "TOO_SHORT") {
        return OpenStatus::TOO_SHORT;
    }
    if (name == "NOT_OURS") {
        return OpenStatus::NOT_OURS;
    }
    if (name == "INCOMPATIBLE_MAJOR") {
        return OpenStatus::INCOMPATIBLE_MAJOR;
    }
    if (name == "FRAME_TOO_LARGE") {
        return OpenStatus::FRAME_TOO_LARGE;
    }
    if (name == "OUTPUT_TOO_SMALL") {
        return OpenStatus::OUTPUT_TOO_SMALL;
    }
    if (name == "INVALID_ARGUMENT") {
        return OpenStatus::INVALID_ARGUMENT;
    }
    if (name == "AUTH_FAILED") {
        return OpenStatus::AUTH_FAILED;
    }
    return OpenStatus::INVALID_ARGUMENT;
}

}  // namespace

OBDUCK_TEST(the_frame_size_constants_match_the_frozen_budget) {
    OBDUCK_CHECK_EQ(MAX_FRAME_BYTES, static_cast<std::size_t>(250));
    OBDUCK_CHECK_EQ(NET_HEADER_BYTES, static_cast<std::size_t>(12));
    OBDUCK_CHECK_EQ(MAX_PLAINTEXT_BYTES, static_cast<std::size_t>(222));
    OBDUCK_CHECK_EQ(MIN_FRAME_BYTES, static_cast<std::size_t>(28));

    const JsonValue document = load_vector("radio_aead_v1.json");
    const JsonValue& aead = document.at("aead");
    OBDUCK_CHECK_EQ(aead.at("max_frame_bytes").as_uint64(), static_cast<uint64_t>(250));
    OBDUCK_CHECK_EQ(aead.at("max_plaintext_bytes").as_uint64(), static_cast<uint64_t>(222));
}

OBDUCK_TEST(every_committed_frame_protects_to_exactly_its_recorded_bytes) {
    const JsonValue document = load_vector("radio_aead_v1.json");
    const JsonValue& frames = document.at("frames");
    OBDUCK_CHECK(frames.size() >= 4);

    for (std::size_t index = 0; index < frames.size(); index = index + 1) {
        const JsonValue& frame_case = frames.at(index);

        const AeadKey key = key_from_hex(frame_case.at("key_hex").as_string());
        const NetHeader header = header_from_json(frame_case.at("header"));
        const std::vector<uint8_t> plaintext =
            frame_case.at("plaintext_hex").as_bytes_from_hex();

        // The nonce the frame uses must be the nonce the vector recorded.
        AeadNonce nonce = {};
        obduck::wire::build_nonce(header, nonce);
        OBDUCK_CHECK_EQ(hex_from_bytes(nonce.data(), nonce.size()),
                        frame_case.at("nonce_hex").as_string());

        uint8_t frame[MAX_FRAME_BYTES] = {};
        std::size_t frame_length = 0;
        OBDUCK_CHECK(protect_frame(key, header, plaintext.data(), plaintext.size(), frame,
                                   sizeof(frame), frame_length) == ProtectStatus::OK);

        OBDUCK_CHECK_EQ(frame_length,
                        static_cast<std::size_t>(frame_case.at("frame_length").as_uint64()));
        OBDUCK_CHECK_EQ(hex_from_bytes(frame, frame_length),
                        frame_case.at("frame_hex").as_string());

        // And it opens back to the same header and plaintext.
        NetHeader recovered_header;
        uint8_t recovered[MAX_FRAME_BYTES] = {};
        std::size_t recovered_length = 0;
        OBDUCK_CHECK(open_frame(key, frame, frame_length, recovered_header, recovered,
                                sizeof(recovered), recovered_length) == OpenStatus::OK);
        OBDUCK_CHECK_EQ(recovered_length, plaintext.size());
        OBDUCK_CHECK_EQ(hex_from_bytes(recovered, recovered_length),
                        frame_case.at("plaintext_hex").as_string());
        OBDUCK_CHECK_EQ(static_cast<int>(recovered_header.src), static_cast<int>(header.src));
        OBDUCK_CHECK_EQ(static_cast<int>(recovered_header.dst), static_cast<int>(header.dst));
        OBDUCK_CHECK_EQ(static_cast<int>(recovered_header.plane), static_cast<int>(header.plane));
        OBDUCK_CHECK_EQ(recovered_header.epoch, header.epoch);
        OBDUCK_CHECK_EQ(recovered_header.counter, header.counter);
    }
}

OBDUCK_TEST(every_committed_negative_frame_fails_closed_with_the_recorded_reason) {
    const JsonValue document = load_vector("radio_aead_v1.json");
    const JsonValue& negatives = document.at("negative");
    OBDUCK_CHECK(negatives.size() >= 10);

    for (std::size_t index = 0; index < negatives.size(); index = index + 1) {
        const JsonValue& negative_case = negatives.at(index);

        const AeadKey key = key_from_hex(negative_case.at("key_hex").as_string());
        const std::vector<uint8_t> frame = negative_case.at("frame_hex").as_bytes_from_hex();
        const OpenStatus expected =
            open_status_from_name(negative_case.at("expected").as_string());

        NetHeader header;
        uint8_t plaintext[MAX_FRAME_BYTES] = {};
        // Poison the output so an implementation that writes before authenticating is
        // caught rather than looking like a clean failure.
        for (std::size_t byte = 0; byte < sizeof(plaintext); byte = byte + 1) {
            plaintext[byte] = 0xcc;
        }
        std::size_t plaintext_length = 0;

        const OpenStatus status = open_frame(key, frame.data(), frame.size(), header, plaintext,
                                             sizeof(plaintext), plaintext_length);
        OBDUCK_CHECK(status == expected);
        OBDUCK_CHECK_EQ(plaintext_length, static_cast<std::size_t>(0));

        for (std::size_t byte = 0; byte < sizeof(plaintext); byte = byte + 1) {
            OBDUCK_CHECK_EQ(static_cast<int>(plaintext[byte]), 0xcc);
        }
    }
}

OBDUCK_TEST(the_external_rfc_8439_reference_vector_is_recorded_and_reproduces) {
    // The OBDuck frames above were generated with the same AEAD implementation that
    // produced this reference, so the reference is what stops the whole corpus from being
    // self-consistently wrong.
    const JsonValue document = load_vector("radio_aead_v1.json");
    const JsonValue& reference = document.at("external_reference_vector");

    const AeadKey key = key_from_hex(reference.at("key_hex").as_string());
    const std::vector<uint8_t> nonce_bytes = reference.at("nonce_hex").as_bytes_from_hex();
    const std::vector<uint8_t> aad = reference.at("aad_hex").as_bytes_from_hex();
    const std::vector<uint8_t> plaintext = reference.at("plaintext_hex").as_bytes_from_hex();

    AeadNonce nonce = {};
    for (std::size_t index = 0; index < nonce.size(); index = index + 1) {
        nonce[index] = nonce_bytes[index];
    }

    std::vector<uint8_t> ciphertext(plaintext.size(), 0);
    uint8_t tag[obduck::crypto::AEAD_TAG_BYTES] = {};
    OBDUCK_CHECK(obduck::crypto::aead_seal(key, nonce, aad.data(), aad.size(), plaintext.data(),
                                           plaintext.size(), ciphertext.data(), tag));

    OBDUCK_CHECK_EQ(hex_from_bytes(ciphertext), reference.at("ciphertext_hex").as_string());
    OBDUCK_CHECK_EQ(hex_from_bytes(tag, sizeof(tag)), reference.at("tag_hex").as_string());
}

OBDUCK_TEST(protect_refuses_a_body_larger_than_the_link_can_carry) {
    const AeadKey key = key_from_hex(
        "404142434445464748494a4b4c4d4e4f505152535455565758595a5b5c5d5e5f");
    NetHeader header;
    header.src = 0x01;
    header.plane = static_cast<uint8_t>(obduck::wire::Plane::RT);

    std::vector<uint8_t> oversized(MAX_PLAINTEXT_BYTES + 1, 0x5a);
    uint8_t frame[MAX_FRAME_BYTES + 32] = {};
    std::size_t frame_length = 123;

    OBDUCK_CHECK(protect_frame(key, header, oversized.data(), oversized.size(), frame,
                               sizeof(frame), frame_length) == ProtectStatus::PLAINTEXT_TOO_LARGE);
    OBDUCK_CHECK_EQ(frame_length, static_cast<std::size_t>(0));

    // Exactly at the limit is fine, and produces exactly the link's maximum frame.
    std::vector<uint8_t> largest(MAX_PLAINTEXT_BYTES, 0x5a);
    OBDUCK_CHECK(protect_frame(key, header, largest.data(), largest.size(), frame, sizeof(frame),
                               frame_length) == ProtectStatus::OK);
    OBDUCK_CHECK_EQ(frame_length, MAX_FRAME_BYTES);
}

OBDUCK_TEST(protect_refuses_an_output_buffer_that_cannot_hold_the_frame) {
    const AeadKey key = key_from_hex(
        "404142434445464748494a4b4c4d4e4f505152535455565758595a5b5c5d5e5f");
    NetHeader header;
    header.src = 0x01;
    header.plane = static_cast<uint8_t>(obduck::wire::Plane::CTL);

    const uint8_t body[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    uint8_t frame[NET_HEADER_BYTES + 8 + obduck::crypto::AEAD_TAG_BYTES - 1] = {};
    std::size_t frame_length = 0;

    OBDUCK_CHECK(protect_frame(key, header, body, sizeof(body), frame, sizeof(frame),
                               frame_length) == ProtectStatus::OUTPUT_TOO_SMALL);
    OBDUCK_CHECK_EQ(frame_length, static_cast<std::size_t>(0));

    OBDUCK_CHECK(protect_frame(key, header, body, sizeof(body), nullptr, 1024, frame_length) ==
                 ProtectStatus::INVALID_ARGUMENT);
    OBDUCK_CHECK(protect_frame(key, header, nullptr, 8, frame, sizeof(frame), frame_length) ==
                 ProtectStatus::INVALID_ARGUMENT);
}

OBDUCK_TEST(open_refuses_an_output_buffer_smaller_than_the_body_before_decrypting) {
    const AeadKey key = key_from_hex(
        "404142434445464748494a4b4c4d4e4f505152535455565758595a5b5c5d5e5f");
    NetHeader header;
    header.src = 0x01;
    header.plane = static_cast<uint8_t>(obduck::wire::Plane::RT);
    header.epoch = 1;
    header.counter = 1;

    const uint8_t body[32] = {};
    uint8_t frame[MAX_FRAME_BYTES] = {};
    std::size_t frame_length = 0;
    OBDUCK_CHECK(protect_frame(key, header, body, sizeof(body), frame, sizeof(frame),
                               frame_length) == ProtectStatus::OK);

    NetHeader recovered_header;
    uint8_t small[31] = {};
    std::size_t recovered_length = 0;
    OBDUCK_CHECK(open_frame(key, frame, frame_length, recovered_header, small, sizeof(small),
                            recovered_length) == OpenStatus::OUTPUT_TOO_SMALL);
    OBDUCK_CHECK_EQ(recovered_length, static_cast<std::size_t>(0));
}

OBDUCK_TEST(an_empty_body_frame_round_trips_and_is_the_minimum_length) {
    const AeadKey key = key_from_hex(
        "00112233445566778899aabbccddeeff102132435465768798a9babcbddcedfe");
    NetHeader header;
    header.dst = 0x20;
    header.src = 0x01;
    header.plane = static_cast<uint8_t>(obduck::wire::Plane::CTL);
    header.epoch = 1;
    header.counter = 0;

    uint8_t frame[MAX_FRAME_BYTES] = {};
    std::size_t frame_length = 0;
    OBDUCK_CHECK(protect_frame(key, header, nullptr, 0, frame, sizeof(frame), frame_length) ==
                 ProtectStatus::OK);
    OBDUCK_CHECK_EQ(frame_length, MIN_FRAME_BYTES);

    NetHeader recovered_header;
    std::size_t recovered_length = 7;
    OBDUCK_CHECK(open_frame(key, frame, frame_length, recovered_header, nullptr, 0,
                            recovered_length) == OpenStatus::OK);
    OBDUCK_CHECK_EQ(recovered_length, static_cast<std::size_t>(0));
}

OBDUCK_TEST(every_byte_of_the_header_is_authenticated) {
    // The header is cleartext, so the only thing stopping a relay from rewriting a
    // destination or a plane is that all twelve bytes are associated data. Flip each byte
    // in turn and require a refusal - either at the version gate or at the tag.
    const AeadKey key = key_from_hex(
        "404142434445464748494a4b4c4d4e4f505152535455565758595a5b5c5d5e5f");
    NetHeader header;
    header.dst = 0x20;
    header.src = 0x01;
    header.plane = static_cast<uint8_t>(obduck::wire::Plane::RT);
    header.epoch = 0x1234;
    header.counter = 0x89abcdefu;

    const uint8_t body[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    uint8_t frame[MAX_FRAME_BYTES] = {};
    std::size_t frame_length = 0;
    OBDUCK_CHECK(protect_frame(key, header, body, sizeof(body), frame, sizeof(frame),
                               frame_length) == ProtectStatus::OK);

    for (std::size_t index = 0; index < NET_HEADER_BYTES; index = index + 1) {
        uint8_t tampered[MAX_FRAME_BYTES] = {};
        for (std::size_t byte = 0; byte < frame_length; byte = byte + 1) {
            tampered[byte] = frame[byte];
        }
        tampered[index] = static_cast<uint8_t>(tampered[index] ^ 0x01);

        NetHeader recovered_header;
        uint8_t plaintext[MAX_FRAME_BYTES] = {};
        std::size_t plaintext_length = 0;
        const OpenStatus status = open_frame(key, tampered, frame_length, recovered_header,
                                             plaintext, sizeof(plaintext), plaintext_length);
        OBDUCK_CHECK(status != OpenStatus::OK);
        OBDUCK_CHECK_EQ(plaintext_length, static_cast<std::size_t>(0));
    }

    // And every byte of the body and tag.
    for (std::size_t index = NET_HEADER_BYTES; index < frame_length; index = index + 1) {
        uint8_t tampered[MAX_FRAME_BYTES] = {};
        for (std::size_t byte = 0; byte < frame_length; byte = byte + 1) {
            tampered[byte] = frame[byte];
        }
        tampered[index] = static_cast<uint8_t>(tampered[index] ^ 0x80);

        NetHeader recovered_header;
        uint8_t plaintext[MAX_FRAME_BYTES] = {};
        std::size_t plaintext_length = 0;
        OBDUCK_CHECK(open_frame(key, tampered, frame_length, recovered_header, plaintext,
                                sizeof(plaintext), plaintext_length) == OpenStatus::AUTH_FAILED);
        OBDUCK_CHECK_EQ(plaintext_length, static_cast<std::size_t>(0));
    }
}

OBDUCK_TEST(two_frames_that_differ_only_in_counter_produce_different_ciphertext) {
    // The nonce comes from the header, so a repeated counter would repeat the keystream.
    // This is the failure the epoch rules exist to make impossible.
    const AeadKey key = key_from_hex(
        "404142434445464748494a4b4c4d4e4f505152535455565758595a5b5c5d5e5f");
    const uint8_t body[16] = {};

    NetHeader first;
    first.src = 0x01;
    first.plane = static_cast<uint8_t>(obduck::wire::Plane::RT);
    first.epoch = 1;
    first.counter = 0;

    NetHeader second = first;
    second.counter = 1;

    uint8_t frame_a[MAX_FRAME_BYTES] = {};
    uint8_t frame_b[MAX_FRAME_BYTES] = {};
    std::size_t length_a = 0;
    std::size_t length_b = 0;
    OBDUCK_CHECK(protect_frame(key, first, body, sizeof(body), frame_a, sizeof(frame_a),
                               length_a) == ProtectStatus::OK);
    OBDUCK_CHECK(protect_frame(key, second, body, sizeof(body), frame_b, sizeof(frame_b),
                               length_b) == ProtectStatus::OK);

    OBDUCK_CHECK_EQ(length_a, length_b);
    OBDUCK_CHECK(hex_from_bytes(frame_a + NET_HEADER_BYTES, sizeof(body)) !=
                 hex_from_bytes(frame_b + NET_HEADER_BYTES, sizeof(body)));
}

OBDUCK_TEST(a_frame_from_a_higher_minor_opens_and_delivers_its_body) {
    // D-053, end to end rather than at the version gate alone. A sender on a later minor of
    // major 1 is a sender this receiver must still hear: the whole reason for having two
    // version numbers is that one of them can move without a flag day.
    //
    // The minor byte is inside the AAD, so this also proves the frame still authenticates
    // with a minor the receiver has never seen - a receiver that "normalised" the header
    // before authenticating would fail the tag here instead.
    const AeadKey key = key_from_hex(
        "404142434445464748494a4b4c4d4e4f505152535455565758595a5b5c5d5e5f");
    const uint8_t body[8] = {0xde, 0xad, 0xbe, 0xef, 0x01, 0x02, 0x03, 0x04};

    for (int minor = 0; minor <= 0xFF; minor = minor + 1) {
        NetHeader header;
        header.minor = static_cast<uint8_t>(minor);
        header.src = 0x01;
        header.plane = static_cast<uint8_t>(obduck::wire::Plane::RT);
        header.epoch = 3;
        header.counter = static_cast<uint32_t>(minor);

        uint8_t frame[MAX_FRAME_BYTES] = {};
        std::size_t frame_length = 0;
        OBDUCK_CHECK(protect_frame(key, header, body, sizeof(body), frame, sizeof(frame),
                                   frame_length) == ProtectStatus::OK);

        NetHeader recovered;
        uint8_t plaintext[MAX_FRAME_BYTES] = {};
        std::size_t plaintext_length = 0;
        OBDUCK_CHECK(open_frame(key, frame, frame_length, recovered, plaintext,
                                sizeof(plaintext), plaintext_length) == OpenStatus::OK);
        OBDUCK_CHECK_EQ(static_cast<int>(recovered.minor), minor);
        OBDUCK_CHECK_EQ(plaintext_length, sizeof(body));
        OBDUCK_CHECK_EQ(hex_from_bytes(plaintext, plaintext_length),
                        std::string("deadbeef01020304"));
    }
}

OBDUCK_TEST(a_frame_from_a_differing_major_is_refused_before_any_crypto_runs) {
    // The other half of D-053. The refusal must not depend on the key: a receiver cannot
    // authenticate a frame whose body layout it does not know, so the version gate answers
    // first and open_frame never reaches aead_open().
    const AeadKey key = key_from_hex(
        "404142434445464748494a4b4c4d4e4f505152535455565758595a5b5c5d5e5f");
    const uint8_t body[8] = {};

    NetHeader header;
    header.src = 0x01;
    header.plane = static_cast<uint8_t>(obduck::wire::Plane::RT);
    header.epoch = 3;
    header.counter = 9;

    uint8_t frame[MAX_FRAME_BYTES] = {};
    std::size_t frame_length = 0;
    OBDUCK_CHECK(protect_frame(key, header, body, sizeof(body), frame, sizeof(frame),
                               frame_length) == ProtectStatus::OK);

    // Rewrite the major after the fact, so the tag is valid for the ORIGINAL bytes. An
    // implementation that authenticated first would report AUTH_FAILED and hide the real
    // reason; the specification requires the version report instead.
    frame[1] = static_cast<uint8_t>(PROTOCOL_MAJOR + 1);

    NetHeader recovered;
    uint8_t plaintext[MAX_FRAME_BYTES] = {};
    std::size_t plaintext_length = 0;
    OBDUCK_CHECK(open_frame(key, frame, frame_length, recovered, plaintext, sizeof(plaintext),
                            plaintext_length) == OpenStatus::INCOMPATIBLE_MAJOR);
    OBDUCK_CHECK_EQ(static_cast<int>(recovered.major), static_cast<int>(PROTOCOL_MAJOR + 1));
    OBDUCK_CHECK_EQ(plaintext_length, static_cast<std::size_t>(0));
}
