import { describe, expect, it } from "vitest";

import { create_display_document } from "./defaults";
import type { DisplayDocument, GaugeInstance, SignalCatalogEntry } from "./model";
import {
    DISPLAY_PROFILE_IDS,
    DISPLAY_PROFILES,
    get_display_profile_for_wire,
    retarget_display_document
} from "./profiles";
import { FIRMWARE_LAYOUT_LIMITS, validate_display_document } from "./validation";

const SIGNALS: readonly SignalCatalogEntry[] = [
    { name: "engine_rpm", unit: "rpm", type: "f32" },
    { name: "coolant_c", unit: "degC", type: "f32" },
    { name: "mil_on", unit: "bool", type: "bool" }
];

const make_widget = (
    id: string,
    overrides: Partial<GaugeInstance> = {}
): GaugeInstance => ({
    id,
    kind: "dial",
    style_id: "technical-dial",
    label: "RPM",
    signal: { signal_name: "engine_rpm", expected_unit: "rpm" },
    scale: { minimum: 0, maximum: 8000, decimals: 0, dirty_epsilon: 25 },
    bounds: { x: 0, y: 0, width: 233, height: 466 },
    ...overrides
});

const with_widgets = (
    document: DisplayDocument,
    widgets: readonly GaugeInstance[]
): DisplayDocument => ({
    ...document,
    views: [{ ...document.views[0]!, widgets }]
});

const issue_codes = (document: DisplayDocument): string[] =>
    validate_display_document(document, { signals: SIGNALS }).issues.map((issue) => issue.code);

describe("display profiles", () => {
    it("keeps visual dimensions and firmware revisions explicit", () => {
        const round = DISPLAY_PROFILES[DISPLAY_PROFILE_IDS.WAVESHARE_143_SH8601];
        const portrait_v1 = DISPLAY_PROFILES[DISPLAY_PROFILE_IDS.WAVESHARE_164_CO5300_V1];
        const portrait_v2 = DISPLAY_PROFILES[DISPLAY_PROFILE_IDS.WAVESHARE_164_CO5300_V2];

        expect(round).toMatchObject({ width_px: 466, height_px: 466, clip_shape: "circle" });
        expect(portrait_v1).toMatchObject({ width_px: 280, height_px: 456, panel_controller: "co5300" });
        expect(portrait_v2.width_px).toBe(portrait_v1.width_px);
        expect(portrait_v2.height_px).toBe(portrait_v1.height_px);
        expect(portrait_v2.id).not.toBe(portrait_v1.id);
        expect(portrait_v2.hardware_revision).not.toBe(portrait_v1.hardware_revision);
    });
});

describe("create_display_document", () => {
    it("creates an independent minimal document that is ready for editing", () => {
        const first = create_display_document({ id: "left", name: "Left pod" });
        const second = create_display_document({ id: "right", name: "Right pod" });

        expect(first.display_profile_id).toBe(DISPLAY_PROFILE_IDS.WAVESHARE_143_SH8601);
        expect(first.views).toHaveLength(1);
        expect(first.default_view_id).toBe(first.views[0]!.id);
        expect(validate_display_document(first, { signals: SIGNALS }).valid).toBe(true);
        expect(first.styles[0]).not.toBe(second.styles[0]);
        expect(first.styles[0]!.colors).not.toBe(second.styles[0]!.colors);
    });
});

