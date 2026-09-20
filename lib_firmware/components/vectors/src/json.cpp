#include "obduck/vectors/json.hpp"

#include "obduck/vectors/hex.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace obduck {
namespace vectors {
namespace {

[[noreturn]] void json_fatal(const std::string& detail) {
    std::fprintf(stderr, "obduck::vectors: %s\n", detail.c_str());
    std::abort();
}

const char* kind_name(JsonValue::Kind kind) {
    switch (kind) {
        case JsonValue::Kind::NUL:
            return "null";
        case JsonValue::Kind::BOOLEAN:
            return "boolean";
        case JsonValue::Kind::NUMBER:
            return "number";
        case JsonValue::Kind::STRING:
            return "string";
        case JsonValue::Kind::ARRAY:
            return "array";
        case JsonValue::Kind::OBJECT:
            return "object";
    }
    return "unknown";
}

class Parser {
public:
    Parser(const std::string& text) : text_(text) {
    }

    bool parse(JsonValue& value_out, std::string& error_out) {
        skip_whitespace();
        if (!parse_value(value_out, error_out)) {
            return false;
        }
        skip_whitespace();
        if (offset_ != text_.size()) {
            error_out = message("trailing content after the top-level value");
            return false;
        }
        return true;
    }

private:
    std::string message(const char* detail) const {
        char buffer[160] = {};
        std::snprintf(buffer, sizeof(buffer), "JSON at byte %zu: %s", offset_, detail);
        return std::string(buffer);
    }

    bool at_end() const {
        return offset_ >= text_.size();
    }

    char peek() const {
        return text_[offset_];
    }

    void skip_whitespace() {
        while (!at_end()) {
            const char character = peek();
            if (character == ' ' || character == '\t' || character == '\n' || character == '\r') {
                offset_ = offset_ + 1;
            } else {
                return;
            }
        }
    }

    bool expect(char character, std::string& error_out) {
        if (at_end() || peek() != character) {
            char detail[48] = {};
            std::snprintf(detail, sizeof(detail), "expected '%c'", character);
            error_out = message(detail);
            return false;
        }
        offset_ = offset_ + 1;
        return true;
    }

    bool literal(const char* word) {
        const std::size_t length = std::char_traits<char>::length(word);
        if (text_.compare(offset_, length, word) != 0) {
            return false;
        }
        offset_ = offset_ + length;
        return true;
    }

    bool parse_value(JsonValue& value_out, std::string& error_out) {
        if (at_end()) {
            error_out = message("expected a value");
            return false;
        }

        const char character = peek();
        if (character == '{') {
            return parse_object(value_out, error_out);
        }
        if (character == '[') {
            return parse_array(value_out, error_out);
        }
        if (character == '"') {
            std::string text;
            if (!parse_string(text, error_out)) {
                return false;
            }
            value_out.set_string(text);
            return true;
        }
        if (character == 't') {
            if (!literal("true")) {
                error_out = message("expected true");
                return false;
            }
            value_out.set_boolean(true);
            return true;
        }
        if (character == 'f') {
            if (!literal("false")) {
                error_out = message("expected false");
                return false;
            }
            value_out.set_boolean(false);
            return true;
        }
        if (character == 'n') {
            if (!literal("null")) {
                error_out = message("expected null");
                return false;
            }
            value_out.set_null();
            return true;
        }
        return parse_number(value_out, error_out);
    }

    bool parse_object(JsonValue& value_out, std::string& error_out) {
        if (!expect('{', error_out)) {
            return false;
        }
        value_out.set_object();

        skip_whitespace();
        if (!at_end() && peek() == '}') {
            offset_ = offset_ + 1;
            return true;
        }

        while (true) {
            skip_whitespace();
            std::string key;
            if (!parse_string(key, error_out)) {
                return false;
            }
            skip_whitespace();
            if (!expect(':', error_out)) {
                return false;
            }
            skip_whitespace();

            JsonValue member;
            if (!parse_value(member, error_out)) {
                return false;
            }
            value_out.insert(key, member);

            skip_whitespace();
            if (at_end()) {
                error_out = message("unterminated object");
                return false;
            }
            if (peek() == ',') {
                offset_ = offset_ + 1;
                continue;
            }
            return expect('}', error_out);
        }
    }

