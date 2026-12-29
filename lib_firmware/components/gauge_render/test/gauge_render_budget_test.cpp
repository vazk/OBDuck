// gauge_render_budget: how many pixels the renderer asks the panel to send.
//
// The Gauge's panel link moves about 4.5 to 6 MB/s (rollout/execution/gv6-font-spike.md section 4),
// so the pixels a frame sends are its budget. This test drives the renderer through the common
// cases on the host and prints, for each, what it invalidated (the areas it handed LVGL) and what
// LVGL then flushed (after its own joins, and after the panel's even-boundary rounding, which the
// host display does as the Gauge does). It ends with a scripted run: eight widgets whose values
// change every 20 ms for 2 s, as pixels per second and as the link time those pixels cost.
//
// Each case also checks that the frame it ends on is exactly what a whole repaint draws, so a
// smaller invalidation can never leave a stale pixel.

#include "host_display.hpp"
#include "obduck_test.hpp"

#include "obduck/gauge_render/fonts.hpp"
#include "obduck/gauge_render/renderer.hpp"
#include "obduck/gauge_ui/interpreter.hpp"
#include "obduck/gauge_ui/layout.hpp"
#include "obduck/gauge_ui/records.hpp"

#include "gauge_styles_generated.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace obduck;
using gauge_render::host::PANEL_PX;
using gauge_ui::WidgetKind;
using gauge_ui::WidgetState;

namespace {

constexpr double LINK_BYTES_PER_S = 5.0e6;
constexpr uint64_t PANEL_PIXELS = static_cast<uint64_t>(PANEL_PX) * PANEL_PX;

const gauge_styles::StyleTables& rounded_ring() {
    return *gauge_styles::style_tables(1);
}

gauge_ui::GaugeStyle style_for(gauge_ui::StyleId id, uint8_t palette) {
    const gauge_styles::Palette& p = gauge_styles::style_tables(static_cast<uint8_t>(id))->palettes[palette];
    gauge_ui::GaugeStyle style;
    style.style = id;
    style.value_font = static_cast<gauge_ui::ValueFont>(p.value_font);
    style.light_face = p.light_face;
    style.colors.background_rgb = p.roles[0].rgb888;
    style.colors.foreground_rgb = p.roles[1].rgb888;
    style.colors.accent_rgb = p.roles[2].rgb888;
    style.colors.muted_rgb = p.roles[3].rgb888;
    style.colors.warning_rgb = p.roles[4].rgb888;
    style.colors.track_rgb = p.roles[5].rgb888;
    style.colors.accent2_rgb = p.roles[6].rgb888;
    return style;
}

gauge_ui::Channel channel(const char* label, float minimum, float maximum, uint8_t decimals) {
    gauge_ui::Channel ch;
    std::snprintf(ch.label, sizeof(ch.label), "%s", label);
    std::snprintf(ch.signal_name, sizeof(ch.signal_name), "%s", label);
    ch.unit = gauge_ui::DisplayUnit::BAR;
    ch.minimum = minimum;
    ch.maximum = maximum;
    ch.decimals = decimals;
    ch.dirty_epsilon = 0.0f;
    return ch;
}

gauge_ui::Channel boost() {
    gauge_ui::Channel ch = channel("BOOST", -1.0f, 2.0f, 2);
    ch.has_warn_hi = true;
    ch.warn_hi = 1.8f;
    ch.has_origin = true;
    ch.origin = 0.0f;
    return ch;
}

uint8_t channels_of(WidgetKind kind) {
    switch (kind) {
        case WidgetKind::DUAL:
        case WidgetKind::GFORCE:
        case WidgetKind::XY: return 2;
        case WidgetKind::COLUMNS: return 4;
        default: return 1;
    }
}

// A view, its plan, and the records the plan points to.
struct Rig {
    gauge_ui::View view;
    gauge_ui::RenderPlan plan;
    gauge_ui::StripHistory strip[gauge_ui::MAX_WIDGETS_PER_VIEW];
    gauge_ui::GforceHistory gforce[gauge_ui::MAX_WIDGETS_PER_VIEW];
    gauge_ui::XyTrace xy[gauge_ui::MAX_WIDGETS_PER_VIEW];
    gauge_ui::Channel specs[gauge_ui::MAX_CHANNELS_PER_VIEW];
    // The style the view is drawn in; clear() sets rounded_ring.
    gauge_ui::StyleId style = gauge_ui::StyleId::ROUNDED_RING;

