// Step 7's commands through the main process's IPC handlers, against a scripted Hub.
//
// The path below the IPC boundary is the shipped one: request validation, `ConsoleService`, the
// shared `DeviceConnection`, `UsbClient`'s command builder and nonce tracking, and the framing.
// The Hub is `SimulatedHub`, which checks each `ExecuteCommand` in docs/17's order and keeps a
// boot nonce and a result cache, so a retry, a reboot and a conflict play as they would on a Hub.

import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";

import { afterEach, beforeEach, describe, expect, it } from "vitest";

import { ipc_channel_of } from "../ipc/console_ipc";
import type { ConsoleEvent, HubCommand, IpcMethod, IpcMethodResult, IpcRequest, IpcResponse } from "../ipc/console_ipc";
import { ProjectStore } from "../provisioning/project_store";
import { SimulatedDevice } from "../provisioning/simulated_device";
import type { DeviceLink } from "../provisioning/provision_session";
import { SecretStore } from "../secret_store/secret_store";
import type { EncryptionBackend } from "../secret_store/secret_store";
import type { UsbDeviceGroup } from "../serial/serial_types";
import { ConsoleService } from "./console_service";
import { provisioned_hub_roster, roster_fingerprint_of } from "./hub_roster";
import { register_console_ipc } from "./ipc_router";
import { SimulatedHub } from "./simulated_hub";

const DICTIONARY_PATH = resolve(__dirname, "../../../schema/generated/sigdict_canonical_v1.txt");

let scratch = "";
let events: ConsoleEvent[] = [];
let groups: UsbDeviceGroup[] = [];
let links = new Map<string, DeviceLink>();
let handlers = new Map<string, (event: unknown, request: unknown) => Promise<unknown>>();
let secret_store: SecretStore;
/** Request IDs to hand out before falling back to random ones. */
let forced_ids: number[] = [];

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

/** The error, or a failed test when the call succeeded. */
const refused = async <M extends IpcMethod>(method: M, request: IpcRequest<M> | unknown) => {
    const result = await call(method, request);
    if (result.ok) {
        throw new Error(`${method} succeeded and should not have`);
    }
    return result.error;
};

const group = (key: string, path: string): UsbDeviceGroup => ({
    device_key: key,
    vendor_id: "303a",
    product_id: "4001",
    serial_number: key,
    location_id: null,
    manufacturer: "Espressif",
    has_stable_key: true,
    ports: [{
        path,
        open_path: path,
        vendor_id: "303a",
        product_id: "4001",
        serial_number: key,
        manufacturer: "Espressif",
        location_id: null,
        pnp_id: null,
        usb_interface_number: null
    }]
});

const attach = <T extends DeviceLink>(key: string, link: T): T => {
    const path = `/dev/${key}`;
    groups.push(group(key, path));
    links.set(path, link);
    return link;
};

