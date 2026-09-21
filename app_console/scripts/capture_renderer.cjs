// Local visual-QA helper. Run after `npm run build`; captures both themes without showing a
// window. It is not part of the product build or CI.

const { writeFile } = require("node:fs/promises");
const { join } = require("node:path");
const { app } = require("electron");
const { create_console_window, register_ipc_handlers } = require("../dist/main/console_window.js");

const output_directory = process.argv[2];
const theme = process.argv[3] ?? "light";
const profile_id = process.argv[4];
if (output_directory === undefined) {
    throw new Error("usage: electron scripts/capture_renderer.cjs OUTPUT_DIRECTORY [light|dark] [PROFILE_ID]");
}

const wait_for_load = (window) => new Promise((resolve, reject) => {
    window.webContents.once("did-finish-load", resolve);
    window.webContents.once("did-fail-load", (_event, code, description) => {
        reject(new Error(`did-fail-load ${String(code)}: ${description}`));
    });
});

const capture = async (window, name) => {
    const image = await window.webContents.capturePage();
    await writeFile(join(output_directory, `${name}.png`), image.toPNG());
};

app.whenReady().then(async () => {
    register_ipc_handlers();
    const window = create_console_window({ show: false });
    window.setSize(1440, 900);
    await wait_for_load(window);
    await window.webContents.executeJavaScript(`localStorage.setItem('obduck.theme', ${JSON.stringify(theme)})`);
    const reload_done = wait_for_load(window);
    window.webContents.reload();
    await reload_done;
    if (profile_id !== undefined) {
        await window.webContents.executeJavaScript(`
            const profile = document.getElementById('display_profile');
            profile.value = ${JSON.stringify(profile_id)};
            profile.dispatchEvent(new Event('change'));
        `);
    }
    await new Promise((resolve) => setTimeout(resolve, 120));
    await capture(window, `gauge-studio-${theme}-${profile_id === undefined ? "round" : "portrait"}`);
    window.destroy();
    app.exit(0);
}).catch((error) => {
    process.stderr.write(`${String(error)}\n`);
    app.exit(1);
});
