// The settings mode's pages (D-104) as gauge_render draws them: each page paints inside its lists
// and the round panel's safe circle in every style's every palette, its button far larger than
// docs/10's 15 mm, and where a tap lands on it; entering and leaving are whole repaints, a page
// change and "Peaks reset" repaint only what changed and end as a whole repaint would, and the
// view underneath keeps up with the plan, so leaving shows it as the plan has it by then.
//
// It also writes each page, in the built-in layout's palette and in rounded_ring's first, to
// settings_pages/ in the build directory, for a person to look at.

#include "host_display.hpp"
#include "obduck_test.hpp"

#include "prims.hpp"
#include "scene.hpp"
#include "settings.hpp"

#include "obduck/gauge_render/renderer.hpp"
#include "obduck/gauge_render/settings.hpp"
#include "obduck/gauge_ui/interpreter.hpp"
#include "obduck/gauge_ui/layout.hpp"

#include "gauge_styles_generated.hpp"

#define LODEPNG_NO_COMPILE_CPP
#include "src/libs/lodepng/lodepng.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace obduck;
using gauge_render::SettingsScreen;
using gauge_render::host::PANEL_PX;
using gauge_ui::SettingsPage;
using gauge_ui::WidgetKind;
using gauge_ui::WidgetState;

namespace {

constexpr uint64_t PANEL_PIXELS = static_cast<uint64_t>(PANEL_PX) * PANEL_PX;
// docs/10's minimum touch target, on the 1.43 inch panel: 466 px over about 36.3 mm.
constexpr float FIFTEEN_MM_PX = 192.0f;

const SettingsPage PAGES[] = {SettingsPage::RESET_PEAKS, SettingsPage::DEVICE_INFO, SettingsPage::EXIT};

gauge_ui::GaugeStyle style_for(uint8_t style_id, uint8_t palette) {
    const gauge_styles::Palette& p = gauge_styles::style_tables(style_id)->palettes[palette];
    gauge_ui::GaugeStyle style;
    style.style = static_cast<gauge_ui::StyleId>(style_id);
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

// fw_gauge's built-in layout's palette (gauge_main.cpp): orange on black.
gauge_ui::GaugeStyle built_in_style() {
    gauge_ui::GaugeStyle style = style_for(1, 0);
    style.value_font = gauge_ui::ValueFont::NUNITO_800;
    style.light_face = false;
    style.colors.background_rgb = 0x000000u;
    style.colors.foreground_rgb = 0xFF8C1Au;
    style.colors.accent_rgb = 0xFF8C1Au;
    style.colors.muted_rgb = 0xD97A1Fu;
    style.colors.warning_rgb = 0xFF453Au;
    style.colors.track_rgb = 0x41250Au;
    style.colors.accent2_rgb = 0xD97A1Fu;
    return style;
}

SettingsScreen screen_of(SettingsPage page, bool peaks_reset = false) {
    SettingsScreen screen;
    screen.page = page;
    screen.peaks_reset = peaks_reset;
    screen.name = "1a2b3c4d";
    screen.firmware = "v0.5.0-21-g67eb59f";
    screen.dictionary = "9f3c01aa";
    screen.brightness = "63% (BUILT-IN)";
    return screen;
}

// A full-face dial with one boost-like channel, and a plan for it.
void make_view(gauge_ui::View& view) {
    view = gauge_ui::View();
    std::snprintf(view.name, sizeof(view.name), "test");
    gauge_ui::Widget widget;
    widget.kind = WidgetKind::DIAL;
    widget.x = 0;
    widget.y = 0;
    widget.width = 466;
    widget.height = 466;
    widget.flags = gauge_ui::WIDGET_FLAG_SHOW_VALUE | gauge_ui::WIDGET_FLAG_SHOW_LABEL;
    gauge_ui::Channel ch;
    std::snprintf(ch.label, sizeof(ch.label), "BOOST");
    std::snprintf(ch.signal_name, sizeof(ch.signal_name), "map_kpa");
    ch.unit = gauge_ui::DisplayUnit::BAR;
    ch.minimum = -1.0f;
    ch.maximum = 2.0f;
    ch.decimals = 2;
    view.add(widget, &ch, 1);
}

void make_plan(gauge_ui::RenderPlan& plan, WidgetState state, float value, uint32_t now_ms,
               gauge_ui::ScreenState screen = gauge_ui::ScreenState::OK) {
    plan = gauge_ui::RenderPlan();
    plan.screen = screen;
    plan.now_ms = now_ms;
    plan.widget_count = 1;
    plan.channel_count = 1;
    gauge_ui::WidgetRender& w = plan.widgets[0];
    w.state = state;
    w.kind = WidgetKind::DIAL;
    w.first_channel = 0;
    w.channel_count = 1;
    w.dirty = true;
    gauge_ui::ChannelRender& c = plan.channels[0];
    c.state = state;
    c.value = state == WidgetState::VALUE ? value : gauge_ui::NOT_A_VALUE;
    c.unit = "bar";
    c.label = "BOOST";
    c.decimals = 2;
    w.value = c.value;
}

lv_obj_t* screen() {
    return lv_display_get_screen_active(lv_display_get_default());
}

std::vector<uint16_t> frame() {
    const uint16_t* fb = gauge_render::host::framebuffer();
    return std::vector<uint16_t>(fb, fb + PANEL_PX * PANEL_PX);
}

// `plan`, and settings mode's page when `settings` is not null, into a freshly built tree.
std::vector<uint16_t> fresh(gauge_render::GaugeRenderer& renderer, const gauge_ui::View& view,
                            const gauge_ui::GaugeStyle& style, const gauge_ui::RenderPlan& plan,
                            const SettingsScreen* settings) {
    renderer.build_view(screen(), view, &style, 1);
    gauge_render::ApplyOptions options;
    options.settings = settings;
    gauge_render::host::set_time(plan.now_ms);
    renderer.apply(plan, options);
    gauge_render::host::refresh();
    return frame();
}

// One apply of `plan` with or without settings mode's page, then LVGL's refresh; the pixels sent.
uint64_t step(gauge_render::GaugeRenderer& renderer, const gauge_ui::RenderPlan& plan, const SettingsScreen* settings) {
    gauge_render::ApplyOptions options;
    options.settings = settings;
    gauge_render::host::set_time(plan.now_ms);
    gauge_render::host::reset_flush_stats();
    renderer.apply(plan, options);
    gauge_render::host::refresh();
    return gauge_render::host::flush_stats().pixels;
}

std::size_t differing(const std::vector<uint16_t>& a, const std::vector<uint16_t>& b) {
    std::size_t n = 0;
    for (std::size_t i = 0; i < a.size(); i++) {
        n += a[i] != b[i];
    }
    return n;
}

uint16_t rgb565(uint32_t rgb) {
    return lv_color_to_u16(lv_color_hex(rgb));
}

uint16_t pixel(const std::vector<uint16_t>& image, int x, int y) {
    return image[static_cast<std::size_t>(y) * PANEL_PX + static_cast<std::size_t>(x)];
}

bool inside(const lv_area_t& box, float radius) {
    const float xs[] = {static_cast<float>(box.x1), static_cast<float>(box.x2) + 1.0f};
    const float ys[] = {static_cast<float>(box.y1), static_cast<float>(box.y2) + 1.0f};
    for (float x : xs) {
        for (float y : ys) {
            const float dx = x - gauge_render::SETTINGS_CENTRE_PX;
            const float dy = y - gauge_render::SETTINGS_CENTRE_PX;
            if (dx * dx + dy * dy > radius * radius) {
                return false;
            }
        }
    }
    return true;
}

bool write_png(const std::string& path, const std::vector<uint16_t>& image) {
    std::vector<unsigned char> rgb(image.size() * 3u);
    for (std::size_t i = 0; i < image.size(); i++) {
        const uint16_t c = image[i];
        const unsigned r = (c >> 11) & 0x1Fu;
        const unsigned g = (c >> 5) & 0x3Fu;
        const unsigned b = c & 0x1Fu;
        rgb[i * 3u] = static_cast<unsigned char>((r << 3) | (r >> 2));
        rgb[i * 3u + 1u] = static_cast<unsigned char>((g << 2) | (g >> 4));
        rgb[i * 3u + 2u] = static_cast<unsigned char>((b << 3) | (b >> 2));
    }
    unsigned char* png = nullptr;
    std::size_t size = 0;
    if (lodepng_encode24(&png, &size, rgb.data(), PANEL_PX, PANEL_PX) != 0) {
        return false;
    }
    FILE* f = std::fopen(path.c_str(), "wb");
    const bool written = f != nullptr && std::fwrite(png, 1, size, f) == size;
    if (f != nullptr) {
        std::fclose(f);
    }
    lv_free(png);
    return written;
}

}  // namespace

OBDUCK_TEST(every_page_paints_inside_its_lists_and_the_safe_circle_in_every_palette) {
    gauge_render::host::start();
    static gauge_render::PrimList list;
    static gauge_render::WidgetScene scene;
    static gauge_ui::View view;
    make_view(view);
    // The longest lines a page keeps, so a value too wide for its row is drawn smaller, not cut by
    // the panel's edge.
    SettingsScreen longest = screen_of(SettingsPage::DEVICE_INFO);
    longest.name = "WWWWWWWWWWWWWWWWWWWWWWW";
    longest.firmware = "v0.5.0-21-g67eb59f-dirty";
    longest.dictionary = "MMMMMMMMMMMMMMMMMMMMMMM";
    longest.brightness = "100% (BUILT-IN) MMMMMMMM";
    std::size_t checked = 0;
    for (std::size_t style_index = 0; style_index < gauge_styles::STYLE_COUNT; style_index++) {
        const gauge_styles::StyleTables& tables = gauge_styles::STYLES[style_index];
        for (uint8_t palette = 0; palette < tables.palette_count; palette++) {
            gauge_render::scene_from_layout(view, 0, tables, style_for(tables.style, palette), scene);
            for (SettingsPage page : PAGES) {
                for (int variant = 0; variant < 3; variant++) {
                    const SettingsScreen screen = variant == 2 ? longest : screen_of(page, variant == 1);
                    gauge_render::SettingsScene settings;
                    gauge_render::settings_scene_from(screen, settings);
                    gauge_render::paint_settings(settings, scene.palette, 0.0f, 0.0f, list);
                    OBDUCK_CHECK(!list.overflowed());
                    OBDUCK_CHECK(list.count() > 3u);
                    // The first primitive is the background, over the whole panel; nothing else
                    // reaches past the safe circle.
                    OBDUCK_CHECK(list.at(0).type == gauge_render::PrimType::RECT);
                    OBDUCK_CHECK_EQ(list.at(0).color, scene.palette.roles[0]);
                    bool button = false;
                    for (std::size_t i = 1; i < list.count(); i++) {
                        const gauge_render::Prim& prim = list.at(i);
                        OBDUCK_CHECK(prim.font != nullptr || prim.type != gauge_render::PrimType::TEXT);
                        if (!inside(prim.bbox, gauge_render::SETTINGS_SAFE_RADIUS_PX)) {
                            std::printf("    page %d prim %u (%s) outside the safe circle\n", static_cast<int>(page),
                                        static_cast<unsigned>(i), prim.text);
                        }
                        OBDUCK_CHECK(inside(prim.bbox, gauge_render::SETTINGS_SAFE_RADIUS_PX));
                        const bool big_round = (prim.type == gauge_render::PrimType::DISC && prim.p[2] * 2.0f > FIFTEEN_MM_PX) ||
                                               (prim.type == gauge_render::PrimType::ARC &&
                                                (prim.p[2] + prim.p[3] / 2.0f) * 2.0f > FIFTEEN_MM_PX);
                        button = button || big_round;
                        // The button's words are inside the button.
                        if (big_round || prim.type != gauge_render::PrimType::TEXT || prim.part != gauge_styles::Part::VALUE ||
                            page == SettingsPage::DEVICE_INFO || variant == 2) {
                            continue;
                        }
                        OBDUCK_CHECK(inside(prim.bbox, gauge_render::SETTINGS_BUTTON_RADIUS_PX - 8.0f));
                    }
                    // One button far larger than 15 mm on Reset peaks and Exit; none on Device info.
                    const SettingsPage drawn = variant == 2 ? SettingsPage::DEVICE_INFO : page;
                    OBDUCK_CHECK_EQ(button, drawn != SettingsPage::DEVICE_INFO);
                    checked++;
                }
            }
        }
    }
    OBDUCK_CHECK(gauge_render::SETTINGS_BUTTON_RADIUS_PX * 2.0f >= 1.2f * FIFTEEN_MM_PX);
    std::printf("    %u pages painted\n", static_cast<unsigned>(checked));
}

OBDUCK_TEST(a_tap_lands_on_the_button_within_its_reach_and_device_info_has_none) {
    const int32_t c = 233;
    const int32_t reach = static_cast<int32_t>(gauge_render::SETTINGS_BUTTON_RADIUS_PX + gauge_render::SETTINGS_BUTTON_SLOP_PX);
    for (SettingsPage page : {SettingsPage::RESET_PEAKS, SettingsPage::EXIT}) {
        OBDUCK_CHECK(gauge_render::settings_button_hit(page, c, c));
        OBDUCK_CHECK(gauge_render::settings_button_hit(page, c + reach, c));
        OBDUCK_CHECK(gauge_render::settings_button_hit(page, c, c - reach));
        OBDUCK_CHECK(!gauge_render::settings_button_hit(page, c + reach + 1, c));
        OBDUCK_CHECK(!gauge_render::settings_button_hit(page, c + reach, c + reach / 2));
        OBDUCK_CHECK(!gauge_render::settings_button_hit(page, 10, 10));
    }
    for (int32_t y = 0; y < PANEL_PX; y += 7) {
        for (int32_t x = 0; x < PANEL_PX; x += 7) {
            OBDUCK_CHECK(!gauge_render::settings_button_hit(SettingsPage::DEVICE_INFO, x, y));
        }
    }
}

OBDUCK_TEST(entering_paging_and_leaving_settings_mode_end_as_a_whole_repaint_would) {
    gauge_render::host::start();
    static gauge_render::GaugeRenderer renderer;
    static gauge_ui::View view;
    static gauge_ui::RenderPlan plan;
    const gauge_ui::GaugeStyle style = built_in_style();
    make_view(view);
    make_plan(plan, WidgetState::VALUE, 0.85f, 1000);
    const std::vector<uint16_t> gauges = fresh(renderer, view, style, plan, nullptr);

    // Entering is a whole repaint, in the layout's palette, and nothing of the dial shows.
    SettingsScreen settings = screen_of(SettingsPage::RESET_PEAKS);
    make_plan(plan, WidgetState::VALUE, 0.9f, 1040);
    OBDUCK_CHECK_EQ(step(renderer, plan, &settings), PANEL_PIXELS);
    std::vector<uint16_t> incremental = frame();
    OBDUCK_CHECK_EQ(differing(incremental, fresh(renderer, view, style, plan, &settings)), 0u);
    OBDUCK_CHECK_EQ(pixel(incremental, 233, 140), rgb565(style.colors.accent_rgb));
    OBDUCK_CHECK_EQ(pixel(incremental, 4, 4), rgb565(style.colors.background_rgb));
    OBDUCK_CHECK(differing(incremental, gauges) > 0u);

    // Each page change, and "Peaks reset" coming and going: less than the whole face, and exactly
    // what a whole repaint draws.
    struct Step {
        SettingsPage page;
        bool peaks_reset;
    } steps[] = {{SettingsPage::DEVICE_INFO, false}, {SettingsPage::EXIT, false}, {SettingsPage::RESET_PEAKS, false},
                 {SettingsPage::RESET_PEAKS, true},  {SettingsPage::RESET_PEAKS, false}, {SettingsPage::EXIT, false},
                 {SettingsPage::DEVICE_INFO, false}};
    uint32_t now = 1040;
    for (const Step& s : steps) {
        now += 40;
        settings = screen_of(s.page, s.peaks_reset);
        // The plan moves on underneath; it is not drawn.
        make_plan(plan, WidgetState::VALUE, 0.9f + static_cast<float>(now % 7u) * 0.01f, now);
        const uint64_t sent = step(renderer, plan, &settings);
        std::printf("    page %d%s: %u px sent\n", static_cast<int>(s.page), s.peaks_reset ? " (peaks reset)" : "",
                    static_cast<unsigned>(sent));
        OBDUCK_CHECK(sent > 0u);
        OBDUCK_CHECK(sent < PANEL_PIXELS * 3u / 4u);
        incremental = frame();
        OBDUCK_CHECK_EQ(differing(incremental, fresh(renderer, view, style, plan, &settings)), 0u);
    }

    // An unchanged page sends nothing, however the plan changes underneath.
    now += 40;
    make_plan(plan, WidgetState::VALUE, 1.7f, now);
    OBDUCK_CHECK_EQ(step(renderer, plan, &settings), 0u);

    // Settings mode covers a system screen too, and leaving it shows the screen whole.
    now += 40;
    make_plan(plan, WidgetState::BLOCKED, 0.0f, now, gauge_ui::ScreenState::WAITING_FOR_VEHICLE);
    step(renderer, plan, &settings);
    OBDUCK_CHECK_EQ(differing(frame(), fresh(renderer, view, style, plan, &settings)), 0u);
    now += 40;
    plan.now_ms = now;
    OBDUCK_CHECK_EQ(step(renderer, plan, nullptr), PANEL_PIXELS);
    OBDUCK_CHECK_EQ(differing(frame(), fresh(renderer, view, style, plan, nullptr)), 0u);

    // The channel went stale while settings mode was up: leaving shows NO DATA at once, never the
    // reading from before (invariant 2), as a whole repaint.
    now += 40;
    make_plan(plan, WidgetState::VALUE, 0.85f, now);
    fresh(renderer, view, style, plan, nullptr);
    now += 40;
    step(renderer, plan, &settings);
    now += 40;
    make_plan(plan, WidgetState::NO_DATA, 0.0f, now);
    step(renderer, plan, &settings);
    now += 40;
    make_plan(plan, WidgetState::NO_DATA, 0.0f, now);
    plan.widgets[0].dirty = false;
    OBDUCK_CHECK_EQ(step(renderer, plan, nullptr), PANEL_PIXELS);
    incremental = frame();
    OBDUCK_CHECK_EQ(differing(incremental, fresh(renderer, view, style, plan, nullptr)), 0u);
    OBDUCK_CHECK(differing(incremental, gauges) > 0u);
}

OBDUCK_TEST(a_burn_in_shift_moves_the_page_and_repaints_it_whole) {
    gauge_render::host::start();
    static gauge_render::GaugeRenderer renderer;
    static gauge_ui::View view;
    static gauge_ui::RenderPlan plan;
    const gauge_ui::GaugeStyle style = style_for(1, 0);
    make_view(view);
    make_plan(plan, WidgetState::VALUE, 0.85f, 1000);
    const SettingsScreen settings = screen_of(SettingsPage::EXIT);
    fresh(renderer, view, style, plan, &settings);
    make_plan(plan, WidgetState::VALUE, 0.85f, 1040);
    plan.shift_x = 3;
    plan.shift_y = -2;
    step(renderer, plan, &settings);
    OBDUCK_CHECK_EQ(differing(frame(), fresh(renderer, view, style, plan, &settings)), 0u);
    // The button moved with the shift: its left edge, at x 113 unshifted, is at 116.
    const std::vector<uint16_t> shifted = frame();
    OBDUCK_CHECK_EQ(pixel(shifted, 118, 231), rgb565(style.colors.accent_rgb));
    OBDUCK_CHECK_EQ(pixel(shifted, 114, 231), rgb565(style.colors.background_rgb));
}

OBDUCK_TEST(each_page_is_written_for_a_person_to_look_at) {
    gauge_render::host::start();
    static gauge_render::GaugeRenderer renderer;
    static gauge_ui::View view;
    static gauge_ui::RenderPlan plan;
    make_view(view);
    make_plan(plan, WidgetState::VALUE, 0.85f, 1000);
    struct Look {
        const char* name;
        gauge_ui::GaugeStyle style;
    } looks[] = {{"built_in", built_in_style()}, {"rounded_ring", style_for(1, 0)}};
    struct Page {
        const char* name;
        SettingsPage page;
        bool peaks_reset;
    } pages[] = {{"reset_peaks", SettingsPage::RESET_PEAKS, false},
                 {"peaks_reset", SettingsPage::RESET_PEAKS, true},
                 {"device_info", SettingsPage::DEVICE_INFO, false},
                 {"exit", SettingsPage::EXIT, false}};
    for (const Look& look : looks) {
        for (const Page& page : pages) {
            const SettingsScreen settings = screen_of(page.page, page.peaks_reset);
            const std::vector<uint16_t> image = fresh(renderer, view, look.style, plan, &settings);
            const std::string path =
                std::string(OBDUCK_SETTINGS_PAGES_DIR) + "/" + look.name + "-" + page.name + ".png";
            OBDUCK_CHECK(write_png(path, image));
        }
    }
    std::printf("    written to %s\n", OBDUCK_SETTINGS_PAGES_DIR);
}
