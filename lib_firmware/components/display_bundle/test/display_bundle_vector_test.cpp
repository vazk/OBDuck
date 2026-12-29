// Vector class 17, schema/testvectors/display_bundle_v2.json, run by the Gauge firmware's
// decoder, validator, activator and boot selection (docs/14-wire-format.md § Display bundle
// format 2 - candidate).
//
// Every case is judged three ways:
//
//   decode     check_bundle() at the install stage gives the case's rule and indices, and an
//              accepted case decodes to exactly its model - identity fields from the nanopb
//              struct, everything else from the DisplayLayout the Gauge renders.
//   install    a Gauge built as product_stack builds one commits the bytes: the activator's
//              status, detail and human_detail, or activation and a persisted slot.
//   boot       the same bytes in a display slot, then a restart: the boot rule and indices, or
//              the layout chosen, dictionary_current, and which channels resolve UNAVAILABLE
//              against the fixture dictionary through the interpreter's own resolve_channel().
//              The real interpreter, which draws channel 0 of each widget until GV3, must
//              agree on every widget's channel 0.
//
// A case that fails names itself and every disagreement, so one run lists every defect.

#include "display_bundle_test_support.hpp"

#include "obduck/display_bundle/bundle.hpp"
#include "obduck/gauge_ui/interpreter.hpp"
#include "obduck/gauge_ui/snapshot.hpp"

#include "obduck_test.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

using namespace obduck::display_bundle;  // NOLINT: a test of one component's whole surface
using namespace obduck::display_bundle::test_support;  // NOLINT

using obduck::gauge_ui::DisplayLayout;
using obduck::gauge_ui::WidgetKind;
using obduck::vectors::JsonValue;

namespace {

class Report {
public:
    explicit Report(const std::string& name) : name_(name) {}

    template <typename A, typename B>
    void expect_eq(const std::string& what, const A& actual, const B& expected) {
        if (!(actual == expected)) {
            std::ostringstream line;
            line << what << ": got " << actual << ", expected " << expected;
            failures_.push_back(line.str());
        }
    }

    void expect(const std::string& what, bool condition) {
        if (!condition) {
            failures_.push_back(what);
        }
    }

    bool ok() const {
        return failures_.empty();
    }