    void clear() {
        style = gauge_ui::StyleId::ROUNDED_RING;
        view = gauge_ui::View();
        std::snprintf(view.name, sizeof(view.name), "budget");
        plan = gauge_ui::RenderPlan();
        plan.screen = gauge_ui::ScreenState::OK;
    }

    // Adds a widget whose channels are all `spec`.
    void add(WidgetKind kind, int x, int y, int w, int h, const gauge_ui::Channel& spec) {
        gauge_ui::Widget widget;
        widget.kind = kind;
        widget.x = static_cast<int16_t>(x);
        widget.y = static_cast<int16_t>(y);
        widget.width = static_cast<uint16_t>(w);
        widget.height = static_cast<uint16_t>(h);
        widget.flags = gauge_ui::WIDGET_FLAG_SHOW_VALUE | gauge_ui::WIDGET_FLAG_SHOW_LABEL | gauge_ui::WIDGET_FLAG_SHOW_PEAK;
        gauge_ui::Channel channels[gauge_ui::MAX_CHANNELS_PER_WIDGET];
        const uint8_t n = channels_of(kind);
        for (uint8_t i = 0; i < n; i++) {
            channels[i] = spec;
        }
        const uint8_t index = view.widget_count;
        view.add(widget, channels, n);
        gauge_ui::WidgetRender& r = plan.widgets[index];
        r.kind = kind;
        r.state = WidgetState::VALUE;
        r.first_channel = plan.channel_count;
        r.channel_count = n;
        for (uint8_t i = 0; i < n; i++) {
            specs[plan.channel_count] = spec;
            gauge_ui::ChannelRender& c = plan.channels[plan.channel_count++];
            c.state = WidgetState::VALUE;
            c.value = spec.minimum;
            c.unit = "bar";
            c.label = view.channel(index, i)->label;
            c.decimals = spec.decimals;
        }
        plan.widget_count = view.widget_count;
        strip[index].reset(30000);
        gforce[index].reset(gauge_ui::GFORCE_TRAIL_DEFAULT);
        xy[index].reset();
        if (kind == WidgetKind::STRIP) {
            r.strip = &strip[index];
        } else if (kind == WidgetKind::GFORCE) {
            r.gforce = &gforce[index];
        } else if (kind == WidgetKind::XY) {
            r.xy = &xy[index];
        }
    }

    // Sets widget `index`'s channels to `values` at `now_ms`, feeding its record, and marks it
    // dirty. A warning is the channel's high threshold, started at `warning_since_ms`.
    void set(uint8_t index, const float* values, uint32_t now_ms, uint32_t warning_since_ms = 0) {
        gauge_ui::WidgetRender& r = plan.widgets[index];
        for (uint8_t i = 0; i < r.channel_count; i++) {
            const uint8_t at = static_cast<uint8_t>(r.first_channel + i);
            gauge_ui::ChannelRender& c = plan.channels[at];
            c.value = values[i];
            c.dirty = true;
            c.warning = specs[at].has_warn_hi && values[i] >= specs[at].warn_hi;
            c.warning_since_ms = warning_since_ms;
            c.beyond = values[i] > specs[at].maximum ? gauge_ui::ScaleEnd::ABOVE
                                                     : (values[i] < specs[at].minimum ? gauge_ui::ScaleEnd::BELOW
                                                                                      : gauge_ui::ScaleEnd::INSIDE);
        }
        r.value = values[0];
        r.dirty = true;
        if (r.kind == WidgetKind::STRIP) {
            strip[index].advance(now_ms, true, values[0]);
        } else if (r.kind == WidgetKind::GFORCE) {
            gforce[index].offer(values[0], values[1], 0.001f, 0.001f);
        } else if (r.kind == WidgetKind::XY) {
            const gauge_ui::Channel* x_channel = view.channel(index, 0);
            xy[index].offer(*x_channel, values[0], values[1], 0.0001f, now_ms);
        }
    }

