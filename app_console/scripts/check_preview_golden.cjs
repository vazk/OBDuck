// The Console preview against a style's golden images (GV8). Run after `npm run build`:
//
//   python3 tools/gauge_render_cases.py rounded_ring build/gv8b-golden/rounded_ring-cases.txt
//   npx electron app_console/scripts/check_preview_golden.cjs rounded_ring CASES_FILE [OUT_DIR] [--expect FILE]
//
// For each case (the file the firmware's golden harness reads) it paints the widget with the
// Console's painter, writes the SVG the preview draws, renders it in a hidden Chromium window at
// 466 x 466 with the shipped fonts, and compares the result with the golden PNG by the firmware
// harness's rule (src/display_studio/preview/golden_check.ts). A failing case, or every case with
// --write-all, writes OUT_DIR/<case>-diff.png: golden, rendered, and a map (red missing, green
// extra). ELECTRON_RUN_AS_NODE must be unset. It is a local check, not part of the product build.

const { mkdir, readFile, rm, writeFile } = require("node:fs/promises");
const { join, resolve } = require("node:path");
const { pathToFileURL } = require("node:url");
const { spawnSync } = require("node:child_process");
const { app, BrowserWindow, nativeImage } = require("electron");

// One device pixel per CSS pixel and sRGB, as the headless Chromium that drew the golden images.
// Electron reads these two switches before this script runs, so app.commandLine.appendSwitch() is
// too late for them (on a Retina Mac the capture came back at 932 px): without them on the command
// line, the script runs itself again with them and exits as that run does.
const SWITCHES = ["--force-device-scale-factor=1", "--force-color-profile=srgb"];
if (!SWITCHES.every((item) => process.argv.includes(item))) {
    const run = spawnSync(process.execPath, [...process.argv.slice(1), ...SWITCHES], { stdio: "inherit" });
    process.exit(run.status === null ? 2 : run.status);
}

const DIST = resolve(__dirname, "..", "dist");
const { GAUGE_STYLES } = require(join(DIST, "display_studio", "preview", "gauge_styles_generated.js"));
const golden = require(join(DIST, "display_studio", "preview", "golden_check.js"));
const { paint, paint_overlays } = require(join(DIST, "display_studio", "preview", "painter.js"));
const { prims_markup } = require(join(DIST, "display_studio", "preview", "svg.js"));
const { ALL_FACES } = require(join(DIST, "display_studio", "preview", "fonts.js"));

const args = process.argv.slice(2).filter((arg) => !arg.startsWith("--"));
const flag = (name) => process.argv.includes(name);
const option = (name) => {
    const at = process.argv.indexOf(name);
    return at < 0 ? undefined : process.argv[at + 1];
};
const [style_id, cases_path, out_dir] = args.filter((arg) => arg !== option("--expect"));
if (style_id === undefined || cases_path === undefined) {
    throw new Error("usage: electron scripts/check_preview_golden.cjs STYLE_ID CASES_FILE [OUT_DIR] [--expect FILE] [--write-all] [--only NAME]");
}
const REPO = resolve(__dirname, "..", "..");
const RENDERS = join(REPO, "schema", "gauge_styles", style_id, "renders");
const PANEL = 466;

// Software raster, as the headless Chromium that drew the golden images.
app.disableHardwareAcceleration();

const page_html = () => {
    const faces = ALL_FACES.map((face) => face).filter((face, index, all) => all.indexOf(face) === index);
    const css = faces.map((face) => `@font-face{font-family:'${face.family}';font-weight:${face.weight};src:url('${pathToFileURL(join(DIST, "renderer", "fonts", face.package_name, `${face.package_name}-latin-${face.weight}-normal.woff2`)).href}')}`).join("");
    const warm = faces.map((face) => `<span style="font-family:'${face.family}';font-weight:${face.weight}">0Aa</span>`).join("");
    return `<!doctype html><meta charset="utf-8"><style>${css} html,body{margin:0;background:#202020;overflow:hidden}svg{display:block}</style>` +
        `<div id="r"></div><div id="m" style="position:absolute;left:0;top:0;width:4px;height:4px"></div>` +
        `<div style="position:absolute;top:600px;opacity:0">${warm}</div>`;
};

const svg_of = (tables, c) => {
    const { scene, palette } = golden.scene_from_case(c, tables);
    const parts = prims_markup(paint(scene), palette.font_id);
    const overlays = c.overlay === ""
        ? ""
        : prims_markup(paint_overlays(tables, palette, { badge: true, notice: c.overlay === "built_in_layout" }), palette.font_id);
    return { palette, markup: `<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 466 466" width="466" height="466"><circle cx="233" cy="233" r="233" fill="${palette.roles.background}"/>${parts}${overlays}</svg>` };
};

const diff_png = (golden_image, rendered, map) => {
    const width = PANEL * 3;
    const buffer = Buffer.alloc(width * PANEL * 4);
    const from565 = (c, out, at) => {
        const r = (c >> 11) & 0x1f, g = (c >> 5) & 0x3f, b = c & 0x1f;
        out[at] = (b << 3) | (b >> 2);
        out[at + 1] = (g << 2) | (g >> 4);
        out[at + 2] = (r << 3) | (r >> 2);
        out[at + 3] = 255;
    };
    for (let y = 0; y < PANEL; y++) {
        for (let x = 0; x < PANEL; x++) {
            const i = y * PANEL + x;
            from565(golden_image.px[i], buffer, (y * width + x) * 4);
            from565(rendered.px[i], buffer, (y * width + PANEL + x) * 4);
            const at = (y * width + 2 * PANEL + x) * 4;
            from565(golden_image.px[i], buffer, at);
            const grey = Math.floor((buffer[at] + buffer[at + 1] + buffer[at + 2]) / 9);
            buffer[at] = buffer[at + 1] = buffer[at + 2] = grey;
            if (map[i] & 1) { buffer[at] = 40; buffer[at + 1] = 40; buffer[at + 2] = 255; }
            if (map[i] & 2) { buffer[at] = 40; buffer[at + 1] = 255; buffer[at + 2] = 40; }
            if ((map[i] & 3) === 3) { buffer[at] = 40; buffer[at + 1] = 255; buffer[at + 2] = 255; }
        }
    }
    return nativeImage.createFromBitmap(buffer, { width, height: PANEL }).toPNG();
};

