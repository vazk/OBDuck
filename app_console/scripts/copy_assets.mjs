// `tsc` only emits JavaScript. Copy the non-TypeScript renderer assets into `dist/` so the
// compiled main process can load them with a path relative to its own location.
import { cp, mkdir } from "node:fs/promises";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

const APP_ROOT = join(dirname(fileURLToPath(import.meta.url)), "..");

const RENDERER_ASSETS = ["index.html", "renderer.css"];

const ASSETS = RENDERER_ASSETS.map((name) => ({
    from: join(APP_ROOT, "src", "renderer", name),
    to: join(APP_ROOT, "dist", "renderer", name)
}));

for (const asset of ASSETS) {
    await mkdir(dirname(asset.to), { recursive: true });
    await cp(asset.from, asset.to);
}
