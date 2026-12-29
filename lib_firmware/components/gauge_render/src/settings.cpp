#include "settings.hpp"

#include "obduck/gauge_render/fonts.hpp"

#include <cstring>

namespace obduck {
namespace gauge_render {

using gauge_styles::Role;
using gauge_ui::SettingsPage;

namespace {

// The label font's sizes (fonts.hpp): the button's words, the title and Device info's values, and
// Device info's row names and a value too long for its row.
constexpr uint16_t BUTTON_PX = 34;
constexpr uint16_t TEXT_PX = 24;
constexpr uint16_t SMALL_PX = 14;

constexpr float TITLE_BASELINE = 96.0f;
// The button's two words, and its one: their caps centred on the button's centre.
constexpr float BUTTON_LINE_1_BASELINE = 224.0f;
constexpr float BUTTON_LINE_2_BASELINE = 266.0f;
constexpr float BUTTON_SINGLE_BASELINE = 245.0f;
// "Peaks reset": the button drawn as a ring, its face the page's background.
constexpr float ACK_RING_WIDTH_PX = 12.0f;

// Device info: four rows, a name over a value.
constexpr float ROW_FIRST_NAME_BASELINE = 146.0f;
constexpr float ROW_VALUE_BELOW_NAME = 28.0f;
constexpr float ROW_PITCH = 58.0f;

// A dot a page, the current one lit.
constexpr float DOTS_Y = 392.0f;
constexpr float DOT_PITCH = 20.0f;
constexpr float DOT_RADIUS = 6.0f;

void copy_line(char* out, const char* text) {
    if (text == nullptr) {
        out[0] = '\0';
        return;
    }
    std::strncpy(out, text, SETTINGS_LINE_CHARS);
    out[SETTINGS_LINE_CHARS] = '\0';
}

struct Painter {
    const ScenePalette& palette;
    float sx;
    float sy;
    PrimList& out;

    uint32_t role(Role r) const {
        return palette.roles[static_cast<uint8_t>(r)];
    }

    void text(gauge_styles::Part part, uint8_t instance, float baseline, uint16_t px, Role color, const char* s) {
        out.text(part, instance, SETTINGS_CENTRE_PX + sx, baseline + sy, Anchor::MIDDLE, compiled_label_font(px),
                 role(color), s);
    }