    std::string text() const {
        std::string out = name_ + ":";
        for (const std::string& failure : failures_) {
            out += "\n    " + failure;
        }
        return out;
    }

private:
    std::string name_;
    std::vector<std::string> failures_;
};

// display.proto's names, by number. The model writes an enum by name, or by number where
// display.proto has none.
const char* const KIND_NAMES[] = {"WIDGET_KIND_UNSPECIFIED", "WIDGET_KIND_DIAL",
                                  "WIDGET_KIND_NUMBER",      "WIDGET_KIND_BAR",
                                  "WIDGET_KIND_LAMP",        "WIDGET_KIND_DUAL",
                                  "WIDGET_KIND_COLUMNS",     "WIDGET_KIND_GFORCE",
                                  "WIDGET_KIND_STRIP",       "WIDGET_KIND_XY"};
const char* const STYLE_NAMES[] = {"GAUGE_STYLE_UNSPECIFIED", "GAUGE_STYLE_ROUNDED_RING",
                                   "GAUGE_STYLE_NEEDLE_DIAL", "GAUGE_STYLE_GLOW_ARC",
                                   "GAUGE_STYLE_FLAT_BLOCK",  "GAUGE_STYLE_LED_SEGMENTS",
                                   "GAUGE_STYLE_TICK_SCALE",  "GAUGE_STYLE_FINE_LINE"};
const char* const FONT_NAMES[] = {
    "VALUE_FONT_UNSPECIFIED",         "VALUE_FONT_NUNITO_800",
    "VALUE_FONT_OUTFIT_500",          "VALUE_FONT_INTER_600",
    "VALUE_FONT_MANROPE_700",         "VALUE_FONT_BARLOW_CONDENSED_600",
    "VALUE_FONT_OSWALD_500",          "VALUE_FONT_JOST_500",
    "VALUE_FONT_RUSSO_ONE_400",       "VALUE_FONT_ORBITRON_600",
    "VALUE_FONT_AUDIOWIDE_400",       "VALUE_FONT_BEBAS_NEUE_400",
    "VALUE_FONT_SPACE_GROTESK_600",   "VALUE_FONT_TEKO_600",
    "VALUE_FONT_SAIRA_CONDENSED_700", "VALUE_FONT_SHARE_TECH_MONO_400",
    "VALUE_FONT_SAIRA_CONDENSED_600", "VALUE_FONT_CHAKRA_PETCH_600",
    "VALUE_FONT_INTER_300",           "VALUE_FONT_JETBRAINS_MONO_500"};
const char* const UNIT_NAMES[] = {"DISPLAY_UNIT_UNSPECIFIED", "DISPLAY_UNIT_BAR",
                                  "DISPLAY_UNIT_PSI",         "DISPLAY_UNIT_KPA",
                                  "DISPLAY_UNIT_DEGC",        "DISPLAY_UNIT_DEGF",
                                  "DISPLAY_UNIT_KPH",         "DISPLAY_UNIT_MPH",
                                  "DISPLAY_UNIT_RPM",         "DISPLAY_UNIT_PCT",
                                  "DISPLAY_UNIT_V",           "DISPLAY_UNIT_AFR",
                                  "DISPLAY_UNIT_LAMBDA",      "DISPLAY_UNIT_G",
                                  "DISPLAY_UNIT_COUNT"};
const char* const PROFILE_NAMES[] = {"DISPLAY_PROFILE_UNSPECIFIED",
                                     "DISPLAY_PROFILE_WAVESHARE_143_SH8601",
                                     "DISPLAY_PROFILE_WAVESHARE_143_CO5300",
                                     "DISPLAY_PROFILE_WAVESHARE_164_CO5300_V1",
                                     "DISPLAY_PROFILE_WAVESHARE_164_CO5300_V2"};

template <std::size_t N>
std::string enum_name(const char* const (&names)[N], uint32_t number) {
    return number < N ? std::string(names[number]) : std::to_string(number);
}

// The model's enum, as a name, or as a number where display.proto has no name for it.
std::string model_enum(const JsonValue& value) {
    if (value.kind() == JsonValue::Kind::STRING) {
        return value.as_string();
    }
    return std::to_string(value.as_uint64());
}

// The model's wire kind number for the firmware's WidgetKind (docs/14's table, written out
// here rather than asked of the code under test).
uint32_t wire_kind(WidgetKind kind) {
    switch (kind) {
        case WidgetKind::DIAL: return 1;
        case WidgetKind::NUMBER: return 2;
        case WidgetKind::BAR: return 3;
        case WidgetKind::LAMP: return 4;
        case WidgetKind::DUAL: return 5;
        case WidgetKind::COLUMNS: return 6;
        case WidgetKind::GFORCE: return 7;
        case WidgetKind::STRIP: return 8;
        case WidgetKind::XY: return 9;
    }
    return 0;
}

// The model's float, compared as binary32 bits, so -0.0 and +0.0 differ as the vectors intend.
uint32_t float_bits(float value) {
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

float model_float(const JsonValue& value) {
    if (value.kind() == JsonValue::Kind::STRING) {
        if (value.as_string() == "NaN") return std::nanf("");
        if (value.as_string() == "Infinity") return INFINITY;
        return -INFINITY;
    }
    return static_cast<float>(value.as_number());
}

template <typename Enum>
uint32_t number_of(const Enum& field) {
    uint32_t bits = 0;
    static_assert(sizeof(bits) == sizeof(field), "a 32-bit enum");
    std::memcpy(&bits, &field, sizeof(bits));
    return bits;
}

uint64_t model_uint(const JsonValue& object, const char* key) {
    return object.has(key) ? object.at(key).as_uint64() : 0;
}

void compare_float(Report& report, const std::string& what, float actual, const JsonValue& want) {
    report.expect_eq(what + " bits", float_bits(actual), float_bits(model_float(want)));
}

void compare_optional(Report& report, const std::string& what, bool present, float actual,
                      const JsonValue& channel, const char* key) {
    report.expect_eq(what + " present", present, channel.has(key));
    if (present && channel.has(key)) {
        compare_float(report, what, actual, channel.at(key));
    }
}

void compare_channel(Report& report, const std::string& at, const obduck::gauge_ui::Channel& got,
                     const JsonValue& want) {
    report.expect_eq(at + ".label", std::string(got.label), want.at("label").as_string());
    report.expect_eq(at + ".signal_name", std::string(got.signal_name),
                     want.at("signal_name").as_string());
    report.expect_eq(at + ".source_unit", std::string(got.source_unit),
                     want.at("source_unit").as_string());
    report.expect_eq(at + ".unit", enum_name(UNIT_NAMES, static_cast<uint32_t>(got.unit)),
                     model_enum(want.at("unit")));
    compare_float(report, at + ".gain", got.gain, want.at("gain"));
    compare_float(report, at + ".offset", got.offset, want.at("offset"));
    compare_float(report, at + ".minimum", got.minimum, want.at("minimum"));
    compare_float(report, at + ".maximum", got.maximum, want.at("maximum"));
    report.expect_eq(at + ".decimals", static_cast<unsigned>(got.decimals),
                     static_cast<unsigned>(want.at("decimals").as_uint64()));
    compare_float(report, at + ".dirty_epsilon", got.dirty_epsilon, want.at("dirty_epsilon"));
    compare_optional(report, at + ".warn_lo", got.has_warn_lo, got.warn_lo, want, "warn_lo");
    compare_optional(report, at + ".warn_hi", got.has_warn_hi, got.warn_hi, want, "warn_hi");
    compare_optional(report, at + ".target", got.has_target, got.target, want, "target");
    compare_optional(report, at + ".origin", got.has_origin, got.origin, want, "origin");
}

void compare_model(Report& report, const JsonValue& model, const DecodedBundle& decoded,
                   const DisplayLayout& layout) {
    const obduck_display_DisplayBundleV2& message = decoded.message;
    report.expect_eq("format_version", message.format_version,
                     static_cast<uint32_t>(model.at("format_version").as_uint64()));
    report.expect_eq("target_device_id",
                     obduck::vectors::hex_from_bytes(message.target_device_id.bytes,
                                                     message.target_device_id.size),
                     model.at("target_device_id_hex").as_string());
    report.expect_eq("target_hardware", std::string(message.target_hardware),
                     model.at("target_hardware").as_string());
    report.expect_eq("display_profile",
                     enum_name(PROFILE_NAMES, number_of(message.display_profile)),
                     model_enum(model.at("display_profile")));
    report.expect_eq("dictionary_sha256",
                     obduck::vectors::hex_from_bytes(message.dictionary_sha256.bytes,
                                                     message.dictionary_sha256.size),
                     model.at("dictionary_sha256_hex").as_string());
    // docs/14's format 2 table: wire 1, 2 and 5.
    const std::string profile = model_enum(model.at("display_profile"));
    int model_id = -1;
    if (profile == "DISPLAY_PROFILE_WAVESHARE_143_SH8601") model_id = 0;
    if (profile == "DISPLAY_PROFILE_WAVESHARE_143_CO5300") model_id = 1;
    if (profile == "5") model_id = 2;
    report.expect_eq("model display_profile", static_cast<int>(layout.display_profile), model_id);
    report.expect_eq("follow_group", layout.follow_group, model.at("follow_group").as_boolean());
    report.expect_eq("default_view_index", static_cast<unsigned>(layout.default_view_index),
                     static_cast<unsigned>(model.at("default_view_index").as_uint64()));
    report.expect_eq("brightness_percent", static_cast<unsigned>(layout.brightness_percent),
                     static_cast<unsigned>(model.at("brightness_percent").as_uint64()));

    const JsonValue& styles = model.at("styles");
    report.expect_eq("style_count", static_cast<std::size_t>(layout.style_count), styles.size());
    for (std::size_t index = 0; index < styles.size() && index < layout.style_count; index++) {
        const JsonValue& style = styles.at(index);
        const obduck::gauge_ui::GaugeStyle& got = layout.styles[index];
        const std::string at = "styles[" + std::to_string(index) + "]";
        report.expect_eq(at + ".style", enum_name(STYLE_NAMES, static_cast<uint32_t>(got.style)),
                         model_enum(style.at("style")));
        report.expect_eq(at + ".value_font",
                         enum_name(FONT_NAMES, static_cast<uint32_t>(got.value_font)),
                         model_enum(style.at("value_font")));
        report.expect_eq(at + ".light_face", got.light_face, style.at("light_face").as_boolean());
        // An absent colour is 0 in proto3, never the model's C++ default.
        const JsonValue& colors = style.at("colors");
        report.expect_eq(at + ".background_rgb", static_cast<uint64_t>(got.colors.background_rgb),
                         model_uint(colors, "background_rgb"));
        report.expect_eq(at + ".foreground_rgb", static_cast<uint64_t>(got.colors.foreground_rgb),
                         model_uint(colors, "foreground_rgb"));
        report.expect_eq(at + ".accent_rgb", static_cast<uint64_t>(got.colors.accent_rgb),
                         model_uint(colors, "accent_rgb"));
        report.expect_eq(at + ".muted_rgb", static_cast<uint64_t>(got.colors.muted_rgb),
                         model_uint(colors, "muted_rgb"));
        report.expect_eq(at + ".warning_rgb", static_cast<uint64_t>(got.colors.warning_rgb),
                         model_uint(colors, "warning_rgb"));
        report.expect_eq(at + ".track_rgb", static_cast<uint64_t>(got.colors.track_rgb),
                         model_uint(colors, "track_rgb"));
        report.expect_eq(at + ".accent2_rgb", static_cast<uint64_t>(got.colors.accent2_rgb),
                         model_uint(colors, "accent2_rgb"));
    }

    const JsonValue& views = model.at("views");
    report.expect_eq("view_count", static_cast<std::size_t>(layout.view_count), views.size());
    for (std::size_t v = 0; v < views.size() && v < layout.view_count; v++) {
        const JsonValue& view = views.at(v);
        const obduck::gauge_ui::View& got_view = layout.views[v];
        const std::string vat = "views[" + std::to_string(v) + "]";
        report.expect_eq(vat + ".name", std::string(got_view.name), view.at("name").as_string());
        const JsonValue& widgets = view.at("widgets");
        report.expect_eq(vat + ".widget_count", static_cast<std::size_t>(got_view.widget_count),
                         widgets.size());
        for (std::size_t w = 0; w < widgets.size() && w < got_view.widget_count; w++) {
            const JsonValue& widget = widgets.at(w);
            const obduck::gauge_ui::Widget& got = got_view.widgets[w];
            const std::string at = vat + ".widgets[" + std::to_string(w) + "]";
            report.expect_eq(at + ".kind", enum_name(KIND_NAMES, wire_kind(got.kind)),
                             model_enum(widget.at("kind")));
            report.expect_eq(at + ".style_index", static_cast<uint64_t>(got.style_index),
                             widget.at("style_index").as_uint64());
            const JsonValue& bounds = widget.at("bounds");
            report.expect_eq(at + ".x", static_cast<long>(got.x),
                             static_cast<long>(model_uint(bounds, "x")));
            report.expect_eq(at + ".y", static_cast<long>(got.y),
                             static_cast<long>(model_uint(bounds, "y")));
            report.expect_eq(at + ".width", static_cast<uint64_t>(got.width),
                             model_uint(bounds, "width"));
            report.expect_eq(at + ".height", static_cast<uint64_t>(got.height),
                             model_uint(bounds, "height"));
            report.expect_eq(at + ".channel_count", static_cast<uint64_t>(got.channel_count),
                             widget.at("channel_count").as_uint64());
            report.expect_eq(at + ".variant", static_cast<uint64_t>(got.variant),
                             widget.at("variant").as_uint64());
            report.expect_eq(at + ".flags", static_cast<uint64_t>(got.flags),
                             widget.at("flags").as_uint64());
            report.expect_eq(at + ".param", static_cast<uint64_t>(got.param),
                             widget.at("param").as_uint64());
            report.expect_eq(at + ".reference_point_count",
                             static_cast<uint64_t>(got.reference_point_count),
                             widget.at("reference_point_count").as_uint64());
        }
        const JsonValue& channels = view.at("channels");
        report.expect_eq(vat + ".channel_count", static_cast<std::size_t>(got_view.channel_count),
                         channels.size());
        for (std::size_t c = 0; c < channels.size() && c < got_view.channel_count; c++) {
            compare_channel(report, vat + ".channels[" + std::to_string(c) + "]",
                            got_view.channels[c], channels.at(c));
        }
        const JsonValue& points = view.at("reference_points");
        report.expect_eq(vat + ".reference_point_count",
                         static_cast<std::size_t>(got_view.reference_point_count), points.size());
        for (std::size_t p = 0; p < points.size() && p < got_view.reference_point_count; p++) {
            const std::string at = vat + ".reference_points[" + std::to_string(p) + "]";
            compare_float(report, at + ".x", got_view.reference_points[p].x,
                          points.at(p).at("x"));
            compare_float(report, at + ".y", got_view.reference_points[p].y,
                          points.at(p).at("y"));
        }
    }
}

void compare_indices(Report& report, const std::string& stage, const JsonValue& indices,
                     const BundleVerdict& verdict) {
    // The vectors list every index a rule concerns; one they do not list must be absent.
    const std::pair<const char*, uint8_t> named[] = {{"view", verdict.view_index},
                                                     {"widget", verdict.widget_index},
                                                     {"channel", verdict.channel_index},
                                                     {"style", verdict.style_index}};
    for (const auto& entry : named) {
        const unsigned want =
            indices.has(entry.first) ? static_cast<unsigned>(indices.at(entry.first).as_uint64())
                                     : static_cast<unsigned>(INDEX_NONE);
        report.expect_eq(stage + " " + entry.first + " index", static_cast<unsigned>(entry.second),
                         want);
    }
}

using Triple = std::tuple<unsigned, unsigned, unsigned>;

const obduck::gauge_ui::SignalDictionary& bound_dictionary() {
    static obduck::gauge_ui::SignalDictionary bound = fixture().dictionary;
    static const bool is_bound = bound.bind_to(bound.identity(), 1);
    if (!is_bound) {
        std::abort();
    }
    return bound;
}

// Which [view, widget, channel] triples resolve UNAVAILABLE against the fixture dictionary,
// bound as the Hub's beacon would bind it, by the interpreter's own rule.
std::set<Triple> unavailable_channels(const DisplayLayout& layout) {
    std::set<Triple> out;
    for (uint8_t v = 0; v < layout.view_count; v++) {
        const obduck::gauge_ui::View& view = layout.views[v];
        for (uint8_t w = 0; w < view.widget_count; w++) {
            for (uint8_t c = 0; c < view.widgets[w].channel_count; c++) {
                const obduck::gauge_ui::Channel* channel = view.channel(w, c);
                if (channel == nullptr ||
                    obduck::gauge_ui::resolve_channel(bound_dictionary(), view.widgets[w].kind,
                                                      *channel) == obduck::gauge_ui::SLOT_INVALID) {
                    out.insert(Triple(v, w, c));
                }
            }
        }
    }
    return out;
}

// The [view, widget, channel] triples the real interpreter's plan shows UNAVAILABLE.
std::set<Triple> interpreter_unavailable_channels(const DisplayLayout& layout) {
    std::set<Triple> out;
    std::unique_ptr<obduck::gauge_ui::LayoutInterpreter> interpreter(
        new obduck::gauge_ui::LayoutInterpreter());
    interpreter->set_dictionary(&bound_dictionary());
    if (!interpreter->set_layout(layout).ok()) {
        out.insert(Triple(999u, 999u, 999u));
        return out;
    }
    obduck::gauge_ui::SignalSnapshot snapshot;
    for (uint8_t view = 0; view < layout.view_count; view++) {
        interpreter->select_view(view);
        obduck::gauge_ui::RenderPlan plan;
        interpreter->evaluate(snapshot, 0, plan);
        for (uint8_t widget = 0; widget < plan.widget_count; widget++) {
            for (uint8_t c = 0; c < plan.widgets[widget].channel_count; c++) {
                const obduck::gauge_ui::ChannelRender* channel = plan.channel(widget, c);
                if (channel != nullptr &&
                    channel->state == obduck::gauge_ui::WidgetState::UNAVAILABLE) {
                    out.insert(Triple(view, widget, c));
                }
            }
        }
    }
    return out;
}

// What the plan shows for `want`, the channels that resolve UNAVAILABLE: those channels, and
// every channel of a gforce or xy widget that has one, since the two read as one (D-100).
std::set<Triple> shown_unavailable(const DisplayLayout& layout, const std::set<Triple>& want) {
    std::set<Triple> out = want;
    for (const Triple& triple : want) {
        const obduck::gauge_ui::Widget& widget =
            layout.views[std::get<0>(triple)].widgets[std::get<1>(triple)];
        if (widget.kind == obduck::gauge_ui::WidgetKind::GFORCE ||
            widget.kind == obduck::gauge_ui::WidgetKind::XY) {
            for (unsigned c = 0; c < widget.channel_count; c++) {
                out.insert(Triple(std::get<0>(triple), std::get<1>(triple), c));
            }
        }
    }
    return out;
}

std::set<Triple> expected_unavailable(const JsonValue& list) {
    std::set<Triple> out;
    for (std::size_t index = 0; index < list.size(); index++) {
        const JsonValue& entry = list.at(index);
        out.insert(Triple(static_cast<unsigned>(entry.at(std::size_t{0}).as_uint64()),
                          static_cast<unsigned>(entry.at(std::size_t{1}).as_uint64()),
                          static_cast<unsigned>(entry.at(std::size_t{2}).as_uint64())));
    }
    return out;
}

std::string triples_text(const std::set<Triple>& triples) {
    std::string out = "[";
    for (const Triple& triple : triples) {
        out += "[" + std::to_string(std::get<0>(triple)) + "," +
               std::to_string(std::get<1>(triple)) + "," + std::to_string(std::get<2>(triple)) +
               "]";
    }
    return out + "]";
}

std::string boot_outcome_name(uint32_t outcome) {
    switch (outcome) {
        case 1: return "NONE";
        case 2: return "ACTIVE";
        case 3: return "FELL_BACK";
        case 4: return "REFUSED";
        default: return "UNSPECIFIED";
    }
}

// Runs one case and returns its report. `want_model` asks for the decoded model's comparison.
Report run_case(const JsonValue& vector_case, bool want_model) {
    Report report(vector_case.at("name").as_string());
    const std::vector<uint8_t> bytes = hex_bytes(vector_case.at("hex").as_string());
    report.expect_eq("encoded_size", bytes.size(),
                     static_cast<std::size_t>(vector_case.at("encoded_size").as_uint64()));
    report.expect_eq("sha256_hex", sha_hex_of(bytes), vector_case.at("sha256_hex").as_string());

    const JsonValue& verdicts = vector_case.at("verdicts");
    const JsonValue& install = verdicts.at("install");
    const JsonValue& boot = verdicts.at("boot");
    const std::string device_name = vector_case.at("device").as_string();

    // --- decode, at the install stage ----------------------------------------------------
    GaugeRig decode_rig(device_name);
    std::unique_ptr<DecodedBundle> decoded(new DecodedBundle());
    std::unique_ptr<DisplayLayout> layout(new DisplayLayout());
    BundleExpectation expected;
    expected.stage = BundleStage::INSTALL;
    expected.device_id = decode_rig.device_id().data();
    expected.hardware = decode_rig.hardware().c_str();
    expected.manifest_format_version = FORMAT_VERSION;
    expected.panel_profile = decode_rig.panel();
    expected.dictionary = &fixture().dictionary;
    const BundleVerdict verdict = check_bundle(bytes.data(), bytes.size(), expected, *decoded,
                                               *layout);
    const bool install_accepted = install.at("accepted").as_boolean();
    if (install_accepted) {
        report.expect_eq("install rule", std::string(bundle_rule_name(verdict.rule)),
                         std::string("OK"));
        if (verdict.ok() && want_model) {
            compare_model(report, vector_case.at("model"), *decoded, *layout);
        }
    } else {
        report.expect_eq("install rule", std::string(bundle_rule_name(verdict.rule)),
                         install.at("rule").as_string());
        compare_indices(report, "install", install.at("indices"), verdict);
    }

    // --- install: a commit through the activator -----------------------------------------
    {
        GaugeRig rig(device_name);
        const obduck::usb_protocol::ObjectActivationResult result = rig.install(bytes);
        if (install_accepted) {
            report.expect("install activated", result.activated);
            report.expect_eq("install status", static_cast<unsigned>(result.status), 0u);
            report.expect_eq("active sha256 after install", sha_hex(rig.status().active.sha256),
                             vector_case.at("sha256_hex").as_string());
        } else {
            const JsonValue& commit = install.at("commit");
            report.expect("install refused", !result.activated && !result.already_active);
            report.expect_eq("commit status", static_cast<unsigned>(result.status),
                             static_cast<unsigned>(commit.at("status").as_uint64()));
            report.expect_eq("commit detail", result.detail_code,
                             static_cast<uint32_t>(commit.at("detail_code").as_uint64()));
            const std::string rule = install.at("rule").as_string();
            report.expect("human_detail '" + std::string(result.reason) + "' begins with " + rule,
                          std::strncmp(result.reason, rule.c_str(), rule.size()) == 0);
            report.expect("a refused commit writes no slot", !rig.status().active.present);
        }
    }

    // --- boot: the bytes in a display slot, then a restart -------------------------------
    {
        GaugeRig rig(device_name);
        rig.plant(0, bytes, 1);
        const bool shown = rig.reboot();
        const obduck::usb_protocol::ObjectStatus status = rig.status();
        if (boot.at("accepted").as_boolean()) {
            report.expect("boot chooses the slot", shown);
            report.expect_eq("boot outcome", boot_outcome_name(status.boot_outcome),
                             std::string("ACTIVE"));
            report.expect_eq("dictionary_current", status.dictionary_current,
                             boot.at("dictionary_current").as_boolean());
            report.expect("no built-in layout", !status.built_in_layout);
            if (shown) {
                const std::set<Triple> got = unavailable_channels(rig.layout());
                const std::set<Triple> want =
                    expected_unavailable(boot.at("unavailable_channels"));
                report.expect_eq("unavailable channels", triples_text(got), triples_text(want));
                // The interpreter's plan must agree, channel by channel.
                report.expect_eq("interpreter's unavailable channels",
                                 triples_text(interpreter_unavailable_channels(rig.layout())),
                                 triples_text(shown_unavailable(rig.layout(), want)));
            }
        } else {
            const BundleVerdict& boot_verdict = rig.store().record(0).verdict;
            const std::string rule = boot.at("rule").as_string();
            report.expect("boot refuses the slot", !shown);
            report.expect_eq("boot rule", std::string(bundle_rule_name(boot_verdict.rule)), rule);
            compare_indices(report, "boot", boot.at("indices"), boot_verdict);
            // Another device's bundle is not stored for this device (docs/17 § At boot).
            const std::string outcome = rule == "DEVICE_MISMATCH" ? "NONE" : "REFUSED";
            report.expect_eq("boot outcome", boot_outcome_name(status.boot_outcome), outcome);
            report.expect_eq("boot_detail", std::string(status.boot_detail.data(),
                                                        status.boot_detail.length()),
                             rule);
            report.expect("built-in layout shown", status.built_in_layout);
        }
    }
    return report;
}

std::size_t run_section(const char* section, bool want_model, std::string& failures) {
    const JsonValue& cases = fixture().root.at(section);
    std::size_t passed = 0;
    for (std::size_t index = 0; index < cases.size(); index++) {
        const Report report = run_case(cases.at(index), want_model);
        if (report.ok()) {
            passed++;
        } else {
            failures += "\n  " + report.text();
        }
    }
    std::printf("  class 17 %-12s %zu of %zu cases pass\n", section, passed, cases.size());
    return cases.size() - passed;
}

const JsonValue& named_case(const char* section, const char* name) {
    const JsonValue& cases = fixture().root.at(section);
    for (std::size_t index = 0; index < cases.size(); index++) {
        if (cases.at(index).at("name").as_string() == name) {
            return cases.at(index);
        }
    }
    std::abort();
}

}  // namespace

OBDUCK_TEST(the_fixture_dictionary_is_the_one_the_file_names) {
    const std::string sha = obduck::vectors::hex_from_bytes(fixture().dictionary.identity().data(),
                                                            fixture().dictionary.identity().size());
    OBDUCK_CHECK_EQ(sha, fixture().root.at("fixture").at("dictionary").at("sha256_hex").as_string());
}

OBDUCK_TEST(the_fixture_image_is_this_images_supported_values) {
    // The file's image supports every value display.proto lists, and so does this build.
    const JsonValue& image = fixture().root.at("fixture").at("image");
    OBDUCK_CHECK_EQ(image.at("gauge_styles").size(),
                    sizeof(SUPPORTED_GAUGE_STYLES) / sizeof(uint32_t));
    OBDUCK_CHECK_EQ(image.at("value_fonts").size(),
                    sizeof(SUPPORTED_VALUE_FONTS) / sizeof(uint32_t));
    OBDUCK_CHECK_EQ(image.at("display_units").size(),
                    sizeof(SUPPORTED_DISPLAY_UNITS) / sizeof(uint32_t));
    for (std::size_t index = 0; index < image.at("gauge_styles").size(); index++) {
        OBDUCK_CHECK_EQ(image.at("gauge_styles").at(index).as_string(),
                        enum_name(STYLE_NAMES, SUPPORTED_GAUGE_STYLES[index]));
    }
    for (std::size_t index = 0; index < image.at("value_fonts").size(); index++) {
        OBDUCK_CHECK_EQ(image.at("value_fonts").at(index).as_string(),
                        enum_name(FONT_NAMES, SUPPORTED_VALUE_FONTS[index]));
    }
    for (std::size_t index = 0; index < image.at("display_units").size(); index++) {
        OBDUCK_CHECK_EQ(image.at("display_units").at(index).as_string(),
                        enum_name(UNIT_NAMES, SUPPORTED_DISPLAY_UNITS[index]));
    }
}

OBDUCK_TEST(every_encode_case_decodes_to_its_model_and_installs_and_boots) {
    std::string failures;
    const std::size_t failed = run_section("encode", true, failures);
    if (failed != 0) {
        obduck::test::report_failure(__FILE__, __LINE__, failures);
    }
}

OBDUCK_TEST(every_decode_only_case_decodes_to_its_model_and_installs_and_boots) {
    std::string failures;
    const std::size_t failed = run_section("decode_only", true, failures);
    if (failed != 0) {
        obduck::test::report_failure(__FILE__, __LINE__, failures);
    }
}

OBDUCK_TEST(every_refused_case_names_its_rule_indices_and_commit_answer) {
    std::string failures;
    const std::size_t failed = run_section("refused", false, failures);
    if (failed != 0) {
        obduck::test::report_failure(__FILE__, __LINE__, failures);
    }
}

OBDUCK_TEST(every_dictionary_case_refuses_or_installs_and_degrades_at_boot) {
    std::string failures;
    const std::size_t failed = run_section("dictionary", false, failures);
    if (failed != 0) {
        obduck::test::report_failure(__FILE__, __LINE__, failures);
    }
}

OBDUCK_TEST(the_maximal_case_is_within_the_bound_nanopb_derives) {
    const JsonValue& maximal = named_case("encode", "maximal");
    OBDUCK_CHECK_EQ(maximal.at("max_encoded_bytes").as_uint64(),
                    static_cast<uint64_t>(obduck_display_DisplayBundleV2_size));
    OBDUCK_CHECK_EQ(fixture().root.at("fixture").at("max_encoded_bytes").as_uint64(),
                    static_cast<uint64_t>(obduck::usb_protocol::MAX_DISPLAY_BUNDLE_BYTES));
    OBDUCK_CHECK(maximal.at("encoded_size").as_uint64() <=
                 static_cast<uint64_t>(obduck_display_DisplayBundleV2_size));
}

OBDUCK_TEST(float_rounding_carries_the_exact_binary32_bits) {
    for (const char* name : {"float_rounding", "boost_in_bar"}) {
        const JsonValue& vector_case = named_case("encode", name);
        GaugeRig rig(vector_case.at("device").as_string());
        rig.plant(0, hex_bytes(vector_case.at("hex").as_string()), 1);
        OBDUCK_CHECK(rig.reboot());
        const obduck::gauge_ui::Channel& channel = rig.layout().views[0].channels[0];
        const JsonValue& bits = vector_case.at("float_bits");
        const std::pair<const char*, float> fields[] = {{"gain", channel.gain},
                                                        {"offset", channel.offset},
                                                        {"minimum", channel.minimum},
                                                        {"maximum", channel.maximum},
                                                        {"dirty_epsilon", channel.dirty_epsilon}};
        for (const auto& field : fields) {
            if (!bits.has(field.first)) {
                continue;
            }
            char text[9] = {};
            std::snprintf(text, sizeof(text), "%08x", float_bits(field.second));
            OBDUCK_CHECK_EQ(std::string(text), bits.at(field.first).as_string());
        }
    }
}

OBDUCK_TEST(fields_out_of_order_is_a_different_object_with_the_same_model) {
    // The hash covers the bytes as sent, never a canonical form: same model, other identity.
    const JsonValue& vector_case = named_case("decode_only", "fields_out_of_order");
    OBDUCK_CHECK(vector_case.at("sha256_hex").as_string() !=
                 vector_case.at("sha256_differs_from").as_string());
    GaugeRig rig;
    const std::vector<uint8_t> bytes = hex_bytes(vector_case.at("hex").as_string());
    OBDUCK_CHECK(rig.install(bytes).activated);
    OBDUCK_CHECK_EQ(sha_hex(rig.status().active.sha256), vector_case.at("sha256_hex").as_string());
}

OBDUCK_TEST(a_format_1_bundle_is_format_unsupported_at_install_and_at_boot) {
    // D-100: a Gauge decodes one format. A format 1 bundle meets only unknown and reserved
    // fields here, and stops at its format_version.
    const JsonValue& vector_case = named_case("refused", "format_1_bundle");
    OBDUCK_CHECK_EQ(vector_case.at("format_1_model").at("format_version").as_uint64(), 1u);
    GaugeRig rig;
    const std::vector<uint8_t> bytes = hex_bytes(vector_case.at("hex").as_string());
    MemoryStaging staging;
    staging.load(bytes);
    const obduck::usb_protocol::ObjectActivationResult result = rig.activator().activate(
        staging, bytes.size(), manifest_for(bytes, rig.device_id().data(), rig.hardware().c_str(), 1));
    OBDUCK_CHECK(!result.activated);
    OBDUCK_CHECK(result.status == obduck::usb_protocol::StatusCode::UNSUPPORTED);
    OBDUCK_CHECK_EQ(std::string(result.reason), std::string("FORMAT_UNSUPPORTED"));
}

// --- beyond the vectors: wide enums and NULs -------------------------------------------------
//
// docs/14 makes a value wider than 32 bits DECODE_FAILED and text printable ASCII. nanopb keeps
// a NUL inside a string, which the wire scan's lengths catch. It refuses a wide enum varint
// itself: every display.proto enum is generated UENUM, whose decoder refuses a varint wider
// than the field (D-091), so the wide-enum case below pins nanopb, and tools/tests/test_proto.py
// pins UENUM. Class 17 has no case for either, so these splice the `minimal` case by hand.

namespace {

std::vector<uint8_t> minimal_bytes() {
    return hex_bytes(named_case("encode", "minimal").at("hex").as_string());
}

std::vector<uint8_t> splice(std::vector<uint8_t> bytes, std::size_t offset, std::size_t remove,
                            const std::vector<uint8_t>& insert) {
    bytes.erase(bytes.begin() + static_cast<std::ptrdiff_t>(offset),
                bytes.begin() + static_cast<std::ptrdiff_t>(offset + remove));
    bytes.insert(bytes.begin() + static_cast<std::ptrdiff_t>(offset), insert.begin(), insert.end());
    return bytes;
}

BundleVerdict install_verdict(const std::vector<uint8_t>& bytes) {
    static GaugeRig rig;
    static DecodedBundle decoded;
    static DisplayLayout layout;
    BundleExpectation expected;
    expected.stage = BundleStage::INSTALL;
    expected.device_id = rig.device_id().data();
    expected.hardware = rig.hardware().c_str();
    expected.manifest_format_version = FORMAT_VERSION;
    expected.panel_profile = rig.panel();
    expected.dictionary = &fixture().dictionary;
    return check_bundle(bytes.data(), bytes.size(), expected, decoded, layout);
}

std::string rule_of(const std::vector<uint8_t>& bytes) {
    return bundle_rule_name(install_verdict(bytes).rule);
}

// The offsets of `minimal`'s fields, checked before they are used.
constexpr std::size_t PROFILE_VALUE = 43;       // 20 02
constexpr std::size_t HARDWARE_LENGTH = 21;     // 1a 14
constexpr std::size_t HARDWARE_END = 42;
constexpr std::size_t STYLE_LENGTH = 79;        // 42 24
constexpr std::size_t STYLE_VALUE = 113;        // 18 01, GAUGE_STYLE_ROUNDED_RING
constexpr std::size_t VIEW_NAME_BYTE = 122;     // "Main", its 'i'
constexpr std::size_t LABEL_BYTE = 149;         // "RPM", its 'P'
constexpr std::size_t SIGNAL_FIRST_BYTE = 153;  // "engine_rpm", its 'e'
constexpr std::size_t SIGNAL_BYTE = 159;        // "engine_rpm", its '_'
constexpr std::size_t UNIT_BYTE = 166;          // "rpm", its 'p'

}  // namespace

OBDUCK_TEST(the_spliced_offsets_are_minimals_fields) {
    const std::vector<uint8_t> bytes = minimal_bytes();
    OBDUCK_CHECK(install_verdict(bytes).ok());
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[PROFILE_VALUE - 1]), 0x20);
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[PROFILE_VALUE]), 0x02);
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[HARDWARE_LENGTH]), 0x14);
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[STYLE_LENGTH - 1]), 0x42);
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[STYLE_LENGTH]), 0x24);
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[STYLE_VALUE - 1]), 0x18);
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[STYLE_VALUE]), 0x01);
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[VIEW_NAME_BYTE]), static_cast<int>('i'));
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[LABEL_BYTE]), static_cast<int>('P'));
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[SIGNAL_FIRST_BYTE]), static_cast<int>('e'));
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[SIGNAL_BYTE]), static_cast<int>('_'));
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[UNIT_BYTE]), static_cast<int>('p'));
}

