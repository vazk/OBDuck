// Display bundle format 2's enums, keyed by the names the authoring side uses (D-100).
//
// `schema/display.proto` numbers `GaugeStyle`, `ValueFont`, `DisplayUnit` and `WidgetFlag`; the
// catalogue names the same things by ID: a style by its `style_id` in
// `schema/gauge_styles/index.json`, a value font by a palette's `font_id`, and a display unit by
// its option key in `schema/gauge_catalogue/types.json`. The Console's documents use the IDs and
// the wire uses the numbers. These are plain numbers so the renderer, which imports this file,
// does not pull in the protobuf runtime. `firmware_parity.test.ts` holds every table here to
// `display.proto` and to the catalogue it was written from: values are appended and permanent,
// and an unknown one is refused, never mapped.

/** `obduck.display.WidgetKind`, format 2's nine kinds. Format 2 is the first to use 5 to 9. */
export const WIRE_WIDGET_KIND_V2 = {
    dial: 1,
    number: 2,
    bar: 3,
    lamp: 4,
    dual: 5,
    columns: 6,
    gforce: 7,
    strip: 8,
    xy: 9
} as const;

export type GaugeKind = keyof typeof WIRE_WIDGET_KIND_V2;

export const GAUGE_KINDS = Object.keys(WIRE_WIDGET_KIND_V2) as readonly GaugeKind[];

/** `obduck.display.GaugeStyle`, by `style_id`, in `index.json`'s order. */
export const WIRE_GAUGE_STYLE = {
    rounded_ring: 1,
    needle_dial: 2,
    glow_arc: 3,
    flat_block: 4,
    led_segments: 5,
    tick_scale: 6,
    fine_line: 7
} as const;

export type GaugeStyleId = keyof typeof WIRE_GAUGE_STYLE;

/** `obduck.display.ValueFont`, by palette `font_id`, in the order of the styles' palettes. */
export const WIRE_VALUE_FONT = {
    nunito_800: 1,
    outfit_500: 2,
    inter_600: 3,
    manrope_700: 4,
    barlow_condensed_600: 5,
    oswald_500: 6,
    jost_500: 7,
    russo_one_400: 8,
    orbitron_600: 9,
    audiowide_400: 10,
    bebas_neue_400: 11,
    space_grotesk_600: 12,
    teko_600: 13,
    saira_condensed_700: 14,
    share_tech_mono_400: 15,
    saira_condensed_600: 16,
    chakra_petch_600: 17,
    inter_300: 18,
    jetbrains_mono_500: 19
} as const;

export type ValueFontId = keyof typeof WIRE_VALUE_FONT;

/** `obduck.display.DisplayUnit`, by `types.json` option key, in its order. A lamp channel has no
 * unit, which the wire writes as 0, `DISPLAY_UNIT_UNSPECIFIED`. */
export const WIRE_DISPLAY_UNIT = {
    bar: 1,
    psi: 2,
    kPa: 3,
    degC: 4,
    degF: 5,
    kph: 6,
    mph: 7,
    rpm: 8,
    pct: 9,
    V: 10,
    afr: 11,
    lambda: 12,
    g: 13,
    count: 14
} as const;

export type DisplayUnitId = keyof typeof WIRE_DISPLAY_UNIT;

/** The text `types.json` gives each display unit. The Gauge draws its own compiled table's; this
 * is for the Console's preview. */
export const DISPLAY_UNIT_TEXT: Readonly<Record<DisplayUnitId, string>> = {
    bar: "bar",
    psi: "psi",
    kPa: "kPa",
    degC: "°C",
    degF: "°F",
    kph: "km/h",
    mph: "mph",
    rpm: "rpm",
    pct: "%",
    V: "V",
    afr: "AFR",
    lambda: "lambda",
    g: "g",
    count: ""
};

/** `obduck.display.WidgetFlag`. The wire has no default: 0 shows neither value nor label. */
export const WIRE_WIDGET_FLAG = {
    show_value: 1,
    show_label: 2,
    show_peak: 4,
    show_level_bar: 8
} as const;

export type WidgetFlagName = keyof typeof WIRE_WIDGET_FLAG;

export const WIDGET_FLAG_NAMES = Object.keys(WIRE_WIDGET_FLAG) as readonly WidgetFlagName[];

/** Every defined flag bit. A bit outside it is refused (`FLAGS_INVALID`). */
export const WIDGET_FLAG_MASK = Object.values(WIRE_WIDGET_FLAG).reduce((mask, bit) => mask | bit, 0);

const has_own = (table: object, key: string): boolean => Object.prototype.hasOwnProperty.call(table, key);

export const is_gauge_kind = (value: string): value is GaugeKind => has_own(WIRE_WIDGET_KIND_V2, value);
export const is_gauge_style_id = (value: string): value is GaugeStyleId => has_own(WIRE_GAUGE_STYLE, value);
export const is_value_font_id = (value: string): value is ValueFontId => has_own(WIRE_VALUE_FONT, value);
export const is_display_unit_id = (value: string): value is DisplayUnitId => has_own(WIRE_DISPLAY_UNIT, value);

/**
 * The display unit that shows a dictionary unit unchanged, with gain 1 and offset 0, or null when
 * the unit table has none. A unit option's key names its unit, so the identity is the option
 * whose key is the dictionary unit itself: `kPa` shows as `kPa`, `degC` as `degC`.
 */
export const identity_display_unit = (dictionary_unit: string): DisplayUnitId | null =>
    is_display_unit_id(dictionary_unit) ? dictionary_unit : null;
