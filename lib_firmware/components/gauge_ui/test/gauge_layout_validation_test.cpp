#include "gauge_test_support.hpp"

#include "obduck/gauge_ui/interpreter.hpp"
#include "obduck/gauge_ui/layout.hpp"
#include "obduck/vectors/vector_file.hpp"
#include "obduck_test.hpp"

#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <limits>

using namespace obduck::gauge_ui;

namespace {

void copy_text(char* destination, std::size_t capacity, const char* text) {
    const std::size_t length = std::strlen(text);
    OBDUCK_CHECK(length + 1 <= capacity);
    std::memcpy(destination, text, length + 1);
}

GaugeStyle style(WidgetKind kind) {
    GaugeStyle result;
    result.kind = kind;
    return result;
}

Widget widget(const char* signal_name, WidgetKind kind, uint8_t style_index, int16_t x,
              int16_t y, uint16_t width, uint16_t height) {
    Widget result = make_widget(signal_name, kind, 0.0f, 100.0f);
    result.style_index = style_index;
    result.x = x;
    result.y = y;
    result.width = width;
    result.height = height;
    return result;
}

View named_view(const char* name) {
    View view;
    copy_text(view.name, sizeof(view.name), name);
    return view;
}

DisplayLayout four_kind_layout(DisplayProfileId profile) {
    DisplayLayout layout;
    layout.display_profile = profile;
    layout.add_style(style(WidgetKind::DIAL));
    layout.add_style(style(WidgetKind::NUMBER));
    layout.add_style(style(WidgetKind::BAR));
    layout.add_style(style(WidgetKind::LAMP));

    View view = named_view("Primary");
    view.add(widget("engine_rpm", WidgetKind::DIAL, 0, 0, 0, 100, 100));
    view.add(widget("coolant_c", WidgetKind::NUMBER, 1, 100, 0, 100, 100));
    view.add(widget("throttle_pct", WidgetKind::BAR, 2, 0, 100, 200, 50));
    view.add(widget("mil_on", WidgetKind::LAMP, 3, 0, 150, 80, 80));
    layout.add_view(view);
    return layout;
}

WidgetKind widget_kind_from_text(const std::string& text) {
    if (text == "dial") return WidgetKind::DIAL;
    if (text == "number") return WidgetKind::NUMBER;
    if (text == "bar") return WidgetKind::BAR;
    if (text == "lamp") return WidgetKind::LAMP;
    std::abort();
}

DisplayLayout layout_from_golden(const obduck::vectors::JsonValue& root) {
    DisplayLayout layout;
    layout.display_profile = DisplayProfileId::WAVESHARE_143_SH8601;
    layout.follow_group = root.at("follow_group").as_boolean();
    layout.default_view_index = static_cast<uint8_t>(root.at("default_view_index").as_uint64());

    const obduck::vectors::JsonValue& styles = root.at("styles");
    for (std::size_t index = 0; index < styles.size(); index++) {
        const obduck::vectors::JsonValue& source = styles.at(index);
        const obduck::vectors::JsonValue& colors = source.at("colors");
        GaugeStyle target;
        target.kind = widget_kind_from_text(source.at("kind").as_string());
        target.colors.background_rgb = static_cast<uint32_t>(colors.at("background_rgb").as_uint64());
        target.colors.foreground_rgb = static_cast<uint32_t>(colors.at("foreground_rgb").as_uint64());
        target.colors.accent_rgb = static_cast<uint32_t>(colors.at("accent_rgb").as_uint64());
        target.colors.muted_rgb = static_cast<uint32_t>(colors.at("muted_rgb").as_uint64());
        target.colors.warning_rgb = static_cast<uint32_t>(colors.at("warning_rgb").as_uint64());
        if (!layout.add_style(target)) std::abort();
    }

    const obduck::vectors::JsonValue& views = root.at("views");
    for (std::size_t view_index = 0; view_index < views.size(); view_index++) {
        const obduck::vectors::JsonValue& source_view = views.at(view_index);
        View target_view;
        copy_text(target_view.name, sizeof(target_view.name), source_view.at("name").as_string().c_str());
        const obduck::vectors::JsonValue& widgets = source_view.at("widgets");
        for (std::size_t widget_index = 0; widget_index < widgets.size(); widget_index++) {
            const obduck::vectors::JsonValue& source = widgets.at(widget_index);
            const obduck::vectors::JsonValue& signal = source.at("signal");
            const obduck::vectors::JsonValue& scale = source.at("scale");
            const obduck::vectors::JsonValue& bounds = source.at("bounds");
            Widget target;
            target.kind = widget_kind_from_text(source.at("kind").as_string());
            target.style_index = static_cast<uint8_t>(source.at("style_index").as_uint64());
            copy_text(target.label, sizeof(target.label), source.at("label").as_string().c_str());
            copy_text(target.signal_name, sizeof(target.signal_name),
                      signal.at("signal_name").as_string().c_str());
            copy_text(target.expect_unit, sizeof(target.expect_unit),
                      signal.at("expected_unit").as_string().c_str());
            target.range_min = static_cast<float>(scale.at("minimum").as_number());
            target.range_max = static_cast<float>(scale.at("maximum").as_number());
            target.decimals = static_cast<uint8_t>(scale.at("decimals").as_uint64());
            target.dirty_epsilon = static_cast<float>(scale.at("dirty_epsilon").as_number());
            target.x = static_cast<int16_t>(bounds.at("x").as_number());
            target.y = static_cast<int16_t>(bounds.at("y").as_number());
            target.width = static_cast<uint16_t>(bounds.at("width").as_uint64());
            target.height = static_cast<uint16_t>(bounds.at("height").as_uint64());
            if (!target_view.add(target)) std::abort();
        }
        if (!layout.add_view(target_view)) std::abort();
    }
    return layout;
}

}  // namespace

