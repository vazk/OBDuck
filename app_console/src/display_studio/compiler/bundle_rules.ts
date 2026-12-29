// Display bundle format 2 as data, and the rules a Gauge holds it to (D-100).
//
// `DisplayBundleModel` is `obduck.display.DisplayBundleV2` field for field: enums as their wire
// numbers, a submessage the sender omits as null, and an optional float that is absent as null. A
// view's channels and reference points are its flat lists, in widget order, as the wire carries
// them. It is what `encode.ts` writes and what the class 17 vectors call a model. It is not the
// authoring document: the compiler produces one from a document, and nothing in it is editor
// metadata.
//
// `validate_bundle_model()` is the producer's half of docs/14 § "Display bundle format 2 —
// candidate", "What makes a format 2 bundle invalid". The Console refuses, before a transfer
// starts, anything a Gauge would refuse, so it checks the same rules in the same order and names
// them as the firmware does. It reports every issue, in that order, so the first is the rule the
// Gauge would name: each step runs over the styles, then the bundle's own fields, then the views
// in order, each view's widgets in order and each widget's channels in order. Within one element it reports every independent
// rule, and of rules that depend on each other (a channel's step 8, a rectangle's two bounds
// rules) only the first. Envelope rules that need a device run only when the caller says what the
// device is; the install session does, from the device's own Hello, GetStatus and GetObjectStatus.
//
// The document validator applies the same channel, widget and grammar rules to a document
// (`channel_rule()`, `reference_run_is_valid()`, the patterns), so the two cannot disagree. This
// file imports no protobuf code: the renderer, which validates documents, bundles it.

import type { GaugeChannel, GaugeKind, PixelBounds, SignalCatalogEntry } from "../domain/model";
import { DISPLAY_PROFILES, type DisplayProfile } from "../domain/profiles";
import {
    is_display_unit_id,
    WIDGET_FLAG_MASK,
    WIRE_DISPLAY_UNIT,
    WIRE_GAUGE_STYLE,
    WIRE_VALUE_FONT,
    WIRE_WIDGET_KIND_V2
} from "../domain/gauge_enums";

export const DISPLAY_BUNDLE_FORMAT_VERSION = 2;

// The text grammars (D-094, D-100). A signal name is the dictionary's `<ident>` and a source unit
// its `<unit>`: a name outside the grammar could never resolve, so the Gauge refuses it rather
// than degrading the channel. Labels and view names are printable ASCII: the Gauge draws them in
// its compiled label font, which has no other glyphs.
export const SIGNAL_NAME_PATTERN = /^[a-z][a-z0-9_]*$/u;
export const SOURCE_UNIT_PATTERN = /^[A-Za-z][A-Za-z0-9_]*$/u;
export const PRINTABLE_ASCII_PATTERN = /^[\x20-\x7e]*$/u;

/** Format 2's bounds, as `schema/display.options` states them (each string's `max_size` there is
 * one more, for nanopb's terminator). `firmware_parity.test.ts` reads that file and fails when
 * these drift. */
export const FORMAT_2_LIMITS = {
    label_bytes: 15,
    signal_name_bytes: 39,
    source_unit_bytes: 11,
    view_name_bytes: 23,
    hardware_bytes: 32,
    device_id_bytes: 16,
    sha256_bytes: 32,
    widgets_per_view: 8,
    channels_per_view: 16,
    reference_points_per_view: 102,
    styles: 16,
    views: 8
} as const;

/** Format 2's rules beyond the options' bounds (docs/14's field rules). */
export const FORMAT_2_RULES = {
    channels_per_widget: 8,
    reference_points_per_widget: 51,
    max_decimals: 3,
    max_value_chars: 5,
    strip_param: { minimum: 10, maximum: 300 },
    gforce_param: { minimum: 4, maximum: 16 },
    max_color: 0xffffff,
    /** The model's narrow fields, checked before narrowing (step 6). */
    max_index: 255,
    max_decimals_field: 255,
    max_coordinate: 32767,
    max_extent: 65535
} as const;

/** A bundle's brightness, in percent of the panel's maximum (D-101): 0 is unset, when the Gauge
 * uses its built-in level, and otherwise `minimum` to `maximum`. It is the project's setting, so
 * every bundle compiled from one project carries the same level. */
export const BRIGHTNESS_PERCENT = { unset: 0, minimum: 20, maximum: 100 } as const;

/** Whether `percent` is a bundle's brightness: unset, or 20 to 100 (docs/14: BRIGHTNESS_INVALID). */
export const brightness_percent_valid = (percent: number): boolean =>
    percent === BRIGHTNESS_PERCENT.unset ||
    (Number.isInteger(percent) && percent >= BRIGHTNESS_PERCENT.minimum && percent <= BRIGHTNESS_PERCENT.maximum);

/**
 * The display profiles format 2 takes and their panels (D-100): 1 and 2, the 1.43 inch board's
 * two controllers, and 5, the 1.75 inch board, whose geometry is the same. The portrait 3 and 4
 * are refused. Value 5 has no name in `display.proto` until its controller is identified, and no
 * Console profile until the board is in hand (GV10), so its panel is stated here.
 */
export const FORMAT_2_WIRE_PROFILES: readonly number[] = [1, 2, 5];
const WIRE_PROFILE_175_PANEL = { width_px: 466, height_px: 466 } as const;

