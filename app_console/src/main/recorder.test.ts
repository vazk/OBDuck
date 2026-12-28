// Step 8's recordings (D-095) through the main process's IPC handlers, against `SimulatedDevice`s
// behind the real session, live view and files: a recording holds every event its live view
// received, the ones the window coalesced included, and it ends with the live view, the project,
// the Console or a storage error, saying which.

import { createHash } from "node:crypto";
import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";

import { afterEach, beforeEach, describe, expect, it } from "vitest";

import { ipc_channel_of } from "../ipc/console_ipc";
import type { ConsoleEvent, IpcMethod, IpcMethodResult, IpcRequest, IpcResponse, RecordingStatus } from "../ipc/console_ipc";
import { RecordReader } from "../protocol/framing";
import type { TelemetryEvent } from "../protocol/messages";
import { MESSAGE_TYPE } from "../protocol/usb_constants";
import { SimulatedDevice } from "../provisioning/simulated_device";
import { read_dictionary_labels } from "../provisioning/telemetry_view";
import { open_recording_file, recording_path_of } from "../recording/recording_files";
import { read_recording_text } from "../recording/recording_format";
import type { EventRecord } from "../recording/recording_format";
import { system_recording_clock } from "../recording/recording_writer";
import { SecretStore } from "../secret_store/secret_store";
import type { EncryptionBackend } from "../secret_store/secret_store";
import type { UsbDeviceGroup } from "../serial/serial_types";
import { ConsoleService } from "./console_service";
import { register_console_ipc } from "./ipc_router";
import { Recording } from "./recorder";

const DICTIONARY_PATH = resolve(__dirname, "../../../schema/generated/sigdict_canonical_v1.txt");

let scratch = "";
let events: ConsoleEvent[] = [];
let groups: UsbDeviceGroup[] = [];
let devices = new Map<string, SimulatedDevice>();
let handlers = new Map<string, (event: unknown, request: unknown) => Promise<unknown>>();
let service: ConsoleService;
/** Writes a recording file takes before the next one fails, or null for a disk that works. */
let writes_before_failure: number | null = null;
/** Runs before each write the Console makes to a port, with the unit then behind it. */
let before_write: ((device: SimulatedDevice, bytes: Uint8Array) => void) | null = null;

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

