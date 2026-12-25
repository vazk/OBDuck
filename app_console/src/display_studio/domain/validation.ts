import { DISPLAY_DOCUMENT_FORMAT, type DisplayDocument, type GaugeKind, type SignalCatalogEntry } from "./model";
import { DISPLAY_PROFILES, type DisplayProfile } from "./profiles";

// D-067's bounds, which `schema/display.options` now states (D-094). `firmware_parity.test.ts`
// reads that file and the firmware headers and fails when either drifts from these.
export const FIRMWARE_LAYOUT_LIMITS = {
    // The options' max_size is one more: nanopb's and the C++ arrays' terminating NUL.
    signal_name_utf8_bytes: 39,
    expected_unit_utf8_bytes: 11,
    label_utf8_bytes: 15,
    view_name_utf8_bytes: 23,
    max_decimals: 6,
    max_widgets_per_view: 8,
    max_views_per_layout: 8,
    max_styles_per_layout: 16
} as const;

export type ValidationSeverity = "error" | "warning";

export type DisplayValidationIssueCode =
    | "FORMAT_UNSUPPORTED"
    | "REVISION_INVALID"
    | "ID_REQUIRED"
    | "NAME_REQUIRED"
    | "PROFILE_UNKNOWN"
    | "DEFAULT_VIEW_UNKNOWN"
    | "VIEW_REQUIRED"
    | "VIEW_LIMIT_EXCEEDED"
    | "VIEW_ID_DUPLICATE"
    | "VIEW_NAME_TOO_LONG"
    | "WIDGET_LIMIT_EXCEEDED"
    | "WIDGET_ID_DUPLICATE"
    | "WIDGET_KIND_UNSUPPORTED"
    | "STYLE_ID_DUPLICATE"
    | "STYLE_LIMIT_EXCEEDED"
    | "STYLE_UNKNOWN"
    | "STYLE_KIND_MISMATCH"
    | "COLOR_INVALID"
    | "SIGNAL_NAME_REQUIRED"
    | "SIGNAL_NAME_TOO_LONG"
    | "SIGNAL_NAME_INVALID"
    | "SIGNAL_UNKNOWN"
    | "SIGNAL_TYPE_MISMATCH"
    | "EXPECTED_UNIT_TOO_LONG"
    | "EXPECTED_UNIT_INVALID"
    | "EXPECTED_UNIT_MISMATCH"
    | "LABEL_TOO_LONG"
    | "LABEL_INVALID"
    | "VIEW_NAME_INVALID"
    | "SCALE_INVALID"
    | "DECIMALS_INVALID"
    | "DIRTY_EPSILON_INVALID"
    | "BOUNDS_INVALID"
    | "BOUNDS_OUTSIDE_PANEL";

export interface DisplayValidationIssue {
    severity: ValidationSeverity;
    code: DisplayValidationIssueCode;
    path: string;
    message: string;
}

export interface DisplayValidationOptions {
    signals?: readonly SignalCatalogEntry[];
    profiles?: Readonly<Record<string, DisplayProfile>>;
}

export interface DisplayValidationResult {
    valid: boolean;
    issues: readonly DisplayValidationIssue[];
}

// The text grammars of display bundle format 1 (D-094). A signal name is the dictionary's
// `<ident>` and an expected unit its `<unit>`: a name outside the grammar could never resolve,
// so the Gauge refuses it rather than degrading the widget. Labels and view names are printable
// ASCII, because format 1 carries no fonts (D-094 Q7).
export const SIGNAL_NAME_PATTERN = /^[a-z][a-z0-9_]*$/u;
export const EXPECTED_UNIT_PATTERN = /^[A-Za-z][A-Za-z0-9_]*$/u;
export const PRINTABLE_ASCII_PATTERN = /^[\x20-\x7e]*$/u;

const utf8_length = (value: string): number => new TextEncoder().encode(value).length;
const is_non_empty = (value: string): boolean => value.trim().length > 0;

// A bundle carries every scale value as binary32, and the Gauge checks the value it decodes, not
// the double the author typed. So these check `Math.fround(value)`: 1e39 rounds to Infinity, and
// 1.00000001 and 1.00000002 both round to 1, which the Gauge refuses as minimum >= maximum.
const as_binary32 = (value: number): number => Math.fround(value);
const is_finite_binary32 = (value: number): boolean => Number.isFinite(as_binary32(value));
const is_integer_in_range = (value: number, minimum: number, maximum: number): boolean =>
    Number.isInteger(value) && value >= minimum && value <= maximum;

