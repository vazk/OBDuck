import { describe, expect, it } from "vitest";

import { quantity_of, type GaugeType } from "../catalogue/gauge_catalogue";
import type { DisplayDocument, GaugeInstance, GaugeStyle } from "../domain/model";
import { EditorSession } from "../editor/editor_session";
import { check_design } from "./design_check";
import { apply_unit, create_gauge } from "./flow";
import { designer_guard } from "./guard";
import { load_catalogue_screens } from "../catalogue/load";
import { DISPLAY_PROFILE_IDS } from "../domain/profiles";
import { example_document, example_screens } from "./examples";
import { add_gauge, carry_channels, gauge_area, library_action, replace_gauge, replace_view, view_gauges, type LibraryChoice } from "./placement";
import { CONTEXT, PANEL, REPOSITORY, custom_of, document_of, gauge_of, record_of } from "./test_support";

const EXAMPLES = example_screens(Object.fromEntries(load_catalogue_screens(REPOSITORY, "rounded_ring")));

const CATALOGUE = CONTEXT.catalogue;
const STYLE = record_of("rounded_ring");
const type_of = (type_id: string): GaugeType => CATALOGUE.types.find((type) => type.type_id === type_id)!;
const type_choice = (type_id: string): LibraryChoice => ({ kind: "type", type: type_of(type_id) });
const signals = (widgets: readonly GaugeInstance[]): string[] => widgets.flatMap((widget) => widget.channels.map((channel) => channel.signal_name));
const blocks_of = (document: DisplayDocument): string[] => check_design(document, CONTEXT).filter((issue) => issue.severity === "block").map((issue) => issue.message);
const codes_of = (document: DisplayDocument): string[] => check_design(document, CONTEXT).map((issue) => issue.code);

/** The document with `replaced` swapped for `widgets`, as the session commits it. */
const swapped = (document: DisplayDocument, replaced: readonly GaugeInstance[], widgets: readonly GaugeInstance[]): DisplayDocument => {
    const ids = new Set(replaced.map((widget) => widget.id));
    return { ...document, views: document.views.map((view) => ({ ...view, widgets: [...view.widgets.filter((widget) => !ids.has(widget.id)), ...widgets] })) };
};

