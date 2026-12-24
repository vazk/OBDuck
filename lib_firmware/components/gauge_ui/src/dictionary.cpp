// Parser for the frozen `obduck/sigdict-canonical/v1` form (docs/14-wire-format.md).
//
// Strict on purpose. Every refusal below is invariant 1 in a different costume: a
// dictionary this parser cannot fully account for is one the Gauge cannot prove it
// understands, and rendering from it would mean guessing at units.
//
// The parser never allocates and never copies the input. It walks it once, byte by byte,
// and writes into fixed arrays.

#include "obduck/gauge_ui/dictionary.hpp"

#include <cstring>

namespace obduck {
namespace gauge_ui {
namespace {

// A dictionary far larger than any this system can carry is refused before parsing rather
// than during it. 16 slots of canonical text is about 1.9 KB today; 64 KB is a ceiling that
// cannot be reached by a legal dictionary and bounds the walk.
constexpr std::size_t MAX_CANONICAL_BYTES = 64u * 1024u;

struct Slice {
    const char* data = nullptr;
    std::size_t length = 0;
};

bool slice_equals(const Slice& slice, const char* literal) {
    const std::size_t literal_length = std::strlen(literal);
    if (slice.length != literal_length) {
        return false;
    }
    return std::memcmp(slice.data, literal, literal_length) == 0;
}

bool slice_starts_with(const Slice& slice, const char* prefix) {
    const std::size_t prefix_length = std::strlen(prefix);
    if (slice.length < prefix_length) {
        return false;
    }
    return std::memcmp(slice.data, prefix, prefix_length) == 0;
}

Slice slice_drop_front(const Slice& slice, std::size_t count) {
    Slice result;
    result.data = slice.data + count;
    result.length = slice.length - count;
    return result;
}

// Copies a slice into a fixed buffer. Fails rather than truncating: a truncated signal name
// would resolve the wrong layout widget, silently.
bool copy_into(char* destination, std::size_t capacity, const Slice& source) {
    if (source.length + 1 > capacity) {
        return false;
    }
    std::memcpy(destination, source.data, source.length);
    destination[source.length] = '\0';
    return true;
}

// Canonical decimal text, unsigned. No sign, no exponent, no leading zeros beyond a bare
// "0" - the canonical form says "canonical decimal text", and accepting "007" here would
// accept two spellings of one dictionary.
bool parse_uint(const Slice& text, uint64_t limit, uint64_t& value_out) {
    if (text.length == 0 || text.length > 20) {
        return false;
    }
    if (text.length > 1 && text.data[0] == '0') {
        return false;
    }
    uint64_t value = 0;
    for (std::size_t index = 0; index < text.length; index++) {
        const char digit = text.data[index];
        if (digit < '0' || digit > '9') {
            return false;
        }
        value = (value * 10u) + static_cast<uint64_t>(digit - '0');
        if (value > limit) {
            return false;
        }
    }
    value_out = value;
    return true;
}

// An unsigned decimal with an optional fractional part, parsed by hand.
//
// strtof() is not used deliberately: it reads the C locale, and a host running under a
// locale whose decimal separator is a comma would parse "0.5" as 0. A dictionary's meaning
// must not depend on the environment of the process that reads it.
bool parse_decimal(const Slice& text, float& value_out) {
    std::size_t index = 0;
    uint64_t integer_part = 0;
    std::size_t integer_digits = 0;

    while (index < text.length && text.data[index] >= '0' && text.data[index] <= '9') {
        if (integer_digits > 18) {
            return false;
        }
        integer_part = (integer_part * 10u) + static_cast<uint64_t>(text.data[index] - '0');
        integer_digits++;
        index++;
    }
    if (integer_digits == 0) {
        return false;
    }
    if (integer_digits > 1 && text.data[0] == '0') {
        return false;
    }

    float value = static_cast<float>(integer_part);

    if (index < text.length) {
        if (text.data[index] != '.') {
            return false;
        }
        index++;
        float scale = 0.1f;
        std::size_t fraction_digits = 0;
        while (index < text.length && text.data[index] >= '0' && text.data[index] <= '9') {
            value += static_cast<float>(text.data[index] - '0') * scale;
            scale *= 0.1f;
            fraction_digits++;
            index++;
        }
        if (fraction_digits == 0) {
            return false;
        }
        // A trailing zero is a second spelling of the same number; the canonical form has
        // exactly one.
        if (text.data[text.length - 1] == '0') {
            return false;
        }
    }

    if (index != text.length) {
        return false;
    }
    value_out = value;
    return true;
}

// Keys a slot must carry. Bit positions, so "was this key already seen" and "are all
// required keys present" are one mask each.
enum SlotKeyBit : uint16_t {
    SLOT_KEY_STATUS = 1u << 0,
    SLOT_KEY_NAME = 1u << 1,
    SLOT_KEY_UNIT = 1u << 2,
    SLOT_KEY_TYPE = 1u << 3,
    SLOT_KEY_GROUP = 1u << 4,
    SLOT_KEY_MAX_AGE = 1u << 5,
    SLOT_KEY_LOG_HZ = 1u << 6,
    SLOT_KEY_SOURCE = 1u << 7
};

constexpr uint16_t ACTIVE_SLOT_REQUIRED_KEYS =
    SLOT_KEY_STATUS | SLOT_KEY_NAME | SLOT_KEY_UNIT | SLOT_KEY_TYPE | SLOT_KEY_GROUP |
    SLOT_KEY_MAX_AGE | SLOT_KEY_LOG_HZ | SLOT_KEY_SOURCE;

// D-062: a tombstone is exactly four lines. The name is required because name reservation
// is part of the contract - the duplicate-name check and the refusal to resolve a retired
// name both depend on it - and unit and type are the values the slot had when active. The
// active-only keys are refused on a tombstone: a tombstone carrying them would be a second
// spelling of one dictionary, and the generator never produces one.
constexpr uint16_t RETIRED_SLOT_REQUIRED_KEYS =
    SLOT_KEY_STATUS | SLOT_KEY_NAME | SLOT_KEY_UNIT | SLOT_KEY_TYPE;
constexpr uint16_t ACTIVE_ONLY_KEYS =
    SLOT_KEY_GROUP | SLOT_KEY_MAX_AGE | SLOT_KEY_LOG_HZ | SLOT_KEY_SOURCE;

enum DictionaryKeyBit : uint16_t {
    DICT_KEY_NAME = 1u << 0,
    DICT_KEY_REVISION = 1u << 1,
    DICT_KEY_VEHICLE_PROFILE = 1u << 2,
    DICT_KEY_PROVISIONAL = 1u << 3,
    DICT_KEY_TOPIC_ID = 1u << 4,
    DICT_KEY_TOPIC_NAME = 1u << 5
};

constexpr uint16_t DICTIONARY_REQUIRED_KEYS = DICT_KEY_NAME | DICT_KEY_REVISION |
                                              DICT_KEY_VEHICLE_PROFILE | DICT_KEY_PROVISIONAL |
                                              DICT_KEY_TOPIC_ID | DICT_KEY_TOPIC_NAME;

}  // namespace

const char* parse_status_name(ParseStatus status) {
    switch (status) {
        case ParseStatus::OK:
            return "OK";
        case ParseStatus::INVALID_ARGUMENT:
            return "INVALID_ARGUMENT";
        case ParseStatus::UNKNOWN_FORM:
            return "UNKNOWN_FORM";
        case ParseStatus::NOT_CANONICAL:
            return "NOT_CANONICAL";
        case ParseStatus::MALFORMED:
            return "MALFORMED";
        case ParseStatus::UNKNOWN_KEY:
            return "UNKNOWN_KEY";
        case ParseStatus::TOO_LARGE:
            return "TOO_LARGE";
        case ParseStatus::INCONSISTENT:
            return "INCONSISTENT";
    }
    return "UNKNOWN";
}

void SignalDictionary::reset() {
    parsed_ = false;
    bound_ = false;
    provisional_ = false;
    dict_id_ = 0;
    topic_id_ = 0;
    revision_ = 0;
    signal_count_ = 0;
    group_count_ = 0;
    name_[0] = '\0';
    identity_.fill(0);
    for (std::size_t index = 0; index < MAX_ACQUISITION_GROUPS; index++) {
        groups_[index] = AcquisitionGroup();
    }
    for (std::size_t index = 0; index < MAX_SLOTS_PER_TOPIC; index++) {
        signals_[index] = SignalDescriptor();
    }
}

bool SignalDictionary::add_group(const char* group_name, std::size_t group_name_length,
                                 float rate_hz) {
    if (group_count_ >= MAX_ACQUISITION_GROUPS) {
        return false;
    }
    Slice slice;
    slice.data = group_name;
    slice.length = group_name_length;
    if (!copy_into(groups_[group_count_].name, MAX_GROUP_NAME_BYTES, slice)) {
        return false;
    }
    groups_[group_count_].rate_hz = rate_hz;
    group_count_++;
    return true;
}

uint8_t SignalDictionary::group_index_for_name(const char* group_name,
                                               std::size_t length) const {
    for (std::size_t index = 0; index < group_count_; index++) {
        const std::size_t stored_length = std::strlen(groups_[index].name);
        if (stored_length == length && std::memcmp(groups_[index].name, group_name, length) == 0) {
            return static_cast<uint8_t>(index);
        }
    }
    return GROUP_INVALID;
}

const AcquisitionGroup* SignalDictionary::group_at(std::size_t index) const {
    if (!parsed_ || index >= group_count_) {
        return nullptr;
    }
    return &groups_[index];
}

uint8_t SignalDictionary::slot_for_name(const char* signal_name) const {
    if (!parsed_ || signal_name == nullptr) {
        return SLOT_INVALID;
    }
    for (std::size_t index = 0; index < signal_count_; index++) {
        if (signals_[index].status != SignalStatus::ACTIVE) {
            continue;
        }
        if (std::strcmp(signals_[index].name, signal_name) == 0) {
            return signals_[index].slot;
        }
    }
    return SLOT_INVALID;
}

const SignalDescriptor* SignalDictionary::descriptor_for_slot(uint8_t slot) const {
    if (!parsed_) {
        return nullptr;
    }
    for (std::size_t index = 0; index < signal_count_; index++) {
        if (signals_[index].slot == slot) {
            return &signals_[index];
        }
    }
    return nullptr;
}

bool SignalDictionary::bind_to(const crypto::Sha256Digest& expected, uint8_t dict_id) {
    bound_ = false;
    if (!parsed_) {
        return false;
    }
    // Constant time is not the point here - this compares two public identities, not a
    // secret - but a plain mismatch must leave the dictionary unbound, not partly bound.
    if (std::memcmp(identity_.data(), expected.data(), crypto::SHA256_DIGEST_BYTES) != 0) {
        return false;
    }
    dict_id_ = dict_id;
    bound_ = true;
    return true;
}

ParseStatus SignalDictionary::parse(const uint8_t* canonical_text, std::size_t length) {
    reset();

    if (canonical_text == nullptr || length == 0) {
        return ParseStatus::INVALID_ARGUMENT;
    }
    if (length > MAX_CANONICAL_BYTES) {
        return ParseStatus::TOO_LARGE;
    }

    // Byte-level canonical rules, checked before anything is interpreted.
    if (canonical_text[length - 1] != '\n') {
        return ParseStatus::NOT_CANONICAL;
    }
    for (std::size_t index = 0; index < length; index++) {
        const uint8_t byte = canonical_text[index];
        if (byte == '\n') {
            if (index == 0 || canonical_text[index - 1] == '\n') {
                return ParseStatus::NOT_CANONICAL;  // empty line
            }
            if (canonical_text[index - 1] == ' ' || canonical_text[index - 1] == '\t') {
                return ParseStatus::NOT_CANONICAL;  // trailing whitespace
            }
            continue;
        }
        if (byte < 0x20u || byte > 0x7Eu) {
            return ParseStatus::NOT_CANONICAL;  // not printable US-ASCII, CR included
        }
    }

    const char* text = reinterpret_cast<const char*>(canonical_text);

    uint16_t dictionary_keys_seen = 0;
    uint16_t slot_keys_seen = 0;
    int32_t current_slot = -1;
    int32_t highest_slot_seen = -1;
    bool in_slots = false;
    bool format_line_seen = false;

    std::size_t line_start = 0;
    while (line_start < length) {
        std::size_t line_end = line_start;
        while (text[line_end] != '\n') {
            line_end++;
        }
        Slice line;
        line.data = text + line_start;
        line.length = line_end - line_start;
        line_start = line_end + 1;

        if (!format_line_seen) {
            if (!slice_equals(line, CANONICAL_FORM_V1)) {
                return ParseStatus::UNKNOWN_FORM;
            }
            format_line_seen = true;
            continue;
        }

        // Every other line is key=value.
        std::size_t separator = 0;
        while (separator < line.length && line.data[separator] != '=') {
            separator++;
        }
        if (separator == 0 || separator >= line.length) {
            return ParseStatus::MALFORMED;
        }
        Slice key;
        key.data = line.data;
        key.length = separator;
        Slice value;
        value.data = line.data + separator + 1;
        value.length = line.length - separator - 1;
        if (value.length == 0) {
            return ParseStatus::MALFORMED;
        }

        if (slice_starts_with(key, "slot.")) {
            in_slots = true;
            const Slice after_prefix = slice_drop_front(key, 5);
            if (after_prefix.length < 4 || after_prefix.data[3] != '.') {
                return ParseStatus::MALFORMED;
            }
            Slice index_text;
            index_text.data = after_prefix.data;
            index_text.length = 3;
            for (std::size_t digit = 0; digit < 3; digit++) {
                if (index_text.data[digit] < '0' || index_text.data[digit] > '9') {
                    return ParseStatus::MALFORMED;
                }
            }
            const int32_t slot_index = ((index_text.data[0] - '0') * 100) +
                                       ((index_text.data[1] - '0') * 10) +
                                       (index_text.data[2] - '0');
            if (static_cast<std::size_t>(slot_index) >= MAX_SLOTS_PER_TOPIC) {
                return ParseStatus::TOO_LARGE;
            }

            if (slot_index != current_slot) {
                if (current_slot >= 0) {
                    const uint16_t required =
                        signals_[signal_count_ - 1].status == SignalStatus::ACTIVE
                            ? ACTIVE_SLOT_REQUIRED_KEYS
                            : RETIRED_SLOT_REQUIRED_KEYS;
                    if ((slot_keys_seen & required) != required) {
                        return ParseStatus::MALFORMED;
                    }
                    if (signals_[signal_count_ - 1].status == SignalStatus::RETIRED &&
                        (slot_keys_seen & ACTIVE_ONLY_KEYS) != 0) {
                        return ParseStatus::MALFORMED;
                    }
                }
                if (slot_index <= highest_slot_seen) {
                    return ParseStatus::INCONSISTENT;  // not ascending, or a repeat
                }
                if (signal_count_ >= MAX_SLOTS_PER_TOPIC) {
                    return ParseStatus::TOO_LARGE;
                }
                highest_slot_seen = slot_index;
                current_slot = slot_index;
                slot_keys_seen = 0;
                signals_[signal_count_] = SignalDescriptor();
                signals_[signal_count_].slot = static_cast<uint8_t>(slot_index);
                signal_count_++;
            }

            SignalDescriptor& descriptor = signals_[signal_count_ - 1];
            const Slice slot_key = slice_drop_front(after_prefix, 4);
            uint16_t key_bit = 0;

            if (slice_equals(slot_key, "status")) {
                key_bit = SLOT_KEY_STATUS;
                if (slice_equals(value, "active")) {
                    descriptor.status = SignalStatus::ACTIVE;
                } else if (slice_equals(value, "retired")) {
                    descriptor.status = SignalStatus::RETIRED;
                } else {
                    return ParseStatus::MALFORMED;
                }
            } else if (slice_equals(slot_key, "name")) {
                key_bit = SLOT_KEY_NAME;
                if (!copy_into(descriptor.name, MAX_SIGNAL_NAME_BYTES, value)) {
                    return ParseStatus::TOO_LARGE;
                }
                // A name is never reused, not even from a retired slot (invariant 7), so a
                // second slot carrying a name already present is a dictionary that cannot
                // be resolved unambiguously.
                for (std::size_t other = 0; other + 1 < signal_count_; other++) {
                    if (std::strcmp(signals_[other].name, descriptor.name) == 0) {
                        return ParseStatus::INCONSISTENT;
                    }
                }
            } else if (slice_equals(slot_key, "unit")) {
                key_bit = SLOT_KEY_UNIT;
                if (!copy_into(descriptor.unit, MAX_UNIT_BYTES, value)) {
                    return ParseStatus::TOO_LARGE;
                }
            } else if (slice_equals(slot_key, "type")) {
                key_bit = SLOT_KEY_TYPE;
                if (slice_equals(value, "f32")) {
                    descriptor.type = SignalType::F32;
                } else if (slice_equals(value, "bool")) {
                    descriptor.type = SignalType::BOOL;
                } else {
                    return ParseStatus::MALFORMED;
                }
            } else if (slice_equals(slot_key, "group")) {
                key_bit = SLOT_KEY_GROUP;
                const uint8_t group_index = group_index_for_name(value.data, value.length);
                if (group_index == GROUP_INVALID) {
                    return ParseStatus::INCONSISTENT;
                }
                descriptor.group_index = group_index;
            } else if (slice_equals(slot_key, "max_age_ms")) {
                key_bit = SLOT_KEY_MAX_AGE;
                uint64_t parsed = 0;
                if (!parse_uint(value, 0xFFFFu, parsed)) {
                    return ParseStatus::MALFORMED;
                }
                if (parsed == AGE_MS_STALE_UNKNOWN || parsed == 0) {
                    // 65535 is the RT stale sentinel and 0 would make the signal
                    // permanently stale. Neither is a legal declaration.
                    return ParseStatus::INCONSISTENT;
                }
                descriptor.max_age_ms = static_cast<uint16_t>(parsed);
            } else if (slice_equals(slot_key, "log_hz")) {
                key_bit = SLOT_KEY_LOG_HZ;
                float rate = 0.0f;
                if (!parse_decimal(value, rate)) {
                    return ParseStatus::MALFORMED;
                }
                // The Gauge does not log. The value is validated and discarded, so a
                // malformed dictionary is still refused here rather than at the logger.
            } else if (slice_equals(slot_key, "source")) {
                key_bit = SLOT_KEY_SOURCE;
                // How the Hub obtains the bytes is the Hub's business. Presence is
                // required because it is part of the hashed contract; the value is opaque
                // to a display.
            } else {
                return ParseStatus::UNKNOWN_KEY;
            }

            if ((slot_keys_seen & key_bit) != 0) {
                return ParseStatus::MALFORMED;  // duplicate key within one slot
            }
            slot_keys_seen = static_cast<uint16_t>(slot_keys_seen | key_bit);
            continue;
        }

        // Non-slot keys may not appear after the slots begin: the canonical form is one
        // fixed total order, and a header line trailing the slots is a different artifact.
        if (in_slots) {
            return ParseStatus::INCONSISTENT;
        }

        if (slice_starts_with(key, "group.")) {
            const Slice after_prefix = slice_drop_front(key, 6);
            const char* suffix = ".rate_hz";
            const std::size_t suffix_length = std::strlen(suffix);
            if (after_prefix.length <= suffix_length) {
                return ParseStatus::MALFORMED;
            }
            const std::size_t group_name_length = after_prefix.length - suffix_length;
            if (std::memcmp(after_prefix.data + group_name_length, suffix, suffix_length) != 0) {
                return ParseStatus::UNKNOWN_KEY;
            }
            if (group_index_for_name(after_prefix.data, group_name_length) != GROUP_INVALID) {
                return ParseStatus::INCONSISTENT;  // duplicate group
            }
            float rate_hz = 0.0f;
            if (!parse_decimal(value, rate_hz)) {
                return ParseStatus::MALFORMED;
            }
            if (rate_hz <= 0.0f) {
                return ParseStatus::INCONSISTENT;
            }
            if (!add_group(after_prefix.data, group_name_length, rate_hz)) {
                return ParseStatus::TOO_LARGE;
            }
            continue;
        }

        uint16_t dictionary_key_bit = 0;
        if (slice_equals(key, "dictionary.name")) {
            dictionary_key_bit = DICT_KEY_NAME;
            if (!copy_into(name_, MAX_DICTIONARY_NAME_BYTES, value)) {
                return ParseStatus::TOO_LARGE;
            }
        } else if (slice_equals(key, "dictionary.revision")) {
            dictionary_key_bit = DICT_KEY_REVISION;
            uint64_t parsed = 0;
            if (!parse_uint(value, 0xFFFFu, parsed)) {
                return ParseStatus::MALFORMED;
            }
            revision_ = static_cast<uint16_t>(parsed);
        } else if (slice_equals(key, "dictionary.vehicle_profile")) {
            dictionary_key_bit = DICT_KEY_VEHICLE_PROFILE;
            // Which car the profile describes is not a display's decision. Presence is
            // part of the hashed contract; the value is carried by the identity.
        } else if (slice_equals(key, "dictionary.provisional")) {
            dictionary_key_bit = DICT_KEY_PROVISIONAL;
            if (slice_equals(value, "1")) {
                provisional_ = true;
            } else if (slice_equals(value, "0")) {
                provisional_ = false;
            } else {
                return ParseStatus::MALFORMED;
            }
        } else if (slice_equals(key, "topic.id")) {
            dictionary_key_bit = DICT_KEY_TOPIC_ID;
            uint64_t parsed = 0;
            if (!parse_uint(value, 0xFFu, parsed)) {
                return ParseStatus::MALFORMED;
            }
            topic_id_ = static_cast<uint8_t>(parsed);
        } else if (slice_equals(key, "topic.name")) {
            dictionary_key_bit = DICT_KEY_TOPIC_NAME;
        } else {
            return ParseStatus::UNKNOWN_KEY;
        }

        if ((dictionary_keys_seen & dictionary_key_bit) != 0) {
            return ParseStatus::MALFORMED;  // duplicate header key
        }
        dictionary_keys_seen = static_cast<uint16_t>(dictionary_keys_seen | dictionary_key_bit);
    }

    if (!format_line_seen) {
        return ParseStatus::UNKNOWN_FORM;
    }
    if ((dictionary_keys_seen & DICTIONARY_REQUIRED_KEYS) != DICTIONARY_REQUIRED_KEYS) {
        return ParseStatus::MALFORMED;
    }
    if (current_slot >= 0) {
        const uint16_t required = signals_[signal_count_ - 1].status == SignalStatus::ACTIVE
                                      ? ACTIVE_SLOT_REQUIRED_KEYS
                                      : RETIRED_SLOT_REQUIRED_KEYS;
        if ((slot_keys_seen & required) != required) {
            return ParseStatus::MALFORMED;
        }
        if (signals_[signal_count_ - 1].status == SignalStatus::RETIRED &&
            (slot_keys_seen & ACTIVE_ONLY_KEYS) != 0) {
            return ParseStatus::MALFORMED;
        }
    }
    if (signal_count_ == 0) {
        return ParseStatus::MALFORMED;
    }
    if (group_count_ == 0) {
        return ParseStatus::MALFORMED;
    }

    // D-084: a group is stale once its age exceeds the smallest max_age_ms its active members
    // declare, and then every member is invalid together. A group with no active member keeps
    // 0, so it is never fresh.
    for (std::size_t index = 0; index < signal_count_; index++) {
        const SignalDescriptor& signal = signals_[index];
        if (signal.status != SignalStatus::ACTIVE || signal.group_index >= group_count_) {
            continue;
        }
        AcquisitionGroup& group = groups_[signal.group_index];
        if (!group.has_active_member || signal.max_age_ms < group.max_age_ms) {
            group.max_age_ms = signal.max_age_ms;
        }
        group.has_active_member = true;
    }

    crypto::sha256(canonical_text, length, identity_);
    parsed_ = true;
    return ParseStatus::OK;
}

uint16_t SignalDictionary::group_max_age_ms(uint8_t group_index) const {
    if (!parsed_ || group_index >= group_count_) {
        return 0;
    }
    return groups_[group_index].max_age_ms;
}

}  // namespace gauge_ui
}  // namespace obduck
