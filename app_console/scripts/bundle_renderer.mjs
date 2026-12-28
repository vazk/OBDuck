// Bundle the browser-facing renderer and its framework-independent editor dependencies.
// Electron still loads one local script under the existing context-isolated sandbox; esbuild is
// a development dependency and no bundler code ships in the application.
//
// The renderer has no file system, so the gauge designer's sources are bundled into it as data:
// schema/gauge_catalogue/types.json and design_rules.json, schema/gauge_styles/index.json and every
// style.json it lists, and the catalogue's example screens in rounded_ring, as the global
// OBDUCK_DESIGNER_SOURCES (src/renderer/designer_data.ts). The renderer parses and checks them with
// the same code the tests run on the files.

import { build } from "esbuild";
import { readdirSync, readFileSync } from "node:fs";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

const APP_ROOT = join(dirname(fileURLToPath(import.meta.url)), "..");
const SCHEMA = join(APP_ROOT, "..", "schema");

const read_json = (path) => JSON.parse(readFileSync(path, "utf8"));

const style_index = read_json(join(SCHEMA, "gauge_styles", "index.json"));
const SCREENS = join(SCHEMA, "gauge_catalogue", "screens", "rounded_ring");
const designer_sources = {
    types: read_json(join(SCHEMA, "gauge_catalogue", "types.json")),
    design_rules: read_json(join(SCHEMA, "gauge_catalogue", "design_rules.json")),
    style_index,
    styles: Object.fromEntries(style_index.styles.map((style) =>
        [style.style_id, read_json(join(SCHEMA, "gauge_styles", style.style_id, "style.json"))])),
    screens: Object.fromEntries(readdirSync(SCREENS).filter((name) => name.endsWith(".json")).sort()
        .map((name) => [name.replace(/\.json$/u, ""), read_json(join(SCREENS, name))]))
};

await build({
    entryPoints: [join(APP_ROOT, "src", "renderer", "renderer.ts")],
    outfile: join(APP_ROOT, "dist", "renderer", "renderer.js"),
    bundle: true,
    format: "iife",
    platform: "browser",
    target: "es2022",
    sourcemap: true,
    define: { OBDUCK_DESIGNER_SOURCES: JSON.stringify(designer_sources) },
    // Licence notices (/*! ... */) of code copied into the bundle, such as device_icons.ts's
    // Lucide icons, ship at the end of the file, as their licences require.
    legalComments: "eof"
});
