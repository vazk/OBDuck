// Local visual-QA helper for Display Studio's gauge designer. Run after `npm run build`:
//
//   npx electron scripts/capture_designer.cjs OUTPUT_DIRECTORY [light|dark] [main|ux|model]
//
// It opens the window hidden, switches to Display Studio, drives the designer through its main
// states by clicking its own controls (the styled preview in each state of the States strip, the strip collapsed,
// the sample screens in several styles, the toolbox's thumbnails, the Install dialog and a new
// layout), and writes one PNG per state. `ux` runs the library's replace and add, the left
// panel's restyle, the issue list, a predefined gauge's fixed fields and the undo and redo
// buttons instead. `model` runs the editing model: a sample screen loaded with no issue, "+ Add
// to screen", one selected gauge replaced, a type replacing the whole screen, and the issue list
// with its text selected, which it copies and prints. Each capture waits for the page's fonts.
// ELECTRON_RUN_AS_NODE must be unset. It is not part of the product build or CI.

const { mkdir, writeFile } = require("node:fs/promises");
const { join } = require("node:path");
const { app, clipboard } = require("electron");
const { create_console_window, register_ipc_handlers } = require("../dist/main/console_window.js");

const output_directory = process.argv[2];
const theme = process.argv[3] ?? "dark";
const suite = process.argv[4] ?? "main";
if (output_directory === undefined || !["main", "ux", "model"].includes(suite)) {
    throw new Error("usage: electron scripts/capture_designer.cjs OUTPUT_DIRECTORY [light|dark] [main|ux|model]");
}

const wait_for_load = (window) => new Promise((resolve, reject) => {
    window.webContents.once("did-finish-load", resolve);
    window.webContents.once("did-fail-load", (_event, code, description) => {
        reject(new Error(`did-fail-load ${String(code)}: ${description}`));
    });
});

const pause = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

/** Each step runs in the window, then the page is captured as `<name>.png`. */
const pick_example = (key, style) => `
    document.getElementById('examples_button').click();
    const style = document.getElementById('examples_style');
    style.value = '${style}';
    style.dispatchEvent(new Event('change'));
    document.querySelector('[data-example="${key}"]').click();
`;

