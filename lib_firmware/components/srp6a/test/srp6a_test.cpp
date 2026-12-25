// The vendored ESP-IDF SRP6a (esp_srp.c) against wire-format vector class 12 (D-096).
//
// The device side of each SRP known answer in schema/testvectors/provisioning_bootstrap_v1.json
// runs through esp_srp's own API, the calls the class-12 bootstrap makes: the salt and
// verifier C computed for itself, then B, then K from the Console's A, then the proofs. The
// vector's b is scripted into esp_fill_random(), so B, K and M2 must match byte for byte. That
// is what pins the Console's TypeScript client, which passes the same vectors, to esp_srp.c.
//
// The external anchor drives esp_srp's own salt-and-verifier path once, with the salt and
// verifier ESP-IDF's test_srp.c publishes, so x and v are checked inside esp_srp.c too.

#include "esp_srp.h"
#include "obduck/srp6a/host_random.h"

#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/json.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "obduck_test.hpp"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

using obduck::vectors::hex_from_bytes;
using obduck::vectors::JsonValue;
using obduck::vectors::load_vector;

namespace {

std::vector<uint8_t> bytes_of(const JsonValue& object, const char* key) {
    return object.at(key).as_bytes_from_hex();
}

std::string hex_of(const char* data, std::size_t length) {
    return hex_from_bytes(reinterpret_cast<const uint8_t*>(data), length);
}

class SrpHandle {
public:
    SrpHandle() : handle_(esp_srp_init(ESP_NG_3072)) {
    }

    ~SrpHandle() {
        esp_srp_free(handle_);
    }

    SrpHandle(const SrpHandle&) = delete;
    SrpHandle& operator=(const SrpHandle&) = delete;

    esp_srp_handle_t* get() const {
        return handle_;
    }

private:
    esp_srp_handle_t* handle_;
};

// One server handshake through esp_srp, compared with the vector case. `m1` is the proof the
// Console sends; `expect_accepted` says whether esp_srp_exchange_proofs() must accept it.
void run_server_case(const JsonValue& srp_case, const std::string& identity, const std::vector<uint8_t>& m1,
                     bool expect_accepted) {
    const std::vector<uint8_t> b = bytes_of(srp_case, "b_hex");
    obduck_srp6a_host_random_script(b.data(), b.size());

    SrpHandle handle;
    OBDUCK_CHECK(handle.get() != nullptr);

    const std::vector<uint8_t> salt = bytes_of(srp_case, "salt_hex");
    const std::vector<uint8_t> verifier = bytes_of(srp_case, "verifier_min_hex");
    OBDUCK_CHECK_EQ(salt.size(), static_cast<std::size_t>(16));
    OBDUCK_CHECK_EQ(esp_srp_set_salt_verifier(handle.get(), reinterpret_cast<const char*>(salt.data()), static_cast<int>(salt.size()),
                                              reinterpret_cast<const char*>(verifier.data()), static_cast<int>(verifier.size())),
                    ESP_OK);

    char* bytes_b = nullptr;
    int length_b = 0;
    OBDUCK_CHECK_EQ(esp_srp_srv_pubkey_from_salt_verifier(handle.get(), &bytes_b, &length_b), ESP_OK);
    OBDUCK_CHECK_EQ(obduck_srp6a_host_random_remaining(), static_cast<std::size_t>(0));
    // esp_srp keeps B at its minimal length; the wire pads it to 384 (class 12 § SRP6a).
    OBDUCK_CHECK_EQ(hex_of(bytes_b, static_cast<std::size_t>(length_b)), srp_case.at("B_min_hex").as_string());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(length_b), srp_case.at("B_min_length").as_uint64());

    std::vector<uint8_t> a = bytes_of(srp_case, "A_hex");
    OBDUCK_CHECK_EQ(a.size(), static_cast<std::size_t>(384));
    char* key = nullptr;
    uint16_t key_length = 0;
    OBDUCK_CHECK_EQ(esp_srp_get_session_key(handle.get(), reinterpret_cast<char*>(a.data()), static_cast<int>(a.size()), &key, &key_length),
                    ESP_OK);
    OBDUCK_CHECK_EQ(hex_of(key, key_length), srp_case.at("K_hex").as_string());

    std::vector<uint8_t> proof = m1;
    std::vector<char> identity_bytes(identity.begin(), identity.end());
    char host_proof[64] = {};
    const esp_err_t verdict = esp_srp_exchange_proofs(handle.get(), identity_bytes.data(), static_cast<uint16_t>(identity_bytes.size()),
                                                      reinterpret_cast<char*>(proof.data()), host_proof);
    if (!expect_accepted) {
        OBDUCK_CHECK_EQ(verdict, ESP_FAIL);
        return;
    }
    OBDUCK_CHECK_EQ(verdict, ESP_OK);
    OBDUCK_CHECK_EQ(hex_of(host_proof, sizeof(host_proof)), srp_case.at("M2_hex").as_string());
}