    bool parse_array(JsonValue& value_out, std::string& error_out) {
        if (!expect('[', error_out)) {
            return false;
        }
        value_out.set_array();

        skip_whitespace();
        if (!at_end() && peek() == ']') {
            offset_ = offset_ + 1;
            return true;
        }

        while (true) {
            skip_whitespace();
            JsonValue element;
            if (!parse_value(element, error_out)) {
                return false;
            }
            value_out.append(element);

            skip_whitespace();
            if (at_end()) {
                error_out = message("unterminated array");
                return false;
            }
            if (peek() == ',') {
                offset_ = offset_ + 1;
                continue;
            }
            return expect(']', error_out);
        }
    }

    bool parse_string(std::string& text_out, std::string& error_out) {
        if (!expect('"', error_out)) {
            return false;
        }
        text_out.clear();

        while (true) {
            if (at_end()) {
                error_out = message("unterminated string");
                return false;
            }
            const char character = peek();
            offset_ = offset_ + 1;

            if (character == '"') {
                return true;
            }
            if (character != '\\') {
                text_out.push_back(character);
                continue;
            }

            if (at_end()) {
                error_out = message("unterminated escape");
                return false;
            }
            const char escape = peek();
            offset_ = offset_ + 1;
            switch (escape) {
                case '"':
                    text_out.push_back('"');
                    break;
                case '\\':
                    text_out.push_back('\\');
                    break;
                case '/':
                    text_out.push_back('/');
                    break;
                case 'b':
                    text_out.push_back('\b');
                    break;
                case 'f':
                    text_out.push_back('\f');
                    break;
                case 'n':
                    text_out.push_back('\n');
                    break;
                case 'r':
                    text_out.push_back('\r');
                    break;
                case 't':
                    text_out.push_back('\t');
                    break;
                case 'u': {
                    // Vector files are ASCII. Accept \u00XX and refuse anything else rather
                    // than pretend to implement UTF-16 surrogate pairs.
                    if ((text_.size() - offset_) < 4) {
                        error_out = message("truncated \\u escape");
                        return false;
                    }
                    std::vector<uint8_t> code_bytes;
                    if (!bytes_from_hex(text_.substr(offset_, 4), code_bytes)) {
                        error_out = message("invalid \\u escape");
                        return false;
                    }
                    if (code_bytes[0] != 0 || code_bytes[1] > 0x7f) {
                        error_out = message("non-ASCII \\u escape is not supported");
                        return false;
                    }
                    text_out.push_back(static_cast<char>(code_bytes[1]));
                    offset_ = offset_ + 4;
                    break;
                }
                default:
                    error_out = message("unknown escape");
                    return false;
            }
        }
    }

    bool parse_number(JsonValue& value_out, std::string& error_out) {
        const std::size_t start = offset_;

        if (!at_end() && peek() == '-') {
            offset_ = offset_ + 1;
        }
        while (!at_end() && peek() >= '0' && peek() <= '9') {
            offset_ = offset_ + 1;
        }
        if (!at_end() && peek() == '.') {
            offset_ = offset_ + 1;
            while (!at_end() && peek() >= '0' && peek() <= '9') {
                offset_ = offset_ + 1;
            }
        }
        if (!at_end() && (peek() == 'e' || peek() == 'E')) {
            offset_ = offset_ + 1;
            if (!at_end() && (peek() == '+' || peek() == '-')) {
                offset_ = offset_ + 1;
            }
            while (!at_end() && peek() >= '0' && peek() <= '9') {
                offset_ = offset_ + 1;
            }
        }

        if (offset_ == start) {
            error_out = message("expected a value");
            return false;
        }

        const std::string text = text_.substr(start, offset_ - start);
        char* parse_end = nullptr;
        const double parsed = std::strtod(text.c_str(), &parse_end);
        if (parse_end == nullptr || *parse_end != '\0') {
            error_out = message("malformed number");
            return false;
        }
        value_out.set_number(parsed);
        return true;
    }

