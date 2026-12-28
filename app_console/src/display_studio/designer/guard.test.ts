import { describe, expect, it } from "vitest";

import type { DisplayDocument, GaugeInstance } from "../domain/model";
import { EditorSession } from "../editor/editor_session";
import { bundle_counters, limit_block, view_counters } from "./counters";
import { customise, next_free_id, style_record_for } from "./flow";
import { designer_guard } from "./guard";
import { CONTEXT, custom_of, document_of, gauge_of, record_of } from "./test_support";

const LIMITS = CONTEXT.catalogue.rules.limits;
const STYLE = record_of("rounded_ring");

const session_of = (document: DisplayDocument): EditorSession => new EditorSession(document, { guard: designer_guard(CONTEXT) });

const blocked = (result: ReturnType<EditorSession["add_widget"]>): string =>
    !result.changed && result.reason === "blocked" ? result.message : `not blocked: ${JSON.stringify(result)}`;

/** `count` custom numbers with IDs of their own. */
const numbers = (count: number, document: DisplayDocument): GaugeInstance[] =>
    Array.from({ length: count }, (_, index) => ({ ...custom_of("number", STYLE), id: `${next_free_id(document, "n")}-${String(index)}` }));

describe("the counters", () => {
    it("count widgets and channels per view, a signal shown twice counting twice", () => {
        const view = document_of(gauge_of("rim_ring_centre", STYLE), [STYLE]).views[0]!;
        expect(view_counters(view, LIMITS)).toStrictEqual({
            widgets: { count: 3, limit: 8, at_limit: false, over: false },
            channels: { count: 3, limit: 16, at_limit: false, over: false }
        });
    });

    it("count views and the distinct style records the widgets use", () => {
        const ice = style_record_for(CONTEXT.styles, "rounded_ring", "ice", "ice-1");
        const same_as_style = { ...STYLE, id: "copy" };
        const widgets = [custom_of("dial", STYLE), { ...custom_of("lamp", ice), id: "lamp-2" }, { ...custom_of("bar", same_as_style), id: "bar-2" }];
        const counters = bundle_counters(document_of(widgets, [STYLE, ice, same_as_style, record_of("flat_block")]), LIMITS);
        expect(counters).toStrictEqual({
            views: { count: 1, limit: 8, at_limit: false, over: false },
            styles: { count: 2, limit: 16, at_limit: false, over: false }
        });
    });

    it("block an action that would pass a limit, naming the limit", () => {
        const eight = document_of(numbers(8, document_of([], [STYLE])), [STYLE]);
        expect(view_counters(eight.views[0]!, LIMITS).widgets.at_limit).toBe(true);
        expect(limit_block(eight, { view_id: "view-1", widgets: 1, channels: 1 }, LIMITS)).toMatch(/at most 8 widgets: "Main" has 8/u);
        const quads = document_of([0, 1, 2, 3].flatMap(() => gauge_of("quad_split", STYLE)).slice(0, 7), [STYLE]);
        expect(limit_block(quads, { view_id: "view-1", widgets: 1, channels: 2 }, LIMITS)).toBeNull();
        const sixteen = document_of([...gauge_of("column_set", STYLE), { ...gauge_of("column_set", STYLE)[0]!, id: "c2" },
            { ...gauge_of("column_set", STYLE)[0]!, id: "c3" }, { ...gauge_of("column_set", STYLE)[0]!, id: "c4" }], [STYLE]);
        expect(limit_block(sixteen, { view_id: "view-1", widgets: 1, channels: 1 }, LIMITS)).toMatch(/at most 16 channels/u);
        const eight_views = { ...eight, views: Array.from({ length: 8 }, (_, index) => ({ id: `v${String(index)}`, name: "V", widgets: [] })) };
        expect(limit_block(eight_views, { views: 1 }, LIMITS)).toBe("A layout holds at most 8 views.");
    });

    it("block a seventeenth style record, and not a record the widgets already use", () => {
        const records = Array.from({ length: 16 }, (_, index) => ({ ...STYLE, id: `s${String(index)}`, colors: { ...STYLE.colors, accent_rgb: index } }));
        const widgets = records.map((record, index) => ({ ...custom_of("lamp", record), id: `lamp-${String(index)}` }));
        const document = { ...document_of(widgets, records), views: [{ id: "view-1", name: "Main", widgets: widgets.slice(0, 8) },
            { id: "view-2", name: "Two", widgets: widgets.slice(8) }] };
        expect(bundle_counters(document, LIMITS).styles).toMatchObject({ count: 16, at_limit: true });
        expect(limit_block(document, { styles: [{ ...STYLE, id: "new", colors: { ...STYLE.colors, accent_rgb: 99 } }] }, LIMITS)).toMatch(/at most 16 style records/u);
        expect(limit_block(document, { styles: [{ ...records[3]!, id: "again" }] }, LIMITS)).toBeNull();
    });
});

