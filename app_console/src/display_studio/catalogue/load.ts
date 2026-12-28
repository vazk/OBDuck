// Reading the gauge catalogue's files: main process and tests only, since the renderer has no file
// system. `gauge_catalogue.ts` and `screens.ts` take what this reads as data.

import { readdirSync, readFileSync } from "node:fs";
import { join } from "node:path";

import { parse_gauge_catalogue, type GaugeCatalogue } from "./gauge_catalogue";

/** `schema/gauge_catalogue/` under a repository root. */
export const catalogue_directory = (repository_root: string): string => join(repository_root, "schema", "gauge_catalogue");

const read_json = (path: string): unknown => JSON.parse(readFileSync(path, "utf8")) as unknown;

/** `types.json` and `design_rules.json`, parsed and checked. */
export const load_gauge_catalogue = (repository_root: string): GaugeCatalogue => {
    const directory = catalogue_directory(repository_root);
    return parse_gauge_catalogue(read_json(join(directory, "types.json")), read_json(join(directory, "design_rules.json")));
};

/** The example screens of one style, `screens/<style_id>/*.json`, by file name, in name order. */
export const load_catalogue_screens = (repository_root: string, style_id: string): [string, unknown][] => {
    const directory = join(catalogue_directory(repository_root), "screens", style_id);
    return readdirSync(directory)
        .filter((name) => name.endsWith(".json"))
        .sort()
        .map((name) => [name, read_json(join(directory, name))]);
};
