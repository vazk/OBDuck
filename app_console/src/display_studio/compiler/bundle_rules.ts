// Display bundle format 1 as data, and the rules a Gauge holds it to (D-094).
//
// `DisplayBundleModel` is `obduck.display.DisplayBundle` field for field: enums as their wire
// numbers, a submessage the sender omits as null. It is what `encode.ts` writes, and what the
// class 14 vectors call a model. It is not the authoring document: the compiler produces one from
// a document, and nothing in a model is editor metadata.
//
// `validate_bundle_model()` is the producer's half of docs/14 § "What makes a bundle invalid".
// The Console refuses, before a transfer starts, anything a Gauge would refuse, so it checks the
// same rules in the same order and reports them by the firmware's rule names. It reports every
// issue, in that order, so the first is the rule the Gauge would name. Envelope rules that need a
// device (another device, hardware, panel or dictionary, and step 9's signal checks) run only when
// the caller says what the device is; the install session does, at the desk, from the device's
// own Hello, GetStatus and GetObjectStatus.

import type { GaugeColors, GaugeScale, PixelBounds, SignalBinding, SignalCatalogEntry } from "../domain/model";
import { DISPLAY_PROFILES, type DisplayProfile, get_display_profile_for_wire } from "../domain/profiles";
import {
    EXPECTED_UNIT_PATTERN,
    FIRMWARE_LAYOUT_LIMITS,
    PRINTABLE_ASCII_PATTERN,
    SIGNAL_NAME_PATTERN
} from "../domain/validation";

export const DISPLAY_BUNDLE_FORMAT_VERSION = 1;

/** `obduck.display.WidgetKind`. A style's kind uses the same enum. */
export const WIRE_WIDGET_KIND = {
    UNSPECIFIED: 0,
    DIAL: 1,
    NUMBER: 2,
    BAR: 3,
    LAMP: 4
} as const;

/** Bounds from `schema/display.options` that `FIRMWARE_LAYOUT_LIMITS` does not already state. */
export const BUNDLE_BOUNDS = {
    DEVICE_ID_BYTES: 16,
    HARDWARE_CHARS: 32,
    SHA256_BYTES: 32,
    MAX_COLOR: 0xffffff,
    /** The model's narrow fields, checked before narrowing (D-094 step 6). */
    MAX_INDEX: 255,
    MAX_DECIMALS_FIELD: 255,
    MAX_COORDINATE: 32767,
    MAX_EXTENT: 65535
} as const;

const MAX_UINT32 = 0xffffffff;

export interface BundleStyleModel {
    kind: number;
    colors: GaugeColors | null;
}

export interface BundleWidgetModel {
    kind: number;
    style_index: number;
    label: string;
    signal: SignalBinding | null;
    scale: GaugeScale | null;
    bounds: PixelBounds | null;
}

