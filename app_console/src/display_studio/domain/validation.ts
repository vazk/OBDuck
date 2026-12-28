// The document validator: what the editor shows, and what a document must pass to compile.
//
// It holds a document to display bundle format 2's rules (docs/14 § "Display bundle format 2 —
// candidate", D-100) in the list's order, as far as a document can break them, with the same rule
// names, and adds the authoring rules a bundle has no field for (IDs, names, references by ID).
// It reports every issue, where a Gauge reports the first. A channel's, widget's and text rules
// are `compiler/bundle_rules.ts`'s own, applied to what the compiler would write, so the two
// validators cannot disagree about them; the compiler then checks the bundle it encodes once more
// against those rules before anything is sent.
//
// The order: the document's own fields; then docs/14's steps, each over the styles, then the
// views in order, each view's widgets in order and each widget's channels in order: 1, the bounds
// display.options sets; 6, values a Gauge must have (style, font, kind, unit); 7, the structure;
// 8, each channel; 9, each widget; 10, the text grammars; 11, against the dictionary, when one is
// given. Steps 2 to 5 are the envelope and the required submessages, which a document cannot
// break: the compiler writes them.

import {
    channel_model_of,
    channel_rule,
    CHANNEL_COUNT_BY_KIND,
    expected_type_for_kind,
    FORMAT_2_LIMITS,
    FORMAT_2_RULES,
    format_2_panel,
    param_is_valid,
    PRINTABLE_ASCII_PATTERN,
    reference_run_is_valid,
    SIGNAL_NAME_PATTERN,
    SOURCE_UNIT_PATTERN,
    variant_is_valid,
    type BundleChannelModel
} from "../compiler/bundle_rules";
import {
    is_display_unit_id,
    is_gauge_kind,
    is_gauge_style_id,
    is_value_font_id,
    WIRE_WIDGET_KIND_V2
} from "./gauge_enums";
import {
    DISPLAY_DOCUMENT_FORMAT,
    type DisplayDocument,
    type GaugeStyle,
    type SignalCatalogEntry
} from "./model";
import { DISPLAY_PROFILES, type DisplayProfile } from "./profiles";

export { PRINTABLE_ASCII_PATTERN, SIGNAL_NAME_PATTERN, SOURCE_UNIT_PATTERN } from "../compiler/bundle_rules";

export type ValidationSeverity = "error" | "warning";

export type DisplayValidationIssueCode =
    // The document's own fields.
    | "FORMAT_UNSUPPORTED"
    | "REVISION_INVALID"
    | "ID_REQUIRED"
    | "NAME_REQUIRED"
    | "PROFILE_UNKNOWN"
    // 1. The bounds display.options sets.
    | "VIEW_LIMIT_EXCEEDED"
    | "STYLE_LIMIT_EXCEEDED"
    | "WIDGET_LIMIT_EXCEEDED"
    | "CHANNEL_LIMIT_EXCEEDED"
    | "REFERENCE_POINT_LIMIT_EXCEEDED"
    | "VIEW_NAME_TOO_LONG"
    | "LABEL_TOO_LONG"
    | "SIGNAL_NAME_TOO_LONG"
    | "SOURCE_UNIT_TOO_LONG"
    // 6. Values a Gauge must have.
    | "STYLE_UNSUPPORTED"
    | "VALUE_FONT_UNSUPPORTED"
    | "STYLE_COLOR_INVALID"
    | "WIDGET_KIND_INVALID"
    | "WIDGET_KIND_UNSUPPORTED"
    | "DISPLAY_UNIT_INVALID"
    // 7. The structure, and references by ID.
    | "VIEW_REQUIRED"
    | "DEFAULT_VIEW_UNKNOWN"
    | "VIEW_ID_DUPLICATE"
    | "VIEW_NAME_REQUIRED"
    | "STYLE_ID_DUPLICATE"
    | "WIDGET_ID_DUPLICATE"
    | "STYLE_UNKNOWN"
    | "CHANNEL_COUNT_INVALID"
    | "REFERENCE_COUNT_INVALID"
    | "BOUNDS_INVALID"
    | "BOUNDS_OUTSIDE_PANEL"
    // 8. Each channel.
    | "SIGNAL_NAME_REQUIRED"
    | "SOURCE_UNIT_REQUIRED"
    | "LAMP_CHANNEL_INVALID"
    | "DISPLAY_UNIT_REQUIRED"
    | "CONVERSION_INVALID"
    | "SCALE_INVALID"
    | "DECIMALS_INVALID"
    | "VALUE_TOO_WIDE"
    | "DIRTY_EPSILON_INVALID"
    | "THRESHOLD_INVALID"
    | "TARGET_INVALID"
    | "ORIGIN_INVALID"
    | "COLUMNS_MISMATCH"
    // 9. Each widget.
    | "VARIANT_INVALID"
    | "PARAM_INVALID"
    | "REFERENCE_RUN_INVALID"
    // 10. The text grammars.
    | "SIGNAL_NAME_INVALID"
    | "SOURCE_UNIT_INVALID"
    | "LABEL_INVALID"
    | "VIEW_NAME_INVALID"
    // 11. The dictionary.
    | "SIGNAL_UNKNOWN"
    | "SIGNAL_TYPE_MISMATCH"
    | "SOURCE_UNIT_MISMATCH";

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

