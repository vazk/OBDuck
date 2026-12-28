import { readFileSync } from "node:fs";
import { resolve } from "node:path";

import { describe, expect, it } from "vitest";

import { FORMAT_2_LIMITS, FORMAT_2_RULES } from "../compiler/bundle_rules";
import { compile_display_bundle } from "../compiler/encode";
import { create_display_document } from "../domain/defaults";
import { GAUGE_KINDS, WIRE_DISPLAY_UNIT } from "../domain/gauge_enums";
import type { DisplayDocument } from "../domain/model";
import { DISPLAY_PROFILE_IDS } from "../domain/profiles";
import { validate_display_document } from "../domain/validation";
import { SIGNAL_CATALOG } from "../signals/catalog";
import {
    CatalogueError,
    channel_for,
    gauge_type_of,
    parse_gauge_catalogue,
    quantity_of,
    widgets_for_type
} from "./gauge_catalogue";
import { load_catalogue_screens, load_gauge_catalogue } from "./load";
import { document_from_screen } from "./screens";

const REPOSITORY = resolve(process.cwd(), "..");
const CATALOGUE = load_gauge_catalogue(REPOSITORY);
const read = (name: string): unknown =>
    JSON.parse(readFileSync(resolve(REPOSITORY, "schema/gauge_catalogue", name), "utf8")) as unknown;

const TARGET = {
    device_id: Uint8Array.from({ length: 16 }, (_, index) => 0xc0 + index),
    hardware: "waveshare-amoled-143",
    dictionary_sha256: new Uint8Array(32).fill(0xd7)
};

