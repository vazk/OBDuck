#pragma once

// The settings pages' primitives (D-104). The renderer keeps the page it last drew as a
// SettingsScene, so a page change or "Peaks reset" is a diff of two lists, as a system screen's
// motion is, and entering and leaving are whole repaints.

#include "obduck/gauge_render/settings.hpp"

#include "prims.hpp"
#include "scene.hpp"

namespace obduck {
namespace gauge_render {

struct SettingsScene {
    gauge_ui::SettingsPage page = gauge_ui::SettingsPage::RESET_PEAKS;
    bool peaks_reset = false;
    char name[SETTINGS_LINE_CHARS + 1] = {};
    char firmware[SETTINGS_LINE_CHARS + 1] = {};
    char dictionary[SETTINGS_LINE_CHARS + 1] = {};
    char brightness[SETTINGS_LINE_CHARS + 1] = {};
};

// Copies `screen` into `out`, texts cut to SETTINGS_LINE_CHARS.
void settings_scene_from(const SettingsScreen& screen, SettingsScene& out);

bool same_settings(const SettingsScene& a, const SettingsScene& b);

// The page over the whole panel, in `palette`'s roles, moved by the burn-in shift. Clears `out`.
void paint_settings(const SettingsScene& scene, const ScenePalette& palette, float shift_x, float shift_y,
                    PrimList& out);

}  // namespace gauge_render
}  // namespace obduck
