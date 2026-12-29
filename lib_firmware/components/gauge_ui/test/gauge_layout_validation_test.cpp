// validate_layout(): the format 2 model's own structure (D-100), which the interpreter relies on
// to index its arrays and draw a scale. The wire's rules, in docs/14's order, are
// display_bundle's and vector class 17's; these tests pin the model check and the interpreter's
// use of a validated layout.

#include "gauge_test_support.hpp"

#include "obduck/gauge_ui/interpreter.hpp"
#include "obduck/gauge_ui/layout.hpp"
#include "obduck_test.hpp"

#include <cstdio>
#include <cstring>
#include <limits>
#include <string>

using namespace obduck::gauge_ui;

namespace {

void copy_text(char* destination, std::size_t capacity, const char* text) {
    const std::size_t length = std::strlen(text);
    OBDUCK_CHECK(length + 1 <= capacity);
    std::memcpy(destination, text, length + 1);
}

GaugeStyle style(StyleId id) {
    GaugeStyle result;
    result.style = id;
    return result;
}

Channel channel(const char* signal_name, const char* source_unit, DisplayUnit unit,
                float minimum, float maximum) {
    Channel result;
    copy_text(result.signal_name, sizeof(result.signal_name), signal_name);
    copy_text(result.source_unit, sizeof(result.source_unit), source_unit);
    result.unit = unit;
    result.minimum = minimum;
    result.maximum = maximum;
    return result;
}

Channel lamp_channel(const char* signal_name) {
    Channel result;
    copy_text(result.signal_name, sizeof(result.signal_name), signal_name);
    copy_text(result.source_unit, sizeof(result.source_unit), "bool");
    result.unit = DisplayUnit::UNSPECIFIED;
    result.gain = 0.0f;
    result.minimum = 0.0f;
    result.maximum = 0.0f;
    return result;
}

Widget widget(WidgetKind kind, uint8_t style_index, int16_t x, int16_t y, uint16_t width,
              uint16_t height) {
    Widget result;
    result.kind = kind;
    result.style_index = style_index;
    result.x = x;
    result.y = y;
    result.width = width;
    result.height = height;
    result.flags = WIDGET_FLAG_SHOW_VALUE | WIDGET_FLAG_SHOW_LABEL;
    return result;
}

View named_view(const char* name) {
    View view;
    copy_text(view.name, sizeof(view.name), name);
    return view;
}

// The four classic kinds on known signals, each in its own style, then a second view with the
// five format 2 kinds.
DisplayLayout every_kind_layout(DisplayProfileId profile) {
    DisplayLayout layout;
    layout.display_profile = profile;
    layout.add_style(style(StyleId::ROUNDED_RING));
    layout.add_style(style(StyleId::NEEDLE_DIAL));
    layout.add_style(style(StyleId::GLOW_ARC));
    layout.add_style(style(StyleId::FLAT_BLOCK));

    View primary = named_view("Primary");
    const Channel rpm = channel("engine_rpm", "rpm", DisplayUnit::RPM, 0.0f, 8000.0f);
    const Channel coolant = channel("coolant_c", "degC", DisplayUnit::DEGC, -40.0f, 150.0f);
    const Channel throttle = channel("throttle_pct", "pct", DisplayUnit::PCT, 0.0f, 100.0f);
    const Channel mil = lamp_channel("mil_on");
    primary.add(widget(WidgetKind::DIAL, 0, 0, 0, 100, 100), &rpm, 1);
    primary.add(widget(WidgetKind::NUMBER, 1, 100, 0, 100, 100), &coolant, 1);
    primary.add(widget(WidgetKind::BAR, 2, 0, 100, 200, 50), &throttle, 1);
    primary.add(widget(WidgetKind::LAMP, 3, 0, 150, 80, 80), &mil, 1);
    layout.add_view(primary);

    View more = named_view("More");
    const Channel pair[2] = {coolant, channel("intake_air_c", "degC", DisplayUnit::DEGC, -40.0f,
                                              150.0f)};
    const Channel columns[3] = {coolant, coolant, coolant};
    const ReferencePoint run[2] = {{-40.0f, -40.0f}, {100.0f, 100.0f}};
    more.add(widget(WidgetKind::DUAL, 0, 0, 0, 200, 100), pair, 2);
    more.add(widget(WidgetKind::COLUMNS, 1, 200, 0, 200, 100), columns, 3);
    more.add(widget(WidgetKind::GFORCE, 2, 0, 100, 200, 100), pair, 2);
    more.add(widget(WidgetKind::STRIP, 3, 200, 100, 200, 100), &rpm, 1);
    more.add(widget(WidgetKind::XY, 0, 0, 200, 200, 200), pair, 2, run, 2);
    layout.add_view(more);
    return layout;
}

}  // namespace

