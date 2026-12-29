import { describe, expect, it } from "vitest";

import { CatalogueError } from "../catalogue/gauge_catalogue";
import { parse_style_sheet, palette_sheet_of } from "../catalogue/gauge_styles";
import { load_catalogue_screens, read_gauge_style_sources } from "../catalogue/load";
import { document_from_screen } from "../catalogue/screens";
import { BUILT_IN_GAUGE_STYLES } from "../domain/defaults";
import { GAUGE_KINDS, WIRE_GAUGE_STYLE, type GaugeStyleId } from "../domain/gauge_enums";
import type { GaugeInstance } from "../domain/model";
import { DISPLAY_PROFILE_IDS } from "../domain/profiles";
import {
    base_min_size,
    check_design,
    designed_size,
    dropped_parts,
    inactive_fields,
    min_size_of,
    new_blocks,
    other_validation_errors,
    type DesignIssueCode
} from "./design_check";
import { CUSTOM_KIND_SIZE_PX, customise } from "./flow";
import { content_shapes_of, shape_gap, shape_inside_circle } from "./layout_geometry";
import { CONTEXT, REPOSITORY, custom_of, document_of, gauge_of, record_of } from "./test_support";

const STYLE_IDS = Object.keys(WIRE_GAUGE_STYLE) as GaugeStyleId[];
const SAFE = CONTEXT.catalogue.rules.layout.safe_circle;

/** The issue codes of `widgets`, each pointed at `style`. */
const codes = (widgets: readonly GaugeInstance[], style = record_of("rounded_ring"), severity?: "block" | "warn"): DesignIssueCode[] =>
    check_design(document_of(widgets.map((widget) => ({ ...widget, style_id: style.id })), [style]), CONTEXT)
        .filter((issue) => severity === undefined || issue.severity === severity)
        .map((issue) => issue.code);

const sheet = (kind: GaugeInstance["kind"], style: GaugeStyleId = "rounded_ring") =>
    CONTEXT.styles.styles.find((candidate) => candidate.style_id === style)!.kinds[kind];

describe("the style book", () => {
    it("reads every style in index.json's order, with its palettes, faces and fonts", () => {
        expect(CONTEXT.styles.styles.map((style) => style.style_id)).toStrictEqual(STYLE_IDS);
        const ice = palette_sheet_of(CONTEXT.styles, "ice")!;
        expect(ice).toMatchObject({ home_style: "rounded_ring", light_face: true, single_hue: false, font_id: "manrope_700", name: "Ice" });
        expect(palette_sheet_of(CONTEXT.styles, "lcd_retro")).toMatchObject({ home_style: "led_segments", light_face: true, single_hue: true });
        expect(palette_sheet_of(CONTEXT.styles, "custom")).toBeUndefined();
    });

    it("holds rounded_ring's palettes to the Console's built-in records", () => {
        const sheet_palettes = CONTEXT.styles.styles[0]!.palettes;
        expect(sheet_palettes.map((palette) => [palette.palette_id, palette.font_id, palette.light_face, palette.colors]))
            .toStrictEqual(BUILT_IN_GAUGE_STYLES.map((style) => [style.palette_id, style.font_id, style.light_face, style.colors]));
    });

    it("reads content shapes by variant, with their conditions, and the level bar's set", () => {
        expect(sheet("dial").content_shapes_by_variant[1]).toHaveLength(1);
        expect(sheet("number").content_shapes[1]!.when).toStrictEqual([{ flag: "show_peak" }, { dimension: "height", at_least: 380 }]);
        expect(sheet("number").content_shapes_with_level_bar).toHaveLength(2);
        expect(sheet("gforce").content_shapes.every((shape) => shape.of_s)).toBe(true);
        expect(sheet("strip").content_shapes.some((shape) => shape.of_s)).toBe(false);
        expect(sheet("dial").size_steps.map((step) => [step.min_px, step.measure])).toStrictEqual([[380, "bounds"], [220, "bounds"], [120, "bounds"]]);
        expect(sheet("number").size_steps[0]!.measure).toBe("height");
    });

    it("refuses a content-shape condition it does not read, rather than ignoring it", () => {
        const sources = read_gauge_style_sources(REPOSITORY);
        const copy = JSON.parse(JSON.stringify(sources.styles["rounded_ring"])) as { kinds: { number: { content_shape: { when?: string }[] } } };
        copy.kinds.number.content_shape[1]!.when = "show_peak or width < 3";
        expect(() => parse_style_sheet(copy)).toThrow(CatalogueError);
        expect(() => parse_style_sheet(copy)).toThrow(/is not a condition the designer reads/u);
    });
});

