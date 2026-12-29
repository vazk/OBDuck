// Local visual-QA helper for the Console's layout at several window widths. Run after
// `npm run build`:
//
//   npx electron scripts/capture_layout.cjs OUTPUT_DIRECTORY [PREFIX]
//
// For each theme (dark, light) and window width (1440, 1100 and 900 px, 900 px high) it opens
// the window hidden, shows each scene (the three tabs, then Display Studio with a gauge
// selected, a Custom screen with a component selected, the Layout menu and the Issues panel),
// and writes `<PREFIX>-<scene>-<width>-<theme>.png`. A scene whose control is missing is skipped,
// so it runs on any step of the layout work. Each capture waits for the page's fonts. A scan
// answers with made-up units (a Hub, a Gauge, a silent board, another vendor's adapter and a
// Bluetooth port) instead of probing the Mac's serial ports, so no board is touched.
// ELECTRON_RUN_AS_NODE must be unset. It is not part of the product build or CI.

const { mkdir, writeFile } = require("node:fs/promises");
const { join } = require("node:path");
const { app, ipcMain } = require("electron");
const { create_console_window, register_ipc_handlers } = require("../dist/main/console_window.js");

const output_directory = process.argv[2];
const prefix = process.argv[3] ?? "console";
if (output_directory === undefined) {
    throw new Error("usage: electron scripts/capture_layout.cjs OUTPUT_DIRECTORY [PREFIX]");
}

const WIDTHS = (process.env.CAPTURE_WIDTHS ?? "1440,1100,900").split(",").map(Number);

const usb = (key, vendor_id, port) => ({ device_key: key, vendor_id, product_id: vendor_id === null ? null : "1001", serial_number: vendor_id === null ? null : key, has_stable_key: vendor_id !== null, port_path: port, port_paths: [port] });
const hello = (role, device_kind) => ({
    role, device_kind, hardware: role === "hub" ? "hub-rev-a" : "gauge-143", firmware: "0.4.0", provisioning_state: "factory",
    factory_mac_hex: role === "hub" ? "02a1b2c3d4e5" : "021122334455", device_id_hex: "", project_id_hex: "", project_revision: 0,
    pending_transaction_id_hex: "", max_bundle_bytes: 8192
});
const COMPATIBLE = { compatible: true, console_major: 1, console_minor: 0, device_major: 1, device_minor: 0 };
/** What a scan answers in these captures. */
const SCANNED = [
    { device_handle: "usb-1", usb: usb("H1", "303a", "/dev/cu.usbmodem1101"), identification: "product", busy: false, hello: hello("hub", 1), compatibility: COMPATIBLE, relation: "no_project", record_name: null },
    { device_handle: "usb-2", usb: usb("G1", "303a", "/dev/cu.usbmodem1201"), identification: "product", busy: false, hello: hello("gauge", 2), compatibility: COMPATIBLE, relation: "no_project", record_name: null },
    { device_handle: "usb-3", usb: usb("S1", "303a", "/dev/cu.usbmodem1301"), identification: "silent", busy: false, hello: null, compatibility: null, relation: "no_project", record_name: null },
    { device_handle: "usb-4", usb: usb("F1", "0403", "/dev/cu.usbserial-A10"), identification: "not_probed", busy: false, hello: null, compatibility: null, relation: "no_project", record_name: null },
    { device_handle: "usb-5", usb: usb("/dev/cu.Bluetooth-Incoming-Port", null, "/dev/cu.Bluetooth-Incoming-Port"), identification: "not_probed", busy: false, hello: null, compatibility: null, relation: "no_project", record_name: null }
];
const THEMES = (process.env.CAPTURE_THEMES ?? "dark,light").split(",");

/** Each scene runs in a freshly loaded window; it returns false when its controls are missing. */
const SCENES = [
    ["project", `document.querySelector('[data-mode="fleet"]').click(); return true;`],
    ["project-devices", `
        document.querySelector('[data-mode="fleet"]').click();
        document.getElementById('discover_button').click();
        return new Promise((done) => setTimeout(() => {
            document.getElementById('show_all_ports').click();
            document.querySelector('#discovered_list details summary')?.click();
            setTimeout(() => done(true), 100);
        }, 300));
    `],
    ["live", `document.querySelector('[data-mode="live"]').click(); return true;`],
    ["studio", `document.querySelector('[data-mode="studio"]').click(); return true;`],
    ["studio-gauge-selected", `
        document.querySelector('[data-mode="studio"]').click();
        const widget = document.querySelector('#widget_layer .gauge-widget');
        if (widget === null) { return false; }
        widget.click();
        return true;
    `],
    ["studio-custom-component", `
        document.querySelector('[data-mode="studio"]').click();
        const widget = document.querySelector('#widget_layer .gauge-widget');
        if (widget === null) { return false; }
        widget.click();
        const customise = [...document.querySelectorAll('#inspector_content button')].find((node) => node.textContent.trim() === 'Customise');
        if (customise === undefined) { return false; }
        customise.click();
        document.querySelector('#widget_layer .gauge-widget').click();
        return true;
    `],
    ["studio-layout-menu", `
        document.querySelector('[data-mode="studio"]').click();
        const menu = document.getElementById('layout_menu_button');
        if (menu === null) { return false; }
        menu.click();
        return true;
    `],
    ["studio-issues", `
        document.querySelector('[data-mode="studio"]').click();
        const toggle = document.getElementById('issues_count_button');
        if (toggle === null) { return false; }
        toggle.click();
        return true;
    `]
];

const wait_for_load = (window) => new Promise((resolve, reject) => {
    window.webContents.once("did-finish-load", resolve);
    window.webContents.once("did-fail-load", (_event, code, description) => {
        reject(new Error(`did-fail-load ${String(code)}: ${description}`));
    });
});

const pause = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

app.whenReady().then(async () => {
    await mkdir(output_directory, { recursive: true });
    register_ipc_handlers();
    ipcMain.removeHandler("obduck:devices_discover");
    ipcMain.handle("obduck:devices_discover", async () => ({ ok: true, value: SCANNED }));
    const window = create_console_window({ show: false });
    window.webContents.setMaxListeners(200);
    await wait_for_load(window);
    for (const theme of THEMES) {
        for (const width of WIDTHS) {
            window.setContentSize(width, 900);
            for (const [name, script] of SCENES) {
                // A fresh page per scene: no state carries over, and the draft is the sample.
                await window.webContents.executeJavaScript(`localStorage.clear(); localStorage.setItem('obduck.theme', ${JSON.stringify(theme)})`);
                const loaded = wait_for_load(window);
                window.webContents.reload();
                await loaded;
                await window.webContents.executeJavaScript("window.confirm = () => true; true");
                const shown = await window.webContents.executeJavaScript(`(() => { try { ${script} } catch (error) { return false; } })()`).catch(() => false);
                if (!shown) {
                    continue;
                }
                await window.webContents.executeJavaScript("document.fonts.ready.then(() => true)");
                await pause(160);
                const image = await window.webContents.capturePage();
                await writeFile(join(output_directory, `${prefix}-${name}-${String(width)}-${theme}.png`), image.toPNG());
            }
        }
    }
    window.destroy();
    app.exit(0);
}).catch((error) => {
    process.stderr.write(`${String(error)}\n`);
    app.exit(1);
});
