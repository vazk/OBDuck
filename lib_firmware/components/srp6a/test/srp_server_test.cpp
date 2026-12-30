// OBDuck's SRP6a server wrapper against vector class 12's SRP section (D-096).
//
// srp6a_test.cpp runs the known answers through esp_srp.c's own API. This file runs them
// through what C actually calls, srp6a::SrpServer: the verifier it derives itself, the A range
// check before esp_srp.c, B padded to 384 bytes, and the code rule. The vector's b is scripted
// into esp_fill_random(), so every output must match byte for byte.

#include "obduck/srp6a/srp_server.hpp"

#include "obduck/srp6a/host_random.h"

#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/json.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "obduck_test.hpp"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

using obduck::srp6a::code_from_draw;
using obduck::srp6a::compute_m2;
using obduck::srp6a::compute_verifier;
using obduck::srp6a::GROUP_BYTES;
using obduck::srp6a::ProofResult;
using obduck::srp6a::proof_result_name;
using obduck::srp6a::public_value_in_group;
using obduck::srp6a::SrpServer;
using obduck::srp6a::StartResult;
using obduck::srp6a::start_result_name;
using obduck::vectors::hex_from_bytes;
using obduck::vectors::JsonValue;
using obduck::vectors::load_vector;

namespace {

const JsonValue& srp_section() {
    static const JsonValue document = load_vector("provisioning_bootstrap_v1.json");
    return document.at("srp");
}

std::vector<uint8_t> bytes_of(const JsonValue& object, const char* key) {
    return object.at(key).as_bytes_from_hex();
}

std::vector<uint8_t> left_padded(const std::vector<uint8_t>& value) {
    std::vector<uint8_t> padded(GROUP_BYTES - value.size(), 0);
    padded.insert(padded.end(), value.begin(), value.end());
    return padded;
}

std::string hex_of(const uint8_t* data, std::size_t length) {
    return hex_from_bytes(data, length);
}

}  // namespace

OBDUCK_TEST(the_group_and_identity_are_the_vectors) {
    const JsonValue& group = srp_section().at("group");
    OBDUCK_CHECK_EQ(hex_of(obduck::srp6a::group_prime(), GROUP_BYTES), group.at("N_hex").as_string());
    OBDUCK_CHECK_EQ(group.at("g").as_uint64(), static_cast<uint64_t>(5));
    OBDUCK_CHECK_EQ(std::string(obduck::srp6a::IDENTITY), group.at("identity_ascii").as_string());
    OBDUCK_CHECK_EQ(std::strlen(obduck::srp6a::IDENTITY), obduck::srp6a::IDENTITY_BYTES);
}

OBDUCK_TEST(every_code_draw_case_follows_the_rule) {
    const JsonValue& cases = srp_section().at("code_draw").at("cases");
    OBDUCK_CHECK_EQ(cases.size(), static_cast<std::size_t>(6));
    for (std::size_t index = 0; index < cases.size(); ++index) {
        const JsonValue& entry = cases.at(index);
        const uint32_t draw = static_cast<uint32_t>(entry.at("u32").as_uint64());
        char code[obduck::srp6a::CODE_DIGITS] = {};
        const bool taken = code_from_draw(draw, code);
        if (entry.at("code_ascii").is_null()) {
            OBDUCK_CHECK(!taken);
        } else {
            OBDUCK_CHECK(taken);
            OBDUCK_CHECK_EQ(std::string(code, sizeof(code)), entry.at("code_ascii").as_string());
        }
    }
}

namespace {

const uint32_t SCRIPTED_DRAWS[] = {4294967295u, 4200000000u, 12345678u};
std::size_t scripted_position = 0;

uint32_t scripted_draw() {
    return SCRIPTED_DRAWS[scripted_position++];
}

}  // namespace

OBDUCK_TEST(draw_code_draws_again_while_the_draw_is_at_or_above_the_limit) {
    scripted_position = 0;
    char code[obduck::srp6a::CODE_DIGITS] = {};
    obduck::srp6a::draw_code(scripted_draw, code);
    OBDUCK_CHECK_EQ(scripted_position, static_cast<std::size_t>(3));
    OBDUCK_CHECK_EQ(std::string(code, sizeof(code)), std::string("12345678"));
}

