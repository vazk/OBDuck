// The golden render harness (GV7): the renderer against a style's golden images.
//
//     gauge_render_golden --cases FILE --renders DIR [--system DIR] [--expect FILE] [--out DIR]
//                         [--only NAME] [--write-all] [--verbose]
//
// For each case tools/gauge_render_cases.py wrote from renders/index.json, it builds a one-widget
// View and its style record, a RenderPlan with the case's states, values and records (through
// gauge_ui's own StripHistory, GforceHistory and XyTrace), applies it to a GaugeRenderer, renders
// with LVGL 9.6.0 into a 466 x 466 RGB565 buffer and compares the result with the golden PNG.
//
// WHAT IT CHECKS, by docs/18-gauge-styles.md "Acceptance":
//
//   Colour and geometry, per colour class. A class is one RGB565 value the palette lists: each
//   role except background, and each blend the style lists (warning band, plot fill, glow) that a
//   part of the case's kind is drawn in. A golden pixel belongs to a class when its RGB565 is that
//   value exactly, and so does a rendered pixel. Anti-aliased edges and glyph edges are blends of
//   two colours and belong to no class, so they are not compared. For each class:
//     missing = golden pixels of the class with no rendered pixel of the class within 2 px;
//     extra   = rendered pixels of the class with no golden pixel of the class within 2 px.
//   A class passes when each is at most max(ABS_TOLERANCE, FRACTION_TOLERANCE x its class's pixel
//   count). A part drawn more than 2 px from where the golden image has it, or in another role's
//   colour, shows up as both. Pixels outside the panel's circle (#202020 in the golden image) are
//   not compared.
//
//   States. The rendered images of one kind's states must differ from each other in at least
//   DISTINCT_PIXELS pixels, so no two states look alike. Where the golden images of a pair differ
//   in fewer (fine_line's 6 px target marker is the whole of its two cases' difference), the
//   rendered pair must differ in at least half as many as the golden pair.
//
// The system screens (_system/*.png) are compared the same way, with system.json's colours.
//
// A failing case writes <out>/<case>-diff.png: golden, rendered, and a map where red is missing
// and green is extra. --expect names cases allowed to fail, one per line with its reason; the run
// fails on any other failure, and says when an expected failure has started to pass.

#include "host_display.hpp"

#include "obduck/gauge_render/renderer.hpp"
#include "obduck/gauge_ui/interpreter.hpp"
#include "obduck/gauge_ui/layout.hpp"
#include "obduck/gauge_ui/records.hpp"

#include "gauge_styles_generated.hpp"

#define LODEPNG_NO_COMPILE_CPP
#include "src/libs/lodepng/lodepng.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace obduck;
using gauge_render::host::PANEL_PX;

constexpr int DILATION_PX = 2;
constexpr int ABS_TOLERANCE = 80;
constexpr double FRACTION_TOLERANCE = 0.03;
constexpr int DISTINCT_PIXELS = 200;
constexpr uint32_t NOW_MS = 600000;

struct ChannelCase {
    std::string label;
    uint8_t unit = 0;
    float minimum = 0.0f, maximum = 1.0f;
    uint8_t decimals = 0;
    bool has_warn_lo = false, has_warn_hi = false, has_target = false, has_origin = false;
    float warn_lo = 0.0f, warn_hi = 0.0f, target = 0.0f, origin = 0.0f;
    gauge_ui::WidgetState state = gauge_ui::WidgetState::BLOCKED;
    float value = NAN, peak = NAN;
    bool warning = false;
    gauge_ui::ScaleEnd beyond = gauge_ui::ScaleEnd::INSIDE;
};

struct Case {
    std::string name;
    gauge_ui::WidgetKind kind = gauge_ui::WidgetKind::DIAL;
    int bounds[4] = {0, 0, 466, 466};
    int palette = 0;
    int variant = 0;
    int flags = 0;
    std::string overlay;
    std::vector<ChannelCase> channels;
    gauge_ui::WidgetState widget_state = gauge_ui::WidgetState::BLOCKED;
    std::vector<float> strip, trail, envelope, trace, reference;
    // A system screen, by name, instead of a widget.
    std::string system;
};

gauge_ui::WidgetState state_named(const std::string& s) {
    if (s == "VALUE") return gauge_ui::WidgetState::VALUE;
    if (s == "NO_DATA") return gauge_ui::WidgetState::NO_DATA;
    if (s == "UNAVAILABLE") return gauge_ui::WidgetState::UNAVAILABLE;
    return gauge_ui::WidgetState::BLOCKED;
}

gauge_ui::WidgetKind kind_named(const std::string& s) {
    const char* names[] = {"DIAL", "NUMBER", "BAR", "LAMP", "DUAL", "COLUMNS", "GFORCE", "STRIP", "XY"};
    for (int i = 0; i < 9; i++) {
        if (s == names[i]) {
            return static_cast<gauge_ui::WidgetKind>(i);
        }
    }
    return gauge_ui::WidgetKind::DIAL;
}

