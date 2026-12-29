// gauge_render on the host: the painter, the dirty regions, the renderer's object tree and its
// memory, against LVGL 9.6.0 drawing into a 466 x 466 RGB565 framebuffer.
//
// The golden images are gauge_render_golden's (golden_harness.cpp). These tests prove what an
// image cannot: what a value change repaints, that the edge band blinks and then stays, that
// nothing allocates in steady state, and that the tables the renderer reads agree with
// style.json's own listed colours.

#include "host_display.hpp"
#include "obduck_test.hpp"

#include "canvas.hpp"
#include "painter.hpp"
#include "prims.hpp"
#include "scene.hpp"

#include "obduck/gauge_render/fonts.hpp"
#include "obduck/gauge_render/renderer.hpp"
#include "obduck/gauge_ui/interpreter.hpp"
#include "obduck/gauge_ui/layout.hpp"

#include "gauge_styles_generated.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <vector>

// Every C++ allocation in this program, counted while `g_counting` is set: the renderer's steady
// state must make none (D-092).
namespace {
std::size_t g_allocations = 0;
bool g_counting = false;
}  // namespace

void* operator new(std::size_t size) {
    if (g_counting) {
        g_allocations++;
    }
    void* p = std::malloc(size == 0 ? 1 : size);
    if (p == nullptr) {
        throw std::bad_alloc();
    }
    return p;
}

void operator delete(void* p) noexcept {
    std::free(p);
}

void operator delete(void* p, std::size_t) noexcept {
    std::free(p);
}

using namespace obduck;
using gauge_render::host::PANEL_PX;
using gauge_ui::WidgetKind;
using gauge_ui::WidgetState;

