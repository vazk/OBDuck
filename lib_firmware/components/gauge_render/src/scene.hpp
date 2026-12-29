#pragma once

// A widget's scene: everything the painter needs to draw it, copied out of the layout once per
// view and out of each RenderPlan as it is applied.
//
// LVGL draws later than a plan is applied, inside lv_timer_handler(), and a plan's record
// pointers (strip, gforce, xy) are valid only until the interpreter's next call. So the renderer
// copies what it draws into a scene it owns, and the painter reads nothing else. A scene is a
// fixed-size value: the renderer reserves one per widget, and one more to build the next, at
// construction (D-092).

#include "obduck/gauge_ui/interpreter.hpp"
#include "obduck/gauge_ui/layout.hpp"
#include "obduck/gauge_ui/records.hpp"

#include "gauge_styles_generated.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace gauge_render {

// A channel's layout: label, scale, thresholds, target and origin, in the display unit.
struct ChannelSpec {
    char label[gauge_ui::MAX_LABEL_BYTES] = {};
    float minimum = 0.0f;
    float maximum = 1.0f;
    uint8_t decimals = 0;
    bool has_warn_lo = false;
    float warn_lo = 0.0f;
    bool has_warn_hi = false;
    float warn_hi = 0.0f;
    bool has_target = false;
    float target = 0.0f;
    bool has_origin = false;
    float origin = 0.0f;
};

// A channel as the plan last said it.
struct ChannelLive {
    gauge_ui::WidgetState state = gauge_ui::WidgetState::BLOCKED;
    float value = gauge_ui::NOT_A_VALUE;
    float peak = gauge_ui::NOT_A_VALUE;
    bool warning = false;
    uint32_t warning_since_ms = 0;
    gauge_ui::ScaleEnd beyond = gauge_ui::ScaleEnd::INSIDE;
    // The compiled unit text, static.
    const char* unit = "";
    // Where the indicator (an arc end, a bar end) is drawn: `value` held to the scale, or on its
    // way there over the style's easing (docs/18 "motion"). The text always shows `value`.
    // Set by the renderer, after scene_from_plan(); `value` where nothing eases.
    float indicator = gauge_ui::NOT_A_VALUE;
    // The easing under way: where the indicator started, and when, by the plans' clock.
    float ease_from = gauge_ui::NOT_A_VALUE;
    uint32_t ease_start_ms = 0;
};

// A palette as a bundle carries it, with the blends the style lists computed by their rules.
struct ScenePalette {
    uint32_t roles[gauge_styles::ROLE_COUNT] = {};
    uint32_t blends[gauge_styles::BLEND_COUNT] = {};
    bool single_hue = false;
    bool light_face = false;
    uint8_t value_font = 0;
    float value_scale = 1.0f;
};

struct WidgetScene {
    // ---- From the layout, once per view.
    gauge_ui::WidgetKind kind = gauge_ui::WidgetKind::NUMBER;
    // The widget's bounds in panel pixels, burn-in shift included.
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    uint8_t variant = 0;
    uint8_t flags = 0;
    uint16_t param = 0;
    const gauge_styles::StyleTables* tables = nullptr;
    ScenePalette palette;
    uint8_t channel_count = 0;
    ChannelSpec spec[gauge_ui::MAX_CHANNELS_PER_WIDGET];

    // ---- From each plan.
    gauge_ui::WidgetState state = gauge_ui::WidgetState::BLOCKED;
    ChannelLive live[gauge_ui::MAX_CHANNELS_PER_WIDGET];
    // The edge band, lit or not: it blinks for the warning's first seconds (docs/18 "States").
    bool band_on = false;

    // strip: the samples, 0 the oldest, NaN a gap. Zero samples when there is no record.
    uint8_t strip_count = 0;
    float strip[gauge_ui::STRIP_SAMPLES] = {};
    // gforce: the trail, 0 the oldest, and the envelope per direction.
    uint8_t trail_count = 0;
    gauge_ui::ReferencePoint trail[gauge_ui::GFORCE_TRAIL_MAX];
    bool has_envelope = false;
    float envelope[gauge_ui::GFORCE_DIRECTIONS] = {};
    // xy: the live trace's bins (NaN empty) and the reference run.
    bool has_trace = false;
    float trace[gauge_ui::XY_BINS] = {};
    uint8_t reference_count = 0;
    gauge_ui::ReferencePoint reference[gauge_ui::MAX_REFERENCE_POINTS_PER_WIDGET];
};

// Fills a palette from a bundle's style record: the seven roles, and each blend the style lists.
void make_palette(const gauge_styles::StyleTables& tables, const gauge_ui::GaugeStyle& style,
                  ScenePalette& out);

// The blend of `top` over `base` at `alpha`, as style.json computes its listed blends: each
// channel round(top x alpha + base x (1 - alpha)).
uint32_t blend_rgb(uint32_t top, uint32_t base, float alpha);

// The layout half of a scene, for widget `index` of `view`.
void scene_from_layout(const gauge_ui::View& view, uint8_t index,
                       const gauge_styles::StyleTables& tables, const gauge_ui::GaugeStyle& style,
                       WidgetScene& out);

// The plan half: states, values, warnings and copies of the records. `band_on` is the renderer's.
// Each channel's indicator is its value; ease_indicators() then moves it.
void scene_from_plan(const gauge_ui::RenderPlan& plan, uint8_t index, WidgetScene& out);

// Eases `next`'s indicators from where `before` drew them toward `next`'s values, over
// `easing_ms`, at `now_ms`. Only the kinds whose indicator is an arc end or a bar end ease; text,
// colours, warnings and states never do. A channel that was not showing a value, or with
// `easing_ms` 0, snaps to its value, so a stale or blocked channel blanks on the first frame
// (invariants 1 and 2). Returns whether any indicator is still on its way.
bool ease_indicators(const WidgetScene& before, WidgetScene& next, uint32_t now_ms, uint32_t easing_ms);

}  // namespace gauge_render
}  // namespace obduck
