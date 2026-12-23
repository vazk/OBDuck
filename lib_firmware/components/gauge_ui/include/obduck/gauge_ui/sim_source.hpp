#pragma once

// A simulated signal source: acquisition groups on their declared cadence, carrying
// deterministic waveforms, with no radio, no vehicle and no RT encoding decision.
//
// This is why MVP-PLAN.md puts step 3 before the protocol bench. The display track needs
// something that behaves like the Hub's telemetry - several groups, different rates,
// per-group ages - without the radio. So the source produces the shape the interpreter
// consumes, and the adapter to the fixed RT layout (D-066) is one function (see
// rt_adapter.hpp).
//
// It is a pure function of time. Nothing reads a clock, nothing allocates, nothing is
// random: sample(t) returns the same thing for the same t, in this process and the next.
// That is what makes a rendering bug reproducible.
//
// NO VEHICLE CONSTANTS. lib_firmware/README.md forbids them in shared firmware, and a
// plausible-looking rev limit compiled in here would be exactly that. The default waveform
// is an anonymous 0..100 sweep whose period comes from the slot index. An application that
// wants a demo that looks like a car supplies its own per-signal ranges, BY NAME through
// the dictionary.
//
// set_group_enabled() is the reason this file exists in the shape it does. Holding ONE
// acquisition group while the others keep publishing is MVP-PLAN.md step 3's named hard
// case for invariant 2, and stopping the whole source - the easy case the frame timeout
// already catches - is explicitly not accepted as proof.

#include "obduck/gauge_ui/dictionary.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace gauge_ui {

enum class Waveform : uint8_t {
    SINE = 0,
    TRIANGLE = 1,
    RAMP = 2,
    SQUARE = 3,
    // Holds `min`. Useful for pinning one signal while its neighbours move.
    CONSTANT = 4
};

struct SimSlotConfig {
    float min = 0.0f;
    float max = 100.0f;
    uint32_t period_ms = 5000;
    uint32_t phase_ms = 0;
    Waveform waveform = Waveform::SINE;
};

// One acquisition group's worth of samples, in the layout the RT body uses: a 16-bit
// present bitmap and values indexed BY SLOT.
struct SampleGroup {
    // Which acquisition group produced this. Informational - SignalSnapshot derives the
    // group from the dictionary and the present bitmap, exactly as it must for a real RT
    // body, which carries no group identifier.
    uint8_t group_index = GROUP_INVALID;
    uint16_t age_ms = AGE_MS_STALE_UNKNOWN;
    uint16_t present = 0;
    float values[MAX_SLOTS_PER_TOPIC] = {};
};

// Whether a repeating "hold this group stale" window is open at `now_ms`.
//
// Each period is `period_ms - hold_ms` of normal publication followed by `hold_ms` of hold, so
// a board that has just booted shows everything working before anything goes stale. A pure
// function of time like the rest of this file, which is what lets a host test cover the demo
// schedule that a person will otherwise only ever check by watching a panel.
constexpr bool hold_window_active(uint32_t now_ms, uint32_t period_ms, uint32_t hold_ms) {
    if (period_ms == 0 || hold_ms == 0) {
        return false;
    }
    if (hold_ms >= period_ms) {
        return true;
    }
    return (now_ms % period_ms) >= (period_ms - hold_ms);
}

class SimulatedSource {
public:
    SimulatedSource() = default;

    // Binds to a dictionary and gives every active slot a default waveform. The dictionary
    // must outlive the source. Groups start enabled and due immediately.
    void attach(const SignalDictionary& dictionary);

    void detach();

    bool is_attached() const {
        return dictionary_ != nullptr;
    }

    // Configures a signal by NAME, through the dictionary (invariant 8 applies to the test
    // fixture too). Returns false when the running dictionary does not carry the name, so
    // a demo configured for a signal that is gone fails loudly.
    bool configure_signal(const char* signal_name, const SimSlotConfig& config);

    // Stops or resumes publication of one acquisition group. A disabled group is not
    // emitted at all - the frames keep flowing and simply stop mentioning it, which is the
    // failure a frame-level timeout cannot see.
    void set_group_enabled(uint8_t group_index, bool enabled);

    bool group_enabled(uint8_t group_index) const;

    // Adds a constant offset to the age this group reports, simulating the other stale
    // case: the Hub keeps carrying the group but the PID behind it stopped answering, so
    // the reported age grows past max_age_ms while frames arrive normally.
    void set_group_age_offset_ms(uint8_t group_index, uint16_t offset_ms);

    // Emits every enabled group that is due at `now_ms`, oldest cadence first, and returns
    // how many were written. Groups not yet due are not emitted, which is what makes a
    // 5 Hz group and a 50 Hz group behave differently without any scheduling code in the
    // caller.
    std::size_t sample(uint32_t now_ms, SampleGroup* out, std::size_t capacity);

    // The value this source would produce for one slot at `now_ms`, ignoring cadence.
    // Exposed so a test can assert a rendered number against the waveform that produced
    // it rather than against a copy of it.
    float value_for_slot(uint8_t slot, uint32_t now_ms) const;

private:
    const SignalDictionary* dictionary_ = nullptr;
    SimSlotConfig slots_[MAX_SLOTS_PER_TOPIC];
    bool group_enabled_[MAX_ACQUISITION_GROUPS] = {};
    uint16_t group_age_offset_ms_[MAX_ACQUISITION_GROUPS] = {};
    uint32_t group_interval_ms_[MAX_ACQUISITION_GROUPS] = {};
    uint32_t group_next_due_ms_[MAX_ACQUISITION_GROUPS] = {};
    bool group_started_[MAX_ACQUISITION_GROUPS] = {};
};

}  // namespace gauge_ui
}  // namespace obduck
