import { describe, expect, it } from "vitest";

import { quantity_of } from "../catalogue/gauge_catalogue";
import { GAUGE_KINDS } from "../domain/gauge_enums";
import type { DisplayView, GaugeInstance } from "../domain/model";
import { DISPLAY_PROFILE_IDS } from "../domain/profiles";
import { validate_display_document } from "../domain/validation";
import { EditorSession } from "../editor/editor_session";
import { check_design } from "./design_check";
import {
    apply_channel_fields,
    apply_signal,
    apply_unit,
    channel_preset,
    channel_quantity,
    customise,
    default_palette_of,
    edited_fields,
    gauge_members,
    linked_channels,
    matching_record,
    next_free_id,
    preset_fields_for,
    signal_choices,
    style_record_for,
    unit_step_shown
} from "./flow";
import { CONTEXT, PANEL, custom_of, document_of, empty_with, gauge_of, record_of } from "./test_support";

const CATALOGUE = CONTEXT.catalogue;
const STYLE = record_of("rounded_ring");
const view_of = (widgets: readonly GaugeInstance[]): DisplayView => ({ id: "view-1", name: "Main", widgets: [...widgets] });
const quantity = (id: string) => quantity_of(CATALOGUE, id);
const preset = (id: string) => CATALOGUE.presets.find((candidate) => candidate.id === id);

describe("step 1: style, gauge type and palette", () => {
    it("builds every toolbox type with its slots, flags and channels, as one predefined gauge", () => {
        expect(CATALOGUE.rules.toolbox.order).toHaveLength(14);
        for (const type_id of CATALOGUE.rules.toolbox.order) {
            const widgets = gauge_of(type_id, STYLE);
            const type = CATALOGUE.types.find((candidate) => candidate.type_id === type_id)!;
            expect(widgets.map((widget) => widget.kind)).toStrictEqual(type.recipe.map((item) => item.kind));
            expect(new Set(widgets.map((widget) => widget.type_group?.id)).size).toBe(1);
            expect(widgets.every((widget) => widget.type_ref === type_id && widget.style_id === STYLE.id)).toBe(true);
            expect(widgets.map((widget) => widget.type_group?.type_channels)).toStrictEqual(type.recipe.map((item) => item.channels));
            const document = document_of(widgets, [STYLE]);
            const errors = validate_display_document(document, { signals: CONTEXT.signals }).issues.filter((issue) => issue.severity === "error");
            expect(errors, type_id).toStrictEqual([]);
        }
    });

    it("builds the rim ring from 466 px slots, and needle_dial's own recipe of two widgets", () => {
        const rim = gauge_of("rim_ring_centre", STYLE);
        expect(rim.map((widget) => [widget.kind, widget.bounds])).toStrictEqual([
            ["dial", { x: 0, y: 0, width: 466, height: 466 }],
            ["number", { x: 143, y: 118, width: 180, height: 184 }],
            ["number", { x: 150, y: 318, width: 166, height: 64 }]
        ]);
        expect(rim.reduce((sum, widget) => sum + widget.channels.length, 0)).toBe(3);
        expect(gauge_of("rim_ring_centre", record_of("needle_dial")).map((widget) => widget.kind)).toStrictEqual(["dial", "number"]);
    });

    it("raises a default size below the type's minimum to it, and centres the gauge", () => {
        const [lamp] = gauge_of("status_lamp", STYLE);
        expect(lamp!.bounds).toStrictEqual({ x: 183, y: 209, width: 100, height: 48 });
        expect(gauge_of("status_lamp", record_of("fine_line"))[0]!.bounds.height).toBe(60);
    });

    it("gives each new gauge and widget an ID no other uses", () => {
        const first = gauge_of("linear_bars", STYLE);
        const document = document_of(first, [STYLE]);
        const second = gauge_of("linear_bars", STYLE, document);
        expect(first[0]!.id).toBe("linear_bars-1-1");
        expect(second.map((widget) => widget.id)).toStrictEqual(["linear_bars-2-1", "linear_bars-2-2", "linear_bars-2-3"]);
        expect(next_free_id(document, "linear_bars")).toBe("linear_bars-2");
        expect(next_free_id(document, "view")).toBe("view-2");
    });

    it("adds any of the nine kinds as an ordinary widget with no type", () => {
        for (const kind of GAUGE_KINDS) {
            const widget = custom_of(kind, STYLE);
            expect(widget.kind).toBe(kind);
            expect(widget.type_ref).toBeUndefined();
            expect(widget.type_group).toBeUndefined();
            const errors = validate_display_document(document_of([widget], [STYLE]), { signals: CONTEXT.signals }).issues
                .filter((issue) => issue.severity === "error");
            expect(errors, kind).toStrictEqual([]);
            expect(check_design(document_of([widget], [STYLE]), CONTEXT).filter((issue) => issue.severity === "block"), kind).toStrictEqual([]);
        }
        expect(custom_of("columns", STYLE).channels).toHaveLength(4);
        expect(custom_of("lamp", STYLE).flags).toStrictEqual({ show_value: false, show_label: true, show_peak: false, show_level_bar: false });
    });

    it("customises a gauge into ordinary widgets, keeping type_ref", () => {
        const rim = gauge_of("rim_ring_centre", STYLE);
        const custom = customise(rim);
        expect(custom.every((widget) => widget.type_group === undefined && widget.type_ref === "rim_ring_centre")).toBe(true);
        expect(rim[0]!.type_group).toBeDefined();
        expect(gauge_members(view_of(rim), rim[1]!)).toHaveLength(3);
        expect(gauge_members(view_of(custom), custom[1]!)).toStrictEqual([custom[1]]);
    });

    it("makes a style record from any style's palette, offering the dark default first", () => {
        expect(default_palette_of(CONTEXT.styles, "rounded_ring")).toBe("activity_rings");
        expect(default_palette_of(CONTEXT.styles, "flat_block")).toBe("night_block");
        const borrowed = style_record_for(CONTEXT.styles, "rounded_ring", "flieger", "r-1");
        expect(borrowed).toMatchObject({ gauge_style: "rounded_ring", palette_id: "flieger", font_id: "oswald_500", name: "Rounded ring · Flieger" });
        const document = document_of([], [STYLE]);
        expect(matching_record(document, { ...record_of("rounded_ring"), id: "other" })?.id).toBe(STYLE.id);
        expect(matching_record(document, borrowed)).toBeUndefined();
    });
});

