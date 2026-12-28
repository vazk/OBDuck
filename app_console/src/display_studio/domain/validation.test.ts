import { describe, expect, it } from "vitest";

import { BUILT_IN_GAUGE_STYLES, create_display_document, ROUNDED_RING_DEFAULT_FONT, single_channel_widget } from "./defaults";
import { DISPLAY_DOCUMENT_FORMAT_V1, migrate_v1_document, MIGRATED_PALETTE_ID, read_display_document, type DisplayDocumentV1 } from "./migrate";
import type { DisplayDocument, GaugeChannel, GaugeInstance, SignalCatalogEntry } from "./model";
import {
    DISPLAY_PROFILE_IDS,
    DISPLAY_PROFILES,
    get_display_profile_for_wire,
    retarget_display_document
} from "./profiles";
import { validate_display_document } from "./validation";

const SIGNALS: readonly SignalCatalogEntry[] = [
    { name: "engine_rpm", unit: "rpm", type: "f32" },
    { name: "coolant_c", unit: "degC", type: "f32" },
    { name: "map_kpa", unit: "kPa", type: "f32" },
    { name: "mil_on", unit: "bool", type: "bool" }
];

const make_widget = (id: string, overrides: Partial<GaugeInstance> = {}): GaugeInstance => ({
    ...single_channel_widget({
        id,
        kind: "dial",
        label: "RPM",
        signal_name: "engine_rpm",
        source_unit: "rpm",
        scale: { minimum: 0, maximum: 8000, decimals: 0, dirty_epsilon: 25 },
        bounds: { x: 0, y: 0, width: 233, height: 466 }
    }),
    ...overrides
});

/** A widget whose one channel has `change` applied. */
const with_channel = (widget: GaugeInstance, change: Partial<GaugeChannel>): GaugeInstance => ({
    ...widget,
    channels: [{ ...widget.channels[0]!, ...change }]
});

const boost = (label = "BOOST"): GaugeChannel => ({
    label,
    signal_name: "map_kpa",
    source_unit: "kPa",
    unit: "bar",
    gain: 0.01,
    offset: -1.013,
    scale: { minimum: -1, maximum: 2, decimals: 2, dirty_epsilon: 0.01 },
    warn_lo: null,
    warn_hi: 1.8,
    target: null,
    origin: null
});

const with_widgets = (document: DisplayDocument, widgets: readonly GaugeInstance[]): DisplayDocument => ({
    ...document,
    views: [{ ...document.views[0]!, widgets }]
});

const issue_codes = (document: DisplayDocument): string[] =>
    validate_display_document(document, { signals: SIGNALS }).issues.map((issue) => issue.code);

const base = create_display_document({ id: "format-2", name: "Format 2" });
const codes_for = (widget: GaugeInstance): string[] => issue_codes(with_widgets(base, [widget]));
const channel_codes = (change: Partial<GaugeChannel>, widget: GaugeInstance = make_widget("w")): string[] =>
    codes_for(with_channel(widget, change));

describe("display profiles", () => {
    it("offers the 1.43 round board's two controllers, the panels format 2 takes", () => {
        expect(Object.values(DISPLAY_PROFILES).map((profile) => [profile.wire_profile, profile.width_px, profile.height_px, profile.clip_shape]))
            .toStrictEqual([[1, 466, 466, "circle"], [2, 466, 466, "circle"]]);
        expect(Object.values(DISPLAY_PROFILES).every((profile) => profile.supported_widget_kinds.length === 9)).toBe(true);
    });
});

describe("create_display_document", () => {
    it("creates an independent minimal document that is ready for editing", () => {
        const first = create_display_document({ id: "left", name: "Left pod" });
        const second = create_display_document({ id: "right", name: "Right pod" });

        expect(first.format).toBe("obduck/display-document/v2");
        expect(first.display_profile_id).toBe(DISPLAY_PROFILE_IDS.WAVESHARE_143_SH8601);
        expect(first.views).toHaveLength(1);
        expect(first.default_view_id).toBe(first.views[0]!.id);
        expect(validate_display_document(first, { signals: SIGNALS }).valid).toBe(true);
        expect(first.styles[0]).not.toBe(second.styles[0]);
        expect(first.styles[0]!.colors).not.toBe(second.styles[0]!.colors);
        expect(first.styles.map((style) => [style.gauge_style, style.palette_id])).toStrictEqual([
            ["rounded_ring", "activity_rings"], ["rounded_ring", "soft_slate"], ["rounded_ring", "infograph"], ["rounded_ring", "ice"]
        ]);
    });
});