describe("the gauge catalogue", () => {
    it("reads the unit table: each quantity's dictionary unit and its options, every one a display unit", () => {
        expect(CATALOGUE.quantities.map((quantity) => quantity.id)).toStrictEqual([
            "pressure_boost", "pressure_fluid", "temperature", "speed", "rotation", "percent", "voltage", "mixture",
            "acceleration", "count", "boolean"
        ]);
        expect(quantity_of(CATALOGUE, "pressure_boost").options.find((option) => option.unit === "bar"))
            .toStrictEqual({ unit: "bar", text: "bar", gain: 0.01, offset: -1.013, note: "gauge pressure, fixed 101.3 kPa atmosphere" });
        expect(quantity_of(CATALOGUE, "temperature").options.map((option) => [option.unit, option.gain, option.offset]))
            .toStrictEqual([["degC", 1, 0], ["degF", 1.8, 32]]);
        expect(quantity_of(CATALOGUE, "mixture").proposed_unit).toBe(true);
        expect(quantity_of(CATALOGUE, "boolean").options).toStrictEqual([]);
        const units = new Set(CATALOGUE.quantities.flatMap((quantity) => quantity.options.map((option) => option.unit)));
        expect([...units].sort()).toStrictEqual(Object.keys(WIRE_DISPLAY_UNIT).sort());
    });

    it("reads the presets by quantity and unit, in the display unit", () => {
        const boost = CATALOGUE.presets.find((preset) => preset.id === "boost");
        expect(boost?.quantity).toBe("pressure_boost");
        expect(boost?.by_unit.bar).toStrictEqual({
            minimum: -1, maximum: 2, decimals: 2, dirty_epsilon: 0.01, warn_lo: null, warn_hi: 1.8, target: null, origin: 0
        });
        expect(CATALOGUE.presets.find((preset) => preset.id === "voltage")?.by_unit.V).toMatchObject({ warn_lo: 11.8, warn_hi: 15 });
    });

    it("reads the fourteen gauge types and their recipes, in the toolbox's order", () => {
        expect(CATALOGUE.types.map((type) => type.type_id)).toStrictEqual(CATALOGUE.rules.toolbox.order);
        expect(CATALOGUE.types).toHaveLength(14);
        const bars = gauge_type_of(CATALOGUE, "linear_bars");
        expect(bars.recipe.map((widget) => [widget.kind, widget.slot, widget.channels])).toStrictEqual([
            ["bar", [0.17, 0.2, 0.66, 0.2], [0]],
            ["bar", [0.17, 0.43, 0.66, 0.2], [1]],
            ["bar", [0.17, 0.66, 0.66, 0.2], [2]]
        ]);
        const columns = gauge_type_of(CATALOGUE, "column_set");
        expect(columns.recipe).toStrictEqual([{ kind: "columns", variant: 0, flags: ["show_value", "show_label"], param: 0, slot: [0, 0, 1, 1], channels: [0, 1, 2, 3] }]);
        expect(Object.keys(gauge_type_of(CATALOGUE, "rim_ring_centre").recipe_by_style)).toStrictEqual(["needle_dial"]);
        expect(gauge_type_of(CATALOGUE, "gforce_circle").recipe[0]?.param).toBe(8);
    });

    it("reads the design rules, whose limits are format 2's", () => {
        const { limits, layout, toolbox } = CATALOGUE.rules;
        expect(limits).toStrictEqual({
            widgets_per_view: FORMAT_2_LIMITS.widgets_per_view,
            views: FORMAT_2_LIMITS.views,
            channels_per_view: FORMAT_2_LIMITS.channels_per_view,
            channels_per_widget: FORMAT_2_RULES.channels_per_widget,
            styles_per_bundle: FORMAT_2_LIMITS.styles,
            label_max_chars: FORMAT_2_LIMITS.label_bytes,
            value_max_chars: FORMAT_2_RULES.max_value_chars
        });
        expect(layout.safe_circle).toStrictEqual({ cx: 233, cy: 233, r: 223 });
        expect([...toolbox.custom_kinds].sort()).toStrictEqual([...GAUGE_KINDS].sort());
        expect(CATALOGUE.rules.thresholds_not_offered_on).toStrictEqual(["lamp", "gforce"]);
        expect(CATALOGUE.rules.origin_and_target_offered_on).toStrictEqual(["dial", "bar", "dual"]);
        expect(Object.keys(CATALOGUE.rules.adjustable_by_kind).sort()).toStrictEqual([...GAUGE_KINDS].sort());
    });

    it("refuses a catalogue that does not hold together", () => {
        const types = read("types.json") as Record<string, Record<string, unknown>>;
        const rules = read("design_rules.json");
        const broken = (change: (copy: Record<string, Record<string, unknown>>) => void): (() => unknown) => () => {
            const copy = JSON.parse(JSON.stringify(types)) as Record<string, Record<string, unknown>>;
            change(copy);
            return parse_gauge_catalogue(copy, rules);
        };
        expect(broken((copy) => {
            (copy["units"]!["speed"] as { options: Record<string, unknown> }).options["knots"] = { text: "kn", gain: 0.54, offset: 0 };
        })).toThrow(/'knots' has no DisplayUnit value/u);
        expect(broken((copy) => {
            (copy["presets"]!["boost"] as { quantity: string }).quantity = "pressure";
        })).toThrow(CatalogueError);
        expect(broken((copy) => {
            (copy["presets"]!["coolant"] as { by_unit: Record<string, unknown> }).by_unit["kPa"] = { min: 0, max: 1, decimals: 0, dirty_epsilon: 1 };
        })).toThrow(/is not a unit option of temperature/u);
        expect(broken((copy) => {
            ((copy["types"] as unknown as { channels: { preset: string }[] }[])[0]!.channels[0]!).preset = "coolant";
        })).toThrow(/is not a preset of pressure_boost/u);
        expect(broken((copy) => {
            ((copy["types"] as unknown as { built_as: { recipe: { channel: number }[] } }[])[4]!.built_as.recipe[0]!).channel = 9;
        })).toThrow(/names a channel the type does not have/u);
    });

    it("fills a channel from its preset with only the fields its kind takes", () => {
        const boost = gauge_type_of(CATALOGUE, "boost_centre_zero").channels[0]!;
        expect(channel_for(CATALOGUE, "dial", 0, boost, { label: "BOOST", unit: "bar" })).toStrictEqual({
            label: "BOOST", signal_name: "map_kpa", source_unit: "kPa", unit: "bar", gain: 0.01, offset: -1.013,
            scale: { minimum: -1, maximum: 2, decimals: 2, dirty_epsilon: 0.01 }, warn_lo: null, warn_hi: 1.8, target: null, origin: 0
        });
        expect(channel_for(CATALOGUE, "number", 0, boost, { label: "BOOST", unit: "psi" })).toMatchObject({ unit: "psi", gain: 0.145038, origin: null, warn_hi: 26 });
        expect(channel_for(CATALOGUE, "gforce", 0, boost, { label: "B" })).toMatchObject({ warn_hi: null, origin: null });
        expect(channel_for(CATALOGUE, "columns", 1, boost, { label: "B" }).warn_hi).toBeNull();
        const lamp = gauge_type_of(CATALOGUE, "status_lamp").channels[0]!;
        expect(channel_for(CATALOGUE, "lamp", 0, lamp, { label: "MIL" })).toMatchObject({ signal_name: "mil_on", source_unit: "bool", unit: null });
        expect(() => channel_for(CATALOGUE, "dial", 0, boost, { label: "B", unit: "degC" })).toThrow(CatalogueError);
    });

    it.each(CATALOGUE.types.map((type) => [type.type_id, type] as const))(
        "builds %s at its default size into a layout that compiles and encodes",
        (type_id, type) => {
            const [width, height] = CATALOGUE.rules.toolbox.default_size_px[type_id] ?? [466, 466];
            const base = create_display_document({ id: type_id, name: type.name, display_profile_id: DISPLAY_PROFILE_IDS.WAVESHARE_143_CO5300 });
            const area = { x: Math.round((466 - width) / 2), y: Math.round((466 - height) / 2), width, height };
            const document: DisplayDocument = {
                ...base,
                views: [{ ...base.views[0]!, widgets: widgets_for_type(CATALOGUE, type, { id_prefix: type_id, style_id: base.styles[0]!.id, area }) }]
            };
            const result = validate_display_document(document, { signals: SIGNAL_CATALOG });
            expect(result.issues.filter((issue) => issue.severity === "error")).toStrictEqual([]);
            // A proposed signal or unit is a warning: the channel shows UNAVAILABLE until the
            // dictionary carries it.
            const proposed = type.channels.some((channel) => channel.proposed || quantity_of(CATALOGUE, channel.quantity).proposed_unit);
            expect(result.issues.length > 0).toBe(proposed);
            const compiled = compile_display_bundle(document, { signals: SIGNAL_CATALOG, target: TARGET });
            expect(compiled.ok, JSON.stringify(compiled.ok ? [] : compiled.bundle_issues)).toBe(true);
        }
    );
});

