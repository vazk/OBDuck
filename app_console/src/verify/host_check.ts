// Host verification for the primary MVP host OS.
//
// Runs inside Electron, because the two things W0 has to prove cannot be proved outside it:
// `safeStorage` needs the Electron runtime, and serial enumeration needs the real machine.
// `npm test` covers the logic that does not; this covers the parts that do.
//
// Prints a report and exits non-zero on any failure, so CI can run it as a gate. It never
// prints secret material: only lengths, booleans and paths.

import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { randomBytes } from "node:crypto";
import { app } from "electron";
import { create_console_window, register_ipc_handlers } from "../main/console_window";
import { aead_known_answer_failures } from "../protocol/aead_known_answer";
import { group_ports_by_device, list_serial_ports, select_probe_candidates } from "../serial/port_discovery";
import { create_safe_storage_backend } from "../secret_store/safe_storage_backend";
import { default_store_file_path, SecretStore } from "../secret_store/secret_store";
import { SecretValue } from "../secret_store/secret_value";

/** MVP pair roots are 32 bytes (D-044); use the same size so the check is representative. */
const TEST_SECRET_BYTES = 32;
const TEST_SECRET_REFERENCE = "verify.host_check.scratch";

/** How long the hidden window gets to load, run its preload bridge, and render. */
const WINDOW_STARTUP_TIMEOUT_MS = 15_000;
const WINDOW_POLL_INTERVAL_MS = 100;

/** Placeholder text `index.html` ships with. Still present means the renderer never ran. */
const RENDERER_PLACEHOLDER = "…";

const failures: string[] = [];

const report = (line: string): void => {
    process.stdout.write(`${line}\n`);
};

const fail = (line: string): void => {
    failures.push(line);
    report(`  FAIL  ${line}`);
};

const check_serial_discovery = async (): Promise<void> => {
    report("");
    report("Serial discovery");

    const ports = await list_serial_ports();
    const devices = group_ports_by_device(ports);

    report(`  ${String(ports.length)} port(s) in ${String(devices.length)} device group(s)`);

    for (const device of devices) {
        const identity = `${device.vendor_id ?? "----"}:${device.product_id ?? "----"}`;
        const stability = device.has_stable_key ? "stable key" : "location-only key";
        report(`  - ${device.device_key}  (${identity}, ${stability})`);
        report(`      manufacturer: ${device.manufacturer ?? "(none)"}`);

        for (const port of select_probe_candidates(device)) {
            const interface_text = port.usb_interface_number === null ? "unknown" : String(port.usb_interface_number);
            report(`      probe candidate: open ${port.open_path} (reported ${port.path}), usb interface ${interface_text}`);
        }
    }

    if (ports.length === 0) {
        report("  note: no serial ports attached — enumeration ran, but matched nothing");
    }
};

const check_secret_store = async (): Promise<void> => {
    report("");
    report("Protected secret store");

    const backend = create_safe_storage_backend();
    report(`  backend: ${backend.describe()}`);
    report(`  application store path: ${default_store_file_path(app.getPath("userData"))}`);

    if (!backend.is_available()) {
        fail("the OS reports no protected encryption backend");
        return;
    }

    const scratch_dir = await mkdtemp(join(tmpdir(), "obduck-console-verify-"));
    const store_path = join(scratch_dir, "scratch_secrets.json");

    try {
        const store = new SecretStore(store_path, backend);
        await store.load();

        const original = SecretValue.from_bytes(randomBytes(TEST_SECRET_BYTES));
        await store.put(TEST_SECRET_REFERENCE, original);
        report(`  wrote a ${String(original.byte_length)}-byte value under "${TEST_SECRET_REFERENCE}"`);

        const reopened = new SecretStore(store_path, backend);
        await reopened.load();
        const recovered = await reopened.get(TEST_SECRET_REFERENCE);

        if (recovered === null) {
            fail("the value did not survive reopening the store");
        } else if (!recovered.equals(original)) {
            fail("the decrypted value did not match what was stored");
        } else {
            report("  round trip through a reopened store: OK");
        }

        const on_disk = await readFile(store_path, "utf8");
        if (on_disk.includes(original.expose_base64())) {
            fail("the plaintext value appears in the store file");
        } else {
            report("  plaintext is absent from the store file: OK");
        }

        const printed = `${String(original)} ${JSON.stringify({ key: original })}`;
        if (printed.includes(original.expose_base64())) {
            fail("SecretValue leaked its bytes when printed");
        } else {
            report(`  SecretValue redacts when printed: ${printed}`);
        }

        await reopened.delete(TEST_SECRET_REFERENCE);
    } finally {
        await rm(scratch_dir, { recursive: true, force: true });
    }
};