OBDUCK_TEST(the_bounded_layout_accepts_every_widget_kind_on_every_round_profile) {
    for (DisplayProfileId profile : {DisplayProfileId::WAVESHARE_143_SH8601,
                                     DisplayProfileId::WAVESHARE_143_CO5300,
                                     DisplayProfileId::ROUND_175}) {
        DisplayLayout layout = every_kind_layout(profile);
        OBDUCK_CHECK(validate_layout(layout).ok());
    }
    PanelExtent extent;
    OBDUCK_CHECK(!panel_extent(DisplayProfileId::UNKNOWN, extent));
}

OBDUCK_TEST(a_widget_may_reference_any_style_but_not_one_past_the_list) {
    DisplayLayout layout = every_kind_layout(DisplayProfileId::WAVESHARE_143_CO5300);
    // A lamp in the dial's style: format 2 ties no style to a kind.
    layout.views[0].widgets[3].style_index = 0;
    OBDUCK_CHECK(validate_layout(layout).ok());

    layout.views[0].widgets[1].style_index = 12;
    const LayoutValidationResult result = validate_layout(layout);
    OBDUCK_CHECK(result.error == LayoutValidationError::STYLE_REFERENCE_OUT_OF_RANGE);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(result.view_index), 0u);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(result.widget_index), 1u);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(result.style_index), 12u);
}

OBDUCK_TEST(a_widget_owns_the_channels_its_count_names_in_its_view_list) {
    const DisplayLayout layout = every_kind_layout(DisplayProfileId::WAVESHARE_143_CO5300);
    const View& more = layout.views[1];
    OBDUCK_CHECK_EQ(static_cast<unsigned>(more.channel_count), 10u);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(more.first_channel(0)), 0u);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(more.first_channel(1)), 2u);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(more.first_channel(2)), 5u);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(more.first_channel(4)), 8u);
    OBDUCK_CHECK_EQ(std::string(more.channel(0, 1)->signal_name), std::string("intake_air_c"));
    OBDUCK_CHECK_EQ(std::string(more.channel(3, 0)->signal_name), std::string("engine_rpm"));
    OBDUCK_CHECK(more.channel(3, 1) == nullptr);
    OBDUCK_CHECK(more.channel(5, 0) == nullptr);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(more.first_reference_point(4)), 0u);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(more.reference_point_count), 2u);
}

OBDUCK_TEST(channel_and_reference_counts_follow_the_kind_and_add_up) {
    DisplayLayout layout = every_kind_layout(DisplayProfileId::WAVESHARE_143_CO5300);
    layout.views[0].widgets[0].channel_count = 2;   // a dial takes one
    LayoutValidationResult result = validate_layout(layout);
    OBDUCK_CHECK(result.error == LayoutValidationError::CHANNEL_COUNT_INVALID);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(result.widget_index), 0u);

    layout = every_kind_layout(DisplayProfileId::WAVESHARE_143_CO5300);
    layout.views[1].widgets[1].channel_count = 9;   // columns take 2 to 8
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::CHANNEL_COUNT_INVALID);

    layout = every_kind_layout(DisplayProfileId::WAVESHARE_143_CO5300);
    layout.views[1].channel_count = 9;
    result = validate_layout(layout);
    OBDUCK_CHECK(result.error == LayoutValidationError::CHANNELS_MISMATCH);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(result.view_index), 1u);

    layout = every_kind_layout(DisplayProfileId::WAVESHARE_143_CO5300);
    layout.views[1].widgets[0].reference_point_count = 1;   // only xy takes a run
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::REFERENCE_COUNT_INVALID);

    layout = every_kind_layout(DisplayProfileId::WAVESHARE_143_CO5300);
    layout.views[1].widgets[4].reference_point_count =
        static_cast<uint8_t>(MAX_REFERENCE_POINTS_PER_WIDGET + 1);
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::REFERENCE_COUNT_INVALID);

    layout = every_kind_layout(DisplayProfileId::WAVESHARE_143_CO5300);
    layout.views[1].reference_point_count = 3;
    OBDUCK_CHECK(validate_layout(layout).error ==
                 LayoutValidationError::REFERENCE_POINTS_MISMATCH);
}

