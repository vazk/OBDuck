#pragma once

// Latest-value state, and the per-acquisition-group clock that decides whether any of it is
// still true.
//
// INVARIANT 2 lives here. "Stale data is a failure state, not a value. Freshness is
// evaluated per acquisition group, not per frame - frames keep flowing while one signal
// goes stale."
//
// Two different failures produce a stale group, and a Gauge that handles only one of them
// will freeze a needle in the other:
//
//   1. Frames keep arriving and keep carrying the group, but the Hub reports a growing
//      age_ms because the PID behind it stopped answering. Caught by comparing the
//      REPORTED age against max_age_ms.
//
//   2. Frames keep arriving and stop carrying the group at all. Nothing in the frame says
//      anything about it. Caught only by ageing the group LOCALLY from the moment it was
//      last updated.
//
//   3. Frames keep arriving and keep carrying the group, but one member of it has
//      disappeared from the group's `present` bitmap while its siblings keep updating.
//      Nothing about age catches this, because the siblings keep the group fresh. Caught
//      by CLEARING every member the group omits before its age is refreshed (D-063).
//
// So effective_age_ms() is reported age PLUS local elapsed time since that report. A
// frame-level "no frame in 500 ms" timeout catches neither case, which is why
// docs/14-wire-format.md says a frame-level timeout "is insufficient" and why MVP-PLAN.md
// step 3 refuses to accept stopping the whole feed as proof.
//
// Time is caller-supplied monotonic milliseconds. Nothing here reads a clock, so a test
// controls it exactly and a failure reproduces.

#include "obduck/gauge_ui/dictionary.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace gauge_ui {

// Saturation point for an aged group. One below the RT stale sentinel, so a saturated age
// is still greater than any legal max_age_ms (65535 is not a legal declaration) and is
// still distinguishable from "the sender told us it was stale".
constexpr uint16_t AGE_MS_SATURATED = 0xFFFEu;

enum class IngestStatus : uint8_t {
    OK = 0,
    // No dictionary, or one that never bound to an authenticated identity. Invariant 1:
    // the frame is dropped whole. It is not parsed "just to keep the values warm".
    NO_RENDERABLE_DICTIONARY = 1,
    // The frame's dict_id is not the one bound to this dictionary, or its topic_id is not
    // this topic. Refuse to render and re-handshake (docs/14-wire-format.md).
    UNKNOWN_DICTIONARY = 2,
    // The group's present bitmap carries slots belonging to more than one acquisition
    // group, so no single age applies to it. Dropped: one age over two acquisition events
    // is exactly the misalignment acquisition groups exist to prevent.
    MIXED_ACQUISITION_GROUPS = 3,
    // The group carries no slot this dictionary knows. Nothing to apply.
    NO_KNOWN_SLOTS = 4
};

const char* ingest_status_name(IngestStatus status);

struct GroupState {
    bool ever_updated = false;
    uint16_t reported_age_ms = AGE_MS_STALE_UNKNOWN;
    uint32_t local_update_ms = 0;
};

class SignalSnapshot {
public:
    SignalSnapshot() = default;

    void reset();

    // Applies one acquisition group's worth of samples.
    //
    // `present` is a bitmap of the topic's 16 slots and `values_by_slot` is indexed BY
    // SLOT, matching the RT body's own convention (docs/14-wire-format.md): values[k] is
    // slot k, and only the slots whose bit is set are read. Indexing by slot rather than
    // packing is deliberate - with a packed array, getting the bitmap wrong shows the
    // driver the wrong signal instead of producing a decode error.
    //
    // The acquisition group is identified by membership (D-063): every present slot must
    // belong to the same declared group, and a set that spans two is refused rather than
    // guessed at. An emitted group is complete, so an active member of the identified
    // group that is absent from `present` was dropped by the sender: it is cleared before
    // the present slots are applied and the group's age is refreshed, and renders no-data
    // until it is sent again. A group absent from a frame altogether is untouched and
    // keeps ageing.
    IngestStatus apply_group(const SignalDictionary& dictionary, uint8_t frame_dict_id,
                             uint8_t frame_topic_id, uint16_t reported_age_ms, uint16_t present,
                             const float* values_by_slot, uint32_t now_ms);

    // Records that a frame arrived, for the screen-level "nothing at all is arriving"
    // badge. It is NOT what decides whether a widget shows a value; see the comment at the
    // top of this file.
    void note_frame(uint32_t now_ms);

    bool has_seen_frame() const {
        return frame_seen_;
    }

    uint32_t last_frame_ms() const {
        return last_frame_ms_;
    }

    uint32_t elapsed_since_frame_ms(uint32_t now_ms) const;

    const GroupState& group_state(uint8_t group_index) const;

    // Reported age plus locally elapsed time since that report, saturating at
    // AGE_MS_SATURATED. A group never updated, or last reported stale, reads as
    // AGE_MS_STALE_UNKNOWN.
    uint16_t effective_age_ms(uint8_t group_index, uint32_t now_ms) const;

    // True when this group's effective age exceeds `max_age_ms`, or when the group has never
    // been heard from. The primitive; what a receiver renders by is the overload below.
    bool group_is_stale(uint8_t group_index, uint16_t max_age_ms, uint32_t now_ms) const;

    // THE RULE A RECEIVER RENDERS BY (invariant 2, D-084). A group is stale once its effective
    // age exceeds the smallest max_age_ms its members declare, the dictionary's
    // group_max_age_ms(), and then every member is invalid together. It is stale too while the
    // sender has been silent for longer than the silence limit, when one is set.
    bool group_is_stale(const SignalDictionary& dictionary, uint8_t group_index,
                        uint32_t now_ms) const;

    // A slot's value may be shown: an active slot of the dictionary, with a value that arrived
    // and is not the NaN "acquisition failed" sentinel, whose group is not stale by the rule
    // above. The one test a Gauge's interpreter and a Bridge's event both apply.
    bool slot_is_fresh(const SignalDictionary& dictionary, uint8_t slot, uint32_t now_ms) const;

    // A sender silent for longer than this makes every group stale at once, whatever the
    // groups' own ages (step 4b's exit: a switched-off Hub shows no data within 500 ms). Zero,
    // the default, sets no limit. Counted from note_frame(), so it applies once a frame was
    // seen; before that every group is stale anyway, as never heard.
    void set_silence_limit_ms(uint32_t limit_ms) {
        silence_limit_ms_ = limit_ms;
    }

    bool sender_silent(uint32_t now_ms) const;

    bool has_value_for_slot(uint8_t slot) const;

    // The last value received for `slot`. Meaningless unless has_value_for_slot(), and
    // saying nothing about whether it is still FRESH - that is group_is_stale()'s job, and
    // keeping the two separate is what stops a caller from reading one without the other.
    float value_for_slot(uint8_t slot) const;

private:
    bool frame_seen_ = false;
    uint32_t last_frame_ms_ = 0;
    uint32_t silence_limit_ms_ = 0;
    GroupState groups_[MAX_ACQUISITION_GROUPS];
    GroupState invalid_group_;
    bool slot_has_value_[MAX_SLOTS_PER_TOPIC] = {};
    float slot_value_[MAX_SLOTS_PER_TOPIC] = {};
};

}  // namespace gauge_ui
}  // namespace obduck