describe("content shapes on the panel", () => {
    it("places a radial kind's shapes in S, centred in its bounds", () => {
        const dial = custom_of("dial", record_of("rounded_ring"), { x: 100, y: 50, width: 300, height: 200 });
        const [circle] = content_shapes_of(sheet("dial"), dial);
        expect(circle).toMatchObject({ shape: "circle", cx: 250, cy: 150 });
        expect((circle as { r: number }).r).toBeCloseTo(0.4785 * 200);
    });

    it("drops a shape whose condition does not hold, and takes the level bar's set when shown", () => {
        const plain = custom_of("number", record_of("rounded_ring"), { x: 40, y: 40, width: 380, height: 380 });
        const number = { ...plain, flags: { ...plain.flags, show_peak: false } };
        expect(content_shapes_of(sheet("number"), number)).toHaveLength(1);
        expect(content_shapes_of(sheet("number"), { ...number, flags: { ...number.flags, show_peak: true }, bounds: { ...number.bounds, height: 300 } })).toHaveLength(1);
        expect(content_shapes_of(sheet("number"), { ...number, flags: { ...number.flags, show_peak: true } })).toHaveLength(2);
        const level = content_shapes_of(sheet("number"), { ...number, flags: { ...number.flags, show_level_bar: true } });
        expect(level[1]).toMatchObject({ shape: "rect", x: 40 + 0.17 * 380 });
    });

    it("measures gaps between circles and rectangles", () => {
        expect(shape_gap({ shape: "circle", cx: 0, cy: 0, r: 10 }, { shape: "circle", cx: 30, cy: 0, r: 10 })).toBeCloseTo(10);
        expect(shape_gap({ shape: "rect", x: 0, y: 0, width: 10, height: 10 }, { shape: "rect", x: 13, y: 14, width: 5, height: 5 })).toBeCloseTo(5);
        expect(shape_gap({ shape: "circle", cx: 0, cy: 0, r: 10 }, { shape: "rect", x: 5, y: -2, width: 4, height: 4 })).toBeLessThan(0);
        expect(shape_inside_circle({ shape: "rect", x: 100, y: 100, width: 266, height: 266 }, SAFE)).toBe(true);
        expect(shape_inside_circle({ shape: "rect", x: 60, y: 60, width: 346, height: 346 }, SAFE)).toBe(false);
    });
});

