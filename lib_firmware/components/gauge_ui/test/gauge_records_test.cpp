// What a Gauge remembers between plans (records.hpp): warning with hysteresis, peak hold, and
// the strip, gforce and xy histories, each on its own and on an injected clock.
// gauge_channels_test drives the same classes through the interpreter.

#include "obduck/gauge_ui/records.hpp"
#include "obduck_test.hpp"

#include <cmath>
#include <cstdint>

using namespace obduck::gauge_ui;

namespace {

Channel scale(float minimum, float maximum) {
    Channel channel;
    channel.minimum = minimum;
    channel.maximum = maximum;
    return channel;
}

Channel with_hi(float minimum, float maximum, float warn_hi) {
    Channel channel = scale(minimum, maximum);
    channel.has_warn_hi = true;
    channel.warn_hi = warn_hi;
    return channel;
}

bool close_to(float actual, float expected) {
    return std::fabs(actual - expected) < 1e-4f;
}

}  // namespace

OBDUCK_TEST(warning_enters_past_warn_hi_and_clears_two_percent_of_the_span_inside_it) {
    // A 0 to 200 scale: 2 % of the span is 4.
    const Channel thresholds = with_hi(0.0f, 200.0f, 150.0f);
    Warning warning;
    OBDUCK_CHECK(!warning.update(thresholds, 150.0f, 0));
    OBDUCK_CHECK(!warning.active());  // equal to the threshold has not passed it

    OBDUCK_CHECK(warning.update(thresholds, 150.5f, 100));
    OBDUCK_CHECK(warning.active());
    OBDUCK_CHECK_EQ(warning.since_ms(), 100u);

    // Back inside, but not by 4: still warning, and not entered again.
    OBDUCK_CHECK(!warning.update(thresholds, 149.0f, 200));
    OBDUCK_CHECK(!warning.update(thresholds, 146.5f, 300));
    OBDUCK_CHECK(warning.active());
    OBDUCK_CHECK_EQ(warning.since_ms(), 100u);

    OBDUCK_CHECK(!warning.update(thresholds, 146.0f, 400));
    OBDUCK_CHECK(!warning.active());

    // Entering again is a new warning, with its own start.
    OBDUCK_CHECK(warning.update(thresholds, 160.0f, 500));
    OBDUCK_CHECK_EQ(warning.since_ms(), 500u);
}

OBDUCK_TEST(warning_low_is_the_mirror_of_warning_high) {
    Channel thresholds = scale(-1.0f, 2.0f);
    thresholds.has_warn_lo = true;
    thresholds.warn_lo = -0.5f;
    Warning warning;
    OBDUCK_CHECK(!warning.update(thresholds, -0.5f, 0));
    OBDUCK_CHECK(warning.update(thresholds, -0.6f, 10));
    // 2 % of a span of 3 is 0.06: -0.45 is inside by only 0.05.
    OBDUCK_CHECK(!warning.update(thresholds, -0.45f, 20));
    OBDUCK_CHECK(warning.active());
    OBDUCK_CHECK(!warning.update(thresholds, -0.43f, 30));
    OBDUCK_CHECK(!warning.active());
}

OBDUCK_TEST(warning_passing_to_the_other_threshold_is_entering_again) {
    // Thresholds closer together than the hysteresis: leaving one lands past the other.
    Channel thresholds = scale(0.0f, 100.0f);
    thresholds.has_warn_lo = true;
    thresholds.warn_lo = 40.0f;
    thresholds.has_warn_hi = true;
    thresholds.warn_hi = 41.0f;
    Warning warning;
    OBDUCK_CHECK(warning.update(thresholds, 50.0f, 0));
    OBDUCK_CHECK(warning.update(thresholds, 30.0f, 10));
    OBDUCK_CHECK(warning.active());
    OBDUCK_CHECK_EQ(warning.since_ms(), 10u);
}

OBDUCK_TEST(a_channel_with_no_thresholds_never_warns) {
    const Channel thresholds = scale(0.0f, 100.0f);
    Warning warning;
    OBDUCK_CHECK(!warning.update(thresholds, 1000.0f, 0));
    OBDUCK_CHECK(!warning.update(thresholds, -1000.0f, 0));
    OBDUCK_CHECK(!warning.active());
}