const utf8_length = (value: string): number => new TextEncoder().encode(value).length;
const is_non_empty = (value: string): boolean => value.trim().length > 0;
const is_integer_in_range = (value: number, minimum: number, maximum: number): boolean =>
    Number.isInteger(value) && value >= minimum && value <= maximum;

/** What makes two style records one compiled style: everything the bundle carries of them. */
export const compiled_style_key = (style: GaugeStyle): string =>
    JSON.stringify([
        style.gauge_style,
        style.font_id,
        style.light_face,
        style.colors.background_rgb,
        style.colors.foreground_rgb,
        style.colors.accent_rgb,
        style.colors.muted_rgb,
        style.colors.warning_rgb,
        style.colors.track_rgb,
        style.colors.accent2_rgb
    ]);

const COLOR_ROLES = [
    "background_rgb",
    "foreground_rgb",
    "accent_rgb",
    "muted_rgb",
    "warning_rgb",
    "track_rgb",
    "accent2_rgb"
] as const;

export const validate_display_document = (
    document: DisplayDocument,
    options: DisplayValidationOptions = {}
): DisplayValidationResult => {
    const issues: DisplayValidationIssue[] = [];
    const profiles: Readonly<Record<string, DisplayProfile>> = options.profiles ?? DISPLAY_PROFILES;
    const profile = profiles[document.display_profile_id];
    const panel = profile === undefined ? undefined : format_2_panel(profile.wire_profile, profiles);
    const signal_by_name = new Map((options.signals ?? []).map((signal) => [signal.name, signal]));
    const L = FORMAT_2_LIMITS;

    const add = (
        severity: ValidationSeverity,
        code: DisplayValidationIssueCode,
        path: string,
        message: string
    ): void => {
        issues.push({ severity, code, path, message });
    };
    const error = (code: DisplayValidationIssueCode, path: string, message: string): void => add("error", code, path, message);
    const view_path = (view_index: number): string => `/views/${String(view_index)}`;
    const widget_path = (view_index: number, widget_index: number): string =>
        `${view_path(view_index)}/widgets/${String(widget_index)}`;
    const channel_path = (view_index: number, widget_index: number, channel_index: number): string =>
        `${widget_path(view_index, widget_index)}/channels/${String(channel_index)}`;
    const each_widget = (visit: (widget: DisplayDocument["views"][number]["widgets"][number], view_index: number, widget_index: number) => void): void => {
        document.views.forEach((view, view_index) => {
            view.widgets.forEach((widget, widget_index) => visit(widget, view_index, widget_index));
        });
    };
    const each_channel = (
        visit: (
            channel: DisplayDocument["views"][number]["widgets"][number]["channels"][number],
            widget: DisplayDocument["views"][number]["widgets"][number],
            view_index: number,
            widget_index: number,
            channel_index: number
        ) => void
    ): void => {
        each_widget((widget, view_index, widget_index) => {
            widget.channels.forEach((channel, channel_index) => visit(channel, widget, view_index, widget_index, channel_index));
        });
    };

    // The document's own fields.
    if (document.format !== DISPLAY_DOCUMENT_FORMAT) {
        error("FORMAT_UNSUPPORTED", "/format", `Unsupported document format '${String(document.format)}'.`);
    }
    if (!Number.isSafeInteger(document.revision) || document.revision < 1) {
        error("REVISION_INVALID", "/revision", "Revision must be a positive safe integer.");
    }
    if (!is_non_empty(document.id)) {
        error("ID_REQUIRED", "/id", "Display document ID is required.");
    }
    if (!is_non_empty(document.name)) {
        error("NAME_REQUIRED", "/name", "Display document name is required.");
    }
    if (profile === undefined || panel === undefined) {
        error("PROFILE_UNKNOWN", "/display_profile_id", `Unknown display profile '${document.display_profile_id}'.`);
    }
    document.styles.forEach((style, style_index) => {
        const path = `/styles/${String(style_index)}`;
        if (!is_non_empty(style.id)) {
            error("ID_REQUIRED", `${path}/id`, "Style ID is required.");
        }
        if (!is_non_empty(style.name)) {
            error("NAME_REQUIRED", `${path}/name`, "Style name is required.");
        }
    });
    document.views.forEach((view, view_index) => {
        if (!is_non_empty(view.id)) {
            error("ID_REQUIRED", `${view_path(view_index)}/id`, "View ID is required.");
        }
    });
    each_widget((widget, view_index, widget_index) => {
        if (!is_non_empty(widget.id)) {
            error("ID_REQUIRED", `${widget_path(view_index, widget_index)}/id`, "Widget ID is required.");
        }
    });

    // 1. The bounds display.options sets.
    const styles_by_id = new Map<string, GaugeStyle>();
    for (const style of document.styles) {
        if (!styles_by_id.has(style.id)) {
            styles_by_id.set(style.id, style);
        }
    }
    const used_style_keys = new Set<string>();
    each_widget((widget) => {
        const style = styles_by_id.get(widget.style_id);
        if (style !== undefined) {
            used_style_keys.add(compiled_style_key(style));
        }
    });
    if (used_style_keys.size > L.styles) {
        error("STYLE_LIMIT_EXCEEDED", "/styles", `A Gauge holds at most ${String(L.styles)} styles; the widgets use ${String(used_style_keys.size)}.`);
    }
    if (document.views.length > L.views) {
        error("VIEW_LIMIT_EXCEEDED", "/views", `A Gauge holds at most ${String(L.views)} views.`);
    }
    document.views.forEach((view, view_index) => {
        const path = view_path(view_index);
        if (utf8_length(view.name) > L.view_name_bytes) {
            error("VIEW_NAME_TOO_LONG", `${path}/name`, `View names may use at most ${String(L.view_name_bytes)} bytes.`);
        }
        const widget_limit = Math.min(L.widgets_per_view, profile?.max_widgets_per_view ?? L.widgets_per_view);
        if (view.widgets.length > widget_limit) {
            error("WIDGET_LIMIT_EXCEEDED", `${path}/widgets`, `A view holds at most ${String(widget_limit)} widgets.`);
        }
        const channels = view.widgets.reduce((sum, widget) => sum + widget.channels.length, 0);
        if (channels > L.channels_per_view) {
            error("CHANNEL_LIMIT_EXCEEDED", `${path}/widgets`,
                `A view holds at most ${String(L.channels_per_view)} channels, a signal bound twice counting as two; this one has ${String(channels)}.`);
        }
        const points = view.widgets.reduce((sum, widget) => sum + widget.reference_run.length, 0);
        if (points > L.reference_points_per_view) {
            error("REFERENCE_POINT_LIMIT_EXCEEDED", `${path}/widgets`,
                `A view holds at most ${String(L.reference_points_per_view)} reference points; this one has ${String(points)}.`);
        }
    });
    each_channel((channel, _widget, view_index, widget_index, channel_index) => {
        const path = channel_path(view_index, widget_index, channel_index);
        if (utf8_length(channel.label) > L.label_bytes) {
            error("LABEL_TOO_LONG", `${path}/label`, `Labels may use at most ${String(L.label_bytes)} bytes.`);
        }
        if (utf8_length(channel.signal_name) > L.signal_name_bytes) {
            error("SIGNAL_NAME_TOO_LONG", `${path}/signal_name`, `Signal names may use at most ${String(L.signal_name_bytes)} bytes.`);
        }
        if (utf8_length(channel.source_unit) > L.source_unit_bytes) {
            error("SOURCE_UNIT_TOO_LONG", `${path}/source_unit`, `Source units may use at most ${String(L.source_unit_bytes)} bytes.`);
        }
    });

    // 6. Values a Gauge must have: the style, font and colours, each widget's kind and its
    // channels' display units.
    document.styles.forEach((style, style_index) => {
        const path = `/styles/${String(style_index)}`;
        if (!is_gauge_style_id(style.gauge_style)) {
            error("STYLE_UNSUPPORTED", `${path}/gauge_style`, `'${String(style.gauge_style)}' is not a Gauge style.`);
        }
        if (!is_value_font_id(style.font_id)) {
            error("VALUE_FONT_UNSUPPORTED", `${path}/font_id`, `'${String(style.font_id)}' is not a value font.`);
        }
        for (const role of COLOR_ROLES) {
            if (!is_integer_in_range(style.colors[role], 0, FORMAT_2_RULES.max_color)) {
                error("STYLE_COLOR_INVALID", `${path}/colors/${role}`, "Colours are 24-bit RGB integers.");
            }
        }
    });
    each_widget((widget, view_index, widget_index) => {
        const path = widget_path(view_index, widget_index);
        if (!is_gauge_kind(widget.kind)) {
            error("WIDGET_KIND_INVALID", `${path}/kind`, `'${String(widget.kind)}' is not a widget kind.`);
        } else if (profile !== undefined && !profile.supported_widget_kinds.includes(widget.kind)) {
            error("WIDGET_KIND_UNSUPPORTED", `${path}/kind`, `Profile '${profile.id}' does not take ${widget.kind} widgets.`);
        }
        widget.channels.forEach((channel, channel_index) => {
            if (channel.unit !== null && !is_display_unit_id(channel.unit)) {
                error("DISPLAY_UNIT_INVALID", `${channel_path(view_index, widget_index, channel_index)}/unit`,
                    `'${String(channel.unit)}' is not a display unit.`);
            }
        });
    });

    // 7. The structure, and every reference by ID.
    if (document.views.length === 0) {
        error("VIEW_REQUIRED", "/views", "At least one view is required.");
    } else if (!document.views.some((view) => view.id === document.default_view_id)) {
        error("DEFAULT_VIEW_UNKNOWN", "/default_view_id", `Default view '${document.default_view_id}' does not exist.`);
    }
    const view_ids = new Set<string>();
    document.views.forEach((view, view_index) => {
        const path = view_path(view_index);
        if (is_non_empty(view.id) && view_ids.has(view.id)) {
            error("VIEW_ID_DUPLICATE", `${path}/id`, `View ID '${view.id}' is duplicated.`);
        }
        view_ids.add(view.id);
        if (view.name === "") {
            error("VIEW_NAME_REQUIRED", `${path}/name`, "View name is required.");
        }
    });
    const style_ids = new Set<string>();
    document.styles.forEach((style, style_index) => {
        if (is_non_empty(style.id) && style_ids.has(style.id)) {
            error("STYLE_ID_DUPLICATE", `/styles/${String(style_index)}/id`, `Style ID '${style.id}' is duplicated.`);
        }
        style_ids.add(style.id);
    });
    const widget_ids = new Set<string>();
    each_widget((widget, view_index, widget_index) => {
        const path = widget_path(view_index, widget_index);
        if (is_non_empty(widget.id) && widget_ids.has(widget.id)) {
            error("WIDGET_ID_DUPLICATE", `${path}/id`, `Widget ID '${widget.id}' is duplicated.`);
        }
        widget_ids.add(widget.id);
        if (!styles_by_id.has(widget.style_id)) {
            error("STYLE_UNKNOWN", `${path}/style_id`, `Unknown style '${widget.style_id}'.`);
        }
        const counts = is_gauge_kind(widget.kind) ? CHANNEL_COUNT_BY_KIND[WIRE_WIDGET_KIND_V2[widget.kind]] : undefined;
        if (counts !== undefined && (widget.channels.length < counts.minimum || widget.channels.length > counts.maximum)) {
            const takes = counts.minimum === counts.maximum
                ? String(counts.minimum)
                : `${String(counts.minimum)} to ${String(counts.maximum)}`;
            error("CHANNEL_COUNT_INVALID", `${path}/channels`, `A ${widget.kind} widget takes ${takes} channels, not ${String(widget.channels.length)}.`);
        }
        if (widget.reference_run.length > 0 &&
            (widget.kind !== "xy" || widget.reference_run.length > FORMAT_2_RULES.reference_points_per_widget)) {
            error("REFERENCE_COUNT_INVALID", `${path}/reference_run`,
                `Only an xy widget takes a reference run, of at most ${String(FORMAT_2_RULES.reference_points_per_widget)} points.`);
        }
        const bounds = widget.bounds;
        const integers = [bounds.x, bounds.y, bounds.width, bounds.height].every(Number.isInteger);
        if (!integers || bounds.width <= 0 || bounds.height <= 0 || bounds.x < 0 || bounds.y < 0 ||
            bounds.x > FORMAT_2_RULES.max_coordinate || bounds.y > FORMAT_2_RULES.max_coordinate) {
            error("BOUNDS_INVALID", `${path}/bounds`, "Bounds are non-negative integer coordinates with positive integer dimensions.");
        } else if (panel !== undefined && (bounds.x + bounds.width > panel.width_px || bounds.y + bounds.height > panel.height_px)) {
            error("BOUNDS_OUTSIDE_PANEL", `${path}/bounds`, `Bounds exceed the ${String(panel.width_px)} x ${String(panel.height_px)} panel.`);
        }
    });

    // 8. Each channel, as the compiler would write it: its first broken rule.
    each_widget((widget, view_index, widget_index) => {
        if (!is_gauge_kind(widget.kind)) {
            return;
        }
        const kind = widget.kind;
        let channel_0: BundleChannelModel | undefined;
        widget.channels.forEach((channel, channel_index) => {
            if (channel.unit !== null && !is_display_unit_id(channel.unit)) {
                return;
            }
            const path = channel_path(view_index, widget_index, channel_index);
            if (kind !== "lamp" && !is_integer_in_range(channel.scale.decimals, 0, FORMAT_2_RULES.max_decimals_field)) {
                // Not a number the wire's uint32 can carry at all.
                error("DECIMALS_INVALID", `${path}/scale/decimals`, `Decimals are an integer from 0 to ${String(FORMAT_2_RULES.max_decimals)}.`);
                return;
            }
            const written = channel_model_of(kind, channel);
            const broken = channel_rule(WIRE_WIDGET_KIND_V2[kind], channel_index, written, channel_0);
            if (broken !== null) {
                error(broken[0] as DisplayValidationIssueCode, path, channel_message(broken[0], broken[1]));
            } else if (kind === "lamp" && channel.unit !== null) {
                // The compiler drops a lamp's numeric fields, but a display unit on a lamp says
                // the author meant something a lamp cannot show.
                error("LAMP_CHANNEL_INVALID", `${path}/unit`, "A lamp channel is a bool signal and a label: it has no display unit.");
            } else if (kind === "columns" && channel_index === 0) {
                channel_0 = written;
            }
        });
    });

    // 9. Each widget: its variant, its param and an xy widget's reference run.
    each_widget((widget, view_index, widget_index) => {
        if (!is_gauge_kind(widget.kind)) {
            return;
        }
        const path = widget_path(view_index, widget_index);
        const kind = WIRE_WIDGET_KIND_V2[widget.kind];
        if (!Number.isInteger(widget.variant) || !variant_is_valid(kind, widget.variant)) {
            error("VARIANT_INVALID", `${path}/variant`, widget.kind === "dial"
                ? "A dial's variant is 0 for a 270° sweep or 1 for a 180° sweep."
                : widget.kind === "bar" ? "A bar's variant is 0 for horizontal or 1 for vertical." : `A ${widget.kind} widget's variant is 0.`);
        }
        if (!Number.isInteger(widget.param) || !param_is_valid(kind, widget.param)) {
            error("PARAM_INVALID", `${path}/param`, widget.kind === "strip"
                ? `A strip's window is 0 for the default or ${String(FORMAT_2_RULES.strip_param.minimum)} to ${String(FORMAT_2_RULES.strip_param.maximum)} s.`
                : widget.kind === "gforce"
                    ? `A g-force trail is 0 for the default or ${String(FORMAT_2_RULES.gforce_param.minimum)} to ${String(FORMAT_2_RULES.gforce_param.maximum)} samples.`
                    : `A ${widget.kind} widget's param is 0.`);
        }
        const [x_axis, y_axis] = widget.channels;
        if (widget.kind === "xy" && widget.reference_run.length > 0 && widget.channels.length === 2 &&
            x_axis !== undefined && y_axis !== undefined &&
            !reference_run_is_valid(widget.reference_run, x_axis.scale, y_axis.scale)) {
            error("REFERENCE_RUN_INVALID", `${path}/reference_run`,
                "Reference points are finite, within the two channels' scales, and never step back in x.");
        }
    });

    // 10. The text grammars: each view's channels, then its name.
    document.views.forEach((view, view_index) => {
        view.widgets.forEach((widget, widget_index) => {
            widget.channels.forEach((channel, channel_index) => {
                const path = channel_path(view_index, widget_index, channel_index);
                if (channel.signal_name !== "" && !SIGNAL_NAME_PATTERN.test(channel.signal_name)) {
                    error("SIGNAL_NAME_INVALID", `${path}/signal_name`, "Signal names are lower-case: a letter, then letters, digits or underscores.");
                }
                if (channel.source_unit !== "" && !SOURCE_UNIT_PATTERN.test(channel.source_unit)) {
                    error("SOURCE_UNIT_INVALID", `${path}/source_unit`, "Source units are a letter followed by letters, digits or underscores.");
                }
                if (!PRINTABLE_ASCII_PATTERN.test(channel.label)) {
                    error("LABEL_INVALID", `${path}/label`, "Labels may use only printable ASCII characters; the Gauge has no other glyphs.");
                }
            });
        });
        if (view.name !== "" && !PRINTABLE_ASCII_PATTERN.test(view.name)) {
            error("VIEW_NAME_INVALID", `${view_path(view_index)}/name`,
                "View names may use only printable ASCII characters; the Gauge has no other glyphs.");
        }
    });

    // 11. Against the dictionary, when one is given. An unknown signal is a warning: the channel
    // shows UNAVAILABLE until the dictionary carries it.
    if (options.signals !== undefined) {
        each_channel((channel, widget, view_index, widget_index, channel_index) => {
            const path = `${channel_path(view_index, widget_index, channel_index)}/signal_name`;
            const signal = signal_by_name.get(channel.signal_name);
            if (signal === undefined) {
                if (is_non_empty(channel.signal_name)) {
                    add("warning", "SIGNAL_UNKNOWN", path,
                        `Signal '${channel.signal_name}' is not in the selected dictionary; the Gauge will show it unavailable.`);
                }
                return;
            }
            if (!is_gauge_kind(widget.kind)) {
                return;
            }
            const expected_type = expected_type_for_kind(WIRE_WIDGET_KIND_V2[widget.kind]);
            if (signal.type !== expected_type) {
                error("SIGNAL_TYPE_MISMATCH", path, `${widget.kind} widgets take ${expected_type} signals; '${signal.name}' is ${signal.type}.`);
            } else if (channel.source_unit !== "" && signal.unit !== channel.source_unit) {
                // An empty source unit was refused at step 8, and is not refused again.
                error("SOURCE_UNIT_MISMATCH", `${channel_path(view_index, widget_index, channel_index)}/source_unit`,
                    `The conversion was written for '${channel.source_unit}', but '${signal.name}' is in '${signal.unit}'.`);
            }
        });
    }

    return {
        valid: !issues.some((issue) => issue.severity === "error"),
        issues
    };
};