const JsonValue& srp_section(const JsonValue& document) {
    return document.at("srp");
}

}  // namespace

OBDUCK_TEST(every_srp_case_reproduces_b_k_and_m2_through_esp_srp) {
    const JsonValue document = load_vector("provisioning_bootstrap_v1.json");
    const JsonValue& srp = srp_section(document);
    const std::string identity = srp.at("group").at("identity_ascii").as_string();
    const JsonValue& cases = srp.at("cases");
    OBDUCK_CHECK_EQ(cases.size(), static_cast<std::size_t>(4));
    for (std::size_t index = 0; index < cases.size(); index = index + 1) {
        run_server_case(cases.at(index), identity, bytes_of(cases.at(index), "M1_hex"), true);
    }
}

OBDUCK_TEST(a_proof_from_the_wrong_code_is_refused) {
    const JsonValue document = load_vector("provisioning_bootstrap_v1.json");
    const JsonValue& srp = srp_section(document);
    const JsonValue& wrong = srp.at("wrong_code");
    OBDUCK_CHECK_EQ(wrong.at("against_case").as_string(), std::string("main"));
    run_server_case(srp.at("cases").at(0), srp.at("group").at("identity_ascii").as_string(), bytes_of(wrong, "M1_hex"), false);
}

OBDUCK_TEST(esp_srp_derives_the_verifier_espressif_publishes) {
    const JsonValue document = load_vector("provisioning_bootstrap_v1.json");
    const JsonValue& anchor = srp_section(document).at("external_anchor");
    const std::vector<uint8_t> salt = bytes_of(anchor, "salt_hex");
    const std::vector<uint8_t> b = bytes_of(anchor, "b_hex");
    // esp_srp_srv_pubkey() draws the salt, then b. The salt's first byte is 0x03, so the
    // 1-in-256 short-salt defect (D-096) cannot arise here.
    OBDUCK_CHECK(salt.at(0) != 0);
    std::vector<uint8_t> script = salt;
    script.insert(script.end(), b.begin(), b.end());
    obduck_srp6a_host_random_script(script.data(), script.size());

    SrpHandle handle;
    OBDUCK_CHECK(handle.get() != nullptr);
    const std::string identity = anchor.at("identity_ascii").as_string();
    const std::string password = anchor.at("password_ascii").as_string();
    char* bytes_b = nullptr;
    int length_b = 0;
    char* bytes_salt = nullptr;
    OBDUCK_CHECK_EQ(esp_srp_srv_pubkey(handle.get(), identity.c_str(), static_cast<int>(identity.size()), password.c_str(),
                                       static_cast<int>(password.size()), 16, &bytes_b, &length_b, &bytes_salt),
                    ESP_OK);
    OBDUCK_CHECK_EQ(obduck_srp6a_host_random_remaining(), static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(hex_of(bytes_salt, 16), anchor.at("salt_hex").as_string());
    OBDUCK_CHECK_EQ(hex_of(bytes_b, static_cast<std::size_t>(length_b)), anchor.at("B_min_hex").as_string());
}

OBDUCK_TEST(an_a_that_is_a_multiple_of_n_is_refused_by_esp_srp) {
    const JsonValue document = load_vector("provisioning_bootstrap_v1.json");
    const JsonValue& srp = srp_section(document);
    const JsonValue& main_case = srp.at("cases").at(0);
    const std::vector<uint8_t> b = bytes_of(main_case, "b_hex");
    obduck_srp6a_host_random_script(b.data(), b.size());

    SrpHandle handle;
    OBDUCK_CHECK(handle.get() != nullptr);
    const std::vector<uint8_t> salt = bytes_of(main_case, "salt_hex");
    const std::vector<uint8_t> verifier = bytes_of(main_case, "verifier_min_hex");
    OBDUCK_CHECK_EQ(esp_srp_set_salt_verifier(handle.get(), reinterpret_cast<const char*>(salt.data()), 16,
                                              reinterpret_cast<const char*>(verifier.data()), static_cast<int>(verifier.size())),
                    ESP_OK);
    char* bytes_b = nullptr;
    int length_b = 0;
    OBDUCK_CHECK_EQ(esp_srp_srv_pubkey_from_salt_verifier(handle.get(), &bytes_b, &length_b), ESP_OK);

    // class 12 refuses A outside [1, N - 1] before esp_srp sees it; esp_srp itself still
    // refuses A = N (RFC 5054 2.5.4), which this checks on the vendored copy.
    std::vector<uint8_t> a_equal_to_n = bytes_of(srp.at("group"), "N_hex");
    char* key = nullptr;
    uint16_t key_length = 0;
    OBDUCK_CHECK_EQ(esp_srp_get_session_key(handle.get(), reinterpret_cast<char*>(a_equal_to_n.data()),
                                            static_cast<int>(a_equal_to_n.size()), &key, &key_length),
                    ESP_FAIL);
}