OBDUCK_TEST(scale_end_includes_both_ends) {
    const Channel channel = scale(-1.0f, 2.0f);
    OBDUCK_CHECK(scale_end(channel, -1.0f) == ScaleEnd::INSIDE);
    OBDUCK_CHECK(scale_end(channel, 2.0f) == ScaleEnd::INSIDE);
    OBDUCK_CHECK(scale_end(channel, -1.01f) == ScaleEnd::BELOW);
    OBDUCK_CHECK(scale_end(channel, 2.01f) == ScaleEnd::ABOVE);
}

OBDUCK_TEST(a_peak_holds_the_highest_value_offered_until_reset) {
    PeakHold peak;
    OBDUCK_CHECK(!peak.held());
    OBDUCK_CHECK(peak.offer(-3.0f));
    OBDUCK_CHECK(peak.held());
    OBDUCK_CHECK(peak.offer(5.0f));
    OBDUCK_CHECK(!peak.offer(4.0f));
    OBDUCK_CHECK(!peak.offer(5.0f));
    OBDUCK_CHECK(close_to(peak.value(), 5.0f));
    peak.reset();
    OBDUCK_CHECK(!peak.held());
    OBDUCK_CHECK(peak.offer(1.0f));
    OBDUCK_CHECK(close_to(peak.value(), 1.0f));
}

OBDUCK_TEST(param_sets_the_strip_window_and_the_gforce_trail) {
    OBDUCK_CHECK_EQ(strip_window_ms(0), 30000u);
    OBDUCK_CHECK_EQ(strip_window_ms(10), 10000u);
    OBDUCK_CHECK_EQ(strip_window_ms(300), 300000u);
    // Outside the range display_bundle refuses: clamped, never trusted.
    OBDUCK_CHECK_EQ(strip_window_ms(5), 10000u);
    OBDUCK_CHECK_EQ(strip_window_ms(1000), 300000u);

    OBDUCK_CHECK_EQ(static_cast<unsigned>(gforce_trail_length(0)), 8u);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(gforce_trail_length(4)), 4u);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(gforce_trail_length(16)), 16u);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(gforce_trail_length(2)), 4u);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(gforce_trail_length(40)), 16u);
}

