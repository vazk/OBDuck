#pragma once

// What a Gauge remembers between plans (D-100): a channel's warning and peak hold, and the
// histories of `strip`, `gforce` and `xy`.
//
// All of it is the Gauge's own. Nothing here is stored, sent or configured: the windows and
// lengths come from a widget's `param`, the rest are the compiled defaults below
// (docs/18-gauge-styles.md "The nine kinds" and "States").
//
// TWO KINDS OF THING, WITH OPPOSITE RULES FOR NO_DATA (invariant 2):
//
//   Readings show what the signal is NOW: a gforce trail, an xy live trace. They are dropped
//   the moment the widget is not VALUE, and a new reading starts them again.
//
//   Records show what the signal WAS: a peak, a gforce peak envelope, a strip's plotted
//   samples. They stay during NO_DATA, because a record is not a claim about the present.
//   A strip sample taken while the channel is not VALUE is a gap, never a repeat of the last
//   value.
//
// Every class is a fixed-size value with no allocation, so the interpreter reserves one for
// every widget of a layout at boot (D-092). The history classes have no constructor so they
// can share storage in a union; reset() is what gives them a state, and the interpreter calls
// it for each widget before the first plan.

#include "obduck/gauge_ui/layout.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace gauge_ui {

// A channel leaves warning once its value is back inside the threshold by this fraction of
// its scale span (docs/18: compiled default T1).
constexpr float WARNING_HYSTERESIS_OF_SPAN = 0.02f;
// How long the edge band blinks after a channel enters warning. The renderer blinks; the
// interpreter only says when the warning began.
constexpr uint32_t WARNING_BLINK_MS = 3000;

constexpr std::size_t STRIP_SAMPLES = 60;
constexpr uint16_t STRIP_WINDOW_DEFAULT_S = 30;
constexpr uint16_t STRIP_WINDOW_MIN_S = 10;
constexpr uint16_t STRIP_WINDOW_MAX_S = 300;

constexpr uint8_t GFORCE_TRAIL_DEFAULT = 8;
constexpr uint8_t GFORCE_TRAIL_MIN = 4;
constexpr uint8_t GFORCE_TRAIL_MAX = 16;
constexpr std::size_t GFORCE_DIRECTIONS = 12;

constexpr std::size_t XY_BINS = 51;
constexpr uint32_t XY_BIN_LIFETIME_MS = 10000;

// D-067's repaint rule: true when `current` differs from `previous` by at least `epsilon`
// (any difference when epsilon is 0), or one is NaN and the other is not.
bool values_differ(float previous, float current, float epsilon);

// A strip's window from its `param`: 0 is the default 30 s, else 10 to 300 s. A value outside
// that range, which display_bundle refuses (PARAM_INVALID), is clamped rather than trusted.
uint32_t strip_window_ms(uint16_t param);

// A gforce trail's length from its `param`: 0 is the default 8, else 4 to 16, clamped.
uint8_t gforce_trail_length(uint16_t param);

// Where a value lies against its scale. The scale includes both ends (docs/14), so a value
// equal to an end is INSIDE.
enum class ScaleEnd : uint8_t {
    INSIDE = 0,
    BELOW = 1,
    ABOVE = 2
};

ScaleEnd scale_end(const Channel& channel, float value);

// One channel's warning, with hysteresis. A channel enters warning when its value passes
// warn_lo or warn_hi, and leaves once it is back inside that threshold by
// WARNING_HYSTERESIS_OF_SPAN of the scale span.
class Warning {
public:
    void clear();

    // Judges `value` against the thresholds and scale of `thresholds`, which is the channel
    // itself, or for `columns` its widget's channel 0. Returns true when this call entered
    // warning, from not being in it or from the other threshold.
    bool update(const Channel& thresholds, float value, uint32_t now_ms);

    bool active() const {
        return side_ != Side::NONE;
    }

    // When the current warning began. Meaningless unless active().
    uint32_t since_ms() const {
        return since_ms_;
    }

private:
    enum class Side : uint8_t {
        NONE = 0,
        LOW = 1,
        HIGH = 2
    };

    Side side_ = Side::NONE;
    uint32_t since_ms_ = 0;
};

// The highest value a channel has shown since power-on or the last "reset peaks". A record:
// it stays during NO_DATA, and it is never stored.
class PeakHold {
public:
    void reset() {
        held_ = false;
        value_ = 0.0f;
    }

    // Offers a fresh value. Returns true when the peak changed.
    bool offer(float value);

    bool held() const {
        return held_;
    }

    float value() const {
        return value_;
    }

private:
    bool held_ = false;
    float value_ = 0.0f;
};

