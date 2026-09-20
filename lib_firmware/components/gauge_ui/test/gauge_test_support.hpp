#pragma once

// Shared fixtures for the gauge_ui host tests.
//
// The dictionaries these tests run against are the COMMITTED canonical artifact, not a copy
// of it pasted into C++. schema/generated/sigdict_canonical_v1.txt is the bytes the
// generator emits and schema/testvectors/sigdict_identity_v1.json is the identity those
// bytes must hash to, so a generator change that alters either one fails here instead of
// drifting quietly.
//
// Test-support code: it uses std::string and std::vector, which the component itself never
// does.

#include "obduck/gauge_ui/dictionary.hpp"
#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/json.hpp"
#include "obduck/vectors/vector_file.hpp"
#include "obduck_test.hpp"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace obduck {
namespace gauge_ui_test {

// Reads the committed canonical dictionary text, byte for byte.
inline std::string committed_canonical_text() {
    const std::string path = std::string(OBDUCK_SCHEMA_GENERATED_DIR) + "/sigdict_canonical_v1.txt";
    std::FILE* file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) {
        std::fprintf(stderr, "cannot open %s\n", path.c_str());
        std::abort();
    }
    std::string contents;
    char buffer[4096];
    std::size_t read_bytes = 0;
    while ((read_bytes = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
        contents.append(buffer, read_bytes);
    }
    std::fclose(file);
    if (contents.empty()) {
        std::fprintf(stderr, "%s is empty\n", path.c_str());
        std::abort();
    }
    return contents;
}

inline gauge_ui::ParseStatus parse_text(gauge_ui::SignalDictionary& dictionary,
                                        const std::string& text) {
    return dictionary.parse(reinterpret_cast<const uint8_t*>(text.data()), text.size());
}

// Parses `text` and binds it to its own identity, which is what an authenticated
// JoinAccept does in step 5. Aborts if the text does not parse, because a fixture that
// silently produced an unrenderable dictionary would make every assertion below vacuous.
inline void load_and_bind(gauge_ui::SignalDictionary& dictionary, const std::string& text,
                          uint8_t dict_id = 7) {
    const gauge_ui::ParseStatus status = parse_text(dictionary, text);
    if (status != gauge_ui::ParseStatus::OK) {
        std::fprintf(stderr, "fixture dictionary did not parse: %s\n",
                     gauge_ui::parse_status_name(status));
        std::abort();
    }
    if (!dictionary.bind_to(dictionary.identity(), dict_id)) {
        std::fprintf(stderr, "fixture dictionary did not bind to its own identity\n");
        std::abort();
    }
}

// Replaces the first occurrence of `from` with `to`. Used to build a deliberately broken
// dictionary out of a good one, so each malformed case differs from the real artifact in
// exactly one way.
inline std::string with_replacement(const std::string& text, const std::string& from,
                                    const std::string& to) {
    const std::size_t position = text.find(from);
    if (position == std::string::npos) {
        std::fprintf(stderr, "fixture text does not contain '%s'\n", from.c_str());
        std::abort();
    }
    std::string result = text;
    result.replace(position, from.size(), to);
    return result;
}

// A dictionary carrying a signal that the firmware under test was not built with.
//
// This is not a doctored copy of the committed dictionary with a name swapped: it APPENDS a
// new slot, exactly as adding a signal to schema/signals.yaml would, leaving every existing
// slot where it was (invariant 7 - slots are append-only, never renumbered). The result is
// a different dictionary with a different identity, which is the point.
inline std::string canonical_text_with_appended_signal(const std::string& base,
                                                       const char* slot_line_prefix,
                                                       const char* name, const char* unit,
                                                       const char* group, const char* max_age_ms) {
    std::string appended = base;
    appended += std::string("slot.") + slot_line_prefix + ".status=active\n";
    appended += std::string("slot.") + slot_line_prefix + ".name=" + name + "\n";
    appended += std::string("slot.") + slot_line_prefix + ".unit=" + unit + "\n";
    appended += std::string("slot.") + slot_line_prefix + ".type=f32\n";
    appended += std::string("slot.") + slot_line_prefix + ".group=" + group + "\n";
    appended += std::string("slot.") + slot_line_prefix + ".max_age_ms=" + max_age_ms + "\n";
    appended += std::string("slot.") + slot_line_prefix + ".log_hz=5\n";
    appended += std::string("slot.") + slot_line_prefix + ".source=obd_pid:01.0c\n";
    return appended;
}

// Retires one active slot of a canonical text the way the generator does (D-062): the
// status flips to retired and the four active-only lines are removed, leaving exactly
// status, name, unit and type. Flipping the status alone produced a shape the generator
// never emits, and a test that leaned on the parser accepting it hid the mismatch.
inline std::string canonical_text_with_slot_retired(const std::string& text,
                                                    const char* slot_line_prefix) {
    const std::string prefix = std::string("slot.") + slot_line_prefix + ".";
    std::string result = with_replacement(text, prefix + "status=active\n",
                                          prefix + "status=retired\n");
    const char* active_only[] = {"group=", "max_age_ms=", "log_hz=", "source="};
    for (const char* key : active_only) {
        const std::size_t start = result.find(prefix + key);
        if (start == std::string::npos) {
            std::fprintf(stderr, "fixture text has no %s%s line\n", prefix.c_str(), key);
            std::abort();
        }
        const std::size_t end = result.find('\n', start);
        result.erase(start, end - start + 1);
    }
    return result;
}

// The expected identity of the committed dictionary, read from the committed vector.
inline std::vector<uint8_t> committed_identity_bytes() {
    const vectors::JsonValue vector = vectors::load_vector("sigdict_identity_v1.json");
    return vectors::require_bytes_from_hex(
        vector.at("expected").at("canonical_sha256_hex").as_string());
}

}  // namespace gauge_ui_test
}  // namespace obduck