OBDUCK_TEST(layout_validation_rejects_bad_bounds_scales_strings_and_counts) {
    DisplayLayout layout = every_kind_layout(DisplayProfileId::ROUND_175);
    layout.views[0].widgets[0].x = 465;
    layout.views[0].widgets[0].width = 2;
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::BOUNDS_OUTSIDE_PANEL);

    layout = every_kind_layout(DisplayProfileId::ROUND_175);
    layout.views[0].channels[0].maximum = std::numeric_limits<float>::infinity();
    LayoutValidationResult result = validate_layout(layout);
    OBDUCK_CHECK(result.error == LayoutValidationError::SCALE_INVALID);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(result.channel_index), 0u);

    layout = every_kind_layout(DisplayProfileId::ROUND_175);
    std::memset(layout.views[0].channels[0].signal_name, 'x', MAX_SIGNAL_NAME_BYTES);
    OBDUCK_CHECK(validate_layout(layout).error ==
                 LayoutValidationError::SIGNAL_NAME_NOT_TERMINATED);

    layout = every_kind_layout(DisplayProfileId::ROUND_175);
    layout.views[0].widget_count = static_cast<uint8_t>(MAX_WIDGETS_PER_VIEW + 1);
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::WIDGET_LIMIT_EXCEEDED);

    layout = every_kind_layout(DisplayProfileId::ROUND_175);
    layout.views[1].channel_count = static_cast<uint8_t>(MAX_CHANNELS_PER_VIEW + 1);
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::WIDGET_LIMIT_EXCEEDED);
}

OBDUCK_TEST(every_channel_rule_of_the_model_has_a_regression) {
    // The second channel of the dual (view 1, widget 0, channel 1).
    auto broken = [](void (*change)(Channel&)) {
        DisplayLayout layout = every_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
        change(layout.views[1].channels[1]);
        return validate_layout(layout);
    };
    LayoutValidationResult result = broken([](Channel& c) { c.signal_name[0] = '\0'; });
    OBDUCK_CHECK(result.error == LayoutValidationError::SIGNAL_NAME_REQUIRED);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(result.view_index), 1u);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(result.widget_index), 0u);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(result.channel_index), 1u);

    OBDUCK_CHECK(broken([](Channel& c) { c.source_unit[0] = '\0'; }).error ==
                 LayoutValidationError::SOURCE_UNIT_REQUIRED);
    OBDUCK_CHECK(broken([](Channel& c) { std::memset(c.source_unit, 'u', MAX_UNIT_BYTES); })
                     .error == LayoutValidationError::SOURCE_UNIT_NOT_TERMINATED);
    OBDUCK_CHECK(broken([](Channel& c) { std::memset(c.label, 'l', MAX_LABEL_BYTES); }).error ==
                 LayoutValidationError::LABEL_NOT_TERMINATED);
    OBDUCK_CHECK(broken([](Channel& c) { c.unit = DisplayUnit::UNSPECIFIED; }).error ==
                 LayoutValidationError::DISPLAY_UNIT_REQUIRED);
    OBDUCK_CHECK(broken([](Channel& c) { c.unit = static_cast<DisplayUnit>(99); }).error ==
                 LayoutValidationError::DISPLAY_UNIT_INVALID);
    OBDUCK_CHECK(broken([](Channel& c) { c.gain = 0.0f; }).error ==
                 LayoutValidationError::CONVERSION_INVALID);
    OBDUCK_CHECK(broken([](Channel& c) { c.offset = std::numeric_limits<float>::infinity(); })
                     .error == LayoutValidationError::CONVERSION_INVALID);
    OBDUCK_CHECK(broken([](Channel& c) { c.minimum = c.maximum; }).error ==
                 LayoutValidationError::SCALE_INVALID);
    OBDUCK_CHECK(broken([](Channel& c) { c.decimals = MAX_DECIMALS + 1; }).error ==
                 LayoutValidationError::DECIMALS_INVALID);
    OBDUCK_CHECK(broken([](Channel& c) { c.dirty_epsilon = -1.0f; }).error ==
                 LayoutValidationError::DIRTY_EPSILON_INVALID);

    // A lamp's channel: source unit "bool", no unit, and every numeric field unset.
    DisplayLayout layout = every_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    layout.views[0].channels[3].gain = 1.0f;
    result = validate_layout(layout);
    OBDUCK_CHECK(result.error == LayoutValidationError::LAMP_CHANNEL_INVALID);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(result.widget_index), 3u);
    layout = every_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    copy_text(layout.views[0].channels[3].source_unit,
              sizeof(layout.views[0].channels[3].source_unit), "pct");
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::LAMP_CHANNEL_INVALID);
}