describe("validate_display_document", () => {
    it("accepts a round layout of every kind bound by signal name and source unit", () => {
        const lamp = single_channel_widget({
            id: "mil", kind: "lamp", label: "MIL", signal_name: "mil_on", source_unit: "bool",
            scale: { minimum: 0, maximum: 1, decimals: 0, dirty_epsilon: 0 }, bounds: { x: 183, y: 400, width: 100, height: 44 }
        });
        const document = with_widgets(base, [
            make_widget("rpm", { variant: 1 }),
            { ...make_widget("dual", { kind: "dual", bounds: { x: 233, y: 0, width: 233, height: 233 } }), channels: [boost("OUTER"), boost("INNER")] },
            { ...make_widget("cols", { kind: "columns" }), channels: [boost("1"), { ...boost("2"), warn_hi: null }, { ...boost("3"), warn_hi: null }] },
            lamp
        ]);
        expect(validate_display_document(document, { signals: SIGNALS })).toEqual({ valid: true, issues: [] });
    });

    it("reports reference, unit, type, scale and panel errors together", () => {
        const document = with_widgets(base, [
            with_channel(make_widget("warning", { style_id: "missing", bounds: { x: 400, y: 400, width: 100, height: 100 } }), {
                signal_name: "mil_on",
                source_unit: "psi",
                scale: { minimum: 1, maximum: 1, decimals: 0, dirty_epsilon: 0 }
            })
        ]);
        expect(issue_codes(document)).toEqual(["STYLE_UNKNOWN", "BOUNDS_OUTSIDE_PANEL", "SCALE_INVALID", "SIGNAL_TYPE_MISMATCH"]);
        expect(validate_display_document(document, { signals: SIGNALS }).valid).toBe(false);
    });

    it("reports issues in docs/14's step order: structure, each channel, each widget, the grammars, the dictionary", () => {
        const document = with_widgets(base, [
            with_channel(make_widget("a", { variant: 2 }), { label: "TEMP °C", source_unit: "degC", scale: { minimum: 0, maximum: 123456, decimals: 0, dirty_epsilon: 1 } }),
            { ...make_widget("b", { kind: "dual" }) }
        ]);
        expect(issue_codes(document)).toEqual([
            "CHANNEL_COUNT_INVALID",
            "VALUE_TOO_WIDE",
            "VARIANT_INVALID",
            "LABEL_INVALID",
            "SOURCE_UNIT_MISMATCH"
        ]);
    });

    it("warns about a signal absent from the selected dictionary without making the layout invalid", () => {
        const result = validate_display_document(
            with_widgets(base, [with_channel(make_widget("oil"), { signal_name: "oil_pressure_kpa", source_unit: "kPa", unit: "kPa" })]),
            { signals: SIGNALS }
        );
        expect(result.valid).toBe(true);
        expect(result.issues).toEqual([expect.objectContaining({ severity: "warning", code: "SIGNAL_UNKNOWN" })]);
    });

    it("enforces UTF-8 byte limits rather than JavaScript character counts", () => {
        expect(channel_codes({ label: "é".repeat(8) })).toContain("LABEL_TOO_LONG");
        expect(channel_codes({ source_unit: "u".repeat(12) })).toContain("SOURCE_UNIT_TOO_LONG");
        expect(channel_codes({ signal_name: "s".repeat(40) })).toContain("SIGNAL_NAME_TOO_LONG");
    });

    it("rejects duplicate IDs, an unknown default view, and more than eight widgets", () => {
        const widgets = Array.from({ length: 9 }, (_, index) => make_widget("duplicate", { bounds: { x: index, y: 0, width: 1, height: 1 } }));
        const document: DisplayDocument = {
            ...with_widgets(base, widgets),
            default_view_id: "missing",
            views: [{ ...base.views[0]!, widgets }, { ...base.views[0]!, widgets: [] }]
        };
        expect(issue_codes(document)).toEqual(
            expect.arrayContaining(["VIEW_ID_DUPLICATE", "WIDGET_ID_DUPLICATE", "WIDGET_LIMIT_EXCEEDED", "DEFAULT_VIEW_UNKNOWN"])
        );
    });

    it("keeps compiled styles, views, channels and reference points within format 2's bounds", () => {
        const styles = Array.from({ length: 17 }, (_, index) => ({
            ...base.styles[0]!,
            id: `style-${String(index)}`,
            name: `Style ${String(index)}`,
            colors: { ...base.styles[0]!.colors, accent_rgb: index }
        }));
        const widgets = styles.map((style, index) => make_widget(`widget-${String(index)}`, { style_id: style.id, bounds: { x: index, y: 0, width: 1, height: 1 } }));
        const document: DisplayDocument = {
            ...base,
            styles,
            views: Array.from({ length: 9 }, (_, index) => ({
                ...base.views[0]!,
                id: `view-${String(index)}`,
                name: `View ${String(index)}`,
                widgets: index < 3 ? widgets.slice(index * 8, (index + 1) * 8) : []
            }))
        };
        expect(issue_codes(document)).toEqual(expect.arrayContaining(["STYLE_LIMIT_EXCEEDED", "VIEW_LIMIT_EXCEEDED"]));
        // Two styles that differ only in their names and IDs are one compiled style.
        const copies = { ...base, styles: [...base.styles, { ...base.styles[0]!, id: "copy", name: "Copy" }] };
        expect(issue_codes(with_widgets(copies, [make_widget("a"), make_widget("b", { style_id: "copy" })]))).toStrictEqual([]);

        // Three columns widgets of six channels: 18 in one view, a signal bound twice counting twice.
        const six = { ...make_widget("c", { kind: "columns" }), channels: Array.from({ length: 6 }, (_, index) => ({ ...boost(String(index)), warn_hi: null })) };
        expect(issue_codes(with_widgets(base, [six, { ...six, id: "d" }, { ...six, id: "e" }]))).toContain("CHANNEL_LIMIT_EXCEEDED");
        const run = Array.from({ length: 51 }, (_, index) => ({ x: index * 100, y: 0 }));
        const xy: GaugeInstance = {
            ...make_widget("xy", { kind: "xy" }),
            channels: [make_widget("x").channels[0]!, boost()],
            reference_run: run
        };
        expect(issue_codes(with_widgets(base, [xy]))).toStrictEqual([]);
        expect(issue_codes(with_widgets(base, [xy, { ...xy, id: "xy2" }, { ...xy, id: "xy3" }]))).toContain("REFERENCE_POINT_LIMIT_EXCEEDED");
    });

    it("holds each kind to its channel count, variant, param and reference run", () => {
        expect(codes_for({ ...make_widget("w"), channels: [] })).toContain("CHANNEL_COUNT_INVALID");
        expect(codes_for({ ...make_widget("w", { kind: "columns" }), channels: [boost()] })).toContain("CHANNEL_COUNT_INVALID");
        expect(codes_for({ ...make_widget("w", { kind: "columns" }), channels: Array.from({ length: 9 }, () => ({ ...boost(), warn_hi: null })) }))
            .toContain("CHANNEL_COUNT_INVALID");
        expect(codes_for(make_widget("w", { kind: "number", variant: 1 }))).toStrictEqual(["VARIANT_INVALID"]);
        expect(codes_for(make_widget("w", { kind: "bar", variant: 1 }))).toStrictEqual([]);
        expect(codes_for(make_widget("w", { param: 30 }))).toStrictEqual(["PARAM_INVALID"]);
        expect(codes_for(make_widget("w", { kind: "strip", param: 9 }))).toStrictEqual(["PARAM_INVALID"]);
        expect(codes_for(make_widget("w", { kind: "strip", param: 300 }))).toStrictEqual([]);
        expect(codes_for(make_widget("w", { reference_run: [{ x: 0, y: 0 }] }))).toContain("REFERENCE_COUNT_INVALID");
        const xy: GaugeInstance = { ...make_widget("xy", { kind: "xy" }), channels: [make_widget("x").channels[0]!, boost()] };
        expect(codes_for({ ...xy, reference_run: [{ x: 10, y: 0 }, { x: 5, y: 0 }] })).toStrictEqual(["REFERENCE_RUN_INVALID"]);
        expect(codes_for({ ...xy, reference_run: [{ x: 10, y: 3 }] })).toStrictEqual(["REFERENCE_RUN_INVALID"]);
        expect(codes_for({ ...xy, reference_run: [{ x: 0, y: -1 }, { x: 8000, y: 2 }] })).toStrictEqual([]);
    });

    it("holds each channel to format 2's rules: unit, conversion, width, thresholds, target and origin", () => {
        expect(channel_codes({ unit: null })).toStrictEqual(["DISPLAY_UNIT_REQUIRED"]);
        expect(channel_codes({ source_unit: "" })).toStrictEqual(["SOURCE_UNIT_REQUIRED"]);
        expect(channel_codes({ gain: 0 })).toStrictEqual(["CONVERSION_INVALID"]);
        expect(channel_codes({ offset: Number.POSITIVE_INFINITY })).toStrictEqual(["CONVERSION_INVALID"]);
        expect(channel_codes({ scale: { minimum: 0, maximum: 99999, decimals: 0, dirty_epsilon: 1 } })).toStrictEqual([]);
        expect(channel_codes({ scale: { minimum: 0, maximum: 99999.5, decimals: 0, dirty_epsilon: 1 } })).toStrictEqual(["VALUE_TOO_WIDE"]);
        expect(channel_codes({ scale: { minimum: -0.0004, maximum: 2, decimals: 3, dirty_epsilon: 1 } })).toStrictEqual(["VALUE_TOO_WIDE"]);
        expect(channel_codes({ scale: { minimum: -0, maximum: 2, decimals: 3, dirty_epsilon: 1 } })).toStrictEqual([]);
        expect(channel_codes({ scale: { minimum: 0, maximum: 1, decimals: 4, dirty_epsilon: 0 } })).toStrictEqual(["DECIMALS_INVALID"]);
        expect(channel_codes({ scale: { minimum: 0, maximum: 1, decimals: 1.5, dirty_epsilon: 0 } })).toStrictEqual(["DECIMALS_INVALID"]);
        expect(channel_codes({ warn_lo: 9000 })).toStrictEqual(["THRESHOLD_INVALID"]);
        expect(channel_codes({ warn_lo: 7000, warn_hi: 7000 })).toStrictEqual(["THRESHOLD_INVALID"]);
        expect(channel_codes({ warn_lo: 0, warn_hi: 8000, target: 8000, origin: 0 })).toStrictEqual([]);
        expect(channel_codes({ target: 4000 }, make_widget("w", { kind: "number" }))).toStrictEqual(["TARGET_INVALID"]);
        expect(channel_codes({ origin: -1 })).toStrictEqual(["ORIGIN_INVALID"]);
        const gforce = { ...make_widget("g", { kind: "gforce" }), channels: [{ ...boost(), warn_hi: null }, boost()] };
        expect(codes_for(gforce)).toStrictEqual(["THRESHOLD_INVALID"]);
        const columns = { ...make_widget("c", { kind: "columns" }), channels: [boost(), { ...boost(), warn_hi: null, gain: 0.02 }] };
        expect(codes_for(columns)).toStrictEqual(["COLUMNS_MISMATCH"]);
        expect(codes_for({ ...columns, channels: [boost(), boost()] })).toStrictEqual(["THRESHOLD_INVALID"]);
    });

    it("takes a lamp's channel as a bool signal and a label: its numbers never reach the wire", () => {
        const lamp = single_channel_widget({
            id: "mil", kind: "lamp", label: "MIL", signal_name: "mil_on", source_unit: "bool",
            scale: { minimum: 5, maximum: 5, decimals: 9, dirty_epsilon: -1 }, bounds: { x: 0, y: 0, width: 100, height: 100 }
        });
        expect(codes_for(lamp)).toStrictEqual([]);
        expect(channel_codes({ unit: "rpm" }, lamp)).toStrictEqual(["LAMP_CHANNEL_INVALID"]);
        expect(channel_codes({ source_unit: "on" }, lamp)).toStrictEqual(["LAMP_CHANNEL_INVALID", "SOURCE_UNIT_MISMATCH"]);
        expect(channel_codes({ signal_name: "engine_rpm" }, lamp)).toStrictEqual(["SIGNAL_TYPE_MISMATCH"]);
    });

    it("checks values as the binary32 the Gauge holds, not the double typed", () => {
        // Both round to 1.0f: a Gauge refuses minimum >= maximum.
        expect(channel_codes({ scale: { minimum: 1.00000001, maximum: 1.00000002, decimals: 0, dirty_epsilon: 0 } })).toContain("SCALE_INVALID");
        // 1e39 is a finite double and binary32 infinity.
        expect(channel_codes({ scale: { minimum: 0, maximum: 1e39, decimals: 0, dirty_epsilon: 0 } })).toContain("SCALE_INVALID");
        expect(channel_codes({ gain: 1e39 })).toContain("CONVERSION_INVALID");
        expect(channel_codes({ scale: { minimum: 0, maximum: 1, decimals: 0, dirty_epsilon: 1e39 } })).toContain("DIRTY_EPSILON_INVALID");
        // A gain below binary32's range rounds to 0, which a Gauge refuses.
        expect(channel_codes({ gain: 1e-50 })).toContain("CONVERSION_INVALID");
        // A tiny epsilon rounds to +0, which is allowed; -0 is too.
        expect(channel_codes({ scale: { minimum: -0, maximum: 1, decimals: 0, dirty_epsilon: 1e-50 } })).toStrictEqual([]);
    });

    it("holds signal names and source units to the dictionary's grammar", () => {
        expect(channel_codes({ signal_name: "Engine_rpm" })).toContain("SIGNAL_NAME_INVALID");
        expect(channel_codes({ signal_name: "1rpm" })).toContain("SIGNAL_NAME_INVALID");
        expect(channel_codes({ signal_name: "engine-rpm" })).toContain("SIGNAL_NAME_INVALID");
        expect(channel_codes({ source_unit: "r pm" })).toContain("SOURCE_UNIT_INVALID");
        expect(channel_codes({ source_unit: "_rpm" })).toContain("SOURCE_UNIT_INVALID");
        // An empty name is SIGNAL_NAME_REQUIRED alone.
        expect(channel_codes({ signal_name: "" })).toStrictEqual(["SIGNAL_NAME_REQUIRED"]);
    });

    it("allows only printable ASCII in labels and view names", () => {
        expect(channel_codes({ label: "TEMP °C" })).toContain("LABEL_INVALID");
        expect(channel_codes({ label: "A\tB" })).toContain("LABEL_INVALID");
        expect(channel_codes({ label: " ~!#$%&*+-/=" })).toStrictEqual([]);
        const named = (name: string): DisplayDocument => ({ ...base, views: [{ ...base.views[0]!, name }] });
        expect(issue_codes(named("Main\t"))).toContain("VIEW_NAME_INVALID");
        expect(issue_codes(named("Café"))).toContain("VIEW_NAME_INVALID");
        expect(issue_codes(named(""))).toStrictEqual(["VIEW_NAME_REQUIRED"]);
        expect(issue_codes(named("Main ~"))).toStrictEqual([]);
    });

    it("refuses a style, font or unit the Gauge has no value for, and a profile format 2 does not take", () => {
        const styled = (change: object): DisplayDocument => ({ ...base, styles: [{ ...base.styles[0]!, ...change }, ...base.styles.slice(1)] });
        expect(issue_codes(styled({ gauge_style: "square_ring" }))).toStrictEqual(["STYLE_UNSUPPORTED"]);
        expect(issue_codes(styled({ font_id: "comic_sans" }))).toStrictEqual(["VALUE_FONT_UNSUPPORTED"]);
        expect(issue_codes(styled({ colors: { ...base.styles[0]!.colors, track_rgb: 0x1000000 } }))).toStrictEqual(["STYLE_COLOR_INVALID"]);
        expect(channel_codes({ unit: "furlong" as GaugeChannel["unit"] })).toStrictEqual(["DISPLAY_UNIT_INVALID"]);
        expect(codes_for(make_widget("w", { kind: "gauge" as GaugeInstance["kind"] }))).toStrictEqual(["WIDGET_KIND_INVALID"]);
        expect(issue_codes({ ...base, display_profile_id: "waveshare-s3-touch-amoled-1.64-co5300-v1" })).toStrictEqual(["PROFILE_UNKNOWN"]);
    });
});

