import { describe, expect, it } from "vitest";

import { load_catalogue_screens } from "../catalogue/load";
import { WIRE_GAUGE_STYLE, type GaugeStyleId } from "../domain/gauge_enums";
import { DISPLAY_PROFILE_IDS } from "../domain/profiles";
import { validate_display_document } from "../domain/validation";
import { check_design } from "./design_check";
import {
    empty_layout,
    example_document,
    example_name,
    example_screens,
    layout_fingerprint,
    replacing_loses_work,
    restyle_document
} from "./examples";
import { gauge_name } from "./names";
import { CONTEXT, REPOSITORY } from "./test_support";

const PROFILE = DISPLAY_PROFILE_IDS.WAVESHARE_143_SH8601;
const EXAMPLES = example_screens(Object.fromEntries(load_catalogue_screens(REPOSITORY, "rounded_ring")));

describe("the examples", () => {
    it("are the catalogue's six screens, named from their files", () => {
        expect(EXAMPLES.map((example) => example.name)).toStrictEqual(["Big dial", "Two up", "Quad split", "Rim ring", "History mix", "XY pull"]);
        expect(EXAMPLES[0]!.note).toContain("full-face dial");
        expect(example_name("06_xy_pull")).toBe("XY pull");
    });

    it.each(EXAMPLES.map((example) => [example.name, example] as const))("%s loads as a valid layout with nothing blocked", (_name, example) => {
        const document = example_document(example, PROFILE, CONTEXT);
        expect(document.display_profile_id).toBe(PROFILE);
        expect(document.styles.every((style) => style.gauge_style === "rounded_ring")).toBe(true);
        expect(validate_display_document(document, { signals: CONTEXT.signals }).issues.filter((issue) => issue.severity === "error")).toStrictEqual([]);
    });

    it("restyles every record into another style's default palette, keeping its ID", () => {
        for (const gauge_style of Object.keys(WIRE_GAUGE_STYLE) as GaugeStyleId[]) {
            const document = example_document(EXAMPLES[1]!, PROFILE, CONTEXT, gauge_style);
            expect(document.styles.every((style) => style.gauge_style === gauge_style)).toBe(true);
            const widget_styles = new Set(document.views.flatMap((view) => view.widgets.map((widget) => widget.style_id)));
            expect([...widget_styles].every((id) => document.styles.some((style) => style.id === id))).toBe(true);
            expect(validate_display_document(document, { signals: CONTEXT.signals }).issues.filter((issue) => issue.severity === "error")).toStrictEqual([]);
        }
        const big_dial = example_document(EXAMPLES[0]!, PROFILE, CONTEXT);
        expect(restyle_document(big_dial, CONTEXT.styles, "rounded_ring")).toStrictEqual(big_dial);
        expect(check_design(example_document(EXAMPLES[0]!, PROFILE, CONTEXT, "needle_dial"), CONTEXT).filter((issue) => issue.severity === "block")).toStrictEqual([]);
    });
});

describe("the sample screens", () => {
    const STYLE_IDS = Object.keys(WIRE_GAUGE_STYLE) as GaugeStyleId[];

    it.each(EXAMPLES.map((example) => [example.name, example] as const))("%s loads as predefined gauges, none customised", (_name, example) => {
        const document = example_document(example, PROFILE, CONTEXT);
        const widgets = document.views.flatMap((view) => view.widgets);
        expect(widgets.filter((widget) => widget.type_group === undefined).map((widget) => widget.id)).toStrictEqual([]);
        expect(widgets.map((widget) => gauge_name(CONTEXT.catalogue, widget)).filter((name) => name.includes("(customised)"))).toStrictEqual([]);
        // One gauge per type on each sample: a recipe's widgets share their group.
        for (const view of document.views) {
            const by_group = new Map<string, string[]>();
            view.widgets.forEach((widget) => by_group.set(widget.type_group!.id, [...by_group.get(widget.type_group!.id) ?? [], widget.type_ref!]));
            for (const refs of by_group.values()) {
                expect(new Set(refs).size).toBe(1);
            }
        }
    });

    it("works the rim ring back to one gauge, its rim channel shown twice", () => {
        const rim = example_document(EXAMPLES.find((example) => example.key === "04_rim_ring")!, PROFILE, CONTEXT);
        const widgets = rim.views[0]!.widgets;
        expect(new Set(widgets.map((widget) => widget.type_group!.id)).size).toBe(1);
        expect(widgets.map((widget) => widget.type_group!.type_channels)).toStrictEqual([[0], [1], [0]]);
        const quad = example_document(EXAMPLES.find((example) => example.key === "03_quad_split")!, PROFILE, CONTEXT);
        expect(quad.views[0]!.widgets.map((widget) => widget.type_group!.type_channels)).toStrictEqual([[0], [1], [2], [3]]);
        const two_up = example_document(EXAMPLES.find((example) => example.key === "02_two_up")!, PROFILE, CONTEXT);
        expect(new Set(two_up.views[0]!.widgets.map((widget) => widget.type_group!.id)).size).toBe(4);
    });

    it("leaves a widget its recipe does not place customised", () => {
        const [, screen] = load_catalogue_screens(REPOSITORY, "rounded_ring").find(([name]) => name === "03_quad_split.json")!;
        const moved = JSON.parse(JSON.stringify(screen)) as { views: { widgets: { bounds: number[] }[] }[] };
        moved.views[0]!.widgets[3]!.bounds[0] = 250;
        const document = example_document({ key: "moved", name: "Moved", note: "", screen: moved }, PROFILE, CONTEXT);
        // The other three are no whole quad split either: none is grouped.
        expect(document.views[0]!.widgets.filter((widget) => widget.type_group !== undefined)).toStrictEqual([]);
    });

    it.each(STYLE_IDS)("load in %s with no block and no warning", (gauge_style) => {
        for (const example of EXAMPLES) {
            const issues = check_design(example_document(example, PROFILE, CONTEXT, gauge_style), CONTEXT)
                // tick_scale's palettes are single-hue: an xy reference run is told apart from the
                // live trace only by lightness, which is worth saying on that style alone.
                .filter((issue) => !(gauge_style === "tick_scale" && example.key === "06_xy_pull" && issue.code === "SINGLE_HUE"));
            expect(issues.map((issue) => `${example.key}: ${issue.message}`)).toStrictEqual([]);
        }
    });
});

describe("a new layout", () => {
    it("is one empty view with no style records", () => {
        const document = empty_layout(PROFILE, "layout-1");
        expect(document.views).toStrictEqual([{ id: "view-1", name: "Main", widgets: [] }]);
        expect(document.styles).toStrictEqual([]);
        expect(validate_display_document(document, { signals: CONTEXT.signals }).issues.filter((issue) => issue.severity === "error")).toStrictEqual([]);
    });
});

describe("replacing the layout on screen", () => {
    const example = example_document(EXAMPLES[0]!, PROFILE, CONTEXT);

    it("asks first when the layout has gauges and has changed since it was saved, loaded or started", () => {
        expect(replacing_loses_work(example, null)).toBe(true);
        expect(replacing_loses_work(example, layout_fingerprint(example))).toBe(false);
        const moved = { ...example, revision: example.revision + 1, name: "Renamed" };
        expect(replacing_loses_work(moved, layout_fingerprint(example))).toBe(true);
    });

    it("does not ask for an empty layout, nor for a revision bump alone", () => {
        expect(replacing_loses_work(empty_layout(PROFILE, "layout-1"), null)).toBe(false);
        expect(replacing_loses_work({ ...example, revision: 9 }, layout_fingerprint(example))).toBe(false);
    });
});