OBDUCK_TEST(every_structural_layout_rejection_has_a_regression) {
    DisplayLayout layout = every_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    layout.display_profile = DisplayProfileId::UNKNOWN;
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::PROFILE_UNKNOWN);

    layout = every_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    layout.style_count = static_cast<uint8_t>(MAX_STYLES_PER_LAYOUT + 1);
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::STYLE_LIMIT_EXCEEDED);

    layout = every_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    layout.styles[1].style = static_cast<StyleId>(0);
    LayoutValidationResult result = validate_layout(layout);
    OBDUCK_CHECK(result.error == LayoutValidationError::STYLE_UNSUPPORTED);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(result.style_index), 1u);

    layout = every_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    layout.styles[0].value_font = static_cast<ValueFont>(VALUE_FONT_LAST + 1);
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::VALUE_FONT_UNSUPPORTED);

    layout = every_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    layout.styles[0].colors.track_rgb = 0x1000000u;
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::STYLE_COLOR_INVALID);

    for (const uint8_t percent : {uint8_t{1}, uint8_t{19}, uint8_t{101}, uint8_t{255}}) {
        layout = every_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
        layout.brightness_percent = percent;
        OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::BRIGHTNESS_INVALID);
    }
    for (const uint8_t percent : {uint8_t{0}, uint8_t{20}, uint8_t{100}}) {
        layout = every_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
        layout.brightness_percent = percent;
        OBDUCK_CHECK(validate_layout(layout).ok());
    }

    layout = every_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    layout.view_count = 0;
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::VIEW_REQUIRED);

    layout = every_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    layout.view_count = static_cast<uint8_t>(MAX_VIEWS_PER_LAYOUT + 1);
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::VIEW_LIMIT_EXCEEDED);

    layout = every_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    layout.default_view_index = 2;
    OBDUCK_CHECK(validate_layout(layout).error ==
                 LayoutValidationError::DEFAULT_VIEW_OUT_OF_RANGE);

    layout = every_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    layout.views[0].name[0] = '\0';
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::VIEW_NAME_REQUIRED);

    layout = every_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    std::memset(layout.views[0].name, 'v', MAX_VIEW_NAME_BYTES);
    OBDUCK_CHECK(validate_layout(layout).error ==
                 LayoutValidationError::VIEW_NAME_NOT_TERMINATED);

    layout = every_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    layout.views[0].widgets[0].kind = static_cast<WidgetKind>(99);
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::WIDGET_KIND_INVALID);

    layout = every_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    layout.views[0].widgets[0].flags = 0x10u;
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::FLAGS_INVALID);

    layout = every_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    layout.views[0].widgets[0].width = 0;
    OBDUCK_CHECK(validate_layout(layout).error == LayoutValidationError::BOUNDS_INVALID);
}