describe("the rounded_ring example screens", () => {
    const screens = load_catalogue_screens(REPOSITORY, "rounded_ring");

    it("are the six the catalogue ships", () => {
        expect(screens.map(([name]) => name)).toStrictEqual([
            "01_big_dial.json", "02_two_up.json", "03_quad_split.json", "04_rim_ring.json", "05_history_mix.json", "06_xy_pull.json"
        ]);
    });

    it.each(screens)("%s converts into a valid v2 document that compiles and encodes", (name, screen) => {
        const document = document_from_screen(screen, { id: name, name, display_profile_id: DISPLAY_PROFILE_IDS.WAVESHARE_143_CO5300 });
        expect(document.format).toBe("obduck/display-document/v2");
        // Every signal they bind is in the current dictionary, so not even a warning.
        expect(validate_display_document(document, { signals: SIGNAL_CATALOG })).toStrictEqual({ valid: true, issues: [] });
        const compiled = compile_display_bundle(document, { signals: SIGNAL_CATALOG, target: TARGET });
        if (!compiled.ok) {
            throw new Error(`${name}: ${JSON.stringify([compiled.issues, compiled.bundle_issues])}`);
        }
        const channel_count = (screen as { channel_count: number }).channel_count;
        expect(compiled.ir.summary.channel_count).toBe(channel_count);
        expect(compiled.bytes.length).toBeLessThanOrEqual(31302);
        // The same document twice is the same bytes.
        const again = compile_display_bundle(document, { signals: SIGNAL_CATALOG, target: TARGET });
        expect(again.ok && Buffer.from(again.bytes).equals(Buffer.from(compiled.bytes))).toBe(true);
    });

    it("keeps an xy reference run, and a lamp's channel as a signal and a label", () => {
        const [, xy] = screens.find(([name]) => name === "06_xy_pull.json")!;
        const document = document_from_screen(xy, { id: "xy", name: "xy", display_profile_id: DISPLAY_PROFILE_IDS.WAVESHARE_143_CO5300 });
        expect(document.views[0]!.widgets[0]!.reference_run).toHaveLength(51);
        expect(document.views[0]!.widgets[0]!.type_ref).toBe("xy_trace");
        const [, two_up] = screens.find(([name]) => name === "02_two_up.json")!;
        const lamp = document_from_screen(two_up, { id: "two", name: "two", display_profile_id: DISPLAY_PROFILE_IDS.WAVESHARE_143_CO5300 })
            .views[0]!.widgets[3]!;
        expect(lamp.kind).toBe("lamp");
        expect(lamp.channels[0]).toMatchObject({ signal_name: "mil_on", source_unit: "bool", unit: null });
        expect(lamp.flags).toStrictEqual({ show_value: false, show_label: true, show_peak: false, show_level_bar: false });
    });

    it("refuses a screen that names a style, font or unit with no wire value", () => {
        const [, screen] = screens[0]!;
        const changed = (change: (copy: { styles: Record<string, unknown>[]; views: { widgets: { channels: Record<string, unknown>[] }[] }[] }) => void) => {
            const copy = JSON.parse(JSON.stringify(screen)) as Parameters<typeof change>[0];
            change(copy);
            return () => document_from_screen(copy, { id: "x", name: "x", display_profile_id: DISPLAY_PROFILE_IDS.WAVESHARE_143_CO5300 });
        };
        expect(changed((copy) => { copy.styles[0]!["style_id"] = "square_ring"; })).toThrow(/has no GaugeStyle value/u);
        expect(changed((copy) => { copy.styles[0]!["font_id"] = "comic_sans"; })).toThrow(/has no ValueFont value/u);
        expect(changed((copy) => { copy.views[0]!.widgets[0]!.channels[0]!["unit"] = "furlong"; })).toThrow(/has no DisplayUnit value/u);
    });
});
