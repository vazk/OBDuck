// Step 7b's IPC handlers, driven without Electron, a window or a port (D-094).
//
// Handlers are registered on a recorder exactly as on `ipcMain`. The Gauge is a `SimulatedGauge`
// behind the shipped code: the IPC router, `ConsoleService`, the project store, provisioning,
// the desk compiler and encoder, the install session, the layout store and the framing. Each
// Gauge is provisioned through the IPC first, as an operator would, so it holds the project's
// stable ID and dictionary before a layout goes to it.

import { readFile, mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";

import { afterEach, beforeEach, describe, expect, it } from "vitest";

import { ipc_channel_of } from "../ipc/console_ipc";
import type { ConsoleEvent, DisplayDocument, IpcMethod, IpcMethodResult, IpcRequest, IpcResponse } from "../ipc/console_ipc";
import { create_display_document, single_channel_widget } from "../display_studio/domain/defaults";
import { DISPLAY_PROFILE_IDS } from "../display_studio/domain/profiles";
import { DisplayBundleV2 } from "../protocol/generated/display";
import { DETAIL_CODE, MESSAGE_TYPE, OBJECT_BOOT_OUTCOME, STATUS_CODE } from "../protocol/usb_constants";
import { SecretStore } from "../secret_store/secret_store";
import type { EncryptionBackend } from "../secret_store/secret_store";
import type { UsbDeviceGroup } from "../serial/serial_types";
import type { DeviceLink } from "../provisioning/provision_session";
import { ConsoleService } from "./console_service";
import { register_console_ipc } from "./ipc_router";
import { SilentAfterCommitLink, SimulatedGauge } from "./simulated_gauge";
import type { SimulatedGaugeOptions } from "./simulated_gauge";

const DICTIONARY_PATH = resolve(__dirname, "../../../schema/generated/sigdict_canonical_v1.txt");

let scratch = "";
let events: ConsoleEvent[] = [];
let groups: UsbDeviceGroup[] = [];
let gauges = new Map<string, SimulatedGauge>();
let handlers = new Map<string, (event: unknown, request: unknown) => Promise<unknown>>();
let project_directory = "";
/** When set, the link the main process gets for a Gauge's port, in place of the Gauge itself. */
let wrap_link: ((gauge: SimulatedGauge) => DeviceLink) | null = null;

const fake_backend: EncryptionBackend = {
    is_available: () => true,
    describe: () => "fake-os-backend",
    encrypt_string: (plain_text: string) => Buffer.from(plain_text, "utf8").reverse(),
    decrypt_string: (cipher_text: Buffer) => Buffer.from(cipher_text).reverse().toString("utf8")
};

const call = async <M extends IpcMethod>(method: M, request: IpcRequest<M> | unknown): Promise<IpcMethodResult<M>> => {
    const handler = handlers.get(ipc_channel_of(method));
    if (handler === undefined) {
        throw new Error(`${method} is not registered`);
    }
    return (await handler(null, request)) as IpcMethodResult<M>;
};

const ok = async <M extends IpcMethod>(method: M, request: IpcRequest<M>): Promise<IpcResponse<M>> => {
    const result = await call(method, request);
    if (!result.ok) {
        throw new Error(`${method} failed: ${result.error.code} ${result.error.message}`);
    }
    return result.value;
};

const failure = async <M extends IpcMethod>(method: M, request: unknown): Promise<{ code: string; message: string; refusal: string | null }> => {
    const result = await call(method, request);
    if (result.ok) {
        return { code: "ok", message: "", refusal: null };
    }
    const detail = result.error.detail;
    return { code: result.error.code, message: result.error.message, refusal: detail?.kind === "layout_refused" ? detail.refusal : null };
};

const espressif_group = (key: string, path: string): UsbDeviceGroup => ({
    device_key: key,
    vendor_id: "303a",
    product_id: "1001",
    serial_number: key,
    location_id: null,
    manufacturer: "Espressif",
    has_stable_key: true,
    ports: [{
        path,
        open_path: path,
        vendor_id: "303a",
        product_id: "1001",
        serial_number: key,
        manufacturer: "Espressif",
        location_id: null,
        pnp_id: null,
        usb_interface_number: null
    }]
});

const sleep = (ms: number): Promise<void> => new Promise((done) => setTimeout(done, ms));

const wait_for = async (predicate: () => boolean, what: string): Promise<void> => {
    const deadline = Date.now() + 3000;
    while (!predicate()) {
        if (Date.now() > deadline) {
            throw new Error(`timed out waiting for ${what}`);
        }
        await sleep(2);
    }
};

beforeEach(async () => {
    scratch = await mkdtemp(join(tmpdir(), "obduck-display-"));
    events = [];
    groups = [];
    gauges = new Map();
    handlers = new Map();
    wrap_link = null;
    const secret_store = new SecretStore(join(scratch, "user-data", "project_secrets.json"), fake_backend);
    await secret_store.load();
    const service = new ConsoleService({
        secret_store,
        secret_store_available: () => true,
        list_usb_devices: () => Promise.resolve(groups),
        make_link: (open_path) => {
            const gauge = gauges.get(open_path);
            if (gauge === undefined) {
                throw new Error(`no simulated Gauge at ${open_path}`);
            }
            return wrap_link === null ? gauge : wrap_link(gauge);
        },
        load_dictionary: async () => Uint8Array.from(await readFile(DICTIONARY_PATH)),
        console_layouts_root: join(scratch, "console-data"),
        choose_directory: () => Promise.resolve(null),
        emit: (event) => {
            events.push(event);
        },
        session_options: { request_timeout_ms: 300, reconnect_attempts: 3, reconnect_delay_ms: 5, slcan_probe_ms: 2 },
        command_attempts: 3,
        probe_options: { request_timeout_ms: 100, reconnect_attempts: 1, reconnect_delay_ms: 1, slcan_probe_ms: 2 },
        live_flush_interval_ms: 20,
        live_reconnect_delay_ms: 10
    });
    register_console_ipc({ handle: (channel, listener) => { handlers.set(channel, listener); } }, service);
    project_directory = join(scratch, "sti");
    await ok("project_create", { directory: project_directory, name: "STI", espnow_channel: 6 });
});

afterEach(async () => {
    await call("project_close", {});
    await rm(scratch, { recursive: true, force: true });
});

const handle_of = async (key: string): Promise<string> => {
    const found = (await ok("devices_discover", { include_unknown_vendors: false })).find((device) => device.usb.device_key === key);
    if (found === undefined) {
        throw new Error(`no device ${key}`);
    }
    return found.device_handle;
};

/** A Gauge attached, provisioned through the IPC as `name`, and scanned again. Its stable ID. */
const provisioned_gauge = async (name: string, options: SimulatedGaugeOptions = {}): Promise<{ gauge: SimulatedGauge; id: string }> => {
    const path = `/dev/${name}`;
    const gauge = new SimulatedGauge({ factory_mac: Uint8Array.of(0x02, 0, 0, 0, 0, gauges.size + 1), ...options });
    gauges.set(path, gauge);
    groups.push(espressif_group(name, path));
    await ok("device_provision", { device_handle: await handle_of(name), role: "gauge", name });
    await ok("devices_discover", { include_unknown_vendors: false });
    return { gauge, id: Buffer.from(gauge.device.device_id).toString("hex") };
};

const layout = (label = "RPM", profile: string = DISPLAY_PROFILE_IDS.WAVESHARE_143_CO5300): DisplayDocument => {
    const base = create_display_document({ id: "road", name: "Road", display_profile_id: DISPLAY_PROFILE_IDS.WAVESHARE_143_CO5300 });
    return {
        ...base,
        display_profile_id: profile,
        views: [{
            ...base.views[0]!,
            widgets: [single_channel_widget({
                id: "rpm",
                kind: "dial",
                label: label,
                signal_name: "engine_rpm",
                source_unit: "rpm",
                scale: { minimum: 0, maximum: 8000, decimals: 0, dirty_epsilon: 25 },
                bounds: { x: 40, y: 40, width: 380, height: 380 }
            })]
        }]
    };
};

const progress_of = (id: string): Extract<ConsoleEvent, { type: "display_install_progress" }>[] =>
    events.filter((event): event is Extract<ConsoleEvent, { type: "display_install_progress" }> =>
        event.type === "display_install_progress" && event.device_id_hex === id);

/** The transfer the project wrote down for this Gauge, or null. */
const pending_of = async (id: string): Promise<unknown> => {
    const text = await readFile(join(project_directory, "layouts", "assignments.json"), "utf8").catch(() => null);
    if (text === null) {
        return null;
    }
    return (JSON.parse(text) as { gauges: Record<string, { pending: unknown } | undefined> }).gauges[id]?.pending ?? null;
};

const begins_of = (gauge: SimulatedGauge): number => gauge.received.filter((type) => type === MESSAGE_TYPE.BEGIN_OBJECT_TRANSFER).length;

describe("installing a layout from Display Studio", () => {
    it("compiles for the Gauge's stable ID, installs with progress, and keeps the bundle by its hash", async () => {
        const { gauge, id } = await provisioned_gauge("gauge-1", { max_chunk_bytes: 64 });
        const plan = await ok("display_install_plan", { device_id_hex: id, document: layout() });
        expect(plan.ok).toBe(true);
        expect(plan.record_name).toBe("gauge-1");
        expect(plan.sha256_hex).toMatch(/^[0-9a-f]{64}$/u);
        expect(plan.encoded_size).toBeGreaterThan(0);
        expect(plan.issues.filter((issue) => issue.severity === "error")).toStrictEqual([]);

        const installed = await ok("display_install", { device_id_hex: id, sha256_hex: plan.sha256_hex! });
        expect(installed.outcome).toBe("installed");
        // The reconnecting Gauge's own report, not the commit's answer, says what runs.
        expect(installed.status?.active?.sha256_hex).toBe(plan.sha256_hex);
        expect(installed.status?.active?.document?.name).toBe("Road");
        expect(installed.status?.boot_outcome).toBe("active");
        expect(Buffer.from(gauge.active?.sha256 ?? []).toString("hex")).toBe(plan.sha256_hex);
        expect(gauge.restarts).toBe(1);
        // Chunks honour the Gauge's advertised size.
        expect(Math.max(...gauge.chunk_sizes)).toBeLessThanOrEqual(64);

        const progress = progress_of(id);
        const phases = progress.map((event) => event.phase).filter((phase, index, all) => all[index - 1] !== phase);
        expect(phases).toStrictEqual(["connecting", "checking", "beginning", "transferring", "committing", "restarting", "confirming"]);
        const acknowledged = progress.map((event) => event.acknowledged_bytes);
        expect(acknowledged).toStrictEqual([...acknowledged].sort((left, right) => left - right));
        expect(acknowledged.at(-1)).toBe(plan.encoded_size);
        expect(progress.every((event) => event.total_bytes === plan.encoded_size)).toBe(true);

        const kept = await readFile(join(project_directory, "layouts", "bundles", `${plan.sha256_hex!}.bin`));
        expect(kept.length).toBe(plan.encoded_size);
        const assignments = JSON.parse(await readFile(join(project_directory, "layouts", "assignments.json"), "utf8")) as {
            gauges: Record<string, { installed: { sha256_hex: string }[]; pending: unknown; document: { name: string } }>;
        };
        expect(assignments.gauges[id]?.installed.map((entry) => entry.sha256_hex)).toStrictEqual([plan.sha256_hex]);
        expect(assignments.gauges[id]?.pending).toBeNull();
        expect(assignments.gauges[id]?.document.name).toBe("Road");

        // Installing it again stops at GetObjectStatus.
        const again = await ok("display_install", { device_id_hex: id, sha256_hex: plan.sha256_hex! });
        expect(again.outcome).toBe("already_installed");
        expect(begins_of(gauge)).toBe(1);
    });

    it("judges a document at the desk, sends nothing it refuses, and names a Gauge by a record or an attached unit", async () => {
        const { id } = await provisioned_gauge("gauge-1");
        const refused = await ok("display_install_plan", { device_id_hex: id, document: layout("A LABEL FAR TOO LONG FOR A GAUGE") });
        expect(refused.ok).toBe(false);
        expect(refused.sha256_hex).toBeNull();
        expect(refused.issues.some((issue) => issue.severity === "error" && issue.code === "LABEL_TOO_LONG")).toBe(true);

        expect((await failure("display_install", { device_id_hex: id, sha256_hex: "ab".repeat(32) })).code).toBe("LAYOUT_NOT_FOUND");
        expect((await failure("display_install_plan", { device_id_hex: "11".repeat(16), document: layout() })).code).toBe("DEVICE_NOT_ATTACHED");
        await ok("project_add_bridge", { name: "bridge-1" });
        const bridge = (await ok("project_get", {}))?.devices.find((device) => device.role === "bridge");
        expect((await failure("display_status", { device_id_hex: bridge?.device_id_hex })).code).toBe("WRONG_DEVICE_KIND");
        await ok("project_add_gauge", { name: "gauge-2" });
        const unattached = (await ok("project_get", {}))?.devices.find((device) => device.name === "gauge-2");
        expect((await failure("display_status", { device_id_hex: unattached?.device_id_hex })).code).toBe("DEVICE_NOT_ATTACHED");
        // A Gauge never provisioned has no stable identity on a unit to compile for.
        const unprovisioned = await ok("display_install_plan", { device_id_hex: unattached!.device_id_hex, document: layout() });
        expect(unprovisioned.issues.map((issue) => issue.code)).toStrictEqual(["NOT_PROVISIONED"]);

        // The renderer's request is untrusted.
        expect((await failure("display_install_plan", { device_id_hex: id, document: { ...layout(), views: "x" } })).code).toBe("INVALID_REQUEST");
        expect((await failure("display_install", { device_id_hex: id, sha256_hex: "../../etc" })).code).toBe("INVALID_REQUEST");
        expect((await failure("display_identify", { device_id_hex: id, duration_ms: 30001 })).code).toBe("INVALID_REQUEST");
    });

    it("reads the Gauge's layout status, and retargets a document between panels of one geometry only", async () => {
        const { id } = await provisioned_gauge("gauge-1", { panel: 1 });
        const status = await ok("display_status", { device_id_hex: id });
        expect(status.panel?.profile_id).toBe(DISPLAY_PROFILE_IDS.WAVESHARE_143_SH8601);
        expect(status.boot_outcome).toBe("none");
        expect(status.built_in_layout).toBe(true);
        expect(status.active).toBeNull();

        const retargeted = await ok("display_install_plan", { device_id_hex: id, document: layout() });
        expect(retargeted.ok).toBe(true);
        expect(retargeted.retargeted_from).toBe(DISPLAY_PROFILE_IDS.WAVESHARE_143_CO5300);
        expect(retargeted.display_profile_id).toBe(DISPLAY_PROFILE_IDS.WAVESHARE_143_SH8601);
        expect((await ok("display_install", { device_id_hex: id, sha256_hex: retargeted.sha256_hex! })).outcome).toBe("installed");

        // A document saved for the portrait 1.64 inch panel, which format 2 does not take (D-100).
        const portrait = await ok("display_install_plan", {
            device_id_hex: id,
            document: { ...layout(), display_profile_id: "waveshare-s3-touch-amoled-1.64-co5300-v1" }
        });
        expect(portrait.ok).toBe(false);
        expect(portrait.issues.some((issue) => issue.code === "PROFILE_UNKNOWN")).toBe(true);
    });

    it("resumes inside one install after the cable is pulled and put back", async () => {
        const { gauge, id } = await provisioned_gauge("gauge-1", { max_chunk_bytes: 32 });
        const plan = await ok("display_install_plan", { device_id_hex: id, document: layout() });
        gauge.pull_cable_after_chunks = 2;
        const installed = await ok("display_install", { device_id_hex: id, sha256_hex: plan.sha256_hex! });
        expect(installed.outcome).toBe("installed");
        expect(installed.resumed).toBe(true);
        expect(installed.reconnects).toBeGreaterThan(0);
        expect(begins_of(gauge)).toBe(2);
    });

    it("keeps the transfer after a lost link, and the next install resumes it under the same transaction", async () => {
        const { gauge, id } = await provisioned_gauge("gauge-1", { max_chunk_bytes: 32 });
        const plan = await ok("display_install_plan", { device_id_hex: id, document: layout() });
        gauge.replug_after_ms = null;
        gauge.pull_cable_after_chunks = 1;
        expect((await failure("display_install", { device_id_hex: id, sha256_hex: plan.sha256_hex! })).code).toBe("LINK_LOST");
        const staged = gauge.staging;
        expect(staged?.staged.length).toBeGreaterThan(0);
        // The project wrote the transfer down before Begin.
        const status_after_loss = JSON.parse(await readFile(join(project_directory, "layouts", "assignments.json"), "utf8")) as {
            gauges: Record<string, { pending: { transaction_id_hex: string } | null }>;
        };
        expect(status_after_loss.gauges[id]?.pending?.transaction_id_hex).toBe(Buffer.from(staged!.transaction_id).toString("hex"));

        gauge.plug();
        gauge.replug_after_ms = 5;
        const resumed = await ok("display_install", { device_id_hex: id, sha256_hex: plan.sha256_hex! });
        expect(resumed.outcome).toBe("installed");
        expect(resumed.resumed).toBe(true);
    });

    it("is DEVICE_BUSY to a live view while it runs, cancels on request, and resumes after the cancel", async () => {
        const { gauge, id } = await provisioned_gauge("gauge-1", { max_chunk_bytes: 32 });
        const handle = await handle_of("gauge-1");
        const plan = await ok("display_install_plan", { device_id_hex: id, document: layout() });
        gauge.stall_after_chunks = 1;
        const running = call("display_install", { device_id_hex: id, sha256_hex: plan.sha256_hex! });
        await wait_for(() => gauge.chunk_sizes.length >= 2, "the stalled chunk");
        expect((await failure("live_start", { device_handle: handle, requested_hz: 10 })).code).toBe("DEVICE_BUSY");
        expect((await failure("display_status", { device_id_hex: id })).code).toBe("DEVICE_BUSY");
        expect((await failure("device_provision", { device_handle: handle, role: "gauge", name: "gauge-1" })).code).toBe("DEVICE_BUSY");

        expect(await ok("display_install_cancel", { device_id_hex: id })).toStrictEqual({ cancelled: true });
        const cancelled = await running;
        expect(cancelled.ok).toBe(false);
        if (!cancelled.ok) {
            expect(cancelled.error.code).toBe("INSTALL_CANCELLED");
            expect(cancelled.error.message).toContain("before the commit");
            expect(cancelled.error.detail).toStrictEqual({ kind: "install_cancelled", commit_sent: false });
        }
        expect(gauge.staging).not.toBeNull();
        expect(gauge.active).toBeNull();
        expect(await ok("display_install_cancel", { device_id_hex: id })).toStrictEqual({ cancelled: false });

        // The port is free again at once, and the next install resumes what was staged.
        gauge.plug();
        gauge.stall_after_chunks = null;
        const resumed = await ok("display_install", { device_id_hex: id, sha256_hex: plan.sha256_hex! });
        expect(resumed.outcome).toBe("installed");
        expect(resumed.resumed).toBe(true);
    });

    it("takes a cancel sent the moment an install was asked for, before it reached the port", async () => {
        const { gauge, id } = await provisioned_gauge("gauge-1", { max_chunk_bytes: 32 });
        const plan = await ok("display_install_plan", { device_id_hex: id, document: layout() });
        const received_before = gauge.received.length;
        const running = call("display_install", { device_id_hex: id, sha256_hex: plan.sha256_hex! });
        const cancel = call("display_install_cancel", { device_id_hex: id });
        expect(await cancel).toStrictEqual({ ok: true, value: { cancelled: true } });
        const cancelled = await running;
        expect(cancelled.ok).toBe(false);
        if (!cancelled.ok) {
            expect(cancelled.error.code).toBe("INSTALL_CANCELLED");
            expect(cancelled.error.message).toBe(
                "cancelled before the install reached the Gauge: nothing was sent, and the Gauge's active layout is unchanged.");
            expect(cancelled.error.detail).toStrictEqual({ kind: "install_cancelled", commit_sent: false });
        }
        // Nothing reached the Gauge, nothing is left running, and the project wrote no transfer
        // down: there is none to resume.
        expect(gauge.received.length).toBe(received_before);
        expect(gauge.staging).toBeNull();
        expect((await pending_of(id))).toBeNull();
        expect(await ok("display_install_cancel", { device_id_hex: id })).toStrictEqual({ cancelled: false });
        expect((await ok("display_install", { device_id_hex: id, sha256_hex: plan.sha256_hex! })).outcome).toBe("installed");
    });

    it("takes back the transfer it wrote down when a cancel comes before anything reached the Gauge", async () => {
        const { gauge, id } = await provisioned_gauge("gauge-1", { max_chunk_bytes: 32 });
        const plan = await ok("display_install_plan", { device_id_hex: id, document: layout() });
        const received_before = gauge.received.length;
        // The port takes its time to open: the project has written the transfer down by then.
        let opening = 0;
        wrap_link = (inner) => ({
            set_handlers: (link_handlers) => {
                inner.set_handlers(link_handlers);
            },
            open: () => {
                opening += 1;
                return new Promise<void>(() => undefined);
            },
            write: (bytes) => inner.write(bytes),
            close: () => inner.close()
        });
        const running = call("display_install", { device_id_hex: id, sha256_hex: plan.sha256_hex! });
        await wait_for(() => opening === 1, "the port to be opening");
        expect(await pending_of(id)).not.toBeNull();
        expect(await ok("display_install_cancel", { device_id_hex: id })).toStrictEqual({ cancelled: true });
        const cancelled = await running;
        expect(cancelled.ok).toBe(false);
        if (!cancelled.ok) {
            expect(cancelled.error.code).toBe("INSTALL_CANCELLED");
            expect(cancelled.error.message).toBe(
                "cancelled before the install reached the Gauge: nothing was sent, and the Gauge's active layout is unchanged.");
            expect(cancelled.error.detail).toStrictEqual({ kind: "install_cancelled", commit_sent: false });
        }
        expect(gauge.received.length).toBe(received_before);
        expect(gauge.staging).toBeNull();
        expect(await pending_of(id)).toBeNull();
        wrap_link = null;
        expect((await ok("display_install", { device_id_hex: id, sha256_hex: plan.sha256_hex! })).outcome).toBe("installed");
    });

    it("says a cancel after the commit went out may have left the layout active", async () => {
        const { gauge, id } = await provisioned_gauge("gauge-1", { max_chunk_bytes: 64 });
        const plan = await ok("display_install_plan", { device_id_hex: id, document: layout() });
        // The commit's answer is lost and the Gauge does not come back: the session is reconnecting.
        let link: SilentAfterCommitLink | null = null;
        wrap_link = (inner) => {
            link = new SilentAfterCommitLink(inner, false);
            return link;
        };
        gauge.replug_after_ms = null;
        const running = call("display_install", { device_id_hex: id, sha256_hex: plan.sha256_hex! });
        await wait_for(() => gauge.commits === 1 && gauge.restarts === 1, "the commit and the restart");
        expect((link as SilentAfterCommitLink | null)?.commit_sent).toBe(true);
        expect(await ok("display_install_cancel", { device_id_hex: id })).toStrictEqual({ cancelled: true });
        const cancelled = await running;
        expect(cancelled.ok).toBe(false);
        if (!cancelled.ok) {
            expect(cancelled.error.code).toBe("INSTALL_CANCELLED");
            expect(cancelled.error.message).toBe(
                "cancelled after the commit was sent: the Gauge may have activated the layout. Read its status to see what it runs.");
            expect(cancelled.error.detail).toStrictEqual({ kind: "install_cancelled", commit_sent: true });
        }
        // It had: the Gauge's own status says so once it is back.
        wrap_link = null;
        gauge.plug();
        expect((await ok("display_status", { device_id_hex: id })).active?.sha256_hex).toBe(plan.sha256_hex);
    });

    it("reads what is staged after a refused commit, and resumes or begins again from that (D-090)", async () => {
        const { gauge, id } = await provisioned_gauge("gauge-1");
        const plan = await ok("display_install_plan", { device_id_hex: id, document: layout() });

        gauge.refuse_next_commit = { status: { status: STATUS_CODE.WRONG_STATE, detail_code: DETAIL_CODE.INCOMPLETE_BUNDLE, human_detail: "" }, keep_staging: true };
        const kept = await failure("display_install", { device_id_hex: id, sha256_hex: plan.sha256_hex! });
        expect(kept.code).toBe("DEVICE_REFUSED");
        expect(kept.message).toContain("still stages the transfer");
        const kept_id = Buffer.from(gauge.staging!.transaction_id).toString("hex");

        gauge.refuse_next_commit = { status: { status: STATUS_CODE.INVALID_ARGUMENT, detail_code: DETAIL_CODE.BUNDLE_CONTENT_INVALID, human_detail: "SCALE_INVALID" }, keep_staging: false };
        const dropped = await failure("display_install", { device_id_hex: id, sha256_hex: plan.sha256_hex! });
        expect(dropped.code).toBe("DEVICE_REFUSED");
        expect(dropped.message).toContain("dropped the staged transfer");
        expect(gauge.received.filter((type) => type === MESSAGE_TYPE.GET_OBJECT_TRANSFER_STATUS).length).toBeGreaterThanOrEqual(2);
        // The second attempt resumed the kept transaction; nothing is staged now.
        expect(gauge.staging).toBeNull();

        const installed = await ok("display_install", { device_id_hex: id, sha256_hex: plan.sha256_hex! });
        expect(installed.outcome).toBe("installed");
        expect(installed.resumed).toBe(false);
        const assignments = JSON.parse(await readFile(join(project_directory, "layouts", "assignments.json"), "utf8")) as {
            gauges: Record<string, { pending: unknown }>;
        };
        expect(assignments.gauges[id]?.pending).toBeNull();
        expect(kept_id).toMatch(/^[0-9a-f]{32}$/u);
    });

    it("takes a staging read fault at commit as the Gauge's own failure, and resumes the kept transfer (D-085, D-090)", async () => {
        const { gauge, id } = await provisioned_gauge("gauge-1");
        const plan = await ok("display_install_plan", { device_id_hex: id, document: layout() });

        // The Gauge could not read its staged bytes to hash them: INTERNAL_ERROR / NONE, and the
        // transfer stays staged because nothing examined it.
        gauge.fail_next_staging_read = true;
        const faulted = await failure("display_install", { device_id_hex: id, sha256_hex: plan.sha256_hex! });
        expect(faulted.code).toBe("DEVICE_REFUSED");
        expect(faulted.refusal).toBeNull();
        expect(faulted.message).toContain("STAGING_READ_FAILED");
        expect(faulted.message).toContain("still stages the transfer, so Install resumes it");
        expect(faulted.message).not.toMatch(/dropped|corrupt|mismatch/iu);
        expect(gauge.staging?.staged.length).toBe(gauge.staging?.size);
        expect(gauge.active).toBeNull();

        // The next install resumes it under the same transaction and sends no chunk again.
        const chunks_before = gauge.received.filter((type) => type === MESSAGE_TYPE.WRITE_OBJECT_CHUNK).length;
        const installed = await ok("display_install", { device_id_hex: id, sha256_hex: plan.sha256_hex! });
        expect(installed.outcome).toBe("installed");
        expect(installed.resumed).toBe(true);
        expect(gauge.received.filter((type) => type === MESSAGE_TYPE.WRITE_OBJECT_CHUNK).length).toBe(chunks_before);
        expect(gauge.active?.sha256).toStrictEqual(Uint8Array.from(Buffer.from(plan.sha256_hex!, "hex")));
    });

    it("reinstalls the previous layout from the bundle the project kept (D-094 Q9)", async () => {
        const { gauge, id } = await provisioned_gauge("gauge-1");
        const first = await ok("display_install_plan", { device_id_hex: id, document: layout("FIRST") });
        await ok("display_install", { device_id_hex: id, sha256_hex: first.sha256_hex! });
        const second = await ok("display_install_plan", { device_id_hex: id, document: layout("SECOND") });
        const after_second = await ok("display_install", { device_id_hex: id, sha256_hex: second.sha256_hex! });
        expect(after_second.status?.previous?.sha256_hex).toBe(first.sha256_hex);
        expect(after_second.status?.reinstall_previous?.sha256_hex).toBe(first.sha256_hex);
        expect(after_second.status?.reinstall_previous?.kept_in_project).toBe(true);

        // A new session holds no compiled plan: the bundle comes back from the project.
        await ok("project_close", {});
        await ok("project_open", { directory: project_directory });
        await ok("devices_discover", { include_unknown_vendors: false });
        const back = await ok("display_install", { device_id_hex: id, sha256_hex: first.sha256_hex! });
        expect(back.outcome).toBe("installed");
        expect(back.status?.active?.sha256_hex).toBe(first.sha256_hex);
        expect(back.status?.previous?.sha256_hex).toBe(second.sha256_hex);
        expect(gauge.commits).toBe(3);

        // A kept bundle changed on disk is refused rather than sent.
        await writeFile(join(project_directory, "layouts", "bundles", `${second.sha256_hex!}.bin`), Uint8Array.of(1, 2, 3));
        expect((await failure("display_install", { device_id_hex: id, sha256_hex: second.sha256_hex! })).code).toBe("LAYOUT_STORAGE");
    });

    it("shows a boot fallback, identifies, and words each refusal of the Gauge's state", async () => {
        const { gauge, id } = await provisioned_gauge("gauge-1");
        const first = await ok("display_install_plan", { device_id_hex: id, document: layout("FIRST") });
        await ok("display_install", { device_id_hex: id, sha256_hex: first.sha256_hex! });
        const second = await ok("display_install_plan", { device_id_hex: id, document: layout("SECOND") });
        await ok("display_install", { device_id_hex: id, sha256_hex: second.sha256_hex! });
        gauge.spoil_newest("SCALE_INVALID view 0 widget 0");
        gauge.restart();
        await sleep(30);
        const fell_back = await ok("display_status", { device_id_hex: id });
        expect(fell_back.boot_outcome).toBe("fell_back");
        expect(fell_back.boot_outcome_value).toBe(OBJECT_BOOT_OUTCOME.FELL_BACK);
        expect(fell_back.boot_detail).toBe("SCALE_INVALID view 0 widget 0");
        expect(fell_back.active?.sha256_hex).toBe(first.sha256_hex);
        expect(fell_back.recorded_sha256_hex).toBe(second.sha256_hex);

        const identified = await ok("display_identify", { device_id_hex: id, duration_ms: 30000 });
        expect(identified).toStrictEqual({ device_id_hex: id, duration_ms: 30000, shown_id: id.slice(0, 8) });
        expect(gauge.identify_until_ms).toBeGreaterThan(Date.now());

        gauge.holds_other_dictionary = new Uint8Array(32).fill(0xee);
        expect((await failure("display_install", { device_id_hex: id, sha256_hex: second.sha256_hex! })).refusal).toBe("DICTIONARY_MISMATCH");
        gauge.holds_other_dictionary = null;

        gauge.panel = 0;
        const dark = await failure("display_identify", { device_id_hex: id, duration_ms: 1000 });
        expect([dark.code, dark.refusal]).toStrictEqual(["LAYOUT_REFUSED", "DISPLAY_UNAVAILABLE"]);
        gauge.panel = 2;

        gauge.object_service = false;
        const old_firmware = await failure("display_status", { device_id_hex: id });
        expect([old_firmware.code, old_firmware.refusal]).toStrictEqual(["LAYOUT_REFUSED", "OBJECT_TRANSFER_UNSUPPORTED"]);
    });

    it("installs on a Gauge with no project open when it holds the Console's dictionary, and keeps the bundle in the Console", async () => {
        const { gauge, id } = await provisioned_gauge("gauge-1");
        await ok("project_close", {});
        await ok("devices_discover", { include_unknown_vendors: false });

        const status = await ok("display_status", { device_id_hex: id });
        expect(status.in_project).toBe(false);
        expect(status.record_name).toBe(`Gauge ${id.slice(0, 8)}`);
        expect(status.dictionary.match).toBe(true);
        expect(status.dictionary.gauge_sha256_hex).toBe(status.dictionary.console_sha256_hex);
        expect(status.built_in_layout).toBe(true);
        expect(status.reinstall_previous).toBeNull();

        // Compiled for the Gauge's own ID, hardware string and panel, from Hello and GetObjectStatus.
        const first = await ok("display_install_plan", { device_id_hex: id, document: layout("FIRST") });
        expect(first.ok).toBe(true);
        expect(first.panel_known).toBe(true);
        const installed = await ok("display_install", { device_id_hex: id, sha256_hex: first.sha256_hex! });
        expect(installed.outcome).toBe("installed");
        expect(installed.status?.in_project).toBe(false);
        expect(Buffer.from(gauge.active?.sha256 ?? []).toString("hex")).toBe(first.sha256_hex);
        await readFile(join(scratch, "console-data", "layouts", "bundles", `${first.sha256_hex!}.bin`));

        // The Console keeps the bundles, so the previous layout can be restored.
        const second = await ok("display_install_plan", { device_id_hex: id, document: layout("SECOND") });
        const after = await ok("display_install", { device_id_hex: id, sha256_hex: second.sha256_hex! });
        expect(after.status?.reinstall_previous?.sha256_hex).toBe(first.sha256_hex);
        const back = await ok("display_install", { device_id_hex: id, sha256_hex: first.sha256_hex! });
        expect(back.status?.active?.sha256_hex).toBe(first.sha256_hex);
    });

    it("writes the project's brightness into the bundle it installs, and leaves it unset with no project open (D-101)", async () => {
        const { gauge, id } = await provisioned_gauge("gauge-1");
        const sent_brightness = (): number => DisplayBundleV2.decode(gauge.active?.bytes ?? new Uint8Array()).brightness_percent;

        const unset = await ok("display_install_plan", { device_id_hex: id, document: layout() });
        expect(unset.brightness_percent).toBeNull();

        const revision = (await ok("project_get", {}))?.project_revision;
        const project = await ok("project_set_display_brightness", { brightness_percent: 70 });
        expect(project.display_brightness_percent).toBe(70);
        // No provisioning bundle holds it, so the revision stays and nothing needs provisioning.
        expect(project.project_revision).toBe(revision);
        expect(project.devices.every((device) => !device.needs_provisioning)).toBe(true);
        const planned = await ok("display_install_plan", { device_id_hex: id, document: layout() });
        expect(planned.brightness_percent).toBe(70);
        expect(planned.sha256_hex).not.toBe(unset.sha256_hex);
        await ok("display_install", { device_id_hex: id, sha256_hex: planned.sha256_hex! });
        expect(sent_brightness()).toBe(70);

        // The project file holds it, so a reopened project still sends it.
        await ok("project_close", {});
        await ok("project_open", { directory: project_directory });
        expect((await ok("project_get", {}))?.display_brightness_percent).toBe(70);

        // With no project open, the same document goes with the level unset: the Gauge's own.
        await ok("project_close", {});
        await ok("devices_discover", { include_unknown_vendors: false });
        const without = await ok("display_install_plan", { device_id_hex: id, document: layout() });
        expect(without.brightness_percent).toBeNull();
        await ok("display_install", { device_id_hex: id, sha256_hex: without.sha256_hex! });
        expect(sent_brightness()).toBe(0);
    });

    it("takes a project brightness of 20 to 100 or null only", async () => {
        for (const brightness_percent of [0, 19, 101, 55.5, "70", undefined]) {
            expect((await failure("project_set_display_brightness", { brightness_percent })).code).toBe("INVALID_REQUEST");
        }
        expect((await ok("project_set_display_brightness", { brightness_percent: 20 })).display_brightness_percent).toBe(20);
        expect((await ok("project_set_display_brightness", { brightness_percent: null })).display_brightness_percent).toBeNull();
        await ok("project_close", {});
        expect((await failure("project_set_display_brightness", { brightness_percent: 50 })).code).toBe("NO_PROJECT_OPEN");
    });

    it("says a Gauge provisioned with another dictionary needs its project, and refuses at the desk", async () => {
        const { gauge, id } = await provisioned_gauge("gauge-1");
        await ok("project_close", {});
        await ok("devices_discover", { include_unknown_vendors: false });
        gauge.holds_other_dictionary = new Uint8Array(32).fill(0xee);
        const status = await ok("display_status", { device_id_hex: id });
        expect(status.dictionary).toMatchObject({ match: false, gauge_sha256_hex: "ee".repeat(32) });
        expect(status.dictionary.message).toBe("This Gauge was provisioned with another dictionary; open its project.");
        const plan = await ok("display_install_plan", { device_id_hex: id, document: layout() });
        expect(plan.ok).toBe(false);
        expect(plan.issues.map((issue) => issue.code)).toContain("DICTIONARY_MISMATCH");
        expect(gauge.received.filter((type) => type === MESSAGE_TYPE.BEGIN_OBJECT_TRANSFER)).toStrictEqual([]);
    });

    it("tells a Gauge whose firmware runs format 1 to update, at the desk and at install, and sends it nothing", async () => {
        const { gauge, id } = await provisioned_gauge("gauge-1", { supported_formats: [1] });
        const status = await ok("display_status", { device_id_hex: id });
        expect(status.supported_formats).toStrictEqual([1]);
        const plan = await ok("display_install_plan", { device_id_hex: id, document: layout() });
        expect(plan.ok).toBe(false);
        expect(plan.issues.find((issue) => issue.code === "FORMAT_UNSUPPORTED")?.message).toMatch(/update the Gauge's firmware/u);

        // Compiled while its firmware took format 2, installed after it went back to format 1.
        gauge.supported_formats = [2];
        await ok("display_status", { device_id_hex: id });
        const compiled = await ok("display_install_plan", { device_id_hex: id, document: layout() });
        expect(compiled.ok).toBe(true);
        gauge.supported_formats = [1];
        const refused = await failure("display_install", { device_id_hex: id, sha256_hex: compiled.sha256_hex! });
        expect([refused.code, refused.refusal]).toStrictEqual(["LAYOUT_REFUSED", "FORMAT_UNSUPPORTED"]);
        expect(refused.message).toMatch(/takes layout format 1, and this layout is format 2: update the Gauge's firmware/u);
        expect(begins_of(gauge)).toBe(0);
    });

    it("identifies a Gauge by its discovery handle, an unprovisioned one included", async () => {
        const path = "/dev/factory-gauge";
        const gauge = new SimulatedGauge({ factory_mac: Uint8Array.of(0x02, 0, 0, 0xab, 0xcd, 0xef) });
        gauges.set(path, gauge);
        groups.push(espressif_group("factory-gauge", path));
        const handle = await handle_of("factory-gauge");
        // No record names it, so it is reached by the handle the last scan gave it, and shows the
        // end of its factory MAC.
        const identified = await ok("display_identify", { device_handle: handle, duration_ms: 5000 });
        expect(identified).toStrictEqual({ device_id_hex: "", duration_ms: 5000, shown_id: "abcdef" });
        expect(gauge.identify_until_ms).toBeGreaterThan(Date.now());

        // A provisioned Gauge by its handle shows the start of its stable ID.
        const { id } = await provisioned_gauge("gauge-1");
        expect(await ok("display_identify", { device_handle: await handle_of("gauge-1"), duration_ms: 0 }))
            .toStrictEqual({ device_id_hex: id, duration_ms: 0, shown_id: id.slice(0, 8) });

        // Only a Gauge has an identify screen; a handle no scan gave is refused; one way to name it.
        await ok("project_add_bridge", { name: "bridge-1" });
        gauges.set("/dev/bridge", new SimulatedGauge({ role: "bridge", factory_mac: Uint8Array.of(0x02, 0, 0, 0, 0, 0x99) }));
        groups.push(espressif_group("bridge", "/dev/bridge"));
        expect((await failure("display_identify", { device_handle: await handle_of("bridge"), duration_ms: 1000 })).code).toBe("WRONG_DEVICE_KIND");
        expect((await failure("display_identify", { device_handle: "usb-nowhere", duration_ms: 1000 })).code).toBe("UNKNOWN_DEVICE_HANDLE");
        expect((await failure("display_identify", { device_handle: handle, device_id_hex: id, duration_ms: 1000 })).code).toBe("INVALID_REQUEST");
    });

    it("reads a detail code only together with its status (D-090 part 1)", async () => {
        const { gauge, id } = await provisioned_gauge("gauge-1");
        const refused = (status: number, detail_code: number): { status: number; detail_code: number; human_detail: string } =>
            ({ status, detail_code, human_detail: "" });
        // The detail with the status docs/17 gives it is the Gauge's state, in the contract's words.
        gauge.refuse_next = { message_type: MESSAGE_TYPE.IDENTIFY_GAUGE, status: refused(STATUS_CODE.WRONG_STATE, DETAIL_CODE.DISPLAY_UNAVAILABLE) };
        const dark = await failure("display_identify", { device_id_hex: id, duration_ms: 1000 });
        expect([dark.code, dark.refusal]).toStrictEqual(["LAYOUT_REFUSED", "DISPLAY_UNAVAILABLE"]);
        gauge.refuse_next = { message_type: MESSAGE_TYPE.GET_OBJECT_STATUS, status: refused(STATUS_CODE.WRONG_STATE, DETAIL_CODE.NOT_PROVISIONED) };
        const unprovisioned = await failure("display_status", { device_id_hex: id });
        expect([unprovisioned.code, unprovisioned.refusal]).toStrictEqual(["LAYOUT_REFUSED", "NOT_PROVISIONED"]);

        // The same detail under another status is that status's general refusal.
        gauge.refuse_next = { message_type: MESSAGE_TYPE.IDENTIFY_GAUGE, status: refused(STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.DISPLAY_UNAVAILABLE) };
        expect(await failure("display_identify", { device_id_hex: id, duration_ms: 1000 })).toMatchObject({ code: "DEVICE_REFUSED", refusal: null });
        gauge.refuse_next = { message_type: MESSAGE_TYPE.GET_OBJECT_STATUS, status: refused(STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.NOT_PROVISIONED) };
        expect(await failure("display_status", { device_id_hex: id })).toMatchObject({ code: "DEVICE_REFUSED", refusal: null });

        // A store failure is INTERNAL_ERROR with its detail; the detail alone is not one, and the
        // status read after the refusal decides as for any refused commit.
        const plan = await ok("display_install_plan", { device_id_hex: id, document: layout() });
        gauge.refuse_next_commit = { status: refused(STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.CONFIGURATION_STORE_FAILED), keep_staging: true };
        const not_a_store_failure = await failure("display_install", { device_id_hex: id, sha256_hex: plan.sha256_hex! });
        expect(not_a_store_failure).toMatchObject({ code: "DEVICE_REFUSED", refusal: null });
        expect(not_a_store_failure.message).toContain("still stages the transfer");
        gauge.refuse_next_commit = { status: refused(STATUS_CODE.INTERNAL_ERROR, DETAIL_CODE.CONFIGURATION_STORE_FAILED), keep_staging: false };
        expect((await failure("display_install", { device_id_hex: id, sha256_hex: plan.sha256_hex! })).refusal).toBe("STORE_FAILED");
    });
});
