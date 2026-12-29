#include "obduck/gauge_render/renderer.hpp"

#include "canvas.hpp"
#include "painter.hpp"
#include "prims.hpp"
#include "scene.hpp"
#include "settings.hpp"

#include <cstring>
#include <new>

namespace obduck {
namespace gauge_render {

using gauge_ui::RenderPlan;
using gauge_ui::ScreenState;
using gauge_ui::View;
using gauge_ui::WidgetState;

namespace {

constexpr int32_t PANEL_PX = 466;
// How far a widget may draw outside its bounds: a bar's over-range chevron sits 4 to 16 px past
// its end (gen.py).
constexpr int32_t EXT_DRAW_PX = 24;
// The areas one apply gathers before they are joined to what LVGL keeps: a full ring in slices is
// about fifty.
constexpr std::size_t MAX_QUEUED_AREAS = 192;
// How long an apply waits for LVGL to refresh the last apply's areas before it stops waiting.
constexpr uint32_t OUTSTANDING_GIVE_UP_MS = 250;
// The room a diff is given at least: past this, what is queued is joined first.
constexpr std::size_t MIN_DIFF_ROOM = 64;
// No widget's primitives are in State::before.
constexpr int16_t NOT_PAINTED = -1;

int64_t area_px(const lv_area_t& a) {
    return static_cast<int64_t>(a.x2 - a.x1 + 1) * static_cast<int64_t>(a.y2 - a.y1 + 1);
}

lv_area_t join(const lv_area_t& a, const lv_area_t& b) {
    lv_area_t u;
    u.x1 = a.x1 < b.x1 ? a.x1 : b.x1;
    u.y1 = a.y1 < b.y1 ? a.y1 : b.y1;
    u.x2 = a.x2 > b.x2 ? a.x2 : b.x2;
    u.y2 = a.y2 > b.y2 ? a.y2 : b.y2;
    return u;
}

const gauge_styles::StyleTables& first_tables() {
    return gauge_styles::STYLES[0];
}

// The first compiled style in its first (dark) palette, for a widget with no style record.
const gauge_ui::GaugeStyle& default_style() {
    static gauge_ui::GaugeStyle style;
    static bool made = false;
    if (!made) {
        const gauge_styles::Palette& p = first_tables().palettes[0];
        style.style = static_cast<gauge_ui::StyleId>(first_tables().style);
        style.value_font = static_cast<gauge_ui::ValueFont>(p.value_font);
        style.light_face = p.light_face;
        style.colors.background_rgb = p.roles[0].rgb888;
        style.colors.foreground_rgb = p.roles[1].rgb888;
        style.colors.accent_rgb = p.roles[2].rgb888;
        style.colors.muted_rgb = p.roles[3].rgb888;
        style.colors.warning_rgb = p.roles[4].rgb888;
        style.colors.track_rgb = p.roles[5].rgb888;
        style.colors.accent2_rgb = p.roles[6].rgb888;
        made = true;
    }
    return style;
}

}  // namespace

struct GaugeRenderer::State {
    WidgetScene scenes[gauge_ui::MAX_WIDGETS_PER_VIEW];
    WidgetScene next;
    PrimList before;
    PrimList after;
    // Which widget's primitives `before` holds, so a refresh of many small areas paints each
    // widget once and not once an area.
    int16_t painted = NOT_PAINTED;
    // One apply's rectangles, and for each its cheapest partner to join and what joining costs,
    // here and not on the caller's stack: the Gauge applies plans on its 10 KB main task.
    lv_area_t queued[MAX_QUEUED_AREAS];
    int64_t join_cost[MAX_QUEUED_AREAS];
    uint16_t join_partner[MAX_QUEUED_AREAS];
    std::size_t queued_count = 0;

