// The gauge designer's catalogue, styles and dictionary in the window.
//
// The renderer has no file system: `scripts/bundle_renderer.mjs` bundles the catalogue's and the
// styles' JSON as `OBDUCK_DESIGNER_SOURCES`, and they are parsed and checked here by the same code
// the tests run on the files, so a source that does not hold together fails as the window loads.

import { parse_gauge_catalogue } from "../display_studio/catalogue/gauge_catalogue";
import { parse_gauge_style_book } from "../display_studio/catalogue/gauge_styles";
import type { DesignerContext } from "../display_studio/designer/design_check";
import { SIGNAL_CATALOG } from "../display_studio/signals/catalog";

declare const OBDUCK_DESIGNER_SOURCES: {
    types: unknown;
    design_rules: unknown;
    style_index: unknown;
    styles: Record<string, unknown>;
};

export const DESIGNER_CONTEXT: DesignerContext = {
    catalogue: parse_gauge_catalogue(OBDUCK_DESIGNER_SOURCES.types, OBDUCK_DESIGNER_SOURCES.design_rules),
    styles: parse_gauge_style_book(OBDUCK_DESIGNER_SOURCES.style_index, OBDUCK_DESIGNER_SOURCES.styles),
    signals: SIGNAL_CATALOG
};
