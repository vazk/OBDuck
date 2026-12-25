// Vector class 14, schema/testvectors/display_bundle_v1.json, run by the Gauge firmware's
// decoder, validator, activator and boot selection (docs/14-wire-format.md § Test vectors).
//
// Every case is judged three ways:
//
//   decode     check_bundle() at the install stage gives the case's rule and indices, and an
//              accepted case decodes to exactly its model - identity fields from the nanopb
//              struct, everything else from the DisplayLayout the Gauge renders.
//   install    a Gauge built as product_stack builds one commits the bytes: the activator's
//              status, detail and human_detail, or activation and a persisted slot.
//   boot       the same bytes in a display slot, then a restart: the boot rule and indices, or
//              the layout chosen, dictionary_current, and which widgets the real interpreter
//              shows UNAVAILABLE against the fixture dictionary.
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
#include <utility>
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

std::string kind_name(WidgetKind kind) {
    switch (kind) {
        case WidgetKind::DIAL: return "WIDGET_KIND_DIAL";
        case WidgetKind::NUMBER: return "WIDGET_KIND_NUMBER";
        case WidgetKind::BAR: return "WIDGET_KIND_BAR";
        case WidgetKind::LAMP: return "WIDGET_KIND_LAMP";
    }
    return "?";
}

std::string profile_name(uint32_t number) {
    switch (number) {
        case 1: return "DISPLAY_PROFILE_WAVESHARE_143_SH8601";
        case 2: return "DISPLAY_PROFILE_WAVESHARE_143_CO5300";
        case 3: return "DISPLAY_PROFILE_WAVESHARE_164_CO5300_V1";
        case 4: return "DISPLAY_PROFILE_WAVESHARE_164_CO5300_V2";
        default: return std::to_string(number);
    }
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

void compare_model(Report& report, const JsonValue& model, const DecodedBundle& decoded,
                   const DisplayLayout& layout) {
    const obduck_display_DisplayBundle& message = decoded.message;
    report.expect_eq("format_version", message.format_version,
                     static_cast<uint32_t>(model.at("format_version").as_uint64()));
    report.expect_eq("target_device_id",
                     obduck::vectors::hex_from_bytes(message.target_device_id.bytes,
                                                     message.target_device_id.size),
                     model.at("target_device_id_hex").as_string());
    report.expect_eq("target_hardware", std::string(message.target_hardware),
                     model.at("target_hardware").as_string());
    report.expect_eq("display_profile", profile_name(number_of(message.display_profile)),
                     model.at("display_profile").as_string());
    report.expect_eq("dictionary_sha256",
                     obduck::vectors::hex_from_bytes(message.dictionary_sha256.bytes,
                                                     message.dictionary_sha256.size),
                     model.at("dictionary_sha256_hex").as_string());
    // docs/14's explicit table, written out here rather than asked of the code under test.
    const std::string profile = model.at("display_profile").as_string();
    int model_id = -1;
    if (profile == "DISPLAY_PROFILE_WAVESHARE_143_SH8601") model_id = 0;
    if (profile == "DISPLAY_PROFILE_WAVESHARE_143_CO5300") model_id = 1;
    if (profile == "DISPLAY_PROFILE_WAVESHARE_164_CO5300_V1") model_id = 2;
    if (profile == "DISPLAY_PROFILE_WAVESHARE_164_CO5300_V2") model_id = 3;
    report.expect_eq("model display_profile", static_cast<int>(layout.display_profile), model_id);
    report.expect_eq("follow_group", layout.follow_group, model.at("follow_group").as_boolean());
    report.expect_eq("default_view_index", static_cast<unsigned>(layout.default_view_index),
                     static_cast<unsigned>(model.at("default_view_index").as_uint64()));

    const JsonValue& styles = model.at("styles");
    report.expect_eq("style_count", static_cast<std::size_t>(layout.style_count), styles.size());
    for (std::size_t index = 0; index < styles.size() && index < layout.style_count; index++) {
        const JsonValue& style = styles.at(index);
        const std::string at = "styles[" + std::to_string(index) + "]";
        report.expect_eq(at + ".kind", kind_name(layout.styles[index].kind),
                         style.at("kind").as_string());
        const JsonValue& colors = style.at("colors");
        const obduck::gauge_ui::GaugeColors& got = layout.styles[index].colors;
        // An absent colour is 0 in proto3, never the model's C++ default.
        auto color = [&colors](const char* key) {
            return colors.has(key) ? static_cast<uint32_t>(colors.at(key).as_uint64()) : 0u;
        };
        report.expect_eq(at + ".background_rgb", got.background_rgb, color("background_rgb"));
        report.expect_eq(at + ".foreground_rgb", got.foreground_rgb, color("foreground_rgb"));
        report.expect_eq(at + ".accent_rgb", got.accent_rgb, color("accent_rgb"));
        report.expect_eq(at + ".muted_rgb", got.muted_rgb, color("muted_rgb"));
        report.expect_eq(at + ".warning_rgb", got.warning_rgb, color("warning_rgb"));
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
            report.expect_eq(at + ".kind", kind_name(got.kind), widget.at("kind").as_string());
            report.expect_eq(at + ".style_index", static_cast<unsigned>(got.style_index),
                             static_cast<unsigned>(widget.at("style_index").as_uint64()));
            report.expect_eq(at + ".label", std::string(got.label), widget.at("label").as_string());
            const JsonValue& signal = widget.at("signal");
            report.expect_eq(at + ".signal_name", std::string(got.signal_name),
                             signal.at("signal_name").as_string());
            report.expect_eq(at + ".expected_unit", std::string(got.expect_unit),
                             signal.at("expected_unit").as_string());
            const JsonValue& scale = widget.at("scale");
            report.expect_eq(at + ".minimum bits", float_bits(got.range_min),
                             float_bits(model_float(scale.at("minimum"))));
            report.expect_eq(at + ".maximum bits", float_bits(got.range_max),
                             float_bits(model_float(scale.at("maximum"))));
            report.expect_eq(at + ".decimals", static_cast<unsigned>(got.decimals),
                             static_cast<unsigned>(scale.at("decimals").as_uint64()));
            report.expect_eq(at + ".dirty_epsilon bits", float_bits(got.dirty_epsilon),
                             float_bits(model_float(scale.at("dirty_epsilon"))));
            const JsonValue& bounds = widget.at("bounds");
            report.expect_eq(at + ".x", static_cast<long>(got.x),
                             static_cast<long>(bounds.at("x").as_uint64()));
            report.expect_eq(at + ".y", static_cast<long>(got.y),
                             static_cast<long>(bounds.at("y").as_uint64()));
            report.expect_eq(at + ".width", static_cast<unsigned long>(got.width),
                             static_cast<unsigned long>(bounds.at("width").as_uint64()));
            report.expect_eq(at + ".height", static_cast<unsigned long>(got.height),
                             static_cast<unsigned long>(bounds.at("height").as_uint64()));
        }
    }
}

