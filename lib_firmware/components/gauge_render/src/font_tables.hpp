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

// The most value faces, value steps and TrueType sizes fonts.cpp's fixed tables hold. The
// generated tables static_assert they fit.
constexpr std::size_t MAX_VALUE_FACES = 24;
constexpr std::size_t MAX_VALUE_STEPS = 3;
constexpr std::size_t MAX_TRUETYPE_SIZES = 8;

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

// The most glyphs a face's no-data form adds to the value glyphs, at private-use code points from
// U+E000, and the most letters the form has: the no-data text's three. The generated table
// static_asserts the first; the second is the array below.
constexpr std::size_t MAX_FORM_GLYPHS = 2;
constexpr std::size_t MAX_NO_DATA_LETTERS = 3;

// A value face's no-data form (D-106): the no-data text (fonts.hpp) as HarfBuzz shapes it in the
// face, which is what the golden images show. Barlow Condensed's joined dashes, say, are a glyph at
// U+E000 then '-'. In UTF-8, as the renderer draws it, and as its code points, ended by 0.
struct ValueForms {
    uint8_t value_font;
    const char* no_data;
    uint32_t no_data_letters[MAX_NO_DATA_LETTERS + 1];
};

// The value glyphs every style shares, and the value steps, largest first.
extern const char VALUE_GLYPHS[];
extern const uint16_t VALUE_STEPS_PX[];
extern const std::size_t VALUE_STEP_COUNT;

// The sizes a TrueType value face is drawn at, largest first: the value steps and needle_dial's
// numeral steps (its numerals are drawn in the value face, D-106). The bitmap option compiles the
// value steps only.
extern const uint16_t TRUETYPE_SIZES_PX[];
extern const std::size_t TRUETYPE_SIZE_COUNT;

#if OBDUCK_GAUGE_VALUE_FONTS_BITMAP
extern const BitmapFont VALUE_BITMAPS[];
extern const std::size_t VALUE_BITMAP_COUNT;
#else
extern const TrueTypeFace VALUE_FACES[];
extern const std::size_t VALUE_FACE_COUNT;
#endif

// Every face's no-data form, in either option: the bitmaps carry the same forms as the subsets.
extern const ValueForms VALUE_FORMS[];
extern const std::size_t VALUE_FORM_COUNT;

extern const BitmapFont LABEL_FONTS[];
extern const std::size_t LABEL_FONT_COUNT;

}  // namespace font_tables
}  // namespace gauge_render
}  // namespace obduck