const error_code = async <M extends IpcMethod>(method: M, request: unknown): Promise<string> => {
    const result = await call(method, request);
    return result.ok ? "ok" : result.error.code;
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

const attach = (key: string, role: "hub" | "gauge" | "bridge", mac: number): SimulatedDevice => {
    const path = `/dev/${key}`;
    groups.push({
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
    const device = new SimulatedDevice({ role, factory_mac: Uint8Array.of(0x02, 0x11, 0x22, 0x33, 0x44, mac) });
    devices.set(path, device);
    return device;
};

const handle_of = async (key: string): Promise<string> => {
    const found = (await ok("devices_discover", { include_unknown_vendors: false })).find((device) => device.usb.device_key === key);
    if (found === undefined) {
        throw new Error(`no device ${key}`);
    }
    return found.device_handle;
};

beforeEach(async () => {
    scratch = await mkdtemp(join(tmpdir(), "obduck-recorder-"));
    events = [];
    groups = [];
    devices = new Map();
    handlers = new Map();
    writes_before_failure = null;
    before_write = null;
    const secret_store = new SecretStore(join(scratch, "user-data", "project_secrets.json"), fake_backend);
    await secret_store.load();
    service = new ConsoleService({
        secret_store,
        secret_store_available: () => true,
        list_usb_devices: () => Promise.resolve(groups),
        // The unit behind a port is looked up on each call, so a test can put another unit on
        // the same port while the Console holds it.
        make_link: (open_path) => {
            const device = (): SimulatedDevice => {
                const found = devices.get(open_path);
                if (found === undefined) {
                    throw new Error(`no simulated device at ${open_path}`);
                }
                return found;
            };
            device();
            return {
                set_handlers: (link_handlers) => {
                    device().set_handlers(link_handlers);
                },
                open: () => device().open(),
                write: (bytes) => {
                    before_write?.(device(), bytes);
                    return device().write(bytes);
                },
                close: () => device().close()
            };
        },
        load_dictionary: async () => Uint8Array.from(await readFile(DICTIONARY_PATH)),
        choose_directory: () => Promise.resolve(null),
        emit: (event) => {
            events.push(event);
        },
        session_options: { request_timeout_ms: 300, reconnect_attempts: 3, reconnect_delay_ms: 5, slcan_probe_ms: 5 },
        command_attempts: 3,
        probe_options: { request_timeout_ms: 100, reconnect_attempts: 1, reconnect_delay_ms: 1, slcan_probe_ms: 5 },
        live_flush_interval_ms: 20,
        live_reconnect_delay_ms: 10,
        recording: {
            console_version: "test-console",
            progress_interval_ms: 50,
            open_file: async (path) => {
                const file = await open_recording_file(path);
                let writes = 0;
                return {
                    write: async (text) => {
                        if (writes_before_failure !== null && writes >= writes_before_failure) {
                            throw new Error("EIO: i/o error, write");
                        }
                        writes += 1;
                        await file.write(text);
                    },
                    sync: () => file.sync(),
                    close: () => file.close()
                };
            }
        }
    });
    register_console_ipc({ handle: (channel, listener) => { handlers.set(channel, listener); } }, service);
});

afterEach(async () => {
    await call("project_close", {});
    await rm(scratch, { recursive: true, force: true });
});

/** A project with a provisioned Bridge, and a live view of it. */
const live_bridge = async (): Promise<{ device: SimulatedDevice; handle: string; live_id: string; directory: string }> => {
    const directory = join(scratch, "sti");
    await ok("project_create", { directory, name: "2014 Subaru WRX STI", espnow_channel: 6 });
    await ok("project_add_bridge", { name: "bridge-1" });
    const device = attach("bridge", "bridge", 0x55);
    const handle = await handle_of("bridge");
    await ok("device_provision", { device_handle: handle, role: "bridge", name: "bridge-1" });
    const { live_id } = await ok("live_start", { device_handle: handle, requested_hz: 20 });
    return { device, handle, live_id, directory };
};

const telemetry = (sequence: number, overrides: Partial<Omit<TelemetryEvent, "dictionary_sha256">> = {}): Omit<TelemetryEvent, "dictionary_sha256"> => ({
    monotonic_us: sequence * 50_000,
    sequence,
    dropped_since_last: 0,
    signals: [
        { slot: 0, value: 3000 + sequence, acquisition_group: 0, valid: true },
        { slot: 1, value: 90, acquisition_group: 1, valid: true }
    ],
    ages: [
        { acquisition_group: 0, age_ms: 20, stale: false },
        { acquisition_group: 1, age_ms: 40, stale: false }
    ],
    ...overrides
});

const recording_states = (): RecordingStatus[] =>
    events.flatMap((event) => (event.type === "recording_state" ? [event.recording] : []));

const live_states = (): string[] => events.flatMap((event) => (event.type === "live_state" ? [event.state] : []));

const read_recording = async (directory: string, recording_id: string): Promise<ReturnType<typeof read_recording_text>> =>
    read_recording_text(await readFile(recording_path_of(directory, recording_id), "utf8"));

describe("a recording of a live view", () => {
    it("holds every event the live view received, the ones the window coalesced included", async () => {
        const { device, live_id, directory } = await live_bridge();
        const project = await ok("project_get", {});
        const started = await ok("recording_start", { live_id });
        expect(started).toMatchObject({ state: "recording", live_id, events: 0, source: { role: "bridge", record_name: "bridge-1" } });
        expect(started.file_name).toBe(`${started.recording_id}.obrec`);

        // Five events at once: the window is shown one, and the recording holds all five.
        device.send_telemetry(telemetry(1));
        device.send_telemetry(telemetry(2, { dropped_since_last: 3 }));
        device.send_telemetry(telemetry(3, {
            signals: [{ slot: 0, value: 0, acquisition_group: 0, valid: false }, { slot: 1, value: 91, acquisition_group: 1, valid: true }],
            ages: [{ acquisition_group: 0, age_ms: 0xffff, stale: true }, { acquisition_group: 1, age_ms: 1800, stale: true }]
        }));
        device.send_telemetry(telemetry(4));
        device.send_telemetry(telemetry(5));
        await wait_for(() => events.some((event) => event.type === "live_telemetry"), "the window's event");
        const shown = events.flatMap((event) => (event.type === "live_telemetry" ? [event.telemetry] : []));
        expect(shown).toHaveLength(1);
        expect(shown[0]?.coalesced_in_console).toBe(4);

        const marked = await ok("recording_mark", { recording_id: started.recording_id, label: "launch, 2nd gear" });
        expect(marked.markers).toBe(1);
        await wait_for(() => recording_states().length >= 3, "a progress tick");
        const stopped = await ok("recording_stop", { recording_id: started.recording_id });
        expect(stopped).toMatchObject({ state: "stopped", stop_reason: "operator", events: 5, device_dropped: 3, console_dropped: 0, markers: 1 });
        expect(recording_states().at(-1)).toEqual(stopped);
        // The live view goes on without it.
        expect(live_states().at(-1)).toBe("live");

        const recording = await read_recording(directory, started.recording_id);
        const dictionary = await readFile(DICTIONARY_PATH);
        expect(recording.header).toMatchObject({
            recording_id: started.recording_id,
            project: { project_id_hex: project?.project_id_hex, name: "2014 Subaru WRX STI", revision: project?.project_revision },
            hub_device_id_hex: project?.hub_device_id_hex,
            console_id_hex: project?.console_id_hex,
            console_version: "test-console",
            source: { role: "bridge", record_name: "bridge-1", hardware: "sim-hw" },
            requested_hz: 20,
            granted_hz: 20,
            dictionary: { name: "obduck_mvp", sha256_hex: createHash("sha256").update(dictionary).digest("hex") }
        });
        expect(recording.header.dictionary.text).toBe(dictionary.toString("latin1"));
        expect(recording.header.source.firmware).not.toBe("");
        expect(recording.header.started.wall_utc).toBe(started.started_wall_utc);

        const recorded = recording.records.filter((record): record is EventRecord => record.type === "event");
        expect(recorded.map((record) => record.sequence)).toEqual([1, 2, 3, 4, 5]);
        expect(recorded[1]?.dropped_since_last).toBe(3);
        expect(recorded[0]?.signals[0]).toEqual({ slot: 0, name: "engine_rpm", group: 0, value: 3001, valid: true });
        // As the device reported them: not valid is no value, a never-heard group has no age.
        expect(recorded[2]?.signals[0]).toEqual({ slot: 0, name: "engine_rpm", group: 0, value: null, valid: false });
        expect(recorded[2]?.groups).toEqual([
            { group: 0, name: "passive_engine", age_ms: null, stale: true },
            { group: 1, name: "passive_vehicle", age_ms: 1800, stale: true }
        ]);
        expect(recorded.every((record) => record.console_dropped_since_last === 0)).toBe(true);
        expect(recording.records.find((record) => record.type === "marker")).toMatchObject({ label: "launch, 2nd gear" });
        expect(recording.records.at(-1)).toMatchObject({ type: "end", reason: "operator", events: 5, device_dropped: 3, markers: 1 });
        expect(recording.ended).toBe(true);

        const listed = await ok("recording_list", {});
        expect(listed.active).toBeNull();
        expect(listed.recordings).toHaveLength(1);
        expect(listed.recordings[0]).toMatchObject({
            recording_id: started.recording_id,
            recording_now: false,
            problem: null,
            source: { role: "bridge", record_name: "bridge-1" },
            granted_hz: 20,
            end: { reason: "operator", events: 5, markers: 1 }
        });

        const exported = await ok("recording_export", { recording_id: started.recording_id });
        expect(exported).toMatchObject({ rows: 7, torn_tail: false, ended: true });
        const csv = (await readFile(exported.csv_path, "utf8")).split("\r\n");
        const rpm = csv[0]?.split(",").indexOf("engine_rpm") ?? -1;
        expect(csv[1]?.split(",")[rpm]).toBe("3001");
        // Event 3's engine group was stale and its signal not valid: an empty cell.
        expect(csv[3]?.split(",")[rpm]).toBe("");

        // The designer's reference run reads named signals as a series, one sample per event.
        const series = await ok("recording_series", { recording_id: started.recording_id, signal_names: ["engine_rpm", "no_such_signal"] });
        expect(series.samples).toHaveLength(5);
        expect(series.samples[0]?.values).toEqual([3001, null]);
        expect(series.samples[2]?.values).toEqual([null, null]);
        expect(series.samples.map((sample) => sample.t_ms)).toEqual(recorded.map((record) => record.console_ms));
        expect(series).toMatchObject({ missing_signals: ["no_such_signal"], truncated: false, dictionary_sha256_hex: recording.header.dictionary.sha256_hex });
    });

    it("writes a lost link as a gap, and ends when its live view stops or fails", async () => {
        const { device, handle, live_id, directory } = await live_bridge();
        const first = await ok("recording_start", { live_id });
        device.send_telemetry(telemetry(1));
        await wait_for(() => recording_states().some((status) => status.events === 1), "the first event recorded");
        device.pull_cable();
        await wait_for(() => live_states().includes("reconnecting"), "reconnecting");
        await sleep(30);
        device.plug();
        await wait_for(() => live_states().filter((state) => state === "live").length === 2, "live again");
        device.send_telemetry(telemetry(2));
        await wait_for(() => recording_states().some((status) => status.events === 2), "the second event recorded");
        await ok("live_stop", { live_id });
        expect(recording_states().at(-1)).toMatchObject({ recording_id: first.recording_id, state: "stopped", stop_reason: "live_view_ended" });
        const recording = await read_recording(directory, first.recording_id);
        expect(recording.records.map((record) => record.type === "link" ? `link ${record.state}` : record.type)).toEqual([
            "event", "link reconnecting", "link live", "event", "end"
        ]);
        expect(recording.records.at(-1)).toMatchObject({ reason: "live_view_ended", message: null });

        // A live view that fails ends its recording with the reason in words.
        const second_view = await ok("live_start", { device_handle: handle, requested_hz: 20 });
        const second = await ok("recording_start", { live_id: second_view.live_id });
        device.send_telemetry(telemetry(7), new Uint8Array(32).fill(0xab));
        await wait_for(() => recording_states().some((status) => status.recording_id === second.recording_id && status.state === "stopped"), "the recording to end");
        const ended = recording_states().filter((status) => status.recording_id === second.recording_id).at(-1);
        expect(ended).toMatchObject({ stop_reason: "live_view_ended", events: 0 });
        expect(ended?.message).toContain("ab".repeat(32));
        const failed = await read_recording(directory, second.recording_id);
        // Nothing under the other dictionary was written.
        expect(failed.records.map((record) => record.type)).toEqual(["end"]);
    });

    it("stops when another unit of the project answers on its live view's port", async () => {
        const { device, live_id, directory } = await live_bridge();
        await ok("project_add_bridge", { name: "bridge-2" });
        const other = attach("bridge-2", "bridge", 0x56);
        await ok("device_provision", { device_handle: await handle_of("bridge-2"), role: "bridge", name: "bridge-2" });
        const started = await ok("recording_start", { live_id });
        device.send_telemetry(telemetry(1));
        await wait_for(() => recording_states().some((status) => status.events === 1), "the first event recorded");

        // The cable comes out, and bridge-2 is the one plugged into that port.
        device.pull_cable();
        await wait_for(() => live_states().includes("reconnecting"), "reconnecting");
        devices.set("/dev/bridge", other);
        await wait_for(() => recording_states().some((status) => status.state === "stopped"), "the recording to stop");
        const stopped = recording_states().at(-1);
        expect(stopped).toMatchObject({ recording_id: started.recording_id, stop_reason: "source_changed", events: 1 });
        expect(stopped?.message).toContain(Buffer.from(other.device_id).toString("hex"));
        // Nothing bridge-2 sends is written under bridge-1's header.
        other.send_telemetry(telemetry(2));
        await sleep(20);
        const recording = await read_recording(directory, started.recording_id);
        expect(recording.records.map((record) => record.type === "link" ? `link ${record.state}` : record.type)).toEqual([
            "event", "link reconnecting", "end"
        ]);
        expect(recording.records.at(-1)).toMatchObject({ type: "end", reason: "source_changed", events: 1 });
    });

    it("never writes an event from another unit that arrives before the reconnect is live", async () => {
        const { device, live_id, directory } = await live_bridge();
        await ok("project_add_bridge", { name: "bridge-2" });
        const other = attach("bridge-2", "bridge", 0x56);
        await ok("device_provision", { device_handle: await handle_of("bridge-2"), role: "bridge", name: "bridge-2" });
        const started = await ok("recording_start", { live_id });
        device.send_telemetry(telemetry(1));
        await wait_for(() => recording_states().some((status) => status.events === 1), "the first event recorded");

        // bridge-2, on the same port after the cable comes out, sends an event the moment the
        // reconnect asks it to subscribe, before its answer: the live view takes the event, and
        // its `live` state, which stops the recording, has not come yet. Only the tap's own
        // source check keeps it out of bridge-1's recording.
        let sent_early = 0;
        const outbound = new RecordReader();
        before_write = (unit, bytes) => {
            for (const outcome of outbound.push_chunk(bytes)) {
                if (unit === other && outcome.status === "record" &&
                    outcome.validation.header?.message_type === MESSAGE_TYPE.SUBSCRIBE_TELEMETRY) {
                    other.subscribed = true;
                    other.send_telemetry(telemetry(2));
                    sent_early += 1;
                }
            }
        };
        device.pull_cable();
        await wait_for(() => live_states().includes("reconnecting"), "reconnecting");
        devices.set("/dev/bridge", other);
        await wait_for(() => recording_states().some((status) => status.state === "stopped"), "the recording to stop");
        expect(sent_early).toBeGreaterThanOrEqual(1);
        const stopped = recording_states().at(-1);
        expect(stopped).toMatchObject({ recording_id: started.recording_id, stop_reason: "source_changed", events: 1 });
        expect(stopped?.message).toContain(Buffer.from(other.device_id).toString("hex"));
        await sleep(20);
        const recording = await read_recording(directory, started.recording_id);
        expect(recording.records.map((record) => record.type === "link" ? `link ${record.state}` : record.type)).toEqual([
            "event", "link reconnecting", "end"
        ]);
        expect(recording.records.at(-1)).toMatchObject({ type: "end", reason: "source_changed", events: 1 });
    });

    it("ends when the project closes, and when the Console quits", async () => {
        const { live_id, directory } = await live_bridge();
        const first = await ok("recording_start", { live_id });
        await ok("project_close", {});
        expect(recording_states().at(-1)).toMatchObject({ recording_id: first.recording_id, state: "stopped", stop_reason: "project_closed" });
        expect((await read_recording(directory, first.recording_id)).records.at(-1)).toMatchObject({ type: "end", reason: "project_closed" });
        expect(await error_code("recording_list", {})).toBe("NO_PROJECT_OPEN");

        await ok("project_open", { directory });
        const relisted = await ok("recording_list", {});
        expect(relisted.recordings[0]?.end?.reason).toBe("project_closed");
        const reopened = await ok("live_start", { device_handle: await handle_of("bridge"), requested_hz: 20 });
        const second = await ok("recording_start", { live_id: reopened.live_id });
        expect(service.recording_running).toBe(true);
        await service.stop_recording_for_quit();
        expect(service.recording_running).toBe(false);
        expect((await read_recording(directory, second.recording_id)).records.at(-1)).toMatchObject({ type: "end", reason: "console_closed" });
    });

    it("stops cleanly on a storage error, keeps what was flushed, and leaves the live view running", async () => {
        const { device, live_id, directory } = await live_bridge();
        writes_before_failure = 2;
        const started = await ok("recording_start", { live_id });
        device.send_telemetry(telemetry(1));
        await wait_for(() => recording_states().some((status) => status.events === 1), "the first event");
        await sleep(10);
        device.send_telemetry(telemetry(2));
        await wait_for(() => recording_states().some((status) => status.state === "stopped"), "the recording to stop");
        const stopped = recording_states().at(-1);
        expect(stopped).toMatchObject({ recording_id: started.recording_id, stop_reason: "storage_error" });
        expect(stopped?.message).toContain("EIO");
        expect(live_states().at(-1)).toBe("live");
        expect(await error_code("recording_stop", { recording_id: started.recording_id })).toBe("RECORDING_NOT_FOUND");

        // The file is readable up to the failure; it has no end record.
        const recording = await read_recording(directory, started.recording_id);
        expect(recording.records.map((record) => record.type)).toEqual(["event"]);
        expect(recording.ended).toBe(false);
        expect((await ok("recording_list", {})).recordings[0]).toMatchObject({ end: null, problem: null });

        // A disk that cannot take the header refuses the start itself.
        writes_before_failure = 0;
        expect(await error_code("recording_start", { live_id })).toBe("RECORDING_STORAGE");
        writes_before_failure = null;
        await ok("recording_start", { live_id });
    });

    it("records one at a time, only a running live view of the Hub or a Bridge, and only when asked", async () => {
        const { device, live_id } = await live_bridge();
        // A device's events start nothing.
        device.send_telemetry(telemetry(1));
        await sleep(30);
        expect(recording_states()).toEqual([]);
        expect((await ok("recording_list", {})).recordings).toEqual([]);

        expect(await error_code("recording_start", { live_id: "live-000000000000" })).toBe("NO_LIVE_VIEW");
        const first = await ok("recording_start", { live_id });
        expect(await error_code("recording_start", { live_id })).toBe("RECORDING_ACTIVE");
        expect(await error_code("recording_export", { recording_id: first.recording_id })).toBe("RECORDING_ACTIVE");
        expect((await ok("recording_list", {})).active?.recording_id).toBe(first.recording_id);
        expect((await ok("recording_list", {})).recordings[0]?.recording_now).toBe(true);
        expect(await error_code("recording_mark", { recording_id: first.recording_id, label: "" })).toBe("INVALID_REQUEST");
        expect(await error_code("recording_export", { recording_id: "../../project" })).toBe("INVALID_REQUEST");
        expect(await error_code("recording_export", { recording_id: "20261224T153012Z-000000" })).toBe("RECORDING_NOT_FOUND");
        expect(await error_code("recording_series", { recording_id: first.recording_id, signal_names: ["engine_rpm"] })).toBe("RECORDING_ACTIVE");
        expect(await error_code("recording_series", { recording_id: "20261224T153012Z-000000", signal_names: ["engine_rpm"] })).toBe("RECORDING_NOT_FOUND");
        expect(await error_code("recording_series", { recording_id: first.recording_id, signal_names: ["Engine RPM"] })).toBe("INVALID_REQUEST");
        expect(await error_code("recording_series", { recording_id: first.recording_id, signal_names: ["a", "b", "c"] })).toBe("INVALID_REQUEST");
        expect(await error_code("recording_stop", { recording_id: "20261224T153012Z-000000" })).toBe("RECORDING_NOT_FOUND");
        await ok("recording_stop", { recording_id: first.recording_id });
        expect(await error_code("recording_mark", { recording_id: first.recording_id, label: "late" })).toBe("RECORDING_NOT_FOUND");

        // A live view of a Gauge is not recorded.
        await ok("project_add_gauge", { name: "gauge-1" });
        attach("gauge", "gauge", 0x66);
        await ok("device_provision", { device_handle: await handle_of("gauge"), role: "gauge", name: "gauge-1" });
        const gauge_view = await ok("live_start", { device_handle: await handle_of("gauge"), requested_hz: 10 });
        expect(await error_code("recording_start", { live_id: gauge_view.live_id })).toBe("WRONG_DEVICE_KIND");
    });
});

describe("the recorder alone", () => {
    it("counts an event its full queue could not take, and carries the count on the next event record", async () => {
        const text = Uint8Array.from(await readFile(DICTIONARY_PATH));
        const labels = read_dictionary_labels(text);
        let written = "";
        let release: (() => void) | null = null;
        let holding = false;
        const statuses: RecordingStatus[] = [];
        const recording = await Recording.start({
            project_directory: scratch,
            project: { project_id_hex: "11".repeat(16), name: "bench", revision: 2 },
            hub_device_id_hex: "22".repeat(16),
            console_id_hex: "33".repeat(16),
            console_version: "test-console",
            live_id: "live-000000000001",
            source: { role: "hub", device_id_hex: "22".repeat(16), record_name: "hub", hardware: "sim-hw", firmware: "0.3.0" },
            requested_hz: 50,
            granted_hz: 50,
            dictionary_text: text,
            labels,
            clock: system_recording_clock,
            open_file: () => Promise.resolve({
                write: async (chunk: string) => {
                    if (holding) {
                        await new Promise<void>((done) => {
                            release = done;
                        });
                    }
                    written += chunk;
                },
                sync: () => Promise.resolve(),
                close: () => Promise.resolve()
            }),
            max_queued_lines: 2,
            on_state: (status) => {
                statuses.push(status);
            }
        }, () => undefined);
        const event = (sequence: number): TelemetryEvent => ({ ...telemetry(sequence), dictionary_sha256: labels.identity });
        holding = true;
        recording.receive(event(1));
        await sleep(5);
        // Event 1 is at the disk; 2 and 3 wait behind it; 4 does not fit.
        recording.receive(event(2));
        recording.receive(event(3));
        recording.receive(event(4));
        holding = false;
        (release as (() => void) | null)?.();
        await sleep(5);
        recording.receive(event(5));
        const stopped = await recording.stop("operator");
        expect(stopped).toMatchObject({ events: 4, console_dropped: 1, stop_reason: "operator" });
        const parsed = read_recording_text(written);
        const recorded = parsed.records.filter((record): record is EventRecord => record.type === "event");
        expect(recorded.map((record) => [record.sequence, record.console_dropped_since_last])).toEqual([[1, 0], [2, 0], [3, 0], [5, 1]]);
        expect(parsed.records.at(-1)).toMatchObject({ type: "end", events: 4, console_dropped: 1 });
        expect(statuses.at(-1)).toEqual(stopped);
    });

    it("carries the device's drops of an event it could not queue into the next record and the totals", async () => {
        const text = Uint8Array.from(await readFile(DICTIONARY_PATH));
        const labels = read_dictionary_labels(text);
        let written = "";
        let release: (() => void) | null = null;
        let holding = false;
        const recording = await Recording.start({
            project_directory: scratch,
            project: { project_id_hex: "11".repeat(16), name: "bench", revision: 2 },
            hub_device_id_hex: "22".repeat(16),
            console_id_hex: "33".repeat(16),
            console_version: "test-console",
            live_id: "live-000000000002",
            source: { role: "hub", device_id_hex: "22".repeat(16), record_name: "hub", hardware: "sim-hw", firmware: "0.3.0" },
            requested_hz: 50,
            granted_hz: 50,
            dictionary_text: text,
            labels,
            clock: system_recording_clock,
            open_file: () => Promise.resolve({
                write: async (chunk: string) => {
                    if (holding) {
                        await new Promise<void>((done) => {
                            release = done;
                        });
                    }
                    written += chunk;
                },
                sync: () => Promise.resolve(),
                close: () => Promise.resolve()
            }),
            max_queued_lines: 1,
            on_state: () => undefined
        }, () => undefined);
        const event = (sequence: number, dropped_since_last: number): TelemetryEvent =>
            ({ ...telemetry(sequence, { dropped_since_last }), dictionary_sha256: labels.identity });
        holding = true;
        recording.receive(event(1, 1));
        await sleep(5);
        // Event 1 is at the disk and 2 waits behind it; 3 and 4 do not fit, and each carried
        // device drops of its own.
        recording.receive(event(2, 2));
        recording.receive(event(3, 4));
        recording.receive(event(4, 8));
        holding = false;
        (release as (() => void) | null)?.();
        await sleep(5);
        recording.receive(event(5, 16));
        // Dropped at the end, with nothing after it: only the totals can carry its drops.
        holding = true;
        recording.receive(event(6, 32));
        await sleep(5);
        recording.receive(event(7, 64));
        recording.receive(event(8, 128));
        holding = false;
        (release as (() => void) | null)?.();
        const stopped = await recording.stop("operator");
        const parsed = read_recording_text(written);
        const recorded = parsed.records.filter((record): record is EventRecord => record.type === "event");
        expect(recorded.map((record) => [record.sequence, record.dropped_since_last, record.console_dropped_since_last]))
            .toEqual([[1, 1, 0], [2, 2, 0], [5, 4 + 8 + 16, 2], [6, 32, 0], [7, 64, 0]]);
        // Every drop the device counted is in the totals, the last event's included.
        expect(stopped).toMatchObject({ events: 5, device_dropped: 255, console_dropped: 3 });
        expect(parsed.records.at(-1)).toMatchObject({ type: "end", events: 5, device_dropped: 255, console_dropped: 3 });
    });
});