const W = WIRE_WIDGET_KIND_V2;
const MAX_UINT32 = 0xffffffff;

export interface BundleColorsModel {
    background_rgb: number;
    foreground_rgb: number;
    accent_rgb: number;
    muted_rgb: number;
    warning_rgb: number;
    track_rgb: number;
    accent2_rgb: number;
}

export interface BundleStyleModel {
    colors: BundleColorsModel | null;
    style: number;
    value_font: number;
    light_face: boolean;
}

export interface BundleChannelModel {
    label: string;
    signal_name: string;
    source_unit: string;
    unit: number;
    gain: number;
    offset: number;
    minimum: number;
    maximum: number;
    decimals: number;
    dirty_epsilon: number;
    warn_lo: number | null;
    warn_hi: number | null;
    target: number | null;
    origin: number | null;
}

export interface BundlePointModel {
    x: number;
    y: number;
}

export interface BundleWidgetModel {
    kind: number;
    style_index: number;
    bounds: PixelBounds | null;
    channel_count: number;
    variant: number;
    flags: number;
    param: number;
    reference_point_count: number;
}

export interface BundleViewModel {
    name: string;
    widgets: readonly BundleWidgetModel[];
    channels: readonly BundleChannelModel[];
    reference_points: readonly BundlePointModel[];
}

export interface DisplayBundleModel {
    format_version: number;
    target_device_id: Uint8Array;
    target_hardware: string;
    display_profile: number;
    dictionary_sha256: Uint8Array;
    follow_group: boolean;
    default_view_index: number;
    styles: readonly BundleStyleModel[];
    views: readonly BundleViewModel[];
    /** 0 for unset, or 20 to 100: the project's brightness (D-101). */
    brightness_percent: number;
}

/** The rule names of docs/14's ordered list, which a Gauge's `human_detail` begins with. */
export type BundleRule =
    | "DECODE_FAILED"
    | "FORMAT_UNSUPPORTED"
    | "ID_INVALID"
    | "DEVICE_MISMATCH"
    | "HARDWARE_MISMATCH"
    | "PROFILE_UNKNOWN"
    | "DISPLAY_PROFILE_MISMATCH"
    | "DICTIONARY_MISMATCH"
    | "FIELD_MISSING"
    | "STYLE_UNSUPPORTED"
    | "VALUE_FONT_UNSUPPORTED"
    | "STYLE_COLOR_INVALID"
    | "WIDGET_KIND_INVALID"
    | "DISPLAY_UNIT_INVALID"
    | "FLAGS_INVALID"
    | "BRIGHTNESS_INVALID"
    | "DEFAULT_VIEW_OUT_OF_RANGE"
    | "STYLE_REFERENCE_OUT_OF_RANGE"
    | "DECIMALS_INVALID"
    | "BOUNDS_INVALID"
    | "VIEW_REQUIRED"
    | "VIEW_NAME_REQUIRED"
    | "CHANNEL_COUNT_INVALID"
    | "CHANNELS_MISMATCH"
    | "REFERENCE_COUNT_INVALID"
    | "REFERENCE_POINTS_MISMATCH"
    | "BOUNDS_OUTSIDE_PANEL"
    | "SIGNAL_NAME_REQUIRED"
    | "SOURCE_UNIT_REQUIRED"
    | "LAMP_CHANNEL_INVALID"
    | "DISPLAY_UNIT_REQUIRED"
    | "CONVERSION_INVALID"
    | "SCALE_INVALID"
    | "VALUE_TOO_WIDE"
    | "DIRTY_EPSILON_INVALID"
    | "THRESHOLD_INVALID"
    | "TARGET_INVALID"
    | "ORIGIN_INVALID"
    | "COLUMNS_MISMATCH"
    | "VARIANT_INVALID"
    | "PARAM_INVALID"
    | "REFERENCE_RUN_INVALID"
    | "SIGNAL_NAME_INVALID"
    | "SOURCE_UNIT_INVALID"
    | "LABEL_INVALID"
    | "VIEW_NAME_INVALID"
    | "SIGNAL_TYPE_MISMATCH"
    | "SOURCE_UNIT_MISMATCH";

export interface BundleIssue {
    rule: BundleRule;
    /** The indices the rule concerns, as a Gauge names them. Absent when it names none. A
     * channel's index counts within its widget, not in the view's list. */
    view?: number;
    widget?: number;
    channel?: number;
    style?: number;
    message: string;
}

/** The device a bundle is checked against. */
export interface BundleDevice {
    device_id: Uint8Array;
    hardware: string;
}

/** What only an install checks (docs/14 steps 3, 4 and 11). */
export interface BundleInstallTarget {
    /** The panel the Gauge identified at boot, as `GetObjectStatus.display.display_profile`. */
    display_profile: number;
    /** The SHA-256 of the Gauge's provisioned dictionary. */
    dictionary_sha256: Uint8Array;
    /** The active signals of that dictionary. A retired or unknown name degrades one channel. */
    signals: readonly SignalCatalogEntry[];
}

/** The `GaugeStyle`, `ValueFont` and `DisplayUnit` values a Gauge's image has (D-100). */
export interface BundleImage {
    gauge_styles: readonly number[];
    value_fonts: readonly number[];
    /** Includes 0: a lamp channel's unit is in every image's table. */
    display_units: readonly number[];
}