describe("the designer's guard", () => {
    it("blocks a ninth widget and names the limit", () => {
        const document = document_of(numbers(8, document_of([], [STYLE])), [STYLE]);
        const session = session_of(document);
        expect(blocked(session.add_widget({ ...custom_of("lamp", STYLE), id: "lamp-9" }))).toBe("A view holds at most 8 widgets.");
        expect(session.state().can_undo).toBe(false);
    });

    it("blocks an edit that takes a content shape out of the safe circle, and lets the rest through", () => {
        const session = session_of(document_of([custom_of("number", STYLE, { x: 143, y: 173, width: 180, height: 120 })], [STYLE]));
        const [widget] = session.state().document.views[0]!.widgets;
        session.select_widgets([widget!.id]);
        expect(session.move_selection(-60, -60, false)).toStrictEqual({ changed: true });
        expect(blocked(session.move_selection(-60, -60, false))).toMatch(/outside the round panel's safe circle/u);
        expect(session.state().document.views[0]!.widgets[0]!.bounds).toMatchObject({ x: 83, y: 113 });
    });

    it("blocks a label the Gauge cannot draw", () => {
        const session = session_of(document_of(gauge_of("big_number", STYLE), [STYLE]));
        const [widget] = session.state().document.views[0]!.widgets;
        expect(blocked(session.update_widget(widget!.id, { channel: { label: "INTAKE °C" } }))).toMatch(/printable ASCII/u);
        expect(session.update_widget(widget!.id, { channel: { label: "INTAKE" } })).toStrictEqual({ changed: true });
    });

    it("flags, and does not block or resize, widgets a style change leaves too small", () => {
        const dial = { ...custom_of("dial", STYLE), bounds: { x: 163, y: 163, width: 140, height: 140 } };
        const session = session_of(document_of([dial], [STYLE]));
        expect(session.update_style(STYLE.id, { gauge_style: "fine_line" })).toStrictEqual({ changed: true });
        expect(session.state().document.views[0]!.widgets[0]!.bounds.width).toBe(140);
        // Any other edit now passes too: the block was already there.
        expect(session.update_widget(dial.id, { channel: { label: "OIL" } })).toStrictEqual({ changed: true });
    });

    it("keeps a predefined gauge's layout until it is customised, and moves it as one", () => {
        const session = session_of(document_of(gauge_of("number_with_bar", STYLE), [STYLE]));
        const [number, bar] = session.state().document.views[0]!.widgets;
        expect(blocked(session.update_widget(number!.id, { bounds: { width: 300 } }))).toMatch(/press Customise to change its size/u);
        expect(blocked(session.update_widget(bar!.id, { flags: { show_value: true } }))).toMatch(/what it shows/u);
        session.select_widgets([bar!.id]);
        expect(blocked(session.move_selection(0, -4, false))).toMatch(/moves as one/u);
        session.select_widgets([number!.id, bar!.id]);
        expect(session.move_selection(0, -4, false)).toStrictEqual({ changed: true });
        // The measurement, label, scale and thresholds stay editable.
        expect(session.update_widget(number!.id, { channel: { label: "AFR" } })).toStrictEqual({ changed: true });
        const widgets = session.state().document.views[0]!.widgets;
        expect(session.replace_widgets(customise(widgets))).toStrictEqual({ changed: true });
        expect(session.update_widget(number!.id, { bounds: { width: 300 } })).toStrictEqual({ changed: true });
    });
});