describe("replacing the selected gauge", () => {
    it("puts the new type in the replaced gauge's area, the whole face for a quad split", () => {
        const quad = gauge_of("quad_split", STYLE);
        expect(gauge_area(CATALOGUE, quad, PANEL)).toStrictEqual({ x: 0, y: 0, width: 466, height: 466 });
        const document = document_of(quad, [STYLE]);
        const replaced = replace_gauge(CONTEXT, document, quad, type_choice("sweep_arc"), STYLE, PANEL);
        expect(replaced.map((widget) => widget.bounds)).toStrictEqual([{ x: 0, y: 0, width: 466, height: 466 }]);
        expect(replaced[0]!.type_ref).toBe("sweep_arc");
        expect(replaced[0]!.type_group).toBeDefined();
    });

    it("carries each channel whose quantity the new channel takes, in order, and keeps the type's own otherwise", () => {
        const quad = gauge_of("quad_split", STYLE);
        const columns = replace_gauge(CONTEXT, document_of(quad, [STYLE]), quad, type_choice("column_set"), STYLE, PANEL);
        // Coolant and intake air are temperatures; voltage and speed are not.
        expect(signals(columns)).toStrictEqual(["coolant_c", "intake_air_c", "egt_3_c", "egt_4_c"]);
        expect(columns[0]!.channels.map((channel) => channel.label)).toStrictEqual(["TOP LEFT", "TOP RIGHT", "CYLINDER 3", "CYLINDER 4"]);

        const rim = gauge_of("rim_ring_centre", STYLE);
        const xy = replace_gauge(CONTEXT, document_of(rim, [STYLE]), rim, type_choice("xy_trace"), STYLE, PANEL);
        expect(signals(xy)).toStrictEqual(["engine_rpm", "map_kpa"]);
        expect(xy[0]!.channels[0]!.label).toBe("RIM");
    });

    it("keeps the unit the user chose, with the new channel's preset in that unit", () => {
        const quad = gauge_of("quad_split", STYLE);
        const view = { id: "view-1", name: "Main", widgets: quad };
        const temperature = quantity_of(CATALOGUE, "temperature");
        const fahrenheit = temperature.options.find((option) => option.unit !== temperature.options[0]!.unit)!;
        const edited = apply_unit(view, quad[0]!.id, 0, { quantity: temperature, unit: fahrenheit.unit, preset: undefined });
        const gauge = quad.map((widget) => edited.find((item) => item.id === widget.id) ?? widget);
        const [arc] = replace_gauge(CONTEXT, document_of(gauge, [STYLE]), gauge, type_choice("semicircle_arc"), STYLE, PANEL);
        const channel = arc!.channels[0]!;
        expect([channel.signal_name, channel.unit, channel.gain, channel.offset]).toStrictEqual(["coolant_c", fahrenheit.unit, fahrenheit.gain, fahrenheit.offset]);
        const preset = CATALOGUE.presets.find((candidate) => candidate.id === type_of("semicircle_arc").channels[0]!.preset)!;
        expect(channel.scale.maximum).toBe(preset.by_unit[fahrenheit.unit]!.maximum);
    });

    it("lets a type channel take the other quantity of its dictionary unit, and a custom channel any quantity of its value type", () => {
        const boost = gauge_of("boost_centre_zero", STYLE);
        const fluid = replace_gauge(CONTEXT, document_of(boost, [STYLE]), boost, type_choice("sweep_arc"), STYLE, PANEL);
        expect(signals(fluid)).toStrictEqual(["map_kpa"]);

        const sweep = gauge_of("sweep_arc", STYLE);
        const [number] = replace_gauge(CONTEXT, document_of(sweep, [STYLE]), sweep, { kind: "custom", widget_kind: "number" }, STYLE, PANEL);
        expect(number!.type_ref).toBeUndefined();
        expect([number!.channels[0]!.signal_name, number!.channels[0]!.label, number!.channels[0]!.source_unit]).toStrictEqual(["oil_pressure_kpa", "ARC", "kPa"]);

        // A lamp takes a boolean only.
        const [lamp] = replace_gauge(CONTEXT, document_of(sweep, [STYLE]), sweep, type_choice("status_lamp"), STYLE, PANEL);
        expect(lamp!.channels[0]!.signal_name).toBe("mil_on");
    });

    it("writes a type channel shown twice to both widgets", () => {
        const sweep = gauge_of("semicircle_arc", STYLE);
        const rim = carry_channels(CATALOGUE, sweep, gauge_of("rim_ring_centre", STYLE));
        // The rim is rotation, the centre speed: the coolant arc fits neither, so the type's own stay.
        expect(signals(rim)).toStrictEqual(["engine_rpm", "vehicle_speed", "engine_rpm"]);
        const dial = gauge_of("sweep_arc", STYLE).map((widget) => ({ ...widget, channels: widget.channels.map((channel) => ({ ...channel, signal_name: "engine_rpm", source_unit: "rpm", unit: "rpm" as const, gain: 1, offset: 0, label: "TACHO" })) }));
        const carried = carry_channels(CATALOGUE, dial, gauge_of("rim_ring_centre", STYLE));
        expect(carried.map((widget) => widget.channels[0]!.label)).toStrictEqual(["TACHO", "CENTRE", "TACHO"]);
    });

    it("keeps a lamp at its default size, raises a small gauge to its minimum, and stays inside the safe circle", () => {
        const rim = gauge_of("rim_ring_centre", STYLE);
        const [lamp] = replace_gauge(CONTEXT, document_of(rim, [STYLE]), rim, type_choice("status_lamp"), STYLE, PANEL);
        const lamp_default = create_gauge(CONTEXT, document_of([], [STYLE]), type_of("status_lamp"), STYLE, PANEL)[0]!.bounds;
        expect([lamp!.bounds.width, lamp!.bounds.height]).toStrictEqual([lamp_default.width, lamp_default.height]);
        expect(lamp!.bounds.x + lamp!.bounds.width / 2).toBeCloseTo(233, 0);

        const small = gauge_of("status_lamp", STYLE).map((widget) => ({ ...widget, bounds: { x: 300, y: 380, width: 100, height: 48 } }));
        const document = document_of(small, [STYLE]);
        const dial = replace_gauge(CONTEXT, document, small, type_choice("sweep_arc"), STYLE, PANEL);
        expect(dial[0]!.bounds.width).toBeGreaterThanOrEqual(120);
        expect(blocks_of(swapped(document, small, dial))).toStrictEqual([]);
    });

    it("never adds a block, from a full-face gauge or a lamp to every type and custom kind, in every style", () => {
        const choices: LibraryChoice[] = [
            ...CATALOGUE.rules.toolbox.order.map(type_choice),
            ...CATALOGUE.rules.toolbox.custom_kinds.map((widget_kind): LibraryChoice => ({ kind: "custom", widget_kind }))
        ];
        let checked = 0;
        for (const sheet of CONTEXT.styles.styles) {
            const style = record_of(sheet.style_id as GaugeStyle["gauge_style"]);
            const guard = designer_guard(CONTEXT);
            for (const from of ["rim_ring_centre", "status_lamp"]) {
                const gauge = gauge_of(from, style);
                const document = document_of(gauge, [style]);
                for (const choice of choices) {
                    const replaced = replace_gauge(CONTEXT, document, gauge, choice, style, PANEL);
                    const name = `${sheet.style_id}: ${from} to ${choice.kind === "type" ? choice.type.type_id : choice.widget_kind}`;
                    expect(guard(document, swapped(document, gauge, replaced), "replace"), name).toBeNull();
                    checked++;
                }
            }
        }
        expect(checked).toBe(7 * 2 * 23);
    });

    it("is one undo step in the session, takes the old gauge's layer, and selects the new gauge", () => {
        const lamp = custom_of("lamp", STYLE, { x: 183, y: 380, width: 100, height: 60 });
        const quad = gauge_of("quad_split", STYLE);
        const document = document_of([...quad, lamp], [STYLE]);
        const session = new EditorSession(document, { guard: designer_guard(CONTEXT) });
        const replaced = replace_gauge(CONTEXT, document, quad, type_choice("semicircle_arc"), STYLE, PANEL);
        expect(session.swap_widgets(quad.map((widget) => widget.id), replaced)).toStrictEqual({ changed: true });
        const after = session.state();
        expect(after.document.views[0]!.widgets.map((widget) => widget.id)).toStrictEqual([replaced[0]!.id, lamp.id]);
        expect(after.selected_widget_ids).toStrictEqual([replaced[0]!.id]);
        session.undo();
        expect(session.state().document).toStrictEqual(document);
    });
});