    // The system screen and the overlays as last drawn.
    bool system_shown = false;
    gauge_styles::SystemScreenId system_screen = gauge_styles::SystemScreenId::WAITING_FOR_VEHICLE;
    uint32_t system_now_ms = 0;
    SystemTexts system_texts;
    char reason[32] = {};
    char notice[64] = {};
    char device_1[24] = {};
    char device_2[24] = {};
    char action[24] = {};
    bool badge = false;
    bool built_in = false;
    // Settings mode's page as last drawn, and the one an apply draws next (D-104).
    bool settings_shown = false;
    SettingsScene settings;
    SettingsScene settings_next;
    // The overlays' and the root's colours: the first widget's palette, or the first style's
    // default palette in a view with no widgets.
    const gauge_styles::StyleTables* overlay_tables = nullptr;
    ScenePalette overlay_palette;
};

static_assert(sizeof(GaugeRenderer::State) <= GaugeRenderer::STATE_BYTES,
              "GaugeRenderer::STATE_BYTES is too small for its State");

GaugeRenderer::State& GaugeRenderer::state() {
    return *reinterpret_cast<State*>(storage_);
}

const GaugeRenderer::State& GaugeRenderer::state() const {
    return *reinterpret_cast<const State*>(storage_);
}

GaugeRenderer::GaugeRenderer() {
    new (storage_) State();
    State& s = state();
    s.overlay_tables = &first_tables();
    const gauge_styles::Palette& p = first_tables().palettes[0];
    for (std::size_t i = 0; i < gauge_styles::ROLE_COUNT; i++) {
        s.overlay_palette.roles[i] = p.roles[i].rgb888;
    }
}

GaugeRenderer::~GaugeRenderer() {
    if (root_ != nullptr) {
        lv_obj_delete(root_);
        root_ = nullptr;
    }
    state().~State();
}

void GaugeRenderer::on_ext_draw_size(lv_event_t* event) {
    lv_event_set_ext_draw_size(event, EXT_DRAW_PX);
}

void GaugeRenderer::on_widget_draw(lv_event_t* event) {
    Slot* slot = static_cast<Slot*>(lv_event_get_user_data(event));
    if (slot == nullptr || slot->owner == nullptr) {
        return;
    }
    State& s = slot->owner->state();
    if (s.system_shown || s.settings_shown) {
        return;
    }
    // `before` is free between applies: LVGL draws inside lv_timer_handler(), never during one. A
    // refresh of many small areas draws this widget in each; it is painted once.
    if (s.painted != slot->index) {
        paint(s.scenes[slot->index], s.before);
        s.painted = slot->index;
    }
    draw_prims(s.before, lv_event_get_layer(event));
}

void GaugeRenderer::on_system_draw(lv_event_t* event) {
    GaugeRenderer* owner = static_cast<GaugeRenderer*>(lv_event_get_user_data(event));
    State& s = owner->state();
    if (s.settings_shown) {
        // Settings mode's page, on the system screens' object: above everything, the whole panel.
        paint_settings(s.settings, s.overlay_palette, owner->shift_x_, owner->shift_y_, s.after);
        draw_prims(s.after, lv_event_get_layer(event));
        return;
    }
    if (!s.system_shown) {
        return;
    }
    // In `after`, which is also free between applies, so `before` keeps the widget painted last.
    paint_system(s.system_screen, s.system_now_ms, s.system_texts, owner->shift_x_, owner->shift_y_, s.after);
    draw_prims(s.after, lv_event_get_layer(event));
}

void GaugeRenderer::on_overlay_draw(lv_event_t* event) {
    GaugeRenderer* owner = static_cast<GaugeRenderer*>(lv_event_get_user_data(event));
    State& s = owner->state();
    // LVGL is refreshing: whatever was invalidated is being drawn now.
    owner->outstanding_ = false;
    if (s.system_shown || s.settings_shown) {
        return;
    }
    // The overlay covers the panel, so it is drawn in every area: in `after`, so `before` keeps the
    // widget painted last.
    s.after.clear();
    if (s.built_in) {
        paint_built_in_notice(*s.overlay_tables, s.overlay_palette, s.after);
    }
    // The degraded badge is drawn last, on top of everything (docs/18).
    if (s.badge) {
        paint_degraded_badge(*s.overlay_tables, s.overlay_palette, s.after);
    }
    draw_prims(s.after, lv_event_get_layer(event));
}

bool GaugeRenderer::build_view(lv_obj_t* parent, const View& view, const gauge_ui::GaugeStyle* styles,
                               uint8_t style_count) {
    const gauge_ui::GaugeStyle* widget_styles[gauge_ui::MAX_WIDGETS_PER_VIEW] = {};
    for (uint8_t i = 0; i < view.widget_count && i < gauge_ui::MAX_WIDGETS_PER_VIEW; i++) {
        const uint8_t index = view.widgets[i].style_index;
        widget_styles[i] = (styles != nullptr && index < style_count) ? &styles[index] : nullptr;
    }
    return build_view(parent, view, widget_styles);
}

bool GaugeRenderer::build_view(lv_obj_t* parent, const View& view,
                               const gauge_ui::GaugeStyle* const (&widget_styles)[gauge_ui::MAX_WIDGETS_PER_VIEW]) {
    if (parent == nullptr) {
        return false;
    }
    if (root_ != nullptr) {
        // Deleted whole, never patched: a half-replaced view is the staged-object failure
        // invariant 14 forbids, on screen instead of in flash.
        lv_obj_delete(root_);
        root_ = nullptr;
    }
    State& s = state();
    widget_count_ = view.widget_count > gauge_ui::MAX_WIDGETS_PER_VIEW
                        ? static_cast<uint8_t>(gauge_ui::MAX_WIDGETS_PER_VIEW)
                        : view.widget_count;
    brightness_cap_ = 100;
    s.overlay_tables = &first_tables();
    {
        const gauge_styles::Palette& p = first_tables().palettes[0];
        s.overlay_palette = ScenePalette();
        for (std::size_t r = 0; r < gauge_styles::ROLE_COUNT; r++) {
            s.overlay_palette.roles[r] = p.roles[r].rgb888;
        }
    }
    s.queued_count = 0;
    s.painted = NOT_PAINTED;
    for (uint8_t i = 0; i < widget_count_; i++) {
        const gauge_ui::GaugeStyle& style = widget_styles[i] != nullptr ? *widget_styles[i] : default_style();
        const gauge_styles::StyleTables* tables = gauge_styles::style_tables(static_cast<uint8_t>(style.style));
        if (tables == nullptr) {
            tables = &first_tables();
        }
        scene_from_layout(view, i, *tables, style, s.scenes[i]);
        s.scenes[i].x += shift_x_;
        s.scenes[i].y += shift_y_;
        if (style.light_face) {
            brightness_cap_ = LIGHT_FACE_BRIGHTNESS_CAP_PERCENT;
        }
        if (i == 0) {
            s.overlay_tables = tables;
            s.overlay_palette = s.scenes[0].palette;
        }
    }

    root_ = lv_obj_create(parent);
    lv_obj_remove_style_all(root_);
    lv_obj_set_size(root_, PANEL_PX, PANEL_PX);
    lv_obj_set_pos(root_, shift_x_, shift_y_);
    lv_obj_set_style_bg_color(root_, lv_color_hex(s.overlay_palette.roles[0]), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(root_, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_scrollable(root_, false);

    for (uint8_t i = 0; i < gauge_ui::MAX_WIDGETS_PER_VIEW; i++) {
        widgets_[i] = nullptr;
    }
    for (uint8_t i = 0; i < widget_count_; i++) {
        const gauge_ui::Widget& widget = view.widgets[i];
        lv_obj_t* obj = lv_obj_create(root_);
        lv_obj_remove_style_all(obj);
        lv_obj_set_pos(obj, widget.x, widget.y);
        lv_obj_set_size(obj, widget.width, widget.height);
        lv_obj_set_clickable(obj, false);
        lv_obj_set_scrollable(obj, false);
        // Input lands on the root, so a press anywhere is a gesture or a long press.
        lv_obj_set_event_bubble(obj, true);
        slots_[i].owner = this;
        slots_[i].index = i;
        lv_obj_add_event_cb(obj, on_widget_draw, LV_EVENT_DRAW_MAIN, &slots_[i]);
        lv_obj_add_event_cb(obj, on_ext_draw_size, LV_EVENT_REFR_EXT_DRAW_SIZE, nullptr);
        lv_obj_refresh_ext_draw_size(obj);
        widgets_[i] = obj;
    }

    system_ = lv_obj_create(root_);
    lv_obj_remove_style_all(system_);
    lv_obj_set_pos(system_, 0, 0);
    lv_obj_set_size(system_, PANEL_PX, PANEL_PX);
    lv_obj_set_clickable(system_, false);
    lv_obj_set_event_bubble(system_, true);
    lv_obj_add_event_cb(system_, on_system_draw, LV_EVENT_DRAW_MAIN, this);

    overlay_ = lv_obj_create(root_);
    lv_obj_remove_style_all(overlay_);
    lv_obj_set_pos(overlay_, 0, 0);
    lv_obj_set_size(overlay_, PANEL_PX, PANEL_PX);
    lv_obj_set_clickable(overlay_, false);
    lv_obj_set_event_bubble(overlay_, true);
    lv_obj_add_event_cb(overlay_, on_overlay_draw, LV_EVENT_DRAW_MAIN, this);

    s.system_shown = false;
    s.settings_shown = false;
    s.badge = false;
    s.built_in = false;
    force_ = true;
    clock_started_ = false;
    outstanding_ = false;
    for (bool& pending : pending_) {
        pending = false;
    }
    for (bool& moving : moving_) {
        moving = false;
    }
    return true;
}

void GaugeRenderer::queue_diff(const PrimList& before, const PrimList& after) {
    State& s = state();
    // A diff short of room would have to join its areas into boxes; join what is queued first.
    if (MAX_QUEUED_AREAS - s.queued_count < MIN_DIFF_ROOM) {
        join_queued();
    }
    s.queued_count += diff(before, after, s.queued + s.queued_count, MAX_QUEUED_AREAS - s.queued_count);
}

namespace {

// What joining two areas costs: the pixels the joined box adds over the two. Negative when they
// overlap, which LVGL would otherwise draw and send twice.
int64_t join_cost(const lv_area_t& a, const lv_area_t& b) {
    return area_px(join(a, b)) - area_px(a) - area_px(b);
}

}  // namespace

void GaugeRenderer::join_queued() {
    State& s = state();
    lv_area_t* q = s.queued;
    // On the panel, clipped, and on the even boundaries the Gauge's panels address (the display
    // layer rounds them the same way), so what is joined below is what is sent.
    std::size_t n = 0;
    for (std::size_t i = 0; i < s.queued_count; i++) {
        lv_area_t a = q[i];
        a.x1 = (a.x1 < 0 ? 0 : a.x1) & ~static_cast<int32_t>(1);
        a.y1 = (a.y1 < 0 ? 0 : a.y1) & ~static_cast<int32_t>(1);
        a.x2 = (a.x2 >= PANEL_PX ? PANEL_PX - 1 : a.x2) | 1;
        a.y2 = (a.y2 >= PANEL_PX ? PANEL_PX - 1 : a.y2) | 1;
        if (a.x2 >= a.x1 && a.y2 >= a.y1) {
            q[n++] = a;
        }
    }
    // Join while there are more than LVGL keeps, or while a join costs fewer pixels than an area
    // does, cheapest first. Each area keeps its cheapest partner, so a join recomputes only the
    // areas it touched.
    int64_t* cost = s.join_cost;
    uint16_t* partner = s.join_partner;
    const auto best_for = [&](std::size_t i) {
        cost[i] = INT64_MAX;
        partner[i] = static_cast<uint16_t>(i);
        for (std::size_t j = 0; j < n; j++) {
            if (j != i) {
                const int64_t c = join_cost(q[i], q[j]);
                if (c < cost[i]) {
                    cost[i] = c;
                    partner[i] = static_cast<uint16_t>(j);
                }
            }
        }
    };
    for (std::size_t i = 0; i < n; i++) {
        best_for(i);
    }
    while (n > 1) {
        std::size_t i = 0;
        for (std::size_t k = 1; k < n; k++) {
            if (cost[k] < cost[i]) {
                i = k;
            }
        }
        if (n <= MAX_AREAS_PER_APPLY && cost[i] > static_cast<int64_t>(AREA_COST_PX)) {
            break;
        }
        std::size_t j = partner[i];
        q[i] = join(q[i], q[j]);
        // The last area takes j's place.
        const std::size_t last = n - 1;
        q[j] = q[last];
        cost[j] = cost[last];
        partner[j] = partner[last];
        n--;
        if (i == last) {
            i = j;
        }
        for (std::size_t k = 0; k < n; k++) {
            if (partner[k] == last) {
                partner[k] = static_cast<uint16_t>(j);
            }
        }
        best_for(i);
        for (std::size_t k = 0; k < n; k++) {
            if (k == i) {
                continue;
            }
            if (partner[k] == i || partner[k] == j || k == j) {
                best_for(k);
                continue;
            }
            const int64_t c = join_cost(q[k], q[i]);
            if (c < cost[k]) {
                cost[k] = c;
                partner[k] = static_cast<uint16_t>(i);
            }
        }
    }
    s.queued_count = n;
}

bool GaugeRenderer::flush_areas() {
    State& s = state();
    join_queued();
    const std::size_t n = s.queued_count;
    uint32_t pixels = 0;
    // Whether LVGL kept any: one outside the root's visible part (a burn-in shift moves the root)
    // is dropped, and then there is no refresh to wait for.
    bool kept = false;
    for (std::size_t i = 0; i < n; i++) {
        kept = lv_obj_invalidate_area(root_, &s.queued[i]) == LV_RESULT_OK || kept;
        pixels += static_cast<uint32_t>(area_px(s.queued[i]));
    }
    stats_.last_areas = static_cast<uint32_t>(n);
    stats_.last_pixels = pixels;
    stats_.areas_invalidated += static_cast<uint32_t>(n);
    stats_.pixels_invalidated += pixels;
    s.queued_count = 0;
    return kept;
}

void GaugeRenderer::set_shift(int8_t shift_x, int8_t shift_y) {
    State& s = state();
    const float dx = static_cast<float>(shift_x - shift_x_);
    const float dy = static_cast<float>(shift_y - shift_y_);
    shift_x_ = shift_x;
    shift_y_ = shift_y;
    for (uint8_t i = 0; i < widget_count_; i++) {
        s.scenes[i].x += dx;
        s.scenes[i].y += dy;
    }
    // Everything moved: LVGL repaints the root's old and new places itself.
    lv_obj_set_pos(root_, shift_x, shift_y);
}

namespace {

// The edge band: blinking for the first blink_ms of the newest warning, then lit.
bool band_lit(const WidgetScene& scene, const RenderPlan& plan, uint8_t index) {
    bool warning = false;
    uint32_t since = 0;
    for (uint8_t c = 0; c < scene.channel_count; c++) {
        const gauge_ui::ChannelRender* channel = plan.channel(index, c);
        if (channel != nullptr && channel->state == WidgetState::VALUE && channel->warning) {
            if (!warning || static_cast<int32_t>(channel->warning_since_ms - since) > 0) {
                since = channel->warning_since_ms;
            }
            warning = true;
        }
    }
    if (!warning) {
        return false;
    }
    const gauge_styles::WarningTiming& timing = scene.tables->warning;
    const uint32_t elapsed = plan.now_ms - since;
    if (elapsed >= timing.blink_ms || timing.blink_hz <= 0.0f) {
        return true;
    }
    const uint32_t half = static_cast<uint32_t>(500.0f / timing.blink_hz);
    return half == 0 || (elapsed / half) % 2u == 0u;
}

bool system_screen_of(ScreenState screen, gauge_styles::SystemScreenId& out) {
    switch (screen) {
        case ScreenState::DICTIONARY_UPDATING:
            out = gauge_styles::SystemScreenId::DICTIONARY_UPDATING;
            return true;
        case ScreenState::WAITING_FOR_VEHICLE:
            out = gauge_styles::SystemScreenId::WAITING_FOR_VEHICLE;
            return true;
        case ScreenState::INCOMPATIBLE:
            out = gauge_styles::SystemScreenId::INCOMPATIBLE;
            return true;
        case ScreenState::OK:
        case ScreenState::DEGRADED:
        case ScreenState::NO_SIGNAL:
            break;
    }
    return false;
}

void copy_text(char* out, std::size_t size, const char* text) {
    if (text == nullptr) {
        out[0] = '\0';
        return;
    }
    std::strncpy(out, text, size - 1);
    out[size - 1] = '\0';
}

}  // namespace

bool GaugeRenderer::apply(const RenderPlan& plan, const ApplyOptions& options) {
    if (root_ == nullptr) {
        return true;
    }
    stats_.applies++;
    stats_.last_areas = 0;
    stats_.last_pixels = 0;
    // The refresh cap, by the plans' clock. The first apply after a build draws at once.
    const uint32_t period_us = refresh_hz_ == 0 ? 0u : 1000000u / refresh_hz_;
    if (force_ || !clock_started_) {
        credit_us_ = period_us;
        clock_started_ = true;
    } else {
        uint32_t elapsed_ms = plan.now_ms - last_apply_ms_;
        elapsed_ms = elapsed_ms > 1000u ? 1000u : elapsed_ms;
        credit_us_ += elapsed_ms * 1000u;
        credit_us_ = credit_us_ > 2u * period_us ? 2u * period_us : credit_us_;
    }
    last_apply_ms_ = plan.now_ms;
    // A refresh that never came (the display stopped refreshing, or covered the root whole) is not
    // waited for past this: the worst a wrong guess costs is one whole-screen refresh.
    if (outstanding_ && plan.now_ms - outstanding_since_ms_ > OUTSTANDING_GIVE_UP_MS) {
        outstanding_ = false;
    }
    if (!force_ && (credit_us_ < period_us || outstanding_)) {
        // Not yet: keep which widgets changed, and draw them with the next plan that may draw.
        const uint8_t count = plan.widget_count < widget_count_ ? plan.widget_count : widget_count_;
        for (uint8_t i = 0; i < count; i++) {
            pending_[i] = pending_[i] || plan.widgets[i].dirty;
        }
        stats_.deferred++;
        return false;
    }
    if (draw(plan, options)) {
        credit_us_ -= period_us;
        outstanding_ = true;
        outstanding_since_ms_ = plan.now_ms;
    }
    return true;
}

bool GaugeRenderer::draw(const RenderPlan& plan, const ApplyOptions& options) {
    State& s = state();
    s.painted = NOT_PAINTED;
    if (plan.shift_x != shift_x_ || plan.shift_y != shift_y_) {
        set_shift(plan.shift_x, plan.shift_y);
        force_ = true;
    }

    // ---- Settings mode's page (D-104): drawn whole on entering, then only what a page change or
    // "Peaks reset" changes. Leaving repaints the whole view, as the plan now has it.
    if (options.settings != nullptr) {
        settings_scene_from(*options.settings, s.settings_next);
        if (!s.settings_shown || force_) {
            s.settings_shown = true;
            s.system_shown = false;
            s.settings = s.settings_next;
            lv_obj_invalidate(root_);
            lv_obj_move_foreground(system_);
            force_ = false;
            count_whole_screen();
            return true;
        }
        if (same_settings(s.settings, s.settings_next)) {
            return false;
        }
        paint_settings(s.settings, s.overlay_palette, shift_x_, shift_y_, s.before);
        paint_settings(s.settings_next, s.overlay_palette, shift_x_, shift_y_, s.after);
        s.settings = s.settings_next;
        queue_diff(s.before, s.after);
        return flush_areas();
    }
    if (s.settings_shown) {
        s.settings_shown = false;
        force_ = true;
    }

    // ---- The system screens: drawn whole once, then only what moves (the dots, the arc).
    gauge_styles::SystemScreenId screen = gauge_styles::SystemScreenId::WAITING_FOR_VEHICLE;
    const bool system = system_screen_of(plan.screen, screen);
    if (system) {
        SystemTexts texts;
        copy_text(s.reason, sizeof(s.reason), options.reason);
        copy_text(s.notice, sizeof(s.notice), options.notice);
        copy_text(s.device_1, sizeof(s.device_1), options.device_1);
        copy_text(s.device_2, sizeof(s.device_2), options.device_2);
        copy_text(s.action, sizeof(s.action), options.action);
        texts.reason = options.reason != nullptr ? s.reason : nullptr;
        texts.notice = s.notice;
        texts.device_1 = options.device_1 != nullptr ? s.device_1 : nullptr;
        texts.device_2 = options.device_2 != nullptr ? s.device_2 : nullptr;
        texts.action = options.action != nullptr ? s.action : nullptr;
        if (!s.system_shown || s.system_screen != screen || force_) {
            s.system_shown = true;
            s.system_screen = screen;
            s.system_now_ms = plan.now_ms;
            s.system_texts = texts;
            lv_obj_invalidate(root_);
            lv_obj_move_foreground(system_);
            force_ = false;
            count_whole_screen();
            return true;
        }
        paint_system(s.system_screen, s.system_now_ms, s.system_texts, shift_x_, shift_y_, s.before);
        paint_system(screen, plan.now_ms, texts, shift_x_, shift_y_, s.after);
        s.system_now_ms = plan.now_ms;
        s.system_texts = texts;
        queue_diff(s.before, s.after);
        return flush_areas();
    }
    if (s.system_shown) {
        s.system_shown = false;
        force_ = true;
    }

    // ---- The widgets.
    const bool full = force_;
    if (full) {
        lv_obj_invalidate(root_);
    }
    const uint8_t count = plan.widget_count < widget_count_ ? plan.widget_count : widget_count_;
    for (uint8_t i = 0; i < count; i++) {
        WidgetScene& current = s.scenes[i];
        const bool band = band_lit(current, plan, i);
        if (!full && !plan.widgets[i].dirty && !pending_[i] && !moving_[i] && band == current.band_on) {
            continue;
        }
        pending_[i] = false;
        s.next = current;
        scene_from_plan(plan, i, s.next);
        s.next.band_on = band;
        // A whole repaint draws every indicator at rest.
        const uint32_t easing_ms = easing_ && !full && current.tables != nullptr ? current.tables->indicator_easing_ms : 0u;
        moving_[i] = ease_indicators(current, s.next, plan.now_ms, easing_ms);
        stats_.widgets_repainted++;
        if (!full) {
            paint(current, s.before);
            paint(s.next, s.after);
            if (s.before.overflowed() || s.after.overflowed()) {
                stats_.list_overflows++;
            }
            queue_diff(s.before, s.after);
        }
        current = s.next;
    }

    // ---- The overlays: the degraded badge and the built-in notice.
    const bool badge = plan.screen == ScreenState::DEGRADED;
    if (badge != s.badge || options.built_in_notice != s.built_in) {
        s.before.clear();
        if (s.built_in) {
            paint_built_in_notice(*s.overlay_tables, s.overlay_palette, s.before);
        }
        if (s.badge) {
            paint_degraded_badge(*s.overlay_tables, s.overlay_palette, s.before);
        }
        s.after.clear();
        if (options.built_in_notice) {
            paint_built_in_notice(*s.overlay_tables, s.overlay_palette, s.after);
        }
        if (badge) {
            paint_degraded_badge(*s.overlay_tables, s.overlay_palette, s.after);
        }
        s.badge = badge;
        s.built_in = options.built_in_notice;
        if (!full) {
            queue_diff(s.before, s.after);
        }
    }
    bool invalidated = true;
    if (full) {
        s.queued_count = 0;
        count_whole_screen();
    } else {
        invalidated = flush_areas();
    }
    force_ = false;
    return invalidated;
}

void GaugeRenderer::count_whole_screen() {
    stats_.last_areas = 1;
    stats_.last_pixels = static_cast<uint32_t>(PANEL_PX * PANEL_PX);
    stats_.areas_invalidated++;
    stats_.pixels_invalidated += stats_.last_pixels;
}

}  // namespace gauge_render
}  // namespace obduck