namespace {

const gauge_styles::StyleTables& rounded_ring() {
    return *gauge_styles::style_tables(1);
}

void start() {
    gauge_render::host::start();
}

gauge_ui::GaugeStyle style_for(uint8_t palette, gauge_ui::StyleId id = gauge_ui::StyleId::ROUNDED_RING) {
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

gauge_ui::Channel boost() {
    gauge_ui::Channel ch;
    std::snprintf(ch.label, sizeof(ch.label), "BOOST");
    std::snprintf(ch.signal_name, sizeof(ch.signal_name), "map_kpa");
    ch.unit = gauge_ui::DisplayUnit::BAR;
    ch.minimum = -1.0f;
    ch.maximum = 2.0f;
    ch.decimals = 2;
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

const WidgetKind KINDS[] = {WidgetKind::DIAL, WidgetKind::NUMBER, WidgetKind::BAR, WidgetKind::LAMP, WidgetKind::DUAL,
                            WidgetKind::COLUMNS, WidgetKind::GFORCE, WidgetKind::STRIP, WidgetKind::XY};
const WidgetState STATES[] = {WidgetState::VALUE, WidgetState::NO_DATA, WidgetState::UNAVAILABLE, WidgetState::BLOCKED};

// A one-widget view of `kind` over the whole face, its channels all boost-like.
void make_view(gauge_ui::View& view, WidgetKind kind, int x = 0, int y = 0, int w = 466, int h = 466) {
    view = gauge_ui::View();
    std::snprintf(view.name, sizeof(view.name), "test");
    // A lamp and a bar at the bounds the golden images draw them in; every other kind full face.
    if (w == 466 && kind == WidgetKind::LAMP) {
        x = 163, y = 193, w = 140, h = 80;
    } else if (w == 466 && kind == WidgetKind::BAR) {
        x = 80, y = 183, w = 306, h = 100;
    }
    gauge_ui::Widget widget;
    widget.kind = kind;
    widget.x = static_cast<int16_t>(x);
    widget.y = static_cast<int16_t>(y);
    widget.width = static_cast<uint16_t>(w);
    widget.height = static_cast<uint16_t>(h);
    widget.flags = gauge_ui::WIDGET_FLAG_SHOW_VALUE | gauge_ui::WIDGET_FLAG_SHOW_LABEL | gauge_ui::WIDGET_FLAG_SHOW_PEAK;
    gauge_ui::Channel channels[8];
    const uint8_t n = channels_of(kind);
    for (uint8_t i = 0; i < n; i++) {
        channels[i] = boost();
    }
    view.add(widget, channels, n);
}

// A plan for that view: every channel in `state`, at `value`.
void make_plan(gauge_ui::RenderPlan& plan, WidgetKind kind, WidgetState state, float value, uint32_t now_ms,
               bool warning = false, uint32_t warning_since = 0) {
    plan = gauge_ui::RenderPlan();
    plan.screen = gauge_ui::ScreenState::OK;
    plan.now_ms = now_ms;
    plan.widget_count = 1;
    const uint8_t n = channels_of(kind);
    plan.channel_count = n;
    gauge_ui::WidgetRender& w = plan.widgets[0];
    w.state = state;
    w.kind = kind;
    w.first_channel = 0;
    w.channel_count = n;
    w.dirty = true;
    for (uint8_t i = 0; i < n; i++) {
        gauge_ui::ChannelRender& c = plan.channels[i];
        c.state = state;
        c.value = state == WidgetState::VALUE ? value : gauge_ui::NOT_A_VALUE;
        c.warning = warning && state == WidgetState::VALUE;
        c.warning_since_ms = warning_since;
        c.unit = "bar";
        c.label = "BOOST";
        c.decimals = 2;
    }
    w.value = plan.channels[0].value;
}

std::vector<uint16_t> frame() {
    const uint16_t* fb = gauge_render::host::framebuffer();
    return std::vector<uint16_t>(fb, fb + PANEL_PX * PANEL_PX);
}

lv_obj_t* screen() {
    return lv_display_get_screen_active(lv_display_get_default());
}

// Renders `plan` into a freshly built tree: every pixel repainted.
std::vector<uint16_t> fresh(gauge_render::GaugeRenderer& renderer, const gauge_ui::View& view,
                            const gauge_ui::GaugeStyle& style, const gauge_ui::RenderPlan& plan) {
    renderer.build_view(screen(), view, &style, 1);
    renderer.apply(plan);
    gauge_render::host::refresh();
    return frame();
}

std::size_t differing(const std::vector<uint16_t>& a, const std::vector<uint16_t>& b) {
    std::size_t n = 0;
    for (std::size_t i = 0; i < a.size(); i++) {
        n += a[i] != b[i];
    }
    return n;
}

// The pixels that differ by more than one anti-aliasing level, one RGB565 step in a channel. A
// segment or a tick is a short slanted LVGL line, and LVGL's line mask decides a row's ends by the
// row's own span, which is the area being drawn: so a dash's corner can come out one level
// apart in an area cut through it and in a whole repaint. Every other pixel must match.
std::size_t differing_beyond_aa(const std::vector<uint16_t>& a, const std::vector<uint16_t>& b) {
    std::size_t n = 0;
    for (std::size_t i = 0; i < a.size(); i++) {
        const int dr = std::abs(static_cast<int>(a[i] >> 11) - static_cast<int>(b[i] >> 11));
        const int dg = std::abs(static_cast<int>((a[i] >> 5) & 0x3F) - static_cast<int>((b[i] >> 5) & 0x3F));
        const int db = std::abs(static_cast<int>(a[i] & 0x1F) - static_cast<int>(b[i] & 0x1F));
        n += dr > 1 || dg > 1 || db > 1;
    }
    return n;
}

// A change is drawn exactly as a whole repaint draws it; in a style of segments or ticks, to
// within an anti-aliasing level at a dash's corner, and no more than a handful of those.
void check_as_whole(gauge_ui::StyleId id, const std::vector<uint16_t>& incremental, const std::vector<uint16_t>& whole) {
    if (id != gauge_ui::StyleId::LED_SEGMENTS && id != gauge_ui::StyleId::TICK_SCALE) {
        OBDUCK_CHECK_EQ(differing(incremental, whole), 0u);
        return;
    }
    OBDUCK_CHECK_EQ(differing_beyond_aa(incremental, whole), 0u);
    OBDUCK_CHECK(differing(incremental, whole) <= 8u);
}

uint32_t pool_used() {
    lv_mem_monitor_t monitor;
    lv_mem_monitor(&monitor);
    return static_cast<uint32_t>(monitor.total_size - monitor.free_size);
}

std::size_t count_color(const std::vector<uint16_t>& image, uint16_t rgb565) {
    std::size_t n = 0;
    for (uint16_t px : image) {
        n += px == rgb565;
    }
    return n;
}

constexpr uint64_t PANEL_PIXELS = static_cast<uint64_t>(PANEL_PX) * PANEL_PX;

// Marks the plan clean, as the next plan of an unchanged view would be, and applies it every 20 ms
// tick until `until_ms`, refreshing after each: the frames an easing draws on its own.
void settle(gauge_render::GaugeRenderer& renderer, gauge_ui::RenderPlan& plan, uint32_t until_ms) {
    for (uint8_t i = 0; i < plan.widget_count; i++) {
        plan.widgets[i].dirty = false;
    }
    for (uint8_t c = 0; c < plan.channel_count; c++) {
        plan.channels[c].dirty = false;
    }
    for (uint32_t t = plan.now_ms + 20u; t <= until_ms; t += 20u) {
        plan.now_ms = t;
        gauge_render::host::set_time(t);
        renderer.apply(plan);
        gauge_render::host::refresh();
    }
}

// A full-face dial's pixels, split at a radius: the ring (the track and the indicator) outside,
// the value text inside. rounded_ring's widest value text reaches about 170 px from the centre,
// and its ring starts at about 180 px.
constexpr int32_t RING_FROM_PX = 178;

bool in_ring(std::size_t index) {
    const int32_t dx = static_cast<int32_t>(index % PANEL_PX) - PANEL_PX / 2;
    const int32_t dy = static_cast<int32_t>(index / PANEL_PX) - PANEL_PX / 2;
    return dx * dx + dy * dy >= RING_FROM_PX * RING_FROM_PX;
}

std::size_t differing_in(const std::vector<uint16_t>& a, const std::vector<uint16_t>& b, bool ring) {
    std::size_t n = 0;
    for (std::size_t i = 0; i < a.size(); i++) {
        n += a[i] != b[i] && in_ring(i) == ring;
    }
    return n;
}

// A strip's record for `plan`'s widget: a slow wave over the whole window, with a gap of four
// samples, then `extra` samples more (each one scrolls the plot by one).
void strip_record(gauge_ui::StripHistory& history, gauge_ui::RenderPlan& plan, int extra) {
    history.reset(30000);
    for (int i = 0; i < 70 + extra; i++) {
        const bool gap = i >= 40 && i < 44;
        history.advance(static_cast<uint32_t>(i) * 500u, !gap, 0.6f + 0.9f * std::sin(static_cast<float>(i) * 0.3f));
    }
    plan.widgets[0].strip = &history;
}

const gauge_styles::KindTables& kind_tables_of(const gauge_styles::StyleTables& t, WidgetKind kind) {
    const gauge_styles::KindTables* tables[] = {&t.dial, &t.number, &t.bar, &t.lamp, &t.dual,
                                               &t.columns, &t.gforce, &t.strip, &t.xy};
    return *tables[static_cast<int>(kind)];
}

}  // namespace

// First, so LVGL's pool peak is this test's: eight widgets, the most a view holds, built and
// drawn whole and then changing. The Gauge's pool is 40 KB (CONFIG_LV_MEM_SIZE).
OBDUCK_TEST(eight_widgets_build_and_draw_within_the_gauges_lvgl_pool) {
    start();
    const uint32_t before = pool_used();
    static gauge_ui::View view;
    view = gauge_ui::View();
    std::snprintf(view.name, sizeof(view.name), "eight");
    const WidgetKind kinds[8] = {WidgetKind::DIAL, WidgetKind::NUMBER, WidgetKind::BAR, WidgetKind::LAMP,
                                 WidgetKind::DUAL, WidgetKind::STRIP, WidgetKind::GFORCE, WidgetKind::XY};
    for (int i = 0; i < 8; i++) {
        gauge_ui::Widget widget;
        widget.kind = kinds[i];
        widget.x = static_cast<int16_t>(40 + (i % 3) * 130);
        widget.y = static_cast<int16_t>(40 + (i / 3) * 130);
        widget.width = 120;
        widget.height = 120;
        widget.flags = gauge_ui::WIDGET_FLAG_SHOW_VALUE | gauge_ui::WIDGET_FLAG_SHOW_LABEL;
        gauge_ui::Channel channels[2] = {boost(), boost()};
        OBDUCK_CHECK(view.add(widget, channels, channels_of(kinds[i])));
    }
    static gauge_render::GaugeRenderer renderer;
    const gauge_ui::GaugeStyle style = style_for(0);
    OBDUCK_CHECK(renderer.build_view(screen(), view, &style, 1));
    const uint32_t built = pool_used();
    static gauge_ui::RenderPlan plan;
    plan = gauge_ui::RenderPlan();
    plan.widget_count = 8;
    plan.screen = gauge_ui::ScreenState::OK;
    uint8_t channel = 0;
    for (uint8_t i = 0; i < 8; i++) {
        gauge_ui::WidgetRender& w = plan.widgets[i];
        w.kind = kinds[i];
        w.state = WidgetState::VALUE;
        w.first_channel = channel;
        w.channel_count = channels_of(kinds[i]);
        for (uint8_t c = 0; c < w.channel_count; c++) {
            plan.channels[channel].state = WidgetState::VALUE;
            plan.channels[channel].value = 0.5f;
            plan.channels[channel].unit = "bar";
            channel++;
        }
    }
    plan.channel_count = channel;
    for (uint32_t t = 0; t < 20; t++) {
        plan.now_ms = t * 20u;
        for (uint8_t c = 0; c < plan.channel_count; c++) {
            plan.channels[c].value = 0.5f + 0.05f * static_cast<float>(t % 7);
            plan.channels[c].dirty = true;
        }
        for (uint8_t i = 0; i < 8; i++) {
            plan.widgets[i].dirty = true;
        }
        gauge_render::host::set_time(plan.now_ms);
        renderer.apply(plan);
        gauge_render::host::refresh();
    }
    lv_mem_monitor_t monitor;
    lv_mem_monitor(&monitor);
    std::printf("    LVGL pool: %u B before, %u B with the eight-widget tree, %u B peak while drawing; "
                "renderer object %u B\n",
                static_cast<unsigned>(before), static_cast<unsigned>(built), static_cast<unsigned>(monitor.max_used),
                static_cast<unsigned>(sizeof(gauge_render::GaugeRenderer)));
    OBDUCK_CHECK(monitor.max_used < 40960u);
    OBDUCK_CHECK(renderer.stats().list_overflows == 0u);
}

OBDUCK_TEST(every_kind_paints_every_state_inside_its_lists_and_only_parts_its_draw_order_names) {
    start();
    static gauge_ui::View view;
    static gauge_ui::RenderPlan plan;
    static gauge_render::WidgetScene scene;
    static gauge_render::PrimList list;
    static gauge_ui::StripHistory history;
    // Every style, each in its own indicator mode.
    const gauge_ui::StyleId styles[] = {gauge_ui::StyleId::ROUNDED_RING, gauge_ui::StyleId::NEEDLE_DIAL,
                                        gauge_ui::StyleId::GLOW_ARC,     gauge_ui::StyleId::FLAT_BLOCK,
                                        gauge_ui::StyleId::LED_SEGMENTS, gauge_ui::StyleId::TICK_SCALE,
                                        gauge_ui::StyleId::FINE_LINE};
    for (gauge_ui::StyleId id : styles) {
        const gauge_styles::StyleTables& tables = *gauge_styles::style_tables(static_cast<uint8_t>(id));
        for (WidgetKind kind : KINDS) {
            make_view(view, kind);
            for (WidgetState state : STATES) {
                // In warning, so a glow layer takes its warning blend, and a strip with its record.
                make_plan(plan, kind, state, 1.9f, 1000, true);
                strip_record(history, plan, 0);
                gauge_render::scene_from_layout(view, 0, tables, style_for(0, id), scene);
                gauge_render::scene_from_plan(plan, 0, scene);
                gauge_render::paint(scene, list);
                OBDUCK_CHECK(!list.overflowed());
                // A number with no level bar has no static chrome: blocked draws nothing (docs/18).
                OBDUCK_CHECK(list.count() > 0 || (kind == WidgetKind::NUMBER && state == WidgetState::BLOCKED));
                const gauge_styles::KindTables& k = kind_tables_of(tables, kind);
                int last_rank = -1;
                for (std::size_t i = 0; i < list.count(); i++) {
                    int rank = -1;
                    for (uint8_t r = 0; r < k.draw_order_count; r++) {
                        if (k.draw_order[r].part == list.at(i).part) {
                            rank = r;
                            break;
                        }
                    }
                    OBDUCK_CHECK(rank >= 0);
                    // In the kind's draw order.
                    OBDUCK_CHECK(rank >= last_rank);
                    last_rank = rank;
                }
            }
        }
    }
}

OBDUCK_TEST(a_palettes_blends_computed_from_its_roles_are_the_ones_style_json_lists) {
    // A bundle carries seven roles and not the blends, so the renderer computes them by the
    // tables' rules. They must come out as style.json lists them, for every palette of every style.
    for (std::size_t s = 0; s < gauge_styles::STYLE_COUNT; s++) {
        const gauge_styles::StyleTables& t = gauge_styles::STYLES[s];
        for (uint8_t p = 0; p < t.palette_count; p++) {
            const gauge_styles::Palette& pal = t.palettes[p];
            gauge_ui::GaugeStyle style;
            uint32_t* roles[] = {&style.colors.background_rgb, &style.colors.foreground_rgb, &style.colors.accent_rgb,
                                 &style.colors.muted_rgb, &style.colors.warning_rgb, &style.colors.track_rgb,
                                 &style.colors.accent2_rgb};
            for (std::size_t r = 0; r < gauge_styles::ROLE_COUNT; r++) {
                *roles[r] = pal.roles[r].rgb888;
            }
            style.value_font = static_cast<gauge_ui::ValueFont>(pal.value_font);
            gauge_render::ScenePalette out;
            gauge_render::make_palette(t, style, out);
            for (std::size_t b = 0; b < gauge_styles::BLEND_COUNT; b++) {
                if (pal.has_blend[b]) {
                    OBDUCK_CHECK_EQ(out.blends[b], pal.blends[b].rgb888);
                }
            }
            OBDUCK_CHECK_EQ(out.single_hue, pal.single_hue);
            OBDUCK_CHECK_EQ(out.value_scale, pal.value_scale);
        }
    }
}

OBDUCK_TEST(gauge_uis_unit_text_is_the_generated_table_from_types_json) {
    for (uint8_t unit = 0; unit <= gauge_ui::DISPLAY_UNIT_LAST; unit++) {
        OBDUCK_CHECK(std::strcmp(gauge_ui::display_unit_text(static_cast<gauge_ui::DisplayUnit>(unit)),
                                 gauge_styles::unit_text(unit)) == 0);
    }
}

OBDUCK_TEST(rounded_rings_value_fonts_and_the_label_steps_are_compiled_and_steps_pick_by_the_rule) {
    const gauge_styles::StyleTables& t = rounded_ring();
    for (uint8_t p = 0; p < t.palette_count; p++) {
        OBDUCK_CHECK(gauge_render::value_font_compiled(t.palettes[p].value_font));
        for (uint8_t i = 0; i < t.type.value_count; i++) {
            OBDUCK_CHECK(gauge_render::compiled_value_font(t.palettes[p].value_font, t.type.value_px[i]) != nullptr);
        }
    }
    for (uint8_t i = 0; i < t.type.label_count; i++) {
        OBDUCK_CHECK(gauge_render::compiled_label_font(t.type.label_px[i]) != nullptr);
    }
    // The largest step not above the target, the smallest if none fits (style.json's rule).
    OBDUCK_CHECK_EQ(gauge_render::pick_step(t.type.value_px, t.type.value_count, 144.46f), 140);
    OBDUCK_CHECK_EQ(gauge_render::pick_step(t.type.value_px, t.type.value_count, 139.9f), 84);
    OBDUCK_CHECK_EQ(gauge_render::pick_step(t.type.value_px, t.type.value_count, 20.0f), 44);
}

namespace {

// One primitive list, drawn by its own object over the whole panel.
gauge_render::PrimList g_shape;

void draw_shape(lv_event_t* event) {
    gauge_render::draw_prims(g_shape, lv_event_get_layer(event));
}

// Draws g_shape alone on black and returns how many lit pixels lie outside every area
// prim_areas() gives for it, and the areas' total.
std::size_t pixels_outside_areas(uint64_t& areas_px, std::size_t& area_count) {
    lv_obj_t* obj = lv_obj_create(screen());
    lv_obj_remove_style_all(obj);
    lv_obj_set_pos(obj, 0, 0);
    lv_obj_set_size(obj, PANEL_PX, PANEL_PX);
    // Opaque black over whatever the other tests left on the screen.
    lv_obj_set_style_bg_color(obj, lv_color_black(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_add_event_cb(obj, draw_shape, LV_EVENT_DRAW_MAIN, nullptr);
    lv_obj_invalidate(screen());
    gauge_render::host::refresh();
    const std::vector<uint16_t> image = frame();
    lv_obj_delete(obj);
    static lv_area_t areas[256];
    area_count = 0;
    for (std::size_t i = 0; i < g_shape.count(); i++) {
        area_count += gauge_render::prim_areas(g_shape, g_shape.at(i), areas + area_count, 256 - area_count);
    }
    areas_px = 0;
    for (std::size_t a = 0; a < area_count; a++) {
        areas_px += static_cast<uint64_t>(areas[a].x2 - areas[a].x1 + 1) * static_cast<uint64_t>(areas[a].y2 - areas[a].y1 + 1);
    }
    std::size_t outside = 0;
    for (int32_t y = 0; y < PANEL_PX; y++) {
        for (int32_t x = 0; x < PANEL_PX; x++) {
            if (image[static_cast<std::size_t>(y) * PANEL_PX + x] == 0) {
                continue;
            }
            bool covered = false;
            for (std::size_t a = 0; a < area_count && !covered; a++) {
                covered = x >= areas[a].x1 && x <= areas[a].x2 && y >= areas[a].y1 && y <= areas[a].y2;
            }
            outside += covered ? 0u : 1u;
        }
    }
    return outside;
}

}  // namespace

OBDUCK_TEST(an_arcs_areas_are_slices_that_hold_every_pixel_it_draws) {
    start();
    struct ArcCase {
        float cx, cy, r, w, a0, a1;
        bool round;
    };
    // The edge band, a dial's track and indicators at every quadrant, spans across 0 and 360,
    // small rings, and a thick arc whose inner edge nearly reaches the centre.
    const ArcCase cases[] = {
        {233.0f, 233.0f, 227.6f, 7.0f, 0.0f, 360.0f, false},  {233.0f, 233.0f, 203.0f, 40.0f, 135.0f, 405.0f, true},
        {233.0f, 233.0f, 203.0f, 40.0f, 225.0f, 396.0f, true}, {233.0f, 233.0f, 203.0f, 40.0f, 10.0f, 80.0f, true},
        {233.0f, 233.0f, 203.0f, 40.0f, 100.0f, 170.0f, true}, {233.0f, 233.0f, 203.0f, 40.0f, 190.0f, 260.0f, true},
        {233.0f, 233.0f, 203.0f, 40.0f, 280.0f, 350.0f, true}, {233.0f, 233.0f, 150.0f, 12.0f, -30.0f, 30.0f, false},
        {233.0f, 233.0f, 150.0f, 12.0f, 330.0f, 390.0f, true}, {160.0f, 300.0f, 22.0f, 2.5f, 0.0f, 360.0f, false},
        {233.0f, 233.0f, 60.0f, 110.0f, 45.0f, 300.0f, true},  {233.0f, 233.0f, 203.0f, 40.0f, 300.0f, 300.5f, true},
    };
    for (const ArcCase& c : cases) {
        g_shape.clear();
        g_shape.arc(gauge_styles::Part::INDICATOR, 0, c.cx, c.cy, c.r, c.w, c.a0, c.a1, 0xFFFFFFu, c.round);
        uint64_t areas_px = 0;
        std::size_t count = 0;
        const std::size_t outside = pixels_outside_areas(areas_px, count);
        const float span = (c.a1 - c.a0 >= 360.0f ? 360.0f : c.a1 - c.a0) * 3.14159265f / 180.0f;
        const float drawn = (span * c.r + (c.round ? c.w : 0.0f)) * (c.w + 4.0f);
        if (outside != 0u || static_cast<float>(areas_px) > 3.0f * drawn + 4000.0f) {
            std::printf("    arc r %.1f w %.1f %.1f..%.1f: %u px outside, %u areas of %u px for about %.0f drawn\n",
                        static_cast<double>(c.r), static_cast<double>(c.w), static_cast<double>(c.a0),
                        static_cast<double>(c.a1), static_cast<unsigned>(outside), static_cast<unsigned>(count),
                        static_cast<unsigned>(areas_px), static_cast<double>(drawn));
        }
        OBDUCK_CHECK_EQ(outside, 0u);
        // Slices of the ring, not boxes around it.
        OBDUCK_CHECK(static_cast<float>(areas_px) <= 3.0f * drawn + 4000.0f);
    }
    // The edge band as a ring of slices: about 2.5 times its own pixels, not the 58k of 20 degree
    // sectors.
    g_shape.clear();
    g_shape.arc(gauge_styles::Part::EDGE_BAND, 0, 233.0f, 233.0f, 227.6f, 7.0f, 0.0f, 360.0f, 0xFFFFFFu, false);
    uint64_t ring_px = 0;
    std::size_t ring_areas = 0;
    OBDUCK_CHECK_EQ(pixels_outside_areas(ring_px, ring_areas), 0u);
    std::printf("    edge band ring: %u areas, %u px\n", static_cast<unsigned>(ring_areas), static_cast<unsigned>(ring_px));
    OBDUCK_CHECK(ring_px < 40000u);
}

OBDUCK_TEST(a_lines_and_an_outlines_areas_hold_every_pixel_they_draw) {
    start();
    // The unavailable slash across a full face, a gforce trail segment, a radial mark.
    g_shape.clear();
    g_shape.line(gauge_styles::Part::UNAVAILABLE_MARK, 0, 100.0f, 366.0f, 366.0f, 100.0f, 0xFFFFFFu, 16.0f, true);
    g_shape.line(gauge_styles::Part::TRAIL, 0, 200.0f, 210.0f, 260.0f, 250.0f, 0xFFFFFFu, 6.0f, true);
    g_shape.line(gauge_styles::Part::ZERO_MARK, 0, 233.0f, 20.0f, 233.0f, 60.0f, 0xFFFFFFu, 4.0f, false);
    g_shape.rect_border(gauge_styles::Part::EDGE_BAND, 0, 43.0f, 103.0f, 374.0f, 254.0f, 10.0f, 5.0f, 0xFFFFFFu);
    uint64_t areas_px = 0;
    std::size_t count = 0;
    OBDUCK_CHECK_EQ(pixels_outside_areas(areas_px, count), 0u);
    std::printf("    slash, trail, mark and outline: %u areas, %u px\n", static_cast<unsigned>(count),
                static_cast<unsigned>(areas_px));
    // The slash alone has a 282 px square box (79k px); the outline's box is 98k px.
    OBDUCK_CHECK(areas_px < 40000u);
    // A full-face lamp's disc, and a gforce dot.
    g_shape.clear();
    g_shape.disc(gauge_styles::Part::DISC, 1, 233.0f, 233.0f, 150.0f, 0xFFFFFFu);
    g_shape.disc(gauge_styles::Part::DOT, 0, 120.5f, 340.25f, 9.0f, 0xFFFFFFu);
    OBDUCK_CHECK_EQ(pixels_outside_areas(areas_px, count), 0u);
    std::printf("    a 150 px disc and a 9 px dot: %u areas, %u px\n", static_cast<unsigned>(count),
                static_cast<unsigned>(areas_px));
    // The disc's box is 91k px; the disc 71k.
    OBDUCK_CHECK(areas_px < 85000u);
}

OBDUCK_TEST(a_needles_and_a_dashed_arcs_areas_hold_every_pixel_they_draw_as_slices) {
    start();
    // needle_dial's needle at 466 px, pointing up and right: 18 px wide at its tail, 8 at its tip.
    const float a = -50.0f * 3.14159265f / 180.0f;
    const float ux = std::cos(a), uy = std::sin(a), px = -uy, py = ux;
    const float tail = -37.3f, tip = 174.9f, bh = 8.9f, th = 4.0f;
    g_shape.clear();
    OBDUCK_CHECK(g_shape.begin_points());
    g_shape.add_point(233.0f + ux * tail + px * bh, 233.0f + uy * tail + py * bh);
    g_shape.add_point(233.0f + ux * tail - px * bh, 233.0f + uy * tail - py * bh);
    g_shape.add_point(233.0f + ux * tip - px * th, 233.0f + uy * tip - py * th);
    g_shape.add_point(233.0f + ux * tip + px * th, 233.0f + uy * tip + py * th);
    g_shape.polygon(gauge_styles::Part::NEEDLE, 0, 0xFFFFFFu);
    uint64_t areas_px = 0;
    std::size_t count = 0;
    OBDUCK_CHECK_EQ(pixels_outside_areas(areas_px, count), 0u);
    std::printf("    a slanted needle: %u areas, %u px\n", static_cast<unsigned>(count), static_cast<unsigned>(areas_px));
    // Its box is about 160 x 170 px (27k px); the needle itself about 2.8k.
    OBDUCK_CHECK(areas_px < 12000u);
    // tick_scale's track, 135 ticks over 270 degrees, and led_segments' bar of 26 blocks.
    g_shape.clear();
    const float unit = 2.0f * 3.14159265f / 180.0f * 206.0f;
    g_shape.dashed_arc(gauge_styles::Part::TRACK, 0, 233.0f, 233.0f, 206.0f, 34.0f, 135.0f, 405.0f, 0xFFFFFFu, 3.0f,
                       unit - 3.0f, 135.0f);
    g_shape.dashed_line(gauge_styles::Part::INDICATOR, 0, 80.0f, 257.0f, 244.8f, 257.0f, 0xFFFFFFu, 30.0f, 8.8f, 3.0f,
                        80.0f, 257.0f);
    OBDUCK_CHECK_EQ(pixels_outside_areas(areas_px, count), 0u);
    std::printf("    a tick fan and a bar of blocks: %u areas, %u px\n", static_cast<unsigned>(count),
                static_cast<unsigned>(areas_px));
    OBDUCK_CHECK(areas_px < 80000u);
}

OBDUCK_TEST(a_segment_step_repaints_only_the_segment_that_changed) {
    // led_segments' indicator one segment longer (5 degrees at its radius): the diff is that
    // segment's span, not the arc.
    static gauge_render::PrimList before;
    static gauge_render::PrimList after;
    const float r = 196.0f;
    const float unit = 5.0f * 3.14159265f / 180.0f * r;
    before.clear();
    after.clear();
    before.dashed_arc(gauge_styles::Part::INDICATOR, 0, 233.0f, 233.0f, r, 34.0f, 225.0f, 300.0f, 0xFFFFFFu, unit - 3.0f,
                      3.0f, 135.0f);
    after.dashed_arc(gauge_styles::Part::INDICATOR, 0, 233.0f, 233.0f, r, 34.0f, 225.0f, 305.0f, 0xFFFFFFu, unit - 3.0f,
                     3.0f, 135.0f);
    lv_area_t areas[16];
    const std::size_t n = gauge_render::diff(before, after, areas, 16);
    uint64_t px = 0;
    for (std::size_t i = 0; i < n; i++) {
        px += static_cast<uint64_t>(areas[i].x2 - areas[i].x1 + 1) * static_cast<uint64_t>(areas[i].y2 - areas[i].y1 + 1);
    }
    std::printf("    one segment more: %u areas, %u px\n", static_cast<unsigned>(n), static_cast<unsigned>(px));
    OBDUCK_CHECK(n >= 1u);
    // The segment's span, grown to whole periods and the dashes' reach, against the arc's 11k px.
    OBDUCK_CHECK(px < 3500u);
}

OBDUCK_TEST(a_value_change_repaints_only_what_moves_and_ends_as_a_whole_repaint_would) {
    start();
    static gauge_render::GaugeRenderer renderer;
    static gauge_ui::View view;
    static gauge_ui::RenderPlan plan;
    const gauge_ui::GaugeStyle style = style_for(0);
    for (WidgetKind kind : KINDS) {
        make_view(view, kind);
        // A lamp is on or off: 0 to 1 is its value change.
        const bool lamp = kind == WidgetKind::LAMP;
        make_plan(plan, kind, WidgetState::VALUE, lamp ? 0.0f : 0.85f, 1000);
        fresh(renderer, view, style, plan);
        // 40 ms on: past the 30 Hz refresh cap's 33 ms.
        make_plan(plan, kind, WidgetState::VALUE, lamp ? 1.0f : 0.95f, 1040);
        gauge_render::host::reset_flush_stats();
        renderer.apply(plan);
        gauge_render::host::refresh();
        // And the frames of the indicator's easing, with nothing new in the plan, until it rests.
        settle(renderer, plan, 1240);
        const std::vector<uint16_t> incremental = frame();
        const uint64_t repainted = gauge_render::host::flush_stats().pixels;
        const std::vector<uint16_t> whole = fresh(renderer, view, style, plan);
        // Exactly what a whole repaint draws.
        OBDUCK_CHECK_EQ(differing(incremental, whole), 0u);
        // And a part of the face: the arc span, the bar stretch, the value text.
        OBDUCK_CHECK(repainted > 0u);
        if (repainted * 3u > PANEL_PIXELS) {
            std::printf("    kind %d repainted %u px\n", static_cast<int>(kind), static_cast<unsigned>(repainted));
        }
        OBDUCK_CHECK(repainted * 3u <= PANEL_PIXELS);
    }
}

OBDUCK_TEST(a_dial_value_change_repaints_a_few_percent_of_the_face) {
    start();
    static gauge_render::GaugeRenderer renderer;
    static gauge_ui::View view;
    static gauge_ui::RenderPlan plan;
    const gauge_ui::GaugeStyle style = style_for(0);
    make_view(view, WidgetKind::DIAL);
    make_plan(plan, WidgetKind::DIAL, WidgetState::VALUE, 0.85f, 1000);
    fresh(renderer, view, style, plan);
    // 0.85 to 0.86: the arc end moves about one degree and the text changes.
    make_plan(plan, WidgetKind::DIAL, WidgetState::VALUE, 0.86f, 1040);
    gauge_render::host::reset_flush_stats();
    renderer.apply(plan);
    gauge_render::host::refresh();
    const uint64_t repainted = gauge_render::host::flush_stats().pixels;
    std::printf("    dial 0.85 -> 0.86: %u areas, %u px invalidated, %u px sent (of %u)\n",
                static_cast<unsigned>(renderer.stats().last_areas), static_cast<unsigned>(renderer.stats().last_pixels),
                static_cast<unsigned>(repainted), static_cast<unsigned>(PANEL_PIXELS));
    // The 140 px value text is most of it: about 260 x 110 px.
    OBDUCK_CHECK(repainted * 5u < PANEL_PIXELS);
}

OBDUCK_TEST(a_state_change_repaints_the_widget_and_ends_as_a_whole_repaint_would) {
    start();
    static gauge_render::GaugeRenderer renderer;
    static gauge_ui::View view;
    static gauge_ui::RenderPlan plan;
    const gauge_ui::GaugeStyle style = style_for(1);
    const WidgetState sequence[] = {WidgetState::NO_DATA, WidgetState::UNAVAILABLE, WidgetState::BLOCKED,
                                    WidgetState::VALUE};
    for (WidgetKind kind : KINDS) {
        make_view(view, kind);
        make_plan(plan, kind, WidgetState::VALUE, 0.85f, 1000);
        fresh(renderer, view, style, plan);
        uint32_t now = 2000;
        for (WidgetState state : sequence) {
            now += 100;
            make_plan(plan, kind, state, 1.2f, now);
            renderer.apply(plan);
            gauge_render::host::refresh();
            const std::vector<uint16_t> incremental = frame();
            OBDUCK_CHECK_EQ(differing(incremental, fresh(renderer, view, style, plan)), 0u);
        }
    }
}

// glow_arc (glow layers, a filled strip), flat_block (square caps, a stepped strip), fine_line
// (thin bars with a pointer, a line strip), needle_dial (the needle, its scale, thin bars),
// led_segments (segments, a bar strip) and tick_scale (the tick fan): a value change, with its
// easing, entering warning (the glow takes its warning blend), and each state in turn, all end as
// a whole repaint draws them (check_as_whole). A strip scrolls one sample with each value change.
OBDUCK_TEST(the_glow_square_cap_thin_bar_and_plot_styles_end_each_change_as_a_whole_repaint_would) {
    start();
    static gauge_render::GaugeRenderer renderer;
    static gauge_ui::View view;
    static gauge_ui::RenderPlan plan;
    static gauge_ui::StripHistory history;
    const gauge_ui::StyleId styles[] = {gauge_ui::StyleId::GLOW_ARC,    gauge_ui::StyleId::FLAT_BLOCK,
                                        gauge_ui::StyleId::FINE_LINE,   gauge_ui::StyleId::NEEDLE_DIAL,
                                        gauge_ui::StyleId::LED_SEGMENTS, gauge_ui::StyleId::TICK_SCALE};
    const WidgetState sequence[] = {WidgetState::NO_DATA, WidgetState::UNAVAILABLE, WidgetState::BLOCKED,
                                    WidgetState::VALUE};
    for (gauge_ui::StyleId id : styles) {
        const gauge_ui::GaugeStyle style = style_for(0, id);
        for (WidgetKind kind : KINDS) {
            const bool lamp = kind == WidgetKind::LAMP;
            make_view(view, kind);
            make_plan(plan, kind, WidgetState::VALUE, lamp ? 0.0f : 0.35f, 1000);
            strip_record(history, plan, 0);
            fresh(renderer, view, style, plan);
            const float steps[][2] = {{lamp ? 1.0f : 0.95f, 0.0f}, {1.9f, 1.0f}};
            uint32_t now = 1040;
            for (int n = 0; n < 2; n++) {
                make_plan(plan, kind, WidgetState::VALUE, steps[n][0], now, steps[n][1] > 0.0f, now);
                strip_record(history, plan, n + 1);
                renderer.apply(plan);
                gauge_render::host::refresh();
                settle(renderer, plan, now + 200);
                const std::vector<uint16_t> incremental = frame();
                check_as_whole(id, incremental, fresh(renderer, view, style, plan));
                now += 4000;
            }
            for (WidgetState state : sequence) {
                now += 100;
                make_plan(plan, kind, state, 1.2f, now);
                strip_record(history, plan, 2);
                renderer.apply(plan);
                gauge_render::host::refresh();
                const std::vector<uint16_t> incremental = frame();
                check_as_whole(id, incremental, fresh(renderer, view, style, plan));
            }
        }
    }
}

OBDUCK_TEST(the_edge_band_blinks_at_2_hz_for_3_s_then_stays_lit_repainting_only_the_band) {
    start();
    static gauge_render::GaugeRenderer renderer;
    static gauge_ui::View view;
    static gauge_ui::RenderPlan plan;
    const gauge_ui::GaugeStyle style = style_for(0);
    const uint16_t warning565 = rounded_ring().palettes[0].roles[4].rgb565;
    make_view(view, WidgetKind::DIAL);
    const uint32_t since = 10000;
    make_plan(plan, WidgetKind::DIAL, WidgetState::VALUE, 1.9f, since + 10, true, since);
    fresh(renderer, view, style, plan);
    const std::size_t lit = count_color(frame(), warning565);
    // 250 ms on, 250 ms off, for 3 s; then on.
    const uint32_t times[] = {since + 260, since + 510, since + 760, since + 2990, since + 3010, since + 4000};
    const bool on[] = {false, true, false, false, true, true};
    for (std::size_t i = 0; i < sizeof(times) / sizeof(times[0]); i++) {
        make_plan(plan, WidgetKind::DIAL, WidgetState::VALUE, 1.9f, times[i], true, since);
        // Only the clock moved: the plan marks nothing dirty.
        plan.widgets[0].dirty = false;
        plan.channels[0].dirty = false;
        renderer.apply(plan);
        gauge_render::host::refresh();
        const std::size_t now_lit = count_color(frame(), warning565);
        if (on[i]) {
            OBDUCK_CHECK_EQ(now_lit, lit);
        } else {
            OBDUCK_CHECK(now_lit < lit);
        }
    }
    // Lit for good: nothing more is repainted.
    make_plan(plan, WidgetKind::DIAL, WidgetState::VALUE, 1.9f, since + 5000, true, since);
    plan.widgets[0].dirty = false;
    gauge_render::host::reset_flush_stats();
    renderer.apply(plan);
    gauge_render::host::refresh();
    OBDUCK_CHECK_EQ(gauge_render::host::flush_stats().pixels, 0u);
    // A toggle repaints tiles of the band, not the face.
    make_plan(plan, WidgetKind::DIAL, WidgetState::VALUE, 1.9f, 20010, true, 20000);
    renderer.apply(plan);
    gauge_render::host::refresh();
    make_plan(plan, WidgetKind::DIAL, WidgetState::VALUE, 1.9f, 20260, true, 20000);
    plan.widgets[0].dirty = false;
    gauge_render::host::reset_flush_stats();
    renderer.apply(plan);
    gauge_render::host::refresh();
    std::printf("    edge band toggle: %u px sent (of %u)\n",
                static_cast<unsigned>(gauge_render::host::flush_stats().pixels), static_cast<unsigned>(PANEL_PIXELS));
    OBDUCK_CHECK(gauge_render::host::flush_stats().pixels * 2u < PANEL_PIXELS);
}

OBDUCK_TEST(steady_state_value_changes_allocate_nothing_here_and_hand_back_lvgls_pool) {
    start();
    static gauge_render::GaugeRenderer renderer;
    static gauge_ui::View view;
    static gauge_ui::RenderPlan plan;
    const gauge_ui::GaugeStyle style = style_for(0);
    for (WidgetKind kind : KINDS) {
        make_view(view, kind);
        make_plan(plan, kind, WidgetState::VALUE, 0.0f, 0);
        fresh(renderer, view, style, plan);
        const uint32_t used = pool_used();
        g_allocations = 0;
        g_counting = true;
        for (uint32_t t = 1; t <= 30; t++) {
            make_plan(plan, kind, WidgetState::VALUE, -0.9f + 0.1f * static_cast<float>(t), t * 20u, t > 25, 500);
            renderer.apply(plan);
            gauge_render::host::refresh();
        }
        g_counting = false;
        OBDUCK_CHECK_EQ(g_allocations, 0u);
        OBDUCK_CHECK_EQ(pool_used(), used);
    }
}

OBDUCK_TEST(the_refresh_cap_draws_30_frames_a_second_by_the_plans_clock_and_loses_no_change) {
    start();
    static gauge_render::GaugeRenderer renderer;
    static gauge_ui::View view;
    static gauge_ui::RenderPlan plan;
    const gauge_ui::GaugeStyle style = style_for(0);
    // This test is the cap's: each frame it compares draws its plan whole, as with the easing off.
    // The easing's own frames are tested below.
    renderer.set_indicator_easing(false);
    OBDUCK_CHECK_EQ(static_cast<int>(renderer.refresh_cap_hz()), static_cast<int>(gauge_render::DEFAULT_REFRESH_HZ));
    OBDUCK_CHECK_EQ(static_cast<int>(gauge_render::DEFAULT_REFRESH_HZ), 30);
    make_view(view, WidgetKind::DIAL);
    // A new value every 20 ms for 1 s, as the Gauge's tick applies them, each refreshed.
    const auto run = [&](uint32_t& frames, uint32_t& deferred) {
        make_plan(plan, WidgetKind::DIAL, WidgetState::VALUE, 0.0f, 0);
        fresh(renderer, view, style, plan);
        frames = 0;
        deferred = renderer.stats().deferred;
        for (uint32_t t = 20; t <= 1000; t += 20) {
            make_plan(plan, WidgetKind::DIAL, WidgetState::VALUE, 0.01f * static_cast<float>(t / 20u), t);
            gauge_render::host::set_time(t);
            gauge_render::host::reset_flush_stats();
            renderer.apply(plan);
            gauge_render::host::refresh();
            frames += gauge_render::host::flush_stats().flushes > 0 ? 1u : 0u;
        }
        deferred = renderer.stats().deferred - deferred;
    };
    uint32_t frames = 0;
    uint32_t deferred = 0;
    run(frames, deferred);
    std::printf("    30 Hz cap: %u frames from 50 plans in 1 s, %u deferred\n", static_cast<unsigned>(frames),
                static_cast<unsigned>(deferred));
    OBDUCK_CHECK(frames >= 29u && frames <= 31u);
    OBDUCK_CHECK_EQ(frames + deferred, 50u);
    // A value 20 ms after a frame waits. The next plan marks nothing dirty, and the value is drawn.
    make_plan(plan, WidgetKind::DIAL, WidgetState::VALUE, 0.9f, 1020);
    OBDUCK_CHECK(!renderer.apply(plan));
    gauge_render::host::refresh();
    plan.widgets[0].dirty = false;
    plan.channels[0].dirty = false;
    plan.now_ms = 1060;
    OBDUCK_CHECK(renderer.apply(plan));
    gauge_render::host::refresh();
    const std::vector<uint16_t> incremental = frame();
    OBDUCK_CHECK_EQ(differing(incremental, fresh(renderer, view, style, plan)), 0u);

    // Uncapped, every plan is a frame.
    renderer.set_refresh_cap_hz(0);
    run(frames, deferred);
    OBDUCK_CHECK_EQ(frames, 50u);
    OBDUCK_CHECK_EQ(deferred, 0u);
    renderer.set_refresh_cap_hz(gauge_render::DEFAULT_REFRESH_HZ);

    // Nor does an apply invalidate before LVGL has refreshed the last one's areas, however late it
    // comes: two applies' areas would overflow LVGL's buffer into a whole-screen refresh.
    make_plan(plan, WidgetKind::DIAL, WidgetState::VALUE, 0.2f, 5000);
    fresh(renderer, view, style, plan);
    make_plan(plan, WidgetKind::DIAL, WidgetState::VALUE, 0.4f, 5100);
    OBDUCK_CHECK(renderer.apply(plan));
    make_plan(plan, WidgetKind::DIAL, WidgetState::VALUE, 0.6f, 5200);
    OBDUCK_CHECK(!renderer.apply(plan));
    gauge_render::host::refresh();
    plan.widgets[0].dirty = false;
    plan.channels[0].dirty = false;
    plan.now_ms = 5300;
    OBDUCK_CHECK(renderer.apply(plan));
    gauge_render::host::refresh();
    OBDUCK_CHECK_EQ(differing(frame(), fresh(renderer, view, style, plan)), 0u);

    // A refresh that never comes is waited for 250 ms, not for ever.
    make_plan(plan, WidgetKind::DIAL, WidgetState::VALUE, 0.3f, 6000);
    fresh(renderer, view, style, plan);
    make_plan(plan, WidgetKind::DIAL, WidgetState::VALUE, 0.5f, 6100);
    OBDUCK_CHECK(renderer.apply(plan));
    make_plan(plan, WidgetKind::DIAL, WidgetState::VALUE, 0.7f, 6300);
    OBDUCK_CHECK(!renderer.apply(plan));
    make_plan(plan, WidgetKind::DIAL, WidgetState::VALUE, 0.8f, 6400);
    OBDUCK_CHECK(renderer.apply(plan));
    gauge_render::host::refresh();
    OBDUCK_CHECK_EQ(differing(frame(), fresh(renderer, view, style, plan)), 0u);
    renderer.set_indicator_easing(true);
}

OBDUCK_TEST(an_indicator_eases_to_a_new_value_over_120_ms_while_its_text_changes_at_once) {
    start();
    static gauge_render::GaugeRenderer renderer;
    static gauge_ui::View view;
    static gauge_ui::RenderPlan plan;
    const gauge_ui::GaugeStyle style = style_for(0);
    OBDUCK_CHECK(renderer.indicator_easing());
    OBDUCK_CHECK_EQ(static_cast<int>(gauge_styles::style_tables(1)->indicator_easing_ms), 120);
    make_view(view, WidgetKind::DIAL);
    make_plan(plan, WidgetKind::DIAL, WidgetState::VALUE, 1.5f, 1000);
    const std::vector<uint16_t> at_rest = fresh(renderer, view, style, plan);
    make_plan(plan, WidgetKind::DIAL, WidgetState::VALUE, -0.5f, 1000);
    const std::vector<uint16_t> before = fresh(renderer, view, style, plan);

    // The first frame of the change: the text is the new value's, the indicator where it was.
    make_plan(plan, WidgetKind::DIAL, WidgetState::VALUE, 1.5f, 1040);
    gauge_render::host::set_time(1040);
    OBDUCK_CHECK(renderer.apply(plan));
    gauge_render::host::refresh();
    std::vector<uint16_t> shown = frame();
    OBDUCK_CHECK_EQ(differing_in(shown, at_rest, false), 0u);
    OBDUCK_CHECK_EQ(differing_in(shown, before, true), 0u);
    OBDUCK_CHECK(differing_in(before, at_rest, true) > 0u);

    // Then on its way, a frame at a time at the 30 Hz cap, with nothing new in the plan.
    std::size_t last_gap = differing_in(shown, at_rest, true);
    uint32_t moving_frames = 0;
    plan.widgets[0].dirty = false;
    plan.channels[0].dirty = false;
    for (uint32_t t = 1060; t < 1160; t += 20) {
        plan.now_ms = t;
        gauge_render::host::set_time(t);
        gauge_render::host::reset_flush_stats();
        const bool drew = renderer.apply(plan);
        gauge_render::host::refresh();
        if (!drew) {
            continue;
        }
        shown = frame();
        const std::size_t gap = differing_in(shown, at_rest, true);
        if (gauge_render::host::flush_stats().flushes > 0) {
            moving_frames++;
            OBDUCK_CHECK(gap < last_gap);
        }
        last_gap = gap;
        OBDUCK_CHECK_EQ(differing_in(shown, at_rest, false), 0u);
    }
    std::printf("    -0.5 to 1.5 bar: %u frames on the way\n", static_cast<unsigned>(moving_frames));
    OBDUCK_CHECK(moving_frames >= 2u);
    // 120 ms after the change it is at rest, exactly as a whole repaint draws it, and stays.
    settle(renderer, plan, 1200);
    OBDUCK_CHECK_EQ(differing(frame(), at_rest), 0u);
    gauge_render::host::reset_flush_stats();
    settle(renderer, plan, 1300);
    OBDUCK_CHECK_EQ(gauge_render::host::flush_stats().flushes, 0u);
}

OBDUCK_TEST(an_eased_indicator_follows_a_value_that_changes_every_tick_and_rests_where_it_stops) {
    start();
    static gauge_render::GaugeRenderer renderer;
    static gauge_ui::View view;
    static gauge_ui::RenderPlan plan;
    const gauge_ui::GaugeStyle style = style_for(0);
    for (WidgetKind kind : {WidgetKind::DIAL, WidgetKind::BAR, WidgetKind::DUAL, WidgetKind::COLUMNS,
                            WidgetKind::NUMBER}) {
        make_view(view, kind);
        make_plan(plan, kind, WidgetState::VALUE, -0.8f, 0);
        fresh(renderer, view, style, plan);
        // A new value every 20 ms tick for 1 s: each drawn frame moves the indicator, though every
        // frame starts a new easing, except the first. From rest, an easing starts at the frame
        // that first draws the new value, where its text changes, and moves from the next. The
        // dial's ring is its indicator alone; its text changes every frame too.
        const bool ring_only = kind == WidgetKind::DIAL;
        std::vector<uint16_t> last = frame();
        uint32_t frames = 0;
        uint32_t still = 0;
        for (uint32_t t = 20; t <= 1000; t += 20) {
            make_plan(plan, kind, WidgetState::VALUE, -0.8f + 0.0025f * static_cast<float>(t), t);
            gauge_render::host::set_time(t);
            if (!renderer.apply(plan)) {
                continue;
            }
            gauge_render::host::refresh();
            const std::vector<uint16_t> now = frame();
            frames++;
            if (frames > 1u) {
                still += (ring_only ? differing_in(now, last, true) : differing(now, last)) == 0u ? 1u : 0u;
            }
            last = now;
        }
        OBDUCK_CHECK(frames >= 29u);
        if (still != 0u) {
            std::printf("    kind %d: %u of %u frames did not move\n", static_cast<int>(kind),
                        static_cast<unsigned>(still), static_cast<unsigned>(frames));
        }
        OBDUCK_CHECK_EQ(still, 0u);
        // Where the value stops, the indicator comes to rest, as a whole repaint draws it.
        settle(renderer, plan, 1200);
        OBDUCK_CHECK_EQ(differing(frame(), fresh(renderer, view, style, plan)), 0u);
    }
}

OBDUCK_TEST(an_easing_indicator_blanks_at_once_when_its_channel_stops_and_snaps_when_it_returns) {
    start();
    static gauge_render::GaugeRenderer renderer;
    static gauge_ui::View view;
    static gauge_ui::RenderPlan plan;
    const gauge_ui::GaugeStyle style = style_for(0);
    for (WidgetKind kind : {WidgetKind::DIAL, WidgetKind::BAR, WidgetKind::DUAL, WidgetKind::COLUMNS}) {
        for (WidgetState stopped : {WidgetState::NO_DATA, WidgetState::UNAVAILABLE, WidgetState::BLOCKED}) {
            make_view(view, kind);
            make_plan(plan, kind, WidgetState::VALUE, -0.5f, 1000);
            fresh(renderer, view, style, plan);
            make_plan(plan, kind, WidgetState::VALUE, 1.5f, 1040);
            renderer.apply(plan);
            gauge_render::host::refresh();
            // Mid-easing, the channel stops: the next frame is the stopped state, whole.
            make_plan(plan, kind, stopped, 1.5f, 1080);
            OBDUCK_CHECK(renderer.apply(plan));
            gauge_render::host::refresh();
            OBDUCK_CHECK_EQ(differing(frame(), fresh(renderer, view, style, plan)), 0u);
            // It returns at a new value: drawn there at once, with no easing from a value it did
            // not show.
            make_plan(plan, kind, WidgetState::VALUE, 0.25f, 1200);
            OBDUCK_CHECK(renderer.apply(plan));
            gauge_render::host::refresh();
            OBDUCK_CHECK_EQ(differing(frame(), fresh(renderer, view, style, plan)), 0u);
        }
    }
}

OBDUCK_TEST(a_light_face_view_caps_the_brightness_and_a_dark_one_does_not) {
    start();
    static gauge_render::GaugeRenderer renderer;
    static gauge_ui::View view;
    make_view(view, WidgetKind::DIAL);
    const gauge_ui::GaugeStyle ice = style_for(3);
    const gauge_ui::GaugeStyle dark = style_for(0);
    OBDUCK_CHECK(ice.light_face);
    renderer.build_view(screen(), view, &ice, 1);
    OBDUCK_CHECK_EQ(renderer.brightness_cap_percent(), gauge_render::LIGHT_FACE_BRIGHTNESS_CAP_PERCENT);
    renderer.build_view(screen(), view, &dark, 1);
    OBDUCK_CHECK_EQ(static_cast<int>(renderer.brightness_cap_percent()), 100);
}

OBDUCK_TEST(the_light_face_cap_is_a_share_of_the_gauges_level_so_a_light_face_is_dimmer_at_every_level) {
    using gauge_render::capped_panel_level;
    const uint8_t light = gauge_render::LIGHT_FACE_BRIGHTNESS_CAP_PERCENT;
    // A dark face is sent the level as it is.
    for (unsigned level = 0; level <= 255; level++) {
        OBDUCK_CHECK_EQ(static_cast<unsigned>(capped_panel_level(static_cast<uint8_t>(level), 100)), level);
    }
    // A light face is 60 % of it, rounded to nearest, and dimmer at every level that can be dimmer.
    OBDUCK_CHECK_EQ(static_cast<int>(capped_panel_level(255, light)), 153);
    OBDUCK_CHECK_EQ(static_cast<int>(capped_panel_level(0xA0, light)), 96);
    OBDUCK_CHECK_EQ(static_cast<int>(capped_panel_level(1, light)), 1);
    OBDUCK_CHECK_EQ(static_cast<int>(capped_panel_level(0, light)), 0);
    for (unsigned level = 2; level <= 255; level++) {
        OBDUCK_CHECK(capped_panel_level(static_cast<uint8_t>(level), light) < level);
        OBDUCK_CHECK(capped_panel_level(static_cast<uint8_t>(level), light) >=
                     capped_panel_level(static_cast<uint8_t>(level - 1), light));
    }
    // A cap past 100 % never brightens.
    OBDUCK_CHECK_EQ(static_cast<int>(capped_panel_level(200, 150)), 200);
}

OBDUCK_TEST(the_updating_screen_repaints_only_its_turning_arc) {
    start();
    static gauge_render::GaugeRenderer renderer;
    static gauge_ui::View view;
    view = gauge_ui::View();
    static gauge_ui::RenderPlan plan;
    plan = gauge_ui::RenderPlan();
    plan.screen = gauge_ui::ScreenState::DICTIONARY_UPDATING;
    plan.now_ms = 0;
    renderer.build_view(screen(), view, nullptr, 0);
    renderer.apply(plan);
    gauge_render::host::refresh();
    const std::vector<uint16_t> first = frame();
    plan.now_ms = 100;
    gauge_render::host::reset_flush_stats();
    renderer.apply(plan);
    gauge_render::host::refresh();
    OBDUCK_CHECK(gauge_render::host::flush_stats().pixels > 0u);
    OBDUCK_CHECK(gauge_render::host::flush_stats().pixels * 4u < PANEL_PIXELS);
    // The text in the middle stayed as it was.
    const std::vector<uint16_t> second = frame();
    std::size_t centre = 0;
    for (int y = 200; y < 280; y++) {
        for (int x = 140; x < 326; x++) {
            centre += first[static_cast<std::size_t>(y) * PANEL_PX + x] != second[static_cast<std::size_t>(y) * PANEL_PX + x];
        }
    }
    OBDUCK_CHECK_EQ(centre, 0u);
}

OBDUCK_TEST(the_degraded_badge_comes_without_repainting_the_face) {
    start();
    static gauge_render::GaugeRenderer renderer;
    static gauge_ui::View view;
    static gauge_ui::RenderPlan plan;
    const gauge_ui::GaugeStyle style = style_for(0);
    make_view(view, WidgetKind::DIAL);
    make_plan(plan, WidgetKind::DIAL, WidgetState::VALUE, 0.5f, 100);
    fresh(renderer, view, style, plan);
    plan.screen = gauge_ui::ScreenState::DEGRADED;
    plan.widgets[0].dirty = false;
    plan.now_ms = 140;
    gauge_render::host::reset_flush_stats();
    renderer.apply(plan);
    gauge_render::host::refresh();
    const uint64_t shown = gauge_render::host::flush_stats().pixels;
    OBDUCK_CHECK(shown > 0u && shown < 4000u);
    const std::vector<uint16_t> incremental = frame();
    OBDUCK_CHECK_EQ(differing(incremental, fresh(renderer, view, style, plan)), 0u);
}

OBDUCK_TEST(a_burn_in_shift_moves_the_whole_view) {
    start();
    static gauge_render::GaugeRenderer renderer;
    static gauge_ui::View view;
    static gauge_ui::RenderPlan plan;
    const gauge_ui::GaugeStyle style = style_for(0);
    make_view(view, WidgetKind::BAR, 80, 183, 306, 100);
    make_plan(plan, WidgetKind::BAR, WidgetState::VALUE, 0.5f, 100);
    const std::vector<uint16_t> unshifted = fresh(renderer, view, style, plan);
    plan.shift_x = 3;
    plan.shift_y = -2;
    plan.now_ms = 140;
    renderer.apply(plan);
    gauge_render::host::refresh();
    const std::vector<uint16_t> shifted = frame();
    std::size_t moved = 0;
    for (int y = 100; y < 360; y++) {
        for (int x = 20; x < 440; x++) {
            moved += shifted[static_cast<std::size_t>(y - 2) * PANEL_PX + x + 3] !=
                     unshifted[static_cast<std::size_t>(y) * PANEL_PX + x];
        }
    }
    OBDUCK_CHECK_EQ(moved, 0u);
}