/**
 * An image with every value `display.proto` lists. Until `GetObjectStatus` reports a Gauge's own
 * lists (D-100: defined when the format freezes), this is what the Console assumes, and a Gauge
 * whose image lacks one refuses the bundle at its step 6 instead of at the desk.
 */
export const FULL_BUNDLE_IMAGE: BundleImage = {
    gauge_styles: Object.values(WIRE_GAUGE_STYLE),
    value_fonts: Object.values(WIRE_VALUE_FONT),
    display_units: [0, ...Object.values(WIRE_DISPLAY_UNIT)]
};

export interface BundleValidationOptions {
    device?: BundleDevice;
    install?: BundleInstallTarget;
    image?: BundleImage;
    profiles?: Readonly<Record<string, DisplayProfile>>;
}

const COLOR_ROLES = [
    "background_rgb",
    "foreground_rgb",
    "accent_rgb",
    "muted_rgb",
    "warning_rgb",
    "track_rgb",
    "accent2_rgb"
] as const;

/** The numeric fields a lamp channel leaves unset. */
const NUMERIC_FIELDS = ["gain", "offset", "minimum", "maximum", "dirty_epsilon"] as const;
const OPTIONAL_FIELDS = ["warn_lo", "warn_hi", "target", "origin"] as const;
/** What every `columns` channel shares with the widget's channel 0. */
const COLUMNS_SHARED = ["source_unit", "unit", "gain", "offset", "minimum", "maximum", "decimals", "dirty_epsilon"] as const;

const utf8_length = (value: string): number => new TextEncoder().encode(value).length;

const same_bytes = (left: Uint8Array, right: Uint8Array): boolean =>
    left.length === right.length && left.every((byte, index) => byte === right[index]);

const is_uint32 = (value: number): boolean => Number.isInteger(value) && value >= 0 && value <= MAX_UINT32;

/** The value the Gauge decodes: every float travels as binary32. */
const f32 = (value: number): number => Math.fround(value);
const is_finite_f32 = (value: number): boolean => Number.isFinite(f32(value));
const within = (value: number, minimum: number, maximum: number): boolean => value >= minimum && value <= maximum;

/** docs/14: an implicit float is set when its bits are not +0.0's. */
const is_set_float = (value: number): boolean => !Object.is(f32(value), 0);

/** The channel counts each kind takes, inclusive. */
export const CHANNEL_COUNT_BY_KIND: Readonly<Record<number, { minimum: number; maximum: number }>> = {
    [W.dial]: { minimum: 1, maximum: 1 },
    [W.number]: { minimum: 1, maximum: 1 },
    [W.bar]: { minimum: 1, maximum: 1 },
    [W.strip]: { minimum: 1, maximum: 1 },
    [W.lamp]: { minimum: 1, maximum: 1 },
    [W.dual]: { minimum: 2, maximum: 2 },
    [W.gforce]: { minimum: 2, maximum: 2 },
    [W.xy]: { minimum: 2, maximum: 2 },
    [W.columns]: { minimum: 2, maximum: 8 }
};

const is_known_kind = (kind: number): boolean => CHANNEL_COUNT_BY_KIND[kind] !== undefined;

/** Whether `variant` is one `kind` takes: dial and bar take 0 and 1, every other kind 0. */
export const variant_is_valid = (kind: number, variant: number): boolean =>
    variant === 0 || (variant === 1 && (kind === W.dial || kind === W.bar));

/** Whether `param` is one `kind` takes: 0, or strip's window or gforce's trail. */
export const param_is_valid = (kind: number, param: number): boolean => {
    if (param === 0) {
        return true;
    }
    if (kind === W.strip) {
        return within(param, FORMAT_2_RULES.strip_param.minimum, FORMAT_2_RULES.strip_param.maximum);
    }
    if (kind === W.gforce) {
        return within(param, FORMAT_2_RULES.gforce_param.minimum, FORMAT_2_RULES.gforce_param.maximum);
    }
    return false;
};

/** Whether a kind takes a target and an origin: dial, bar and dual. */
export const kind_takes_target = (kind: number): boolean => kind === W.dial || kind === W.bar || kind === W.dual;

export const expected_type_for_kind = (kind: number): SignalCatalogEntry["type"] => kind === W.lamp ? "bool" : "f32";

/**
 * The characters a value at the scale's edge takes: written as C's `printf("%.*f")` writes it,
 * with exactly `decimals` digits after the point and a `-` for a negative value even when it
 * rounds to zero. -0.0 is not negative (docs/14 step 8). `toFixed` writes the exact binary value
 * as `printf` does; past 1e21 it switches to exponent form, where the width is long past 5 anyway.
 */
export const formatted_width = (value: number, decimals: number): number => {
    const magnitude = Math.abs(value);
    if (magnitude >= 1e21) {
        return Number.POSITIVE_INFINITY;
    }
    return (value < 0 ? 1 : 0) + magnitude.toFixed(decimals).length;
};

/** Each widget's [start, end) in its view's list, by the running sum of `count`, cut at the end
 * of the list (docs/14: channels before step 7). Exact once step 7 has checked the sums. */
