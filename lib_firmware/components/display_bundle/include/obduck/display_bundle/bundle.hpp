#pragma once

// Display bundle format 2: decode it within its bounds into the Gauge's layout model, then
// decide whether this Gauge may install it or keep it.
//
// Normative: D-100, D-105, and docs/14-wire-format.md § "Display bundle format 2 - frozen". This
// is the firmware half of vector class 17; the Console's encoder and validator are the other. A
// Gauge decodes one format (D-105): a format 1 bundle is refused FORMAT_UNSUPPORTED, like any
// other format this build does not list.
//
// check_bundle() reports the FIRST rule broken, in docs/14's order, with the view, widget,
// channel and style it concerns. The order is part of the format: the vectors pin it, and a
// Console shows the one rule a Gauge names. Each step runs over the styles, then the views in
// order, each view's widgets in order and each widget's channels in order; within one element
// a step's rules run in the order the list gives them.
//
// EVERY RULE IS JUDGED ON THE DECODED MESSAGE, BEFORE THE MODEL EXISTS. nanopb holds every
// value at its wire width, so a channel_count of 2^32 - 1 is judged as that number, never as
// whatever it narrows to. Only a bundle that passes every step is copied into the model.
//
// THE MODEL STARTS FROM ZERO, NEVER FROM ITS C++ DEFAULTS. GaugeColors defaults its foreground
// to white and Channel defaults its gain to 1, but in proto3 an omitted field means 0. So every
// model field is assigned from the wire, and an all-black style stays black.
//
// THE INSTALL CHECK USES THE PARSED DICTIONARY. The interpreter resolves names only once the
// Hub's beacon has bound the dictionary, and a Gauge takes a layout before it has seen any Hub.
// So step 11 resolves names through the parsed provisioned dictionary here, without asking
// whether it is renderable.
//
// Nothing here allocates. The decoded struct, the model and every buffer are the caller's: the
// nanopb struct alone is about 24 KB, which belongs in PSRAM on a Gauge and never on a task
// stack.

#include "obduck/gauge_ui/dictionary.hpp"
#include "obduck/gauge_ui/layout.hpp"

#include "display.pb.h"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace display_bundle {

// The one format this build understands (GetObjectStatus.supported_formats).
constexpr uint32_t FORMAT_VERSION = 2;

constexpr std::size_t DEVICE_ID_BYTES = 16;
constexpr std::size_t DICTIONARY_SHA256_BYTES = 32;

// What this image can draw: the obduck.display.GaugeStyle, ValueFont and DisplayUnit values it
// supports, in display.proto's order. A bundle naming any other value is refused at step 6, and
// GetObjectStatus reports these lists so a Console finds out before a transfer (D-100). This
// image supports every value display.proto lists; display_store.cpp fails the build when an
// enum gains a value these lists do not have. The one exception is gauge_render's bitmap
// value-font option (D-102, OBDUCK_GAUGE_VALUE_FONTS_BITMAP), which compiles rounded_ring's four
// faces only and so reports only those. gauge_render's tests check, in each option, that the image
// draws every value font listed here and no other.
constexpr uint32_t SUPPORTED_GAUGE_STYLES[] = {1, 2, 3, 4, 5, 6, 7};
#if defined(OBDUCK_GAUGE_VALUE_FONTS_BITMAP) && OBDUCK_GAUGE_VALUE_FONTS_BITMAP
constexpr uint32_t SUPPORTED_VALUE_FONTS[] = {1, 2, 3, 4};
#else
constexpr uint32_t SUPPORTED_VALUE_FONTS[] = {1,  2,  3,  4,  5,  6,  7,  8,  9, 10,
                                              11, 12, 13, 14, 15, 16, 17, 18, 19};
#endif
// 0 is a lamp channel's unit, so it is in the table.
constexpr uint32_t SUPPORTED_DISPLAY_UNITS[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14};