OBDUCK_TEST(the_bounded_layout_accepts_every_widget_kind_on_both_panel_geometries) {
    DisplayLayout round = four_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    OBDUCK_CHECK(validate_layout(round).ok());

    DisplayLayout portrait = four_kind_layout(DisplayProfileId::WAVESHARE_164_CO5300_V2);
    OBDUCK_CHECK(validate_layout(portrait).ok());
}

OBDUCK_TEST(layout_validation_rejects_style_references_and_kind_mismatches) {
    DisplayLayout layout = four_kind_layout(DisplayProfileId::WAVESHARE_143_CO5300);
    layout.views[0].widgets[1].style_index = 12;
    LayoutValidationResult result = validate_layout(layout);
    OBDUCK_CHECK(result.error == LayoutValidationError::STYLE_REFERENCE_OUT_OF_RANGE);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(result.view_index), 0u);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(result.widget_index), 1u);

    layout.views[0].widgets[1].style_index = 0;
    result = validate_layout(layout);
    OBDUCK_CHECK(result.error == LayoutValidationError::STYLE_KIND_MISMATCH);
}

OBDUCK_TEST(layout_validation_rejects_bad_bounds_scales_strings_and_counts) {
    DisplayLayout layout = four_kind_layout(DisplayProfileId::WAVESHARE_164_CO5300_V1);
    layout.views[0].widgets[0].x = 279;
    layout.views[0].widgets[0].width = 2;
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::BOUNDS_OUTSIDE_PANEL);

    layout = four_kind_layout(DisplayProfileId::WAVESHARE_164_CO5300_V1);
    layout.views[0].widgets[0].range_max = std::numeric_limits<float>::infinity();
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::SCALE_INVALID);

    layout = four_kind_layout(DisplayProfileId::WAVESHARE_164_CO5300_V1);
    std::memset(layout.views[0].widgets[0].signal_name, 'x', MAX_SIGNAL_NAME_BYTES);
    OBDUCK_CHECK(validate_layout(layout).error ==
                 LayoutValidationError::SIGNAL_NAME_NOT_TERMINATED);

    layout = four_kind_layout(DisplayProfileId::WAVESHARE_164_CO5300_V1);
    layout.views[0].widget_count = static_cast<uint8_t>(MAX_WIDGETS_PER_VIEW + 1);
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::WIDGET_LIMIT_EXCEEDED);
}

OBDUCK_TEST(dictionary_activation_checks_signal_type_unit_and_availability) {
    SignalDictionary dictionary;
    obduck::gauge_ui_test::load_and_bind(
        dictionary, obduck::gauge_ui_test::committed_canonical_text());

    DisplayLayout layout = four_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    OBDUCK_CHECK(validate_layout(layout, &dictionary).ok());

    copy_text(layout.views[0].widgets[0].expect_unit,
              sizeof(layout.views[0].widgets[0].expect_unit), "kPa");
    OBDUCK_CHECK(validate_layout(layout, &dictionary).error ==
                 LayoutValidationError::EXPECTED_UNIT_MISMATCH);

    layout = four_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    copy_text(layout.views[0].widgets[3].signal_name,
              sizeof(layout.views[0].widgets[3].signal_name), "engine_rpm");
    OBDUCK_CHECK(validate_layout(layout, &dictionary).error ==
                 LayoutValidationError::SIGNAL_TYPE_MISMATCH);
    LayoutInterpreter interpreter;
    OBDUCK_CHECK(interpreter.set_layout(layout).ok());
    interpreter.set_dictionary(&dictionary);
    OBDUCK_CHECK_EQ(interpreter.resolved_widget_count(), static_cast<std::size_t>(3));

    layout = four_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    copy_text(layout.views[0].widgets[0].signal_name,
              sizeof(layout.views[0].widgets[0].signal_name), "future_signal");
    OBDUCK_CHECK(validate_layout(layout).ok());
    OBDUCK_CHECK(validate_layout(layout, &dictionary).ok());
    OBDUCK_CHECK(interpreter.set_layout(layout).ok());
    interpreter.set_dictionary(&dictionary);
    OBDUCK_CHECK_EQ(interpreter.resolved_widget_count(), static_cast<std::size_t>(3));
}