export interface BundleViewModel {
    name: string;
    widgets: readonly BundleWidgetModel[];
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
    | "STYLE_KIND_INVALID"
    | "STYLE_COLOR_INVALID"
    | "DEFAULT_VIEW_OUT_OF_RANGE"
    | "WIDGET_KIND_INVALID"
    | "STYLE_REFERENCE_OUT_OF_RANGE"
    | "DECIMALS_INVALID"
    | "BOUNDS_INVALID"
    | "VIEW_REQUIRED"
    | "VIEW_NAME_REQUIRED"
    | "STYLE_KIND_MISMATCH"
    | "SIGNAL_NAME_REQUIRED"
    | "SCALE_INVALID"
    | "DIRTY_EPSILON_INVALID"
    | "BOUNDS_OUTSIDE_PANEL"
    | "SIGNAL_NAME_INVALID"
    | "EXPECTED_UNIT_INVALID"
    | "LABEL_INVALID"
    | "VIEW_NAME_INVALID"
    | "HARDWARE_INVALID"
    | "SIGNAL_TYPE_MISMATCH"
    | "EXPECTED_UNIT_MISMATCH";

export interface BundleIssue {
    rule: BundleRule;
    /** The indices the rule concerns, as a Gauge names them. Absent when it names none. */
    view?: number;
    widget?: number;
    style?: number;
    message: string;
}

/** The device a bundle is checked against. */
export interface BundleDevice {
    device_id: Uint8Array;
    hardware: string;
}

/** What only an install checks (D-094 steps 3, 4 and 9). */
export interface BundleInstallTarget {
    /** The panel the Gauge identified at boot, as `GetObjectStatus.display.display_profile`. */
    display_profile: number;
    /** The SHA-256 of the Gauge's provisioned dictionary. */
    dictionary_sha256: Uint8Array;
    /** The active signals of that dictionary. A retired or unknown name degrades one widget. */
    signals: readonly SignalCatalogEntry[];
}

export interface BundleValidationOptions {
    device?: BundleDevice;
    install?: BundleInstallTarget;
    profiles?: Readonly<Record<string, DisplayProfile>>;
}

const utf8_length = (value: string): number => new TextEncoder().encode(value).length;

const same_bytes = (left: Uint8Array, right: Uint8Array): boolean =>
    left.length === right.length && left.every((byte, index) => byte === right[index]);

const is_uint32 = (value: number): boolean => Number.isInteger(value) && value >= 0 && value <= MAX_UINT32;

const is_known_kind = (kind: number): boolean => kind >= WIRE_WIDGET_KIND.DIAL && kind <= WIRE_WIDGET_KIND.LAMP;

const expected_type_for_kind = (kind: number): SignalCatalogEntry["type"] =>
    kind === WIRE_WIDGET_KIND.LAMP ? "bool" : "f32";

const COLOR_ROLES = ["background_rgb", "foreground_rgb", "accent_rgb", "muted_rgb", "warning_rgb"] as const;

/** Step 1: what nanopb could not decode within `display.options`, stated over a model. */
const decode_issues = (model: DisplayBundleModel): BundleIssue[] => {
    const issues: BundleIssue[] = [];
    const add = (message: string): void => {
        issues.push({ rule: "DECODE_FAILED", message });
    };
    const integers: [number, string][] = [
        [model.format_version, "format_version"],
        [model.display_profile, "display_profile"],
        [model.default_view_index, "default_view_index"]
    ];
    if (model.target_device_id.length > BUNDLE_BOUNDS.DEVICE_ID_BYTES) {
        add(`target_device_id is longer than ${String(BUNDLE_BOUNDS.DEVICE_ID_BYTES)} bytes`);
    }
    if (utf8_length(model.target_hardware) > BUNDLE_BOUNDS.HARDWARE_CHARS) {
        add(`target_hardware is longer than ${String(BUNDLE_BOUNDS.HARDWARE_CHARS)} bytes`);
    }
    if (model.dictionary_sha256.length > BUNDLE_BOUNDS.SHA256_BYTES) {
        add(`dictionary_sha256 is longer than ${String(BUNDLE_BOUNDS.SHA256_BYTES)} bytes`);
    }
    if (model.styles.length > FIRMWARE_LAYOUT_LIMITS.max_styles_per_layout) {
        add(`more than ${String(FIRMWARE_LAYOUT_LIMITS.max_styles_per_layout)} styles`);
    }
    if (model.views.length > FIRMWARE_LAYOUT_LIMITS.max_views_per_layout) {
        add(`more than ${String(FIRMWARE_LAYOUT_LIMITS.max_views_per_layout)} views`);
    }
    model.styles.forEach((style, style_index) => {
        integers.push([style.kind, `styles[${String(style_index)}].kind`]);
        for (const role of COLOR_ROLES) {
            if (style.colors !== null) {
                integers.push([style.colors[role], `styles[${String(style_index)}].colors.${role}`]);
            }
        }
    });
    model.views.forEach((view, view_index) => {
        const at = `views[${String(view_index)}]`;
        if (utf8_length(view.name) > FIRMWARE_LAYOUT_LIMITS.view_name_utf8_bytes) {
            add(`${at}.name is longer than ${String(FIRMWARE_LAYOUT_LIMITS.view_name_utf8_bytes)} bytes`);
        }
        if (view.widgets.length > FIRMWARE_LAYOUT_LIMITS.max_widgets_per_view) {
            add(`${at} holds more than ${String(FIRMWARE_LAYOUT_LIMITS.max_widgets_per_view)} widgets`);
        }
        view.widgets.forEach((widget, widget_index) => {
            const where = `${at}.widgets[${String(widget_index)}]`;
            integers.push([widget.kind, `${where}.kind`], [widget.style_index, `${where}.style_index`]);
            if (utf8_length(widget.label) > FIRMWARE_LAYOUT_LIMITS.label_utf8_bytes) {
                add(`${where}.label is longer than ${String(FIRMWARE_LAYOUT_LIMITS.label_utf8_bytes)} bytes`);
            }
            if (widget.signal !== null) {
                if (utf8_length(widget.signal.signal_name) > FIRMWARE_LAYOUT_LIMITS.signal_name_utf8_bytes) {
                    add(`${where}.signal_name is longer than ${String(FIRMWARE_LAYOUT_LIMITS.signal_name_utf8_bytes)} bytes`);
                }
                if (utf8_length(widget.signal.expected_unit) > FIRMWARE_LAYOUT_LIMITS.expected_unit_utf8_bytes) {
                    add(`${where}.expected_unit is longer than ${String(FIRMWARE_LAYOUT_LIMITS.expected_unit_utf8_bytes)} bytes`);
                }
            }
            if (widget.scale !== null) {
                integers.push([widget.scale.decimals, `${where}.decimals`]);
            }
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
    if (model.target_device_id.length !== BUNDLE_BOUNDS.DEVICE_ID_BYTES || model.target_device_id.every((byte) => byte === 0)) {
        add("ID_INVALID", "target_device_id must be 16 bytes, not all zero");
    }
    if (model.dictionary_sha256.length !== BUNDLE_BOUNDS.SHA256_BYTES) {
        add("ID_INVALID", "dictionary_sha256 must be 32 bytes");
    }
    if (options.device !== undefined && !same_bytes(model.target_device_id, options.device.device_id)) {
        add("DEVICE_MISMATCH", "the bundle targets another device");
    }
    if (options.device !== undefined && model.target_hardware !== options.device.hardware) {
        add("HARDWARE_MISMATCH", `the bundle targets hardware '${model.target_hardware}', not '${options.device.hardware}'`);
    }
    const profile = get_display_profile_for_wire(model.display_profile, profiles);
    if (profile === undefined) {
        add("PROFILE_UNKNOWN", `display profile ${String(model.display_profile)} is not one this format knows`);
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

    // 5. A required submessage: the styles, then the views and widgets.
    const before_structure = issues.length;
    model.styles.forEach((style, style_index) => {
        if (style.colors === null) {
            add("FIELD_MISSING", "a style has no colors", { style: style_index });
        }
    });
    model.views.forEach((view, view_index) => {
        view.widgets.forEach((widget, widget_index) => {
            if (widget.signal === null || widget.scale === null || widget.bounds === null) {
                add("FIELD_MISSING", "a widget lacks its signal, scale or bounds", { view: view_index, widget: widget_index });
            }
        });
    });

    // 6. A value out of range before narrowing into the model.
    model.styles.forEach((style, style_index) => {
        if (!is_known_kind(style.kind)) {
            add("STYLE_KIND_INVALID", `style kind ${String(style.kind)}`, { style: style_index });
        }
        if (style.colors !== null && COLOR_ROLES.some((role) => (style.colors?.[role] ?? 0) > BUNDLE_BOUNDS.MAX_COLOR)) {
            add("STYLE_COLOR_INVALID", "a colour above 0xFFFFFF", { style: style_index });
        }
    });
    if (model.default_view_index > BUNDLE_BOUNDS.MAX_INDEX) {
        add("DEFAULT_VIEW_OUT_OF_RANGE", `default view ${String(model.default_view_index)} does not fit the model`);
    }
    model.views.forEach((view, view_index) => {
        view.widgets.forEach((widget, widget_index) => {
            const at = { view: view_index, widget: widget_index };
            if (!is_known_kind(widget.kind)) {
                add("WIDGET_KIND_INVALID", `widget kind ${String(widget.kind)}`, at);
            }
            if (widget.style_index > BUNDLE_BOUNDS.MAX_INDEX) {
                add("STYLE_REFERENCE_OUT_OF_RANGE", `style index ${String(widget.style_index)} does not fit the model`, at);
            }
            if (widget.scale !== null && widget.scale.decimals > BUNDLE_BOUNDS.MAX_DECIMALS_FIELD) {
                add("DECIMALS_INVALID", `decimals ${String(widget.scale.decimals)} do not fit the model`, at);
            }
            const bounds = widget.bounds;
            if (bounds !== null && (bounds.x > BUNDLE_BOUNDS.MAX_COORDINATE || bounds.y > BUNDLE_BOUNDS.MAX_COORDINATE ||
                bounds.width > BUNDLE_BOUNDS.MAX_EXTENT || bounds.height > BUNDLE_BOUNDS.MAX_EXTENT)) {
                add("BOUNDS_INVALID", "a rectangle does not fit the model's int16 and uint16 fields", at);
            }
        });
    });
    if (issues.length > before_structure) {
        // What follows assumes every submessage is present and every value narrowed.
        return issues;
    }

    // 7. validate_layout(), in its own order, without its dictionary check.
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
            const style = model.styles[widget.style_index];
            if (style === undefined) {
                add("STYLE_REFERENCE_OUT_OF_RANGE", `style ${String(widget.style_index)} of ${String(model.styles.length)}`,
                    { ...at, style: widget.style_index });
                return;
            }
            if (style.kind !== widget.kind) {
                add("STYLE_KIND_MISMATCH", "the widget's style is for another kind", { ...at, style: widget.style_index });
                return;
            }
            // Step 5 has guaranteed these.
            const signal = widget.signal as SignalBinding;
            const scale = widget.scale as GaugeScale;
            const bounds = widget.bounds as PixelBounds;
            if (signal.signal_name === "") {
                add("SIGNAL_NAME_REQUIRED", "a widget needs a signal name", at);
                return;
            }
            // The Gauge holds binary32 values; so does this check.
            const minimum = Math.fround(scale.minimum);
            const maximum = Math.fround(scale.maximum);
            if (!Number.isFinite(minimum) || !Number.isFinite(maximum) || minimum >= maximum) {
                add("SCALE_INVALID", "minimum and maximum must be finite, minimum below maximum", at);
                return;
            }
            if (scale.decimals > FIRMWARE_LAYOUT_LIMITS.max_decimals) {
                add("DECIMALS_INVALID", `decimals ${String(scale.decimals)}`, at);
                return;
            }
            const epsilon = Math.fround(scale.dirty_epsilon);
            if (!Number.isFinite(epsilon) || epsilon < 0) {
                add("DIRTY_EPSILON_INVALID", "dirty_epsilon must be finite and at least 0", at);
                return;
            }
            if (bounds.width === 0 || bounds.height === 0) {
                add("BOUNDS_INVALID", "width and height must be at least 1", at);
                return;
            }
            if (profile !== undefined &&
                (bounds.x + bounds.width > profile.width_px || bounds.y + bounds.height > profile.height_px)) {
                add("BOUNDS_OUTSIDE_PANEL", `outside the ${String(profile.width_px)} x ${String(profile.height_px)} panel`, at);
            }
        });
    });

    // 8. The text grammars, rule by rule.
    const each_widget = (visit: (widget: BundleWidgetModel, at: { view: number; widget: number }) => void): void => {
        model.views.forEach((view, view_index) => {
            view.widgets.forEach((widget, widget_index) => visit(widget, { view: view_index, widget: widget_index }));
        });
    };
    each_widget((widget, at) => {
        if (widget.signal !== null && widget.signal.signal_name !== "" && !SIGNAL_NAME_PATTERN.test(widget.signal.signal_name)) {
            add("SIGNAL_NAME_INVALID", `'${widget.signal.signal_name}' is not a dictionary name`, at);
        }
    });
    each_widget((widget, at) => {
        if (widget.signal !== null && widget.signal.expected_unit !== "" && !EXPECTED_UNIT_PATTERN.test(widget.signal.expected_unit)) {
            add("EXPECTED_UNIT_INVALID", `'${widget.signal.expected_unit}' is not a dictionary unit`, at);
        }
    });
    each_widget((widget, at) => {
        if (!PRINTABLE_ASCII_PATTERN.test(widget.label)) {
            add("LABEL_INVALID", "a label holds a character outside printable ASCII", at);
        }
    });
    model.views.forEach((view, view_index) => {
        if (!PRINTABLE_ASCII_PATTERN.test(view.name)) {
            add("VIEW_NAME_INVALID", "a view name holds a character outside printable ASCII", { view: view_index });
        }
    });
    if (model.target_hardware === "" || !PRINTABLE_ASCII_PATTERN.test(model.target_hardware)) {
        add("HARDWARE_INVALID", "target_hardware must be 1 to 32 printable ASCII characters");
    }

    // 9. At install, a known active signal of the wrong type or unit.
    const install = options.install;
    if (install !== undefined) {
        const signal_by_name = new Map(install.signals.map((signal) => [signal.name, signal] as const));
        each_widget((widget, at) => {
            const known = widget.signal === null ? undefined : signal_by_name.get(widget.signal.signal_name);
            if (known === undefined || widget.signal === null) {
                return;
            }
            if (known.type !== expected_type_for_kind(widget.kind)) {
                add("SIGNAL_TYPE_MISMATCH", `'${known.name}' is ${known.type}`, at);
            } else if (widget.signal.expected_unit !== "" && widget.signal.expected_unit !== known.unit) {
                add("EXPECTED_UNIT_MISMATCH", `'${known.name}' is in ${known.unit}`, at);
            }
        });
    }
    return issues;
};

/** The `human_detail` prefix a Gauge's refusal of this issue would carry. */
export const describe_bundle_issue = (issue: BundleIssue): string => {
    const indices = [
        issue.view === undefined ? "" : ` view ${String(issue.view)}`,
        issue.widget === undefined ? "" : ` widget ${String(issue.widget)}`,
        issue.style === undefined ? "" : ` style ${String(issue.style)}`
    ].join("");
    return `${issue.rule}${indices}: ${issue.message}`;
};