export const owned_spans = (counts: readonly number[], length: number): [number, number][] => {
    const spans: [number, number][] = [];
    let start = 0;
    for (const count of counts) {
        const end = start + count;
        spans.push([Math.min(start, length), Math.min(end, length)]);
        start = end;
    }
    return spans;
};

interface OwnedChannel {
    widget: number;
    channel: number;
    kind: number;
    entry: BundleChannelModel;
}

/** A view's channels, each with the widget that owns it and its index in that widget. */
const owned_channels = (view: BundleViewModel): OwnedChannel[] => {
    const spans = owned_spans(view.widgets.map((widget) => widget.channel_count), view.channels.length);
    const owned: OwnedChannel[] = [];
    spans.forEach(([start, end], widget_index) => {
        const kind = view.widgets[widget_index]?.kind ?? 0;
        for (let index = start; index < end; index++) {
            owned.push({ widget: widget_index, channel: index - start, kind, entry: view.channels[index] as BundleChannelModel });
        }
    });
    return owned;
};

/** The panel a format 2 profile names, or undefined for one format 2 does not take. */
export const format_2_panel = (
    wire_profile: number,
    profiles: Readonly<Record<string, DisplayProfile>> = DISPLAY_PROFILES
): { width_px: number; height_px: number } | undefined => {
    if (!FORMAT_2_WIRE_PROFILES.includes(wire_profile)) {
        return undefined;
    }
    if (wire_profile === 5) {
        return WIRE_PROFILE_175_PANEL;
    }
    return Object.values(profiles).find((profile) => profile.wire_profile === wire_profile);
};

/** Step 1: what nanopb could not decode within `display.options`, stated over a model. */
const decode_issues = (model: DisplayBundleModel): BundleIssue[] => {
    const issues: BundleIssue[] = [];
    const add = (message: string): void => {
        issues.push({ rule: "DECODE_FAILED", message });
    };
    const integers: [number, string][] = [
        [model.format_version, "format_version"],
        [model.display_profile, "display_profile"],
        [model.default_view_index, "default_view_index"],
        [model.brightness_percent, "brightness_percent"]
    ];
    const text = (value: string, bound: number, name: string): void => {
        if (utf8_length(value) > bound) {
            add(`${name} is longer than ${String(bound)} bytes`);
        }
    };
    const L = FORMAT_2_LIMITS;
    if (model.target_device_id.length > L.device_id_bytes) {
        add(`target_device_id is longer than ${String(L.device_id_bytes)} bytes`);
    }
    text(model.target_hardware, L.hardware_bytes, "target_hardware");
    if (model.dictionary_sha256.length > L.sha256_bytes) {
        add(`dictionary_sha256 is longer than ${String(L.sha256_bytes)} bytes`);
    }
    if (model.styles.length > L.styles) {
        add(`more than ${String(L.styles)} styles`);
    }
    if (model.views.length > L.views) {
        add(`more than ${String(L.views)} views`);
    }
    model.styles.forEach((style, style_index) => {
        const at = `styles[${String(style_index)}]`;
        integers.push([style.style, `${at}.style`], [style.value_font, `${at}.value_font`]);
        if (style.colors !== null) {
            for (const role of COLOR_ROLES) {
                integers.push([style.colors[role], `${at}.colors.${role}`]);
            }
        }
    });
    model.views.forEach((view, view_index) => {
        const at = `views[${String(view_index)}]`;
        text(view.name, L.view_name_bytes, `${at}.name`);
        if (view.widgets.length > L.widgets_per_view) {
            add(`${at} holds more than ${String(L.widgets_per_view)} widgets`);
        }
        if (view.channels.length > L.channels_per_view) {
            add(`${at} holds more than ${String(L.channels_per_view)} channels`);
        }
        if (view.reference_points.length > L.reference_points_per_view) {
            add(`${at} holds more than ${String(L.reference_points_per_view)} reference points`);
        }
        view.widgets.forEach((widget, widget_index) => {
            const where = `${at}.widgets[${String(widget_index)}]`;
            integers.push(
                [widget.kind, `${where}.kind`],
                [widget.style_index, `${where}.style_index`],
                [widget.channel_count, `${where}.channel_count`],
                [widget.variant, `${where}.variant`],
                [widget.flags, `${where}.flags`],
                [widget.param, `${where}.param`],
                [widget.reference_point_count, `${where}.reference_point_count`]
            );
            if (widget.bounds !== null) {
                const bounds = widget.bounds;
                integers.push(
                    [bounds.x, `${where}.bounds.x`],
                    [bounds.y, `${where}.bounds.y`],
                    [bounds.width, `${where}.bounds.width`],
                    [bounds.height, `${where}.bounds.height`]
                );
            }
        });
        view.channels.forEach((channel, channel_index) => {
            const where = `${at}.channels[${String(channel_index)}]`;
            text(channel.label, L.label_bytes, `${where}.label`);
            text(channel.signal_name, L.signal_name_bytes, `${where}.signal_name`);
            text(channel.source_unit, L.source_unit_bytes, `${where}.source_unit`);
            integers.push([channel.unit, `${where}.unit`], [channel.decimals, `${where}.decimals`]);
        });
    });
    for (const [value, name] of integers) {
        if (!is_uint32(value)) {
            add(`${name} is not a uint32: ${String(value)}`);
        }
    }
    return issues;
};