OBDUCK_TEST(a_strip_takes_60_samples_over_its_window_on_its_own_clock) {
    // 30 s over 60 samples: one every 500 ms, however often the plan runs.
    StripHistory strip;
    strip.reset(strip_window_ms(0));
    for (std::size_t index = 0; index < STRIP_SAMPLES; index++) {
        OBDUCK_CHECK(std::isnan(strip.sample(index)));
    }

    OBDUCK_CHECK_EQ(strip.advance(1000, true, 1.0f), static_cast<std::size_t>(1));
    OBDUCK_CHECK_EQ(strip.advance(1100, true, 2.0f), static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(strip.advance(1499, true, 3.0f), static_cast<std::size_t>(0));
    const uint32_t revision = strip.revision();
    OBDUCK_CHECK_EQ(strip.advance(1500, true, 4.0f), static_cast<std::size_t>(1));
    OBDUCK_CHECK(strip.revision() != revision);

    OBDUCK_CHECK(close_to(strip.sample(STRIP_SAMPLES - 1), 4.0f));
    OBDUCK_CHECK(close_to(strip.sample(STRIP_SAMPLES - 2), 1.0f));
    OBDUCK_CHECK(std::isnan(strip.sample(STRIP_SAMPLES - 3)));
}

OBDUCK_TEST(a_strip_sample_taken_without_a_value_is_a_gap_never_a_repeat) {
    StripHistory strip;
    strip.reset(strip_window_ms(10));  // one sample every 166.7 ms
    strip.advance(0, true, 5.0f);
    strip.advance(167, false, 0.0f);
    strip.advance(334, true, 6.0f);
    OBDUCK_CHECK(close_to(strip.sample(STRIP_SAMPLES - 3), 5.0f));
    OBDUCK_CHECK(std::isnan(strip.sample(STRIP_SAMPLES - 2)));
    OBDUCK_CHECK(close_to(strip.sample(STRIP_SAMPLES - 1), 6.0f));
}

OBDUCK_TEST(a_late_plan_fills_the_samples_it_missed_with_gaps) {
    StripHistory strip;
    strip.reset(strip_window_ms(0));
    strip.advance(0, true, 1.0f);
    // Three periods late: samples at 500 and 1000 were never read, 1500 is now.
    OBDUCK_CHECK_EQ(strip.advance(1600, true, 2.0f), static_cast<std::size_t>(3));
    OBDUCK_CHECK(close_to(strip.sample(STRIP_SAMPLES - 1), 2.0f));
    OBDUCK_CHECK(std::isnan(strip.sample(STRIP_SAMPLES - 2)));
    OBDUCK_CHECK(std::isnan(strip.sample(STRIP_SAMPLES - 3)));
    OBDUCK_CHECK(close_to(strip.sample(STRIP_SAMPLES - 4), 1.0f));

    // Longer than the window: everything but the newest is a gap.
    strip.advance(100000, true, 3.0f);
    OBDUCK_CHECK(close_to(strip.sample(STRIP_SAMPLES - 1), 3.0f));
    for (std::size_t index = 0; index + 1 < STRIP_SAMPLES; index++) {
        OBDUCK_CHECK(std::isnan(strip.sample(index)));
    }
}

OBDUCK_TEST(a_strip_keeps_its_cadence_across_many_windows_and_a_clock_wrap) {
    // Started just before the 32-bit millisecond clock wraps, and run for 25 windows of 10 s:
    // exactly 60 samples per window, none lost or doubled at the wrap.
    StripHistory strip;
    strip.reset(strip_window_ms(10));
    const uint32_t start = 0xFFFFFFFFu - 4000u;
    std::size_t taken = 0;
    for (uint32_t elapsed = 0; elapsed <= 250000u; elapsed += 20u) {
        taken += strip.advance(start + elapsed, true, static_cast<float>(elapsed));
    }
    OBDUCK_CHECK_EQ(taken, static_cast<std::size_t>(25u * STRIP_SAMPLES + 1u));
    OBDUCK_CHECK(close_to(strip.sample(STRIP_SAMPLES - 1), 250000.0f));
    OBDUCK_CHECK(!std::isnan(strip.sample(0)));
}

OBDUCK_TEST(a_gforce_trail_keeps_its_length_and_moves_only_when_the_dot_does) {
    GforceHistory gforce;
    gforce.reset(gforce_trail_length(4));
    OBDUCK_CHECK_EQ(static_cast<unsigned>(gforce.trail_length()), 4u);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(gforce.trail_count()), 0u);

    for (int step = 0; step < 6; step++) {
        gforce.offer(0.1f * static_cast<float>(step), 0.0f, 0.05f, 0.05f);
    }
    OBDUCK_CHECK_EQ(static_cast<unsigned>(gforce.trail_count()), 4u);
    OBDUCK_CHECK(close_to(gforce.trail(0).x, 0.2f));
    OBDUCK_CHECK(close_to(gforce.trail(3).x, 0.5f));

    // A move under both epsilons, inside the envelope, is not a new trail point.
    const uint32_t revision = gforce.revision();
    gforce.offer(0.48f, 0.01f, 0.05f, 0.05f);
    OBDUCK_CHECK(close_to(gforce.trail(3).x, 0.5f));
    OBDUCK_CHECK_EQ(gforce.revision(), revision);

    gforce.drop_trail();
    OBDUCK_CHECK_EQ(static_cast<unsigned>(gforce.trail_count()), 0u);
    OBDUCK_CHECK(std::isnan(gforce.trail(0).x));
}