describe("reading a saved document (D-100)", () => {
    const v1: DisplayDocumentV1 = {
        format: DISPLAY_DOCUMENT_FORMAT_V1,
        revision: 7,
        id: "saved",
        name: "Saved in format 1",
        display_profile_id: DISPLAY_PROFILE_IDS.WAVESHARE_143_CO5300,
        default_view_id: "view-1",
        follow_group: true,
        styles: [
            { id: "technical-dial", name: "Technical dial", kind: "dial", colors: { background_rgb: 1, foreground_rgb: 2, accent_rgb: 3, muted_rgb: 4, warning_rgb: 5 } },
            { id: "technical-lamp", name: "Technical lamp", kind: "lamp", colors: { background_rgb: 1, foreground_rgb: 2, accent_rgb: 3, muted_rgb: 4, warning_rgb: 5 } }
        ],
        views: [{
            id: "view-1",
            name: "Main",
            widgets: [
                { id: "rpm", kind: "dial", style_id: "technical-dial", label: "RPM", signal: { signal_name: "engine_rpm", expected_unit: "rpm" },
                    scale: { minimum: 0, maximum: 8000, decimals: 0, dirty_epsilon: 25 }, bounds: { x: 0, y: 0, width: 233, height: 466 } },
                { id: "temp", kind: "number", style_id: "technical-dial", label: "TEMP", signal: { signal_name: "coolant_c", expected_unit: "" },
                    scale: { minimum: -40, maximum: 160, decimals: 0, dirty_epsilon: 1 }, bounds: { x: 233, y: 0, width: 233, height: 200 } },
                { id: "mil", kind: "lamp", style_id: "technical-lamp", label: "MIL", signal: { signal_name: "mil_on", expected_unit: "" },
                    scale: { minimum: 0, maximum: 1, decimals: 0, dirty_epsilon: 0 }, bounds: { x: 233, y: 300, width: 100, height: 100 } }
            ]
        }]
    };

    it("migrates a v1 style to rounded_ring with its five colours, track from muted and accent2 from foreground", () => {
        const document = migrate_v1_document(v1, SIGNALS);
        expect(document.styles[0]).toStrictEqual({
            id: "technical-dial",
            name: "Technical dial",
            gauge_style: "rounded_ring",
            palette_id: MIGRATED_PALETTE_ID,
            font_id: ROUNDED_RING_DEFAULT_FONT,
            colors: { background_rgb: 1, foreground_rgb: 2, accent_rgb: 3, muted_rgb: 4, warning_rgb: 5, track_rgb: 4, accent2_rgb: 2 },
            light_face: false
        });
        expect(ROUNDED_RING_DEFAULT_FONT).toBe(BUILT_IN_GAUGE_STYLES[0]!.font_id);
    });

    it("migrates a v1 widget to one channel with gain 1 and offset 0, in the unit it expected or the dictionary's", () => {
        const document = migrate_v1_document(v1, SIGNALS);
        const [rpm, temp, mil] = document.views[0]!.widgets;
        expect(rpm).toStrictEqual({
            id: "rpm",
            kind: "dial",
            style_id: "technical-dial",
            bounds: { x: 0, y: 0, width: 233, height: 466 },
            variant: 0,
            flags: { show_value: true, show_label: true, show_peak: false, show_level_bar: false },
            param: 0,
            channels: [{
                label: "RPM", signal_name: "engine_rpm", source_unit: "rpm", unit: "rpm", gain: 1, offset: 0,
                scale: { minimum: 0, maximum: 8000, decimals: 0, dirty_epsilon: 25 }, warn_lo: null, warn_hi: null, target: null, origin: null
            }],
            reference_run: []
        });
        expect(temp?.channels[0]).toMatchObject({ source_unit: "degC", unit: "degC", gain: 1, offset: 0 });
        expect(mil?.channels[0]).toMatchObject({ source_unit: "bool", unit: null });
        expect(mil?.flags.show_value).toBe(false);
        expect({ ...document, styles: [], views: [] }).toStrictEqual({ ...v1, format: "obduck/display-document/v2", styles: [], views: [] });
        expect(validate_display_document(document, { signals: SIGNALS })).toEqual({ valid: true, issues: [] });
    });

    it("leaves what it cannot migrate for validation to report, never guessed", () => {
        const unknown: DisplayDocumentV1 = {
            ...v1,
            views: [{ ...v1.views[0]!, widgets: [{ ...v1.views[0]!.widgets[1]!, signal: { signal_name: "oil_kpa", expected_unit: "" } }] }]
        };
        const document = migrate_v1_document(unknown, SIGNALS);
        expect(document.views[0]!.widgets[0]!.channels[0]).toMatchObject({ source_unit: "", unit: null });
        expect(issue_codes(document)).toEqual(["SOURCE_UNIT_REQUIRED", "SIGNAL_UNKNOWN"]);
    });

    it("reads v2 as it is, and anything else as it is, for validation to refuse by its format", () => {
        const v2 = create_display_document({ id: "now", name: "Now" });
        expect(read_display_document(v2)).toBe(v2);
        expect(read_display_document(JSON.parse(JSON.stringify(v1)) as unknown, SIGNALS).format).toBe("obduck/display-document/v2");
        const other = { ...v2, format: "obduck/display-document/v9" };
        expect(issue_codes(read_display_document(other))).toContain("FORMAT_UNSUPPORTED");
    });
});