    const std::string& text_;
    std::size_t offset_ = 0;
};

}  // namespace

bool JsonValue::has(const std::string& key) const {
    return kind_ == Kind::OBJECT && object_value_.find(key) != object_value_.end();
}

const JsonValue& JsonValue::at(const std::string& key) const {
    if (kind_ != Kind::OBJECT) {
        json_fatal("expected an object, found " + std::string(kind_name(kind_)) +
                   ", looking up \"" + key + "\"");
    }
    const auto found = object_value_.find(key);
    if (found == object_value_.end()) {
        json_fatal("test vector has no member \"" + key + "\"");
    }
    return found->second;
}

std::size_t JsonValue::size() const {
    if (kind_ == Kind::ARRAY) {
        return array_value_.size();
    }
    if (kind_ == Kind::OBJECT) {
        return object_value_.size();
    }
    json_fatal("size() on a " + std::string(kind_name(kind_)));
}

const JsonValue& JsonValue::at(std::size_t index) const {
    if (kind_ != Kind::ARRAY) {
        json_fatal("expected an array, found " + std::string(kind_name(kind_)));
    }
    if (index >= array_value_.size()) {
        json_fatal("array index out of range");
    }
    return array_value_[index];
}

bool JsonValue::as_boolean() const {
    if (kind_ != Kind::BOOLEAN) {
        json_fatal("expected a boolean, found " + std::string(kind_name(kind_)));
    }
    return boolean_value_;
}

double JsonValue::as_number() const {
    if (kind_ != Kind::NUMBER) {
        json_fatal("expected a number, found " + std::string(kind_name(kind_)));
    }
    return number_value_;
}

uint64_t JsonValue::as_uint64() const {
    const double value = as_number();
    if (value < 0.0 || std::floor(value) != value || value > 18446744073709549568.0) {
        json_fatal("expected a non-negative integer");
    }
    return static_cast<uint64_t>(value);
}

const std::string& JsonValue::as_string() const {
    if (kind_ != Kind::STRING) {
        json_fatal("expected a string, found " + std::string(kind_name(kind_)));
    }
    return string_value_;
}

std::vector<uint8_t> JsonValue::as_bytes_from_hex() const {
    return require_bytes_from_hex(as_string());
}

void JsonValue::set_null() {
    *this = JsonValue();
}

void JsonValue::set_boolean(bool value) {
    *this = JsonValue();
    kind_ = Kind::BOOLEAN;
    boolean_value_ = value;
}

void JsonValue::set_number(double value) {
    *this = JsonValue();
    kind_ = Kind::NUMBER;
    number_value_ = value;
}

void JsonValue::set_string(const std::string& value) {
    *this = JsonValue();
    kind_ = Kind::STRING;
    string_value_ = value;
}

void JsonValue::set_array() {
    *this = JsonValue();
    kind_ = Kind::ARRAY;
}

void JsonValue::set_object() {
    *this = JsonValue();
    kind_ = Kind::OBJECT;
}

void JsonValue::append(const JsonValue& value) {
    if (kind_ != Kind::ARRAY) {
        json_fatal("append() on a " + std::string(kind_name(kind_)));
    }
    array_value_.push_back(value);
}

void JsonValue::insert(const std::string& key, const JsonValue& value) {
    if (kind_ != Kind::OBJECT) {
        json_fatal("insert() on a " + std::string(kind_name(kind_)));
    }
    object_value_[key] = value;
}

bool parse_json(const std::string& text, JsonValue& value_out, std::string& error_out) {
    Parser parser(text);
    return parser.parse(value_out, error_out);
}

}  // namespace vectors
}  // namespace obduck