/** An editor's wording for a channel rule. */
const channel_message = (rule: string, detail: string): string => {
    switch (rule) {
        case "SIGNAL_NAME_REQUIRED":
            return "Signal name is required.";
        case "SOURCE_UNIT_REQUIRED":
            return "The dictionary unit the conversion was written for is required.";
        case "LAMP_CHANNEL_INVALID":
            return "A lamp channel is a bool signal and a label.";
        case "DISPLAY_UNIT_REQUIRED":
            return "Choose the unit this channel shows.";
        case "CONVERSION_INVALID":
            return "Gain must be finite and not zero, and offset finite.";
        case "SCALE_INVALID":
            return "Scale minimum and maximum must be finite 32-bit floats, with minimum less than maximum once rounded.";
        case "DECIMALS_INVALID":
            return `Decimals are an integer from 0 to ${String(FORMAT_2_RULES.max_decimals)}.`;
        case "VALUE_TOO_WIDE":
            return `The scale's widest value needs more than ${String(FORMAT_2_RULES.max_value_chars)} characters, sign included.`;
        case "DIRTY_EPSILON_INVALID":
            return "Dirty epsilon must be a finite non-negative 32-bit float.";
        case "THRESHOLD_INVALID":
            return "Thresholds lie within the scale, warn_lo below warn_hi, and not on a g-force widget or a columns channel after the first.";
        case "TARGET_INVALID":
            return "A target lies within the scale, on a dial, bar or dual widget.";
        case "ORIGIN_INVALID":
            return "An origin lies within the scale, on a dial, bar or dual widget.";
        case "COLUMNS_MISMATCH":
            return "Every columns channel shares channel 0's unit, conversion and scale.";
        default:
            return detail;
    }
};