OBDUCK_TEST(the_verifier_c_computes_is_each_cases_and_espressifs_published_one) {
    const JsonValue& srp = srp_section();
    const std::string identity = srp.at("group").at("identity_ascii").as_string();
    const JsonValue& cases = srp.at("cases");
    OBDUCK_CHECK_EQ(cases.size(), static_cast<std::size_t>(4));
    for (std::size_t index = 0; index < cases.size(); ++index) {
        const JsonValue& entry = cases.at(index);
        const std::string code = entry.at("code_ascii").as_string();
        const std::vector<uint8_t> salt = bytes_of(entry, "salt_hex");
        OBDUCK_CHECK_EQ(salt.size(), obduck::srp6a::SALT_BYTES);
        uint8_t verifier[GROUP_BYTES] = {};
        OBDUCK_CHECK(compute_verifier(reinterpret_cast<const uint8_t*>(identity.data()), identity.size(),
                                      reinterpret_cast<const uint8_t*>(code.data()), code.size(), salt.data(),
                                      verifier));
        OBDUCK_CHECK_EQ(hex_of(verifier, GROUP_BYTES),
                        hex_from_bytes(left_padded(bytes_of(entry, "verifier_min_hex"))));
    }

    const JsonValue& anchor = srp.at("external_anchor");
    const std::string anchor_identity = anchor.at("identity_ascii").as_string();
    const std::string password = anchor.at("password_ascii").as_string();
    const std::vector<uint8_t> salt = bytes_of(anchor, "salt_hex");
    uint8_t verifier[GROUP_BYTES] = {};
    OBDUCK_CHECK(compute_verifier(reinterpret_cast<const uint8_t*>(anchor_identity.data()), anchor_identity.size(),
                                  reinterpret_cast<const uint8_t*>(password.data()), password.size(), salt.data(),
                                  verifier));
    OBDUCK_CHECK_EQ(hex_of(verifier, GROUP_BYTES), hex_from_bytes(left_padded(bytes_of(anchor, "verifier_min_hex"))));
}

OBDUCK_TEST(a_public_value_must_be_384_bytes_in_one_to_n_minus_one) {
    std::vector<uint8_t> value(GROUP_BYTES, 0);
    OBDUCK_CHECK(!public_value_in_group(value.data(), value.size()));
    value[GROUP_BYTES - 1] = 1;
    OBDUCK_CHECK(public_value_in_group(value.data(), value.size()));
    OBDUCK_CHECK(!public_value_in_group(value.data(), GROUP_BYTES - 1));
    OBDUCK_CHECK(!public_value_in_group(value.data(), GROUP_BYTES + 1));

    std::vector<uint8_t> n(obduck::srp6a::group_prime(), obduck::srp6a::group_prime() + GROUP_BYTES);
    OBDUCK_CHECK(!public_value_in_group(n.data(), n.size()));
    std::vector<uint8_t> n_minus_one = n;
    n_minus_one[GROUP_BYTES - 1] = static_cast<uint8_t>(n_minus_one[GROUP_BYTES - 1] - 1);
    OBDUCK_CHECK(public_value_in_group(n_minus_one.data(), n_minus_one.size()));
    std::vector<uint8_t> above(GROUP_BYTES, 0xFF);
    OBDUCK_CHECK(!public_value_in_group(above.data(), above.size()));
}

OBDUCK_TEST(every_srp_case_runs_through_the_server_wrapper_byte_for_byte) {
    const JsonValue& cases = srp_section().at("cases");
    for (std::size_t index = 0; index < cases.size(); ++index) {
        const JsonValue& entry = cases.at(index);
        const std::string code = entry.at("code_ascii").as_string();
        const std::vector<uint8_t> salt = bytes_of(entry, "salt_hex");
        const std::vector<uint8_t> b = bytes_of(entry, "b_hex");
        obduck_srp6a_host_random_script(b.data(), b.size());

        SrpServer server;
        OBDUCK_CHECK(server.begin_window(code.data(), salt.data()));
        const std::vector<uint8_t> a = bytes_of(entry, "A_hex");
        uint8_t b_public[GROUP_BYTES] = {};
        const StartResult started = server.start_attempt(a.data(), a.size(), b_public);
        OBDUCK_CHECK_EQ(std::string(start_result_name(started)), std::string("CHALLENGE"));
        OBDUCK_CHECK_EQ(obduck_srp6a_host_random_remaining(), static_cast<std::size_t>(0));
        OBDUCK_CHECK_EQ(hex_of(b_public, GROUP_BYTES), hex_from_bytes(left_padded(bytes_of(entry, "B_min_hex"))));

        const std::vector<uint8_t> m1 = bytes_of(entry, "M1_hex");
        uint8_t m2[obduck::srp6a::PROOF_BYTES] = {};
        uint8_t key[obduck::srp6a::SESSION_KEY_BYTES] = {};
        const ProofResult proved = server.finish_attempt(m1.data(), m2, key);
        OBDUCK_CHECK_EQ(std::string(proof_result_name(proved)), std::string("CONFIRMED"));
        OBDUCK_CHECK_EQ(hex_of(m2, sizeof(m2)), entry.at("M2_hex").as_string());
        OBDUCK_CHECK_EQ(hex_of(key, sizeof(key)), entry.at("K_hex").as_string());
        OBDUCK_CHECK(!server.attempt_open());

        uint8_t expected_m2[obduck::srp6a::PROOF_BYTES] = {};
        OBDUCK_CHECK(compute_m2(a.data(), m1.data(), key, expected_m2));
        OBDUCK_CHECK_EQ(hex_of(expected_m2, sizeof(expected_m2)), entry.at("M2_hex").as_string());
    }
}

