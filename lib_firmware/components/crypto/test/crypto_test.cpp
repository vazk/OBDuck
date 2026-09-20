// Conformance tests for whichever obduck::crypto backend this build linked.
//
// Every expected value below is a PUBLISHED vector from the defining RFC, not something
// this repository computed. That is deliberate: OBDuck's own vectors in schema/testvectors/
// are generated with these primitives, so if the primitives were only checked against
// ourselves the whole corpus could be self-consistently wrong. The anchors are external.
//
//   SHA-256          FIPS 180-2 worked examples
//   HMAC-SHA256      RFC 4231 sections 4.2, 4.3, 4.4, 4.7, 4.8
//   HKDF-SHA256      RFC 5869 appendix A.1, A.2, A.3
//   ChaCha20-Poly1305 RFC 8439 section 2.8.2
//
// Each was independently reproduced before being pasted here.

#include "obduck/crypto/crypto.hpp"

#include "obduck/vectors/hex.hpp"

#include "obduck_test.hpp"

#include <cstdio>
#include <string>
#include <vector>

using obduck::crypto::AeadKey;
using obduck::crypto::AeadNonce;
using obduck::crypto::Sha256Digest;
using obduck::vectors::hex_from_bytes;
using obduck::vectors::require_bytes_from_hex;

namespace {

std::vector<uint8_t> bytes_of(const std::string& text) {
    return std::vector<uint8_t>(text.begin(), text.end());
}

std::vector<uint8_t> repeated(uint8_t value, std::size_t count) {
    return std::vector<uint8_t>(count, value);
}

std::vector<uint8_t> counting(uint8_t first, std::size_t count) {
    std::vector<uint8_t> bytes;
    bytes.reserve(count);
    for (std::size_t index = 0; index < count; index = index + 1) {
        bytes.push_back(static_cast<uint8_t>(first + index));
    }
    return bytes;
}

std::string sha256_hex(const std::vector<uint8_t>& data) {
    Sha256Digest digest = {};
    obduck::crypto::sha256(data.data(), data.size(), digest);
    return hex_from_bytes(digest.data(), digest.size());
}

std::string hmac_hex(const std::vector<uint8_t>& key, const std::vector<uint8_t>& data) {
    Sha256Digest mac = {};
    obduck::crypto::hmac_sha256(key.data(), key.size(), data.data(), data.size(), mac);
    return hex_from_bytes(mac.data(), mac.size());
}

AeadKey aead_key_from_hex(const std::string& text) {
    const std::vector<uint8_t> bytes = require_bytes_from_hex(text);
    AeadKey key = {};
    for (std::size_t index = 0; index < key.size() && index < bytes.size(); index = index + 1) {
        key[index] = bytes[index];
    }
    return key;
}

AeadNonce aead_nonce_from_hex(const std::string& text) {
    const std::vector<uint8_t> bytes = require_bytes_from_hex(text);
    AeadNonce nonce = {};
    for (std::size_t index = 0; index < nonce.size() && index < bytes.size(); index = index + 1) {
        nonce[index] = bytes[index];
    }
    return nonce;
}

// RFC 8439 section 2.8.2.
const char* const RFC8439_KEY_HEX =
    "808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f";
const char* const RFC8439_NONCE_HEX = "070000004041424344454647";
const char* const RFC8439_AAD_HEX = "50515253c0c1c2c3c4c5c6c7";
const char* const RFC8439_PLAINTEXT =
    "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the "
    "future, sunscreen would be it.";
const char* const RFC8439_CIPHERTEXT_HEX =
    "d31a8d34648e60db7b86afbc53ef7ec2a4aded51296e08fea9e2b5a736ee62d6"
    "3dbea45e8ca9671282fafb69da92728b1a71de0a9e060b2905d6a5b67ecd3b36"
    "92ddbd7f2d778b8c9803aee328091b58fab324e4fad675945585808b4831d7bc"
    "3ff4def08e4b7a9de576d26586cec64b6116";
const char* const RFC8439_TAG_HEX = "1ae10b594f09e26a7e902ecbd0600691";

}  // namespace