    // `s` in TEXT_PX when its ink stays inside the safe circle on its row, else in SMALL_PX.
    void value(uint8_t instance, float baseline, const char* s) {
        const char* shown = s[0] == '\0' ? "-" : s;
        Prim probe;
        probe.type = PrimType::TEXT;
        probe.anchor = Anchor::MIDDLE;
        probe.p[0] = SETTINGS_CENTRE_PX;
        probe.p[1] = baseline;
        probe.font = compiled_label_font(TEXT_PX);
        std::strncpy(probe.text, shown, MAX_PRIM_TEXT - 1);
        int32_t left = 0;
        int32_t top = 0;
        int32_t bottom = 0;
        text_origin(probe, left, top, bottom);
        const float half = static_cast<float>(text_width(probe.font, shown)) / 2.0f + 1.0f;
        const float row_top = static_cast<float>(top) - SETTINGS_CENTRE_PX;
        const float row_bottom = static_cast<float>(bottom) + 1.0f - SETTINGS_CENTRE_PX;
        const float far_y = row_top * row_top > row_bottom * row_bottom ? row_top : row_bottom;
        const bool fits = half * half + far_y * far_y <= SETTINGS_SAFE_RADIUS_PX * SETTINGS_SAFE_RADIUS_PX;
        text(Part::VALUE, instance, baseline, fits ? TEXT_PX : SMALL_PX, Role::FOREGROUND, shown);
    }
};

}  // namespace

void settings_scene_from(const SettingsScreen& screen, SettingsScene& out) {
    out.page = screen.page;
    out.peaks_reset = screen.peaks_reset && screen.page == SettingsPage::RESET_PEAKS;
    copy_line(out.name, screen.name);
    copy_line(out.firmware, screen.firmware);
    copy_line(out.dictionary, screen.dictionary);
    copy_line(out.brightness, screen.brightness);
}

bool same_settings(const SettingsScene& a, const SettingsScene& b) {
    return a.page == b.page && a.peaks_reset == b.peaks_reset && std::strcmp(a.name, b.name) == 0 &&
           std::strcmp(a.firmware, b.firmware) == 0 && std::strcmp(a.dictionary, b.dictionary) == 0 &&
           std::strcmp(a.brightness, b.brightness) == 0;
}

bool settings_button_hit(SettingsPage page, int32_t x, int32_t y) {
    if (page == SettingsPage::DEVICE_INFO) {
        return false;
    }
    const float dx = static_cast<float>(x) - SETTINGS_CENTRE_PX;
    const float dy = static_cast<float>(y) - SETTINGS_CENTRE_PX;
    const float reach = SETTINGS_BUTTON_RADIUS_PX + SETTINGS_BUTTON_SLOP_PX;
    return dx * dx + dy * dy <= reach * reach;
}

void paint_settings(const SettingsScene& scene, const ScenePalette& palette, float shift_x, float shift_y,
                    PrimList& out) {
    out.clear();
    Painter p{palette, shift_x, shift_y, out};
    const float c = SETTINGS_CENTRE_PX;
    // The whole panel, so nothing of the view beneath shows (the gauges' warnings included: which
    // is why settings mode closes on its own after 10 s).
    out.rect(Part::TRACK, 250, shift_x, shift_y, 466.0f, 466.0f, p.role(Role::BACKGROUND));

    const bool info = scene.page == SettingsPage::DEVICE_INFO;
    p.text(Part::LABEL, 0, TITLE_BASELINE, TEXT_PX, Role::MUTED, info ? "DEVICE INFO" : "SETTINGS");

    if (info) {
        // Device info changes nothing, so it draws no button.
        const char* names[] = {"GAUGE", "FIRMWARE", "DICTIONARY", "BRIGHTNESS"};
        const char* values[] = {scene.name, scene.firmware, scene.dictionary, scene.brightness};
        for (uint8_t row = 0; row < 4; row++) {
            const float name_baseline = ROW_FIRST_NAME_BASELINE + ROW_PITCH * static_cast<float>(row);
            p.text(Part::SECONDARY, row, name_baseline, SMALL_PX, Role::MUTED, names[row]);
            p.value(row, name_baseline + ROW_VALUE_BELOW_NAME, values[row]);
        }
    } else if (scene.page == SettingsPage::RESET_PEAKS && scene.peaks_reset) {
        // Done: the button's fill goes, its edge stays, and its words say what happened.
        out.arc(Part::INDICATOR, 0, c + shift_x, c + shift_y, SETTINGS_BUTTON_RADIUS_PX - ACK_RING_WIDTH_PX / 2.0f,
                ACK_RING_WIDTH_PX, 0.0f, 360.0f, p.role(Role::ACCENT), false);
        p.text(Part::VALUE, 10, BUTTON_LINE_1_BASELINE, BUTTON_PX, Role::FOREGROUND, "PEAKS");
        p.text(Part::VALUE, 11, BUTTON_LINE_2_BASELINE, BUTTON_PX, Role::FOREGROUND, "RESET");
    } else {
        out.disc(Part::DISC, 0, c + shift_x, c + shift_y, SETTINGS_BUTTON_RADIUS_PX, p.role(Role::ACCENT));
        if (scene.page == SettingsPage::RESET_PEAKS) {
            p.text(Part::VALUE, 10, BUTTON_LINE_1_BASELINE, BUTTON_PX, Role::BACKGROUND, "RESET");
            p.text(Part::VALUE, 11, BUTTON_LINE_2_BASELINE, BUTTON_PX, Role::BACKGROUND, "PEAKS");
        } else {
            p.text(Part::VALUE, 10, BUTTON_SINGLE_BASELINE, BUTTON_PX, Role::BACKGROUND, "EXIT");
        }
    }

    // Where the page is among the pages, since a swipe wraps.
    for (uint8_t i = 0; i < gauge_ui::SETTINGS_PAGE_COUNT; i++) {
        const float x = c + DOT_PITCH * (static_cast<float>(i) - static_cast<float>(gauge_ui::SETTINGS_PAGE_COUNT - 1) / 2.0f);
        const bool lit = i == static_cast<uint8_t>(scene.page);
        out.disc(Part::DOT, i, x + shift_x, DOTS_Y + shift_y, DOT_RADIUS, p.role(lit ? Role::FOREGROUND : Role::TRACK));
    }
}

}  // namespace gauge_render
}  // namespace obduck
