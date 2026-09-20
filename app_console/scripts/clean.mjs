// Remove the compiled output so a renamed or deleted source file cannot linger in `dist/`
// and be loaded by Electron. Run before `tsc`.
import { rm } from "node:fs/promises";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

const APP_ROOT = join(dirname(fileURLToPath(import.meta.url)), "..");
const DIST_DIR = join(APP_ROOT, "dist");

await rm(DIST_DIR, { recursive: true, force: true });