std::vector<std::string> split(const std::string& line) {
    std::vector<std::string> out;
    std::size_t at = 0;
    while (at < line.size()) {
        const std::size_t next = line.find(' ', at);
        const std::size_t end = next == std::string::npos ? line.size() : next;
        if (end > at) {
            out.push_back(line.substr(at, end - at));
        }
        at = end + 1;
    }
    return out;
}

float number(const std::string& s) {
    return s == "nan" ? NAN : std::strtof(s.c_str(), nullptr);
}

// Reads the cases file: its `style` line, then one block per case.
bool read_cases(const char* path, std::string& style_id, std::vector<Case>& cases) {
    FILE* f = std::fopen(path, "r");
    if (f == nullptr) {
        std::fprintf(stderr, "cannot read %s\n", path);
        return false;
    }
    char buffer[16384];
    Case current;
    while (std::fgets(buffer, sizeof(buffer), f) != nullptr) {
        std::string line(buffer);
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
            line.pop_back();
        }
        const std::vector<std::string> w = split(line);
        if (w.empty()) {
            continue;
        }
        const std::string& key = w[0];
        if (key == "style") {
            style_id = w[1];
        } else if (key == "case") {
            current = Case();
            current.name = w[1];
        } else if (key == "kind") {
            current.kind = kind_named(w[1]);
        } else if (key == "bounds") {
            for (int i = 0; i < 4; i++) current.bounds[i] = std::atoi(w[1 + i].c_str());
        } else if (key == "palette") {
            current.palette = std::atoi(w[1].c_str());
        } else if (key == "variant") {
            current.variant = std::atoi(w[1].c_str());
        } else if (key == "flags") {
            current.flags = std::atoi(w[1].c_str());
        } else if (key == "overlay") {
            current.overlay = w[1];
        } else if (key == "channel") {
            ChannelCase ch;
            for (std::size_t i = 2; i < w.size(); i++) {
                const std::size_t eq = w[i].find('=');
                const std::string k = w[i].substr(0, eq);
                const std::string v = w[i].substr(eq + 1);
                if (k == "label") ch.label = v;
                else if (k == "unit") ch.unit = static_cast<uint8_t>(std::atoi(v.c_str()));
                else if (k == "min") ch.minimum = number(v);
                else if (k == "max") ch.maximum = number(v);
                else if (k == "decimals") ch.decimals = static_cast<uint8_t>(std::atoi(v.c_str()));
                else if (k == "warn_lo") { ch.has_warn_lo = true; ch.warn_lo = number(v); }
                else if (k == "warn_hi") { ch.has_warn_hi = true; ch.warn_hi = number(v); }
                else if (k == "target") { ch.has_target = true; ch.target = number(v); }
                else if (k == "origin") { ch.has_origin = true; ch.origin = number(v); }
            }
            current.channels.push_back(ch);
        } else if (key == "live") {
            ChannelCase& ch = current.channels[static_cast<std::size_t>(std::atoi(w[1].c_str()))];
            ch.state = state_named(w[2]);
            ch.value = number(w[3]);
            ch.peak = number(w[4]);
            ch.warning = w[5] == "1";
            ch.beyond = static_cast<gauge_ui::ScaleEnd>(std::atoi(w[6].c_str()));
        } else if (key == "widget_state") {
            current.widget_state = state_named(w[1]);
        } else if (key == "strip" || key == "trail" || key == "envelope" || key == "trace" || key == "reference") {
            std::vector<float>& into = key == "strip" ? current.strip : key == "trail" ? current.trail
                                     : key == "envelope" ? current.envelope : key == "trace" ? current.trace
                                                                                              : current.reference;
            for (std::size_t i = 1; i < w.size(); i++) into.push_back(number(w[i]));
        } else if (key == "end") {
            cases.push_back(current);
        }
    }
    std::fclose(f);
    return true;
}

// ---------------------------------------------------------------------------- images

struct Image {
    int w = 0, h = 0;
    std::vector<uint16_t> px;
    // Exactly #202020 in the PNG: outside the panel, not compared. Judged on the 24-bit colour,
    // because #222222 (infograph's track) is #202020's RGB565 too.
    std::vector<uint8_t> outside;
};