OBDUCK_TEST(the_gforce_envelope_holds_the_peak_in_each_of_12_directions) {
    // Direction 0 is +y, counted clockwise towards +x, as tools/gauge_gen draws the envelope.
    OBDUCK_CHECK_EQ(GforceHistory::direction_of(0.0f, 1.0f), static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(GforceHistory::direction_of(1.0f, 0.0f), static_cast<std::size_t>(3));
    OBDUCK_CHECK_EQ(GforceHistory::direction_of(0.0f, -1.0f), static_cast<std::size_t>(6));
    OBDUCK_CHECK_EQ(GforceHistory::direction_of(-1.0f, 0.0f), static_cast<std::size_t>(9));
    // 14 degrees off +y is still direction 0; 16 degrees is direction 1; -16 is 11.
    const float radians_14 = 14.0f / 57.29578f;
    const float radians_16 = 16.0f / 57.29578f;
    OBDUCK_CHECK_EQ(GforceHistory::direction_of(std::sin(radians_14), std::cos(radians_14)),
                    static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(GforceHistory::direction_of(std::sin(radians_16), std::cos(radians_16)),
                    static_cast<std::size_t>(1));
    OBDUCK_CHECK_EQ(GforceHistory::direction_of(-std::sin(radians_16), std::cos(radians_16)),
                    static_cast<std::size_t>(11));

    GforceHistory gforce;
    gforce.reset(gforce_trail_length(0));
    gforce.offer(0.6f, 0.8f, 0.0f, 0.0f);  // magnitude 1.0, 36.9 degrees: direction 1
    gforce.offer(0.3f, 0.4f, 0.0f, 0.0f);  // smaller, same direction
    gforce.offer(-1.2f, 0.0f, 0.0f, 0.0f);
    OBDUCK_CHECK(close_to(gforce.envelope(1), 1.0f));
    OBDUCK_CHECK(close_to(gforce.envelope(9), 1.2f));
    OBDUCK_CHECK(close_to(gforce.envelope(0), 0.0f));

    // A record: dropping the trail leaves it. Only a reset of the peaks clears it.
    gforce.drop_trail();
    OBDUCK_CHECK(close_to(gforce.envelope(1), 1.0f));
    gforce.reset_envelope();
    for (std::size_t direction = 0; direction < GFORCE_DIRECTIONS; direction++) {
        OBDUCK_CHECK(close_to(gforce.envelope(direction), 0.0f));
    }
}

OBDUCK_TEST(xy_bins_lie_along_the_x_scale_and_an_x_beyond_it_is_on_none) {
    const Channel x = scale(0.0f, 5000.0f);  // 100 per bin
    OBDUCK_CHECK_EQ(XyTrace::bin_of(x, 0.0f), static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(XyTrace::bin_of(x, 49.0f), static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(XyTrace::bin_of(x, 51.0f), static_cast<std::size_t>(1));
    OBDUCK_CHECK_EQ(XyTrace::bin_of(x, 5000.0f), static_cast<std::size_t>(50));
    OBDUCK_CHECK_EQ(XyTrace::bin_of(x, 5000.5f), XY_BINS);
    OBDUCK_CHECK_EQ(XyTrace::bin_of(x, -0.5f), XY_BINS);
    OBDUCK_CHECK_EQ(XyTrace::bin_of(x, NAN), XY_BINS);
    OBDUCK_CHECK(close_to(XyTrace::bin_x(x, 0), 0.0f));
    OBDUCK_CHECK(close_to(XyTrace::bin_x(x, 25), 2500.0f));
    OBDUCK_CHECK(close_to(XyTrace::bin_x(x, 50), 5000.0f));
}

OBDUCK_TEST(an_xy_bin_holds_the_latest_y_and_clears_10_s_after_its_last_refresh) {
    const Channel x = scale(0.0f, 5000.0f);
    XyTrace trace;
    trace.reset();
    trace.offer(x, 1000.0f, 0.5f, 0.0f, 0);
    trace.offer(x, 1010.0f, 0.7f, 0.0f, 100);  // the same bin: the latest y wins
    OBDUCK_CHECK(trace.filled(10));
    OBDUCK_CHECK(close_to(trace.y(10), 0.7f));
    trace.offer(x, 3000.0f, 1.2f, 0.0f, 5000);

    trace.expire(10099);
    OBDUCK_CHECK(trace.filled(10));
    trace.expire(10100);
    OBDUCK_CHECK(!trace.filled(10));
    OBDUCK_CHECK(std::isnan(trace.y(10)));
    OBDUCK_CHECK(trace.filled(30));
    trace.expire(15000);
    OBDUCK_CHECK(!trace.filled(30));
}

OBDUCK_TEST(an_xy_bin_change_under_epsilon_refreshes_the_bin_but_keeps_what_was_painted) {
    const Channel x = scale(0.0f, 5000.0f);
    XyTrace trace;
    trace.reset();
    trace.offer(x, 1000.0f, 0.50f, 0.1f, 0);
    const uint32_t revision = trace.revision();
    trace.offer(x, 1000.0f, 0.55f, 0.1f, 9000);
    OBDUCK_CHECK(close_to(trace.y(10), 0.50f));
    OBDUCK_CHECK_EQ(trace.revision(), revision);
    // Refreshed at 9000, so still there at 12000.
    trace.expire(12000);
    OBDUCK_CHECK(trace.filled(10));
    trace.offer(x, 1000.0f, 0.65f, 0.1f, 12000);
    OBDUCK_CHECK(close_to(trace.y(10), 0.65f));
    OBDUCK_CHECK(trace.revision() != revision);

    trace.clear();
    for (std::size_t bin = 0; bin < XY_BINS; bin++) {
        OBDUCK_CHECK(!trace.filled(bin));
    }
}