OBDUCK_TEST(a_brightness_percent_is_sent_as_a_rounded_panel_level_and_unset_keeps_the_built_in_one) {
    // D-101: round(percent x 255 / 100); 0 is unset.
    const uint8_t built_in = 0xA0;
    OBDUCK_CHECK_EQ(static_cast<unsigned>(brightness_level(0, built_in)), 0xA0u);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(brightness_level(0, 0x40)), 0x40u);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(brightness_level(20, built_in)), 51u);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(brightness_level(63, built_in)), 161u);     // 160.65
    OBDUCK_CHECK_EQ(static_cast<unsigned>(brightness_level(50, built_in)), 128u);     // 127.5, halves up
    OBDUCK_CHECK_EQ(static_cast<unsigned>(brightness_level(21, built_in)), 54u);      // 53.55
    OBDUCK_CHECK_EQ(static_cast<unsigned>(brightness_level(100, built_in)), 255u);
    for (unsigned percent = MIN_BRIGHTNESS_PERCENT; percent <= MAX_BRIGHTNESS_PERCENT; percent++) {
        const unsigned level = brightness_level(static_cast<uint8_t>(percent), built_in);
        OBDUCK_CHECK(level * 100u <= percent * 255u + 50u && percent * 255u < level * 100u + 50u);
    }
    // Not a layout's value: validate_layout() refuses it, and the level stays the built-in one.
    for (const uint8_t percent : {uint8_t{1}, uint8_t{19}, uint8_t{101}, uint8_t{255}}) {
        OBDUCK_CHECK(!brightness_percent_valid(percent));
        OBDUCK_CHECK_EQ(static_cast<unsigned>(brightness_level(percent, built_in)), 0xA0u);
    }
    OBDUCK_CHECK_EQ(static_cast<unsigned>(DisplayLayout().brightness_percent), 0u);
}

OBDUCK_TEST(the_interpreter_carries_the_active_layouts_brightness) {
    LayoutInterpreter interpreter;
    OBDUCK_CHECK_EQ(static_cast<unsigned>(interpreter.brightness_percent()), 0u);

    DisplayLayout layout = every_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    layout.brightness_percent = 40;
    OBDUCK_CHECK(interpreter.set_layout(layout).ok());
    OBDUCK_CHECK_EQ(static_cast<unsigned>(interpreter.brightness_percent()), 40u);

    // A refused layout leaves the active one, and its level, in place.
    DisplayLayout invalid = layout;
    invalid.brightness_percent = 19;
    OBDUCK_CHECK(interpreter.set_layout(invalid).error == LayoutValidationError::BRIGHTNESS_INVALID);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(interpreter.brightness_percent()), 40u);

    // A layout that leaves it unset, as the built-in one does.
    OBDUCK_CHECK(interpreter.set_layout(every_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601)).ok());
    OBDUCK_CHECK_EQ(static_cast<unsigned>(interpreter.brightness_percent()), 0u);
}

OBDUCK_TEST(the_interpreter_selects_the_default_view_and_wraps_local_navigation) {
    DisplayLayout layout = every_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    layout.default_view_index = 1;
    layout.follow_group = true;

    LayoutInterpreter interpreter;
    OBDUCK_CHECK(interpreter.set_layout(layout).ok());
    OBDUCK_CHECK_EQ(static_cast<unsigned>(interpreter.current_view_index()), 1u);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(interpreter.view_count()), 2u);
    OBDUCK_CHECK(interpreter.follows_group());
    OBDUCK_CHECK_EQ(std::string(interpreter.current_view().name), std::string("More"));
    OBDUCK_CHECK(interpreter.next_view());
    OBDUCK_CHECK_EQ(static_cast<unsigned>(interpreter.current_view_index()), 0u);
    OBDUCK_CHECK(interpreter.previous_view());
    OBDUCK_CHECK_EQ(static_cast<unsigned>(interpreter.current_view_index()), 1u);
    OBDUCK_CHECK(interpreter.style_for_widget(1) != nullptr);
    OBDUCK_CHECK(interpreter.style_for_widget(1)->style == StyleId::NEEDLE_DIAL);

    DisplayLayout invalid = layout;
    invalid.default_view_index = 2;
    OBDUCK_CHECK(interpreter.set_layout(invalid).error ==
                 LayoutValidationError::DEFAULT_VIEW_OUT_OF_RANGE);
    OBDUCK_CHECK_EQ(std::string(interpreter.current_view().name), std::string("More"));
}

