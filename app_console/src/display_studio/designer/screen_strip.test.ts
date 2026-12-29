import { describe, expect, it } from "vitest";

import type { DisplayDocument } from "../domain/model";
import { adjacent_screen, neighbours_that_fit, screen_strip, strip_room } from "./screen_strip";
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

    it("fits two neighbours each side in a wide centre, one in a narrow one, none in a very narrow one", () => {
        expect([neighbours_that_fit(1200), neighbours_that_fit(700), neighbours_that_fit(300)]).toStrictEqual([2, 1, 0]);
    });

    it("keeps the selected screen centred while that leaves it its full size, and gives it the room otherwise", () => {
        const wide = strip_room(900, ["screen"], ["screen", "add"], 381);
        expect(wide).toStrictEqual({ compact: false, before_px: 110, after_px: 168, centred: true, reserve_px: 336 });
        const tight = strip_room(700, ["screen"], ["screen", "add"], 381);
        expect(tight).toMatchObject({ centred: false, reserve_px: 278 });
        // Below 640 px the neighbours and "+" are smaller.
        expect(strip_room(450, ["more"], ["screen", "add"], 381)).toStrictEqual({ compact: true, before_px: 50, after_px: 116, centred: false, reserve_px: 166 });
    });
});
