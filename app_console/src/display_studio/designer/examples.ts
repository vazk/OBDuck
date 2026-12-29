// The layouts Display Studio starts from: an empty one ("New layout"), or one of the catalogue's six
// example screens ("Sample screens"), in rounded_ring as the catalogue draws them or restyled into
// another style's default palette. A sample loads as predefined gauges: each widget's gauge is
// worked back from its type's recipe (`document_from_screen()`). And the rule for when replacing
// the layout on screen asks first.
//
// Pure: the renderer has the screens bundled as data, the tests read them from the repository.

import { create_display_document } from "../domain/defaults";
import type { GaugeStyleId } from "../domain/gauge_enums";
import type { DisplayDocument } from "../domain/model";
import type { DisplayProfileId } from "../domain/profiles";
import { document_from_screen } from "../catalogue/screens";
import type { GaugeStyleBook } from "../catalogue/gauge_styles";
import type { DesignerContext } from "./design_check";
import { default_palette_of, style_record_for } from "./flow";

export interface ExampleScreen {
    /** The screen's file name without `.json`: `01_big_dial`. */
    key: string;
    /** "Big dial". */
    name: string;
    /** The catalogue's note on what the screen shows. */
    note: string;
    screen: unknown;
}

/** A screen's file name as words: `04_rim_ring` is "Rim ring", `06_xy_pull` "XY pull". */
export const example_name = (key: string): string => {
    const words = key.replace(/^\d+_/u, "").split("_");
    return words.map((word, index) => word === "xy" ? "XY" : index === 0 ? word.charAt(0).toUpperCase() + word.slice(1) : word).join(" ");
};

/** The example screens, by file name (with or without `.json`), in name order. */
export const example_screens = (screens: Readonly<Record<string, unknown>>): ExampleScreen[] =>
    Object.keys(screens).sort().map((file) => {
        const screen = screens[file];
        const key = file.replace(/\.json$/u, "");
        const note = typeof screen === "object" && screen !== null && typeof (screen as { note?: unknown }).note === "string"
            ? (screen as { note: string }).note
            : "";
        return { key, name: example_name(key), note, screen };
    });

/** Every style record of `document` turned into `gauge_style` in its default palette, keeping each
 * record's ID, so the widgets that name it follow. */
export const restyle_document = (document: DisplayDocument, book: GaugeStyleBook, gauge_style: GaugeStyleId): DisplayDocument => ({
    ...document,
    styles: document.styles.map((style) => style.gauge_style === gauge_style
        ? style
        : style_record_for(book, gauge_style, default_palette_of(book, gauge_style), style.id))
});

/** An example as a document for `display_profile_id`, in rounded_ring or restyled, its gauges
 * predefined. */
export const example_document = (
    example: ExampleScreen,
    display_profile_id: DisplayProfileId,
    context: Pick<DesignerContext, "catalogue" | "styles">,
    gauge_style: GaugeStyleId = "rounded_ring"
): DisplayDocument => {
    const document = document_from_screen(example.screen, {
        id: `example-${example.key.replace(/_/gu, "-")}`,
        name: example.name,
        display_profile_id,
        catalogue: context.catalogue
    });
    return gauge_style === "rounded_ring" ? document : restyle_document(document, context.styles, gauge_style);
};

/** An empty layout: one view, no widgets, no style records (the designer adds the records its
 * gauges use). */
export const empty_layout = (display_profile_id: DisplayProfileId, id: string): DisplayDocument =>
    ({ ...create_display_document({ id, name: "New layout", display_profile_id }), styles: [] });

/** A fingerprint of a document as saved, to tell later edits from it. */
export const layout_fingerprint = (document: DisplayDocument): string => JSON.stringify({ ...document, revision: 0 });

/**
 * Whether replacing the layout on screen loses work: it has a widget, and it is not as it was last
 * saved, exported, loaded or started (`baseline`, null when none of those happened this session).
 */
export const replacing_loses_work = (document: DisplayDocument, baseline: string | null): boolean =>
    document.views.some((view) => view.widgets.length > 0) && layout_fingerprint(document) !== baseline;