OBDUCK_TEST(layout_builders_refuse_records_past_the_static_limits) {
    DisplayLayout layout;
    for (std::size_t index = 0; index < MAX_STYLES_PER_LAYOUT; index++) {
        OBDUCK_CHECK(layout.add_style(style(StyleId::FINE_LINE)));
    }
    OBDUCK_CHECK(!layout.add_style(style(StyleId::FINE_LINE)));

    View view = named_view("View");
    for (std::size_t index = 0; index < MAX_VIEWS_PER_LAYOUT; index++) {
        OBDUCK_CHECK(layout.add_view(view));
    }
    OBDUCK_CHECK(!layout.add_view(view));

    // 16 channels per view: two columns widgets of 8 fill it, and a third channel is refused
    // without changing the view.
    const Channel eight[8] = {};
    View full = named_view("Full");
    OBDUCK_CHECK(full.add(widget(WidgetKind::COLUMNS, 0, 0, 0, 10, 10), eight, 8));
    OBDUCK_CHECK(full.add(widget(WidgetKind::COLUMNS, 0, 0, 0, 10, 10), eight, 8));
    OBDUCK_CHECK(!full.add(widget(WidgetKind::NUMBER, 0, 0, 0, 10, 10), eight, 1));
    OBDUCK_CHECK_EQ(static_cast<unsigned>(full.widget_count), 2u);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(full.channel_count), 16u);

    // 102 reference points per view.
    static const ReferencePoint run[MAX_REFERENCE_POINTS_PER_WIDGET] = {};
    View points = named_view("Points");
    OBDUCK_CHECK(points.add(widget(WidgetKind::XY, 0, 0, 0, 10, 10), eight, 2, run,
                            MAX_REFERENCE_POINTS_PER_WIDGET));
    OBDUCK_CHECK(points.add(widget(WidgetKind::XY, 0, 0, 0, 10, 10), eight, 2, run,
                            MAX_REFERENCE_POINTS_PER_WIDGET));
    OBDUCK_CHECK(!points.add(widget(WidgetKind::XY, 0, 0, 0, 10, 10), eight, 2, run, 1));
    OBDUCK_CHECK_EQ(static_cast<unsigned>(points.reference_point_count), 102u);
}

OBDUCK_TEST(legacy_set_view_refuses_an_oversized_public_count_atomically) {
    View active = named_view("Active");
    add_widget(active, make_widget("engine_rpm", "rpm", WidgetKind::NUMBER, 0.0f, 10.0f));

    LayoutInterpreter interpreter;
    interpreter.set_view(active);

    View malformed = named_view("Malformed");
    malformed.widget_count = static_cast<uint8_t>(MAX_WIDGETS_PER_VIEW + 1);
    OBDUCK_CHECK(!interpreter.set_view(malformed).ok());
    malformed = named_view("Malformed");
    malformed.channel_count = static_cast<uint8_t>(MAX_CHANNELS_PER_VIEW + 1);
    OBDUCK_CHECK(!interpreter.set_view(malformed).ok());

    OBDUCK_CHECK_EQ(static_cast<std::size_t>(interpreter.current_view().widget_count),
                    static_cast<std::size_t>(1));
    OBDUCK_CHECK_EQ(std::string(interpreter.current_view().name), std::string("Active"));
}