OBDUCK_TEST(an_enum_wider_than_32_bits_is_a_decode_failure_not_a_truncation) {
    // 2^32 + 2 would read back as CO5300, the device's own panel.
    const std::vector<uint8_t> profile =
        splice(minimal_bytes(), PROFILE_VALUE, 1, {0x82, 0x80, 0x80, 0x80, 0x10});
    OBDUCK_CHECK_EQ(rule_of(profile), std::string("DECODE_FAILED"));

    // protoc's encoding of -1, ten bytes, in a nested style.
    std::vector<uint8_t> style = splice(minimal_bytes(), STYLE_VALUE, 1,
                                        {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x01});
    style[STYLE_LENGTH] = static_cast<uint8_t>(0x24 + 9);
    OBDUCK_CHECK_EQ(rule_of(style), std::string("DECODE_FAILED"));

    // A uint32 wider than 32 bits is nanopb's own refusal.
    std::vector<uint8_t> view = minimal_bytes();
    const std::vector<uint8_t> wide = {0x38, 0x80, 0x80, 0x80, 0x80, 0x10};
    view.insert(view.end(), wide.begin(), wide.end());
    OBDUCK_CHECK_EQ(rule_of(view), std::string("DECODE_FAILED"));
}

OBDUCK_TEST(an_enum_of_two_to_the_31_or_more_is_read_unsigned_and_refused_as_unknown) {
    // 2^31 + 1 is no style this image has, and never style 1 or a negative number.
    std::vector<uint8_t> style =
        splice(minimal_bytes(), STYLE_VALUE, 1, {0x81, 0x80, 0x80, 0x80, 0x08});
    style[STYLE_LENGTH] = static_cast<uint8_t>(0x24 + 4);
    const BundleVerdict verdict = install_verdict(style);
    OBDUCK_CHECK_EQ(std::string(bundle_rule_name(verdict.rule)),
                    std::string("STYLE_UNSUPPORTED"));
    OBDUCK_CHECK_EQ(static_cast<unsigned>(verdict.style_index), 0u);
}

