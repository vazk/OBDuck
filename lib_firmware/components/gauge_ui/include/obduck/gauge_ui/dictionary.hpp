#pragma once

// The signal dictionary as the Gauge holds it AT RUNTIME.
//
// This is the load-bearing file of MVP-PLAN.md step 3. Everything else in this component
// reads signals through it, and nothing in this component - or in fw_gauge - includes
// schema/generated/sigdict_generated.h. That header is a BUILD-TIME artifact: a Gauge that
// resolved layouts through it could only ever render the signals that existed when it was
// compiled, which is exactly the mistake docs/09-versioning.md calls "a serious mistake" and
// invariant 8 forbids.
//
// What arrives here instead is the canonical serialization itself - the frozen
// `obduck/sigdict-canonical/v1` text specified in docs/14-wire-format.md - delivered over
// `ctl` in step 5 and, for step 3's bring-up, embedded in the application image. Because
// "the canonical text is itself the stored artifact", the bytes parsed here are the bytes
// hashed, so a stored copy verifies directly.
//
// INVARIANT 1 lives in is_renderable(). Parsing a dictionary is not permission to render
// from it. A dictionary renders only when its computed SHA-256 equals the identity an
// authenticated source bound it to, because a dictionary that is merely well formed can
// still be the wrong one, and a gauge showing the wrong units is worse than a blank one.
//
// Bounded and allocation-free: fixed arrays, no std::string, no std::vector, no heap. The
// parse runs on a Gauge with an LVGL heap to protect.

#include "obduck/crypto/crypto.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace gauge_ui {

// D-055. A topic carries at most 16 slots under either RT candidate, so a dictionary that
// declares slot 16 or above describes something this system cannot carry.
constexpr std::size_t MAX_SLOTS_PER_TOPIC = 16;

// Not a wire-format number. A static-allocation bound chosen here, and a dictionary that
// exceeds it is REFUSED rather than truncated - a truncated dictionary is a dictionary you
// cannot prove you understand.
constexpr std::size_t MAX_ACQUISITION_GROUPS = 8;

constexpr std::size_t MAX_SIGNAL_NAME_BYTES = 40;
constexpr std::size_t MAX_UNIT_BYTES = 12;
constexpr std::size_t MAX_GROUP_NAME_BYTES = 32;
constexpr std::size_t MAX_DICTIONARY_NAME_BYTES = 40;

// The canonical-form tag that must be the first line. A later form takes a NEW name; it
// never redefines this one (docs/14-wire-format.md), so an exact match is the right test.
constexpr const char* CANONICAL_FORM_V1 = "obduck/sigdict-canonical/v1";

// 0xFFFF is the stale/unknown sentinel in the RT body, so it is not a legal max_age_ms.
constexpr uint16_t AGE_MS_STALE_UNKNOWN = 0xFFFFu;

// No slot index. Returned by slot_for_name when the running dictionary does not carry the
// name a layout asked for.
constexpr uint8_t SLOT_INVALID = 0xFFu;

constexpr uint8_t GROUP_INVALID = 0xFFu;

enum class SignalType : uint8_t {
    F32 = 0,
    BOOL = 1
};

// Invariant 7. A retired slot is a tombstone: "never interpret this index". It is carried
// in the canonical text because that is part of the contract, and it never resolves.
enum class SignalStatus : uint8_t {
    ACTIVE = 0,
    RETIRED = 1
};

enum class ParseStatus : uint8_t {
    OK = 0,
    // Null pointer, zero length, or a dictionary larger than this parser will look at.
    INVALID_ARGUMENT = 1,
    // The first line is not CANONICAL_FORM_V1. Not "an unknown version" - an unknown
    // artifact. Refuse.
    UNKNOWN_FORM = 2,
    // Byte-level canonical rules: US-ASCII, LF endings, no CR, no trailing whitespace, no
    // empty line, exactly one final newline.
    NOT_CANONICAL = 3,
    // A line is not key=value, a required key is missing, a key appears twice, or a value
    // is not the documented shape.
    MALFORMED = 4,
    // A key this v1 parser does not know. Refused, not ignored: within a frozen form an
    // unknown key means the producer is not speaking v1, and D-053's "accept a higher minor
    // and ignore what you do not understand" is about the PROTOCOL, not about the artifact
    // whose hash is its identity.
    UNKNOWN_KEY = 5,
    // Slot >= MAX_SLOTS_PER_TOPIC, more groups than MAX_ACQUISITION_GROUPS, or a name or
    // unit longer than this build can hold.
    TOO_LARGE = 6,
    // Slots out of ascending order, a slot naming an undeclared group, a duplicate signal
    // name, or max_age_ms equal to the stale sentinel.
    INCONSISTENT = 7
};

