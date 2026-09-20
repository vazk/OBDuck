#pragma once

// A minimal JSON reader for committed test vectors.
//
// It exists because docs/14-wire-format.md makes the JSON files in schema/testvectors/ part
// of the specification, and a firmware test that copies the expected bytes into C++ is no
// longer testing the committed vector - the two drift and nobody notices. So the host tests
// read the files.
//
// Deliberately small: objects, arrays, strings, numbers, booleans and null, which is the
// whole of what the vector files use. It is not a general-purpose JSON library and must not
// grow into one.
//
// Test-support code, not firmware. It allocates; the RT path must not. See the README.
//
// Accessor failures abort. A missing key or a wrong type means the vector file and the test
// disagree about the specification, which is a repository defect and must be loud rather
// than degrade into a zero.

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace obduck {
namespace vectors {

class JsonValue {
public:
    enum class Kind : uint8_t { NUL, BOOLEAN, NUMBER, STRING, ARRAY, OBJECT };

    JsonValue() = default;

    Kind kind() const {
        return kind_;
    }

    bool is_null() const {
        return kind_ == Kind::NUL;
    }

    // Object access. `at` aborts when the key is absent.
    bool has(const std::string& key) const;
    const JsonValue& at(const std::string& key) const;

    // Array access. `at` aborts when the index is out of range.
    std::size_t size() const;
    const JsonValue& at(std::size_t index) const;

    bool as_boolean() const;
    double as_number() const;
    uint64_t as_uint64() const;
    const std::string& as_string() const;

    // Convenience for the shape the vector files use everywhere: a hex string field.
    std::vector<uint8_t> as_bytes_from_hex() const;

    // Mutators, used only by the parser.
    void set_null();
    void set_boolean(bool value);
    void set_number(double value);
    void set_string(const std::string& value);
    void set_array();
    void set_object();
    void append(const JsonValue& value);
    void insert(const std::string& key, const JsonValue& value);

private:
    Kind kind_ = Kind::NUL;
    bool boolean_value_ = false;
    double number_value_ = 0.0;
    std::string string_value_;
    std::vector<JsonValue> array_value_;
    std::map<std::string, JsonValue> object_value_;
};

// Parses `text`. On failure returns false and fills `error_out` with a message naming the
// byte offset.
bool parse_json(const std::string& text, JsonValue& value_out, std::string& error_out);

}  // namespace vectors
}  // namespace obduck