/**
 * Every rule `model` breaks, in the order a Gauge checks them, so the first is the one it would
 * name. Empty when a Gauge given `options` would accept it.
 */
export const validate_bundle_model = (
    model: DisplayBundleModel,
    options: BundleValidationOptions = {}
): BundleIssue[] => {
    const profiles = options.profiles ?? DISPLAY_PROFILES;
    const image = options.image ?? FULL_BUNDLE_IMAGE;
    const R = FORMAT_2_RULES;
    const issues = decode_issues(model);
    if (issues.length > 0) {
        // Nothing past a decode failure is meaningful: a Gauge never gets as far as the model.
        return issues;
    }
    const add = (rule: BundleRule, message: string, indices: Omit<BundleIssue, "rule" | "message"> = {}): void => {
        issues.push({ rule, ...indices, message });
    };

    // 2. The format.
    if (model.format_version !== DISPLAY_BUNDLE_FORMAT_VERSION) {
        add("FORMAT_UNSUPPORTED", `format ${String(model.format_version)} is not format ${String(DISPLAY_BUNDLE_FORMAT_VERSION)}`);
    }

    // 3. Identity, then 4. the dictionary.
    if (model.target_device_id.length !== FORMAT_2_LIMITS.device_id_bytes || model.target_device_id.every((byte) => byte === 0) ||
        model.dictionary_sha256.length !== FORMAT_2_LIMITS.sha256_bytes) {
        add("ID_INVALID", "target_device_id must be 16 bytes, not all zero, and dictionary_sha256 32 bytes");
    }
    if (options.device !== undefined && !same_bytes(model.target_device_id, options.device.device_id)) {
        add("DEVICE_MISMATCH", "the bundle targets another device");
    }
    if (options.device !== undefined && model.target_hardware !== options.device.hardware) {
        add("HARDWARE_MISMATCH", `the bundle targets hardware '${model.target_hardware}', not '${options.device.hardware}'`);
    }
    const panel = format_2_panel(model.display_profile, profiles);
    if (panel === undefined) {
        add("PROFILE_UNKNOWN", `display profile ${String(model.display_profile)} is not 1, 2 or 5`);
    }
    if (options.install !== undefined && model.display_profile !== options.install.display_profile) {
        add(
            "DISPLAY_PROFILE_MISMATCH",
            `the bundle was compiled for panel ${String(model.display_profile)}; this Gauge's is ${String(options.install.display_profile)}`
        );
    }
    if (options.install !== undefined && !same_bytes(model.dictionary_sha256, options.install.dictionary_sha256)) {
        add("DICTIONARY_MISMATCH", "the bundle was compiled against another dictionary");
    }

    // 5. A required submessage: a style's colors, a widget's bounds.
    const before_values = issues.length;
    model.styles.forEach((style, style_index) => {
        if (style.colors === null) {
            add("FIELD_MISSING", "a style has no colors", { style: style_index });
        }
    });
    model.views.forEach((view, view_index) => {
        view.widgets.forEach((widget, widget_index) => {
            if (widget.bounds === null) {
                add("FIELD_MISSING", "a widget has no bounds", { view: view_index, widget: widget_index });
            }
        });
    });

    // 6. A value out of range before narrowing. A channel is named by the widget its position
    // falls in by the running channel_count, which step 7 has not checked yet.
    model.styles.forEach((style, style_index) => {
        const at = { style: style_index };
        if (style.style === 0 || !image.gauge_styles.includes(style.style)) {
            add("STYLE_UNSUPPORTED", `gauge style ${String(style.style)} is not one this Gauge has`, at);
        }
        if (style.value_font === 0 || !image.value_fonts.includes(style.value_font)) {
            add("VALUE_FONT_UNSUPPORTED", `value font ${String(style.value_font)} is not one this Gauge has`, at);
        }
        if (style.colors !== null && COLOR_ROLES.some((role) => (style.colors?.[role] ?? 0) > R.max_color)) {
            add("STYLE_COLOR_INVALID", "a colour above 0xFFFFFF", at);
        }
    });
    if (!brightness_percent_valid(model.brightness_percent)) {
        add("BRIGHTNESS_INVALID", `brightness ${String(model.brightness_percent)} % is neither unset nor 20 to 100`);
    }
    if (model.default_view_index > R.max_index) {
        add("DEFAULT_VIEW_OUT_OF_RANGE", `default view ${String(model.default_view_index)} does not fit the model`);
    }
    model.views.forEach((view, view_index) => {
        const owned = owned_channels(view);
        view.widgets.forEach((widget, widget_index) => {
            const at = { view: view_index, widget: widget_index };
            if (!is_known_kind(widget.kind)) {
                add("WIDGET_KIND_INVALID", `widget kind ${String(widget.kind)}`, at);
            }
            if ((widget.flags & ~WIDGET_FLAG_MASK) !== 0) {
                add("FLAGS_INVALID", `flags ${String(widget.flags)} set a bit WidgetFlag does not define`, at);
            }
            if (widget.style_index > R.max_index) {
                add("STYLE_REFERENCE_OUT_OF_RANGE", `style index ${String(widget.style_index)} does not fit the model`, at);
            }
            const bounds = widget.bounds;
            if (bounds !== null && (bounds.x > R.max_coordinate || bounds.y > R.max_coordinate ||
                bounds.width > R.max_extent || bounds.height > R.max_extent)) {
                add("BOUNDS_INVALID", "a rectangle does not fit the model's int16 and uint16 fields", at);
            }
            for (const item of owned.filter((candidate) => candidate.widget === widget_index)) {
                const channel_at = { ...at, channel: item.channel };
                if (!image.display_units.includes(item.entry.unit)) {
                    add("DISPLAY_UNIT_INVALID", `display unit ${String(item.entry.unit)} is not in this Gauge's unit table`, channel_at);
                }
                if (item.entry.decimals > R.max_decimals_field) {
                    add("DECIMALS_INVALID", `decimals ${String(item.entry.decimals)} do not fit the model`, channel_at);
                }
            }
        });
    });
    if (issues.length > before_values) {
        // What follows assumes every submessage is present and every value narrowed.
        return issues;
    }

    // 7. The structure. A view's two sums are checked after its widgets' own counts.
    if (model.views.length === 0) {
        add("VIEW_REQUIRED", "a bundle needs at least one view");
    } else if (model.default_view_index >= model.views.length) {
        add("DEFAULT_VIEW_OUT_OF_RANGE", `default view ${String(model.default_view_index)} of ${String(model.views.length)}`);
    }
    model.views.forEach((view, view_index) => {
        if (view.name === "") {
            add("VIEW_NAME_REQUIRED", "a view needs a name", { view: view_index });
        }
        view.widgets.forEach((widget, widget_index) => {
            const at = { view: view_index, widget: widget_index };
            if (widget.style_index >= model.styles.length) {
                add("STYLE_REFERENCE_OUT_OF_RANGE", `style ${String(widget.style_index)} of ${String(model.styles.length)}`,
                    { ...at, style: widget.style_index });
            }
            const counts = CHANNEL_COUNT_BY_KIND[widget.kind];
            if (counts === undefined || !within(widget.channel_count, counts.minimum, counts.maximum)) {
                add("CHANNEL_COUNT_INVALID", `a kind ${String(widget.kind)} widget does not take ${String(widget.channel_count)} channels`, at);
            }
            const points = widget.reference_point_count;
            if (points !== 0 && (widget.kind !== W.xy || points > R.reference_points_per_widget)) {
                add("REFERENCE_COUNT_INVALID", `${String(points)} reference points on a kind ${String(widget.kind)} widget`, at);
            }
            // Step 5 has guaranteed the rectangle.
            const bounds = widget.bounds as PixelBounds;
            if (bounds.width === 0 || bounds.height === 0) {
                add("BOUNDS_INVALID", "width and height must be at least 1", at);
            } else if (panel !== undefined &&
                (bounds.x + bounds.width > panel.width_px || bounds.y + bounds.height > panel.height_px)) {
                add("BOUNDS_OUTSIDE_PANEL", `outside the ${String(panel.width_px)} x ${String(panel.height_px)} panel`, at);
            }
        });
        const channel_sum = view.widgets.reduce((sum, widget) => sum + widget.channel_count, 0);
        if (channel_sum !== view.channels.length) {
            add("CHANNELS_MISMATCH", `the widgets take ${String(channel_sum)} channels and the view has ${String(view.channels.length)}`,
                { view: view_index });
        }
        const point_sum = view.widgets.reduce((sum, widget) => sum + widget.reference_point_count, 0);
        if (point_sum !== view.reference_points.length) {
            add("REFERENCE_POINTS_MISMATCH",
                `the widgets take ${String(point_sum)} reference points and the view has ${String(view.reference_points.length)}`,
                { view: view_index });
        }
    });

    // 8. Each channel: its first broken rule, since each rule assumes the ones before it.
    model.views.forEach((view, view_index) => {
        const first_of_widget = new Map<number, BundleChannelModel>();
        for (const item of owned_channels(view)) {
            const broken = channel_rule(item.kind, item.channel, item.entry, first_of_widget.get(item.widget));
            if (broken !== null) {
                add(broken[0], broken[1], { view: view_index, widget: item.widget, channel: item.channel });
            } else if (item.kind === W.columns && item.channel === 0) {
                first_of_widget.set(item.widget, item.entry);
            }
        }
    });

    // 9. Each widget. An xy run's x is in channel 0's scale and its y in channel 1's.
    model.views.forEach((view, view_index) => {
        const channel_spans = owned_spans(view.widgets.map((widget) => widget.channel_count), view.channels.length);
        const point_spans = owned_spans(view.widgets.map((widget) => widget.reference_point_count), view.reference_points.length);
        view.widgets.forEach((widget, widget_index) => {
            const at = { view: view_index, widget: widget_index };
            if (!variant_is_valid(widget.kind, widget.variant)) {
                add("VARIANT_INVALID", `variant ${String(widget.variant)} on a kind ${String(widget.kind)} widget`, at);
            }
            if (!param_is_valid(widget.kind, widget.param)) {
                add("PARAM_INVALID", `param ${String(widget.param)} on a kind ${String(widget.kind)} widget`, at);
            }
            const [start, end] = point_spans[widget_index] ?? [0, 0];
            const [channel_start, channel_end] = channel_spans[widget_index] ?? [0, 0];
            if (start === end || channel_end - channel_start !== 2) {
                return;
            }
            const x_axis = view.channels[channel_start] as BundleChannelModel;
            const y_axis = view.channels[channel_start + 1] as BundleChannelModel;
            if (!reference_run_is_valid(view.reference_points.slice(start, end), x_axis, y_axis)) {
                add("REFERENCE_RUN_INVALID", "a reference point is not finite, outside its scales, or before the previous x", at);
            }
        });
    });

    // 10. The text grammars: a view's channels, then its name. An empty name or unit was
    // refused at step 8 and is not refused again.
    model.views.forEach((view, view_index) => {
        for (const item of owned_channels(view)) {
            const at = { view: view_index, widget: item.widget, channel: item.channel };
            if (item.entry.signal_name !== "" && !SIGNAL_NAME_PATTERN.test(item.entry.signal_name)) {
                add("SIGNAL_NAME_INVALID", `'${item.entry.signal_name}' is not a dictionary name`, at);
            }
            if (item.entry.source_unit !== "" && !SOURCE_UNIT_PATTERN.test(item.entry.source_unit)) {
                add("SOURCE_UNIT_INVALID", `'${item.entry.source_unit}' is not a dictionary unit`, at);
            }
            if (!PRINTABLE_ASCII_PATTERN.test(item.entry.label)) {
                add("LABEL_INVALID", "a label holds a character outside printable ASCII", at);
            }
        }
        if (view.name !== "" && !PRINTABLE_ASCII_PATTERN.test(view.name)) {
            add("VIEW_NAME_INVALID", "a view name holds a character outside printable ASCII", { view: view_index });
        }
    });

    // 11. At install, a known active signal of the wrong type or unit.
    const install = options.install;
    if (install !== undefined) {
        const signal_by_name = new Map(install.signals.map((signal) => [signal.name, signal] as const));
        model.views.forEach((view, view_index) => {
            for (const item of owned_channels(view)) {
                const known = signal_by_name.get(item.entry.signal_name);
                if (known === undefined) {
                    continue;
                }
                const at = { view: view_index, widget: item.widget, channel: item.channel };
                if (known.type !== expected_type_for_kind(item.kind)) {
                    add("SIGNAL_TYPE_MISMATCH", `'${known.name}' is ${known.type}`, at);
                } else if (known.unit !== item.entry.source_unit) {
                    add("SOURCE_UNIT_MISMATCH", `'${known.name}' is in ${known.unit}, not ${item.entry.source_unit}`, at);
                }
            }
        });
    }
    return issues;
};