const char* parse_status_name(ParseStatus status);

struct SignalDescriptor {
    uint8_t slot = SLOT_INVALID;
    SignalStatus status = SignalStatus::RETIRED;
    SignalType type = SignalType::F32;
    uint8_t group_index = GROUP_INVALID;
    uint16_t max_age_ms = 0;
    char name[MAX_SIGNAL_NAME_BYTES] = {};
    char unit[MAX_UNIT_BYTES] = {};
};

struct AcquisitionGroup {
    char name[MAX_GROUP_NAME_BYTES] = {};
    float rate_hz = 0.0f;
    // The smallest max_age_ms the group's active members declare (D-084): the age past which
    // the whole group is stale. Zero, and so never fresh, for a group with no active member.
    uint16_t max_age_ms = 0;
    bool has_active_member = false;
};

class SignalDictionary {
public:
    SignalDictionary() = default;

    // Parses the canonical text and computes its SHA-256 over exactly these bytes.
    //
    // Success means "well formed", never "safe to render". Call bind_to() with the identity
    // an authenticated source supplied before anything is drawn.
    ParseStatus parse(const uint8_t* canonical_text, std::size_t length);

    // Clears everything, including the binding.
    void reset();

    bool is_parsed() const {
        return parsed_;
    }

    // The SHA-256 of the canonical text as parsed. Meaningless unless is_parsed().
    const crypto::Sha256Digest& identity() const {
        return identity_;
    }

    // Invariant 1, the executable half.
    //
    // `expected` is the full dictionary identity that arrived over an authenticated path -
    // the join handshake or the `ctl` dictionary push (docs/14-wire-format.md). `dict_id`
    // is the 1-byte session-bound identifier device A assigned to it and which RT frames
    // carry. A mismatch leaves the dictionary unbound and therefore unrenderable.
    bool bind_to(const crypto::Sha256Digest& expected, uint8_t dict_id);

    // True only when the dictionary parsed AND its identity matched an authenticated
    // binding. The interpreter refuses to emit any value while this is false.
    bool is_renderable() const {
        return parsed_ && bound_;
    }

    uint8_t dict_id() const {
        return dict_id_;
    }

    uint8_t topic_id() const {
        return topic_id_;
    }

    uint16_t revision() const {
        return revision_;
    }

    bool is_provisional() const {
        return provisional_;
    }

    const char* name() const {
        return name_;
    }

    std::size_t signal_count() const {
        return signal_count_;
    }

    std::size_t group_count() const {
        return group_count_;
    }

    const AcquisitionGroup* group_at(std::size_t index) const;

    // D-084: the age past which this group is stale, which is the smallest max_age_ms its active
    // members declare. A group is one acquisition event, so its members are all as old as each
    // other and are never shown half fresh. 0 for an unknown group.
    uint16_t group_max_age_ms(uint8_t group_index) const;

    // Resolve a layout's signal name to a slot. This is the indirection invariant 8 exists
    // for: a name the running dictionary carries resolves whether or not the firmware was
    // built when that signal existed.
    //
    // A RETIRED slot never resolves. Its name is a tombstone, not a signal.
    uint8_t slot_for_name(const char* signal_name) const;

    const SignalDescriptor* descriptor_for_slot(uint8_t slot) const;

private:
    bool add_group(const char* group_name, std::size_t group_name_length, float rate_hz);
    uint8_t group_index_for_name(const char* group_name, std::size_t length) const;

    bool parsed_ = false;
    bool bound_ = false;
    bool provisional_ = false;
    uint8_t dict_id_ = 0;
    uint8_t topic_id_ = 0;
    uint16_t revision_ = 0;
    std::size_t signal_count_ = 0;
    std::size_t group_count_ = 0;
    char name_[MAX_DICTIONARY_NAME_BYTES] = {};
    crypto::Sha256Digest identity_ = {};
    AcquisitionGroup groups_[MAX_ACQUISITION_GROUPS];
    SignalDescriptor signals_[MAX_SLOTS_PER_TOPIC];
};

}  // namespace gauge_ui
}  // namespace obduck