OBDUCK_TEST(the_interpreter_selects_the_default_view_and_wraps_local_navigation) {
    DisplayLayout layout = four_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    View secondary = named_view("Secondary");
    secondary.add(widget("map_kpa", WidgetKind::NUMBER, 1, 0, 0, 200, 100));
    OBDUCK_CHECK(layout.add_view(secondary));
    layout.default_view_index = 1;
    layout.follow_group = true;

    LayoutInterpreter interpreter;
    OBDUCK_CHECK(interpreter.set_layout(layout).ok());
    OBDUCK_CHECK_EQ(static_cast<unsigned>(interpreter.current_view_index()), 1u);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(interpreter.view_count()), 2u);
    OBDUCK_CHECK(interpreter.follows_group());
    OBDUCK_CHECK_EQ(std::string(interpreter.current_view().name), std::string("Secondary"));
    OBDUCK_CHECK(interpreter.next_view());
    OBDUCK_CHECK_EQ(static_cast<unsigned>(interpreter.current_view_index()), 0u);
    OBDUCK_CHECK(interpreter.previous_view());
    OBDUCK_CHECK_EQ(static_cast<unsigned>(interpreter.current_view_index()), 1u);
    OBDUCK_CHECK(interpreter.style_for_widget(0) != nullptr);
    OBDUCK_CHECK(interpreter.style_for_widget(0)->kind == WidgetKind::NUMBER);

    DisplayLayout invalid = layout;
    invalid.default_view_index = 2;
    OBDUCK_CHECK(interpreter.set_layout(invalid).error ==
                 LayoutValidationError::DEFAULT_VIEW_OUT_OF_RANGE);
    OBDUCK_CHECK_EQ(std::string(interpreter.current_view().name), std::string("Secondary"));
}

OBDUCK_TEST(layout_builders_refuse_records_past_the_static_limits) {
    DisplayLayout layout;
    for (std::size_t index = 0; index < MAX_STYLES_PER_LAYOUT; index++) {
        OBDUCK_CHECK(layout.add_style(style(WidgetKind::NUMBER)));
    }
    OBDUCK_CHECK(!layout.add_style(style(WidgetKind::NUMBER)));

    View view = named_view("View");
    for (std::size_t index = 0; index < MAX_VIEWS_PER_LAYOUT; index++) {
        OBDUCK_CHECK(layout.add_view(view));
    }
    OBDUCK_CHECK(!layout.add_view(view));
}

OBDUCK_TEST(legacy_set_view_refuses_an_oversized_public_widget_count_atomically) {
    View active = named_view("Active");
    active.add(widget("engine_rpm", WidgetKind::NUMBER, 0, 0, 0, 10, 10));

    LayoutInterpreter interpreter;
    interpreter.set_view(active);

    View malformed = named_view("Malformed");
    malformed.widget_count = static_cast<uint8_t>(MAX_WIDGETS_PER_VIEW + 1);
    interpreter.set_view(malformed);

    OBDUCK_CHECK_EQ(static_cast<std::size_t>(interpreter.current_view().widget_count),
                    static_cast<std::size_t>(1));
    OBDUCK_CHECK_EQ(std::string(interpreter.current_view().name), std::string("Active"));
}