// A strip's 60 samples over its window, taken on the Gauge's own clock: sample k of a period
// falls at the period's start plus k window/60. Each sample is the latest value if the channel
// is VALUE at that moment, else a gap (NaN). A plan that comes late takes the samples it
// missed as gaps and only the last one from the current value, so no value is ever repeated
// into a moment it was not read at.
class StripHistory {
public:
    void reset(uint32_t window_ms);

    // Takes every sample due by `now_ms`. `value` is read only when `has_value`. Returns the
    // number of samples taken.
    std::size_t advance(uint32_t now_ms, bool has_value, float value);

    // Sample `index`, 0 the oldest and STRIP_SAMPLES - 1 the newest. NaN is a gap, and a strip
    // that has not run for a whole window is gaps before its first sample.
    float sample(std::size_t index) const;

    uint32_t window_ms() const {
        return window_ms_;
    }

    // Changes whenever a sample is taken.
    uint32_t revision() const {
        return revision_;
    }

private:
    float samples_[STRIP_SAMPLES];
    // Where the next sample is written; the oldest sample is here too.
    uint8_t next_;
    bool started_;
    uint32_t window_ms_;
    // The start of the current 60-sample period, and how many of its samples are taken. The
    // period moves on by one window every 60 samples, so the elapsed time never wraps.
    uint32_t period_start_ms_;
    uint32_t taken_in_period_;
    uint32_t revision_;
};

// A gforce dot's trail and its peak envelope. Channel 0 is lateral (x), channel 1 is
// longitudinal (y), both in the display unit.
//
// The trail is the last `length` dot positions, a new one each time the dot moves by its
// channels' dirty_epsilon: exactly the change that repaints the dot (docs/18: "the dot, the
// oldest and newest trail segment"). It is a reading, dropped whenever the widget is not VALUE.
//
// The envelope is the largest magnitude seen in each of 12 directions. Direction d is centred
// on d x 30 degrees, measured clockwise from +y towards +x (tools/gauge_gen draws it so), and
// covers 15 degrees either side. It is a record: it stays during NO_DATA and is reset with the
// peaks.
class GforceHistory {
public:
    void reset(uint8_t trail_length);

    // A fresh reading: updates the envelope, and appends to the trail when the dot moved.
    void offer(float x, float y, float epsilon_x, float epsilon_y);

    void drop_trail();
    void reset_envelope();

    uint8_t trail_length() const {
        return length_;
    }
    uint8_t trail_count() const {
        return count_;
    }
    // Trail point `index`, 0 the oldest and trail_count() - 1 the newest (the dot).
    ReferencePoint trail(uint8_t index) const;

    // The envelope's magnitude in `direction`, 0 where nothing has been seen.
    float envelope(std::size_t direction) const;

    static std::size_t direction_of(float x, float y);

    uint32_t revision() const {
        return revision_;
    }

private:
    // Two arrays rather than ReferencePoint, whose member initializers would keep this class
    // out of a union.
    float trail_x_[GFORCE_TRAIL_MAX];
    float trail_y_[GFORCE_TRAIL_MAX];
    float envelope_[GFORCE_DIRECTIONS];
    uint8_t length_;
    uint8_t count_;
    // Where the next point is written.
    uint8_t next_;
    uint32_t revision_;
};

// An xy live trace: 51 bins along the x channel's scale, bin i centred on
// minimum + i x span / 50, each holding the latest y seen there. A bin not refreshed for
// XY_BIN_LIFETIME_MS is cleared. An x outside its scale is on no bin: the dot shows it, the
// trace does not. The trace is a reading, cleared whenever the widget is not VALUE; the
// reference run is the bundle's and is not kept here.
class XyTrace {
public:
    // Empties every bin and starts the revision count again: the state at boot.
    void reset();

    // Empties every bin: the trace is dropped.
    void clear();

    // A fresh reading. The bin's y is replaced only when it differs from the stored one by
    // the y channel's dirty_epsilon, so what is stored is what was last painted; its refresh
    // time is renewed either way.
    void offer(const Channel& x_channel, float x, float y, float epsilon_y, uint32_t now_ms);

    // Clears every bin not refreshed for XY_BIN_LIFETIME_MS.
    void expire(uint32_t now_ms);

    bool filled(std::size_t bin) const;
    // NaN for an empty bin.
    float y(std::size_t bin) const;

    // The x a bin is centred on, in the x channel's display unit.
    static float bin_x(const Channel& x_channel, std::size_t bin);
    // The bin `x` falls in, or XY_BINS when it is outside the scale or not finite.
    static std::size_t bin_of(const Channel& x_channel, float x);

    uint32_t revision() const {
        return revision_;
    }

private:
    float y_[XY_BINS];
    uint32_t refreshed_ms_[XY_BINS];
    uint32_t revision_;
};

}  // namespace gauge_ui
}  // namespace obduck
