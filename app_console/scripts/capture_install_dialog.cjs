// Local visual-QA helper for Display Studio's Install dialog. Run after `npm run build`:
//
//   npx electron scripts/capture_install_dialog.cjs OUTPUT_DIRECTORY [light|dark]
//
// It opens the window hidden with a simulated Gauge in place of the serial ports (already
// provisioned with the Console's dictionary, and attached only once the dialog is open), and
// writes one PNG per state: no Gauge, one Gauge found with the six preview states, installing,
// done, and the ⋯ menu offering to restore the previous layout. No project is opened, and the
// Console's own data goes to a temporary folder. ELECTRON_RUN_AS_NODE must be unset. It is not
// part of the product build or CI.

const { mkdir, mkdtemp, readFile, writeFile } = require("node:fs/promises");
const { createHash } = require("node:crypto");
const { tmpdir } = require("node:os");
const { join, resolve } = require("node:path");
const { app } = require("electron");

const output_directory = process.argv[2];
const theme = process.argv[3] ?? "dark";
if (output_directory === undefined) {
    throw new Error("usage: electron scripts/capture_install_dialog.cjs OUTPUT_DIRECTORY [light|dark]");
}

const DICTIONARY_PATH = resolve(__dirname, "../../schema/generated/sigdict_canonical_v1.txt");
const GAUGE_PATH = "/dev/cu.usbmodem-gauge";

const pause = (ms) => new Promise((done) => setTimeout(done, ms));

const wait_for_load = (window) => new Promise((done, fail) => {
    window.webContents.once("did-finish-load", done);
    window.webContents.once("did-fail-load", (_event, code, description) => {
        fail(new Error(`did-fail-load ${String(code)}: ${description}`));
    });
});

/** A link that, while `slow` is set, holds each write back, so an install can be caught midway. */
class SlowLink {
    constructor(inner, state) {
        this.inner = inner;
        this.state = state;
    }
    open() {
        return this.inner.open();
    }
    close() {
        return this.inner.close();
    }
    set_handlers(handlers) {
        this.inner.set_handlers(handlers);
    }
    async write(bytes) {
        if (this.state.slow) {
            await pause(120);
        }
        return this.inner.write(bytes);
    }
}

app.whenReady().then(async () => {
    const user_data = await mkdtemp(join(tmpdir(), "obduck-install-capture-"));
    app.setPath("userData", user_data);
    await mkdir(output_directory, { recursive: true });

    const { create_console_window, register_ipc_handlers } = require("../dist/main/console_window.js");
    const { SimulatedGauge } = require("../dist/main/simulated_gauge.js");
    const { ProvisioningBundle } = require("../dist/protocol/generated/provisioning.js");

    // A Gauge some project provisioned with the dictionary this Console ships.
    const dictionary = Uint8Array.from(await readFile(DICTIONARY_PATH));
    const gauge = new SimulatedGauge({ factory_mac: Uint8Array.of(0x02, 0x11, 0x22, 0x33, 0x44, 0x55), max_chunk_bytes: 16 });
    gauge.device.device_id = Uint8Array.from(createHash("sha256").update("capture-gauge").digest().subarray(0, 16));
    gauge.device.project_id = new Uint8Array(16).fill(0x5a);
    gauge.device.revision = 1;
    const bundle = ProvisioningBundle.decode(new Uint8Array(0));
    bundle.signal_dictionary = dictionary;
    gauge.device.active_bundle = ProvisioningBundle.encode(bundle).finish();

    const link_state = { slow: false };
    let attached = false;
    register_ipc_handlers({
        list_usb_devices: async () => attached
            ? [{
                device_key: "capture-gauge",
                vendor_id: "303a",
                product_id: "1001",
                serial_number: "CAPTURE",
                location_id: null,
                manufacturer: "Espressif",
                has_stable_key: true,
                ports: [{ path: GAUGE_PATH, open_path: GAUGE_PATH, vendor_id: "303a", product_id: "1001", serial_number: "CAPTURE", manufacturer: "Espressif", location_id: null, pnp_id: null, usb_interface_number: null }]
            }]
            : [],
        make_link: () => new SlowLink(gauge, link_state),
        console_layouts_root: user_data
    });

    const window = create_console_window({ show: false });
    window.setSize(1440, 960);
    await wait_for_load(window);
    await window.webContents.executeJavaScript(`localStorage.clear(); localStorage.setItem('obduck.theme', ${JSON.stringify(theme)})`);
    const reload_done = wait_for_load(window);
    window.webContents.reload();
    await reload_done;
    await window.webContents.executeJavaScript("window.confirm = () => true; window.prompt = () => null; 0;");

    const run = (script) => window.webContents.executeJavaScript(`(() => { ${script} })()`);
    const capture = async (name) => {
        await pause(200);
        await window.webContents.executeJavaScript("document.fonts.ready.then(() => new Promise((done) => requestAnimationFrame(() => requestAnimationFrame(() => done(0)))))");
        const image = await window.webContents.capturePage();
        await writeFile(join(output_directory, `${name}-${theme}.png`), image.toPNG());
    };
    const wait_until = async (script, what, limit_ms = 20000) => {
        const deadline = Date.now() + limit_ms;
        while (!(await run(script))) {
            if (Date.now() > deadline) {
                throw new Error(`timed out waiting for ${what}`);
            }
            await pause(100);
        }
    };
    const load_sample = (key) => run(`
        document.getElementById('examples_button').click();
        const style = document.getElementById('examples_style');
        style.value = 'rounded_ring';
        style.dispatchEvent(new Event('change'));
        document.querySelector('[data-example="${key}"]').click();
    `);
    const install_ready = "return !document.getElementById('install_button').disabled;";
    const install_done = "return /^Installed /.test(document.getElementById('install_progress_text').textContent);";

    await run("document.querySelector('[data-mode=\"studio\"]').click();");
    await load_sample("02_two_up");
    await pause(300);

    await run("document.getElementById('install_open_button').click();");
    await capture("01-no-gauge");

    attached = true;
    await wait_until(install_ready, "the Gauge to be found and the layout compiled");
    await capture("02-one-gauge-six-states");

    link_state.slow = true;
    await run("document.getElementById('install_button').click();");
    await wait_until("return document.getElementById('install_progress_bar').value >= 40;", "the transfer to be under way");
    await capture("03-installing");
    link_state.slow = false;
    await wait_until(install_done, "the install to finish");
    await capture("04-done");

    // A second layout, so the Console holds a previous one to restore.
    await run("document.getElementById('install_close_button').click();");
    await load_sample("01_big_dial");
    await pause(300);
    await run("document.getElementById('install_open_button').click();");
    await wait_until(install_ready, "the second layout to be compiled");
    await run("document.getElementById('install_button').click();");
    await wait_until(install_done, "the second install to finish");
    await run("document.getElementById('install_menu_button').click();");
    await capture("05-menu-restore-previous");

    window.destroy();
    app.exit(0);
}).catch((error) => {
    process.stderr.write(`${String(error && error.stack ? error.stack : error)}\n`);
    app.exit(1);
});