OBDUCK_TEST(render_plans_carry_each_widgets_compiled_palette_by_value) {
    DisplayLayout layout = every_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
    for (uint8_t index = 0; index < layout.style_count; index++) {
        GaugeColors& colors = layout.styles[index].colors;
        colors.background_rgb = static_cast<uint32_t>(0x010101u * index);
        colors.foreground_rgb = static_cast<uint32_t>(0x101010u + index);
        colors.accent_rgb = static_cast<uint32_t>(0x202020u + index);
        colors.muted_rgb = static_cast<uint32_t>(0x303030u + index);
        colors.warning_rgb = static_cast<uint32_t>(0x404040u + index);
        colors.track_rgb = static_cast<uint32_t>(0x505050u + index);
        colors.accent2_rgb = static_cast<uint32_t>(0x606060u + index);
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
        OBDUCK_CHECK_EQ(actual.track_rgb, expected.track_rgb);
        OBDUCK_CHECK_EQ(actual.accent2_rgb, expected.accent2_rgb);
    }

    // Prove the plan owns the palette value rather than retaining a pointer into layout.
    layout.styles[0].colors.accent_rgb = 0xFFFFFFu;
    OBDUCK_CHECK_EQ(plan.widgets[0].colors.accent_rgb, 0x202020u);
}

OBDUCK_TEST(every_classic_widget_kind_has_value_no_data_unavailable_and_blocked_states) {
    SignalDictionary dictionary;
    obduck::gauge_ui_test::load_and_bind(
        dictionary, obduck::gauge_ui_test::committed_canonical_text());
    DisplayLayout layout = every_kind_layout(DisplayProfileId::WAVESHARE_143_SH8601);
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
    OBDUCK_CHECK_EQ(std::string(plan.widgets[1].unit), std::string("\xC2\xB0" "C"));

    SignalSnapshot empty_snapshot;
    interpreter.invalidate();
    interpreter.evaluate(empty_snapshot, 10, plan);
    for (uint8_t index = 0; index < plan.widget_count; index++) {
        OBDUCK_CHECK(plan.widgets[index].state == WidgetState::NO_DATA);
    }

    // A name the dictionary lacks, and a known name in another unit, are both UNAVAILABLE.
    copy_text(layout.views[0].channels[0].signal_name,
              sizeof(layout.views[0].channels[0].signal_name), "future_signal");
    copy_text(layout.views[0].channels[1].source_unit,
              sizeof(layout.views[0].channels[1].source_unit), "degF");
    OBDUCK_CHECK(interpreter.set_layout(layout).ok());
    interpreter.set_dictionary(&dictionary);
    interpreter.evaluate(snapshot, 10, plan);
    OBDUCK_CHECK(plan.widgets[0].state == WidgetState::UNAVAILABLE);
    OBDUCK_CHECK(plan.widgets[1].state == WidgetState::UNAVAILABLE);
    OBDUCK_CHECK(plan.widgets[2].state == WidgetState::VALUE);
    OBDUCK_CHECK(plan.widgets[3].state == WidgetState::VALUE);

    interpreter.set_dictionary(nullptr);
    interpreter.evaluate(snapshot, 10, plan);
    for (uint8_t index = 0; index < plan.widget_count; index++) {
        OBDUCK_CHECK(plan.widgets[index].state == WidgetState::BLOCKED);
    }
}

OBDUCK_TEST(the_display_unit_texts_are_the_catalogues) {
    // schema/gauge_catalogue/types.json's unit texts.
    OBDUCK_CHECK_EQ(std::string(display_unit_text(DisplayUnit::BAR)), std::string("bar"));
    OBDUCK_CHECK_EQ(std::string(display_unit_text(DisplayUnit::DEGC)), std::string("\xC2\xB0" "C"));
    OBDUCK_CHECK_EQ(std::string(display_unit_text(DisplayUnit::KPH)), std::string("km/h"));
    OBDUCK_CHECK_EQ(std::string(display_unit_text(DisplayUnit::PCT)), std::string("%"));
    OBDUCK_CHECK_EQ(std::string(display_unit_text(DisplayUnit::LAMBDA)), std::string("lambda"));
    OBDUCK_CHECK_EQ(std::string(display_unit_text(DisplayUnit::COUNT)), std::string(""));
    OBDUCK_CHECK_EQ(std::string(display_unit_text(static_cast<DisplayUnit>(99))), std::string(""));
}