uint16_t to565(unsigned r, unsigned g, unsigned b) {
    return static_cast<uint16_t>(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

void from565(uint16_t c, unsigned char* out) {
    const unsigned r = (c >> 11) & 0x1F, g = (c >> 5) & 0x3F, b = c & 0x1F;
    out[0] = static_cast<unsigned char>((r << 3) | (r >> 2));
    out[1] = static_cast<unsigned char>((g << 2) | (g >> 4));
    out[2] = static_cast<unsigned char>((b << 3) | (b >> 2));
}

enum class Load { OK, MISSING, LFS_POINTER };

// The golden PNGs are in Git LFS (04-gauge-v2.md GV0). A checkout without LFS has a pointer file
// in each one's place: that is a case not run, said out loud, not a failure of the renderer.
Load load_png(const std::string& path, Image& image) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (f == nullptr) {
        return Load::MISSING;
    }
    std::vector<unsigned char> bytes;
    unsigned char chunk[65536];
    std::size_t n;
    while ((n = std::fread(chunk, 1, sizeof(chunk), f)) > 0) {
        bytes.insert(bytes.end(), chunk, chunk + n);
    }
    std::fclose(f);
    static const char POINTER[] = "version https://git-lfs.github.com/spec";
    if (bytes.size() >= sizeof(POINTER) - 1 && std::memcmp(bytes.data(), POINTER, sizeof(POINTER) - 1) == 0) {
        return Load::LFS_POINTER;
    }
    // LVGL's LodePNG returns an lv_draw_buf_t, LVGL's to destroy. Its pixels are what was asked
    // for, 8-bit RGB packed row after row, whatever the buffer's header says.
    unsigned char* out = nullptr;
    unsigned w = 0, h = 0;
    const unsigned error = lodepng_decode24(&out, &w, &h, bytes.data(), bytes.size());
    if (error != 0) {
        std::fprintf(stderr, "%s: %s\n", path.c_str(), lodepng_error_text(error));
        return Load::MISSING;
    }
    lv_draw_buf_t* decoded = reinterpret_cast<lv_draw_buf_t*>(out);
    image.w = static_cast<int>(w);
    image.h = static_cast<int>(h);
    image.px.resize(static_cast<std::size_t>(w) * h);
    image.outside.resize(image.px.size());
    for (std::size_t i = 0; i < image.px.size(); i++) {
        const uint8_t* p = decoded->data + 3u * i;
        image.px[i] = to565(p[0], p[1], p[2]);
        image.outside[i] = p[0] == 0x20 && p[1] == 0x20 && p[2] == 0x20;
    }
    lv_draw_buf_destroy(decoded);
    return image.w == PANEL_PX && image.h == PANEL_PX ? Load::OK : Load::MISSING;
}

bool save_diff(const std::string& path, const Image& golden, const std::vector<uint16_t>& rendered,
               const std::vector<uint8_t>& map) {
    const int W = PANEL_PX * 3, H = PANEL_PX;
    std::vector<unsigned char> rgb(static_cast<std::size_t>(W) * H * 3, 0);
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < PANEL_PX; x++) {
            const std::size_t i = static_cast<std::size_t>(y) * PANEL_PX + x;
            from565(golden.px[i], &rgb[(static_cast<std::size_t>(y) * W + x) * 3]);
            from565(rendered[i], &rgb[(static_cast<std::size_t>(y) * W + PANEL_PX + x) * 3]);
            unsigned char* d = &rgb[(static_cast<std::size_t>(y) * W + 2 * PANEL_PX + x) * 3];
            unsigned char g[3];
            from565(golden.px[i], g);
            const unsigned char grey = static_cast<unsigned char>((g[0] + g[1] + g[2]) / 9);
            d[0] = d[1] = d[2] = grey;
            if (map[i] & 1) { d[0] = 255; d[1] = 40; d[2] = 40; }
            if (map[i] & 2) { d[0] = 40; d[1] = 255; d[2] = 40; }
            if ((map[i] & 3) == 3) { d[0] = 255; d[1] = 255; d[2] = 40; }
        }
    }
    unsigned char* png = nullptr;
    std::size_t size = 0;
    if (lodepng_encode24(&png, &size, rgb.data(), W, H) != 0) {
        return false;
    }
    FILE* f = std::fopen(path.c_str(), "wb");
    if (f != nullptr) {
        std::fwrite(png, 1, size, f);
        std::fclose(f);
    }
    lv_free(png);
    return f != nullptr;
}

// Within DILATION_PX of a pixel of `mask` (a square neighbourhood, so up to 2 px on each axis).
std::vector<uint8_t> dilate(const std::vector<uint8_t>& mask) {
    std::vector<uint8_t> rows(mask.size(), 0), out(mask.size(), 0);
    for (int y = 0; y < PANEL_PX; y++) {
        for (int x = 0; x < PANEL_PX; x++) {
            uint8_t v = 0;
            for (int d = -DILATION_PX; d <= DILATION_PX && !v; d++) {
                const int xx = x + d;
                v = (xx >= 0 && xx < PANEL_PX) ? mask[static_cast<std::size_t>(y) * PANEL_PX + xx] : 0;
            }
            rows[static_cast<std::size_t>(y) * PANEL_PX + x] = v;
        }
    }
    for (int y = 0; y < PANEL_PX; y++) {
        for (int x = 0; x < PANEL_PX; x++) {
            uint8_t v = 0;
            for (int d = -DILATION_PX; d <= DILATION_PX && !v; d++) {
                const int yy = y + d;
                v = (yy >= 0 && yy < PANEL_PX) ? rows[static_cast<std::size_t>(yy) * PANEL_PX + x] : 0;
            }
            out[static_cast<std::size_t>(y) * PANEL_PX + x] = v;
        }
    }
    return out;
}