describe("validate_display_document", () => {
    it("accepts a two-gauge round layout bound by signal name and unit", () => {
        const base = create_display_document({ id: "center", name: "Center pod" });
        const document = with_widgets(base, [
            make_widget("rpm"),
            make_widget("coolant", {
                kind: "number",
                style_id: "technical-number",
                label: "COOLANT",
                signal: { signal_name: "coolant_c", expected_unit: "degC" },
                scale: { minimum: -40, maximum: 160, decimals: 0, dirty_epsilon: 1 },
                bounds: { x: 233, y: 0, width: 233, height: 466 }
            })
        ]);

        expect(validate_display_document(document, { signals: SIGNALS })).toEqual({
            valid: true,
            issues: []
        });
    });

    it("accepts a multi-gauge portrait layout at the exact panel edge", () => {
        const base = create_display_document({
            id: "portrait",
            name: "Portrait pod",
            display_profile_id: DISPLAY_PROFILE_IDS.WAVESHARE_164_CO5300_V2
        });
        const document = with_widgets(base, [
            make_widget("top", { bounds: { x: 0, y: 0, width: 280, height: 228 } }),
            make_widget("bottom", {
                kind: "number",
                style_id: "technical-number",
                signal: { signal_name: "coolant_c", expected_unit: "" },
                bounds: { x: 0, y: 228, width: 280, height: 228 }
            })
        ]);

        expect(validate_display_document(document, { signals: SIGNALS }).valid).toBe(true);
    });

    it("reports reference, unit, type, scale, and panel errors together", () => {
        const base = create_display_document({ id: "bad", name: "Bad layout" });
        const document = with_widgets(base, [
            make_widget("warning", {
                kind: "lamp",
                style_id: "technical-dial",
                signal: { signal_name: "engine_rpm", expected_unit: "psi" },
                scale: { minimum: 1, maximum: 1, decimals: 7, dirty_epsilon: -1 },
                bounds: { x: 400, y: 400, width: 100, height: 100 }
            })
        ]);

        expect(issue_codes(document)).toEqual(
            expect.arrayContaining([
                "STYLE_KIND_MISMATCH",
                "SIGNAL_TYPE_MISMATCH",
                "EXPECTED_UNIT_MISMATCH",
                "SCALE_INVALID",
                "DECIMALS_INVALID",
                "DIRTY_EPSILON_INVALID",
                "BOUNDS_OUTSIDE_PANEL"
            ])
        );
        expect(validate_display_document(document, { signals: SIGNALS }).valid).toBe(false);
    });

    it("warns about a signal absent from the selected dictionary without making the layout invalid", () => {
        const base = create_display_document({ id: "future", name: "Future signal" });
        const document = with_widgets(base, [
            make_widget("oil", {
                signal: { signal_name: "oil_pressure_kpa", expected_unit: "kPa" }
            })
        ]);
        const result = validate_display_document(document, { signals: SIGNALS });

        expect(result.valid).toBe(true);
        expect(result.issues).toEqual([
            expect.objectContaining({ severity: "warning", code: "SIGNAL_UNKNOWN" })
        ]);
    });

    it("enforces UTF-8 byte limits rather than JavaScript character counts", () => {
        const base = create_display_document({ id: "utf8", name: "UTF-8 limits" });
        const document = with_widgets(base, [
            make_widget("utf8-widget", {
                label: "é".repeat(Math.floor(FIRMWARE_LAYOUT_LIMITS.label_utf8_bytes / 2) + 1)
            })
        ]);

        expect(issue_codes(document)).toContain("LABEL_TOO_LONG");
    });

    it("rejects duplicate IDs, an unknown default view, and more than eight widgets", () => {
        const base = create_display_document({ id: "limits", name: "Limits" });
        const widgets = Array.from({ length: 9 }, (_, index) => make_widget("duplicate", {
            bounds: { x: index, y: 0, width: 1, height: 1 }
        }));
        const document: DisplayDocument = {
            ...with_widgets(base, widgets),
            default_view_id: "missing",
            views: [
                { ...base.views[0]!, widgets },
                { ...base.views[0]!, widgets: [] }
            ]
        };

        expect(issue_codes(document)).toEqual(
            expect.arrayContaining([
                "VIEW_ID_DUPLICATE",
                "WIDGET_ID_DUPLICATE",
                "WIDGET_LIMIT_EXCEEDED",
                "DEFAULT_VIEW_UNKNOWN"
            ])
        );
    });

    it("keeps whole-layout view and style counts within the firmware static bounds", () => {
        const base = create_display_document({ id: "static-bounds", name: "Static bounds" });
        const styles = Array.from(
            { length: FIRMWARE_LAYOUT_LIMITS.max_styles_per_layout + 1 },
            (_, index) => ({
                ...base.styles[0]!,
                id: `style-${String(index)}`,
                name: `Style ${String(index)}`,
                colors: { ...base.styles[0]!.colors, accent_rgb: index }
            })
        );
        const widgets = styles.map((style, index) =>
            make_widget(`widget-${String(index)}`, {
                style_id: style.id,
                bounds: { x: index, y: 0, width: 1, height: 1 }
            })
        );
        const document: DisplayDocument = {
            ...base,
            styles,
            views: Array.from(
                { length: FIRMWARE_LAYOUT_LIMITS.max_views_per_layout + 1 },
                (_, index) => ({
                    ...base.views[0]!,
                    id: `view-${String(index)}`,
                    name: `View ${String(index)}`,
                    widgets: index < 3 ? widgets.slice(index * 8, (index + 1) * 8) : []
                })
            )
        };

        expect(issue_codes(document)).toEqual(
            expect.arrayContaining(["STYLE_LIMIT_EXCEEDED", "VIEW_LIMIT_EXCEEDED"])
        );
    });
});