describe("step 2: the measurement", () => {
    it("lists the signals of the quantity's dictionary unit, and the proposed ones apart", () => {
        const boost = signal_choices(CATALOGUE, quantity("pressure_boost"), CONTEXT.signals);
        const fluid = signal_choices(CATALOGUE, quantity("pressure_fluid"), CONTEXT.signals);
        expect(boost.listed.map((signal) => signal.name)).toStrictEqual(["map_kpa"]);
        // The dictionary knows units, not quantities: both pressures list every kPa signal.
        expect(fluid).toStrictEqual(boost);
        expect(boost.proposed).toStrictEqual(["oil_pressure_kpa"]);
        const temperature = signal_choices(CATALOGUE, quantity("temperature"), CONTEXT.signals);
        expect(temperature.listed.map((signal) => signal.name)).toStrictEqual(["coolant_c", "intake_air_c"]);
        expect(temperature.proposed).toStrictEqual(["egt_1_c", "egt_2_c", "egt_3_c", "egt_4_c"]);
        expect(signal_choices(CATALOGUE, quantity("boolean"), CONTEXT.signals).listed.map((signal) => signal.name)).toStrictEqual(["mil_on"]);
    });

    it("knows each channel's quantity from its type, or from its unit option", () => {
        const [dual] = gauge_of("dual_arcs", STYLE);
        expect(channel_quantity(CATALOGUE, dual!, 0)?.id).toBe("pressure_boost");
        expect(channel_quantity(CATALOGUE, dual!, 1)?.id).toBe("mixture");
        const plain = { ...custom_of("dial", STYLE), channels: [{ ...custom_of("dial", STYLE).channels[0]!, unit: "bar" as const, gain: 0.01, offset: 0 }] };
        expect(channel_quantity(CATALOGUE, plain, 0)?.id).toBe("pressure_fluid");
        expect(channel_quantity(CATALOGUE, custom_of("lamp", STYLE), 0)?.id).toBe("boolean");
    });

    it("binds a signal of the same quantity without touching the scale, on every widget showing it", () => {
        const rim = gauge_of("rim_ring_centre", record_of("rounded_ring"));
        const view = view_of(rim);
        expect(linked_channels(view, rim[0]!, 0, false)).toStrictEqual([
            { widget_id: rim[0]!.id, channel_index: 0 },
            { widget_id: rim[2]!.id, channel_index: 0 }
        ]);
        const changed = apply_signal(CATALOGUE, view, rim[1]!.id, 0, "vehicle_speed", quantity("speed"));
        expect(changed.map((widget) => widget.id)).toStrictEqual([rim[1]!.id]);
        expect(changed[0]!.channels[0]).toStrictEqual({ ...rim[1]!.channels[0]!, signal_name: "vehicle_speed" });
    });

    it("resets the unit and loads the preset when the signal is of another quantity", () => {
        const dial = custom_of("dial", STYLE);
        const [rebound] = apply_signal(CATALOGUE, view_of([dial]), dial.id, 0, "coolant_c", quantity("temperature"));
        expect(rebound!.channels[0]).toMatchObject({
            signal_name: "coolant_c", source_unit: "degC", unit: "degC", gain: 1, offset: 0,
            scale: { minimum: 40, maximum: 130, decimals: 0, dirty_epsilon: 1 }, warn_hi: 110
        });
    });
});