void compare_indices(Report& report, const std::string& stage, const JsonValue& indices,
                     const BundleVerdict& verdict) {
    // An index the case does not list is not compared.
    if (indices.has("view")) {
        report.expect_eq(stage + " view index", static_cast<unsigned>(verdict.view_index),
                         static_cast<unsigned>(indices.at("view").as_uint64()));
    }
    if (indices.has("widget")) {
        report.expect_eq(stage + " widget index", static_cast<unsigned>(verdict.widget_index),
                         static_cast<unsigned>(indices.at("widget").as_uint64()));
    }
    if (indices.has("style")) {
        report.expect_eq(stage + " style index", static_cast<unsigned>(verdict.style_index),
                         static_cast<unsigned>(indices.at("style").as_uint64()));
    }
}

// Which [view, widget] pairs the real interpreter shows UNAVAILABLE, against the fixture
// dictionary bound as the Hub's beacon would bind it.
std::set<std::pair<unsigned, unsigned>> unavailable_widgets(const DisplayLayout& layout) {
    static obduck::gauge_ui::SignalDictionary bound = fixture().dictionary;
    static const bool is_bound = bound.bind_to(bound.identity(), 1);
    std::set<std::pair<unsigned, unsigned>> out;
    if (!is_bound) {
        return out;
    }
    std::unique_ptr<obduck::gauge_ui::LayoutInterpreter> interpreter(
        new obduck::gauge_ui::LayoutInterpreter());
    interpreter->set_dictionary(&bound);
    if (!interpreter->set_layout(layout).ok()) {
        out.insert({999u, 999u});
        return out;
    }
    obduck::gauge_ui::SignalSnapshot snapshot;
    for (uint8_t view = 0; view < layout.view_count; view++) {
        interpreter->select_view(view);
        obduck::gauge_ui::RenderPlan plan;
        interpreter->evaluate(snapshot, 0, plan);
        for (uint8_t widget = 0; widget < plan.widget_count; widget++) {
            if (plan.widgets[widget].state == obduck::gauge_ui::WidgetState::UNAVAILABLE) {
                out.insert({view, widget});
            }
        }
    }
    return out;
}

std::set<std::pair<unsigned, unsigned>> expected_unavailable(const JsonValue& list) {
    std::set<std::pair<unsigned, unsigned>> out;
    for (std::size_t index = 0; index < list.size(); index++) {
        out.insert({static_cast<unsigned>(list.at(index).at(std::size_t{0}).as_uint64()),
                    static_cast<unsigned>(list.at(index).at(std::size_t{1}).as_uint64())});
    }
    return out;
}

