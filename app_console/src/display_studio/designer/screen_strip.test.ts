import { describe, expect, it } from "vitest";

import type { DisplayDocument } from "../domain/model";
import { adjacent_screen, fit_strip, screen_strip, strip_items, strip_room } from "./screen_strip";
import { document_of, gauge_of, record_of } from "./test_support";

const STYLE = record_of("rounded_ring");

/** A layout of `count` screens named S1, S2 … with IDs s1, s2 …; the first holds a gauge. */
const layout = (count: number): DisplayDocument => {
    const base = document_of(gauge_of("big_number", STYLE), [STYLE]);
    return {
        ...base,
        views: Array.from({ length: count }, (_, index) => ({
            id: `s${String(index + 1)}`,
            name: `S${String(index + 1)}`,
            widgets: index === 0 ? base.views[0]!.widgets : []
        }))
    };
};

const ids = (entries: readonly { view_id: string }[]): string[] => entries.map((entry) => entry.view_id);

describe("the screens side by side", () => {
    it("keeps swipe order, the selected screen in the centre and its nearest neighbours either side", () => {
        const strip = screen_strip(layout(6), "s4", 2, 8);
        expect(ids(strip.before)).toStrictEqual(["s2", "s3"]);
        expect(strip.selected).toStrictEqual({ view_id: "s4", name: "S4", index: 3, widgets: 0 });
        expect(ids(strip.after)).toStrictEqual(["s5", "s6"]);
        expect(strip.hidden_before).toStrictEqual({ count: 1, next: "s1" });
        expect(strip.hidden_after).toStrictEqual({ count: 0, next: null });
        expect(strip.total).toBe(6);
    });

    it("counts the screens beyond the neighbours, and a click on the count selects the nearest of them", () => {
        const strip = screen_strip(layout(8), "s5", 1, 8);
        expect(ids(strip.before)).toStrictEqual(["s4"]);
        expect(ids(strip.after)).toStrictEqual(["s6"]);
        expect(strip.hidden_before).toStrictEqual({ count: 3, next: "s3" });
        expect(strip.hidden_after).toStrictEqual({ count: 2, next: "s7" });
    });

    it("shows nothing beside a lone screen, and at the ends only the side that has screens", () => {
        const lone = screen_strip(layout(1), "s1", 2, 8);
        expect([lone.before, lone.after]).toStrictEqual([[], []]);
        expect(lone.selected.widgets).toBe(1);
        const first = screen_strip(layout(3), "s1", 2, 8);
        expect([ids(first.before), ids(first.after)]).toStrictEqual([[], ["s2", "s3"]]);
        const last = screen_strip(layout(3), "s3", 2, 8);
        expect([ids(last.before), ids(last.after)]).toStrictEqual([["s1", "s2"], []]);
    });

    it("hides every neighbour when none fit, and still counts them", () => {
        const strip = screen_strip(layout(3), "s2", 0, 8);
        expect([strip.before, strip.after]).toStrictEqual([[], []]);
        expect([strip.hidden_before, strip.hidden_after]).toStrictEqual([{ count: 1, next: "s1" }, { count: 1, next: "s3" }]);
    });

    it("offers + only below the layout's screen limit", () => {
        expect(screen_strip(layout(7), "s1", 1, 8).can_add).toBe(true);
        expect(screen_strip(layout(8), "s1", 1, 8).can_add).toBe(false);
    });

    it("falls back to the first screen for a selection the layout does not have", () => {
        expect(screen_strip(layout(3), "gone", 1, 8).selected.view_id).toBe("s1");
    });

    it("steps through the screens in swipe order, and stops at either end", () => {
        const document = layout(3);
        expect(adjacent_screen(document, "s2", 1)).toBe("s3");
        expect(adjacent_screen(document, "s2", -1)).toBe("s1");
        expect(adjacent_screen(document, "s3", 1)).toBeNull();
        expect(adjacent_screen(document, "gone", 1)).toBeNull();
    });

    it("keeps the selected screen centred while that leaves it its full size, and gives it the room otherwise", () => {
        const wide = strip_room(900, ["screen"], ["screen", "add"], 381, 96);
        expect(wide).toStrictEqual({ compact: false, face_px: 96, before_px: 118, after_px: 176, centred: true, reserve_px: 352 });
        const tight = strip_room(700, ["screen"], ["screen", "add"], 381, 96);
        expect(tight).toMatchObject({ centred: false, reserve_px: 294 });
        // Below 640 px the counts and "+" are smaller, and a count and "+" share one column.
        expect(strip_room(450, ["more"], ["screen", "more", "add"], 381, 64)).toStrictEqual({ compact: true, face_px: 64, before_px: 50, after_px: 132, centred: false, reserve_px: 182 });
    });
});

describe("how many neighbours fit, and how large", () => {
    const fit = (count: number, selected: string, width: number, panel_px = 381) => fit_strip(layout(count), selected, 8, width, panel_px);
    const shown = (result: ReturnType<typeof fit>): [string[], string[], number] => [ids(result.strip.before), ids(result.strip.after), result.room.face_px];

    it("shows two neighbours each side at half the selected screen's size when they fit", () => {
        const wide = fit(5, "s3", 1600);
        expect(shown(wide)).toStrictEqual([["s1", "s2"], ["s4", "s5"], 191]);
        expect(wide.room).toMatchObject({ centred: true, reserve_px: 968 });
        expect(strip_items(wide.strip)).toStrictEqual({ before: ["screen", "screen"], after: ["screen", "screen", "add"] });
    });

    it("shows fewer neighbours before smaller ones: one each side at half rather than two smaller", () => {
        expect(shown(fit(5, "s3", 1300))).toStrictEqual([["s2"], ["s4"], 191]);
    });

    it("shrinks the last neighbour each side down to a third of the selected screen, centred, then shows none", () => {
        const laptop = fit(5, "s3", 884);
        expect(shown(laptop)).toStrictEqual([["s2"], ["s4"], 147]);
        expect(laptop.room).toMatchObject({ centred: true, before_px: 223, after_px: 227 });
        expect([laptop.strip.hidden_before.count, laptop.strip.hidden_after.count]).toStrictEqual([1, 1]);
        const narrower = fit(5, "s3", 724);
        expect(shown(narrower)).toStrictEqual([[], [], 0]);
        expect(narrower.room).toMatchObject({ centred: true, before_px: 54, after_px: 58 });
        expect([narrower.strip.hidden_before.count, narrower.strip.hidden_after.count]).toStrictEqual([2, 2]);
    });

    it("gives the selected screen's room to the counts and + only when they alone do not fit", () => {
        expect(fit(5, "s3", 436).room).toMatchObject({ compact: true, face_px: 0, centred: false, reserve_px: 100 });
    });

    it("never draws a neighbour under the floor, even beside a small selected screen", () => {
        // A third of 180 px is 60, under the 80 px floor.
        expect(fit(2, "s1", 488, 180).room.face_px).toBe(0);
        expect(fit(2, "s1", 528, 180).room.face_px).toBe(90);
    });
});