const handle_of = async (key: string): Promise<string> => {
    const found = (await ok("devices_discover", { include_unknown_vendors: false })).find((device) => device.usb.device_key === key);
    if (found === undefined) {
        throw new Error(`no device ${key}`);
    }
    return found.device_handle;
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

const same_bytes = (left: Uint8Array | undefined, right: Uint8Array | undefined): boolean =>
    left !== undefined && right !== undefined && Buffer.from(left).equals(Buffer.from(right));

beforeEach(async () => {
    scratch = await mkdtemp(join(tmpdir(), "obduck-hub-"));
    events = [];
    groups = [];
    links = new Map();
    handlers = new Map();
    forced_ids = [];
    secret_store = new SecretStore(join(scratch, "user-data", "project_secrets.json"), fake_backend);
    await secret_store.load();
    const service = new ConsoleService({
        secret_store,
        secret_store_available: () => true,
        list_usb_devices: () => Promise.resolve(groups),
        make_link: (open_path) => {
            const link = links.get(open_path);
            if (link === undefined) {
                throw new Error(`no simulated device at ${open_path}`);
            }
            return link;
        },
        load_dictionary: async () => Uint8Array.from(await readFile(DICTIONARY_PATH)),
        choose_directory: () => Promise.resolve(null),
        emit: (event) => {
            events.push(event);
        },
        session_options: {
            request_timeout_ms: 150,
            reconnect_attempts: 20,
            reconnect_delay_ms: 5,
            slcan_probe_ms: 5,
            random_request_id: () => forced_ids.shift() ?? globalThis.crypto.getRandomValues(new Uint32Array(1))[0] ?? 1
        },
        command_attempts: 3,
        probe_options: { request_timeout_ms: 100, reconnect_attempts: 1, reconnect_delay_ms: 1, slcan_probe_ms: 5 },
        live_flush_interval_ms: 20,
        live_reconnect_delay_ms: 10
    });
    register_console_ipc({ handle: (channel, listener) => { handlers.set(channel, listener); } }, service);
});

afterEach(async () => {
    await call("project_close", {});
    await rm(scratch, { recursive: true, force: true });
});

/** A project with one provisioned Gauge and its provisioned Hub; returns the Hub and its handle. */
const provisioned_fleet = async (): Promise<{ hub: SimulatedHub; handle: string; console_id_hex: string; directory: string }> => {
    const directory = join(scratch, "sti");
    const project = await ok("project_create", { directory, name: "STI", espnow_channel: 6 });
    await ok("project_add_gauge", { name: "gauge-1" });
    attach("gauge", new SimulatedDevice({ role: "gauge" }));
    const hub = attach("hub", new SimulatedHub({ factory_mac: Uint8Array.of(2, 9, 9, 9, 9, 9) }));
    await ok("device_provision", { device_handle: await handle_of("gauge"), role: "gauge", name: "gauge-1", replace_pending: false });
    await ok("device_provision", { device_handle: await handle_of("hub"), role: "hub", name: "hub", replace_pending: false });
    return { hub, handle: await handle_of("hub"), console_id_hex: project.console_id_hex, directory };
};

const STOP: HubCommand = { kind: "set_streaming", enabled: false };
const START: HubCommand = { kind: "set_streaming", enabled: true };
const ZERO_NONCE = new Uint8Array(16);

describe("the bootstrap and a mutation", () => {
    it("reads the status with the zero nonce, from the project's Console ID, and learns the Hub's boot", async () => {
        const { hub, handle, console_id_hex } = await provisioned_fleet();
        const status = await ok("hub_get_status", { device_handle: handle });

        expect(hub.received).toHaveLength(1);
        const [sent] = hub.received;
        expect(sent?.command).toBe("get_status");
        expect(same_bytes(sent?.boot_nonce, ZERO_NONCE)).toBe(true);
        expect(Buffer.from(sent?.sender_id ?? []).toString("hex")).toBe(console_id_hex);
        expect(sent?.payload_request_id).toBe(sent?.request_id);
        expect(status).toMatchObject({
            project_matches: true,
            // Created at 1, gauge-1 added at 2, its MAC recorded at 3 (D-086 (6)).
            project_revision: 3,
            console_project_revision: 3,
            streaming: true,
            logging: false,
            can_mode: "listen_only",
            boot_nonce_known: true,
            boot_tag: Buffer.from(hub.boot_nonce.subarray(0, 4)).toString("hex"),
            dictionary_matches: true,
            telemetry_plan: { plan_id: 1, name: "powertrain" }
        });
    });

    it("bootstraps before the first mutation, then sends the learned nonce under a fresh request ID", async () => {
        const { hub, handle } = await provisioned_fleet();
        const stopped = await ok("hub_execute_command", { device_handle: handle, command: STOP });

        const [bootstrap, mutation, reread] = hub.received;
        expect(bootstrap?.command).toBe("get_status");
        expect(same_bytes(bootstrap?.boot_nonce, ZERO_NONCE)).toBe(true);
        expect(mutation?.command).toBe("set_streaming");
        expect(same_bytes(mutation?.boot_nonce, hub.boot_nonce)).toBe(true);
        expect(mutation?.project_revision).toBe(3);
        expect(mutation?.payload_request_id).toBe(mutation?.request_id);
        expect(mutation?.request_id).not.toBe(bootstrap?.request_id);
        // The status after the change, so the window shows what the Hub now holds.
        expect(reread?.command).toBe("get_status");
        expect(stopped).toMatchObject({ command: "set_streaming", attempts: 1, state_revision: 1, request_id: mutation?.request_id });
        expect(stopped.hub_status).toMatchObject({ streaming: false, state_revision: 1 });
        expect(hub.streaming).toBe(false);

        // The nonce is held now: the next mutation needs no bootstrap, and has its own ID.
        hub.received = [];
        await ok("hub_execute_command", { device_handle: handle, command: START });
        expect(hub.received.map((sent) => sent.command)).toEqual(["set_streaming", "get_status"]);
        expect(hub.received[0]?.request_id).not.toBe(mutation?.request_id);
        expect(hub.streaming).toBe(true);
    });
});

describe("retries carry the same request ID and the same bytes", () => {
    it("resends after a dropped answer and is given the recorded result; the command ran once", async () => {
        const { hub, handle } = await provisioned_fleet();
        await ok("hub_get_status", { device_handle: handle });
        hub.received = [];
        hub.drop_answers = 1;

        const stopped = await ok("hub_execute_command", { device_handle: handle, command: STOP });
        const [first, retry] = hub.received;
        expect(first?.command).toBe("set_streaming");
        expect(retry?.request_id).toBe(first?.request_id);
        expect(same_bytes(retry?.record, first?.record)).toBe(true);
        expect(stopped).toMatchObject({ attempts: 2, state_revision: 1, request_id: first?.request_id });
        expect(hub.executed.filter((command) => command === "set_streaming")).toHaveLength(1);
    });

    it("reconnects after the cable comes out mid-command and resends the interrupted bytes", async () => {
        const { hub, handle } = await provisioned_fleet();
        await ok("hub_get_status", { device_handle: handle });
        hub.received = [];
        hub.pull_cable_on_next = true;
        hub.on_pulled = () => {
            setTimeout(() => {
                hub.plug();
            }, 30);
        };

        const stopped = await ok("hub_execute_command", { device_handle: handle, command: STOP });
        const [first, retry] = hub.received;
        expect(retry?.request_id).toBe(first?.request_id);
        expect(same_bytes(retry?.record, first?.record)).toBe(true);
        expect(stopped.attempts).toBe(2);
        expect(hub.executed.filter((command) => command === "set_streaming")).toHaveLength(1);
        expect(hub.streaming).toBe(false);
    });

    it("says COMMAND_UNANSWERED after every attempt went unanswered, each the same bytes", async () => {
        const { hub, handle } = await provisioned_fleet();
        await ok("hub_get_status", { device_handle: handle });
        hub.received = [];
        hub.drop_answers = 3;

        const error = await refused("hub_execute_command", { device_handle: handle, command: STOP });
        expect(error.code).toBe("COMMAND_UNANSWERED");
        expect(error.message).toContain("3 attempt(s)");
        expect(hub.received).toHaveLength(3);
        expect(hub.received.every((sent) => same_bytes(sent.record, hub.received[0]?.record))).toBe(true);
    });
});

describe("closing the project mid-command", () => {
    it("neither reopens the port nor resends the command, and says it may or may not have run", async () => {
        const { hub, handle } = await provisioned_fleet();
        await ok("hub_get_status", { device_handle: handle });
        hub.received = [];
        hub.drop_answers = 3;

        const pending = call("hub_execute_command", { device_handle: handle, command: STOP });
        await wait_for(() => hub.received.length === 1, "the command to reach the Hub");
        await ok("project_close", {});
        const result = await pending;
        expect(result.ok ? "ok" : result.error.code).toBe("COMMAND_UNANSWERED");
        // Well past two request timeouts: nothing reopened the port to send it again.
        await sleep(400);
        expect(hub.received).toHaveLength(1);
    });
});

describe("refusals become errors in words", () => {
    it("refuses a command from before a Hub reboot, reads the status again, and sends anew under a new ID", async () => {
        const { hub, handle } = await provisioned_fleet();
        await ok("hub_get_status", { device_handle: handle });
        const old_nonce = Uint8Array.from(hub.boot_nonce);
        hub.reboot();
        hub.received = [];

        const error = await refused("hub_execute_command", { device_handle: handle, command: STOP });
        expect(error.code).toBe("HUB_STATE_CHANGED");
        expect(error.message).toContain("restarted");
        expect(error.detail).toMatchObject({ kind: "hub_command", status_name: "WRONG_STATE", detail_name: "NONE", changed: "boot" });
        const fresh = error.detail?.kind === "hub_command" ? error.detail.hub_status : null;
        expect(fresh).toMatchObject({ boot_nonce_known: true, boot_tag: Buffer.from(hub.boot_nonce.subarray(0, 4)).toString("hex") });
        const [stale, reread] = hub.received;
        expect(same_bytes(stale?.boot_nonce, old_nonce)).toBe(true);
        expect(reread?.command).toBe("get_status");
        expect(same_bytes(reread?.boot_nonce, ZERO_NONCE)).toBe(true);
        // Nothing was applied.
        expect(hub.streaming).toBe(true);
        expect(hub.executed.filter((command) => command === "set_streaming")).toHaveLength(0);

        hub.received = [];
        await ok("hub_execute_command", { device_handle: handle, command: STOP });
        const [again] = hub.received;
        expect(again?.command).toBe("set_streaming");
        expect(again?.request_id).not.toBe(stale?.request_id);
        expect(same_bytes(again?.boot_nonce, hub.boot_nonce)).toBe(true);
        expect(hub.streaming).toBe(false);
    });

    it("says the Hub holds another revision when the project moved on without it", async () => {
        const { hub, handle } = await provisioned_fleet();
        await ok("project_add_gauge", { name: "gauge-2" });
        const error = await refused("hub_execute_command", { device_handle: handle, command: STOP });
        expect(error.code).toBe("HUB_STATE_CHANGED");
        expect(error.detail).toMatchObject({ changed: "revision" });
        expect(error.message).toContain("Provision the Hub");
        expect(hub.streaming).toBe(true);
    });

    it("surfaces REQUEST_ID_CONFLICT and never takes it for success", async () => {
        const { hub, handle } = await provisioned_fleet();
        // Every draw is the same ID, as a collision would make it: the stop is recorded under it.
        forced_ids = Array.from({ length: 6 }, () => 0x77);
        await ok("hub_execute_command", { device_handle: handle, command: STOP });
        expect(hub.streaming).toBe(false);

        const error = await refused("hub_execute_command", { device_handle: handle, command: START });
        expect(error.code).toBe("REQUEST_ID_CONFLICT");
        expect(error.detail).toMatchObject({ kind: "hub_command", request_id: 0x77, status_name: "REQUEST_ID_CONFLICT" });
        expect(error.message).toContain("did not run SetStreaming");
        expect(hub.streaming).toBe(false);
        expect(hub.executed.filter((command) => command === "set_streaming")).toHaveLength(1);
    });

    it("shows the log commands' WRONG_STATE as needing storage, and keeps the nonce it holds", async () => {
        const { hub, handle } = await provisioned_fleet();
        await ok("hub_get_status", { device_handle: handle });
        const commands: HubCommand[] = [
            { kind: "start_log", plan_id: 1, label: "pull 1" },
            { kind: "stop_log" },
            { kind: "add_log_marker", marker: "run_start" },
            { kind: "get_log_status" }
        ];
        for (const command of commands) {
            const error = await refused("hub_execute_command", { device_handle: handle, command });
            expect(error.code, command.kind).toBe("NEEDS_STORAGE");
            expect(error.message, command.kind).toContain("no log storage");
            expect(error.detail, command.kind).toMatchObject({ status_name: "WRONG_STATE", detail_name: "NOT_IMPLEMENTED_IN_THIS_BUILD" });
        }
        // No log refusal made the Console forget the nonce: no GetStatus went out between them.
        expect(hub.received.map((sent) => sent.command)).toEqual(["get_status", "start_log", "stop_log", "add_log_marker", "get_log_status"]);
    });

    it("selects the one plan, refuses another NOT_FOUND, and refuses a non-Hub and a malformed command", async () => {
        const { handle } = await provisioned_fleet();
        expect((await ok("hub_execute_command", { device_handle: handle, command: { kind: "select_telemetry_plan", plan_id: 1 } })).state_revision)
            .toBe(0);
        const missing = await refused("hub_execute_command", { device_handle: handle, command: { kind: "select_telemetry_plan", plan_id: 9 } });
        expect(missing.code).toBe("DEVICE_REFUSED");
        expect(missing.message).toContain("no telemetry plan 9");

        expect((await refused("hub_get_status", { device_handle: await handle_of("gauge") })).code).toBe("WRONG_DEVICE_KIND");
        expect((await refused("hub_execute_command", { device_handle: handle, command: { kind: "toggle_streaming" } })).code).toBe("INVALID_REQUEST");
        expect((await refused("hub_execute_command", { device_handle: handle, command: { kind: "start_log", plan_id: 1, label: "x".repeat(33) } })).code)
            .toBe("INVALID_REQUEST");
        expect((await refused("hub_execute_command", { device_handle: handle, command: { kind: "add_log_marker", marker: "unspecified" } })).code)
            .toBe("INVALID_REQUEST");
    });
});

describe("a command and a live view on the same Hub", () => {
    it("share one connection: the command neither waits nor breaks the subscription, and provisioning is refused", async () => {
        const { hub, handle } = await provisioned_fleet();
        const { live_id } = await ok("live_start", { device_handle: handle, requested_hz: 10 });
        const stopped = await ok("hub_execute_command", { device_handle: handle, command: STOP });
        expect(stopped.hub_status?.streaming).toBe(false);
        expect(hub.device.subscribed).toBe(true);
        expect(events.flatMap((event) => (event.type === "live_state" ? [event.state] : []))).toEqual(["connecting", "live"]);
        expect((await refused("device_provision", { device_handle: handle, role: "hub", name: "hub", replace_pending: false })).code)
            .toBe("DEVICE_BUSY");

        hub.device.send_telemetry({
            monotonic_us: 1000,
            sequence: 1,
            dropped_since_last: 0,
            signals: [{ slot: 0, value: 3000, acquisition_group: 0, valid: true }],
            ages: [{ acquisition_group: 0, age_ms: 20, stale: false }]
        });
        await wait_for(() => events.some((event) => event.type === "live_telemetry"), "telemetry");
        await ok("live_stop", { live_id });
        expect(hub.device.subscribed).toBe(false);
    });
});

describe("which Gauges the Hub's provisioned roster admits", () => {
    it("keeps a Gauge the Hub lists admitted while the Hub needs provisioning for another", async () => {
        const { directory } = await provisioned_fleet();
        const admitted = async (): Promise<Record<string, boolean>> => Object.fromEntries(
            ((await ok("project_get", {}))?.devices ?? []).filter((device) => device.role === "gauge")
                .map((device) => [device.name, device.in_provisioned_hub_roster]));
        expect(await admitted()).toEqual({ "gauge-1": true });

        await ok("project_add_gauge", { name: "gauge-2" });
        attach("gauge-2", new SimulatedDevice({ role: "gauge", factory_mac: Uint8Array.of(2, 7, 7, 7, 7, 7) }));
        await ok("device_provision", { device_handle: await handle_of("gauge-2"), role: "gauge", name: "gauge-2", replace_pending: false });
        // gauge-2 waits for the vehicle unit; gauge-1 is still admitted by the Hub's configuration.
        expect(await admitted()).toEqual({ "gauge-1": true, "gauge-2": false });

        await ok("device_provision", { device_handle: await handle_of("hub"), role: "hub", name: "hub", replace_pending: false });
        expect(await admitted()).toEqual({ "gauge-1": true, "gauge-2": true });

        // A removal rotates the broadcast key: the Hub's configuration admits nobody as it is now.
        await ok("project_remove_device", { name: "gauge-2" });
        expect(await admitted()).toEqual({ "gauge-1": false });

        const store = await ProjectStore.open(directory, { os_protected: secret_store, allow_headless_file: false });
        expect(roster_fingerprint_of(store.hub_roster())).toBe(store.roster_fingerprint());
    });

    it("tells a Gauge whose MAC arrived after the Hub's provisioning, at the same revision, from one the Hub lists", async () => {
        const store = await ProjectStore.create(join(scratch, "bench"), { espnow_channel: 6, name: "b", secret_store: "headless-file" },
            { os_protected: null, allow_headless_file: true });
        const left = store.add_gauge("left");
        const right = store.add_gauge("right");
        left.factory_mac_hex = "021111111111";
        store.record_provisioned(left, store.revision);
        store.record_provisioned(store.hub_record(), store.revision, store.roster_fingerprint());
        right.factory_mac_hex = "022222222222";
        store.record_provisioned(right, store.revision);
        expect(Array.from(provisioned_hub_roster(store))).toEqual([left.device_id_hex]);
    });
});
