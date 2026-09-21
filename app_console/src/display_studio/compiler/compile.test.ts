import { describe, expect, it } from "vitest";
import { readFileSync } from "node:fs";
import { resolve } from "node:path";

import { create_display_document } from "../domain/defaults";
import type { DisplayDocument, GaugeInstance, SignalCatalogEntry } from "../domain/model";
import { compile_display_document } from "./compile";

const SIGNALS: readonly SignalCatalogEntry[] = [
    { name: "coolant_c", unit: "degC", type: "f32" },
    { name: "engine_rpm", unit: "rpm", type: "f32" },
    { name: "mil_on", unit: "bool", type: "bool" }
];

const widget = (id: string, overrides: Partial<GaugeInstance> = {}): GaugeInstance => ({
    id,
    kind: "dial",
    style_id: "technical-dial",
    label: "RPM",
    signal: { signal_name: "engine_rpm", expected_unit: "rpm" },
    scale: { minimum: 0, maximum: 8000, decimals: 0, dirty_epsilon: 25 },
    bounds: { x: 0, y: 0, width: 233, height: 466 },
    ...overrides
});

const multi_view_document = (): DisplayDocument => {
    const base = create_display_document({ id: "editor-document-id", name: "Editor-only document name" });
    return {
        ...base,
        default_view_id: "temperatures",
        views: [
            {
                id: "engine",
                name: "Engine",
                widgets: [
                    widget("rpm", { bounds: { x: 0, y: 0, width: 466, height: 233 } }),
                    widget("mil", {
                        kind: "lamp",
                        style_id: "technical-lamp",
                        label: "MIL",
                        signal: { signal_name: "mil_on", expected_unit: "" },
                        scale: { minimum: 0, maximum: 1, decimals: 0, dirty_epsilon: 0 },
                        bounds: { x: 0, y: 233, width: 466, height: 233 }
                    })
                ]
            },
            {
                id: "temperatures",
                name: "Temperatures",
                widgets: [
                    widget("coolant", {
                        kind: "number",
                        style_id: "technical-number",
                        label: "COOLANT",
                        signal: { signal_name: "coolant_c", expected_unit: "degC" },
                        scale: { minimum: -40, maximum: 160, decimals: 0, dirty_epsilon: 1 },
                        bounds: { x: 0, y: 0, width: 466, height: 466 }
                    })
                ]
            }
        ]
    };
};

describe("compile_display_document", () => {
    it("normalizes style and dictionary order while preserving authored view and widget order", () => {
        const original = multi_view_document();
        const reordered: DisplayDocument = {
            ...original,
            styles: [...original.styles].reverse()
        };

        const first = compile_display_document(original, { signals: SIGNALS });
        const second = compile_display_document(reordered, { signals: [...SIGNALS].reverse() });

        expect(first.ok).toBe(true);
        expect(second.ok).toBe(true);
        if (!first.ok || !second.ok) {
            throw new Error("valid documents must compile");
        }
        expect(second.ir).toEqual(first.ir);
        expect(first.ir).toMatchObject({
            display_profile_id: original.display_profile_id,
            default_view_index: 1,
            summary: {
                style_count: 3,
                view_count: 2,
                widget_count: 3,
                max_widgets_in_view: 2,
                signal_dependency_count: 3,
                panel_pixels: 217156,
                total_widget_area_pixels: 434312,
                max_view_widget_area_pixels: 217156,
                max_single_widget_area_pixels: 217156,
                estimated_static_structure_units: 11
            }
        });
        expect(JSON.stringify(first.ir)).not.toContain(original.id);
        expect(JSON.stringify(first.ir)).not.toContain(original.name);
        expect(first.ir.views.map((view) => view.name)).toEqual(["Engine", "Temperatures"]);
        expect(first.ir.views[0]!.widgets.map((widget) => widget.label)).toEqual(["RPM", "MIL"]);
        expect(first.ir.default_view_index).toBe(1);
        expect(first.ir.styles).toHaveLength(3);
        expect(first.ir.styles.map((style) => style.kind)).not.toContain("bar");
        expect(first.ir.signal_dependencies).toEqual([
            { signal_name: "coolant_c", resolution: "resolved", dictionary_unit: "degC", value_type: "f32" },
            { signal_name: "engine_rpm", resolution: "resolved", dictionary_unit: "rpm", value_type: "f32" },
            { signal_name: "mil_on", resolution: "resolved", dictionary_unit: "bool", value_type: "bool" }
        ]);
        const golden = JSON.parse(readFileSync(
            resolve(process.cwd(), "..", "schema/testvectors/display_layout_ir_v1.json"),
            "utf8"
        )) as unknown;
        expect(first.ir).toEqual(golden);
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
                        widget("oil", {
                            label: "OIL",
                            signal: { signal_name: "oil_pressure_kpa", expected_unit: "kPa" }
                        })
                    ]
                }
            ]
        };

        const result = compile_display_document(future, { signals: SIGNALS });

        expect(result.ok).toBe(true);
        if (!result.ok) {
            throw new Error("future-signal warning must not reject compilation");
        }
        expect(result.issues).toEqual([
            expect.objectContaining({ severity: "warning", code: "SIGNAL_UNKNOWN", path: "/views/2/widgets/0/signal/signal_name" })
        ]);
        expect(result.ir.signal_dependencies).toContainEqual({
            signal_name: "oil_pressure_kpa",
            resolution: "unresolved"
        });
    });

    it("refuses invalid documents and returns their actionable validation issues", () => {
        const document = multi_view_document();
        const invalid: DisplayDocument = {
            ...document,
            views: [
                {
                    ...document.views[0]!,
                    widgets: [
                        widget("broken", {
                            style_id: "missing-style",
                            scale: { minimum: 100, maximum: 100, decimals: 0, dirty_epsilon: 1 }
                        })
                    ]
                }
            ]
        };

        const result = compile_display_document(invalid, { signals: SIGNALS });

        expect(result).toEqual({
            ok: false,
            issues: expect.arrayContaining([
                expect.objectContaining({ code: "STYLE_UNKNOWN", path: "/views/0/widgets/0/style_id" }),
                expect.objectContaining({ code: "SCALE_INVALID", path: "/views/0/widgets/0/scale" }),
                expect.objectContaining({ code: "DEFAULT_VIEW_UNKNOWN", path: "/default_view_id" })
            ])
        });
    });
});
