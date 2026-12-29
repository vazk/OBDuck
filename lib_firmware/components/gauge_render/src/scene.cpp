#include "scene.hpp"

#include <cmath>
#include <cstring>

namespace obduck {
namespace gauge_render {

using gauge_ui::WidgetKind;
using gauge_ui::WidgetState;

uint32_t blend_rgb(uint32_t top, uint32_t base, float alpha) {
    uint32_t out = 0;
    for (int shift = 16; shift >= 0; shift -= 8) {
        // In double, as tools/gauge_gen computed style.json's blends; Python's round() rounds half
        // to even, which is nearbyint's default mode.
        const double a = static_cast<double>(alpha);
        const double t = static_cast<double>((top >> shift) & 0xFFu);
        const double b = static_cast<double>((base >> shift) & 0xFFu);
        const double mixed = t * a + b * (1.0 - a);
        const uint32_t channel = static_cast<uint32_t>(std::nearbyint(mixed));
        out |= (channel > 255u ? 255u : channel) << shift;
    }
    return out;
}

void make_palette(const gauge_styles::StyleTables& tables, const gauge_ui::GaugeStyle& style,
                  ScenePalette& out) {
    const gauge_ui::GaugeColors& c = style.colors;
    const uint32_t roles[gauge_styles::ROLE_COUNT] = {
        c.background_rgb, c.foreground_rgb, c.accent_rgb, c.muted_rgb,
        c.warning_rgb,    c.track_rgb,      c.accent2_rgb};
    for (std::size_t index = 0; index < gauge_styles::ROLE_COUNT; index++) {
        out.roles[index] = roles[index] & 0xFFFFFFu;
    }
    for (std::size_t index = 0; index < gauge_styles::BLEND_COUNT; index++) {
        const gauge_styles::BlendRule& rule = gauge_styles::BLEND_RULES[index];
        out.blends[index] = blend_rgb(out.roles[static_cast<uint8_t>(rule.top)],
                                      out.roles[static_cast<uint8_t>(rule.base)], rule.alpha);
    }
    // A single-hue palette's warning is its foreground (docs/18 "Rules for particular kinds"),
    // which a bundle's roles say on their own.
    out.single_hue = c.warning_rgb == c.foreground_rgb;
    out.light_face = style.light_face;
    out.value_font = static_cast<uint8_t>(style.value_font);
    const gauge_styles::ValueFontInfo* font = gauge_styles::value_font_info(out.value_font);
    out.value_scale = font == nullptr ? 1.0f : font->value_scale;
    (void)tables;
}

void scene_from_layout(const gauge_ui::View& view, uint8_t index,
                       const gauge_styles::StyleTables& tables, const gauge_ui::GaugeStyle& style,
                       WidgetScene& out) {
    out = WidgetScene();
    const gauge_ui::Widget& widget = view.widgets[index];
    out.kind = widget.kind;
    out.x = static_cast<float>(widget.x);
    out.y = static_cast<float>(widget.y);
    out.w = static_cast<float>(widget.width);
    out.h = static_cast<float>(widget.height);
    out.variant = widget.variant;
    out.flags = widget.flags;
    out.param = widget.param;
    out.tables = &tables;
    make_palette(tables, style, out.palette);
    out.channel_count = widget.channel_count > gauge_ui::MAX_CHANNELS_PER_WIDGET
                            ? static_cast<uint8_t>(gauge_ui::MAX_CHANNELS_PER_WIDGET)
                            : widget.channel_count;
    for (uint8_t c = 0; c < out.channel_count; c++) {
        const gauge_ui::Channel* channel = view.channel(index, c);
        if (channel == nullptr) {
            continue;
        }
        ChannelSpec& spec = out.spec[c];
        std::memcpy(spec.label, channel->label, sizeof(spec.label));
        spec.label[sizeof(spec.label) - 1] = '\0';
        if (widget.kind == WidgetKind::LAMP) {
            spec.minimum = 0.0f;
            spec.maximum = 1.0f;
        } else {
            spec.minimum = channel->minimum;
            spec.maximum = channel->maximum;
        }
        spec.decimals = channel->decimals;
        spec.has_warn_lo = channel->has_warn_lo;
        spec.warn_lo = channel->warn_lo;
        spec.has_warn_hi = channel->has_warn_hi;
        spec.warn_hi = channel->warn_hi;
        spec.has_target = channel->has_target;
        spec.target = channel->target;
        spec.has_origin = channel->has_origin;
        spec.origin = channel->origin;
    }
}

void scene_from_plan(const gauge_ui::RenderPlan& plan, uint8_t index, WidgetScene& out) {
    const gauge_ui::WidgetRender& render = plan.widgets[index];
    out.state = render.state;
    for (uint8_t c = 0; c < out.channel_count; c++) {
        const gauge_ui::ChannelRender* channel = plan.channel(index, c);
        ChannelLive& live = out.live[c];
        if (channel == nullptr) {
            live = ChannelLive();
            live.state = render.state;
            continue;
        }
        live.state = channel->state;
        live.value = channel->value;
        live.peak = channel->peak;
        live.warning = channel->warning;
        live.warning_since_ms = channel->warning_since_ms;
        live.beyond = channel->beyond;
        live.unit = channel->unit == nullptr ? "" : channel->unit;
        live.indicator = live.value;
    }

    out.strip_count = 0;
    if (render.strip != nullptr) {
        out.strip_count = static_cast<uint8_t>(gauge_ui::STRIP_SAMPLES);
        for (std::size_t i = 0; i < gauge_ui::STRIP_SAMPLES; i++) {
            out.strip[i] = render.strip->sample(i);
        }
    }
    out.trail_count = 0;
    out.has_envelope = false;
    if (render.gforce != nullptr) {
        out.trail_count = render.gforce->trail_count();
        for (uint8_t i = 0; i < out.trail_count; i++) {
            out.trail[i] = render.gforce->trail(i);
        }
        out.has_envelope = true;
        for (std::size_t d = 0; d < gauge_ui::GFORCE_DIRECTIONS; d++) {
            out.envelope[d] = render.gforce->envelope(d);
        }
    }
    out.has_trace = false;
    if (render.xy != nullptr) {
        out.has_trace = true;
        for (std::size_t bin = 0; bin < gauge_ui::XY_BINS; bin++) {
            out.trace[bin] = render.xy->y(bin);
        }
    }
    out.reference_count = 0;
    if (render.reference_points != nullptr) {
        const uint8_t count = render.reference_point_count > gauge_ui::MAX_REFERENCE_POINTS_PER_WIDGET
                                  ? static_cast<uint8_t>(gauge_ui::MAX_REFERENCE_POINTS_PER_WIDGET)
                                  : render.reference_point_count;
        out.reference_count = count;
        for (uint8_t i = 0; i < count; i++) {
            out.reference[i] = render.reference_points[i];
        }
    }
}

namespace {

// The kinds whose indicator is an arc end or a bar end: dial, dual, bar, columns, and number's
// level bar. A lamp's state, a dot, a trace and a strip's samples are not indicators.
bool eases(WidgetKind kind) {
    switch (kind) {
        case WidgetKind::DIAL:
        case WidgetKind::NUMBER:
        case WidgetKind::BAR:
        case WidgetKind::DUAL:
        case WidgetKind::COLUMNS:
            return true;
        default:
            return false;
    }
}

// The value held to the scale, as the painter's fraction() draws it, so an indicator past the
// scale's end does not spend its easing out of sight.
float on_scale(const ChannelSpec& spec, float value) {
    if (!(spec.maximum > spec.minimum)) {
        return value;
    }
    return value < spec.minimum ? spec.minimum : (value > spec.maximum ? spec.maximum : value);
}

// Where an easing from `from` to `to`, started at `start_ms`, has the indicator at `now_ms`. Ease
// out: fast at first, so the indicator keeps up with a value that changes every frame, and
// settling at the end. The curve is the firmware's; docs/18 gives only the time.
float eased_at(float from, float to, uint32_t start_ms, uint32_t now_ms, uint32_t easing_ms) {
    const uint32_t elapsed = now_ms - start_ms;
    if (elapsed >= easing_ms || !std::isfinite(from)) {
        return to;
    }
    const float t = static_cast<float>(elapsed) / static_cast<float>(easing_ms);
    return from + (to - from) * (1.0f - (1.0f - t) * (1.0f - t));
}

}  // namespace

bool ease_indicators(const WidgetScene& before, WidgetScene& next, uint32_t now_ms, uint32_t easing_ms) {
    if (!eases(next.kind)) {
        return false;
    }
    bool moving = false;
    for (uint8_t c = 0; c < next.channel_count; c++) {
        const ChannelLive& was = before.live[c];
        ChannelLive& live = next.live[c];
        if (live.state != WidgetState::VALUE || !std::isfinite(live.value)) {
            continue;
        }
        const float target = on_scale(next.spec[c], live.value);
        if (easing_ms == 0 || was.state != WidgetState::VALUE || !std::isfinite(was.indicator)) {
            live.indicator = target;
            live.ease_from = target;
            live.ease_start_ms = now_ms;
            continue;
        }
        // A new value starts a new easing from where the last one has the indicator now, not from
        // where it was last drawn: a value that changes every frame would otherwise restart the
        // easing at its first instant each time, and the indicator would never move. The same
        // value carries on with the easing `next` copied from `before`.
        const float was_target = on_scale(next.spec[c], was.value);
        if (target != was_target) {
            live.ease_from = eased_at(was.ease_from, was_target, was.ease_start_ms, now_ms, easing_ms);
            live.ease_start_ms = now_ms;
        }
        live.indicator = eased_at(live.ease_from, target, live.ease_start_ms, now_ms, easing_ms);
        moving = moving || live.indicator != target;
    }
    return moving;
}

}  // namespace gauge_render
}  // namespace obduck