OBDUCK_TEST(the_linked_backend_names_itself) {
    const std::string name = obduck::crypto::backend_name();
    std::printf("        crypto backend: %s\n", name.c_str());
    OBDUCK_CHECK(!name.empty());
}

OBDUCK_TEST(sha256_matches_the_fips_180_2_examples) {
    OBDUCK_CHECK_EQ(sha256_hex(bytes_of("")),
                    std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    OBDUCK_CHECK_EQ(sha256_hex(bytes_of("abc")),
                    std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    OBDUCK_CHECK_EQ(
        sha256_hex(bytes_of("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")),
        std::string("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
    OBDUCK_CHECK_EQ(
        sha256_hex(bytes_of("abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmn"
                            "hijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu")),
        std::string("cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1"));
}

OBDUCK_TEST(sha256_is_correct_at_every_padding_and_block_boundary) {
    // 55/56 is where the length field no longer fits in the final block and a second block
    // appears; 63/64/65 and 127/128 are the block boundaries themselves. These are the
    // lengths a hand-written implementation gets wrong, and a wrong SHA-256 would silently
    // corrupt every HKDF salt in the system. Message n is the bytes 0x41, 0x42, ... wrapped
    // at 0xff; digests computed independently.
    struct BoundaryCase {
        std::size_t length;
        const char* digest_hex;
    };

    const BoundaryCase cases[] = {
        {0, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
        {1, "559aead08264d5795d3909718cdd05abd49572e84fe55590eef31a88a08fdffd"},
        {55, "f608f0c52ff064e586284496bbb5a345939f269e19f6251fce2d5e576d08ec14"},
        {56, "b324830cc264efcf07f1e94c8605d7b11d8ec2f4fc71421b91e71c3a42816b39"},
        {57, "da153718e77f1d0305cd798a86c7f4e7b50036f39870fc207427d84f84063b9f"},
        {63, "e698bf9913131208ba8048a6a7ea8aac1629772b409e59b1c1d723d7be3a6498"},
        {64, "0de36b38f492218b329f51c08e011cc69c4c1974761a92a2cdff43cb6b5e8921"},
        {65, "56598f22bbe3b1a3201a151a5ba6a2b4a0db155682937c6a3444740006723c53"},
        {119, "32a376134876685531a7667f1d320704ad001bf206415bd5d037bf11825180c9"},
        {120, "2f191196bbcd8d8d20cb0c227489cd5ad78342cca10f00af1718cb7f2c401f1c"},
        {127, "84b4907894d2eeaace21374001d8f15153aae29ff933683b67fe2cdb2e43c420"},
        {128, "5486aeacf72a8f3a61f17fdd172c3588c2dc3cbea3365e74047f400e350a47ae"}};

    for (const BoundaryCase& boundary_case : cases) {
        OBDUCK_CHECK_EQ(sha256_hex(counting(0x41, boundary_case.length)),
                        std::string(boundary_case.digest_hex));
    }

    OBDUCK_CHECK_EQ(sha256_hex(repeated('a', 64)),
                    std::string("ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb"));
}

OBDUCK_TEST(hmac_sha256_matches_the_rfc_4231_vectors) {
    OBDUCK_CHECK_EQ(hmac_hex(repeated(0x0b, 20), bytes_of("Hi There")),
                    std::string("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"));
    OBDUCK_CHECK_EQ(hmac_hex(bytes_of("Jefe"), bytes_of("what do ya want for nothing?")),
                    std::string("5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"));
    OBDUCK_CHECK_EQ(hmac_hex(repeated(0xaa, 20), repeated(0xdd, 50)),
                    std::string("773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe"));

    // Cases 6 and 7: a 131-byte key, longer than the 64-byte block, so it must be hashed
    // first. Getting this wrong silently weakens every HKDF in the system.
    OBDUCK_CHECK_EQ(
        hmac_hex(repeated(0xaa, 131),
                 bytes_of("Test Using Larger Than Block-Size Key - Hash Key First")),
        std::string("60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54"));
    OBDUCK_CHECK_EQ(
        hmac_hex(repeated(0xaa, 131),
                 bytes_of("This is a test using a larger than block-size key and a larger "
                          "than block-size data. The key needs to be hashed before being "
                          "used by the HMAC algorithm.")),
        std::string("9b09ffa71b942fcb27635fbcd5b0e944bfdc63644f0713938a7f51535c3a35e2"));
}

OBDUCK_TEST(hkdf_matches_the_rfc_5869_appendix_a_vectors) {
    // A.1 - basic.
    const std::vector<uint8_t> ikm1 = repeated(0x0b, 22);
    const std::vector<uint8_t> salt1 = require_bytes_from_hex("000102030405060708090a0b0c");
    const std::vector<uint8_t> info1 = require_bytes_from_hex("f0f1f2f3f4f5f6f7f8f9");

    Sha256Digest prk1 = {};
    obduck::crypto::hkdf_extract(salt1.data(), salt1.size(), ikm1.data(), ikm1.size(), prk1);
    OBDUCK_CHECK_EQ(hex_from_bytes(prk1.data(), prk1.size()),
                    std::string("077709362c2e32df0ddc3f0dc47bba6390b6c73bb50f9c3122ec844ad7c2b3e5"));

    std::vector<uint8_t> okm1(42, 0);
    OBDUCK_CHECK(obduck::crypto::hkdf_expand(prk1, info1.data(), info1.size(), okm1.data(),
                                             okm1.size()));
    OBDUCK_CHECK_EQ(
        hex_from_bytes(okm1),
        std::string("3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b8"
                    "87185865"));

    // A.2 - long inputs and an 82-byte output, so HKDF-Expand runs three HMAC rounds.
    const std::vector<uint8_t> ikm2 = counting(0x00, 80);
    const std::vector<uint8_t> salt2 = counting(0x60, 80);
    const std::vector<uint8_t> info2 = counting(0xb0, 80);

    Sha256Digest prk2 = {};
    obduck::crypto::hkdf_extract(salt2.data(), salt2.size(), ikm2.data(), ikm2.size(), prk2);
    OBDUCK_CHECK_EQ(hex_from_bytes(prk2.data(), prk2.size()),
                    std::string("06a6b88c5853361a06104c9ceb35b45cef760014904671014a193f40c15fc244"));

    std::vector<uint8_t> okm2(82, 0);
    OBDUCK_CHECK(obduck::crypto::hkdf_expand(prk2, info2.data(), info2.size(), okm2.data(),
                                             okm2.size()));
    OBDUCK_CHECK_EQ(hex_from_bytes(okm2),
                    std::string("b11e398dc80327a1c8e7f78c596a49344f012eda2d4efad8a050cc4c19afa97c"
                                "59045a99cac7827271cb41c65e590e09da3275600c2f09b8367793a9aca3db71"
                                "cc30c58179ec3e87c14c01d5c1f3434f1d87"));

    // A.3 - zero-length salt and info. Supported, and forbidden by 14-wire-format.md for
    // pair roots, which is a protocol rule the pair_keys component enforces, not a
    // primitive limitation.
    Sha256Digest prk3 = {};
    const std::vector<uint8_t> ikm3 = repeated(0x0b, 22);
    obduck::crypto::hkdf_extract(nullptr, 0, ikm3.data(), ikm3.size(), prk3);
    OBDUCK_CHECK_EQ(hex_from_bytes(prk3.data(), prk3.size()),
                    std::string("19ef24a32c717b167f33a91d6f648bdf96596776afdb6377ac434c1c293ccb04"));

    std::vector<uint8_t> okm3(42, 0);
    OBDUCK_CHECK(obduck::crypto::hkdf_expand(prk3, nullptr, 0, okm3.data(), okm3.size()));
    OBDUCK_CHECK_EQ(
        hex_from_bytes(okm3),
        std::string("8da4e775a563c18f715f802a063c5a31b8a11f5c5ee1879ec3454e5f3c738d2d9d201395faa4"
                    "b61a96c8"));
}

OBDUCK_TEST(hkdf_expand_refuses_a_zero_or_over_long_request_rather_than_emit_a_short_key) {
    Sha256Digest prk = {};
    const std::vector<uint8_t> ikm = repeated(0x0b, 22);
    obduck::crypto::hkdf_extract(nullptr, 0, ikm.data(), ikm.size(), prk);

    std::vector<uint8_t> output(64, 0xcc);
    OBDUCK_CHECK(!obduck::crypto::hkdf_expand(prk, nullptr, 0, output.data(), 0));
    OBDUCK_CHECK(!obduck::crypto::hkdf_expand(prk, nullptr, 0, nullptr, 32));
    OBDUCK_CHECK(!obduck::crypto::hkdf_expand(prk, nullptr, 0, output.data(),
                                              obduck::crypto::HKDF_MAX_OUTPUT_BYTES + 1));
}

OBDUCK_TEST(aead_matches_the_rfc_8439_section_2_8_2_vector) {
    const AeadKey key = aead_key_from_hex(RFC8439_KEY_HEX);
    const AeadNonce nonce = aead_nonce_from_hex(RFC8439_NONCE_HEX);
    const std::vector<uint8_t> aad = require_bytes_from_hex(RFC8439_AAD_HEX);
    const std::vector<uint8_t> plaintext = bytes_of(RFC8439_PLAINTEXT);

    OBDUCK_CHECK_EQ(plaintext.size(), static_cast<std::size_t>(114));

    std::vector<uint8_t> ciphertext(plaintext.size(), 0);
    uint8_t tag[obduck::crypto::AEAD_TAG_BYTES] = {};
    OBDUCK_CHECK(obduck::crypto::aead_seal(key, nonce, aad.data(), aad.size(), plaintext.data(),
                                           plaintext.size(), ciphertext.data(), tag));

    OBDUCK_CHECK_EQ(hex_from_bytes(ciphertext), std::string(RFC8439_CIPHERTEXT_HEX));
    OBDUCK_CHECK_EQ(hex_from_bytes(tag, sizeof(tag)), std::string(RFC8439_TAG_HEX));

    std::vector<uint8_t> recovered(plaintext.size(), 0);
    OBDUCK_CHECK(obduck::crypto::aead_open(key, nonce, aad.data(), aad.size(), ciphertext.data(),
                                           ciphertext.size(), tag, recovered.data()));
    OBDUCK_CHECK(recovered == plaintext);
}

OBDUCK_TEST(aead_open_refuses_a_tampered_tag_ciphertext_aad_nonce_or_key) {
    const AeadKey key = aead_key_from_hex(RFC8439_KEY_HEX);
    const AeadNonce nonce = aead_nonce_from_hex(RFC8439_NONCE_HEX);
    const std::vector<uint8_t> aad = require_bytes_from_hex(RFC8439_AAD_HEX);
    const std::vector<uint8_t> ciphertext = require_bytes_from_hex(RFC8439_CIPHERTEXT_HEX);
    const std::vector<uint8_t> tag = require_bytes_from_hex(RFC8439_TAG_HEX);

    std::vector<uint8_t> recovered(ciphertext.size(), 0xcc);

    {
        std::vector<uint8_t> bad_tag = tag;
        bad_tag[0] = static_cast<uint8_t>(bad_tag[0] ^ 0x01);
        OBDUCK_CHECK(!obduck::crypto::aead_open(key, nonce, aad.data(), aad.size(),
                                                ciphertext.data(), ciphertext.size(),
                                                bad_tag.data(), recovered.data()));
    }
    {
        std::vector<uint8_t> bad_ciphertext = ciphertext;
        bad_ciphertext[7] = static_cast<uint8_t>(bad_ciphertext[7] ^ 0x80);
        OBDUCK_CHECK(!obduck::crypto::aead_open(key, nonce, aad.data(), aad.size(),
                                                bad_ciphertext.data(), bad_ciphertext.size(),
                                                tag.data(), recovered.data()));
    }
    {
        std::vector<uint8_t> bad_aad = aad;
        bad_aad[0] = static_cast<uint8_t>(bad_aad[0] ^ 0x01);
        OBDUCK_CHECK(!obduck::crypto::aead_open(key, nonce, bad_aad.data(), bad_aad.size(),
                                                ciphertext.data(), ciphertext.size(), tag.data(),
                                                recovered.data()));
    }
    {
        AeadNonce bad_nonce = nonce;
        bad_nonce[11] = static_cast<uint8_t>(bad_nonce[11] ^ 0x01);
        OBDUCK_CHECK(!obduck::crypto::aead_open(key, bad_nonce, aad.data(), aad.size(),
                                                ciphertext.data(), ciphertext.size(), tag.data(),
                                                recovered.data()));
    }
    {
        AeadKey bad_key = key;
        bad_key[31] = static_cast<uint8_t>(bad_key[31] ^ 0x01);
        OBDUCK_CHECK(!obduck::crypto::aead_open(bad_key, nonce, aad.data(), aad.size(),
                                                ciphertext.data(), ciphertext.size(), tag.data(),
                                                recovered.data()));
    }

    // Nothing was written to the output buffer by any failing open.
    for (std::size_t index = 0; index < recovered.size(); index = index + 1) {
        OBDUCK_CHECK_EQ(static_cast<int>(recovered[index]), 0xcc);
    }
}

OBDUCK_TEST(a_tag_differing_in_any_single_byte_is_refused_not_just_an_early_one) {
    // Every byte position, not just the first. A comparison that stops at the first
    // difference, or looks at a prefix, still refuses a tag whose leading byte is wrong -
    // which is all the case above tampers. This is the shape of the defect that got past a
    // review once: it only shows up when the difference is late in the tag.
    const AeadKey key = aead_key_from_hex(RFC8439_KEY_HEX);
    const AeadNonce nonce = aead_nonce_from_hex(RFC8439_NONCE_HEX);
    const std::vector<uint8_t> aad = require_bytes_from_hex(RFC8439_AAD_HEX);
    const std::vector<uint8_t> ciphertext = require_bytes_from_hex(RFC8439_CIPHERTEXT_HEX);
    const std::vector<uint8_t> tag = require_bytes_from_hex(RFC8439_TAG_HEX);

    std::vector<uint8_t> recovered(ciphertext.size(), 0xcc);

    for (std::size_t index = 0; index < tag.size(); index = index + 1) {
        std::vector<uint8_t> bad_tag = tag;
        bad_tag[index] = static_cast<uint8_t>(bad_tag[index] ^ 0x80);
        OBDUCK_CHECK(!obduck::crypto::aead_open(key, nonce, aad.data(), aad.size(),
                                                ciphertext.data(), ciphertext.size(),
                                                bad_tag.data(), recovered.data()));
    }

    for (std::size_t index = 0; index < recovered.size(); index = index + 1) {
        OBDUCK_CHECK_EQ(static_cast<int>(recovered[index]), 0xcc);
    }

    // The same property one level down, where the comparison actually lives.
    std::vector<uint8_t> left(32, 0x5a);
    for (std::size_t index = 0; index < left.size(); index = index + 1) {
        std::vector<uint8_t> right = left;
        right[index] = static_cast<uint8_t>(right[index] ^ 0x01);
        OBDUCK_CHECK(!obduck::crypto::constant_time_equal(left.data(), right.data(),
                                                          left.size()));
    }
}

OBDUCK_TEST(aead_handles_an_empty_plaintext_and_an_empty_aad) {
    const AeadKey key = aead_key_from_hex(RFC8439_KEY_HEX);
    const AeadNonce nonce = aead_nonce_from_hex(RFC8439_NONCE_HEX);

    uint8_t tag[obduck::crypto::AEAD_TAG_BYTES] = {};
    OBDUCK_CHECK(obduck::crypto::aead_seal(key, nonce, nullptr, 0, nullptr, 0, nullptr, tag));
    OBDUCK_CHECK(obduck::crypto::aead_open(key, nonce, nullptr, 0, nullptr, 0, tag, nullptr));

    uint8_t other_tag[obduck::crypto::AEAD_TAG_BYTES] = {};
    const uint8_t aad[1] = {0x01};
    OBDUCK_CHECK(obduck::crypto::aead_seal(key, nonce, aad, sizeof(aad), nullptr, 0, nullptr,
                                           other_tag));
    OBDUCK_CHECK(!obduck::crypto::constant_time_equal(tag, other_tag,
                                                      obduck::crypto::AEAD_TAG_BYTES));
}

OBDUCK_TEST(aead_round_trips_at_every_boundary_of_a_64_byte_window) {
    // 64 bytes is one ChaCha20 block, and the mbedtls backend streams a failing open through
    // a scratch window of exactly that size. A backend that chunks has a boundary a
    // single-shot one does not, so the lengths either side of it are checked here rather
    // than left to whichever frame sizes the wire vectors happen to use.
    const AeadKey key = aead_key_from_hex(RFC8439_KEY_HEX);
    const AeadNonce nonce = aead_nonce_from_hex(RFC8439_NONCE_HEX);
    const std::vector<uint8_t> aad = require_bytes_from_hex(RFC8439_AAD_HEX);

    const std::size_t lengths[] = {0, 1, 15, 16, 17, 63, 64, 65, 127, 128, 129, 200};

    for (const std::size_t length : lengths) {
        const std::vector<uint8_t> plaintext = counting(0x30, length);
        std::vector<uint8_t> ciphertext(length, 0);
        uint8_t tag[obduck::crypto::AEAD_TAG_BYTES] = {};

        OBDUCK_CHECK(obduck::crypto::aead_seal(key, nonce, aad.data(), aad.size(),
                                               plaintext.data(), length, ciphertext.data(), tag));

        std::vector<uint8_t> recovered(length, 0xcc);
        OBDUCK_CHECK(obduck::crypto::aead_open(key, nonce, aad.data(), aad.size(),
                                               ciphertext.data(), length, tag, recovered.data()));
        OBDUCK_CHECK(recovered == plaintext);

        // And a failing open at the same length still leaves the buffer untouched.
        std::vector<uint8_t> untouched(length, 0xcc);
        uint8_t bad_tag[obduck::crypto::AEAD_TAG_BYTES] = {};
        for (std::size_t index = 0; index < sizeof(bad_tag); index = index + 1) {
            bad_tag[index] = static_cast<uint8_t>(tag[index] ^ 0x01);
        }
        OBDUCK_CHECK(!obduck::crypto::aead_open(key, nonce, aad.data(), aad.size(),
                                                ciphertext.data(), length, bad_tag,
                                                untouched.data()));
        for (std::size_t index = 0; index < untouched.size(); index = index + 1) {
            OBDUCK_CHECK_EQ(static_cast<int>(untouched[index]), 0xcc);
        }
    }
}

OBDUCK_TEST(aead_seal_may_encrypt_in_place) {
    const AeadKey key = aead_key_from_hex(RFC8439_KEY_HEX);
    const AeadNonce nonce = aead_nonce_from_hex(RFC8439_NONCE_HEX);
    const std::vector<uint8_t> aad = require_bytes_from_hex(RFC8439_AAD_HEX);

    std::vector<uint8_t> buffer = bytes_of(RFC8439_PLAINTEXT);
    uint8_t tag[obduck::crypto::AEAD_TAG_BYTES] = {};
    OBDUCK_CHECK(obduck::crypto::aead_seal(key, nonce, aad.data(), aad.size(), buffer.data(),
                                           buffer.size(), buffer.data(), tag));
    OBDUCK_CHECK_EQ(hex_from_bytes(buffer), std::string(RFC8439_CIPHERTEXT_HEX));
}

OBDUCK_TEST(constant_time_equal_and_secure_zero_behave) {
    const uint8_t left[4] = {1, 2, 3, 4};
    const uint8_t right[4] = {1, 2, 3, 4};
    const uint8_t different[4] = {1, 2, 3, 5};

    OBDUCK_CHECK(obduck::crypto::constant_time_equal(left, right, sizeof(left)));
    OBDUCK_CHECK(!obduck::crypto::constant_time_equal(left, different, sizeof(left)));
    OBDUCK_CHECK(obduck::crypto::constant_time_equal(left, different, 3));
    OBDUCK_CHECK(obduck::crypto::constant_time_equal(left, right, 0));
    OBDUCK_CHECK(!obduck::crypto::constant_time_equal(nullptr, right, sizeof(left)));

    uint8_t secret[8] = {9, 9, 9, 9, 9, 9, 9, 9};
    obduck::crypto::secure_zero(secret, sizeof(secret));
    for (std::size_t index = 0; index < sizeof(secret); index = index + 1) {
        OBDUCK_CHECK_EQ(static_cast<int>(secret[index]), 0);
    }
    obduck::crypto::secure_zero(nullptr, 16);
}