describe("step 3: the unit", () => {
    it("is hidden when the quantity has one unit", () => {
        expect(unit_step_shown(quantity("rotation"))).toBe(false);
        expect(unit_step_shown(quantity("boolean"))).toBe(false);
        expect(unit_step_shown(quantity("temperature"))).toBe(true);
        expect(unit_step_shown(undefined)).toBe(false);
    });

    it("writes the conversion and the unit's preset, in the fields the kind takes", () => {
        const [dial] = gauge_of("boost_centre_zero", STYLE);
        const choice = { quantity: quantity("pressure_boost"), unit: "bar" as const, preset: preset("boost") };
        const [bar] = apply_unit(view_of([dial!]), dial!.id, 0, choice);
        expect(bar!.channels[0]).toMatchObject({
            source_unit: "kPa", unit: "bar", gain: 0.01, offset: -1.013,
            scale: { minimum: -1, maximum: 2, decimals: 2, dirty_epsilon: 0.01 }, warn_hi: 1.8, warn_lo: null, origin: 0, target: null
        });
        // A number takes no origin or target: the preset's origin is dropped.
        const [number] = gauge_of("strip_chart", STYLE);
        const [strip] = apply_unit(view_of([number!]), number!.id, 0, choice);
        expect(strip!.channels[0]).toMatchObject({ unit: "bar", origin: null, target: null, warn_hi: 1.8 });
        expect(preset_fields_for("lamp", 0)).toStrictEqual([]);
        expect(preset_fields_for("gforce", 0)).toStrictEqual(["minimum", "maximum", "decimals", "dirty_epsilon"]);
        expect(preset_fields_for("columns", 1)).toStrictEqual(["minimum", "maximum", "decimals", "dirty_epsilon"]);
    });

    it("writes a type channel's unit to every widget of the gauge that shows it", () => {
        const rim = gauge_of("rim_ring_centre", STYLE);
        const changed = apply_unit(view_of(rim), rim[1]!.id, 0, { quantity: quantity("speed"), unit: "mph", preset: preset("speed") });
        expect(changed.map((widget) => widget.id)).toStrictEqual([rim[1]!.id]);
        expect(changed[0]!.channels[0]).toMatchObject({ unit: "mph", gain: 0.621371, scale: { maximum: 190 } });
    });

    it("writes columns' unit and scale to every channel, and the thresholds to channel 0", () => {
        const [columns] = gauge_of("column_set", STYLE);
        const [fahrenheit] = apply_unit(view_of([columns!]), columns!.id, 2, { quantity: quantity("temperature"), unit: "degF", preset: preset("egt") });
        expect(fahrenheit!.channels.map((channel) => [channel.unit, channel.gain, channel.scale.maximum, channel.warn_hi])).toStrictEqual([
            ["degF", 1.8, 1850, 1650], ["degF", 1.8, 1850, null], ["degF", 1.8, 1850, null], ["degF", 1.8, 1850, null]
        ]);
        const [scaled] = apply_channel_fields(view_of([fahrenheit!]), fahrenheit!.id, 3, { scale: { maximum: 1900 } });
        expect(scaled!.channels.map((channel) => channel.scale.maximum)).toStrictEqual([1900, 1900, 1900, 1900]);
        const [labelled] = apply_channel_fields(view_of([fahrenheit!]), fahrenheit!.id, 3, { label: "CYL 4" });
        expect(labelled!.channels.map((channel) => channel.label)).toStrictEqual(["CYLINDER 1", "CYLINDER 2", "CYLINDER 3", "CYL 4"]);
    });

    it("says which preset fields the user edited, so the editor asks before replacing them", () => {
        const [dial] = gauge_of("boost_centre_zero", STYLE);
        expect(channel_preset(CATALOGUE, dial!, 0, quantity("pressure_boost"))?.id).toBe("boost");
        expect(edited_fields(CATALOGUE, dial!, 0)).toStrictEqual([]);
        const [edited] = apply_channel_fields(view_of([dial!]), dial!.id, 0, { scale: { maximum: 250 }, warn_hi: 240 });
        expect(edited_fields(CATALOGUE, edited!, 0)).toStrictEqual(["maximum", "warn_hi"]);
        const custom = custom_of("number", STYLE);
        expect(edited_fields(CATALOGUE, custom, 0)).toStrictEqual([]);
        expect(edited_fields(CATALOGUE, custom_of("lamp", STYLE), 0)).toStrictEqual([]);
    });

    it("writes a threshold only where the kind takes it", () => {
        const [gforce] = gauge_of("gforce_circle", STYLE);
        const [unchanged] = apply_channel_fields(view_of([gforce!]), gforce!.id, 0, { warn_hi: 1 });
        expect(unchanged!.channels[0]!.warn_hi).toBeNull();
    });
});