std::string pairs_text(const std::set<std::pair<unsigned, unsigned>>& pairs) {
    std::string out = "[";
    for (const auto& pair : pairs) {
        out += "[" + std::to_string(pair.first) + "," + std::to_string(pair.second) + "]";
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
                const auto got = unavailable_widgets(rig.layout());
                const auto want = expected_unavailable(boot.at("unavailable_widgets"));
                report.expect_eq("unavailable widgets", pairs_text(got), pairs_text(want));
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
    std::printf("  class 14 %-12s %zu of %zu cases pass\n", section, passed, cases.size());
    return cases.size() - passed;
}

}  // namespace

OBDUCK_TEST(the_fixture_dictionary_is_the_one_the_file_names) {
    const std::string sha = obduck::vectors::hex_from_bytes(fixture().dictionary.identity().data(),
                                                            fixture().dictionary.identity().size());
    OBDUCK_CHECK_EQ(sha, fixture().root.at("fixture").at("dictionary").at("sha256_hex").as_string());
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
    const JsonValue& cases = fixture().root.at("encode");
    bool found = false;
    for (std::size_t index = 0; index < cases.size(); index++) {
        const JsonValue& vector_case = cases.at(index);
        if (vector_case.at("name").as_string() != "maximal") {
            continue;
        }
        found = true;
        OBDUCK_CHECK_EQ(vector_case.at("max_encoded_bytes").as_uint64(),
                        static_cast<uint64_t>(obduck_display_DisplayBundle_size));
        OBDUCK_CHECK(vector_case.at("encoded_size").as_uint64() <=
                     static_cast<uint64_t>(obduck_display_DisplayBundle_size));
    }
    OBDUCK_CHECK(found);
}

OBDUCK_TEST(float_rounding_carries_the_exact_binary32_bits) {
    const JsonValue& cases = fixture().root.at("encode");
    for (std::size_t index = 0; index < cases.size(); index++) {
        const JsonValue& vector_case = cases.at(index);
        if (vector_case.at("name").as_string() != "float_rounding") {
            continue;
        }
        GaugeRig rig(vector_case.at("device").as_string());
        rig.plant(0, hex_bytes(vector_case.at("hex").as_string()), 1);
        OBDUCK_CHECK(rig.reboot());
        const obduck::gauge_ui::Widget& widget = rig.layout().views[0].widgets[0];
        const JsonValue& bits = vector_case.at("float_bits");
        char text[9] = {};
        std::snprintf(text, sizeof(text), "%08x", float_bits(widget.range_min));
        OBDUCK_CHECK_EQ(std::string(text), bits.at("minimum").as_string());
        std::snprintf(text, sizeof(text), "%08x", float_bits(widget.range_max));
        OBDUCK_CHECK_EQ(std::string(text), bits.at("maximum").as_string());
        std::snprintf(text, sizeof(text), "%08x", float_bits(widget.dirty_epsilon));
        OBDUCK_CHECK_EQ(std::string(text), bits.at("dirty_epsilon").as_string());
        return;
    }
    OBDUCK_CHECK(false);
}

OBDUCK_TEST(fields_out_of_order_is_a_different_object_with_the_same_model) {
    // The hash covers the bytes as sent, never a canonical form: same model, other identity.
    const JsonValue& cases = fixture().root.at("decode_only");
    for (std::size_t index = 0; index < cases.size(); index++) {
        const JsonValue& vector_case = cases.at(index);
        if (vector_case.at("name").as_string() != "fields_out_of_order") {
            continue;
        }
        OBDUCK_CHECK(vector_case.at("sha256_hex").as_string() !=
                     vector_case.at("sha256_differs_from").as_string());
        GaugeRig rig;
        const std::vector<uint8_t> bytes = hex_bytes(vector_case.at("hex").as_string());
        OBDUCK_CHECK(rig.install(bytes).activated);
        OBDUCK_CHECK_EQ(sha_hex(rig.status().active.sha256),
                        vector_case.at("sha256_hex").as_string());
        return;
    }
    OBDUCK_CHECK(false);
}

// --- beyond the vectors: wide enums and NULs -------------------------------------------------
//
// docs/14 makes a value wider than 32 bits DECODE_FAILED and text printable ASCII. nanopb keeps
// a NUL inside a string, which the wire scan catches. It refuses a wide enum varint itself: every
// display.proto enum is generated UENUM, whose decoder refuses a varint wider than the field
// (D-091), so the wide-enum case below pins nanopb, and tools/tests/test_proto.py pins UENUM.
// Class 14 has no case for either, so these splice the `minimal` case by hand.

