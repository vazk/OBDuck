#pragma once

// The settings mode's pages (D-104), as the renderer draws them, and where their button is.
//
// gauge_ui's SettingsMode decides which page shows and when; the renderer draws the page it is
// given in ApplyOptions::settings, over the whole panel, in the layout's palette (D-103: the first
// widget's, as the overlays are). A page is a title, one large round button or Device info's lines,
// and a dot a page. The button is BUTTON_RADIUS_PX, 240 px across: about 19 mm on the 1.43 inch
// panel, against docs/10's ~15 mm minimum. Everything is inside SAFE_RADIUS_PX of the centre.

#include "obduck/gauge_ui/settings.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace gauge_render {

constexpr float SETTINGS_CENTRE_PX = 233.0f;
constexpr float SETTINGS_BUTTON_RADIUS_PX = 120.0f;
// A tap this far outside the drawn button still lands on it: a moving car's aim is not exact.
constexpr float SETTINGS_BUTTON_SLOP_PX = 20.0f;
// Inside the round panel's edge, with the system screens' ring (r 213) as its measure.
constexpr float SETTINGS_SAFE_RADIUS_PX = 215.0f;

// The longest Device info line the renderer keeps, without its terminator.
constexpr std::size_t SETTINGS_LINE_CHARS = 23;

// One page, as the application hands it to the renderer for each plan. The texts are copied.
struct SettingsScreen {
    gauge_ui::SettingsPage page = gauge_ui::SettingsPage::RESET_PEAKS;
    // "Peaks reset", in place of Reset peaks' button, for a second after it acted.
    bool peaks_reset = false;
    // Device info: the Gauge's name, firmware, dictionary and brightness. Null or empty draws a
    // dash; a line longer than SETTINGS_LINE_CHARS is cut there.
    const char* name = nullptr;
    const char* firmware = nullptr;
    const char* dictionary = nullptr;
    const char* brightness = nullptr;
};

// Whether a press at (x, y), in panel pixels before the burn-in shift, lands on `page`'s button.
// Device info has none.
bool settings_button_hit(gauge_ui::SettingsPage page, int32_t x, int32_t y);

}  // namespace gauge_render
}  // namespace obduck