describe("the editor session in the designer's steps", () => {
    const session_with = (widgets: readonly GaugeInstance[]) => new EditorSession({
        ...document_of(widgets, [STYLE]),
        display_profile_id: DISPLAY_PROFILE_IDS.WAVESHARE_143_CO5300
    });

    it("adds a gauge's widgets in one step and replaces them in one step", () => {
        const session = session_with([]);
        const rim = gauge_of("rim_ring_centre", STYLE, empty_with(STYLE));
        expect(session.add_widgets(rim)).toStrictEqual({ changed: true });
        expect(session.state().selected_widget_ids).toStrictEqual(rim.map((widget) => widget.id));
        expect(session.add_widgets(rim)).toStrictEqual({ changed: false, reason: "duplicate_widget_id" });
        expect(session.replace_widgets(customise(rim))).toStrictEqual({ changed: true });
        expect(session.state().document.views[0]!.widgets.every((widget) => widget.type_group === undefined)).toBe(true);
        session.undo();
        expect(session.state().document.views[0]!.widgets.every((widget) => widget.type_group !== undefined)).toBe(true);
    });

    it("shares a style record, or points a gauge at a new one", () => {
        const session = session_with(gauge_of("big_number", STYLE));
        const [widget] = session.state().document.views[0]!.widgets;
        const ice = style_record_for(CONTEXT.styles, "rounded_ring", "ice", "rounded_ring-ice-1");
        expect(session.assign_style(ice, [widget!.id])).toStrictEqual({ changed: true });
        const state = session.state().document;
        expect(state.styles.map((style) => style.id)).toStrictEqual([STYLE.id, "rounded_ring-ice-1"]);
        expect(state.views[0]!.widgets[0]!.style_id).toBe("rounded_ring-ice-1");
        expect(session.update_style("rounded_ring-ice-1", { palette_id: "soft_slate", light_face: false })).toStrictEqual({ changed: true });
        expect(session.state().document.styles[1]).toMatchObject({ palette_id: "soft_slate", light_face: false });
    });

    it("re-IDs a pasted predefined gauge's group, so it is a gauge of its own", () => {
        const session = session_with(gauge_of("status_lamp", STYLE));
        session.select_widgets([session.state().document.views[0]!.widgets[0]!.id]);
        session.copy_selection();
        session.paste();
        const [first, second] = session.state().document.views[0]!.widgets;
        expect(second!.type_group!.id).not.toBe(first!.type_group!.id);
        expect(second!.type_group!.type_channels).toStrictEqual([0]);
    });

    it("adds, renames and deletes views, keeping one", () => {
        const session = session_with([]);
        expect(session.add_view("view-2", "Track")).toStrictEqual({ changed: true });
        expect(session.state().selected_view_id).toBe("view-2");
        expect(session.rename_view("view-2", "Pull")).toStrictEqual({ changed: true });
        expect(session.delete_view("view-2")).toStrictEqual({ changed: true });
        expect(session.delete_view("view-1")).toStrictEqual({ changed: false, reason: "last_view" });
        expect(session.state().selected_view_id).toBe("view-1");
        expect(PANEL.width_px).toBe(466);
    });
});