namespace {

std::vector<uint8_t> minimal_bytes() {
    const JsonValue& cases = fixture().root.at("encode");
    for (std::size_t index = 0; index < cases.size(); index++) {
        if (cases.at(index).at("name").as_string() == "minimal") {
            return hex_bytes(cases.at(index).at("hex").as_string());
        }
    }
    std::abort();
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
constexpr std::size_t STYLE_LENGTH = 79;        // 42 18
constexpr std::size_t STYLE_KIND_VALUE = 81;    // 08 02
constexpr std::size_t VIEW_NAME_BYTE = 110;     // "Main", its 'i'
constexpr std::size_t LABEL_BYTE = 119;         // "RPM", its 'P'
constexpr std::size_t SIGNAL_BYTE = 131;        // "engine_rpm", its '_'
constexpr std::size_t UNIT_BYTE = 138;          // "rpm", its 'p'

}  // namespace

OBDUCK_TEST(the_spliced_offsets_are_minimals_fields) {
    const std::vector<uint8_t> bytes = minimal_bytes();
    OBDUCK_CHECK(install_verdict(bytes).ok());
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[PROFILE_VALUE - 1]), 0x20);
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[PROFILE_VALUE]), 0x02);
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[HARDWARE_LENGTH]), 0x14);
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[STYLE_LENGTH]), 0x18);
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[STYLE_KIND_VALUE - 1]), 0x08);
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[VIEW_NAME_BYTE]), static_cast<int>('i'));
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[LABEL_BYTE]), static_cast<int>('P'));
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[SIGNAL_BYTE]), static_cast<int>('_'));
    OBDUCK_CHECK_EQ(static_cast<int>(bytes[UNIT_BYTE]), static_cast<int>('p'));
}

OBDUCK_TEST(an_enum_wider_than_32_bits_is_a_decode_failure_not_a_truncation) {
    // 2^32 + 2 would read back as CO5300, the device's own panel.
    const std::vector<uint8_t> profile =
        splice(minimal_bytes(), PROFILE_VALUE, 1, {0x82, 0x80, 0x80, 0x80, 0x10});
    OBDUCK_CHECK_EQ(rule_of(profile), std::string("DECODE_FAILED"));

    // protoc's encoding of -1, ten bytes, in a nested style.
    std::vector<uint8_t> style = splice(minimal_bytes(), STYLE_KIND_VALUE, 1,
                                        {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x01});
    style[STYLE_LENGTH] = static_cast<uint8_t>(0x18 + 9);
    OBDUCK_CHECK_EQ(rule_of(style), std::string("DECODE_FAILED"));

    // A uint32 wider than 32 bits is nanopb's own refusal.
    std::vector<uint8_t> view = minimal_bytes();
    const std::vector<uint8_t> wide = {0x38, 0x80, 0x80, 0x80, 0x80, 0x10};
    view.insert(view.end(), wide.begin(), wide.end());
    OBDUCK_CHECK_EQ(rule_of(view), std::string("DECODE_FAILED"));
}

OBDUCK_TEST(an_enum_of_two_to_the_31_or_more_is_read_unsigned_and_refused_as_unknown) {
    std::vector<uint8_t> style =
        splice(minimal_bytes(), STYLE_KIND_VALUE, 1, {0x82, 0x80, 0x80, 0x80, 0x08});
    style[STYLE_LENGTH] = static_cast<uint8_t>(0x18 + 4);
    const BundleVerdict verdict = install_verdict(style);
    OBDUCK_CHECK_EQ(std::string(bundle_rule_name(verdict.rule)),
                    std::string("STYLE_KIND_INVALID"));
    OBDUCK_CHECK_EQ(static_cast<unsigned>(verdict.style_index), 0u);
}

OBDUCK_TEST(a_nul_inside_a_string_is_not_printable_text) {
    std::vector<uint8_t> bytes = minimal_bytes();
    bytes[LABEL_BYTE] = 0;
    OBDUCK_CHECK_EQ(rule_of(bytes), std::string("LABEL_INVALID"));

    bytes = minimal_bytes();
    bytes[SIGNAL_BYTE] = 0;
    OBDUCK_CHECK_EQ(rule_of(bytes), std::string("SIGNAL_NAME_INVALID"));

    bytes = minimal_bytes();
    bytes[UNIT_BYTE] = 0;
    OBDUCK_CHECK_EQ(rule_of(bytes), std::string("EXPECTED_UNIT_INVALID"));

    bytes = minimal_bytes();
    bytes[VIEW_NAME_BYTE] = 0;
    OBDUCK_CHECK_EQ(rule_of(bytes), std::string("VIEW_NAME_INVALID"));

    // "waveshare-amoled-143\0x" would compare equal to the board's string as a C string.
    bytes = splice(minimal_bytes(), HARDWARE_END, 0, {0x00, 0x78});
    bytes[HARDWARE_LENGTH] = 0x16;
    OBDUCK_CHECK_EQ(rule_of(bytes), std::string("HARDWARE_MISMATCH"));
}