describe("validate_display_document against display bundle format 1 (D-094)", () => {
    const base = create_display_document({ id: "format-1", name: "Format 1" });
    const codes_for = (overrides: Partial<GaugeInstance>): string[] =>
        issue_codes(with_widgets(base, [make_widget("w", overrides)]));

    it("checks scale values as the binary32 the Gauge holds, not the double typed", () => {
        // Both round to 1.0f: a Gauge refuses minimum >= maximum.
        expect(codes_for({ scale: { minimum: 1.00000001, maximum: 1.00000002, decimals: 0, dirty_epsilon: 0 } }))
            .toContain("SCALE_INVALID");
        // 1e39 is a finite double and binary32 infinity.
        expect(codes_for({ scale: { minimum: 0, maximum: 1e39, decimals: 0, dirty_epsilon: 0 } })).toContain("SCALE_INVALID");
        expect(codes_for({ scale: { minimum: -1e39, maximum: 0, decimals: 0, dirty_epsilon: 0 } })).toContain("SCALE_INVALID");
        expect(codes_for({ scale: { minimum: 0, maximum: 1, decimals: 0, dirty_epsilon: 1e39 } })).toContain("DIRTY_EPSILON_INVALID");
        // A tiny epsilon below binary32's range rounds to +0, which is allowed; -0 is too.
        expect(codes_for({ scale: { minimum: -0, maximum: 1, decimals: 0, dirty_epsilon: 1e-50 } })).toStrictEqual([]);
        // The largest finite binary32 is fine.
        expect(codes_for({ scale: { minimum: -3.4028234663852886e38, maximum: 3.4028234663852886e38, decimals: 0, dirty_epsilon: 0 } }))
            .toStrictEqual([]);
    });

    it("holds signal names and expected units to the dictionary's grammar", () => {
        expect(codes_for({ signal: { signal_name: "Engine_rpm", expected_unit: "rpm" } })).toContain("SIGNAL_NAME_INVALID");
        expect(codes_for({ signal: { signal_name: "1rpm", expected_unit: "rpm" } })).toContain("SIGNAL_NAME_INVALID");
        expect(codes_for({ signal: { signal_name: "engine-rpm", expected_unit: "rpm" } })).toContain("SIGNAL_NAME_INVALID");
        expect(codes_for({ signal: { signal_name: "engine_rpm", expected_unit: "r pm" } })).toContain("EXPECTED_UNIT_INVALID");
        expect(codes_for({ signal: { signal_name: "engine_rpm", expected_unit: "_rpm" } })).toContain("EXPECTED_UNIT_INVALID");
        // Empty is "the dictionary's unit", and an empty name is SIGNAL_NAME_REQUIRED alone.
        expect(codes_for({ signal: { signal_name: "engine_rpm", expected_unit: "" } })).toStrictEqual([]);
        expect(codes_for({ signal: { signal_name: "", expected_unit: "rpm" } })).toStrictEqual(["SIGNAL_NAME_REQUIRED"]);
    });

    it("allows only printable ASCII in labels and view names", () => {
        expect(codes_for({ label: "TEMP °C" })).toContain("LABEL_INVALID");
        expect(codes_for({ label: "A\tB" })).toContain("LABEL_INVALID");
        expect(codes_for({ label: " ~!#$%&*+-/=" })).toStrictEqual([]);
        const named = (name: string): DisplayDocument => ({ ...base, views: [{ ...base.views[0]!, name }] });
        expect(issue_codes(named("Main\t"))).toContain("VIEW_NAME_INVALID");
        expect(issue_codes(named("Café"))).toContain("VIEW_NAME_INVALID");
        expect(issue_codes(named("Main ~"))).toStrictEqual([]);
    });
});

describe("retargeting between display profiles", () => {
    it("moves a document between the two 1.43 controllers, and refuses another geometry", () => {
        const document = create_display_document({ id: "round", name: "Round" });
        const retargeted = retarget_display_document(document, DISPLAY_PROFILE_IDS.WAVESHARE_143_CO5300);
        expect(retargeted.display_profile_id).toBe(DISPLAY_PROFILE_IDS.WAVESHARE_143_CO5300);
        expect(retargeted.views).toBe(document.views);
        expect(() => retarget_display_document(document, DISPLAY_PROFILE_IDS.WAVESHARE_164_CO5300_V1)).toThrow(/466 x 466/u);
        expect(() => retarget_display_document(document, "unknown")).toThrow(/unknown profile/u);
        const portrait = create_display_document({ id: "tall", name: "Tall", display_profile_id: DISPLAY_PROFILE_IDS.WAVESHARE_164_CO5300_V1 });
        expect(retarget_display_document(portrait, DISPLAY_PROFILE_IDS.WAVESHARE_164_CO5300_V2).display_profile_id)
            .toBe(DISPLAY_PROFILE_IDS.WAVESHARE_164_CO5300_V2);
    });

    it("maps each profile to its own wire value, and no value to two profiles", () => {
        const values = Object.values(DISPLAY_PROFILES).map((profile) => profile.wire_profile);
        expect(new Set(values).size).toBe(values.length);
        for (const profile of Object.values(DISPLAY_PROFILES)) {
            expect(get_display_profile_for_wire(profile.wire_profile)).toBe(profile);
        }
        expect(get_display_profile_for_wire(0)).toBeUndefined();
        expect(get_display_profile_for_wire(99)).toBeUndefined();
    });
});
