// The vector reader is the thing every other conformance test trusts, so it is tested
// first, including the cases where it must refuse.

#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/json.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "obduck_test.hpp"

#include <string>
#include <vector>

using obduck::vectors::bytes_from_hex;
using obduck::vectors::hex_from_bytes;
using obduck::vectors::JsonValue;
using obduck::vectors::load_vector;
using obduck::vectors::parse_json;

namespace {

JsonValue parse_or_fail(const std::string& text) {
    JsonValue value;
    std::string error;
    if (!parse_json(text, value, error)) {
        return JsonValue();
    }
    return value;
}

bool parses(const std::string& text) {
    JsonValue value;
    std::string error;
    return parse_json(text, value, error);
}

}  // namespace

OBDUCK_TEST(hex_round_trips_through_bytes_and_back) {
    std::vector<uint8_t> bytes;
    OBDUCK_CHECK(bytes_from_hex("00ff7e01a7", bytes));
    OBDUCK_CHECK_EQ(bytes.size(), static_cast<std::size_t>(5));
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[0]), 0x00);
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[1]), 0xff);
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[4]), 0xa7);
    OBDUCK_CHECK_EQ(hex_from_bytes(bytes), std::string("00ff7e01a7"));
}

OBDUCK_TEST(hex_accepts_an_empty_string_as_zero_bytes) {
    std::vector<uint8_t> bytes;
    OBDUCK_CHECK(bytes_from_hex("", bytes));
    OBDUCK_CHECK(bytes.empty());
}

OBDUCK_TEST(hex_refuses_odd_length_and_non_hex_digits) {
    std::vector<uint8_t> bytes;
    OBDUCK_CHECK(!bytes_from_hex("abc", bytes));
    OBDUCK_CHECK(bytes.empty());
    OBDUCK_CHECK(!bytes_from_hex("zz", bytes));
    OBDUCK_CHECK(bytes.empty());
    OBDUCK_CHECK(!bytes_from_hex("00 11", bytes));
    OBDUCK_CHECK(bytes.empty());
}

OBDUCK_TEST(json_reads_the_shapes_the_vector_files_use) {
    const JsonValue document = parse_or_fail(
        "{\n"
        "  \"spec\": \"example\",\n"
        "  \"count\": 12,\n"
        "  \"enabled\": true,\n"
        "  \"absent\": null,\n"
        "  \"cases\": [ {\"name\": \"a\", \"bytes_hex\": \"a701\"}, {\"name\": \"b\"} ]\n"
        "}");

    OBDUCK_CHECK_EQ(document.at("spec").as_string(), std::string("example"));
    OBDUCK_CHECK_EQ(document.at("count").as_uint64(), static_cast<uint64_t>(12));
    OBDUCK_CHECK(document.at("enabled").as_boolean());
    OBDUCK_CHECK(document.at("absent").is_null());
    OBDUCK_CHECK(document.has("cases"));
    OBDUCK_CHECK(!document.has("missing"));
    OBDUCK_CHECK_EQ(document.at("cases").size(), static_cast<std::size_t>(2));
    OBDUCK_CHECK_EQ(document.at("cases").at(static_cast<std::size_t>(0)).at("name").as_string(),
                    std::string("a"));

    const std::vector<uint8_t> bytes =
        document.at("cases").at(static_cast<std::size_t>(0)).at("bytes_hex").as_bytes_from_hex();
    OBDUCK_CHECK_EQ(bytes.size(), static_cast<std::size_t>(2));
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[0]), 0xa7);
}

OBDUCK_TEST(json_handles_escapes_and_nesting) {
    const JsonValue document = parse_or_fail(
        "{\"text\": \"a\\\"b\\\\c\\nd\\u0041\", \"nested\": {\"deep\": [[1, 2], []]}}");

    OBDUCK_CHECK_EQ(document.at("text").as_string(), std::string("a\"b\\c\ndA"));
    OBDUCK_CHECK_EQ(document.at("nested").at("deep").size(), static_cast<std::size_t>(2));
    OBDUCK_CHECK_EQ(document.at("nested")
                        .at("deep")
                        .at(static_cast<std::size_t>(0))
                        .at(static_cast<std::size_t>(1))
                        .as_uint64(),
                    static_cast<uint64_t>(2));
    OBDUCK_CHECK_EQ(document.at("nested").at("deep").at(static_cast<std::size_t>(1)).size(),
                    static_cast<std::size_t>(0));
}

OBDUCK_TEST(json_refuses_malformed_documents_instead_of_guessing) {
    OBDUCK_CHECK(!parses("{"));
    OBDUCK_CHECK(!parses("{\"a\": }"));
    OBDUCK_CHECK(!parses("{\"a\": 1,}"));
    OBDUCK_CHECK(!parses("[1, 2"));
    OBDUCK_CHECK(!parses("\"unterminated"));
    OBDUCK_CHECK(!parses("{\"a\": 1} trailing"));
    OBDUCK_CHECK(!parses("{\"a\": tru}"));
    OBDUCK_CHECK(!parses(""));
}

OBDUCK_TEST(the_committed_pair_root_vector_is_present_and_readable) {
    // Not a KDF assertion - that is pair_keys_test. This proves the loader resolves
    // schema/testvectors/ and that the file the whole gate depends on actually parses.
    const JsonValue document = load_vector("pair_root_kdf_v1.json");
    OBDUCK_CHECK_EQ(document.at("hash").as_string(), std::string("SHA-256"));
    OBDUCK_CHECK_EQ(document.at("inputs").at("pair_root_hex").as_bytes_from_hex().size(),
                    static_cast<std::size_t>(32));
}