describe("check_design", () => {
    it.each(STYLE_IDS)("passes every gauge type at its default size in %s with no block", (style_id) => {
        const style = record_of(style_id);
        for (const type of CONTEXT.catalogue.types) {
            const issues = check_design(document_of(gauge_of(type.type_id, style), [style]), CONTEXT).filter((issue) => issue.severity === "block");
            expect(issues, `${type.type_id}: ${JSON.stringify(issues)}`).toStrictEqual([]);
        }
    });

    it.each(load_catalogue_screens(REPOSITORY, "rounded_ring"))("passes the example screen %s with no block and no overlap, read as customised widgets too", (name, screen) => {
        // Without the catalogue no gauge is worked back, so every widget is customised: its size
        // step is measured against its type's slot at the type's default size.
        const document = document_from_screen(screen, { id: name, name, display_profile_id: DISPLAY_PROFILE_IDS.WAVESHARE_143_CO5300 });
        const issues = check_design(document, CONTEXT);
        expect(issues.filter((issue) => issue.severity === "block").map((issue) => issue.message)).toStrictEqual([]);
        expect(issues.filter((issue) => issue.code === "OVERLAP" || issue.code === "BADGE_ZONE")).toStrictEqual([]);
    });

    it("sizes status_lamp in the toolbox as large as its minimum, so it keeps its label", () => {
        const lamp = CONTEXT.catalogue.types.find((type) => type.type_id === "status_lamp")!;
        const [width, height] = CONTEXT.catalogue.rules.toolbox.default_size_px["status_lamp"]!;
        expect(width >= lamp.min_size_px[0] && height >= lamp.min_size_px[1]).toBe(true);
        // The lamp's one size step shows the label from its minimum height up.
        expect(sheet("lamp").size_steps.map((step) => [step.min_px, step.show])).toStrictEqual([[lamp.min_size_px[1], ["label"]]]);
    });

    it("blocks a content shape that leaves the safe circle, and checks the shape, not the bounds", () => {
        const style = record_of("rounded_ring");
        // The bounds' corner is 245 px from the centre; the number's content stays within 223.
        const inside = custom_of("number", style, { x: 60, y: 60, width: 180, height: 120 });
        expect(codes([inside], style, "block")).toStrictEqual([]);
        const outside = custom_of("number", style, { x: 30, y: 30, width: 180, height: 120 });
        expect(codes([outside], style, "block")).toStrictEqual(["OUTSIDE_SAFE_CIRCLE"]);
        const dial = custom_of("dial", style, { x: 0, y: 0, width: 300, height: 300 });
        expect(codes([dial], style, "block")).toContain("OUTSIDE_SAFE_CIRCLE");
    });

    it("warns, and never blocks, when a content shape enters the degraded badge's zone", () => {
        const style = record_of("rounded_ring");
        const low = custom_of("number", style, { x: 143, y: 330, width: 180, height: 120 });
        expect(codes([low], style)).toContain("BADGE_ZONE");
        expect(codes([low], style, "block")).toStrictEqual([]);
        expect(codes([custom_of("number", style, { x: 143, y: 140, width: 180, height: 120 })], style)).not.toContain("BADGE_ZONE");
    });

    it.each(STYLE_IDS)("leaves a full-face dial's and dual's open bottom to the badge in %s, and not a dial moved down", (style_id) => {
        const style = record_of(style_id);
        for (const type_id of ["boost_centre_zero", "sweep_arc", "semicircle_arc", "dual_arcs", "rim_ring_centre"]) {
            expect(codes(gauge_of(type_id, style), style), type_id).not.toContain("BADGE_ZONE");
        }
        // A dial moved down and to the right: its arc, not its open bottom, crosses the badge.
        const [dial] = gauge_of("sweep_arc", style);
        expect(codes([{ ...dial!, bounds: { x: 180, y: 200, width: 260, height: 260 } }], style)).toContain("BADGE_ZONE");
        // Moved straight down, the badge still sits in its open bottom.
        expect(codes([{ ...dial!, bounds: { x: 83, y: 150, width: 300, height: 300 } }], style)).not.toContain("BADGE_ZONE");
    });

    it("reads a dial's keep_clear rectangle, and measures a shape inside it from its sides", () => {
        const [circle] = sheet("dial").content_shapes;
        expect(circle).toMatchObject({ shape: "circle", keep_clear: { x: 0.3, y: 0.86, w: 0.4 } });
        // needle_dial's label sits above its hub (D-106), so its open bottom starts where the others' does.
        expect(sheet("dial", "needle_dial").content_shapes[0]).toMatchObject({ keep_clear: { y: 0.86 } });
        expect(sheet("number").content_shapes[0]).not.toHaveProperty("keep_clear");
        const dial = { shape: "circle" as const, cx: 233, cy: 233, r: 223, keep_clear: { x: 140, y: 400, width: 186, height: 66 } };
        // Inside the open bottom: 23 px from its top, however much of the circle it covers.
        expect(shape_gap(dial, { shape: "circle", cx: 233, cy: 439, r: 16 })).toBeCloseTo(23);
        expect(shape_gap({ shape: "rect", x: 200, y: 410, width: 60, height: 20 }, dial)).toBeCloseTo(10);
        // Past its side, the circle counts whole.
        expect(shape_gap(dial, { shape: "rect", x: 120, y: 410, width: 60, height: 20 })).toBeLessThan(0);
    });

    it("blocks a widget below its type's minimum size, which fine_line multiplies by 1.25", () => {
        const small_dial = { ...gauge_of("sweep_arc", record_of("rounded_ring"))[0]!, bounds: { x: 170, y: 170, width: 130, height: 130 } };
        expect(min_size_of(CONTEXT, small_dial, "rounded_ring")).toStrictEqual([120, 120]);
        expect(min_size_of(CONTEXT, small_dial, "fine_line")).toStrictEqual([150, 150]);
        expect(codes([small_dial], record_of("rounded_ring"), "block")).toStrictEqual([]);
        expect(codes([small_dial], record_of("fine_line"), "block")).toStrictEqual(["BELOW_MIN_SIZE"]);
    });

    it("takes a recipe widget's minimum from its slot, and a custom widget's from its kind", () => {
        const [bar] = gauge_of("linear_bars", record_of("rounded_ring"));
        expect(base_min_size(CONTEXT.catalogue, bar!)).toStrictEqual([0.66 * 240, 0.2 * 240]);
        expect(base_min_size(CONTEXT.catalogue, { kind: "number" })).toStrictEqual([96, 64]);
        expect(base_min_size(CONTEXT.catalogue, { kind: "bar" })![1]).toBeCloseTo(48);
    });

    it("starts every custom kind at or above its minimum in every style", () => {
        for (const style_id of STYLE_IDS) {
            for (const kind of GAUGE_KINDS) {
                const minimum = min_size_of(CONTEXT, custom_of(kind, record_of(style_id)), style_id)!;
                const [width, height] = CUSTOM_KIND_SIZE_PX[kind];
                expect(width >= minimum[0] && height >= minimum[1], `${style_id} ${kind}`).toBe(true);
            }
        }
    });

    it("lists the parts a widget between size steps drops, leaving out the ones its flags hide", () => {
        const dial = custom_of("dial", record_of("rounded_ring"), { x: 113, y: 113, width: 240, height: 240 });
        expect(dropped_parts(sheet("dial"), dial)).toStrictEqual(["unit", "secondary"]);
        expect(dropped_parts(sheet("dial"), { ...dial, bounds: { ...dial.bounds, width: 400, height: 400 } })).toStrictEqual([]);
        expect(dropped_parts(sheet("dial"), { ...dial, flags: { ...dial.flags, show_peak: true }, bounds: { x: 170, y: 170, width: 130, height: 130 } }))
            .toStrictEqual(["label", "unit", "secondary", "peak_marker"]);
        expect(codes([dial])).toContain("SIZE_STEP");
    });

    it("warns of a size step only below the size the gauge's type draws it", () => {
        const style = record_of("rounded_ring");
        // A quad split's cells are below number's full step by design, at any size of the gauge.
        const quad = gauge_of("quad_split", style);
        expect(codes(quad, style)).not.toContain("SIZE_STEP");
        expect(designed_size(CONTEXT.catalogue, quad[0]!)).toStrictEqual(quad[0]!.bounds);
        // Customised, a cell is held to its slot at the type's default size: as built, no warning;
        // resized below the number's 64 px step, it drops its value and label.
        const [cell] = customise(quad);
        expect(codes([cell!], style)).not.toContain("SIZE_STEP");
        const shrunk = { ...cell!, bounds: { ...cell!.bounds, height: 60 } };
        expect(check_design(document_of([shrunk], [style]), CONTEXT).find((issue) => issue.code === "SIZE_STEP")?.message)
            .toBe("Quad split (customised) \"TOP LEFT\" is smaller than its type draws it and drops: value, label.");
        // A predefined dial made small keeps what its type shows at that size.
        const [small] = gauge_of("sweep_arc", style);
        expect(codes([{ ...small!, bounds: { x: 113, y: 113, width: 240, height: 240 } }], style)).not.toContain("SIZE_STEP");
    });

    it("allows the rim ring's numbers inside its dial, and warns of any other overlap or a small gap", () => {
        const style = record_of("rounded_ring");
        expect(codes(gauge_of("rim_ring_centre", style), style).filter((code) => code === "OVERLAP" || code === "GAP_TOO_SMALL")).toStrictEqual([]);
        const left = custom_of("number", style, { x: 60, y: 160, width: 180, height: 120 });
        const overlapping = { ...custom_of("number", style, { x: 150, y: 160, width: 180, height: 120 }), id: "number-2" };
        expect(codes([left, overlapping], style)).toContain("OVERLAP");
        // Content rectangles 0.2 to 0.8 of 180 px wide: 4 px apart.
        const near = { ...custom_of("number", style, { x: 60 + 108 + 4, y: 160, width: 180, height: 120 }), id: "number-3" };
        expect(codes([left, near], style)).toContain("GAP_TOO_SMALL");
        expect(codes([left, near], style)).not.toContain("OVERLAP");
    });

    it("warns about a light palette and a single-hue palette on dual or an xy run", () => {
        expect(codes(gauge_of("big_number", record_of("rounded_ring", "ice")), record_of("rounded_ring", "ice"))).toContain("LIGHT_PALETTE");
        // A palette from another style is the layout's Look, marked there, not an issue of each gauge.
        const borrowed = record_of("rounded_ring", "flieger");
        expect(codes(gauge_of("big_number", borrowed), borrowed)).toStrictEqual(codes(gauge_of("big_number", record_of("rounded_ring")), record_of("rounded_ring")));
        // tick_scale's exception note makes its palettes single-hue; lcd_retro is single-hue itself.
        const tick = record_of("tick_scale");
        expect(codes(gauge_of("dual_arcs", tick), tick)).toContain("SINGLE_HUE");
        const lcd = record_of("led_segments", "lcd_retro");
        const [xy] = gauge_of("xy_trace", lcd);
        expect(codes([xy!], lcd)).not.toContain("SINGLE_HUE");
        expect(codes([{ ...xy!, reference_run: [{ x: 2000, y: 0 }, { x: 7000, y: 1 }] }], lcd)).toContain("SINGLE_HUE");
        expect(codes(gauge_of("dual_arcs", record_of("rounded_ring")), record_of("rounded_ring"))).not.toContain("SINGLE_HUE");
    });

    it("warns about a proposed signal: the gauge shows unavailable until the dictionary carries it", () => {
        const style = record_of("rounded_ring");
        const issues = check_design(document_of(gauge_of("sweep_arc", style), [style]), CONTEXT).filter((issue) => issue.code === "PROPOSED_SIGNAL");
        expect(issues).toHaveLength(1);
        expect(issues[0]!.message).toMatch(/oil_pressure_kpa.*unavailable/u);
        expect(codes(gauge_of("boost_centre_zero", style), style)).not.toContain("PROPOSED_SIGNAL");
    });

    it("blocks what the validator refuses of labels, scales, thresholds and columns", () => {
        const style = record_of("rounded_ring");
        const [number] = gauge_of("big_number", style);
        const channel = number!.channels[0]!;
        const with_channel = (change: Partial<typeof channel>): GaugeInstance => ({ ...number!, channels: [{ ...channel, ...change }] });
        expect(codes([with_channel({ label: "TEMP °C" })], style, "block")).toStrictEqual(["LABEL_INVALID"]);
        expect(codes([with_channel({ label: "SIXTEEN CHARS OK" })], style, "block")).toStrictEqual(["LABEL_INVALID"]);
        expect(codes([with_channel({ scale: { ...channel.scale, minimum: 80, maximum: 80 } })], style, "block")).toContain("SCALE_INVALID");
        expect(codes([with_channel({ scale: { ...channel.scale, maximum: 100000 } })], style, "block")).toContain("VALUE_TOO_WIDE");
        expect(codes([with_channel({ warn_hi: 120 })], style, "block")).toStrictEqual(["OUTSIDE_SCALE"]);
        const [columns] = gauge_of("column_set", style);
        const mixed = { ...columns!, channels: columns!.channels.map((item, index) => index === 2 ? { ...item, unit: "degF" as const, gain: 1.8, offset: 32 } : item) };
        expect(codes([mixed], style, "block")).toContain("COLUMNS_MIXED");
    });

    it("gives every other validator error the view and gauge its path names", () => {
        const style = record_of("rounded_ring");
        const [number] = gauge_of("big_number", style);
        const channel = number!.channels[0]!;
        const unnamed = { ...number!, channels: [{ ...channel, signal_name: "" }] };
        const document = document_of([custom_of("lamp", style), unnamed], [style]);
        const errors = other_validation_errors(document, CONTEXT);
        expect(errors).toHaveLength(1);
        expect(errors[0]).toMatchObject({ view_id: "view-1", widget_ids: [number!.id] });
        // A view's own error names the view and no gauge.
        const nameless = { ...document, views: [{ ...document.views[0]!, name: "" }] };
        expect(other_validation_errors(nameless, CONTEXT)).toContainEqual(expect.objectContaining({ view_id: "view-1", widget_ids: [] }));
        // The codes check_design already blocks on are not listed twice.
        expect(other_validation_errors(document_of([{ ...number!, channels: [{ ...channel, label: "TEMP °C" }] }], [style]), CONTEXT)).toStrictEqual([]);
    });

    it("finds the blocks an edit adds, by where they are and not by layer order", () => {
        const style = record_of("rounded_ring");
        const outside = custom_of("number", style, { x: 30, y: 30, width: 180, height: 120 });
        const other = { ...custom_of("lamp", style), id: "lamp-9" };
        const before = check_design(document_of([outside, other], [style]), CONTEXT);
        const reordered = check_design(document_of([other, outside], [style]), CONTEXT);
        expect(new_blocks(before, reordered)).toStrictEqual([]);
        const moved = check_design(document_of([outside, { ...other, bounds: { x: 0, y: 0, width: 100, height: 60 } }], [style]), CONTEXT);
        expect(new_blocks(before, moved).map((issue) => issue.widget_ids)).toStrictEqual([["lamp-9"]]);
    });

    it("names the fields a style does not draw for a kind, which the editor keeps and shows inactive", () => {
        expect(inactive_fields(sheet("gforce"), custom_of("gforce", record_of("rounded_ring")))).toEqual(expect.arrayContaining(["warn_lo", "warn_hi", "target", "origin"]));
        expect(inactive_fields(sheet("dial"), custom_of("dial", record_of("rounded_ring")))).toStrictEqual([]);
        expect(inactive_fields(sheet("dial"), { ...custom_of("dial", record_of("rounded_ring")), variant: 2 })).toStrictEqual(["variant"]);
    });
});