    // Marks every widget clean, as the next plan of an unchanged view would.
    void settle() {
        for (uint8_t i = 0; i < plan.widget_count; i++) {
            plan.widgets[i].dirty = false;
        }
        for (uint8_t c = 0; c < plan.channel_count; c++) {
            plan.channels[c].dirty = false;
        }
    }
};

lv_obj_t* screen() {
    return lv_display_get_screen_active(lv_display_get_default());
}

std::vector<uint16_t> frame() {
    const uint16_t* fb = gauge_render::host::framebuffer();
    return std::vector<uint16_t>(fb, fb + PANEL_PX * PANEL_PX);
}

struct Step {
    uint32_t areas = 0;
    uint32_t invalidated = 0;
    uint64_t sent = 0;
    uint32_t flushes = 0;
};

// Applies the rig's plan and refreshes, measuring what that one frame cost.
Step step(gauge_render::GaugeRenderer& renderer, Rig& rig, uint32_t now_ms) {
    rig.plan.now_ms = now_ms;
    gauge_render::host::set_time(now_ms);
    gauge_render::host::reset_flush_stats();
    const uint64_t before = renderer.stats().pixels_invalidated;
    const uint32_t areas_before = renderer.stats().areas_invalidated;
    renderer.apply(rig.plan);
    gauge_render::host::refresh();
    Step s;
    s.areas = renderer.stats().areas_invalidated - areas_before;
    s.invalidated = static_cast<uint32_t>(renderer.stats().pixels_invalidated - before);
    s.sent = gauge_render::host::flush_stats().pixels;
    s.flushes = gauge_render::host::flush_stats().flushes;
    return s;
}

// Builds the rig's view and draws its plan whole at `now_ms`.
void build(gauge_render::GaugeRenderer& renderer, Rig& rig, uint8_t palette, uint32_t now_ms) {
    const gauge_ui::GaugeStyle style = style_for(rig.style, palette);
    renderer.build_view(screen(), rig.view, &style, 1);
    step(renderer, rig, now_ms);
}

// The frame a freshly built tree draws for the rig's plan now.
std::vector<uint16_t> whole(gauge_render::GaugeRenderer& renderer, Rig& rig, uint8_t palette) {
    build(renderer, rig, palette, rig.plan.now_ms);
    return frame();
}

std::size_t differing(const std::vector<uint16_t>& a, const std::vector<uint16_t>& b) {
    std::size_t n = 0;
    for (std::size_t i = 0; i < a.size(); i++) {
        n += a[i] != b[i];
    }
    return n;
}

void report(const char* name, const Step& s) {
    std::printf("    %-44s %3u areas %7u px invalidated %7u px sent (%4.1f %% of the panel)\n", name,
                static_cast<unsigned>(s.areas), static_cast<unsigned>(s.invalidated), static_cast<unsigned>(s.sent),
                100.0 * static_cast<double>(s.sent) / static_cast<double>(PANEL_PIXELS));
}

// With the indicator easing off: a case here is one change and the one frame that draws it, so a
// step's figures stay comparable. The scripted run measures the easing too.
gauge_render::GaugeRenderer& the_renderer() {
    static gauge_render::GaugeRenderer renderer;
    static bool made = false;
    if (!made) {
        renderer.set_indicator_easing(false);
        made = true;
    }
    return renderer;
}

Rig& the_rig() {
    static Rig rig;
    return rig;
}

// One measured step of a one-widget view: `first` drawn whole, then `next` applied. Checks the
// result against a whole repaint.
void one_widget_step(Step& out, const char* name, WidgetKind kind, int x, int y, int w, int h, const gauge_ui::Channel& spec,
                     uint8_t palette, const float* first, const float* next, uint32_t warning_since = 0,
                     uint32_t t0 = 1000, uint32_t t1 = 1040, gauge_ui::StyleId id = gauge_ui::StyleId::ROUNDED_RING) {
    gauge_render::GaugeRenderer& renderer = the_renderer();
    Rig& rig = the_rig();
    rig.clear();
    rig.style = id;
    rig.add(kind, x, y, w, h, spec);
    rig.set(0, first, t0, warning_since);
    build(renderer, rig, palette, t0);
    rig.settle();
    rig.set(0, next, t1, warning_since);
    out = step(renderer, rig, t1);
    report(name, out);
    const std::vector<uint16_t> incremental = frame();
    OBDUCK_CHECK_EQ(differing(incremental, whole(renderer, rig, palette)), 0u);
}

// A full-face strip in `id`, full of a slow wave, then the sample that scrolls it by one. Checks the
// result against a whole repaint.
void strip_sample(gauge_ui::StyleId id, Step& out) {
    gauge_render::GaugeRenderer& renderer = the_renderer();
    Rig& rig = the_rig();
    rig.clear();
    rig.style = id;
    rig.add(WidgetKind::STRIP, 0, 0, 466, 466, boost());
    uint32_t t = 0;
    for (int i = 0; i < 70; i++, t += 500) {
        const float v[1] = {0.6f + 0.5f * std::sin(static_cast<float>(i) * 0.25f)};
        rig.set(0, v, t);
    }
    build(renderer, rig, 0, t);
    rig.settle();
    const float v[1] = {0.6f + 0.5f * std::sin(70.0f * 0.25f)};
    rig.set(0, v, t + 500);
    out = step(renderer, rig, t + 500);
    const std::vector<uint16_t> incremental = frame();
    OBDUCK_CHECK_EQ(differing(incremental, whole(renderer, rig, 0)), 0u);
}

}  // namespace

