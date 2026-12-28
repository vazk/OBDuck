import { describe, expect, it } from "vitest";

import { BUILT_IN_GAUGE_STYLES, create_display_document, single_channel_widget } from "../domain/defaults";
import type { DisplayDocument, GaugeChannel, GaugeInstance, SignalCatalogEntry } from "../domain/model";
import { compile_display_document, flags_of } from "./compile";

const SIGNALS: readonly SignalCatalogEntry[] = [
    { name: "coolant_c", unit: "degC", type: "f32" },
    { name: "engine_rpm", unit: "rpm", type: "f32" },
    { name: "map_kpa", unit: "kPa", type: "f32" },
    { name: "mil_on", unit: "bool", type: "bool" }
];

const [ACTIVITY, SLATE, INFOGRAPH] = BUILT_IN_GAUGE_STYLES.map((style) => style.id) as [string, string, string];

const rpm = (id: string, overrides: Partial<GaugeInstance> = {}): GaugeInstance => ({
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

const multi_view_document = (): DisplayDocument => {
    const base = create_display_document({ id: "editor-document-id", name: "Editor-only document name" });
    return {
        ...base,
        // A second record of the default palette under another ID and name: one compiled style.
        styles: [...base.styles, { ...base.styles[0]!, id: "copy-of-activity", name: "My copy" }],
        default_view_id: "temperatures",
        views: [
            {
                id: "engine",
                name: "Engine",
                widgets: [
                    rpm("rpm", { style_id: INFOGRAPH, bounds: { x: 0, y: 0, width: 466, height: 233 } }),
                    single_channel_widget({
                        id: "mil",
                        kind: "lamp",
                        style_id: SLATE,
                        label: "MIL",
                        signal_name: "mil_on",
                        source_unit: "bool",
                        scale: { minimum: 0, maximum: 1, decimals: 0, dirty_epsilon: 0 },
                        bounds: { x: 0, y: 233, width: 466, height: 233 }
                    })
                ]
            },
            {
                id: "temperatures",
                name: "Temperatures",
                widgets: [
                    single_channel_widget({
                        id: "coolant",
                        kind: "number",
                        style_id: "copy-of-activity",
                        label: "COOLANT",
                        signal_name: "coolant_c",
                        source_unit: "degC",
                        scale: { minimum: -40, maximum: 160, decimals: 0, dirty_epsilon: 1 },
                        bounds: { x: 0, y: 0, width: 466, height: 233 }
                    }),
                    rpm("rpm-2", { style_id: ACTIVITY, bounds: { x: 0, y: 233, width: 466, height: 233 } })
                ]
            }
        ]
    };
};

const boost_channel = (label: string): GaugeChannel => ({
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
    origin: 0
});

describe("compile_display_document", () => {
    it("deduplicates and sorts styles by their wire values, and keeps authored view and widget order", () => {
        const original = multi_view_document();
        const reordered: DisplayDocument = { ...original, styles: [...original.styles].reverse() };

        const first = compile_display_document(original, { signals: SIGNALS });
        const second = compile_display_document(reordered, { signals: [...SIGNALS].reverse() });
        if (!first.ok || !second.ok) {
            throw new Error("valid documents must compile");
        }
        expect(second.ir).toEqual(first.ir);
        expect(first.ir).toMatchObject({
            format: "obduck/display-bundle-ir/v2",
            display_profile_id: original.display_profile_id,
            default_view_index: 1,
            summary: {
                style_count: 3,
                view_count: 2,
                widget_count: 4,
                max_widgets_in_view: 2,
                channel_count: 4,
                max_channels_in_view: 2,
                signal_dependency_count: 3,
                panel_pixels: 217156,
                total_widget_area_pixels: 434312,
                max_view_widget_area_pixels: 217156,
                max_single_widget_area_pixels: 108578,
                estimated_static_structure_units: 16
            }
        });
        expect(JSON.stringify(first.ir)).not.toContain(original.id);
        expect(JSON.stringify(first.ir)).not.toContain(original.name);
        expect(JSON.stringify(first.ir)).not.toContain("activity_rings");
        // Nunito (1), Outfit (2), Inter (3): the three palettes in their fonts' wire order.
        expect(first.ir.styles.map((style) => style.font_id)).toEqual(["nunito_800", "outfit_500", "inter_600"]);
        expect(first.ir.views.map((view) => view.name)).toEqual(["Engine", "Temperatures"]);
        expect(first.ir.views[0]!.widgets.map((widget) => widget.style_index)).toEqual([2, 1]);
        expect(first.ir.views[1]!.widgets.map((widget) => widget.style_index)).toEqual([0, 0]);
        expect(first.ir.views[0]!.channels.map((channel) => channel.label)).toEqual(["RPM", "MIL"]);
        expect(first.ir.signal_dependencies).toEqual([
            { signal_name: "coolant_c", resolution: "resolved", dictionary_unit: "degC", value_type: "f32" },
            { signal_name: "engine_rpm", resolution: "resolved", dictionary_unit: "rpm", value_type: "f32" },
            { signal_name: "mil_on", resolution: "resolved", dictionary_unit: "bool", value_type: "bool" }
        ]);
    });

    it("computes flags from the choices, and leaves every numeric field of a lamp channel unset", () => {
        const result = compile_display_document(multi_view_document(), { signals: SIGNALS });
        if (!result.ok) {
            throw new Error("must compile");
        }
        const [dial, lamp] = result.ir.views[0]!.widgets;
        expect(dial?.flags).toBe(3);
        expect(lamp?.flags).toBe(2);
        expect(flags_of({ show_value: false, show_label: false, show_peak: true, show_level_bar: true })).toBe(12);
        expect(flags_of({ show_value: false, show_label: false, show_peak: false, show_level_bar: false })).toBe(0);
        expect(result.ir.views[0]!.channels[1]).toEqual({
            label: "MIL",
            signal_name: "mil_on",
            source_unit: "bool",
            unit: null,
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
        });
        expect(result.ir.views[0]!.channels[0]).toMatchObject({ unit: "rpm", gain: 1, offset: 0, minimum: 0, maximum: 8000 });
    });

    it("writes each view's channels and reference points in widget order", () => {
        const base = create_display_document({ id: "d", name: "D" });
        const xy: GaugeInstance = {
            ...rpm("xy", { kind: "xy", bounds: { x: 33, y: 33, width: 400, height: 400 } }),
            channels: [
                { ...rpm("x").channels[0]!, scale: { minimum: 2000, maximum: 7000, decimals: 0, dirty_epsilon: 1 } },
                { ...boost_channel("BOOST"), origin: null }
            ],
            reference_run: [{ x: 2000, y: -0.4 }, { x: 4500, y: 1.4 }, { x: 7000, y: 1.45 }]
        };
        const dual: GaugeInstance = {
            ...rpm("dual", { kind: "dual" }),
            channels: [boost_channel("OUTER"), boost_channel("INNER")]
        };
        const document: DisplayDocument = { ...base, views: [{ ...base.views[0]!, widgets: [dual, xy] }] };
        const result = compile_display_document(document, { signals: SIGNALS });
        if (!result.ok) {
            throw new Error(`must compile: ${JSON.stringify(result.issues)}`);
        }
        const view = result.ir.views[0]!;
        expect(view.widgets.map((widget) => [widget.channel_count, widget.reference_point_count])).toEqual([[2, 0], [2, 3]]);
        expect(view.channels.map((channel) => channel.label)).toEqual(["OUTER", "INNER", "RPM", "BOOST"]);
        expect(view.reference_points).toEqual([{ x: 2000, y: -0.4 }, { x: 4500, y: 1.4 }, { x: 7000, y: 1.45 }]);
        expect(view.channels[0]).toMatchObject({ unit: "bar", gain: 0.01, offset: -1.013, warn_hi: 1.8, origin: 0, warn_lo: null });
    });

    it("preserves an unresolved future signal by name and reports the validation warning", () => {
        const document = multi_view_document();
        const future: DisplayDocument = {
            ...document,
            views: [
                ...document.views,
                {
                    id: "future",
                    name: "Future",
                    widgets: [
                        single_channel_widget({
                            id: "oil",
                            kind: "dial",
                            label: "OIL",
                            signal_name: "oil_pressure_kpa",
                            source_unit: "kPa",
                            scale: { minimum: 0, maximum: 900, decimals: 0, dirty_epsilon: 1 },
                            bounds: { x: 0, y: 0, width: 466, height: 466 }
                        })
                    ]
                }
            ]
        };

        const result = compile_display_document(future, { signals: SIGNALS });
        if (!result.ok) {
            throw new Error("future-signal warning must not reject compilation");
        }
        expect(result.issues).toEqual([
            expect.objectContaining({ severity: "warning", code: "SIGNAL_UNKNOWN", path: "/views/2/widgets/0/channels/0/signal_name" })
        ]);
        expect(result.ir.signal_dependencies).toContainEqual({ signal_name: "oil_pressure_kpa", resolution: "unresolved" });
    });

    it("refuses invalid documents and returns their actionable validation issues", () => {
        const document = multi_view_document();
        const broken = rpm("broken", { style_id: "missing-style" });
        const invalid: DisplayDocument = {
            ...document,
            views: [{
                ...document.views[0]!,
                widgets: [{
                    ...broken,
                    channels: [{ ...broken.channels[0]!, scale: { minimum: 100, maximum: 100, decimals: 0, dirty_epsilon: 1 } }]
                }]
            }]
        };

        const result = compile_display_document(invalid, { signals: SIGNALS });

        expect(result).toEqual({
            ok: false,
            issues: expect.arrayContaining([
                expect.objectContaining({ code: "STYLE_UNKNOWN", path: "/views/0/widgets/0/style_id" }),
                expect.objectContaining({ code: "SCALE_INVALID", path: "/views/0/widgets/0/channels/0" }),
                expect.objectContaining({ code: "DEFAULT_VIEW_UNKNOWN", path: "/default_view_id" })
            ])
        });
    });
});