struct ColorClass {
    std::string name;
    uint16_t rgb565 = 0;
    uint32_t rgb888 = 0;
};

// A class's pixel is exactly its RGB565. A nearer-colour rule was tried and rejected: an
// anti-aliased edge of a dark part over a black face is "near" every other dark colour.
bool member(uint16_t px565, const ColorClass& c) {
    return px565 == c.rgb565;
}

struct ClassResult {
    std::string name;
    uint16_t color = 0;
    int golden = 0, rendered = 0, missing = 0, extra = 0;
    // Pixels of exactly the listed RGB565.
    int exact_golden = 0, exact_rendered = 0;
    bool pass = true;
};

struct Comparison {
    bool pass = true;
    std::vector<ClassResult> classes;
    std::vector<uint8_t> map;
};

Comparison compare(const Image& golden, const std::vector<uint16_t>& rendered,
                   const std::vector<ColorClass>& classes) {
    Comparison result;
    result.map.assign(static_cast<std::size_t>(PANEL_PX) * PANEL_PX, 0);
    std::vector<uint8_t> inside(result.map.size(), 0);
    for (int y = 0; y < PANEL_PX; y++) {
        for (int x = 0; x < PANEL_PX; x++) {
            const std::size_t i = static_cast<std::size_t>(y) * PANEL_PX + x;
            const float dx = x + 0.5f - 233.0f, dy = y + 0.5f - 233.0f;
            inside[i] = !golden.outside[i] && dx * dx + dy * dy < 232.0f * 232.0f;
        }
    }
    std::set<uint16_t> seen;
    for (const ColorClass& entry : classes) {
        if (!seen.insert(entry.rgb565).second) {
            continue;  // two roles of one colour are one class
        }
        ClassResult cr;
        cr.name = entry.name;
        cr.color = entry.rgb565;
        std::vector<uint8_t> g(result.map.size(), 0), r(result.map.size(), 0);
        for (std::size_t i = 0; i < g.size(); i++) {
            g[i] = inside[i] && member(golden.px[i], entry);
            r[i] = inside[i] && member(rendered[i], entry);
            cr.golden += g[i];
            cr.rendered += r[i];
            cr.exact_golden += inside[i] && golden.px[i] == entry.rgb565;
            cr.exact_rendered += inside[i] && rendered[i] == entry.rgb565;
        }
        const std::vector<uint8_t> gd = dilate(g), rd = dilate(r);
        for (std::size_t i = 0; i < g.size(); i++) {
            if (g[i] && !rd[i]) {
                cr.missing++;
                result.map[i] |= 1;
            }
            if (r[i] && !gd[i]) {
                cr.extra++;
                result.map[i] |= 2;
            }
        }
        const auto tolerance = [](int n) {
            const int fraction = static_cast<int>(FRACTION_TOLERANCE * n);
            return fraction > ABS_TOLERANCE ? fraction : ABS_TOLERANCE;
        };
        // The listed colour itself: where the golden image has a part in it, so must the render.
        const bool colour_used = cr.exact_golden < ABS_TOLERANCE || cr.exact_rendered > 0;
        cr.pass = cr.missing <= tolerance(cr.golden) && cr.extra <= tolerance(cr.rendered) && colour_used;
        result.pass = result.pass && cr.pass;
        result.classes.push_back(cr);
    }
    return result;
}

// ---------------------------------------------------------------------------- rendering

const char* const ROLE_NAMES[] = {"background", "foreground", "accent", "muted", "warning", "track", "accent2"};
const char* const BLEND_NAMES[] = {"glow_inner_accent", "glow_inner_accent2", "glow_inner_warning", "glow_outer_accent",
                                   "glow_outer_accent2", "glow_outer_warning", "plot_fill", "warning_band"};
static_assert(sizeof(BLEND_NAMES) / sizeof(BLEND_NAMES[0]) == gauge_styles::BLEND_COUNT, "blend names");