OBDUCK_TEST(a_value_step_repaints_only_the_glyph_cells_that_changed) {
    gauge_render::host::start();
    std::printf("    %-44s (of %u px)\n", "case", static_cast<unsigned>(PANEL_PIXELS));
    Step s;
    {
        const float a[1] = {0.85f}, b[1] = {0.86f};
        one_widget_step(s, "dial value step 0.85 -> 0.86", WidgetKind::DIAL, 0, 0, 466, 466, boost(), 0, a, b);
        // One 140 px digit cell (about 90 x 102) and a degree of arc, not the 260 x 110 text.
        OBDUCK_CHECK(s.invalidated < 15000u);
    }
    {
        const gauge_ui::Channel rpm = channel("RPM", 0.0f, 8000.0f, 0);
        const float a[1] = {3456.0f}, b[1] = {3457.0f};
        uint32_t whole_text = 0;
        for (uint8_t palette = 0; palette < rounded_ring().palette_count; palette++) {
            char name[64];
            const gauge_styles::Palette& p = rounded_ring().palettes[palette];
            const gauge_styles::ValueFontInfo* font = gauge_styles::value_font_info(p.value_font);
            std::snprintf(name, sizeof(name), "number 3456 -> 3457, %s", font == nullptr ? "?" : font->font_id);
            one_widget_step(s, name, WidgetKind::NUMBER, 0, 0, 466, 466, rpm, palette, a, b);
            if (palette == 0) {
                // Nunito's digits share one advance: the last cell alone.
                OBDUCK_CHECK(s.invalidated < 12000u);
                OBDUCK_CHECK_EQ(s.areas, 1u);
            } else {
                // A proportional face's 6 and 7 differ in width, so the centred text moves whole:
                // one box around the old and the new text, never a pile of overlapping cells.
                OBDUCK_CHECK_EQ(s.areas, 1u);
                whole_text = s.invalidated > whole_text ? s.invalidated : whole_text;
            }
        }
        OBDUCK_CHECK(whole_text < 45000u);
    }
    {
        const float a[1] = {0.50f}, b[1] = {0.52f};
        one_widget_step(s, "bar step 0.50 -> 0.52", WidgetKind::BAR, 80, 183, 306, 100, boost(), 0, a, b);
        OBDUCK_CHECK(s.invalidated < 3000u);
    }
}