const expected_signal_type = (kind: GaugeKind): SignalCatalogEntry["type"] =>
    kind === "lamp" ? "bool" : "f32";

const compiled_style_key = (style: DisplayDocument["styles"][number]): string =>
    JSON.stringify([
        style.kind,
        style.colors.background_rgb,
        style.colors.foreground_rgb,
        style.colors.accent_rgb,
        style.colors.muted_rgb,
        style.colors.warning_rgb
    ]);

export const validate_display_document = (
    document: DisplayDocument,
    options: DisplayValidationOptions = {}
): DisplayValidationResult => {
    const issues: DisplayValidationIssue[] = [];
    const profiles: Readonly<Record<string, DisplayProfile>> = options.profiles ?? DISPLAY_PROFILES;
    const profile = profiles[document.display_profile_id];
    const signal_by_name = new Map((options.signals ?? []).map((signal) => [signal.name, signal]));

    const add = (
        severity: ValidationSeverity,
        code: DisplayValidationIssueCode,
        path: string,
        message: string
    ): void => {
        issues.push({ severity, code, path, message });
    };

    if (document.format !== DISPLAY_DOCUMENT_FORMAT) {
        add("error", "FORMAT_UNSUPPORTED", "/format", `Unsupported document format '${String(document.format)}'.`);
    }
    if (!Number.isSafeInteger(document.revision) || document.revision < 1) {
        add("error", "REVISION_INVALID", "/revision", "Revision must be a positive safe integer.");
    }
    if (!is_non_empty(document.id)) {
        add("error", "ID_REQUIRED", "/id", "Display document ID is required.");
    }
    if (!is_non_empty(document.name)) {
        add("error", "NAME_REQUIRED", "/name", "Display document name is required.");
    }
    if (profile === undefined) {
        add(
            "error",
            "PROFILE_UNKNOWN",
            "/display_profile_id",
            `Unknown display profile '${document.display_profile_id}'.`
        );
    }

    const styles_by_id = new Map<string, DisplayDocument["styles"][number]>();
    document.styles.forEach((style, style_index) => {
        const path = `/styles/${String(style_index)}`;
        if (!is_non_empty(style.id)) {
            add("error", "ID_REQUIRED", `${path}/id`, "Style ID is required.");
        } else if (styles_by_id.has(style.id)) {
            add("error", "STYLE_ID_DUPLICATE", `${path}/id`, `Style ID '${style.id}' is duplicated.`);
        } else {
            styles_by_id.set(style.id, style);
        }
        if (!is_non_empty(style.name)) {
            add("error", "NAME_REQUIRED", `${path}/name`, "Style name is required.");
        }
        for (const [color_name, color] of Object.entries(style.colors)) {
            if (!is_integer_in_range(color, 0, 0xffffff)) {
                add(
                    "error",
                    "COLOR_INVALID",
                    `${path}/colors/${color_name}`,
                    "Colors must be 24-bit RGB integers."
                );
            }
        }
    });

    if (document.views.length === 0) {
        add("error", "VIEW_REQUIRED", "/views", "At least one view is required.");
    }
    if (document.views.length > FIRMWARE_LAYOUT_LIMITS.max_views_per_layout) {
        add(
            "error",
            "VIEW_LIMIT_EXCEEDED",
            "/views",
            `Firmware supports at most ${String(FIRMWARE_LAYOUT_LIMITS.max_views_per_layout)} views per layout.`
        );
    }

    const view_ids = new Set<string>();
    const widget_ids = new Set<string>();
    const used_compiled_style_keys = new Set<string>();
    document.views.forEach((view, view_index) => {
        const path = `/views/${String(view_index)}`;
        if (!is_non_empty(view.id)) {
            add("error", "ID_REQUIRED", `${path}/id`, "View ID is required.");
        } else if (view_ids.has(view.id)) {
            add("error", "VIEW_ID_DUPLICATE", `${path}/id`, `View ID '${view.id}' is duplicated.`);
        } else {
            view_ids.add(view.id);
        }
        if (!is_non_empty(view.name)) {
            add("error", "NAME_REQUIRED", `${path}/name`, "View name is required.");
        }
        if (utf8_length(view.name) > FIRMWARE_LAYOUT_LIMITS.view_name_utf8_bytes) {
            add(
                "error",
                "VIEW_NAME_TOO_LONG",
                `${path}/name`,
                `View names may use at most ${String(FIRMWARE_LAYOUT_LIMITS.view_name_utf8_bytes)} UTF-8 bytes.`
            );
        }
        if (!PRINTABLE_ASCII_PATTERN.test(view.name)) {
            add(
                "error",
                "VIEW_NAME_INVALID",
                `${path}/name`,
                "View names may use only printable ASCII characters; the Gauge has no other glyphs."
            );
        }
        if (profile !== undefined && view.widgets.length > profile.max_widgets_per_view) {
            add(
                "error",
                "WIDGET_LIMIT_EXCEEDED",
                `${path}/widgets`,
                `Profile '${profile.id}' supports at most ${String(profile.max_widgets_per_view)} widgets per view.`
            );
        }

        view.widgets.forEach((widget, widget_index) => {
            const widget_path = `${path}/widgets/${String(widget_index)}`;
            if (!is_non_empty(widget.id)) {
                add("error", "ID_REQUIRED", `${widget_path}/id`, "Widget ID is required.");
            } else if (widget_ids.has(widget.id)) {
                add(
                    "error",
                    "WIDGET_ID_DUPLICATE",
                    `${widget_path}/id`,
                    `Widget ID '${widget.id}' is duplicated.`
                );
            } else {
                widget_ids.add(widget.id);
            }

            if (profile !== undefined && !profile.supported_widget_kinds.includes(widget.kind)) {
                add(
                    "error",
                    "WIDGET_KIND_UNSUPPORTED",
                    `${widget_path}/kind`,
                    `Widget kind '${widget.kind}' is not supported by profile '${profile.id}'.`
                );
            }

            const style = styles_by_id.get(widget.style_id);
            if (style === undefined) {
                add(
                    "error",
                    "STYLE_UNKNOWN",
                    `${widget_path}/style_id`,
                    `Unknown style '${widget.style_id}'.`
                );
            } else if (style.kind !== widget.kind) {
                add(
                    "error",
                    "STYLE_KIND_MISMATCH",
                    `${widget_path}/style_id`,
                    `Style '${style.id}' is for ${style.kind} widgets, not ${widget.kind} widgets.`
                );
            } else {
                used_compiled_style_keys.add(compiled_style_key(style));
            }

            if (!is_non_empty(widget.signal.signal_name)) {
                add("error", "SIGNAL_NAME_REQUIRED", `${widget_path}/signal/signal_name`, "Signal name is required.");
            }
            if (utf8_length(widget.signal.signal_name) > FIRMWARE_LAYOUT_LIMITS.signal_name_utf8_bytes) {
                add(
                    "error",
                    "SIGNAL_NAME_TOO_LONG",
                    `${widget_path}/signal/signal_name`,
                    `Signal names may use at most ${String(FIRMWARE_LAYOUT_LIMITS.signal_name_utf8_bytes)} UTF-8 bytes.`
                );
            }
            if (widget.signal.signal_name !== "" && !SIGNAL_NAME_PATTERN.test(widget.signal.signal_name)) {
                add(
                    "error",
                    "SIGNAL_NAME_INVALID",
                    `${widget_path}/signal/signal_name`,
                    "Signal names are lower-case: a letter, then letters, digits or underscores."
                );
            }
            if (utf8_length(widget.signal.expected_unit) > FIRMWARE_LAYOUT_LIMITS.expected_unit_utf8_bytes) {
                add(
                    "error",
                    "EXPECTED_UNIT_TOO_LONG",
                    `${widget_path}/signal/expected_unit`,
                    `Expected units may use at most ${String(FIRMWARE_LAYOUT_LIMITS.expected_unit_utf8_bytes)} UTF-8 bytes.`
                );
            }
            if (widget.signal.expected_unit !== "" && !EXPECTED_UNIT_PATTERN.test(widget.signal.expected_unit)) {
                add(
                    "error",
                    "EXPECTED_UNIT_INVALID",
                    `${widget_path}/signal/expected_unit`,
                    "Expected units are empty, or a letter followed by letters, digits or underscores."
                );
            }
            if (utf8_length(widget.label) > FIRMWARE_LAYOUT_LIMITS.label_utf8_bytes) {
                add(
                    "error",
                    "LABEL_TOO_LONG",
                    `${widget_path}/label`,
                    `Labels may use at most ${String(FIRMWARE_LAYOUT_LIMITS.label_utf8_bytes)} UTF-8 bytes.`
                );
            }
            if (!PRINTABLE_ASCII_PATTERN.test(widget.label)) {
                add(
                    "error",
                    "LABEL_INVALID",
                    `${widget_path}/label`,
                    "Labels may use only printable ASCII characters; the Gauge has no other glyphs."
                );
            }

            const signal = signal_by_name.get(widget.signal.signal_name);
            if (options.signals !== undefined && signal === undefined && is_non_empty(widget.signal.signal_name)) {
                add(
                    "warning",
                    "SIGNAL_UNKNOWN",
                    `${widget_path}/signal/signal_name`,
                    `Signal '${widget.signal.signal_name}' is not present in the selected dictionary.`
                );
            }
            if (signal !== undefined) {
                const expected_type = expected_signal_type(widget.kind);
                if (signal.type !== expected_type) {
                    add(
                        "error",
                        "SIGNAL_TYPE_MISMATCH",
                        `${widget_path}/signal/signal_name`,
                        `${widget.kind} widgets require ${expected_type} signals; '${signal.name}' is ${signal.type}.`
                    );
                }
                if (widget.signal.expected_unit !== "" && widget.signal.expected_unit !== signal.unit) {
                    add(
                        "error",
                        "EXPECTED_UNIT_MISMATCH",
                        `${widget_path}/signal/expected_unit`,
                        `Expected '${widget.signal.expected_unit}' but '${signal.name}' uses '${signal.unit}'.`
                    );
                }
            }

            if (
                !is_finite_binary32(widget.scale.minimum) ||
                !is_finite_binary32(widget.scale.maximum) ||
                as_binary32(widget.scale.minimum) >= as_binary32(widget.scale.maximum)
            ) {
                add(
                    "error",
                    "SCALE_INVALID",
                    `${widget_path}/scale`,
                    "Scale minimum and maximum must be finite 32-bit floats, with minimum less than maximum once rounded."
                );
            }
            if (!is_integer_in_range(widget.scale.decimals, 0, FIRMWARE_LAYOUT_LIMITS.max_decimals)) {
                add(
                    "error",
                    "DECIMALS_INVALID",
                    `${widget_path}/scale/decimals`,
                    `Decimals must be an integer from 0 to ${String(FIRMWARE_LAYOUT_LIMITS.max_decimals)}.`
                );
            }
            if (!is_finite_binary32(widget.scale.dirty_epsilon) || as_binary32(widget.scale.dirty_epsilon) < 0) {
                add(
                    "error",
                    "DIRTY_EPSILON_INVALID",
                    `${widget_path}/scale/dirty_epsilon`,
                    "Dirty epsilon must be a finite non-negative 32-bit float."
                );
            }

            const bounds = widget.bounds;
            const bounds_are_integers = [bounds.x, bounds.y, bounds.width, bounds.height].every(Number.isInteger);
            if (!bounds_are_integers || bounds.width <= 0 || bounds.height <= 0 || bounds.x < 0 || bounds.y < 0) {
                add(
                    "error",
                    "BOUNDS_INVALID",
                    `${widget_path}/bounds`,
                    "Bounds must be non-negative integer coordinates with positive integer dimensions."
                );
            } else if (
                profile !== undefined &&
                (bounds.x + bounds.width > profile.width_px || bounds.y + bounds.height > profile.height_px)
            ) {
                add(
                    "error",
                    "BOUNDS_OUTSIDE_PANEL",
                    `${widget_path}/bounds`,
                    `Bounds exceed the ${String(profile.width_px)} x ${String(profile.height_px)} panel.`
                );
            }
        });
    });

    if (used_compiled_style_keys.size > FIRMWARE_LAYOUT_LIMITS.max_styles_per_layout) {
        add(
            "error",
            "STYLE_LIMIT_EXCEEDED",
            "/styles",
            `Firmware supports at most ${String(FIRMWARE_LAYOUT_LIMITS.max_styles_per_layout)} compiled styles.`
        );
    }

    if (document.views.length > 0 && !view_ids.has(document.default_view_id)) {
        add(
            "error",
            "DEFAULT_VIEW_UNKNOWN",
            "/default_view_id",
            `Default view '${document.default_view_id}' does not exist.`
        );
    }

    return {
        valid: !issues.some((issue) => issue.severity === "error"),
        issues
    };
};