/**
 * Whether an `xy` reference run is one a Gauge takes: every point finite, x within channel 0's
 * scale and y within channel 1's, both ends included, and x never below the previous point's.
 */
export const reference_run_is_valid = (
    points: readonly BundlePointModel[],
    x_axis: Pick<BundleChannelModel, "minimum" | "maximum">,
    y_axis: Pick<BundleChannelModel, "minimum" | "maximum">
): boolean => {
    let previous: number | null = null;
    for (const point of points) {
        const x = f32(point.x);
        const y = f32(point.y);
        if (!Number.isFinite(x) || !Number.isFinite(y) ||
            !within(x, f32(x_axis.minimum), f32(x_axis.maximum)) ||
            !within(y, f32(y_axis.minimum), f32(y_axis.maximum)) ||
            (previous !== null && x < previous)) {
            return false;
        }
        previous = x;
    }
    return true;
};

/**
 * The first step 8 rule a channel breaks, or null: channel `channel` of a `kind` widget.
 * `channel_0` is a `columns` widget's channel 0 when it broke none, which its other channels
 * must match.
 */
export const channel_rule = (
    kind: number,
    channel: number,
    entry: BundleChannelModel,
    channel_0: BundleChannelModel | undefined
): [BundleRule, string] | null => {
    if (entry.signal_name === "") {
        return ["SIGNAL_NAME_REQUIRED", "a channel needs a signal name"];
    }
    if (entry.source_unit === "") {
        return ["SOURCE_UNIT_REQUIRED", "a channel needs the dictionary unit its conversion was written for"];
    }
    if (kind === W.lamp) {
        if (entry.source_unit !== "bool" || entry.unit !== 0 || NUMERIC_FIELDS.some((field) => is_set_float(entry[field])) ||
            entry.decimals !== 0 || OPTIONAL_FIELDS.some((field) => entry[field] !== null)) {
            return ["LAMP_CHANNEL_INVALID", "a lamp channel is a bool signal with no unit and no numeric field"];
        }
        // The rules below read numeric fields, which a lamp channel has none of.
        return null;
    }
    if (entry.unit === 0) {
        return ["DISPLAY_UNIT_REQUIRED", "a channel needs a display unit"];
    }
    if (!is_finite_f32(entry.gain) || f32(entry.gain) === 0 || !is_finite_f32(entry.offset)) {
        return ["CONVERSION_INVALID", "gain must be finite and not zero, offset finite"];
    }
    const low = f32(entry.minimum);
    const high = f32(entry.maximum);
    if (!Number.isFinite(low) || !Number.isFinite(high) || low >= high) {
        return ["SCALE_INVALID", "minimum and maximum must be finite, minimum below maximum"];
    }
    if (entry.decimals > FORMAT_2_RULES.max_decimals) {
        return ["DECIMALS_INVALID", `decimals ${String(entry.decimals)}`];
    }
    if (Math.max(formatted_width(low, entry.decimals), formatted_width(high, entry.decimals)) > FORMAT_2_RULES.max_value_chars) {
        return ["VALUE_TOO_WIDE", `the scale's widest value takes more than ${String(FORMAT_2_RULES.max_value_chars)} characters`];
    }
    const epsilon = f32(entry.dirty_epsilon);
    if (!Number.isFinite(epsilon) || epsilon < 0) {
        return ["DIRTY_EPSILON_INVALID", "dirty_epsilon must be finite and at least 0"];
    }
    for (const field of ["warn_lo", "warn_hi"] as const) {
        const value = entry[field];
        if (value === null) {
            continue;
        }
        if (!is_finite_f32(value) || !within(f32(value), low, high) || kind === W.gforce || (kind === W.columns && channel !== 0)) {
            return ["THRESHOLD_INVALID", `${field} is not finite, outside the scale, or on a channel that takes none`];
        }
    }
    if (entry.warn_lo !== null && entry.warn_hi !== null && f32(entry.warn_lo) >= f32(entry.warn_hi)) {
        return ["THRESHOLD_INVALID", "warn_lo is not below warn_hi"];
    }
    for (const [field, rule] of [["target", "TARGET_INVALID"], ["origin", "ORIGIN_INVALID"]] as const) {
        const value = entry[field];
        if (value === null) {
            continue;
        }
        if (!is_finite_f32(value) || !within(f32(value), low, high) || !kind_takes_target(kind)) {
            return [rule, `${field} is not finite, outside the scale, or on a kind that takes none`];
        }
    }
    if (kind === W.columns && channel !== 0 && channel_0 !== undefined) {
        const differs = (field: (typeof COLUMNS_SHARED)[number]): boolean => {
            const left = channel_0[field];
            const right = entry[field];
            // Every one is finite by now, and -0 equals +0, as the Gauge compares them.
            return typeof left === "number" && typeof right === "number" ? f32(left) !== f32(right) : left !== right;
        };
        if (COLUMNS_SHARED.some(differs)) {
            return ["COLUMNS_MISMATCH", "a columns channel differs from channel 0 in its unit, conversion or scale"];
        }
    }
    return null;
};