describe("retargeting between display profiles", () => {
    it("moves a document between the two 1.43 controllers, and refuses an unknown profile", () => {
        const document = create_display_document({ id: "round", name: "Round" });
        const retargeted = retarget_display_document(document, DISPLAY_PROFILE_IDS.WAVESHARE_143_CO5300);
        expect(retargeted.display_profile_id).toBe(DISPLAY_PROFILE_IDS.WAVESHARE_143_CO5300);
        expect(retargeted.views).toBe(document.views);
        expect(() => retarget_display_document(document, "unknown")).toThrow(/unknown profile/u);
        const portrait = { ...DISPLAY_PROFILES[DISPLAY_PROFILE_IDS.WAVESHARE_143_CO5300], id: "tall" as never, width_px: 280, height_px: 456 };
        expect(() => retarget_display_document(document, "tall", { ...DISPLAY_PROFILES, tall: portrait })).toThrow(/466 x 466/u);
    });

    it("maps each profile to its own wire value, and no value to two profiles", () => {
        const values = Object.values(DISPLAY_PROFILES).map((profile) => profile.wire_profile);
        expect(new Set(values).size).toBe(values.length);
        for (const profile of Object.values(DISPLAY_PROFILES)) {
            expect(get_display_profile_for_wire(profile.wire_profile)).toBe(profile);
        }
        expect(get_display_profile_for_wire(0)).toBeUndefined();
        expect(get_display_profile_for_wire(3)).toBeUndefined();
        expect(get_display_profile_for_wire(99)).toBeUndefined();
    });
});
