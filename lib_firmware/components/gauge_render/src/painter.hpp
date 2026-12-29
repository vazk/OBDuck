#pragma once

// The painter: a widget's scene -> its primitives, by the style's tables.
//
// This is where the nine kinds are drawn. Every ratio, size step, font step and part colour comes
// from the generated style tables (schema/generated/gauge_styles_generated.hpp); the shapes and
// their order follow tools/gauge_gen/gen.py, which draws the golden images from the same numbers.
// The primitives are sorted into the kind's draw order before they are returned.
//
// It decides nothing about the data. The scene says each channel's state, value, warning and
// scale end, as the interpreter judged them; a state other than VALUE has no value to draw.
//
// It draws the fill indicator mode with round or square caps, glow_arc's glow layers, thin bars
// with a pointer, and the strip's fill, line, stepped and bar plots. The segments, the tick fan and
// the needle are still GV9's; until then a style that asks for one is drawn as a fill.

#include "prims.hpp"
#include "scene.hpp"

#include <cstdint>

namespace obduck {
namespace gauge_render {

void paint(const WidgetScene& scene, PrimList& out);

// The parts a scene shows at its size: the SHOW_* bits of the kind's size step.
uint32_t shown_parts(const WidgetScene& scene);

// The largest step not above `target_px`, the smallest when none fits (style.json's rule).
uint16_t pick_step(const uint16_t* steps, uint8_t count, float target_px);

// The overlays and the system screens, in panel pixels.
void paint_degraded_badge(const gauge_styles::StyleTables& tables, const ScenePalette& palette,
                          PrimList& out);
void paint_built_in_notice(const gauge_styles::StyleTables& tables, const ScenePalette& palette,
                           PrimList& out);

struct SystemTexts {
    // Replaces line1 of dictionary_updating when not null: why nothing is renderable.
    const char* reason = nullptr;
    // incompatible's device lines and action; null keeps the screen's own.
    const char* device_1 = nullptr;
    const char* device_2 = nullptr;
    const char* action = nullptr;
    // The bring-up line under a system screen's text; null or empty draws none.
    const char* notice = nullptr;
};

void paint_system(gauge_styles::SystemScreenId screen, uint32_t now_ms, const SystemTexts& texts,
                  float shift_x, float shift_y, PrimList& out);

}  // namespace gauge_render
}  // namespace obduck
