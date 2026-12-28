// Shared by the designer's tests: the catalogue, the styles and the dictionary from the repository,
// and small builders. Not imported by product code.

import { resolve } from "node:path";

import { load_gauge_catalogue, load_gauge_style_book } from "../catalogue/load";
import { create_display_document } from "../domain/defaults";
import type { GaugeStyleId } from "../domain/gauge_enums";
import type { DisplayDocument, GaugeInstance, GaugeStyle } from "../domain/model";
import { DISPLAY_PROFILE_IDS } from "../domain/profiles";
import { SIGNAL_CATALOG } from "../signals/catalog";
import type { DesignerContext } from "./design_check";
import { create_custom_widget, create_gauge, default_palette_of, style_record_for, type Panel } from "./flow";

export const REPOSITORY = resolve(process.cwd(), "..");

export const CONTEXT: DesignerContext = {
    catalogue: load_gauge_catalogue(REPOSITORY),
    styles: load_gauge_style_book(REPOSITORY),
    signals: SIGNAL_CATALOG
};

export const PANEL: Panel = { width_px: 466, height_px: 466 };

/** A record of `gauge_style` in `palette_id`, or the style's dark default. */
export const record_of = (gauge_style: GaugeStyleId, palette_id?: string, id = `${gauge_style}-style`): GaugeStyle =>
    style_record_for(CONTEXT.styles, gauge_style, palette_id ?? default_palette_of(CONTEXT.styles, gauge_style), id);

/** A one-view document holding `widgets`, with `styles` as its only records. */
export const document_of = (widgets: readonly GaugeInstance[], styles: readonly GaugeStyle[]): DisplayDocument => {
    const base = create_display_document({ id: "designer", name: "Designer", display_profile_id: DISPLAY_PROFILE_IDS.WAVESHARE_143_CO5300 });
    return { ...base, styles: [...styles], views: [{ id: "view-1", name: "Main", widgets: [...widgets] }] };
};

/** An empty document whose only record is `style`. */
export const empty_with = (style: GaugeStyle): DisplayDocument => document_of([], [style]);

/** A predefined gauge of `type_id` in `style`, as the toolbox builds it. */
export const gauge_of = (type_id: string, style: GaugeStyle, document: DisplayDocument = empty_with(style)): GaugeInstance[] => {
    const type = CONTEXT.catalogue.types.find((candidate) => candidate.type_id === type_id);
    if (type === undefined) {
        throw new Error(`no type ${type_id}`);
    }
    return create_gauge(CONTEXT, document, type, style, PANEL);
};

/** A custom widget of `kind` at `bounds`. */
export const custom_of = (kind: GaugeInstance["kind"], style: GaugeStyle, bounds?: GaugeInstance["bounds"]): GaugeInstance => {
    const widget = create_custom_widget(CONTEXT, empty_with(style), kind, style, PANEL);
    return bounds === undefined ? widget : { ...widget, bounds: { ...bounds } };
};
