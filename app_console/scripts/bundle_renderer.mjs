// Bundle the browser-facing renderer and its framework-independent editor dependencies.
// Electron still loads one local script under the existing context-isolated sandbox; esbuild is
// a development dependency and no bundler code ships in the application.

import { build } from "esbuild";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

const APP_ROOT = join(dirname(fileURLToPath(import.meta.url)), "..");

await build({
    entryPoints: [join(APP_ROOT, "src", "renderer", "renderer.ts")],
    outfile: join(APP_ROOT, "dist", "renderer", "renderer.js"),
    bundle: true,
    format: "iife",
    platform: "browser",
    target: "es2022",
    sourcemap: true,
    // Licence notices (/*! ... */) of code copied into the bundle, such as device_icons.ts's
    // Lucide icons, ship at the end of the file, as their licences require.
    legalComments: "eof"
});