// docs/14's rule names. Each is reported exactly as spelled here, and a refused commit's
// human_detail begins with it.
enum class BundleRule : uint8_t {
    OK = 0,
    // 1. Not a DisplayBundleV2 within display.options: truncation, a known field of the wrong
    //    wire type, a value wider than 32 bits, or a string, bytes or count over its bound.
    DECODE_FAILED,
    // 2.
    FORMAT_UNSUPPORTED,
    // 3. Identity.
    ID_INVALID,
    DEVICE_MISMATCH,
    HARDWARE_MISMATCH,
    PROFILE_UNKNOWN,
    DISPLAY_PROFILE_MISMATCH,   // install only
    // 4. Install only.
    DICTIONARY_MISMATCH,
    // 5. A style's colors or a widget's bounds is absent.
    FIELD_MISSING,
    // 6. A value out of range before narrowing.
    STYLE_UNSUPPORTED,
    VALUE_FONT_UNSUPPORTED,
    STYLE_COLOR_INVALID,
    WIDGET_KIND_INVALID,
    DISPLAY_UNIT_INVALID,
    FLAGS_INVALID,
    BRIGHTNESS_INVALID,
    // 6 and 7.
    DEFAULT_VIEW_OUT_OF_RANGE,
    STYLE_REFERENCE_OUT_OF_RANGE,
    BOUNDS_INVALID,
    // 6 and 8.
    DECIMALS_INVALID,
    // 7. The structure.
    VIEW_REQUIRED,
    VIEW_NAME_REQUIRED,
    CHANNEL_COUNT_INVALID,
    CHANNELS_MISMATCH,
    REFERENCE_COUNT_INVALID,
    REFERENCE_POINTS_MISMATCH,
    BOUNDS_OUTSIDE_PANEL,
    // 8. Each channel.
    SIGNAL_NAME_REQUIRED,
    SOURCE_UNIT_REQUIRED,
    LAMP_CHANNEL_INVALID,
    DISPLAY_UNIT_REQUIRED,
    CONVERSION_INVALID,
    SCALE_INVALID,
    VALUE_TOO_WIDE,
    DIRTY_EPSILON_INVALID,
    THRESHOLD_INVALID,
    TARGET_INVALID,
    ORIGIN_INVALID,
    COLUMNS_MISMATCH,
    // 9. Each widget.
    VARIANT_INVALID,
    PARAM_INVALID,
    REFERENCE_RUN_INVALID,
    // 10. Text grammar.
    SIGNAL_NAME_INVALID,
    SOURCE_UNIT_INVALID,
    LABEL_INVALID,
    VIEW_NAME_INVALID,
    // 11. Install only.
    SIGNAL_TYPE_MISMATCH,
    SOURCE_UNIT_MISMATCH,
    // A bundle every step accepted whose model validate_layout() refuses: a defect here, never
    // a rule of the format. Reported rather than mapped onto a neighbour, so it is visible.
    LAYOUT_INVALID
};

const char* bundle_rule_name(BundleRule rule);

enum class BundleStage : uint8_t {
    // CommitObjectTransfer: every step, against the manifest, the panel and the dictionary.
    INSTALL = 0,
    // Choosing a display slot after a restart: steps 1 to 3 without the panel check, and 5 to
    // 10. A channel step 11 would refuse is UNAVAILABLE at runtime instead.
    BOOT = 1
};

constexpr uint8_t INDEX_NONE = gauge_ui::LAYOUT_INDEX_NONE;

struct BundleVerdict {
    BundleRule rule = BundleRule::OK;
    uint8_t view_index = INDEX_NONE;
    uint8_t widget_index = INDEX_NONE;
    // Within its widget, 0 to channel_count - 1, never the index in the view's list.
    uint8_t channel_index = INDEX_NONE;
    uint8_t style_index = INDEX_NONE;

    bool ok() const {
        return rule == BundleRule::OK;
    }
};

// What the bundle is checked against. Pointers must outlive the call.
struct BundleExpectation {
    BundleStage stage = BundleStage::INSTALL;
    // This Gauge's stable device ID, DEVICE_ID_BYTES long. nullptr matches nothing.
    const uint8_t* device_id = nullptr;
    // This board's hardware string, NUL terminated.
    const char* hardware = "";

    // INSTALL only.
    uint32_t manifest_format_version = 0;
    // The panel the Gauge identified at boot, as an obduck.display.DisplayProfile number.
    // UNSPECIFIED matches no bundle.
    uint32_t panel_profile = obduck_display_DisplayProfile_DISPLAY_PROFILE_UNSPECIFIED;
    // The parsed provisioned dictionary: its identity is step 4's hash and its descriptors are
    // step 11's. nullptr matches no bundle.
    const gauge_ui::SignalDictionary* dictionary = nullptr;
};

// The wire length of every string the rules read, from the bytes after nanopb accepted them.
// nanopb stores a string NUL terminated and keeps the bytes after a NUL inside it, so
// "Main\0x" would otherwise read back as a valid "Main". With the length, a string is empty
// only when the wire's is, and holds a NUL exactly when one of its bytes is 0.
struct WireText {
    uint8_t hardware = 0;
    uint8_t view_name[gauge_ui::MAX_VIEWS_PER_LAYOUT] = {};
    // By view, then by position in the view's channel list.
    uint8_t label[gauge_ui::MAX_VIEWS_PER_LAYOUT][gauge_ui::MAX_CHANNELS_PER_VIEW] = {};
    uint8_t signal_name[gauge_ui::MAX_VIEWS_PER_LAYOUT][gauge_ui::MAX_CHANNELS_PER_VIEW] = {};
    uint8_t source_unit[gauge_ui::MAX_VIEWS_PER_LAYOUT][gauge_ui::MAX_CHANNELS_PER_VIEW] = {};
};

// The caller's decode storage.
struct DecodedBundle {
    obduck_display_DisplayBundleV2 message;
    WireText text;
};

// Decodes `bytes` into `decoded` and, when every step passes, leaves the model in `layout_out`.
// `layout_out` is assigned field by field from the wire; on a refusal its contents are
// unspecified and must not be used.
BundleVerdict check_bundle(const uint8_t* bytes, std::size_t length,
                           const BundleExpectation& expected, DecodedBundle& decoded,
                           gauge_ui::DisplayLayout& layout_out);

// The model's profile for a wire DisplayProfile, through docs/14's format 2 table: 1, 2 and 5.
// UNKNOWN for every other value, the portrait 3 and 4 included.
gauge_ui::DisplayProfileId model_profile(uint32_t wire_profile);

}  // namespace display_bundle
}  // namespace obduck