OBDUCK_TEST(a_needle_a_segment_and_a_tick_step_repaint_only_what_moved) {
    gauge_render::host::start();
    Step s;
    {
        // needle_dial, boost -1 to 2 bar over 240 degrees: 0.85 to 0.86 turns the needle 0.8
        // degrees. Slices across where it was and where it is, the value arc's end and the changed
        // digit, not the needle's box.
        const float a[1] = {0.85f}, b[1] = {0.86f};
        one_widget_step(s, "needle_dial value step 0.85 -> 0.86", WidgetKind::DIAL, 0, 0, 466, 466, boost(), 0, a, b, 0,
                        1000, 1040, gauge_ui::StyleId::NEEDLE_DIAL);
        OBDUCK_CHECK(s.invalidated < 30000u);
    }
    {
        // led_segments, 54 segments over 270 degrees: 0.85 to 0.91 lights one more segment.
        const float a[1] = {0.85f}, b[1] = {0.91f};
        one_widget_step(s, "led_segments step, one segment more", WidgetKind::DIAL, 0, 0, 466, 466, boost(), 0, a, b, 0,
                        1000, 1040, gauge_ui::StyleId::LED_SEGMENTS);
        OBDUCK_CHECK(s.invalidated < 25000u);
    }
    {
        // tick_scale, 135 ticks over 270 degrees: 0.85 to 0.87 lights one more tick. Its first
        // palette's face, Saira Condensed, is proportional, so under TrueType the centred value
        // moves whole (0.85 to 0.87 changes its width); in the bitmap option it falls back to
        // nunito_800, whose digits share an advance, and one cell changes.
        const float a[1] = {0.85f}, b[1] = {0.87f};
        one_widget_step(s, "tick_scale step, one tick more", WidgetKind::DIAL, 0, 0, 466, 466, boost(), 0, a, b, 0,
                        1000, 1040, gauge_ui::StyleId::TICK_SCALE);
        OBDUCK_CHECK(s.invalidated < 30000u);
    }
}

OBDUCK_TEST(every_kinds_value_step_at_full_face) {
    gauge_render::host::start();
    const WidgetKind kinds[] = {WidgetKind::DIAL, WidgetKind::NUMBER, WidgetKind::BAR, WidgetKind::LAMP, WidgetKind::DUAL,
                                WidgetKind::COLUMNS, WidgetKind::GFORCE, WidgetKind::STRIP, WidgetKind::XY};
    const char* names[] = {"dial", "number", "bar", "lamp", "dual", "columns", "gforce", "strip", "xy"};
    for (std::size_t k = 0; k < sizeof(kinds) / sizeof(kinds[0]); k++) {
        const bool lamp = kinds[k] == WidgetKind::LAMP;
        const float a[4] = {lamp ? 0.0f : 0.85f, 0.80f, 0.75f, 0.70f};
        const float b[4] = {lamp ? 1.0f : 0.95f, 0.90f, 0.85f, 0.80f};
        char name[64];
        std::snprintf(name, sizeof(name), "%s value step", names[k]);
        Step s;
        one_widget_step(s, name, kinds[k], 0, 0, 466, 466, boost(), 0, a, b);
    }
}

