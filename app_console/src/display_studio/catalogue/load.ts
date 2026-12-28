// Reading the gauge catalogue's files: main process and tests only, since the renderer has no file
// system. `gauge_catalogue.ts` and `screens.ts` take what this reads as data.

import { readdirSync, readFileSync } from "node:fs";
import { join } from "node:path";

import { parse_gauge_catalogue, type GaugeCatalogue } from "./gauge_catalogue";
import { parse_gauge_style_book, type GaugeStyleBook } from "./gauge_styles";

/** `schema/gauge_catalogue/` under a repository root. */
export const catalogue_directory = (repository_root: string): string => join(repository_root, "schema", "gauge_catalogue");

const read_json = (path: string): unknown => JSON.parse(readFileSync(path, "utf8")) as unknown;

/** `types.json` and `design_rules.json`, parsed and checked. */
export const load_gauge_catalogue = (repository_root: string): GaugeCatalogue => {
    const directory = catalogue_directory(repository_root);
    return parse_gauge_catalogue(read_json(join(directory, "types.json")), read_json(join(directory, "design_rules.json")));
};

/** `schema/gauge_styles/index.json` and every `style.json` it lists, raw, by style ID: what the
 * renderer is given as data and `parse_gauge_style_book()` reads. */
export const read_gauge_style_sources = (repository_root: string): { index: unknown; styles: Record<string, unknown> } => {
    const directory = join(repository_root, "schema", "gauge_styles");
    const index = read_json(join(directory, "index.json"));
    const entries = (index as { styles?: { style_id?: unknown }[] }).styles ?? [];
    const styles: Record<string, unknown> = {};
    for (const entry of entries) {
        if (typeof entry.style_id === "string") {
            styles[entry.style_id] = read_json(join(directory, entry.style_id, "style.json"));
        }
    }
    return { index, styles };
};

/** Every style, parsed and checked. */
export const load_gauge_style_book = (repository_root: string): GaugeStyleBook => {
    const sources = read_gauge_style_sources(repository_root);
    return parse_gauge_style_book(sources.index, sources.styles);
};

/** The example screens of one style, `screens/<style_id>/*.json`, by file name, in name order. */
export const load_catalogue_screens = (repository_root: string, style_id: string): [string, unknown][] => {
    const directory = join(catalogue_directory(repository_root), "screens", style_id);
    return readdirSync(directory)
        .filter((name) => name.endsWith(".json"))
        .sort()
        .map((name) => [name, read_json(join(directory, name))]);
};