const STEPS = [
    ["01-styled-overview", `
        document.querySelector('[data-mode="studio"]').click();
    `],
    ["02-gauge-selected", `
        document.querySelector('.gauge-widget[data-widget-id$="-2"]').click();
    `],
    ["03-warning-badge-notice", `
        const slider = document.getElementById('state_value');
        slider.value = '0.97';
        slider.dispatchEvent(new Event('input'));
        document.getElementById('state_badge').click();
        document.getElementById('state_notice').click();
    `],
    ["04-over-range", `
        document.getElementById('state_badge').click();
        document.getElementById('state_notice').click();
        const slider = document.getElementById('state_value');
        slider.value = '1.1';
        slider.dispatchEvent(new Event('input'));
    `],
    ["05-no-data", `
        document.querySelector('[data-strip-state="no_data"]').click();
    `],
    ["06-unavailable", `
        document.querySelector('[data-strip-state="unavailable"]').click();
    `],
    ["07-blocked", `
        document.querySelector('[data-strip-state="blocked"]').click();
    `],
    ["08-states-collapsed", `
        document.querySelector('[data-strip-state="value_mid"]').click();
        const slider = document.getElementById('state_value');
        slider.value = '0.5';
        slider.dispatchEvent(new Event('input'));
        document.getElementById('states_toggle').click();
    `],
    ["09-examples-menu", `
        document.getElementById('states_toggle').click();
        document.getElementById('examples_button').click();
    `],
    ["10-example-history-mix", `
        document.querySelector('[data-example="05_history_mix"]').click();
    `],
    ["11-example-xy-pull", pick_example("06_xy_pull", "rounded_ring")],
    ["12-examples-menu-needle-dial", `
        document.getElementById('examples_button').click();
        const style = document.getElementById('examples_style');
        style.value = 'needle_dial';
        style.dispatchEvent(new Event('change'));
    `],
    ["13-example-two-up-needle-dial", `
        document.querySelector('[data-example="02_two_up"]').click();
    `],
    ["14-example-quad-split-led-segments", pick_example("03_quad_split", "led_segments")],
    ["15-example-big-dial-glow-arc-warning", `
        ${pick_example("01_big_dial", "glow_arc")}
        const slider = document.getElementById('state_value');
        slider.value = '0.97';
        slider.dispatchEvent(new Event('input'));
    `],
    ["16-example-rim-ring-tick-scale", `
        const slider = document.getElementById('state_value');
        slider.value = '0.6';
        slider.dispatchEvent(new Event('input'));
        ${pick_example("04_rim_ring", "tick_scale")}
    `],
    ["17-example-history-mix-flat-block", pick_example("05_history_mix", "flat_block")],
    ["18-example-two-up-fine-line", pick_example("02_two_up", "fine_line")],
    ["19-toolbox-types-light-palette", `
        const style = document.getElementById('new_style');
        style.value = 'rounded_ring';
        style.dispatchEvent(new Event('change'));
        const palette = document.getElementById('new_palette');
        palette.value = 'ice';
        palette.dispatchEvent(new Event('change'));
        document.querySelector('.library-pane').scrollTop = 0;
    `],
    ["20-toolbox-custom-kinds-needle-dial", `
        document.querySelector('[data-designer-mode="custom"]').click();
        const style = document.getElementById('new_style');
        style.value = 'needle_dial';
        style.dispatchEvent(new Event('change'));
    `],
    ["21-install-dialog", `
        document.getElementById('install_open_button').click();
    `],
    ["22-new-layout-empty", `
        document.getElementById('install_close_button').click();
        document.getElementById('new_layout_button').click();
        document.querySelector('[data-designer-mode="predefined"]').click();
    `],
    ["23-custom-dial-added", `
        document.querySelector('[data-designer-mode="custom"]').click();
        document.querySelector('[data-gauge-kind="dial"]').click();
    `]
];

const escape = "document.dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape', bubbles: true }));";

/** The owner's usability fixes, in order. A step's third entry crops the capture to an element. */
const UX_STEPS = [
    ["ux-01-gauge-selected-replace-scope", `
        document.querySelector('[data-mode="studio"]').click();
        document.querySelector('.screen-thumb').click();
        document.querySelector('.gauge-widget').click();
    `],
    ["ux-02-type-replaces-selected", `
        document.querySelector('[data-type-id="column_set"]').click();
    `],
    ["ux-03-nothing-selected-add-scope", `
        document.getElementById('new_layout_button').click();
        document.querySelector('[data-designer-mode="custom"]').click();
        document.querySelector('[data-gauge-kind="number"]').click();
        ${escape}
    `],
    ["ux-04-added-in-free-space", `
        document.querySelector('[data-add-gauge="dial"]').click();
    `],
    ["ux-05-left-style-restyles-view", `
        ${escape}
        const style = document.getElementById('new_style');
        style.value = 'needle_dial';
        style.dispatchEvent(new Event('change'));
    `],
    ["ux-06-issue-list", `
        document.querySelector('[data-designer-mode="predefined"]').click();
        document.querySelector('[data-add-gauge="sweep_arc"]').click();
        ${escape}
        document.getElementById('issues_count_button').click();
    `],
    ["ux-07-issue-select-button-selects-gauge", `
        document.querySelector('.issue-select').click();
    `],
    ["ux-08-predefined-fixed-fields", `
        document.getElementById('issues_count_button').click();
        document.querySelector('.gauge-widget[data-widget-id^="sweep_arc"]').click();
        document.querySelector('.is-fixed-group').scrollIntoView({ block: 'start' });
    `],
    ["ux-09-undo-redo-icons", `
        document.getElementById('undo_button').click();
    `, ".studio-toolbar"]
];