OBDUCK_TEST(the_other_common_cases_invalidate_what_they_change) {
    gauge_render::host::start();
    {
        // A full strip, then the sample that scrolls it by one.
        Step s;
        strip_sample(gauge_ui::StyleId::ROUNDED_RING, s);
        report("strip sample (the plot scrolls one sample)", s);
        // The band between the old and the new curve, column by column, not the plot.
        OBDUCK_CHECK(s.invalidated < 40000u);
    }
    {
        // flat_block's stepped plot: every step moves when the plot scrolls.
        Step s;
        strip_sample(gauge_ui::StyleId::FLAT_BLOCK, s);
        report("strip sample, steps (flat_block)", s);
        OBDUCK_CHECK(s.invalidated < 60000u);
    }
    {
        // led_segments' bars: each bar's change in height, not the bars whole.
        Step s;
        strip_sample(gauge_ui::StyleId::LED_SEGMENTS, s);
        report("strip sample, bars (led_segments)", s);
        OBDUCK_CHECK(s.invalidated < 20000u);
    }
    {
        gauge_render::GaugeRenderer& renderer = the_renderer();
        Rig& rig = the_rig();
        rig.clear();
        rig.add(WidgetKind::GFORCE, 0, 0, 466, 466, channel("G", -2.0f, 2.0f, 2));
        uint32_t t = 0;
        for (int i = 0; i < 12; i++, t += 40) {
            const float v[2] = {0.3f + 0.04f * static_cast<float>(i), 0.2f - 0.03f * static_cast<float>(i)};
            rig.set(0, v, t);
        }
        build(renderer, rig, 0, t);
        rig.settle();
        const float v[2] = {0.3f + 0.04f * 12.0f, 0.2f - 0.03f * 12.0f};
        rig.set(0, v, t + 40);
        const Step s = step(renderer, rig, t + 40);
        report("gforce dot move (trail of 8)", s);
        OBDUCK_CHECK(s.invalidated < 15000u);
        const std::vector<uint16_t> incremental = frame();
        OBDUCK_CHECK_EQ(differing(incremental, whole(renderer, rig, 0)), 0u);
    }
    {
        // In warning since 10 s: the band is blinking 250 ms on, 250 ms off. 10 010 is on, 10 260 off.
        gauge_render::GaugeRenderer& renderer = the_renderer();
        Rig& rig = the_rig();
        rig.clear();
        rig.add(WidgetKind::DIAL, 0, 0, 466, 466, boost());
        const float v[1] = {1.9f};
        rig.set(0, v, 10010, 10000);
        build(renderer, rig, 0, 10010);
        rig.settle();
        const Step s = step(renderer, rig, 10260);
        report("edge band toggle (dial, blinking off)", s);
        // Slices of the ring, as many as LVGL keeps, not 20 degree boxes.
        OBDUCK_CHECK(s.invalidated < 50000u);
        const std::vector<uint16_t> incremental = frame();
        OBDUCK_CHECK_EQ(differing(incremental, whole(renderer, rig, 0)), 0u);
    }
    {
        const float a[1] = {1.70f}, b[1] = {1.90f};
        Step s;
        one_widget_step(s, "full-face dial entering warning 1.70 -> 1.90", WidgetKind::DIAL, 0, 0, 466, 466, boost(), 0,
                        a, b, 1040);
        // The indicator and the text change colour and the band comes: most of the face, but not all.
        OBDUCK_CHECK(s.invalidated < 120000u);
    }
}