OBDUCK_TEST(every_structural_layout_rejection_has_a_regression) {
    DisplayLayout layout = four_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    layout.display_profile = DisplayProfileId::UNKNOWN;
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::PROFILE_UNKNOWN);

    layout = four_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    layout.style_count = static_cast<uint8_t>(MAX_STYLES_PER_LAYOUT + 1);
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::STYLE_LIMIT_EXCEEDED);

    layout = four_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    layout.view_count = 0;
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::VIEW_REQUIRED);

    layout = four_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    layout.view_count = static_cast<uint8_t>(MAX_VIEWS_PER_LAYOUT + 1);
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::VIEW_LIMIT_EXCEEDED);

    layout = four_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    layout.default_view_index = 1;
    OBDUCK_CHECK(validate_layout(layout).error ==
                 LayoutValidationError::DEFAULT_VIEW_OUT_OF_RANGE);

    layout = four_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    layout.views[0].name[0] = '\0';
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::VIEW_NAME_REQUIRED);

    layout = four_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    std::memset(layout.views[0].name, 'v', MAX_VIEW_NAME_BYTES);
    OBDUCK_CHECK(validate_layout(layout).error ==
                 LayoutValidationError::VIEW_NAME_NOT_TERMINATED);

    layout = four_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    layout.views[0].widgets[0].kind = static_cast<WidgetKind>(99);
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::WIDGET_KIND_INVALID);

    layout = four_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    layout.styles[0].kind = static_cast<WidgetKind>(99);
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::STYLE_KIND_INVALID);

    layout = four_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    layout.styles[0].colors.accent_rgb = 0x1000000u;
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::STYLE_COLOR_INVALID);

    layout = four_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    layout.views[0].widgets[0].signal_name[0] = '\0';
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::SIGNAL_NAME_REQUIRED);

    layout = four_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    std::memset(layout.views[0].widgets[0].expect_unit, 'u', MAX_UNIT_BYTES);
    OBDUCK_CHECK(validate_layout(layout).error ==
                 LayoutValidationError::EXPECTED_UNIT_NOT_TERMINATED);

    layout = four_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    std::memset(layout.views[0].widgets[0].label, 'l', MAX_LABEL_BYTES);
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::LABEL_NOT_TERMINATED);

    layout = four_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    layout.views[0].widgets[0].decimals = static_cast<uint8_t>(MAX_DECIMALS + 1);
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::DECIMALS_INVALID);

    layout = four_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    layout.views[0].widgets[0].dirty_epsilon = -1.0f;
    OBDUCK_CHECK(validate_layout(layout).error ==
                 LayoutValidationError::DIRTY_EPSILON_INVALID);

    layout = four_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    layout.views[0].widgets[0].width = 0;
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::BOUNDS_INVALID);
}

OBDUCK_TEST(render_plans_carry_each_widgets_compiled_palette_by_value) {
    DisplayLayout layout = four_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    for (uint8_t index = 0; index < layout.style_count; index++) {
        layout.styles[index].colors.background_rgb = static_cast<uint32_t>(0x010101u * index);
        layout.styles[index].colors.foreground_rgb = static_cast<uint32_t>(0x101010u + index);
        layout.styles[index].colors.accent_rgb = static_cast<uint32_t>(0x202020u + index);
        layout.styles[index].colors.muted_rgb = static_cast<uint32_t>(0x303030u + index);
        layout.styles[index].colors.warning_rgb = static_cast<uint32_t>(0x404040u + index);
    }

    LayoutInterpreter interpreter;
    OBDUCK_CHECK(interpreter.set_layout(layout).ok());
    SignalSnapshot snapshot;
    RenderPlan plan;
    interpreter.evaluate(snapshot, 0, plan);

    OBDUCK_CHECK_EQ(static_cast<unsigned>(plan.widget_count), 4u);
    for (uint8_t index = 0; index < plan.widget_count; index++) {
        const GaugeColors& expected = layout.styles[index].colors;
        const GaugeColors& actual = plan.widgets[index].colors;
        OBDUCK_CHECK_EQ(actual.background_rgb, expected.background_rgb);
        OBDUCK_CHECK_EQ(actual.foreground_rgb, expected.foreground_rgb);
        OBDUCK_CHECK_EQ(actual.accent_rgb, expected.accent_rgb);
        OBDUCK_CHECK_EQ(actual.muted_rgb, expected.muted_rgb);
        OBDUCK_CHECK_EQ(actual.warning_rgb, expected.warning_rgb);
    }

    // Prove the plan owns the palette value rather than retaining a pointer into layout.
    layout.styles[0].colors.accent_rgb = 0xFFFFFFu;
    OBDUCK_CHECK_EQ(plan.widgets[0].colors.accent_rgb, 0x202020u);
}