/** The editing model: one gauge type per screen, samples as predefined gauges, plain issues. */
const MODEL_STEPS = [
    ["model-01-sample-loaded-no-issues", `
        document.querySelector('[data-mode="studio"]').click();
        ${pick_example("02_two_up", "rounded_ring")}
    `],
    ["model-02-add-to-screen", `
        document.querySelector('[data-add-gauge="status_lamp"]').click();
    `],
    ["model-03-one-selected-gauge-replaced", `
        document.getElementById('undo_button').click();
        document.querySelector('.gauge-widget[data-widget-id="widget-1-1"]').click();
        document.querySelector('[data-type-id="big_number"]').click();
    `],
    ["model-04-type-replaces-whole-screen", `
        ${escape}
        document.querySelector('[data-type-id="quad_split"]').click();
    `],
    ["model-05-issue-list-text-selected", `
        document.querySelector('[data-add-gauge="sweep_arc"]').click();
        ${escape}
        document.getElementById('issues_count_button').click();
        const range = document.createRange();
        range.selectNodeContents(document.getElementById('issue_list'));
        const selection = window.getSelection();
        selection.removeAllRanges();
        selection.addRange(range);
    `]
];

app.whenReady().then(async () => {
    await mkdir(output_directory, { recursive: true });
    register_ipc_handlers();
    const window = create_console_window({ show: false });
    window.setSize(1440, 960);
    await wait_for_load(window);
    await window.webContents.executeJavaScript(`localStorage.clear(); localStorage.setItem('obduck.theme', ${JSON.stringify(theme)})`);
    const reload_done = wait_for_load(window);
    window.webContents.reload();
    await reload_done;
    // The renderer's confirm() would block a hidden window: the steps never need one answered no.
    await window.webContents.executeJavaScript("window.confirm = () => true; window.prompt = () => null; 0;");
    for (const [name, script, crop] of suite === "ux" ? UX_STEPS : suite === "model" ? MODEL_STEPS : STEPS) {
        try {
            await window.webContents.executeJavaScript(`(() => { ${script} })()`);
        } catch (error) {
            process.stderr.write(`${name}: ${String(error)}\n`);
        }
        await pause(250);
        // The faces the step drew in have loaded (fonts.css swaps them in), and painted.
        await window.webContents.executeJavaScript("document.fonts.ready.then(() => new Promise((done) => requestAnimationFrame(() => requestAnimationFrame(() => done(0)))))");
        const rect = crop === undefined ? undefined : await window.webContents.executeJavaScript(
            `(() => { const r = document.querySelector(${JSON.stringify(crop)}).getBoundingClientRect(); return { x: Math.floor(r.x), y: Math.floor(r.y), width: Math.ceil(r.width), height: Math.ceil(r.height) }; })()`);
        const image = await window.webContents.capturePage(rect);
        await writeFile(join(output_directory, `${name}-${theme}.png`), image.toPNG());
        if (name === "model-05-issue-list-text-selected") {
            // Cmd+C on selected text is left to the window (the editor's own Cmd+C copies gauges):
            // the event is not taken, and the Edit menu's copy puts the text on the clipboard.
            const taken = await window.webContents.executeJavaScript(
                "(() => { const event = new KeyboardEvent('keydown', { key: 'c', metaKey: true, bubbles: true, cancelable: true }); document.dispatchEvent(event); return event.defaultPrevented; })()");
            clipboard.clear();
            window.webContents.copy();
            await pause(200);
            process.stdout.write(`Cmd+C taken by the editor: ${String(taken)}\nCopied:\n${clipboard.readText()}\n`);
        }
    }
    window.destroy();
    app.exit(0);
}).catch((error) => {
    process.stderr.write(`${String(error)}\n`);
    app.exit(1);
});
