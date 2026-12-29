// The Gauge's fonts (fonts.hpp): the generated tables (font_tables.hpp) behind fonts.hpp's lookups,
// the TrueType value fonts created on first use, and each font's ink.

#include "obduck/gauge_render/fonts.hpp"

#include "font_tables.hpp"

#include <cstring>

#if !OBDUCK_GAUGE_VALUE_FONTS_BITMAP && !LV_USE_TINY_TTF
#error "gauge_render's TrueType value fonts need LVGL's Tiny TTF (LV_USE_TINY_TTF): set it, or build the bitmap option"
#endif

namespace obduck {
namespace gauge_render {
namespace {

using font_tables::BitmapFont;

// The label font's glyph set: printable ASCII and the degree sign.
constexpr uint32_t LABEL_FIRST = 0x20;
constexpr uint32_t LABEL_LAST = 0x7E;
constexpr uint32_t DEGREE_SIGN = 0xB0;

// The ink of `letter`'s box, joined into `ink`. lv_font_conv's line is exactly this union over the
// font's glyphs (its ascent is the highest box top, its descent the lowest box bottom), boxes of
// empty glyphs such as the space included.
void join_ink(const lv_font_t* font, uint32_t letter, bool& any, TextInk& ink) {
    lv_font_glyph_dsc_t g;
    std::memset(&g, 0, sizeof(g));
    if (!lv_font_get_glyph_dsc(font, &g, letter, 0)) {
        return;
    }
    const int32_t above = static_cast<int32_t>(g.box_h) + g.ofs_y;
    const int32_t below = -static_cast<int32_t>(g.ofs_y);
    if (!any || above > ink.above) {
        ink.above = static_cast<int16_t>(above);
    }
    if (!any || below > ink.below) {
        ink.below = static_cast<int16_t>(below);
    }
    any = true;
}

// `value_font`'s no-data form (font_tables.hpp), or nullptr for a face the table does not list.
const font_tables::ValueForms* forms_of(uint8_t value_font) {
    for (std::size_t i = 0; i < font_tables::VALUE_FORM_COUNT; i++) {
        if (font_tables::VALUE_FORMS[i].value_font == value_font) {
            return &font_tables::VALUE_FORMS[i];
        }
    }
    return nullptr;
}

// A value font's ink: its value glyphs' and its no-data form's.
TextInk value_glyph_ink(const lv_font_t* font, uint8_t value_font) {
    TextInk ink;
    bool any = false;
    for (const char* c = font_tables::VALUE_GLYPHS; *c != '\0'; c++) {
        join_ink(font, static_cast<uint8_t>(*c), any, ink);
    }
    const font_tables::ValueForms* forms = forms_of(value_font);
    for (const uint32_t* letter = forms != nullptr ? forms->no_data_letters : nullptr; letter != nullptr && *letter != 0;
         letter++) {
        join_ink(font, *letter, any, ink);
    }
    return ink;
}

TextInk label_glyph_ink(const lv_font_t* font) {
    TextInk ink;
    bool any = false;
    for (uint32_t letter = LABEL_FIRST; letter <= LABEL_LAST; letter++) {
        join_ink(font, letter, any, ink);
    }
    join_ink(font, DEGREE_SIGN, any, ink);
    return ink;
}

// A bitmap font's ink, computed on first use into a slot parallel to its table.
struct BitmapInk {
    bool known = false;
    TextInk ink;
};

constexpr std::size_t MAX_LABEL_FONTS = 8;
BitmapInk g_label_ink[MAX_LABEL_FONTS];

const lv_font_t* find_bitmap(const BitmapFont* table, std::size_t count, uint8_t value_font, uint16_t size_px) {
    for (std::size_t i = 0; i < count; i++) {
        if (table[i].value_font == value_font && table[i].size_px == size_px) {
            return table[i].font;
        }
    }
    return nullptr;
}

// The ink of a font in `table`, or false when it is not there.
bool bitmap_ink(const BitmapFont* table, std::size_t count, BitmapInk* slots, std::size_t slot_count,
                const lv_font_t* font, bool value, TextInk& out) {
    for (std::size_t i = 0; i < count && i < slot_count; i++) {
        if (table[i].font == font) {
            if (!slots[i].known) {
                slots[i].ink = value ? value_glyph_ink(font, table[i].value_font) : label_glyph_ink(font);
                slots[i].known = true;
            }
            out = slots[i].ink;
            return true;
        }
    }
    return false;
}

#if OBDUCK_GAUGE_VALUE_FONTS_BITMAP

constexpr std::size_t MAX_VALUE_BITMAPS = font_tables::MAX_VALUE_FACES * font_tables::MAX_VALUE_STEPS;
BitmapInk g_value_ink[MAX_VALUE_BITMAPS];

bool value_ink(const lv_font_t* font, TextInk& out) {
    return bitmap_ink(font_tables::VALUE_BITMAPS, font_tables::VALUE_BITMAP_COUNT, g_value_ink, MAX_VALUE_BITMAPS,
                      font, true, out);
}

uint8_t value_font_of(const lv_font_t* font) {
    for (std::size_t i = 0; i < font_tables::VALUE_BITMAP_COUNT; i++) {
        if (font_tables::VALUE_BITMAPS[i].font == font) {
            return font_tables::VALUE_BITMAPS[i].value_font;
        }
    }
    return 0;
}

#else

// Tiny TTF's caches per font: a glyph cache and a rendered-glyph cache of this many entries each,
// and LV_TINY_TTF_CACHE_KERNING_CNT kerning pairs. Value text is the value glyphs and the no-data
// form, so 18 holds the 14 and a form's two more with two to spare, and the 14 x 14 = 196 pairs
// and a form's two fit 256: once warm, no entry is evicted and none is created.
constexpr std::size_t TTF_CACHE_GLYPHS = 18;
static_assert(sizeof("0123456789.-+:") - 1 + font_tables::MAX_FORM_GLYPHS <= TTF_CACHE_GLYPHS,
              "a font's glyph cache must hold every value glyph and its no-data form's");
static_assert(LV_TINY_TTF_CACHE_KERNING_CNT >= 14 * 14 + font_tables::MAX_NO_DATA_LETTERS - 1,
              "a font's kerning cache must hold every value glyph pair and its no-data form's");

// Tiny TTF's glyph box is one row taller than stb_truetype's and placed by its bottom, so its top
// row is one above stb's (fonts.hpp).
constexpr int16_t TTF_DROP_ROWS = 1;

enum class Made : uint8_t { NOT_YET = 0, MADE, FAILED };

struct Instance {
    Made made = Made::NOT_YET;
    lv_font_t* font = nullptr;
    TextInk ink;
};

// One font per face and size, kept for the life of the image (D-092: nothing after warm-up).
Instance g_instances[font_tables::MAX_VALUE_FACES][font_tables::MAX_TRUETYPE_SIZES];

int face_index(uint8_t value_font) {
    for (std::size_t i = 0; i < font_tables::VALUE_FACE_COUNT; i++) {
        if (font_tables::VALUE_FACES[i].value_font == value_font) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

// A TrueType size's place in the table: a value step or a numeral step.
int size_index(uint16_t size_px) {
    for (std::size_t i = 0; i < font_tables::TRUETYPE_SIZE_COUNT; i++) {
        if (font_tables::TRUETYPE_SIZES_PX[i] == size_px) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

// Rasterises one glyph into Tiny TTF's caches, looking up its kerning with `next`.
void warm_glyph(lv_font_t* font, uint32_t letter, uint32_t next) {
    lv_font_glyph_dsc_t g;
    std::memset(&g, 0, sizeof(g));
    if (lv_font_get_glyph_dsc(font, &g, letter, next) && lv_font_get_glyph_bitmap(&g, nullptr) != nullptr) {
        lv_font_glyph_release_draw_data(&g);
    }
}

// Rasterises every value glyph and looks up every pair, then the same for `value_font`'s no-data
// form, so Tiny TTF's caches hold everything a value can draw.
void warm(lv_font_t* font, uint8_t value_font) {
    for (const char* a = font_tables::VALUE_GLYPHS; *a != '\0'; a++) {
        warm_glyph(font, static_cast<uint8_t>(*a), 0);
        for (const char* b = font_tables::VALUE_GLYPHS; *b != '\0'; b++) {
            lv_font_glyph_dsc_t pair;
            std::memset(&pair, 0, sizeof(pair));
            lv_font_get_glyph_dsc(font, &pair, static_cast<uint8_t>(*a), static_cast<uint8_t>(*b));
        }
    }
    const font_tables::ValueForms* forms = forms_of(value_font);
    for (const uint32_t* letter = forms != nullptr ? forms->no_data_letters : nullptr; letter != nullptr && *letter != 0;
         letter++) {
        warm_glyph(font, letter[0], letter[1]);
    }
}

const lv_font_t* truetype_font(uint8_t value_font, uint16_t size_px) {
    const int face = face_index(value_font);
    const int size = size_index(size_px);
    if (face < 0 || size < 0) {
        return nullptr;
    }
    Instance& instance = g_instances[face][size];
    if (instance.made == Made::NOT_YET) {
        const font_tables::TrueTypeFace& source = font_tables::VALUE_FACES[face];
        instance.font = lv_tiny_ttf_create_data_ex(source.data, source.size, size_px, LV_FONT_KERNING_NORMAL,
                                                   TTF_CACHE_GLYPHS);
        if (instance.font == nullptr) {
            instance.made = Made::FAILED;
            return nullptr;
        }
        warm(instance.font, source.value_font);
        instance.ink = value_glyph_ink(instance.font, source.value_font);
        instance.ink.above = static_cast<int16_t>(instance.ink.above - TTF_DROP_ROWS);
        instance.ink.below = static_cast<int16_t>(instance.ink.below + TTF_DROP_ROWS);
        instance.ink.drop = TTF_DROP_ROWS;
        instance.made = Made::MADE;
    }
    return instance.made == Made::MADE ? instance.font : nullptr;
}

uint8_t value_font_of(const lv_font_t* font) {
    for (std::size_t f = 0; f < font_tables::VALUE_FACE_COUNT; f++) {
        for (std::size_t s = 0; s < font_tables::VALUE_STEP_COUNT; s++) {
            if (g_instances[f][s].made == Made::MADE && g_instances[f][s].font == font) {
                return font_tables::VALUE_FACES[f].value_font;
            }
        }
    }
    return 0;
}

bool value_ink(const lv_font_t* font, TextInk& out) {
    for (std::size_t f = 0; f < font_tables::VALUE_FACE_COUNT; f++) {
        for (std::size_t s = 0; s < font_tables::TRUETYPE_SIZE_COUNT; s++) {
            if (g_instances[f][s].made == Made::MADE && g_instances[f][s].font == font) {
                out = g_instances[f][s].ink;
                return true;
            }
        }
    }
    return false;
}

#endif

}  // namespace

bool value_fonts_truetype() {
    return !OBDUCK_GAUGE_VALUE_FONTS_BITMAP;
}

const lv_font_t* compiled_value_font(uint8_t value_font, uint16_t size_px) {
    if (value_font == 0) {
        return nullptr;
    }
#if OBDUCK_GAUGE_VALUE_FONTS_BITMAP
    return find_bitmap(font_tables::VALUE_BITMAPS, font_tables::VALUE_BITMAP_COUNT, value_font, size_px);
#else
    return truetype_font(value_font, size_px);
#endif
}

const lv_font_t* compiled_label_font(uint16_t size_px) {
    return find_bitmap(font_tables::LABEL_FONTS, font_tables::LABEL_FONT_COUNT, 0, size_px);
}

const char* no_data_text(const lv_font_t* font) {
    const uint8_t value_font = font == nullptr ? 0 : value_font_of(font);
    const font_tables::ValueForms* forms = value_font == 0 ? nullptr : forms_of(value_font);
    return forms != nullptr ? forms->no_data : NO_DATA_TEXT;
}

bool value_font_compiled(uint8_t value_font) {
    if (value_font == 0) {
        return false;
    }
#if OBDUCK_GAUGE_VALUE_FONTS_BITMAP
    for (std::size_t s = 0; s < font_tables::VALUE_STEP_COUNT; s++) {
        if (find_bitmap(font_tables::VALUE_BITMAPS, font_tables::VALUE_BITMAP_COUNT, value_font,
                        font_tables::VALUE_STEPS_PX[s]) == nullptr) {
            return false;
        }
    }
    return true;
#else
    return face_index(value_font) >= 0;
#endif
}

uint32_t value_fonts_made() {
    uint32_t made = 0;
#if !OBDUCK_GAUGE_VALUE_FONTS_BITMAP
    for (std::size_t f = 0; f < font_tables::VALUE_FACE_COUNT; f++) {
        for (std::size_t s = 0; s < font_tables::TRUETYPE_SIZE_COUNT; s++) {
            made += g_instances[f][s].made == Made::MADE ? 1u : 0u;
        }
    }
#endif
    return made;
}

bool value_font_made(uint8_t value_font, uint16_t size_px) {
#if OBDUCK_GAUGE_VALUE_FONTS_BITMAP
    (void)value_font;
    (void)size_px;
    return false;
#else
    const int face = face_index(value_font);
    const int size = size_index(size_px);
    return face >= 0 && size >= 0 && g_instances[face][size].made == Made::MADE;
#endif
}

TextInk text_ink(const lv_font_t* font) {
    TextInk ink;
    if (font == nullptr) {
        return ink;
    }
    if (value_ink(font, ink)) {
        return ink;
    }
    if (bitmap_ink(font_tables::LABEL_FONTS, font_tables::LABEL_FONT_COUNT, g_label_ink, MAX_LABEL_FONTS, font, false,
                   ink)) {
        return ink;
    }
    ink.above = static_cast<int16_t>(font->line_height - font->base_line);
    ink.below = static_cast<int16_t>(font->base_line);
    return ink;
}

}  // namespace gauge_render
}  // namespace obduck