/**
 * What the compiler writes for a document's channel on a `kind` widget: the display unit as its
 * wire number, and on a `lamp` channel every numeric field unset (docs/14's producer rule), so a
 * lamp's scale in the document never reaches the wire. A unit the table lacks is written as 0,
 * which the document validator reports first as DISPLAY_UNIT_INVALID.
 */
export const channel_model_of = (kind: GaugeKind, channel: GaugeChannel): BundleChannelModel => {
    if (kind === "lamp") {
        return {
            label: channel.label,
            signal_name: channel.signal_name,
            source_unit: channel.source_unit,
            unit: 0,
            gain: 0,
            offset: 0,
            minimum: 0,
            maximum: 0,
            decimals: 0,
            dirty_epsilon: 0,
            warn_lo: null,
            warn_hi: null,
            target: null,
            origin: null
        };
    }
    return {
        label: channel.label,
        signal_name: channel.signal_name,
        source_unit: channel.source_unit,
        unit: channel.unit !== null && is_display_unit_id(channel.unit) ? WIRE_DISPLAY_UNIT[channel.unit] : 0,
        gain: channel.gain,
        offset: channel.offset,
        minimum: channel.scale.minimum,
        maximum: channel.scale.maximum,
        decimals: channel.scale.decimals,
        dirty_epsilon: channel.scale.dirty_epsilon,
        warn_lo: channel.warn_lo,
        warn_hi: channel.warn_hi,
        target: channel.target,
        origin: channel.origin
    };
};

