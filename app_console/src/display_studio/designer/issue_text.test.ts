import { describe, expect, it } from "vitest";

import { check_design } from "./design_check";
import { customise } from "./flow";
import { issue_gauges, issue_line_text, issue_subject, issues_plain_text, type IssueLine } from "./issue_text";
import { gauge_name } from "./names";
import { CONTEXT, custom_of, document_of, gauge_of, record_of } from "./test_support";

const CATALOGUE = CONTEXT.catalogue;
const STYLE = record_of("rounded_ring");
const type_name = (type_id: string): string => CATALOGUE.types.find((type) => type.type_id === type_id)!.name;

describe("naming an issue's gauges", () => {
    it("names a gauge by its type and label, a customised one as such, and a custom widget by its kind", () => {
        const sweep = gauge_of("sweep_arc", STYLE);
        expect(gauge_name(CATALOGUE, sweep[0]!)).toBe(`${type_name("sweep_arc")} "ARC"`);
        expect(gauge_name(CATALOGUE, customise(sweep)[0]!)).toBe(`${type_name("sweep_arc")} (customised) "ARC"`);
        const dial = { ...custom_of("dial", STYLE), channels: custom_of("dial", STYLE).channels.map((channel) => ({ ...channel, label: "" })) };
        expect(gauge_name(CATALOGUE, dial)).toBe("Dial");
    });

    it("names a predefined gauge once however many of its widgets an issue is about", () => {
        const rim = gauge_of("rim_ring_centre", STYLE);
        const document = document_of(rim, [STYLE]);
        const issue = { view_id: "view-1", widget_ids: rim.map((widget) => widget.id), message: "A field is wrong." };
        expect(issue_gauges(CATALOGUE, document, issue)).toStrictEqual([`${type_name("rim_ring_centre")} "RIM"`]);
        expect(issue_subject(CATALOGUE, document, issue)).toBe(`${type_name("rim_ring_centre")} "RIM"`);
    });

    it("names the gauges in the designer's own messages, so the subject adds none there", () => {
        const rim = gauge_of("rim_ring_centre", STYLE);
        const sweep = gauge_of("sweep_arc", STYLE, document_of(rim, [STYLE]));
        const both = document_of([...rim, ...sweep], [STYLE]);
        const overlap = check_design(both, CONTEXT).find((issue) => issue.code === "OVERLAP")!;
        expect(overlap.message).toContain(`${type_name("rim_ring_centre")} "RIM" and ${type_name("sweep_arc")} "ARC" overlap.`);
        expect(issue_subject(CATALOGUE, both, overlap)).toBeNull();
    });

    it("writes every issue as plain text, one per line, with its view and the gauges its message does not name", () => {
        const sweep = gauge_of("sweep_arc", STYLE);
        const document = { ...document_of(sweep, [STYLE]), name: "Road / track" };
        const lines: IssueLine[] = [
            { severity: "block", label: "Blocked", view_id: "view-1", widget_ids: [sweep[0]!.id], message: "The label has a character the Gauge cannot draw." },
            { severity: "warn", label: "Warning", view_id: "view-1", widget_ids: [sweep[0]!.id], message: `${type_name("sweep_arc")} "ARC" is near the badge.` },
            { severity: "warn", label: "Warning", view_id: null, widget_ids: [], message: "A light face glares." }
        ];
        expect(issue_line_text(CATALOGUE, document, lines[0]!)).toBe(`[Blocked] Main · ${type_name("sweep_arc")} "ARC": The label has a character the Gauge cannot draw.`);
        expect(issues_plain_text(CATALOGUE, document, lines)).toBe([
            "Road / track: 3 issues",
            `[Blocked] Main · ${type_name("sweep_arc")} "ARC": The label has a character the Gauge cannot draw.`,
            `[Warning] Main: ${type_name("sweep_arc")} "ARC" is near the badge.`,
            "[Warning] Layout: A light face glares."
        ].join("\n"));
    });
});
