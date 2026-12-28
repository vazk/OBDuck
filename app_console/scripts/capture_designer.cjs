// Local visual-QA helper for Display Studio's gauge designer. Run after `npm run build`:
//
//   npx electron scripts/capture_designer.cjs OUTPUT_DIRECTORY [light|dark]
//
// It opens the window hidden, switches to Display Studio, drives the designer through its main
// states by clicking its own controls, and writes one PNG per state. It is not part of the
// product build or CI.

const { mkdir, writeFile } = require("node:fs/promises");
const { join } = require("node:path");
const { app } = require("electron");
const { create_console_window, register_ipc_handlers } = require("../dist/main/console_window.js");

const output_directory = process.argv[2];
const theme = process.argv[3] ?? "dark";
if (output_directory === undefined) {
    throw new Error("usage: electron scripts/capture_designer.cjs OUTPUT_DIRECTORY [light|dark]");
}

const wait_for_load = (window) => new Promise((resolve, reject) => {
    window.webContents.once("did-finish-load", resolve);
    window.webContents.once("did-fail-load", (_event, code, description) => {
        reject(new Error(`did-fail-load ${String(code)}: ${description}`));
    });
});

const pause = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

/** Each step runs in the window, then the page is captured as `<name>.png`. */
const STEPS = [
    ["01-predefined-overview", `
        document.querySelector('[data-mode="studio"]').click();
    `],
    ["02-predefined-gauge-selected", `
        document.querySelector('.gauge-widget[data-widget-id$="-2"]').click();
    `],
    ["03-preview-warning-badge-notice", `
        const slider = document.getElementById('state_value');
        slider.value = '0.97';
        slider.dispatchEvent(new Event('input'));
        document.getElementById('state_badge').click();
        document.getElementById('state_notice').click();
    `],
    ["04-preview-no-data-whole-view", `
        document.getElementById('state_badge').click();
        document.getElementById('state_notice').click();
        document.querySelector('.view-tab:nth-child(2)').click();
        document.querySelector('[data-preview-mode="no_data"]').click();
    `],
    ["05-state-strip", `
        document.querySelector('[data-preview-mode="value"]').click();
        document.getElementById('strip_button').click();
    `],
    ["06-custom-toolbox-xy-reference-run", `
        document.getElementById('strip_button').click();
        document.getElementById('add_view_button').click();
        document.querySelector('[data-designer-mode="custom"]').click();
        document.querySelector('[data-gauge-kind="xy"]').click();
        [...document.querySelectorAll('.inspector-group button')].find((button) => button.textContent.startsWith('Build from a session')).click();
        setTimeout(() => { document.querySelector('.inspector-pane').scrollTop = 100000; }, 120);
    `],
    ["07-warnings-light-borrowed-palette", `
        const style = document.getElementById('new_style');
        style.value = 'flat_block';
        style.dispatchEvent(new Event('change'));
        const palette = document.getElementById('new_palette');
        palette.value = 'e_paper';
        palette.dispatchEvent(new Event('change'));
        document.querySelector('[data-gauge-kind="dual"]').click();
        document.querySelector('.inspector-pane').scrollTop = 0;
        document.getElementById('issues_toggle').click();
    `],
    ["08-blocked-and-counters-at-limit", `
        for (const kind of ['lamp', 'lamp', 'lamp', 'lamp', 'lamp', 'lamp', 'lamp']) {
            document.querySelector('[data-gauge-kind="' + kind + '"]').click();
        }
        document.querySelector('.library-pane').scrollTop = 100000;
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
    for (const [name, script] of STEPS) {
        try {
            await window.webContents.executeJavaScript(`(() => { ${script} })()`);
        } catch (error) {
            process.stderr.write(`${name}: ${String(error)}\n`);
        }
        await pause(250);
        const image = await window.webContents.capturePage();
        await writeFile(join(output_directory, `${name}-${theme}.png`), image.toPNG());
    }
    window.destroy();
    app.exit(0);
}).catch((error) => {
    process.stderr.write(`${String(error)}\n`);
    app.exit(1);
});