/**
 * The channels a Gauge holding `model` shows as UNAVAILABLE against a dictionary's active
 * `signals`, as [view, widget, channel]: a name the dictionary does not hold (unknown or
 * retired), or a known signal of the wrong type or unit, whose gain is never applied (D-100).
 */
export const unavailable_channels = (model: DisplayBundleModel, signals: readonly SignalCatalogEntry[]): number[][] => {
    const signal_by_name = new Map(signals.map((signal) => [signal.name, signal] as const));
    const unavailable: number[][] = [];
    model.views.forEach((view, view_index) => {
        for (const item of owned_channels(view)) {
            const known = signal_by_name.get(item.entry.signal_name);
            if (known === undefined || known.type !== expected_type_for_kind(item.kind) || known.unit !== item.entry.source_unit) {
                unavailable.push([view_index, item.widget, item.channel]);
            }
        }
    });
    return unavailable;
};

/** The `human_detail` prefix a Gauge's refusal of this issue would carry. */
export const describe_bundle_issue = (issue: BundleIssue): string => {
    const indices = [
        issue.view === undefined ? "" : ` view ${String(issue.view)}`,
        issue.widget === undefined ? "" : ` widget ${String(issue.widget)}`,
        issue.channel === undefined ? "" : ` channel ${String(issue.channel)}`,
        issue.style === undefined ? "" : ` style ${String(issue.style)}`
    ].join("");
    return `${issue.rule}${indices}: ${issue.message}`;
};