app.whenReady().then(async () => {
    const tables = GAUGE_STYLES.find((entry) => entry.style_id === style_id);
    if (tables === undefined) {
        throw new Error(`no style '${style_id}'`);
    }
    const cases = golden.parse_cases(await readFile(cases_path, "utf8"));
    const expected = new Map();
    const expect_path = option("--expect");
    if (expect_path !== undefined) {
        for (const line of (await readFile(expect_path, "utf8")).split("\n")) {
            const text = line.trim();
            if (text !== "" && !text.startsWith("#")) {
                const at = text.indexOf(" ");
                expected.set(at < 0 ? text : text.slice(0, at), at < 0 ? "" : text.slice(at + 1));
            }
        }
    }
    if (out_dir !== undefined) {
        await mkdir(out_dir, { recursive: true });
    }
    const window = new BrowserWindow({ show: false, width: PANEL, height: PANEL, useContentSize: true, webPreferences: { offscreen: false } });
    // A file page, so it may load the fonts from dist/ (a data: page may not).
    const page = join(app.getPath("temp"), `obduck-golden-${String(process.pid)}.html`);
    await writeFile(page, page_html());
    await window.loadFile(page);
    await rm(page, { force: true });
    await window.webContents.executeJavaScript("document.fonts.ready.then(() => [...document.fonts].filter((face) => face.status === 'loaded').length)")
        .then((loaded) => process.stdout.write(`${String(loaded)} faces loaded\n`));
    let passed = 0;
    let failed = 0;
    let unexpected = 0;
    const only = option("--only");
    let serial = 0;
    for (const c of cases) {
        if (only !== undefined && c.name !== only) {
            continue;
        }
        const golden_bitmap = nativeImage.createFromPath(join(RENDERS, c.name));
        if (golden_bitmap.isEmpty()) {
            process.stdout.write(`FAIL  ${c.name} (cannot read the golden image)\n`);
            failed++;
            unexpected++;
            continue;
        }
        const size = golden_bitmap.getSize();
        const golden_image = golden.image_from_bitmap(golden_bitmap.toBitmap(), size.width, size.height, "bgra");
        const { palette, markup } = svg_of(tables, c);
        // A marker outside the circle (never compared) says which case a frame shows: a hidden
        // window paints when it can, so the capture is repeated until the frame is this case's.
        serial = (serial + 1) % 200;
        const marker = 40 + serial;
        await window.webContents.executeJavaScript(`(() => { document.getElementById('r').innerHTML = ${JSON.stringify(markup)}; document.getElementById('m').style.background = 'rgb(${String(marker)}, 0, 0)'; return document.fonts.ready.then(() => new Promise((done) => requestAnimationFrame(() => requestAnimationFrame(() => done(0))))); })()`);
        let shot = null;
        for (let attempt = 0; attempt < 100; attempt++) {
            shot = await window.webContents.capturePage({ x: 0, y: 0, width: PANEL, height: PANEL });
            const bitmap = shot.toBitmap();
            if (bitmap[2] === marker && bitmap[1] === 0) {
                break;
            }
            await new Promise((done) => setTimeout(done, 15));
        }
        const shot_size = shot.getSize();
        const rendered = golden.image_from_bitmap(shot.toBitmap(), shot_size.width, shot_size.height, "bgra");
        const result = golden.compare_images(golden_image, rendered, golden.classes_of(palette));
        const reason = expected.get(c.name);
        if (result.pass) {
            passed++;
            process.stdout.write(`PASS  ${c.name}${reason === undefined ? "" : "  (listed as an expected failure: remove it)"}\n`);
        } else {
            failed++;
            if (reason === undefined) {
                unexpected++;
            }
            process.stdout.write(`FAIL  ${c.name}${reason === undefined ? "" : `  (expected: ${reason})`}\n`);
        }
        if (!result.pass || flag("--verbose")) {
            for (const cr of result.classes) {
                if (cr.golden === 0 && cr.rendered === 0) {
                    continue;
                }
                process.stdout.write(`      ${cr.name.padEnd(20)} 0x${cr.rgb565.toString(16).toUpperCase().padStart(4, "0")} golden ${String(cr.golden).padStart(6)} rendered ${String(cr.rendered).padStart(6)} missing ${String(cr.missing).padStart(5)} extra ${String(cr.extra).padStart(5)}${cr.pass ? "" : "  FAIL"}\n`);
            }
        }
        if (out_dir !== undefined && (!result.pass || flag("--write-all"))) {
            await writeFile(join(out_dir, c.name.replace(/\.png$/u, "-diff.png")), diff_png(golden_image, rendered, result.map));
        }
        if (out_dir !== undefined && flag("--write-svg")) {
            await writeFile(join(out_dir, c.name.replace(/\.png$/u, ".svg")), markup);
        }
    }
    process.stdout.write(`\n${style_id}: ${String(passed)} passed, ${String(failed)} failed (${String(unexpected)} not expected) of ${String(passed + failed)}\n`);
    window.destroy();
    app.exit(unexpected === 0 ? 0 : 1);
}).catch((error) => {
    process.stderr.write(`${String(error && error.stack ? error.stack : error)}\n`);
    app.exit(2);
});
