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

gauge_ui::GaugeStyle style_for(uint8_t palette) {
    const gauge_styles::Palette& p = rounded_ring().palettes[palette];
    gauge_ui::GaugeStyle style;
    style.style = gauge_ui::StyleId::ROUNDED_RING;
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
    for (WidgetKind kind : KINDS) {
        make_view(view, kind);
        for (WidgetState state : STATES) {
            make_plan(plan, kind, state, 0.85f, 1000);
            gauge_render::scene_from_layout(view, 0, rounded_ring(), style_for(0), scene);
            gauge_render::scene_from_plan(plan, 0, scene);
            gauge_render::paint(scene, list);
            OBDUCK_CHECK(!list.overflowed());
            // A number with no level bar has no static chrome: blocked draws nothing (docs/18).
            OBDUCK_CHECK(list.count() > 0 || (kind == WidgetKind::NUMBER && state == WidgetState::BLOCKED));
            const gauge_styles::KindTables* tables[] = {&rounded_ring().dial, &rounded_ring().number, &rounded_ring().bar,
                                                        &rounded_ring().lamp, &rounded_ring().dual, &rounded_ring().columns,
                                                        &rounded_ring().gforce, &rounded_ring().strip, &rounded_ring().xy};
            const gauge_styles::KindTables& k = *tables[static_cast<int>(kind)];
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
        make_plan(plan, kind, WidgetState::VALUE, lamp ? 1.0f : 0.95f, 1020);
        gauge_render::host::reset_flush_stats();
        renderer.apply(plan);
        gauge_render::host::refresh();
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
    make_plan(plan, WidgetKind::DIAL, WidgetState::VALUE, 0.86f, 1020);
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
        for (WidgetState state : sequence) {
            make_plan(plan, kind, state, 1.2f, 2000);
            renderer.apply(plan);
            gauge_render::host::refresh();
            const std::vector<uint16_t> incremental = frame();
            OBDUCK_CHECK_EQ(differing(incremental, fresh(renderer, view, style, plan)), 0u);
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