// Whether a kind draws any part in blend `b`: a draw-order colour that names it, or, for a glow
// blend, a glow layer's colour. A blend no part is drawn in is in the image only as an
// anti-aliased edge: glow_arc's glow blends are its roles over the background at 35 % and 18 %,
// which is exactly what a role's edge over the background is at those coverages.
bool kind_draws_blend(const gauge_styles::StyleTables& t, gauge_ui::WidgetKind kind, std::size_t b) {
    const gauge_styles::KindTables* tables[] = {&t.dial, &t.number, &t.bar, &t.lamp, &t.dual,
                                               &t.columns, &t.gforce, &t.strip, &t.xy};
    const gauge_styles::KindTables& k = *tables[static_cast<std::size_t>(kind)];
    const bool glow = b <= static_cast<std::size_t>(gauge_styles::Blend::GLOW_OUTER_WARNING);
    for (uint8_t i = 0; i < k.draw_order_count; i++) {
        const gauge_styles::ColorRule& rule = k.draw_order[i].color;
        const gauge_styles::ColorSource sources[] = {rule.base, rule.warning, rule.no_data, rule.alternate, rule.blocked};
        for (const gauge_styles::ColorSource& src : sources) {
            if (src.kind == gauge_styles::SourceKind::BLEND && src.index == b) return true;
            if (src.kind == gauge_styles::SourceKind::GLOW && glow) return true;
        }
    }
    return false;
}

// Every record a plan points to, owned here for the length of one render.
struct Records {
    gauge_ui::StripHistory strip;
    gauge_ui::GforceHistory gforce;
    gauge_ui::XyTrace xy;
    gauge_ui::ReferencePoint reference[gauge_ui::MAX_REFERENCE_POINTS_PER_WIDGET];
};