OBDUCK_TEST(every_widget_kind_has_value_no_data_unavailable_and_blocked_states) {
    SignalDictionary dictionary;
    obduck::gauge_ui_test::load_and_bind(
        dictionary, obduck::gauge_ui_test::committed_canonical_text());
    DisplayLayout layout = four_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    LayoutInterpreter interpreter;
    OBDUCK_CHECK(interpreter.set_layout(layout).ok());
    interpreter.set_dictionary(&dictionary);

    SignalSnapshot snapshot;
    float values[MAX_SLOTS_PER_TOPIC] = {};
    values[0] = 3200.0f;
    values[2] = 42.0f;
    values[3] = 91.0f;
    values[7] = 1.0f;
    snapshot.note_frame(10);
    OBDUCK_CHECK(snapshot.apply_group(dictionary, 7, 1, 0, 0x0005u, values, 10) ==
                 IngestStatus::OK);
    OBDUCK_CHECK(snapshot.apply_group(dictionary, 7, 1, 0, 0x0088u, values, 10) ==
                 IngestStatus::OK);

    RenderPlan plan;
    interpreter.evaluate(snapshot, 10, plan);
    for (uint8_t index = 0; index < plan.widget_count; index++) {
        OBDUCK_CHECK(plan.widgets[index].state == WidgetState::VALUE);
    }

    SignalSnapshot empty_snapshot;
    interpreter.invalidate();
    interpreter.evaluate(empty_snapshot, 10, plan);
    for (uint8_t index = 0; index < plan.widget_count; index++) {
        OBDUCK_CHECK(plan.widgets[index].state == WidgetState::NO_DATA);
    }

    for (uint8_t index = 0; index < layout.views[0].widget_count; index++) {
        char future_name[MAX_SIGNAL_NAME_BYTES] = {};
        std::snprintf(future_name, sizeof(future_name), "future_%u",
                      static_cast<unsigned>(index));
        copy_text(layout.views[0].widgets[index].signal_name,
                  sizeof(layout.views[0].widgets[index].signal_name), future_name);
    }
    OBDUCK_CHECK(interpreter.set_layout(layout).ok());
    interpreter.set_dictionary(&dictionary);
    interpreter.evaluate(snapshot, 10, plan);
    for (uint8_t index = 0; index < plan.widget_count; index++) {
        OBDUCK_CHECK(plan.widgets[index].state == WidgetState::UNAVAILABLE);
    }

    interpreter.set_dictionary(nullptr);
    interpreter.evaluate(snapshot, 10, plan);
    for (uint8_t index = 0; index < plan.widget_count; index++) {
        OBDUCK_CHECK(plan.widgets[index].state == WidgetState::BLOCKED);
    }
}

OBDUCK_TEST(the_console_ir_golden_builds_the_same_layout_and_interprets_its_default_view) {
    const obduck::vectors::JsonValue golden =
        obduck::vectors::load_vector("display_layout_ir_v1.json");
    OBDUCK_CHECK_EQ(golden.at("format").as_string(),
                    std::string("obduck/display-bundle-ir/v1"));
    OBDUCK_CHECK_EQ(golden.at("display_profile_id").as_string(),
                    std::string("waveshare-s3-touch-amoled-1.43-sh8601"));
    DisplayLayout layout = layout_from_golden(golden);

    SignalDictionary dictionary;
    obduck::gauge_ui_test::load_and_bind(
        dictionary, obduck::gauge_ui_test::committed_canonical_text());
    OBDUCK_CHECK(validate_layout(layout, &dictionary).ok());

    LayoutInterpreter interpreter;
    OBDUCK_CHECK(interpreter.set_layout(layout).ok());
    interpreter.set_dictionary(&dictionary);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(interpreter.current_view_index()), 1u);
    OBDUCK_CHECK_EQ(std::string(interpreter.current_view().name), std::string("Temperatures"));
    OBDUCK_CHECK_EQ(std::string(interpreter.current_view().widgets[0].signal_name),
                    std::string("coolant_c"));
    OBDUCK_CHECK_EQ(interpreter.style_for_widget(0)->colors.accent_rgb, 15246635u);

    SignalSnapshot snapshot;
    float values[MAX_SLOTS_PER_TOPIC] = {};
    values[3] = 91.0f;
    snapshot.note_frame(10);
    OBDUCK_CHECK(snapshot.apply_group(dictionary, 7, 1, 0, 0x0008u, values, 10) ==
                 IngestStatus::OK);
    RenderPlan plan;
    interpreter.evaluate(snapshot, 10, plan);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(plan.widget_count), 1u);
    OBDUCK_CHECK(plan.widgets[0].state == WidgetState::VALUE);
    OBDUCK_CHECK_EQ(plan.widgets[0].value, 91.0f);
    OBDUCK_CHECK_EQ(plan.widgets[0].colors.accent_rgb, 15246635u);
}
