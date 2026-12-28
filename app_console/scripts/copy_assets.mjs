// `tsc` only emits JavaScript. Copy the non-TypeScript renderer assets into `dist/` so the
// compiled main process can load them with a path relative to its own location.
//
// The gauge preview's typefaces ship too (docs/18-gauge-styles.md "Fonts": the Console ships the
// same font files, each with its licence file). Each face's latin WOFF2 and its package's LICENSE
// go to `dist/renderer/fonts/<package>/`, and `fonts.css` declares them. The list of faces is
// `src/display_studio/preview/fonts.ts`, read from its compiled form.
import { cp, mkdir, writeFile } from "node:fs/promises";
import { createRequire } from "node:module";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

const APP_ROOT = join(dirname(fileURLToPath(import.meta.url)), "..");
const RENDERER_OUT = join(APP_ROOT, "dist", "renderer");

const RENDERER_ASSETS = ["index.html", "renderer.css"];

const ASSETS = RENDERER_ASSETS.map((name) => ({
    from: join(APP_ROOT, "src", "renderer", name),
    to: join(RENDERER_OUT, name)
}));

for (const asset of ASSETS) {
    await mkdir(dirname(asset.to), { recursive: true });
    await cp(asset.from, asset.to);
}

const require = createRequire(import.meta.url);
const { ALL_FACES, face_file } = require(join(APP_ROOT, "dist", "display_studio", "preview", "fonts.js"));
const FONTSOURCE = join(APP_ROOT, "node_modules", "@fontsource");

const rules = [];
const packages = new Set();
for (const face of ALL_FACES) {
    const file = face_file(face);
    const into = join(RENDERER_OUT, "fonts", face.package_name);
    await mkdir(into, { recursive: true });
    await cp(join(FONTSOURCE, face.package_name, "files", file), join(into, file));
    if (!packages.has(face.package_name)) {
        packages.add(face.package_name);
        await cp(join(FONTSOURCE, face.package_name, "LICENSE"), join(into, "LICENSE"));
    }
    // `swap`: text shows in the fallback face while the local file loads, never invisible. The
    // golden check (check_preview_golden.cjs) declares its own faces and waits for them.
    rules.push(`@font-face {\n    font-family: "${face.family}";\n    font-style: normal;\n    font-weight: ${String(face.weight)};\n` +
        `    font-display: swap;\n    src: url("fonts/${face.package_name}/${file}") format("woff2");\n}\n`);
}
await writeFile(join(RENDERER_OUT, "fonts.css"),
    "/* The gauge preview's typefaces, from @fontsource (OFL-1.1); each package's LICENSE is beside its file. */\n" + rules.join(""));