std::vector<uint16_t> render_case(gauge_render::GaugeRenderer& renderer, const Case& c,
                                  const gauge_styles::StyleTables& tables) {
    const gauge_styles::Palette& pal = tables.palettes[c.palette];
    gauge_ui::GaugeStyle style;
    style.style = static_cast<gauge_ui::StyleId>(tables.style);
    style.value_font = static_cast<gauge_ui::ValueFont>(pal.value_font);
    style.light_face = pal.light_face;
    uint32_t* roles[] = {&style.colors.background_rgb, &style.colors.foreground_rgb, &style.colors.accent_rgb,
                         &style.colors.muted_rgb, &style.colors.warning_rgb, &style.colors.track_rgb,
                         &style.colors.accent2_rgb};
    for (std::size_t i = 0; i < gauge_styles::ROLE_COUNT; i++) {
        *roles[i] = pal.roles[i].rgb888;
    }

    static gauge_ui::View view;
    view = gauge_ui::View();
    std::snprintf(view.name, sizeof(view.name), "golden");
    gauge_ui::Widget widget;
    widget.kind = c.kind;
    widget.x = static_cast<int16_t>(c.bounds[0]);
    widget.y = static_cast<int16_t>(c.bounds[1]);
    widget.width = static_cast<uint16_t>(c.bounds[2]);
    widget.height = static_cast<uint16_t>(c.bounds[3]);
    widget.variant = static_cast<uint8_t>(c.variant);
    widget.flags = static_cast<uint8_t>(c.flags);
    gauge_ui::Channel channels[gauge_ui::MAX_CHANNELS_PER_WIDGET];
    const uint8_t count = static_cast<uint8_t>(c.channels.size());
    for (uint8_t i = 0; i < count; i++) {
        const ChannelCase& cc = c.channels[i];
        gauge_ui::Channel& ch = channels[i];
        std::snprintf(ch.label, sizeof(ch.label), "%s", cc.label.c_str());
        std::snprintf(ch.signal_name, sizeof(ch.signal_name), "golden_%u", static_cast<unsigned>(i));
        ch.unit = static_cast<gauge_ui::DisplayUnit>(cc.unit);
        ch.minimum = cc.minimum;
        ch.maximum = cc.maximum;
        ch.decimals = cc.decimals;
        ch.has_warn_lo = cc.has_warn_lo;
        ch.warn_lo = cc.warn_lo;
        ch.has_warn_hi = cc.has_warn_hi;
        ch.warn_hi = cc.warn_hi;
        ch.has_target = cc.has_target;
        ch.target = cc.target;
        ch.has_origin = cc.has_origin;
        ch.origin = cc.origin;
        ch.dirty_epsilon = 0.001f;
    }
    static Records records;
    uint8_t ref_count = 0;
    for (std::size_t i = 0; i + 1 < c.reference.size() && ref_count < gauge_ui::MAX_REFERENCE_POINTS_PER_WIDGET; i += 2) {
        records.reference[ref_count].x = c.reference[i];
        records.reference[ref_count].y = c.reference[i + 1];
        ref_count++;
    }
    view.add(widget, channels, count, ref_count ? records.reference : nullptr, ref_count);

    static gauge_ui::RenderPlan plan;
    plan = gauge_ui::RenderPlan();
    plan.screen = c.overlay == "degraded_badge" || c.overlay == "built_in_layout" ? gauge_ui::ScreenState::DEGRADED
                                                                                     : gauge_ui::ScreenState::OK;
    plan.now_ms = NOW_MS;
    plan.widget_count = 1;
    plan.channel_count = count;
    gauge_ui::WidgetRender& w = plan.widgets[0];
    w.state = c.widget_state;
    w.kind = c.kind;
    w.first_channel = 0;
    w.channel_count = count;
    w.dirty = true;
    for (uint8_t i = 0; i < count; i++) {
        const ChannelCase& cc = c.channels[i];
        gauge_ui::ChannelRender& r = plan.channels[i];
        r.state = cc.state;
        r.value = cc.value;
        r.peak = cc.peak;
        r.warning = cc.warning;
        // Long enough ago that the edge band has stopped blinking and is lit, as drawn.
        r.warning_since_ms = NOW_MS - 10000;
        r.beyond = cc.beyond;
        r.unit = cc.state == gauge_ui::WidgetState::VALUE || cc.state == gauge_ui::WidgetState::NO_DATA
                     ? gauge_ui::display_unit_text(channels[i].unit)
                     : "";
        r.label = channels[i].label;
        r.decimals = cc.decimals;
    }
    w.value = count > 0 ? plan.channels[0].value : NAN;
    const bool record_state = c.widget_state == gauge_ui::WidgetState::VALUE || c.widget_state == gauge_ui::WidgetState::NO_DATA;
    if (c.kind == gauge_ui::WidgetKind::STRIP && record_state && !c.strip.empty()) {
        records.strip.reset(30000);
        for (std::size_t i = 0; i < c.strip.size(); i++) {
            records.strip.advance(static_cast<uint32_t>(i * 500u), std::isfinite(c.strip[i]), c.strip[i]);
        }
        w.strip = &records.strip;
    }
    if (c.kind == gauge_ui::WidgetKind::GFORCE && record_state) {
        records.gforce.reset(gauge_ui::GFORCE_TRAIL_DEFAULT);
        for (std::size_t d = 0; d < c.envelope.size(); d++) {
            const float a = static_cast<float>(d) * 30.0f * 3.14159265f / 180.0f;
            records.gforce.offer(c.envelope[d] * std::sin(a), c.envelope[d] * std::cos(a), 0.001f, 0.001f);
        }
        records.gforce.drop_trail();
        if (c.widget_state == gauge_ui::WidgetState::VALUE) {
            for (std::size_t i = 0; i + 1 < c.trail.size(); i += 2) {
                records.gforce.offer(c.trail[i], c.trail[i + 1], 0.001f, 0.001f);
            }
            records.gforce.offer(c.channels[0].value, c.channels[1].value, 0.001f, 0.001f);
        }
        w.gforce = &records.gforce;
    }
    if (c.kind == gauge_ui::WidgetKind::XY && record_state) {
        records.xy.reset();
        for (std::size_t bin = 0; bin < c.trace.size(); bin++) {
            if (std::isfinite(c.trace[bin])) {
                records.xy.offer(channels[0], gauge_ui::XyTrace::bin_x(channels[0], bin), c.trace[bin], 0.0001f, NOW_MS);
            }
        }
        if (c.widget_state == gauge_ui::WidgetState::VALUE) {
            records.xy.offer(channels[0], c.channels[0].value, c.channels[1].value, 0.0001f, NOW_MS);
        }
        w.xy = &records.xy;
    }
    if (c.kind == gauge_ui::WidgetKind::XY) {
        w.reference_points = ref_count ? records.reference : nullptr;
        w.reference_point_count = ref_count;
    }

    lv_obj_t* screen = lv_display_get_screen_active(lv_display_get_default());
    renderer.build_view(screen, view, &style, 1);
    gauge_render::ApplyOptions options;
    options.built_in_notice = c.overlay == "built_in_layout";
    renderer.apply(plan, options);
    gauge_render::host::refresh();
    const uint16_t* fb = gauge_render::host::framebuffer();
    return std::vector<uint16_t>(fb, fb + PANEL_PX * PANEL_PX);
}

std::vector<uint16_t> render_system(gauge_render::GaugeRenderer& renderer, gauge_ui::ScreenState screen) {
    static gauge_ui::View view;
    view = gauge_ui::View();
    static gauge_ui::RenderPlan plan;
    plan = gauge_ui::RenderPlan();
    plan.screen = screen;
    plan.now_ms = 0;
    lv_obj_t* parent = lv_display_get_screen_active(lv_display_get_default());
    renderer.build_view(parent, view, nullptr, 0);
    renderer.apply(plan);
    gauge_render::host::refresh();
    const uint16_t* fb = gauge_render::host::framebuffer();
    return std::vector<uint16_t>(fb, fb + PANEL_PX * PANEL_PX);
}