OBDUCK_TEST(a_nul_inside_a_string_is_not_printable_text) {
    std::vector<uint8_t> bytes = minimal_bytes();
    bytes[LABEL_BYTE] = 0;
    OBDUCK_CHECK_EQ(rule_of(bytes), std::string("LABEL_INVALID"));

    bytes = minimal_bytes();
    bytes[SIGNAL_BYTE] = 0;
    OBDUCK_CHECK_EQ(rule_of(bytes), std::string("SIGNAL_NAME_INVALID"));

    // The C string is empty, the wire's is not: the grammar refuses it, not the requirement.
    bytes = minimal_bytes();
    bytes[SIGNAL_FIRST_BYTE] = 0;
    OBDUCK_CHECK_EQ(rule_of(bytes), std::string("SIGNAL_NAME_INVALID"));

    bytes = minimal_bytes();
    bytes[UNIT_BYTE] = 0;
    OBDUCK_CHECK_EQ(rule_of(bytes), std::string("SOURCE_UNIT_INVALID"));

    bytes = minimal_bytes();
    bytes[VIEW_NAME_BYTE] = 0;
    OBDUCK_CHECK_EQ(rule_of(bytes), std::string("VIEW_NAME_INVALID"));

    // "waveshare-amoled-143\0x" would compare equal to the board's string as a C string.
    bytes = splice(minimal_bytes(), HARDWARE_END, 0, {0x00, 0x78});
    bytes[HARDWARE_LENGTH] = 0x16;
    OBDUCK_CHECK_EQ(rule_of(bytes), std::string("HARDWARE_MISMATCH"));
}

OBDUCK_TEST(a_refused_commit_names_the_channel_in_human_detail) {
    const JsonValue& vector_case = named_case("dictionary", "source_unit_differs_on_channel_1");
    GaugeRig rig;
    const obduck::usb_protocol::ObjectActivationResult result =
        rig.install(hex_bytes(vector_case.at("hex").as_string()));
    OBDUCK_CHECK_EQ(std::string(result.reason),
                    std::string("SOURCE_UNIT_MISMATCH view 1 widget 1 channel 1"));
}