namespace {

// Eight widgets on one face, the most a view holds.
void eight_widgets(Rig& rig) {
    rig.clear();
    const gauge_ui::Channel rpm = channel("RPM", 0.0f, 8000.0f, 0);
    const gauge_ui::Channel temp = channel("OIL", 40.0f, 140.0f, 0);
    const gauge_ui::Channel g = channel("G", -2.0f, 2.0f, 2);
    rig.add(WidgetKind::DIAL, 133, 15, 200, 200, boost());
    rig.add(WidgetKind::NUMBER, 25, 140, 105, 70, rpm);
    rig.add(WidgetKind::NUMBER, 336, 140, 105, 70, temp);
    rig.add(WidgetKind::BAR, 110, 222, 246, 56, boost());
    rig.add(WidgetKind::DUAL, 25, 220, 80, 80, boost());
    rig.add(WidgetKind::LAMP, 361, 240, 80, 40, channel("SHIFT", 0.0f, 1.0f, 0));
    rig.add(WidgetKind::STRIP, 60, 300, 170, 110, boost());
    rig.add(WidgetKind::GFORCE, 240, 290, 140, 140, g);
}

// Every widget's values at `t_ms`: slow sweeps, as a car's readings move.
void values_at(Rig& rig, uint32_t t_ms) {
    const float t = static_cast<float>(t_ms) / 1000.0f;
    for (uint8_t i = 0; i < rig.plan.widget_count; i++) {
        const gauge_ui::WidgetRender& r = rig.plan.widgets[i];
        const gauge_ui::Channel& spec = rig.specs[r.first_channel];
        const float mid = (spec.minimum + spec.maximum) / 2.0f;
        const float amp = (spec.maximum - spec.minimum) * 0.3f;
        float v[gauge_ui::MAX_CHANNELS_PER_WIDGET] = {};
        for (uint8_t c = 0; c < r.channel_count; c++) {
            const float phase = static_cast<float>(i) * 0.7f + static_cast<float>(c) * 1.3f;
            v[c] = mid + amp * std::sin(t * (0.8f + 0.15f * static_cast<float>(i)) + phase);
        }
        if (r.kind == WidgetKind::LAMP) {
            v[0] = std::fmod(t, 1.0f) < 0.5f ? 1.0f : 0.0f;
        }
        rig.set(i, v, t_ms);
    }
}

struct Run {
    uint32_t frames = 0;
    uint64_t invalidated = 0;
    uint64_t sent = 0;
};

// The scripted run: a value every 20 ms for 2 s, each one applied, and a refresh after each, as
// fw_gauge's tick does. A deferred apply flushes nothing, so it is not a frame.
void scripted_run(gauge_render::GaugeRenderer& renderer, Rig& rig, Run& run) {
    eight_widgets(rig);
    values_at(rig, 0);
    build(renderer, rig, 0, 0);
    run = Run();
    for (uint32_t t = 20; t <= 2000; t += 20) {
        values_at(rig, t);
        const Step s = step(renderer, rig, t);
        run.frames += s.flushes > 0 ? 1u : 0u;
        run.invalidated += s.invalidated;
        run.sent += s.sent;
    }
    // Nothing that arrived is left undrawn, and every indicator comes to rest: the second step is
    // past the easing, and draws nothing when it is off.
    rig.settle();
    for (uint32_t t : {2040u, 2240u}) {
        const Step s = step(renderer, rig, t);
        run.frames += s.flushes > 0 ? 1u : 0u;
        run.invalidated += s.invalidated;
        run.sent += s.sent;
    }
    const std::vector<uint16_t> incremental = frame();
    OBDUCK_CHECK_EQ(differing(incremental, whole(renderer, rig, 0)), 0u);
}

void report_run(const char* name, const Run& run) {
    const double seconds = 2.04;
    const double sent_per_s = static_cast<double>(run.sent) / seconds;
    std::printf("    %-30s %3u frames, %8.0f px/s invalidated, %8.0f px/s sent: %5.1f ms of link a second at 5 MB/s "
                "(%4.1f ms a frame)\n",
                name, static_cast<unsigned>(run.frames), static_cast<double>(run.invalidated) / seconds, sent_per_s,
                1000.0 * sent_per_s * 2.0 / LINK_BYTES_PER_S,
                run.frames == 0 ? 0.0 : 1000.0 * static_cast<double>(run.sent) * 2.0 / LINK_BYTES_PER_S / run.frames);
}

}  // namespace

OBDUCK_TEST(eight_widgets_changing_every_20_ms_for_2_s) {
    gauge_render::host::start();
    gauge_render::GaugeRenderer& renderer = the_renderer();
    Rig& rig = the_rig();
    Run run;
    renderer.set_refresh_cap_hz(0);
    scripted_run(renderer, rig, run);
    report_run("uncapped, every value a frame", run);
    const Run uncapped = run;
    renderer.set_refresh_cap_hz(gauge_render::DEFAULT_REFRESH_HZ);
    scripted_run(renderer, rig, run);
    report_run("capped at 30 Hz", run);
    // 2 s at 30 Hz, and the frame after.
    OBDUCK_CHECK(run.frames >= 59u && run.frames <= 62u);
    // Coalesced: fewer frames, and fewer pixels than the frames saved, since a frame repaints
    // the union of what changed in between.
    OBDUCK_CHECK(run.sent * 10u < uncapped.sent * 8u);
    const Run capped = run;

    // As the Gauge draws it: capped, with the indicators easing. Values that move every 20 ms
    // keep every indicator moving, so the frames are the cap's; the easing spreads an indicator's
    // travel over a few frames and adds no frame of its own.
    renderer.set_indicator_easing(true);
    scripted_run(renderer, rig, run);
    renderer.set_indicator_easing(false);
    report_run("capped at 30 Hz, indicators easing", run);
    OBDUCK_CHECK(run.frames >= 59u && run.frames <= 63u);
    OBDUCK_CHECK(run.sent < capped.sent * 2u);
}