describe("adding with nothing selected", () => {
    it("puts the first gauge of an empty view at its default size, centred", () => {
        const document = document_of([], [STYLE]);
        const { widgets, placement } = add_gauge(CONTEXT, document, document.views[0]!, type_choice("sweep_arc"), STYLE, PANEL);
        expect(placement).toBe("empty_view");
        expect(widgets[0]!.bounds).toStrictEqual({ x: 0, y: 0, width: 466, height: 466 });
    });

    it("puts the next one in the largest free area, clear of the others and inside the safe circle", () => {
        const number = custom_of("number", STYLE, { x: 143, y: 60, width: 180, height: 120 });
        const document = document_of([number], [STYLE]);
        const { widgets, placement } = add_gauge(CONTEXT, document, document.views[0]!, { kind: "custom", widget_kind: "dial" }, STYLE, PANEL);
        expect(placement).toBe("free_area");
        const after = { ...document, views: [{ ...document.views[0]!, widgets: [number, ...widgets] }] };
        expect(codes_of(after).filter((code) => code === "OVERLAP" || code === "GAP_TOO_SMALL" || code === "OUTSIDE_SAFE_CIRCLE" || code === "BADGE_ZONE")).toStrictEqual([]);
        // Larger than the dial's default of 240, below the number.
        expect(widgets[0]!.bounds.width).toBeGreaterThan(240);
        expect(widgets[0]!.bounds.y + widgets[0]!.bounds.height / 2).toBeGreaterThan(number.bounds.y + number.bounds.height);
    });

    it("falls back to the default size, overlapping, when no free area fits", () => {
        const rim = gauge_of("rim_ring_centre", STYLE);
        const document = document_of(rim, [STYLE]);
        const { widgets, placement } = add_gauge(CONTEXT, document, document.views[0]!, type_choice("sweep_arc"), STYLE, PANEL);
        expect(placement).toBe("no_free_area");
        expect(widgets[0]!.bounds).toStrictEqual({ x: 0, y: 0, width: 466, height: 466 });
        const after = { ...document, views: [{ ...document.views[0]!, widgets: [...rim, ...widgets] }] };
        expect(codes_of(after)).toContain("OVERLAP");
    });
});

