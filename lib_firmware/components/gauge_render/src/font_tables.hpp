#pragma once

// The generated font tables (fonts/gauge_fonts_generated.cpp, tools/fonts/gen_gauge_fonts.py), read
// by fonts.cpp and by the tests. Which value tables exist is the build's value-font option
// (fonts.hpp): the TrueType faces by default, the value bitmaps under OBDUCK_GAUGE_VALUE_FONTS_BITMAP.
// The label bitmaps are in both.

#include "lvgl.h"

#include <cstddef>
#include <cstdint>

#ifndef OBDUCK_GAUGE_VALUE_FONTS_BITMAP
#define OBDUCK_GAUGE_VALUE_FONTS_BITMAP 0
#endif

namespace obduck {
namespace gauge_render {
namespace font_tables {

// The most value faces and value steps fonts.cpp's fixed table holds. The generated tables
// static_assert they fit.
constexpr std::size_t MAX_VALUE_FACES = 24;
constexpr std::size_t MAX_VALUE_STEPS = 3;

// A compiled bitmap font: display.proto's ValueFont (0 for the label font) at `size_px`.
struct BitmapFont {
    uint8_t value_font;
    uint16_t size_px;
    const lv_font_t* font;
};

// A value face as a TrueType subset of the value glyphs, for Tiny TTF.
struct TrueTypeFace {
    uint8_t value_font;
    const uint8_t* data;
    uint32_t size;
};

// The value glyphs every style shares, and the value steps, largest first.
extern const char VALUE_GLYPHS[];
extern const uint16_t VALUE_STEPS_PX[];
extern const std::size_t VALUE_STEP_COUNT;

#if OBDUCK_GAUGE_VALUE_FONTS_BITMAP
extern const BitmapFont VALUE_BITMAPS[];
extern const std::size_t VALUE_BITMAP_COUNT;
#else
extern const TrueTypeFace VALUE_FACES[];
extern const std::size_t VALUE_FACE_COUNT;
#endif

extern const BitmapFont LABEL_FONTS[];
extern const std::size_t LABEL_FONT_COUNT;

}  // namespace font_tables
}  // namespace gauge_render
}  // namespace obduck
