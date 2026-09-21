#include "gauge_test_support.hpp"

#include "obduck/gauge_ui/interpreter.hpp"
#include "obduck/gauge_ui/layout.hpp"
#include "obduck_test.hpp"

#include <cstring>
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
