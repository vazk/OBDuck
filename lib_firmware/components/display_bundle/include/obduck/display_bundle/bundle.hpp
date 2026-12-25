#pragma once

// Display bundle format 1: decode it within its bounds into D-067's layout model, then decide
// whether this Gauge may install it or keep it.
//
// Normative: D-094, and docs/14-wire-format.md § "Display bundle format 1 - frozen". This is the
// firmware half of vector class 14; the Console's encoder and validator are the other.
//
// check_bundle() reports the FIRST rule broken, in docs/14's order, with the view, widget and
// style it concerns. The order is part of the format: the vectors pin it, and a Console shows
// the one rule a Gauge names. Each step runs over the styles, then the views and their widgets
// in order; step 8 runs rule by rule.
//
// THE MODEL STARTS FROM ZERO, NEVER FROM ITS C++ DEFAULTS. GaugeColors defaults its foreground
// to white and Widget defaults range_max to 100, but in proto3 an omitted field means 0. So
// every model field is assigned from the wire, and an all-black style stays black.
//
// THE INSTALL CHECK USES THE PARSED DICTIONARY. validate_layout() checks types and units only
// once the Hub's beacon has bound the dictionary, and a Gauge takes a layout before it has seen
// any Hub. So step 9 resolves names through the parsed provisioned dictionary here, without
// asking whether it is renderable.
//
// Nothing here allocates. The decoded struct, the model and every buffer are the caller's: the
// nanopb struct alone is 8 KB, which belongs in PSRAM on a Gauge and never on a task stack.

#include "obduck/gauge_ui/dictionary.hpp"
#include "obduck/gauge_ui/layout.hpp"

#include "display.pb.h"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace display_bundle {

// The one format this build understands (GetObjectStatus.supported_formats).
constexpr uint32_t FORMAT_VERSION = 1;

constexpr std::size_t DEVICE_ID_BYTES = 16;
constexpr std::size_t DICTIONARY_SHA256_BYTES = 32;

// docs/14's rule names. Each is reported exactly as spelled here, and a refused commit's
// human_detail begins with it.
enum class BundleRule : uint8_t {
    OK = 0,
    // 1. Not a DisplayBundle within display.options: truncation, a known field of the wrong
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
    // 5. A style's colors, or a widget's signal, scale or bounds, is absent.
    FIELD_MISSING,
    // 6 and 7: a value out of range before narrowing, then validate_layout()'s own rules, both
    //    named as the model's rule.
    VIEW_REQUIRED,
    DEFAULT_VIEW_OUT_OF_RANGE,
    VIEW_NAME_REQUIRED,
    WIDGET_KIND_INVALID,
    STYLE_KIND_INVALID,
    STYLE_COLOR_INVALID,
    STYLE_REFERENCE_OUT_OF_RANGE,
    STYLE_KIND_MISMATCH,
    SIGNAL_NAME_REQUIRED,
    SCALE_INVALID,
    DECIMALS_INVALID,
    DIRTY_EPSILON_INVALID,
    BOUNDS_INVALID,
    BOUNDS_OUTSIDE_PANEL,
    // A validate_layout() rule a decoded bundle cannot break, such as an unterminated name.
    // Reported rather than mapped onto a neighbour, so a defect here is visible.
    LAYOUT_INVALID,
    // 8. Text grammar.
    SIGNAL_NAME_INVALID,
    EXPECTED_UNIT_INVALID,
    LABEL_INVALID,
    VIEW_NAME_INVALID,
    HARDWARE_INVALID,
    // 9. Install only.
    SIGNAL_TYPE_MISMATCH,
    EXPECTED_UNIT_MISMATCH
};

const char* bundle_rule_name(BundleRule rule);

enum class BundleStage : uint8_t {
    // CommitObjectTransfer: every step, against the manifest, the panel and the dictionary.
    INSTALL = 0,
    // Choosing a display slot after a restart: steps 1 to 3 without the panel check, and 5 to
    // 8. A widget step 9 would refuse degrades at runtime instead.
    BOOT = 1
};

constexpr uint8_t INDEX_NONE = gauge_ui::LAYOUT_INDEX_NONE;

struct BundleVerdict {
    BundleRule rule = BundleRule::OK;
    uint8_t view_index = INDEX_NONE;
    uint8_t widget_index = INDEX_NONE;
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
    // step 9's. nullptr matches no bundle.
    const gauge_ui::SignalDictionary* dictionary = nullptr;
};

// Which strings carried a NUL byte on the wire. nanopb stores a string NUL terminated, so
// "Main\0x" would otherwise read back as a valid "Main"; docs/14 allows printable ASCII only.
// One bit per widget, indexed by view.
struct WireText {
    bool hardware_has_nul = false;
    uint8_t view_name_has_nul = 0;
    uint8_t label_has_nul[gauge_ui::MAX_VIEWS_PER_LAYOUT] = {};
    uint8_t signal_name_has_nul[gauge_ui::MAX_VIEWS_PER_LAYOUT] = {};
    uint8_t expected_unit_has_nul[gauge_ui::MAX_VIEWS_PER_LAYOUT] = {};
};

// The caller's decode storage.
struct DecodedBundle {
    obduck_display_DisplayBundle message;
    WireText text;
};

// Decodes `bytes` into `decoded` and, when every step passes, leaves the model in `layout_out`.
// `layout_out` is assigned field by field from the wire; on a refusal its contents are
// unspecified and must not be used.
BundleVerdict check_bundle(const uint8_t* bytes, std::size_t length,
                           const BundleExpectation& expected, DecodedBundle& decoded,
                           gauge_ui::DisplayLayout& layout_out);

// The model's profile for a wire DisplayProfile, through docs/14's explicit table. UNKNOWN for
// a value the format does not define.
gauge_ui::DisplayProfileId model_profile(uint32_t wire_profile);

}  // namespace display_bundle
}  // namespace obduck
