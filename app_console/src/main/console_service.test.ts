// The main process's IPC handlers, driven without Electron, a window or a port.
//
// Handlers are registered on a recorder exactly as on `ipcMain` and invoked with the requests a
// renderer would send. Devices are `SimulatedDevice`s behind the real `ProvisionSession`, so the
// whole path below the IPC boundary is the shipped code: request validation, the project model,
// the bundle builder, the session and the framing.

import { mkdir, mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { homedir, hostname, tmpdir } from "node:os";
import { join, resolve } from "node:path";

import { afterEach, beforeEach, describe, expect, it } from "vitest";

import { IPC_METHODS, ipc_channel_of } from "../ipc/console_ipc";
import type { ConsoleEvent, IpcMethod, IpcMethodResult, IpcRequest, IpcResponse } from "../ipc/console_ipc";
import { ProvisioningBundle } from "../protocol/generated/provisioning";
import { STATUS_CODE } from "../protocol/usb_constants";
import { ProjectLock, ProjectLockedError } from "../provisioning/project_lock";
import { ProjectStore } from "../provisioning/project_store";
import { SimulatedDevice } from "../provisioning/simulated_device";
import type { SimulatedDeviceOptions } from "../provisioning/simulated_device";
import { SecretStore } from "../secret_store/secret_store";
import type { EncryptionBackend } from "../secret_store/secret_store";
import type { UsbDeviceGroup } from "../serial/serial_types";
import { ConsoleService } from "./console_service";
import { register_console_ipc } from "./ipc_router";

const DICTIONARY_PATH = resolve(__dirname, "../../../schema/generated/sigdict_canonical_v1.txt");

let scratch = "";
let available = true;
let events: ConsoleEvent[] = [];
let groups: UsbDeviceGroup[] = [];
let devices = new Map<string, SimulatedDevice>();
let secret_store: SecretStore;
let handlers = new Map<string, (event: unknown, request: unknown) => Promise<unknown>>();

const fake_backend: EncryptionBackend = {
    is_available: () => available,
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

/** The value, or a failed test naming the error. */
const ok = async <M extends IpcMethod>(method: M, request: IpcRequest<M>): Promise<IpcResponse<M>> => {
    const result = await call(method, request);
    if (!result.ok) {
        throw new Error(`${method} failed: ${result.error.code} ${result.error.message}`);
    }
    return result.value;
};

const error_code = async <M extends IpcMethod>(method: M, request: unknown): Promise<string> => {
    const result = await call(method, request);
    return result.ok ? "ok" : result.error.code;
};

const espressif_group = (key: string, ports: string[]): UsbDeviceGroup => ({
    device_key: key,
    vendor_id: "303a",
    product_id: "4001",
    serial_number: key,
    location_id: null,
    manufacturer: "Espressif",
    has_stable_key: true,
    ports: ports.map((path) => ({
        path,
        open_path: path,
        vendor_id: "303a",
        product_id: "4001",
        serial_number: key,
        manufacturer: "Espressif",
        location_id: null,
        pnp_id: null,
        usb_interface_number: null
    }))
});

const attach = (key: string, ports: { path: string; device: Partial<SimulatedDeviceOptions> }[]): SimulatedDevice[] => {
    groups.push(espressif_group(key, ports.map((port) => port.path)));
    return ports.map((port) => {
        const device = new SimulatedDevice(port.device);
        devices.set(port.path, device);
        return device;
    });
};

const handle_of = async (key: string): Promise<string> => {
    const found = (await ok("devices_discover", { include_unknown_vendors: false })).find(
        (device) => device.usb.device_key === key
    );
    if (found === undefined) {
        throw new Error(`no device ${key}`);
    }
    return found.device_handle;
};

beforeEach(async () => {
    scratch = await mkdtemp(join(tmpdir(), "obduck-main-"));
    available = true;
    events = [];
    groups = [];
    devices = new Map();
    handlers = new Map();
    secret_store = new SecretStore(join(scratch, "user-data", "project_secrets.json"), fake_backend);
    await secret_store.load();
    const service = new ConsoleService({
        secret_store,
        secret_store_available: () => available,
        list_usb_devices: () => Promise.resolve(groups),
        make_link: (open_path) => {
            const device = devices.get(open_path);
            if (device === undefined) {
                throw new Error(`no simulated device at ${open_path}`);
            }
            return device;
        },
        load_dictionary: async () => Uint8Array.from(await readFile(DICTIONARY_PATH)),
        choose_directory: () => Promise.resolve(join(scratch, "chosen")),
        emit: (event) => {
            events.push(event);
        },
        session_options: { request_timeout_ms: 300, reconnect_attempts: 3, reconnect_delay_ms: 5, slcan_probe_ms: 5 },
        command_attempts: 3,
        probe_options: { request_timeout_ms: 100, reconnect_attempts: 1, reconnect_delay_ms: 1, slcan_probe_ms: 5 },
        live_flush_interval_ms: 20,
        live_reconnect_delay_ms: 10
    });
    register_console_ipc(
        {
            handle: (channel, listener) => {
                handlers.set(channel, listener);
            }
        },
        service
    );
});

afterEach(async () => {
    await call("project_close", {});
    await rm(scratch, { recursive: true, force: true });
});

const create_project = async (): Promise<string> => {
    const directory = join(scratch, "sti");
    await ok("project_create", { directory, name: "2014 Subaru WRX STI", espnow_channel: 6 });
    return directory;
};

/** Every key the project holds, as base64 and hex, read through the store as the main process would. */
const key_forms = async (directory: string): Promise<string[]> => {
    const store = await ProjectStore.open(directory, { os_protected: secret_store, allow_headless_file: false });
    const values = [store.broadcast_key, ...store.gauges().map((gauge) => store.pair_root_of(gauge))];
    return values.flatMap((value) => [value.expose_base64(), value.expose().toString("hex")]);
};

const sleep = (ms: number): Promise<void> => new Promise((done) => setTimeout(done, ms));

const wait_for = async (predicate: () => boolean, what: string): Promise<void> => {
    const deadline = Date.now() + 3000;
    while (!predicate()) {
        if (Date.now() > deadline) {
            throw new Error(`timed out waiting for ${what}`);
        }
        await sleep(5);
    }
};

describe("the IPC contract", () => {
    it("registers every method on its channel, and the preload lists exactly the same methods", async () => {
        expect(Array.from(handlers.keys()).sort()).toEqual(IPC_METHODS.map((method) => `obduck:${method}`).sort());
        // The sandboxed preload cannot import the list, so it repeats it; the compiler checks
        // completeness, and this checks it is the same list and nothing more.
        const preload = await readFile(resolve(__dirname, "preload.ts"), "utf8");
        const listed = /const METHODS = \[([^\]]*)\]/u.exec(preload)?.[1] ?? "";
        expect(Array.from(listed.matchAll(/"([a-z_]+)"/gu), (match) => match[1]).sort()).toEqual([...IPC_METHODS].sort());
    });

    it("answers a malformed request INVALID_REQUEST instead of acting on it", async () => {
        expect(await error_code("project_create", null)).toBe("INVALID_REQUEST");
        expect(await error_code("project_create", { directory: "/x", name: "x", espnow_channel: 12 })).toBe("INVALID_REQUEST");
        expect(await error_code("device_provision", { device_handle: "usb-1", role: "ecu", name: "x" })).toBe(
            "INVALID_REQUEST"
        );
        expect(await error_code("live_start", { device_handle: "usb-1", requested_hz: "fast" })).toBe("INVALID_REQUEST");
    });
});

describe("projects", () => {
    it("creates, closes and reopens a project whose keys are in the OS-protected store", async () => {
        const directory = await create_project();
        const created = await ok("project_get", {});
        expect(created?.secret_store_kind).toBe("os-protected");
        expect(created?.console_id_hex).toMatch(/^[0-9a-f]{32}$/u);
        expect(created?.dictionary.name).toBe("obduck_mvp");

        await ok("project_close", {});
        expect(await ok("project_get", {})).toBeNull();
        expect(await error_code("project_add_gauge", { name: "gauge-1" })).toBe("NO_PROJECT_OPEN");

        const reopened = await ok("project_open", { directory });
        expect(reopened.project_id_hex).toBe(created?.project_id_hex);
        expect(await error_code("project_create", { directory, name: "again", espnow_channel: 6 })).toBe("PROJECT_EXISTS");
    });

    it("reads a typed ~ as the home directory, and refuses a relative folder instead of using the working directory", async () => {
        const missing = `.obduck-console-test-${String(process.pid)}-missing`;
        const opened = await call("project_open", { directory: `~/${missing}` });
        expect(opened.ok).toBe(false);
        if (!opened.ok) {
            expect(opened.error.code).toBe("PROJECT_NOT_FOUND");
            expect(opened.error.message).toContain(join(homedir(), missing));
            expect(opened.error.message).not.toContain(process.cwd());
        }
        for (const method of ["project_open", "project_migrate"] as const) {
            const refused = await call(method, { directory: ".obduck/bench" });
            expect(refused.ok ? "ok" : refused.error.code).toBe("RELATIVE_PATH");
            expect(refused.ok ? "" : refused.error.message).toContain("give a full path");
        }
        expect(await error_code("project_create", { directory: "bench", name: "STI", espnow_channel: 6 })).toBe("RELATIVE_PATH");
        expect(await ok("project_get", {})).toBeNull();
    });

    it("holds the project's lock while it is open, refuses one held elsewhere, and releases on close (D-088)", async () => {
        const directory = await create_project();
        // Created is opened: provision_cli cannot take it now.
        await expect(ProjectLock.acquire(directory, { tool: "provision_cli" })).rejects.toBeInstanceOf(ProjectLockedError);
        await ok("project_close", {});

        const cli = await ProjectLock.acquire(directory, { tool: "provision_cli" });
        const refused = await call("project_open", { directory });
        expect(refused.ok).toBe(false);
        if (!refused.ok) {
            expect(refused.error.code).toBe("PROJECT_LOCKED");
            expect(refused.error.message).toContain(`provision_cli (process ${String(process.pid)}`);
        }
        expect(await ok("project_get", {})).toBeNull();
        expect(await error_code("project_migrate", { directory })).toBe("PROJECT_LOCKED");
        await cli.release();

        await ok("project_open", { directory });
        await expect(ProjectLock.acquire(directory, { tool: "provision_cli" })).rejects.toBeInstanceOf(ProjectLockedError);
        await ok("project_close", {});
        const after = await ProjectLock.acquire(directory, { tool: "provision_cli" });
        await after.release();
    });

    it("says when a stale lock cannot be reclaimed because a takeover was cut short, naming both files (D-088)", async () => {
        const directory = await create_project();
        await ok("project_close", {});
        // A Console that crashed holding the project, then one that stopped while taking it over.
        const lock_path = join(directory, "console.lock");
        const reclaim_path = `${lock_path}.reclaim`;
        const gone = JSON.stringify({
            format: "obduck-project-lock", pid: 999_999, host: hostname(), tool: "console", token: "ab".repeat(16),
            taken_at: "2026-12-24T00:00:00.000Z"
        });
        await writeFile(lock_path, gone);
        await writeFile(reclaim_path, gone);

        const refused = await call("project_open", { directory });
        expect(refused.ok).toBe(false);
        if (!refused.ok) {
            expect(refused.error.code).toBe("PROJECT_LOCKED");
            expect(refused.error.detail).toStrictEqual({ kind: "project_lock_reclaim_blocked", lock_path, reclaim_path });
            expect(refused.error.message).toContain(reclaim_path);
        }
        expect(await ok("project_get", {})).toBeNull();

        // A live holder stays a plain PROJECT_LOCKED, with no such detail.
        await rm(reclaim_path);
        await rm(lock_path);
        const cli = await ProjectLock.acquire(directory, { tool: "provision_cli" });
        const held = await call("project_open", { directory });
        expect(held.ok ? null : held.error.detail).toBeNull();
        expect(held.ok ? "ok" : held.error.code).toBe("PROJECT_LOCKED");
        await cli.release();
    });

    it("releases the lock of a project it could not open", async () => {
        const directory = join(scratch, "bench-copy");
        await ProjectStore.create(
            directory,
            { espnow_channel: 6, name: "bench", secret_store: "headless-file" },
            { os_protected: null, allow_headless_file: true }
        );
        expect(await error_code("project_open", { directory })).toBe("NEEDS_MIGRATION");
        const lock = await ProjectLock.acquire(directory, { tool: "provision_cli" });
        await lock.release();
    });

    it("refuses to make or open a project when the OS will not protect keys", async () => {
        available = false;
        expect(await error_code("project_create", { directory: join(scratch, "p"), name: "p", espnow_channel: 6 })).toBe(
            "SECRET_STORE_UNAVAILABLE"
        );
    });

    it("refuses a project directory inside a git work tree", async () => {
        await mkdir(join(scratch, "repo", ".git"), { recursive: true });
        expect(
            await error_code("project_create", { directory: join(scratch, "repo", "p"), name: "p", espnow_channel: 6 })
        ).toBe("INSIDE_REPOSITORY");
    });

    it("asks to migrate a bench project, then moves its keys and opens it", async () => {
        const directory = join(scratch, "bench-copy");
        const bench = await ProjectStore.create(
            directory,
            { espnow_channel: 6, name: "bench", secret_store: "headless-file" },
            { os_protected: null, allow_headless_file: true }
        );
        bench.add_gauge("gauge-1");
        await bench.save();

        expect(await error_code("project_open", { directory })).toBe("NEEDS_MIGRATION");
        const migrated = await ok("project_migrate", { directory });
        expect(migrated.keys_moved).toBe(2);
        expect(migrated.project.secret_store_kind).toBe("os-protected");
        expect(migrated.project.devices.map((device) => device.logical_address)).toEqual([0x20]);
    });

    it("adds, replaces and removes devices, each Gauge operation bumping the revision", async () => {
        await create_project();
        let project = await ok("project_add_gauge", { name: "gauge-1" });
        expect(project.project_revision).toBe(2);
        project = await ok("project_add_gauge", { name: "gauge-2" });
        expect(project.devices.map((device) => device.logical_address)).toEqual([0x20, 0x21]);
        project = await ok("project_add_bridge", { name: "bridge-1" });
        expect(project.project_revision).toBe(3);
        project = await ok("project_replace_gauge", { name: "gauge-1" });
        expect(project.project_revision).toBe(4);
        expect(project.devices[0]?.logical_address).toBe(0x22);
        project = await ok("project_remove_device", { name: "gauge-2" });
        expect(project.project_revision).toBe(5);
        expect(project.devices.map((device) => device.name)).toEqual(["gauge-1", "bridge-1"]);
        expect(await error_code("project_add_gauge", { name: "gauge-1" })).toBe("RECORD_CONFLICT");
        expect(await error_code("project_remove_device", { name: "nobody" })).toBe("RECORD_CONFLICT");
        // A refused change leaves the project as it was on disk.
        expect((await ok("project_get", {}))?.project_revision).toBe(5);
    });
});

describe("discovery", () => {
    it("identifies each device by probing, never by port order, and probes only Espressif devices", async () => {
        await create_project();
        // The Hub's first interface in probe order is SLCAN; the product interface is the second.
        attach("hub", [
            { path: "/dev/hub-a", device: { role: "hub", answer_as_slcan: true } },
            { path: "/dev/hub-b", device: { role: "hub" } }
        ]);
        attach("gauge", [{ path: "/dev/gauge", device: { role: "gauge" } }]);
        attach("silent", [{ path: "/dev/silent", device: { silent: true } }]);
        attach("old", [{ path: "/dev/old", device: { major: 2 } }]);
        groups.push({ ...espressif_group("ftdi", ["/dev/ftdi"]), vendor_id: "0403" });

        const found = await ok("devices_discover", { include_unknown_vendors: false });
        const by_key = new Map(found.map((device) => [device.usb.device_key, device]));
        expect(by_key.get("hub")).toMatchObject({ identification: "product", relation: "factory", hello: { role: "hub" } });
        expect(by_key.get("hub")?.usb.port_path).toBe("/dev/hub-b");
        expect(by_key.get("gauge")).toMatchObject({ identification: "product", compatibility: { compatible: true } });
        expect(by_key.get("silent")?.identification).toBe("silent");
        expect(by_key.get("old")).toMatchObject({ identification: "incompatible", compatibility: { device_major: 2 } });
        expect(by_key.get("ftdi")?.identification).toBe("not_probed");
        expect(devices.get("/dev/ftdi")).toBeUndefined();
    });

    it("lists every port of a device, and never probes a port with no USB vendor ID, even when other vendors are probed", async () => {
        const opened: string[] = [];
        const no_usb = (path: string): UsbDeviceGroup => ({
            device_key: `path:${path}`,
            vendor_id: null,
            product_id: null,
            serial_number: null,
            location_id: null,
            manufacturer: null,
            has_stable_key: false,
            ports: [{ path, open_path: path, vendor_id: null, product_id: null, serial_number: null, manufacturer: null, location_id: null, pnp_id: null, usb_interface_number: null }]
        });
        groups.push(no_usb("/dev/tty.Bluetooth-Incoming-Port"), no_usb("/dev/tty.BoseQC45"));
        attach("hub", [
            { path: "/dev/hub-a", device: { role: "hub", answer_as_slcan: true } },
            { path: "/dev/hub-b", device: { role: "hub" } }
        ]);
        const original = devices.get.bind(devices);
        devices.get = (path: string) => {
            opened.push(path);
            return original(path);
        };

        const found = await ok("devices_discover", { include_unknown_vendors: true });
        const by_key = new Map(found.map((device) => [device.usb.device_key, device]));
        expect(by_key.get("hub")?.usb.port_paths).toEqual(["/dev/hub-a", "/dev/hub-b"]);
        for (const path of ["/dev/tty.Bluetooth-Incoming-Port", "/dev/tty.BoseQC45"]) {
            expect(by_key.get(`path:${path}`)).toMatchObject({
                identification: "not_probed",
                hello: null,
                usb: { vendor_id: null, port_path: null, port_paths: [path] }
            });
        }
        expect(opened.some((path) => path.includes("Bluetooth") || path.includes("Bose"))).toBe(false);
        expect(opened.length).toBeGreaterThan(0);
    });
});

describe("provisioning through IPC", () => {
    it("runs the wizard: Gauge first, Hub last, addresses in both bundles, and no key reaches the renderer", async () => {
        const directory = await create_project();
        const [gauge] = attach("gauge", [{ path: "/dev/gauge", device: { role: "gauge" } }]);
        const [hub] = attach("hub", [{ path: "/dev/hub", device: { role: "hub", factory_mac: Uint8Array.of(2, 9, 9, 9, 9, 9) } }]);
        const answers: unknown[] = [];

        // Before the Gauge exists, the Hub has no roster to carry.
        expect(await error_code("device_provision", { device_handle: await handle_of("hub"), role: "hub", name: "hub" })).toBe(
            "RECORD_CONFLICT"
        );
        const provisioned_gauge = await ok("device_provision", {
            device_handle: await handle_of("gauge"),
            role: "gauge",
            name: "gauge-1"
        });
        answers.push(provisioned_gauge);
        // Added at 2; recording its MAC, which the Hub's roster will carry, moved it to 3 (D-086 (6)).
        expect(provisioned_gauge.revision).toBe(3);
        expect(provisioned_gauge.device).toMatchObject({ logical_address: 0x20, needs_provisioning: false, in_hub_roster: true });
        expect(ProvisioningBundle.decode(gauge?.active_bundle ?? new Uint8Array(0)).logical_address).toBe(0x20);
        // The Hub still needs its roster.
        expect(provisioned_gauge.project.devices.find((device) => device.role === "hub")).toBeUndefined();

        const provisioned_hub = await ok("device_provision", { device_handle: await handle_of("hub"), role: "hub", name: "hub" });
        answers.push(provisioned_hub);
        const hub_bundle = ProvisioningBundle.decode(hub?.active_bundle ?? new Uint8Array(0));
        expect(hub_bundle.logical_address).toBe(0);
        expect(hub_bundle.roster.map((entry) => entry.logical_address)).toEqual([0x20]);
        expect(provisioned_hub.project.devices.every((device) => !device.needs_provisioning)).toBe(true);

        const rediscovered = await ok("devices_discover", { include_unknown_vendors: false });
        answers.push(rediscovered, await ok("project_get", {}));
        expect(rediscovered.find((device) => device.usb.device_key === "hub")).toMatchObject({ relation: "this_project", record_name: "hub" });
        expect(events.some((event) => event.type === "provision_progress" && event.line.includes("confirmed"))).toBe(true);

        const visible = JSON.stringify([answers, events]);
        for (const form of await key_forms(directory)) {
            expect(visible).not.toContain(form);
        }
    });

    it("refuses a device of another kind without touching the project", async () => {
        await create_project();
        attach("hub", [{ path: "/dev/hub", device: { role: "hub" } }]);
        expect(
            await error_code("device_provision", { device_handle: await handle_of("hub"), role: "gauge", name: "gauge-1" })
        ).toBe("WRONG_DEVICE_KIND");
        const project = await ok("project_get", {});
        expect(project?.devices).toEqual([]);
        expect(project?.project_revision).toBe(1);
    });

    it("aborts a pending transaction its record does not name, without asking, and begins its own (D-088)", async () => {
        await create_project();
        const [gauge] = attach("gauge", [{ path: "/dev/gauge", device: { role: "gauge" } }]);
        if (gauge === undefined) {
            throw new Error("no device");
        }
        gauge.pending = { id: new Uint8Array(16).fill(0xee), sha256: new Uint8Array(32), size: 10, staged: new Uint8Array(0) };
        const handle = await handle_of("gauge");

        await ok("device_provision", { device_handle: handle, role: "gauge", name: "gauge-1" });
        expect(gauge.aborts.map((id) => Buffer.from(id).toString("hex"))).toEqual(["ee".repeat(16)]);
        expect(gauge.begins.map((begin) => begin.replace_pending)).toEqual([false]);
        expect(gauge.pending).toBeNull();
        expect(gauge.commits).toBe(1);
    });

    it("draws a new transaction ID after a refused commit (D-085)", async () => {
        const directory = await create_project();
        const refusal = { status: STATUS_CODE.INVALID_ARGUMENT, detail_code: 23, human_detail: "CHANNEL_INVALID" };
        const [gauge] = attach("gauge", [{ path: "/dev/gauge", device: { role: "gauge", refuse_next_commit: refusal } }]);
        const handle = await handle_of("gauge");

        const refused = await call("device_provision", { device_handle: handle, role: "gauge", name: "gauge-1" });
        expect(refused.ok).toBe(false);
        if (!refused.ok) {
            expect(refused.error.detail).toMatchObject({ kind: "device_refused", stage: "CommitProvision", human_detail: "CHANNEL_INVALID" });
        }
        const on_disk = JSON.parse(await readFile(join(directory, "project.json"), "utf8")) as {
            devices: { pending_transaction: unknown }[];
        };
        expect(on_disk.devices[0]?.pending_transaction).toBeNull();

        await ok("device_provision", { device_handle: handle, role: "gauge", name: "gauge-1" });
        const [first, second] = gauge?.begins ?? [];
        expect(first?.transaction_id).toBeDefined();
        expect(Buffer.from(second?.transaction_id ?? []).equals(Buffer.from(first?.transaction_id ?? []))).toBe(false);
    });
});

describe("live telemetry", () => {
    const provisioned_gauge = async (): Promise<{ device: SimulatedDevice; handle: string }> => {
        await create_project();
        const [device] = attach("gauge", [{ path: "/dev/gauge", device: { role: "gauge" } }]);
        const handle = await handle_of("gauge");
        await ok("device_provision", { device_handle: handle, role: "gauge", name: "gauge-1" });
        if (device === undefined) {
            throw new Error("no device");
        }
        return { device, handle };
    };

    const states = (): string[] =>
        events.flatMap((event) => (event.type === "live_state" ? [event.state] : []));

    it("forwards the latest event, counts what it coalesced, blanks a stale group, and reconnects", async () => {
        const { device, handle } = await provisioned_gauge();
        const { live_id } = await ok("live_start", { device_handle: handle, requested_hz: 10 });
        expect(states()).toEqual(["connecting", "live"]);
        expect(await error_code("device_provision", { device_handle: handle, role: "gauge", name: "gauge-1" })).toBe(
            "DEVICE_BUSY"
        );

        for (let sequence = 1; sequence <= 3; sequence += 1) {
            device.send_telemetry({
                monotonic_us: sequence * 1000,
                sequence,
                dropped_since_last: sequence === 3 ? 4 : 0,
                signals: [
                    { slot: 0, value: 3000, acquisition_group: 0, valid: true },
                    { slot: 1, value: 90, acquisition_group: 1, valid: true }
                ],
                ages: [
                    { acquisition_group: 0, age_ms: 20, stale: false },
                    { acquisition_group: 1, age_ms: 1800, stale: true }
                ]
            });
        }
        await wait_for(() => events.some((event) => event.type === "live_telemetry"), "telemetry");
        const telemetry = events.flatMap((event) => (event.type === "live_telemetry" ? [event.telemetry] : []));
        expect(telemetry).toHaveLength(1);
        expect(telemetry[0]).toMatchObject({ sequence: 3, dropped_since_last: 4, coalesced_in_console: 2 });
        const [fresh, stale] = telemetry[0]?.groups ?? [];
        expect(fresh?.signals[0]).toMatchObject({ valid: true, value: 3000 });
        // D-084 (2): a stale group shows no member's value, whatever the signal's own flag says.
        expect(stale?.stale).toBe(true);
        // The device's age, plus the time the event waited for the flush.
        expect(stale?.age_ms).toBeGreaterThanOrEqual(1800);
        expect(stale?.signals.every((signal) => signal.value === null && !signal.valid)).toBe(true);

        device.pull_cable();
        await wait_for(() => states().includes("reconnecting"), "reconnecting");
        await sleep(30);
        device.plug();
        await wait_for(() => states().filter((state) => state === "live").length === 2, "live again");

        // A subscription belongs to its connection: the reconnect sent a new SubscribeTelemetry,
        // and the device's events flow again only because of it.
        expect(device.subscriptions).toBe(2);
        expect(device.subscribed).toBe(true);
        device.send_telemetry({
            monotonic_us: 90_000,
            sequence: 10,
            dropped_since_last: 0,
            signals: [{ slot: 0, value: 3100, acquisition_group: 0, valid: true }],
            ages: [{ acquisition_group: 0, age_ms: 15, stale: false }]
        });
        await wait_for(
            () => events.some((event) => event.type === "live_telemetry" && event.telemetry.sequence === 10),
            "an event after the resubscribe"
        );

        await ok("live_stop", { live_id });
        expect(states().at(-1)).toBe("stopped");
        expect(device.subscribed).toBe(false);
    });

    it("refuses a subscribe answer and an event that name another dictionary than the project's (invariant 1)", async () => {
        const { device, handle } = await provisioned_gauge();
        const project_hash = (await ok("project_get", {}))?.dictionary.sha256_hex;

        device.subscribe_answer_sha256 = new Uint8Array(32).fill(0xee);
        const refused = await call("live_start", { device_handle: handle, requested_hz: 10 });
        expect(refused.ok ? "ok" : refused.error.code).toBe("NOT_IN_PROJECT");
        expect(refused.ok ? "" : refused.error.message).toContain("ee".repeat(32));

        device.subscribe_answer_sha256 = null;
        events = [];
        await ok("live_start", { device_handle: handle, requested_hz: 10 });
        const ages = [{ acquisition_group: 0, age_ms: 20, stale: false }];
        const signals = [{ slot: 0, value: 3000, acquisition_group: 0, valid: true }];
        device.send_telemetry({ monotonic_us: 1000, sequence: 1, dropped_since_last: 0, signals, ages });
        await wait_for(() => events.some((event) => event.type === "live_telemetry"), "telemetry");
        const shown = events.find((event) => event.type === "live_telemetry");
        // The window is shown the hash the event itself proved, not only the project's.
        expect(shown?.type === "live_telemetry" ? shown.telemetry.dictionary_sha256_hex : null).toBe(project_hash);

        device.send_telemetry({ monotonic_us: 2000, sequence: 2, dropped_since_last: 0, signals, ages }, new Uint8Array(32).fill(0xab));
        await wait_for(() => states().includes("failed"), "the view to fail");
        expect(events.filter((event) => event.type === "live_telemetry")).toHaveLength(1);
    });

    it("shows a unit whose configuration faulted at boot as needing provisioning again, and views nothing from it (D-087)", async () => {
        const { device, handle } = await provisioned_gauge();
        device.faulted = true;
        const found = (await ok("devices_discover", { include_unknown_vendors: false })).find((entry) => entry.usb.device_key === "gauge");
        expect(found).toMatchObject({ relation: "faulted", record_name: "gauge-1", hello: { provisioning_state: "faulted" } });
        expect(await error_code("live_start", { device_handle: found?.device_handle ?? handle, requested_hz: 10 })).toBe("NOT_IN_PROJECT");
        expect(device.subscriptions).toBe(0);

        // Provisioning it again within its project is how it recovers.
        await ok("device_provision", { device_handle: found?.device_handle ?? handle, role: "gauge", name: "gauge-1" });
        expect((await ok("devices_discover", { include_unknown_vendors: false })).find((entry) => entry.usb.device_key === "gauge")?.relation).toBe(
            "this_project"
        );
    });

    it("refuses a live view of a device the open project did not provision", async () => {
        await create_project();
        attach("gauge", [{ path: "/dev/gauge", device: { role: "gauge" } }]);
        expect(await error_code("live_start", { device_handle: await handle_of("gauge"), requested_hz: 10 })).toBe("NOT_IN_PROJECT");
    });
});