OBDUCK_TEST(the_wrong_codes_proof_is_wrong_and_ends_the_attempt) {
    const JsonValue& srp = srp_section();
    const JsonValue& entry = srp.at("cases").at(0);
    const std::vector<uint8_t> b = bytes_of(entry, "b_hex");
    obduck_srp6a_host_random_script(b.data(), b.size());

    SrpServer server;
    const std::string code = entry.at("code_ascii").as_string();
    OBDUCK_CHECK(server.begin_window(code.data(), bytes_of(entry, "salt_hex").data()));
    const std::vector<uint8_t> a = bytes_of(entry, "A_hex");
    uint8_t b_public[GROUP_BYTES] = {};
    OBDUCK_CHECK(server.start_attempt(a.data(), a.size(), b_public) == StartResult::CHALLENGE);
    const std::vector<uint8_t> wrong = bytes_of(srp.at("wrong_code"), "M1_hex");
    uint8_t m2[obduck::srp6a::PROOF_BYTES] = {};
    uint8_t key[obduck::srp6a::SESSION_KEY_BYTES] = {};
    OBDUCK_CHECK(server.finish_attempt(wrong.data(), m2, key) == ProofResult::WRONG_PROOF);
    OBDUCK_CHECK(!server.attempt_open());
    OBDUCK_CHECK(server.finish_attempt(wrong.data(), m2, key) == ProofResult::NO_ATTEMPT);
    // The window survives a failed attempt: the verifier is per window, not per attempt.
    OBDUCK_CHECK(server.has_window());
}

OBDUCK_TEST(an_unusable_a_is_refused_before_esp_srp_draws_b) {
    const JsonValue& srp = srp_section();
    const JsonValue& entry = srp.at("cases").at(0);
    const std::vector<uint8_t> b = bytes_of(entry, "b_hex");
    obduck_srp6a_host_random_script(b.data(), b.size());

    SrpServer server;
    OBDUCK_CHECK(server.begin_window(entry.at("code_ascii").as_string().data(), bytes_of(entry, "salt_hex").data()));
    uint8_t b_public[GROUP_BYTES] = {};
    const std::vector<uint8_t> zero(GROUP_BYTES, 0);
    OBDUCK_CHECK(server.start_attempt(zero.data(), zero.size(), b_public) == StartResult::BAD_PUBLIC_VALUE);
    const std::vector<uint8_t> n = bytes_of(srp.at("group"), "N_hex");
    OBDUCK_CHECK(server.start_attempt(n.data(), n.size(), b_public) == StartResult::BAD_PUBLIC_VALUE);
    const std::vector<uint8_t> a = bytes_of(entry, "A_hex");
    OBDUCK_CHECK(server.start_attempt(a.data(), GROUP_BYTES - 1, b_public) == StartResult::BAD_PUBLIC_VALUE);
    OBDUCK_CHECK_EQ(obduck_srp6a_host_random_remaining(), b.size());
    OBDUCK_CHECK(!server.attempt_open());

    // The scripted b is still there for a usable A.
    OBDUCK_CHECK(server.start_attempt(a.data(), a.size(), b_public) == StartResult::CHALLENGE);
    OBDUCK_CHECK_EQ(obduck_srp6a_host_random_remaining(), static_cast<std::size_t>(0));
}

OBDUCK_TEST(no_attempt_starts_without_a_window_and_wipe_ends_both) {
    SrpServer server;
    uint8_t b_public[GROUP_BYTES] = {};
    const std::vector<uint8_t> a(GROUP_BYTES, 1);
    OBDUCK_CHECK(server.start_attempt(a.data(), a.size(), b_public) == StartResult::NO_WINDOW);

    const JsonValue& entry = srp_section().at("cases").at(0);
    const std::vector<uint8_t> b = bytes_of(entry, "b_hex");
    obduck_srp6a_host_random_script(b.data(), b.size());
    OBDUCK_CHECK(server.begin_window(entry.at("code_ascii").as_string().data(), bytes_of(entry, "salt_hex").data()));
    const std::vector<uint8_t> real_a = bytes_of(entry, "A_hex");
    OBDUCK_CHECK(server.start_attempt(real_a.data(), real_a.size(), b_public) == StartResult::CHALLENGE);
    server.wipe();
    OBDUCK_CHECK(!server.attempt_open());
    OBDUCK_CHECK(!server.has_window());
    const uint8_t* salt = server.salt();
    for (std::size_t index = 0; index < obduck::srp6a::SALT_BYTES; ++index) {
        OBDUCK_CHECK_EQ(salt[index], static_cast<uint8_t>(0));
    }
}