describe("one gauge type per screen", () => {
    const two_up = (): DisplayDocument => {
        const example = EXAMPLES.find((candidate) => candidate.key === "02_two_up")!;
        return example_document(example, DISPLAY_PROFILE_IDS.WAVESHARE_143_CO5300, CONTEXT);
    };

    it("replaces the whole screen on a plain click, one gauge when one of several is selected, and adds on request", () => {
        const view = two_up().views[0]!;
        expect(view_gauges(view)).toHaveLength(4);
        expect(library_action(view, [], false)).toStrictEqual({ action: "replace_view", gauges: 4 });
        expect(library_action(view, [], true)).toStrictEqual({ action: "add" });
        const [coolant, volts] = view.widgets;
        expect(library_action(view, [coolant!.id], false)).toStrictEqual({ action: "replace_gauge", members: [coolant] });
        expect(library_action(view, [coolant!.id], true)).toStrictEqual({ action: "add" });
        expect(library_action(view, [coolant!.id, volts!.id], false)).toStrictEqual({ action: "select_one" });
        expect(library_action(view, view.widgets.map((widget) => widget.id), false)).toStrictEqual({ action: "replace_view", gauges: 4 });
        // A recipe's widgets are one gauge: a rim ring alone, selected or not, is the whole screen.
        const rim = document_of(gauge_of("rim_ring_centre", STYLE), [STYLE]).views[0]!;
        expect(library_action(rim, [rim.widgets[1]!.id], false)).toStrictEqual({ action: "replace_view", gauges: 1 });
        expect(library_action({ ...view, widgets: [] }, [], false)).toStrictEqual({ action: "add" });
    });

    it("builds the new type at its default size, centred, with the replaced gauges' measurements, in one undo step", () => {
        const document = two_up();
        const view = document.views[0]!;
        const widgets = replace_view(CONTEXT, document, view, type_choice("quad_split"), document.styles[0]!, PANEL);
        expect(widgets.map((widget) => widget.type_ref)).toStrictEqual(["quad_split", "quad_split", "quad_split", "quad_split"]);
        expect(new Set(widgets.map((widget) => widget.type_group?.id)).size).toBe(1);
        expect(gauge_area(CATALOGUE, widgets, PANEL)).toStrictEqual({ x: 0, y: 0, width: 466, height: 466 });
        // Coolant, the first temperature, then voltage and speed by quantity; intake air is the type's own.
        expect(signals(widgets)).toStrictEqual(["coolant_c", "intake_air_c", "control_module_voltage_v", "vehicle_speed"]);
        const session = new EditorSession(document, { guard: designer_guard(CONTEXT) });
        expect(session.swap_widgets(view.widgets.map((widget) => widget.id), widgets)).toStrictEqual({ changed: true });
        expect(session.state().document.views[0]!.widgets.map((widget) => widget.type_ref)).toStrictEqual(["quad_split", "quad_split", "quad_split", "quad_split"]);
        expect(blocks_of(session.state().document)).toStrictEqual([]);
        session.undo();
        expect(session.state().document).toStrictEqual(document);
    });

    it("replaces a custom screen with one custom widget the same way", () => {
        const dial = custom_of("dial", STYLE, { x: 20, y: 20, width: 240, height: 240 });
        const number = { ...custom_of("number", STYLE, { x: 250, y: 300, width: 180, height: 120 }), id: "number-2" };
        const document = document_of([dial, number], [STYLE]);
        const view = document.views[0]!;
        expect(library_action(view, [], false)).toStrictEqual({ action: "replace_view", gauges: 2 });
        const widgets = replace_view(CONTEXT, document, view, { kind: "custom", widget_kind: "bar" }, STYLE, PANEL);
        expect(widgets.map((widget) => [widget.kind, widget.type_ref])).toStrictEqual([["bar", undefined]]);
    });
});