std::map<std::string, std::string> read_expected(const char* path) {
    std::map<std::string, std::string> out;
    if (path == nullptr) {
        return out;
    }
    FILE* f = std::fopen(path, "r");
    if (f == nullptr) {
        return out;
    }
    char line[1024];
    while (std::fgets(line, sizeof(line), f) != nullptr) {
        std::string s(line);
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        if (s.empty() || s[0] == '#') continue;
        const std::size_t space = s.find(' ');
        out[s.substr(0, space)] = space == std::string::npos ? "" : s.substr(space + 1);
    }
    std::fclose(f);
    return out;
}

void print_classes(const Comparison& cmp) {
    for (const ClassResult& cr : cmp.classes) {
        if (cr.golden == 0 && cr.rendered == 0) continue;
        std::printf("      %-13s 0x%04X golden %6d rendered %6d missing %5d extra %5d%s\n", cr.name.c_str(), cr.color,
                    cr.golden, cr.rendered, cr.missing, cr.extra, cr.pass ? "" : "  FAIL");
    }
}

}  // namespace

int main(int argc, char** argv) {
    const char* cases_path = nullptr;
    const char* renders = nullptr;
    const char* system_dir = nullptr;
    const char* expect_path = nullptr;
    const char* out_dir = nullptr;
    const char* only = nullptr;
    bool verbose = false;
    bool write_all = false;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        const char* next = i + 1 < argc ? argv[i + 1] : nullptr;
        if (a == "--cases") { cases_path = next; i++; }
        else if (a == "--renders") { renders = next; i++; }
        else if (a == "--system") { system_dir = next; i++; }
        else if (a == "--expect") { expect_path = next; i++; }
        else if (a == "--out") { out_dir = next; i++; }
        else if (a == "--only") { only = next; i++; }
        else if (a == "--verbose") { verbose = true; }
        else if (a == "--write-all") { write_all = true; }
    }
    if (cases_path == nullptr || renders == nullptr) {
        std::fprintf(stderr, "usage: gauge_render_golden --cases FILE --renders DIR [--system DIR] [--expect FILE] [--out DIR]\n");
        return 2;
    }
    std::vector<Case> cases;
    std::string style_id;
    if (!read_cases(cases_path, style_id, cases)) {
        return 2;
    }
    // The cases' style, by its style_id: a palette index means nothing in another style's tables.
    const gauge_styles::StyleTables* found = nullptr;
    for (const gauge_styles::StyleTables& candidate : gauge_styles::STYLES) {
        if (style_id == candidate.style_id) {
            found = &candidate;
        }
    }
    if (found == nullptr) {
        std::fprintf(stderr, "%s names no compiled style ('%s')\n", cases_path, style_id.c_str());
        return 2;
    }
    const gauge_styles::StyleTables& tables = *found;
    const std::map<std::string, std::string> expected = read_expected(expect_path);
    if (out_dir != nullptr) {
        std::string command = std::string("mkdir -p '") + out_dir + "'";
        if (std::system(command.c_str()) != 0) {
            std::fprintf(stderr, "cannot create %s\n", out_dir);
        }
    }

    gauge_render::host::start();
    gauge_render::host::set_time(NOW_MS);
    static gauge_render::GaugeRenderer renderer;

    int passed = 0, failed = 0, unexpected = 0, now_passing = 0, skipped = 0;
    struct Drawn {
        std::string name;
        std::vector<uint16_t> golden, rendered;
    };
    std::map<std::string, std::vector<Drawn>> by_kind;
    const auto judge = [&](const std::string& name, const Image& golden, const std::vector<uint16_t>& rendered,
                           const std::vector<ColorClass>& classes) {
        const Comparison cmp = compare(golden, rendered, classes);
        const auto it = expected.find(name);
        const bool expected_fail = it != expected.end();
        if (cmp.pass) {
            passed++;
            if (expected_fail) {
                now_passing++;
                std::printf("PASS  %-40s (listed as an expected failure: remove it)\n", name.c_str());
            } else {
                std::printf("PASS  %s\n", name.c_str());
            }
        } else {
            failed++;
            if (!expected_fail) {
                unexpected++;
            }
            std::printf("FAIL  %-40s%s\n", name.c_str(), expected_fail ? (" (expected: " + it->second + ")").c_str() : "");
        }
        if (out_dir != nullptr && (write_all || !cmp.pass)) {
            const std::string base = name.substr(0, name.rfind('.'));
            save_diff(std::string(out_dir) + "/" + base + "-diff.png", golden, rendered, cmp.map);
        }
        if (verbose || !cmp.pass) {
            print_classes(cmp);
        }
    };

    for (const Case& c : cases) {
        if (only != nullptr && c.name != only) continue;
        Image golden;
        const Load load = load_png(std::string(renders) + "/" + c.name, golden);
        if (load == Load::LFS_POINTER) {
            skipped++;
            continue;
        }
        if (load != Load::OK) {
            std::printf("FAIL  %s (cannot read the golden image)\n", c.name.c_str());
            failed++;
            unexpected++;
            continue;
        }
        const std::vector<uint16_t> rendered = render_case(renderer, c, tables);
        if (verbose) {
            lv_mem_monitor_t mon;
            lv_mem_monitor(&mon);
            std::printf("      pool used %u free %u biggest %u\n", static_cast<unsigned>(mon.total_size - mon.free_size),
                        static_cast<unsigned>(mon.free_size), static_cast<unsigned>(mon.free_biggest_size));
        }
        const gauge_styles::Palette& pal = tables.palettes[c.palette];
        std::vector<ColorClass> parts;
        for (std::size_t r = 1; r < gauge_styles::ROLE_COUNT; r++) {
            parts.push_back(ColorClass{ROLE_NAMES[r], pal.roles[r].rgb565, pal.roles[r].rgb888});
        }
        for (std::size_t b = 0; b < gauge_styles::BLEND_COUNT; b++) {
            if (pal.has_blend[b] && kind_draws_blend(tables, c.kind, b)) {
                parts.push_back(ColorClass{BLEND_NAMES[b], pal.blends[b].rgb565, pal.blends[b].rgb888});
            }
        }
        // A class that is the background's colour is the background: not a part.
        std::vector<ColorClass> classes;
        for (const ColorClass& entry : parts) {
            if (entry.rgb565 != pal.roles[0].rgb565) classes.push_back(entry);
        }
        judge(c.name, golden, rendered, classes);
        if (c.palette == 0 && c.overlay.empty()) {
            by_kind[c.name.substr(0, c.name.find('-'))].push_back(Drawn{c.name, golden.px, rendered});
        }
    }

    if (system_dir != nullptr && only == nullptr) {
        const struct {
            const char* file;
            gauge_ui::ScreenState screen;
        } screens[] = {{"waiting_for_vehicle.png", gauge_ui::ScreenState::WAITING_FOR_VEHICLE},
                       {"dictionary_updating.png", gauge_ui::ScreenState::DICTIONARY_UPDATING},
                       {"incompatible.png", gauge_ui::ScreenState::INCOMPATIBLE}};
        std::vector<ColorClass> classes;
        const char* names[] = {"background", "foreground", "muted", "track", "warning"};
        for (std::size_t i = 1; i < 5; i++) {
            classes.push_back(ColorClass{names[i], gauge_styles::SYSTEM_COLORS[i].rgb565, gauge_styles::SYSTEM_COLORS[i].rgb888});
        }
        for (const auto& s : screens) {
            Image golden;
            const std::string name = std::string("_system/") + s.file;
            const Load load = load_png(std::string(system_dir) + "/" + s.file, golden);
            if (load == Load::LFS_POINTER) {
                skipped++;
                continue;
            }
            if (load != Load::OK) {
                std::printf("FAIL  %s (cannot read the golden image)\n", name.c_str());
                failed++;
                unexpected++;
                continue;
            }
            judge(std::string("system-") + s.file, golden, render_system(renderer, s.screen), classes);
        }
    }

    // States: within a kind, every pair of states renders differently.
    int alike = 0;
    for (const auto& kind : by_kind) {
        const auto& images = kind.second;
        for (std::size_t i = 0; i < images.size(); i++) {
            for (std::size_t j = i + 1; j < images.size(); j++) {
                int differ = 0, golden_differ = 0;
                for (std::size_t p = 0; p < images[i].rendered.size(); p++) {
                    differ += images[i].rendered[p] != images[j].rendered[p];
                    golden_differ += images[i].golden[p] != images[j].golden[p];
                }
                const int needed = golden_differ < DISTINCT_PIXELS ? golden_differ / 2 : DISTINCT_PIXELS;
                if (differ < needed) {
                    alike++;
                    std::printf("ALIKE %s and %s differ in %d pixels (the golden images in %d)\n", images[i].name.c_str(),
                                images[j].name.c_str(), differ, golden_differ);
                }
            }
        }
    }

    std::printf("\n%d passed, %d failed (%d not expected), %d expected failures now pass; %d pairs of states alike\n",
                passed, failed, unexpected, now_passing, alike);
    if (skipped > 0) {
        std::printf("SKIPPED: %d golden images are Git LFS pointers in this checkout, so those cases were not "
                    "compared. Run 'git lfs install --local && git lfs pull'.\n", skipped);
    }
    return (unexpected == 0 && alike == 0) ? 0 : 1;
}