namespace {

uint32_t elapsed_us(std::chrono::steady_clock::time_point since) {
    return static_cast<uint32_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - since).count());
}

}  // namespace

// D-102's case: a full-face number at the 140 px step, 88.8 to 88.9 in nunito_800, whose digits
// share an advance, so one glyph cell changes. Each value-font build prints its own figures
// (gauge_render_budget for TrueType, gauge_render_budget_bitmap for the bitmaps): the cell is the
// ink's height either way, not the TrueType face's 190 px line. Then the first frame of a face no
// frame has drawn, which under TrueType makes the font and rasterises its fourteen glyphs, and the
// same frame again, warm, in host microseconds (the board's are in gv6-font-spike.md).
OBDUCK_TEST(a_140_px_value_step_and_the_first_frame_of_a_new_face) {
    gauge_render::host::start();
    const char* option = gauge_render::value_fonts_truetype() ? "TrueType" : "bitmap";
    const gauge_ui::Channel speed = channel("SPEED", 0.0f, 100.0f, 1);
    {
        const float a[1] = {88.8f}, b[1] = {88.9f};
        char name[64];
        std::snprintf(name, sizeof(name), "140 px value step 88.8 -> 88.9, %s", option);
        Step s;
        one_widget_step(s, name, WidgetKind::NUMBER, 0, 0, 466, 466, speed, 0, a, b);
        const lv_font_t* font = gauge_render::compiled_value_font(rounded_ring().palettes[0].value_font, 140);
        OBDUCK_CHECK(font != nullptr);
        const gauge_render::TextInk ink = gauge_render::text_ink(font);
        std::printf("    %-44s ink %d px tall, line %d px\n", "", ink.above + ink.below, static_cast<int>(font->line_height));
        OBDUCK_CHECK_EQ(s.areas, 1u);
        // One digit cell, about 80 x 106: the ink, not the line.
        OBDUCK_CHECK(s.invalidated < 12000u);
    }
    {
        // A face no frame has drawn at 140 px: needle_dial's last palette's under TrueType
        // (russo_one_400), and in the bitmap option the nunito_800 it falls back to.
        const gauge_ui::StyleId id = gauge_ui::StyleId::NEEDLE_DIAL;
        const gauge_styles::StyleTables& tables = *gauge_styles::style_tables(static_cast<uint8_t>(id));
        const uint8_t palette = static_cast<uint8_t>(tables.palette_count - 1);
        const uint8_t face = tables.palettes[palette].value_font;
        OBDUCK_CHECK(!gauge_render::value_font_made(face, 140));
        gauge_render::GaugeRenderer& renderer = the_renderer();
        Rig& rig = the_rig();
        rig.clear();
        rig.style = id;
        rig.add(WidgetKind::NUMBER, 0, 0, 466, 466, speed);
        const float v[1] = {88.8f};
        rig.set(0, v, 1000);
        const uint32_t made = gauge_render::value_fonts_made();
        auto start = std::chrono::steady_clock::now();
        build(renderer, rig, palette, 1000);
        const uint32_t cold_us = elapsed_us(start);
        start = std::chrono::steady_clock::now();
        build(renderer, rig, palette, 1000);
        const uint32_t warm_us = elapsed_us(start);
        OBDUCK_CHECK_EQ(gauge_render::value_fonts_made(), made + (gauge_render::value_fonts_truetype() ? 1u : 0u));
        // A font made alone, without a frame: another face no frame has drawn at 140 px.
        uint32_t make_us = 0;
        if (gauge_render::value_fonts_truetype()) {
            const uint8_t other = tables.palettes[palette - 1].value_font;
            OBDUCK_CHECK(!gauge_render::value_font_made(other, 140));
            start = std::chrono::steady_clock::now();
            OBDUCK_CHECK(gauge_render::compiled_value_font(other, 140) != nullptr);
            make_us = elapsed_us(start);
        }
        std::printf("    first frame of a new face, full-face 88.8 at 140 px (%s): %u us cold, %u us warm; "
                    "making one 140 px font alone %u us (host)\n",
                    option, static_cast<unsigned>(cold_us), static_cast<unsigned>(warm_us), static_cast<unsigned>(make_us));
    }
}