/**
 * The V1 envelopes' AEAD inside Electron itself. Its BoringSSL has no ChaCha20-Poly1305, so a
 * test under Node cannot show that the implementation the app ships runs here (D-111).
 */
const check_aead = (): void => {
    report("");
    report("ChaCha20-Poly1305 (RFC 8439)");

    const aead_failures = aead_known_answer_failures();
    for (const line of aead_failures) {
        fail(line);
    }
    if (aead_failures.length === 0) {
        report("  RFC 8439's known answer, and a changed tag and AAD refused: OK");
    }
};

const sleep = (milliseconds: number): Promise<void> => {
    return new Promise((resolve) => setTimeout(resolve, milliseconds));
};

/**
 * Start the real window offscreen and confirm the whole startup path works: the preload
 * bridge is exposed across the context-isolation boundary, IPC reaches the main process, and
 * the renderer paints what came back. A build that compiles but cannot start is not a
 * delivered application.
 */
const check_window_startup = async (): Promise<void> => {
    report("");
    report("Window startup");

    register_ipc_handlers();
    const window = create_console_window({ show: false });

    try {
        await new Promise<void>((resolve, reject) => {
            window.webContents.once("did-finish-load", () => resolve());
            window.webContents.once("did-fail-load", (_event, code, description) => {
                reject(new Error(`did-fail-load ${String(code)}: ${description}`));
            });
        });

        report("  index.html loaded");

        const has_bridge = await window.webContents.executeJavaScript(
            "typeof window.obduck_console === 'object'"
        ) as boolean;

        if (!has_bridge) {
            fail("the preload script did not expose the obduck_console bridge");
            return;
        }

        report("  preload bridge reached the renderer across context isolation");

        const deadline = Date.now() + WINDOW_STARTUP_TIMEOUT_MS;
        let summary = RENDERER_PLACEHOLDER;

        while (Date.now() < deadline && summary === RENDERER_PLACEHOLDER) {
            await sleep(WINDOW_POLL_INTERVAL_MS);
            summary = await window.webContents.executeJavaScript(
                "document.getElementById('device_summary').textContent"
            ) as string;
        }

        if (summary === RENDERER_PLACEHOLDER) {
            fail("the renderer never replaced its placeholder — IPC did not complete");
            return;
        }

        report(`  renderer painted device discovery over IPC: ${summary}`);
    } finally {
        window.destroy();
    }
};

const run = async (): Promise<void> => {
    report("OBDuck Console — host verification");
    report(`  platform: ${process.platform} ${process.arch}`);
    report(`  electron: ${process.versions["electron"] ?? "unknown"}`);
    report(`  chromium: ${process.versions["chrome"] ?? "unknown"}`);
    report(`  node (in electron): ${process.versions["node"] ?? "unknown"}`);

    await check_serial_discovery();
    await check_secret_store();
    check_aead();
    await check_window_startup();

    report("");

    if (failures.length > 0) {
        report(`${String(failures.length)} check(s) FAILED`);
        app.exit(1);
        return;
    }

    report("all checks passed");
    app.exit(0);
};

void app.whenReady().then(async () => {
    try {
        await run();
    } catch (error: unknown) {
        report(`unhandled error: ${error instanceof Error ? error.stack ?? error.message : String(error)}`);
        app.exit(1);
    }
});
