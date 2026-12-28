#include "obduck/gauge_ui/records.hpp"

#include <cmath>

namespace obduck {
namespace gauge_ui {
namespace {

constexpr float DEGREES_PER_RADIAN = 57.29577951308232f;
constexpr float DEGREES_PER_DIRECTION = 360.0f / static_cast<float>(GFORCE_DIRECTIONS);

}  // namespace

bool values_differ(float previous, float current, float epsilon) {
    if (std::isnan(previous) != std::isnan(current)) {
        return true;
    }
    if (std::isnan(previous) && std::isnan(current)) {
        return false;
    }
    const float difference = std::fabs(previous - current);
    if (epsilon <= 0.0f) {
        return difference != 0.0f;
    }
    return difference >= epsilon;
}

uint32_t strip_window_ms(uint16_t param) {
    uint16_t seconds = param;
    if (seconds == 0) {
        seconds = STRIP_WINDOW_DEFAULT_S;
    } else if (seconds < STRIP_WINDOW_MIN_S) {
        seconds = STRIP_WINDOW_MIN_S;
    } else if (seconds > STRIP_WINDOW_MAX_S) {
        seconds = STRIP_WINDOW_MAX_S;
    }
    return static_cast<uint32_t>(seconds) * 1000u;
}

uint8_t gforce_trail_length(uint16_t param) {
    if (param == 0) {
        return GFORCE_TRAIL_DEFAULT;
    }
    if (param < GFORCE_TRAIL_MIN) {
        return GFORCE_TRAIL_MIN;
    }
    if (param > GFORCE_TRAIL_MAX) {
        return GFORCE_TRAIL_MAX;
    }
    return static_cast<uint8_t>(param);
}

ScaleEnd scale_end(const Channel& channel, float value) {
    if (value < channel.minimum) {
        return ScaleEnd::BELOW;
    }
    if (value > channel.maximum) {
        return ScaleEnd::ABOVE;
    }
    return ScaleEnd::INSIDE;
}

void Warning::clear() {
    side_ = Side::NONE;
    since_ms_ = 0;
}

bool Warning::update(const Channel& thresholds, float value, uint32_t now_ms) {
    const float hysteresis = WARNING_HYSTERESIS_OF_SPAN * (thresholds.maximum - thresholds.minimum);

    // Leaving: back inside the threshold it passed, by the hysteresis.
    if (side_ == Side::HIGH &&
        (!thresholds.has_warn_hi || value <= thresholds.warn_hi - hysteresis)) {
        side_ = Side::NONE;
    }
    if (side_ == Side::LOW &&
        (!thresholds.has_warn_lo || value >= thresholds.warn_lo + hysteresis)) {
        side_ = Side::NONE;
    }

    // Entering: past a threshold, strictly. A value equal to the threshold has not passed it.
    Side next = side_;
    if (thresholds.has_warn_hi && value > thresholds.warn_hi) {
        next = Side::HIGH;
    } else if (thresholds.has_warn_lo && value < thresholds.warn_lo) {
        next = Side::LOW;
    }
    if (next == side_ || next == Side::NONE) {
        return false;
    }
    side_ = next;
    since_ms_ = now_ms;
    return true;
}

bool PeakHold::offer(float value) {
    if (held_ && !(value > value_)) {
        return false;
    }
    held_ = true;
    value_ = value;
    return true;
}

void StripHistory::reset(uint32_t window_ms) {
    for (std::size_t index = 0; index < STRIP_SAMPLES; index++) {
        samples_[index] = NAN;
    }
    next_ = 0;
    started_ = false;
    window_ms_ = window_ms == 0 ? strip_window_ms(0) : window_ms;
    period_start_ms_ = 0;
    taken_in_period_ = 0;
    revision_ = 0;
}

std::size_t StripHistory::advance(uint32_t now_ms, bool has_value, float value) {
    if (!started_) {
        // The first sample falls on the first plan after power-on or a new layout.
        started_ = true;
        period_start_ms_ = now_ms;
        taken_in_period_ = 0;
    }

    // Once a period's 60 samples are taken, the next period starts a sample period ahead of
    // the last one: until then nothing more is due.
    if (static_cast<int32_t>(now_ms - period_start_ms_) < 0) {
        return 0;
    }

    // Samples 0 .. due - 1 of this period have fallen by now.
    const uint32_t elapsed = now_ms - period_start_ms_;
    const uint64_t due = static_cast<uint64_t>(elapsed) * STRIP_SAMPLES / window_ms_ + 1u;
    if (due <= taken_in_period_) {
        return 0;
    }
    const uint64_t missing = due - taken_in_period_;

    // Each missed sample is a gap: nothing was read at that moment. Only the last, which falls
    // now, takes the current value. More than a buffer's worth leaves only gaps and that one.
    const uint64_t writes = missing < STRIP_SAMPLES ? missing : STRIP_SAMPLES;
    for (uint64_t write = 0; write < writes; write++) {
        const bool last = write + 1u == writes;
        samples_[next_] = last && has_value ? value : NAN;
        next_ = static_cast<uint8_t>((next_ + 1u) % STRIP_SAMPLES);
    }

    // Whole periods move the period's start on by a window each, so elapsed stays small.
    const uint64_t taken = taken_in_period_ + missing;
    const uint64_t periods = taken / STRIP_SAMPLES;
    period_start_ms_ += static_cast<uint32_t>(periods * window_ms_);
    taken_in_period_ = static_cast<uint32_t>(taken % STRIP_SAMPLES);
    revision_++;
    return static_cast<std::size_t>(missing);
}

float StripHistory::sample(std::size_t index) const {
    if (index >= STRIP_SAMPLES) {
        return NAN;
    }
    return samples_[(next_ + index) % STRIP_SAMPLES];
}

void GforceHistory::reset(uint8_t trail_length) {
    length_ = trail_length == 0 ? 1 : trail_length;
    if (length_ > GFORCE_TRAIL_MAX) {
        length_ = GFORCE_TRAIL_MAX;
    }
    for (std::size_t index = 0; index < GFORCE_TRAIL_MAX; index++) {
        trail_x_[index] = 0.0f;
        trail_y_[index] = 0.0f;
    }
    for (std::size_t direction = 0; direction < GFORCE_DIRECTIONS; direction++) {
        envelope_[direction] = 0.0f;
    }
    count_ = 0;
    next_ = 0;
    revision_ = 0;
}

void GforceHistory::offer(float x, float y, float epsilon_x, float epsilon_y) {
    bool changed = false;

    const float magnitude = std::sqrt(x * x + y * y);
    const std::size_t direction = direction_of(x, y);
    if (magnitude > envelope_[direction]) {
        envelope_[direction] = magnitude;
        changed = true;
    }

    const uint8_t newest = static_cast<uint8_t>((next_ + length_ - 1u) % length_);
    const bool moved = count_ == 0 || values_differ(trail_x_[newest], x, epsilon_x) ||
                       values_differ(trail_y_[newest], y, epsilon_y);
    if (moved) {
        trail_x_[next_] = x;
        trail_y_[next_] = y;
        next_ = static_cast<uint8_t>((next_ + 1u) % length_);
        if (count_ < length_) {
            count_++;
        }
        changed = true;
    }

    if (changed) {
        revision_++;
    }
}

void GforceHistory::drop_trail() {
    if (count_ == 0) {
        return;
    }
    count_ = 0;
    next_ = 0;
    revision_++;
}

void GforceHistory::reset_envelope() {
    bool changed = false;
    for (std::size_t direction = 0; direction < GFORCE_DIRECTIONS; direction++) {
        if (envelope_[direction] != 0.0f) {
            envelope_[direction] = 0.0f;
            changed = true;
        }
    }
    if (changed) {
        revision_++;
    }
}

ReferencePoint GforceHistory::trail(uint8_t index) const {
    ReferencePoint point;
    if (index >= count_) {
        point.x = NAN;
        point.y = NAN;
        return point;
    }
    const uint8_t oldest = static_cast<uint8_t>((next_ + length_ - count_) % length_);
    const uint8_t at = static_cast<uint8_t>((oldest + index) % length_);
    point.x = trail_x_[at];
    point.y = trail_y_[at];
    return point;
}

float GforceHistory::envelope(std::size_t direction) const {
    return direction < GFORCE_DIRECTIONS ? envelope_[direction] : 0.0f;
}

std::size_t GforceHistory::direction_of(float x, float y) {
    if (x == 0.0f && y == 0.0f) {
        return 0;
    }
    // Clockwise from +y towards +x.
    float degrees = std::atan2(x, y) * DEGREES_PER_RADIAN;
    if (degrees < 0.0f) {
        degrees += 360.0f;
    }
    const std::size_t direction =
        static_cast<std::size_t>(std::floor((degrees + DEGREES_PER_DIRECTION / 2.0f) /
                                            DEGREES_PER_DIRECTION));
    return direction % GFORCE_DIRECTIONS;
}

void XyTrace::reset() {
    for (std::size_t bin = 0; bin < XY_BINS; bin++) {
        y_[bin] = NAN;
        refreshed_ms_[bin] = 0;
    }
    revision_ = 0;
}

void XyTrace::clear() {
    bool changed = false;
    for (std::size_t bin = 0; bin < XY_BINS; bin++) {
        if (!std::isnan(y_[bin])) {
            y_[bin] = NAN;
            changed = true;
        }
    }
    if (changed) {
        revision_++;
    }
}

void XyTrace::offer(const Channel& x_channel, float x, float y, float epsilon_y,
                    uint32_t now_ms) {
    const std::size_t bin = bin_of(x_channel, x);
    if (bin >= XY_BINS || !std::isfinite(y)) {
        return;
    }
    if (std::isnan(y_[bin]) || values_differ(y_[bin], y, epsilon_y)) {
        y_[bin] = y;
        revision_++;
    }
    refreshed_ms_[bin] = now_ms;
}

void XyTrace::expire(uint32_t now_ms) {
    bool changed = false;
    for (std::size_t bin = 0; bin < XY_BINS; bin++) {
        if (!std::isnan(y_[bin]) && now_ms - refreshed_ms_[bin] >= XY_BIN_LIFETIME_MS) {
            y_[bin] = NAN;
            changed = true;
        }
    }
    if (changed) {
        revision_++;
    }
}

bool XyTrace::filled(std::size_t bin) const {
    return bin < XY_BINS && !std::isnan(y_[bin]);
}

float XyTrace::y(std::size_t bin) const {
    return bin < XY_BINS ? y_[bin] : NAN;
}

float XyTrace::bin_x(const Channel& x_channel, std::size_t bin) {
    return x_channel.minimum + (x_channel.maximum - x_channel.minimum) *
                                   static_cast<float>(bin) / static_cast<float>(XY_BINS - 1u);
}

std::size_t XyTrace::bin_of(const Channel& x_channel, float x) {
    if (!std::isfinite(x) || x < x_channel.minimum || x > x_channel.maximum ||
        !(x_channel.maximum > x_channel.minimum)) {
        return XY_BINS;
    }
    const float position = (x - x_channel.minimum) / (x_channel.maximum - x_channel.minimum) *
                           static_cast<float>(XY_BINS - 1u);
    std::size_t bin = static_cast<std::size_t>(std::floor(position + 0.5f));
    if (bin >= XY_BINS) {
        bin = XY_BINS - 1u;
    }
    return bin;
}

}  // namespace gauge_ui
}  // namespace obduck
