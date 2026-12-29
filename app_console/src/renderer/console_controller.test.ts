// The renderer's Console logic, driven without a window.
//
// Most cases use a scripted fake `ConsoleBridge`, so each rule is checked against exactly the
// answers that exercise it. The last case puts the real main process behind the fake bridge (the
// IPC router, `ConsoleService`, the project store, and `SimulatedDevice`s behind the shipped
// session), and runs the whole wizard and a live view through the controller.

import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";

import { afterEach, describe, expect, it } from "vitest";

import { IPC_METHODS, ipc_channel_of } from "../ipc/console_ipc";
import type {
    ConsoleApi,
    ConsoleEvent,
    DeviceSummary,
    DiscoveredDevice,
    HubStatus,
    IpcError,
    IpcErrorCode,
    IpcMethod,
    IpcMethodResult,
    IpcRequest,
    ProjectSummary,
    RecordingStatus
} from "../ipc/console_ipc";
import { ConsoleService } from "../main/console_service";
import { register_console_ipc } from "../main/ipc_router";
import { SimulatedHub } from "../main/simulated_hub";
import { ProjectStore } from "../provisioning/project_store";
import type { DeviceLink } from "../provisioning/provision_session";
import { SimulatedDevice } from "../provisioning/simulated_device";
import { SecretStore } from "../secret_store/secret_store";
import type { EncryptionBackend } from "../secret_store/secret_store";
import type { UsbDeviceGroup } from "../serial/serial_types";
import { ConsoleController } from "./console_controller";
import type { ConsoleClient } from "./console_controller";
import { build_wizard } from "./provision_wizard";

// --- a scripted bridge -------------------------------------------------------------------------

type Script = { [M in IpcMethod]?: (request: IpcRequest<M>) => IpcMethodResult<M> | Promise<IpcMethodResult<M>> };

interface FakeBridge {
    client: ConsoleClient;
    calls: { method: IpcMethod; request: unknown }[];
    emit: (event: ConsoleEvent) => void;
}

const fake_bridge = (script: Script): FakeBridge => {
    const calls: FakeBridge["calls"] = [];
    let listener: ((event: ConsoleEvent) => void) | null = null;
    const api: Partial<Record<IpcMethod, unknown>> = {};
    for (const method of IPC_METHODS) {
        api[method] = async (request: unknown) => {
            calls.push({ method, request });
            const answer = script[method] as ((request: unknown) => unknown) | undefined;
            if (answer === undefined) {
                throw new Error(`the script has no answer for ${method}`);
            }
            return answer(request);
        };
    }
    return {
        client: {
            api: api as ConsoleApi,
            on_event: (next) => {
                listener = next;
                return () => {
                    listener = null;
                };
            }
        },
        calls,
        emit: (event) => {
            listener?.(event);
        }
    };
};

const ok = <T>(value: T): { ok: true; value: T } => ({ ok: true, value });
const fail = <Code extends IpcErrorCode>(
    code: Code,
    message: string,
    detail: IpcError["detail"] = null
): { ok: false; error: IpcError<Code> } => ({ ok: false, error: { code, message, detail } });

const HUB_ID = "aa".repeat(16);

const record = (name: string, role: DeviceSummary["role"], change: Partial<DeviceSummary> = {}): DeviceSummary => ({
    name,
    role,
    device_id_hex: role === "hub" ? HUB_ID : "1f".repeat(16),
    factory_mac_hex: null,
    hardware: null,
    logical_address: role === "gauge" ? 0x20 : null,
    provisioned_revision: null,
    needs_provisioning: true,
    in_hub_roster: false,
    in_provisioned_hub_roster: false,
    pending_transaction_id_hex: null,
    ...change
});

const summary = (devices: DeviceSummary[], revision = 2): ProjectSummary => ({
    directory: "/projects/sti",
    name: "STI",
    project_id_hex: "bb".repeat(16),
    console_id_hex: "cc".repeat(16),
    project_revision: revision,
    hub_device_id_hex: HUB_ID,
    espnow_channel: 6,
    secret_store_kind: "os-protected",
    secret_store_backend: "fake",
    dictionary: { name: "obduck/sigdict-canonical/v1", sha256_hex: "dd".repeat(32) },
    display_brightness_percent: null,
    devices
});

const attached = (handle: string, role: "hub" | "gauge" | "bridge", change: Partial<DiscoveredDevice> = {}): DiscoveredDevice => ({
    device_handle: handle,
    usb: { device_key: `key-${role}`, vendor_id: "303a", product_id: "4001", serial_number: "S", has_stable_key: true, port_path: `/dev/${handle}`, port_paths: [] },
    identification: "product",
    busy: false,
    hello: {
        role,
        device_kind: 1,
        hardware: "rev-a",
        firmware: "0.1.0",
        provisioning_state: "factory",
        factory_mac_hex: "021122334455",
        device_id_hex: "",
        project_id_hex: "",
        project_revision: 0,
        pending_transaction_id_hex: "",
        max_bundle_bytes: 8192
    },
    compatibility: { compatible: true, console_major: 1, console_minor: 0, device_major: 1, device_minor: 0 },
    relation: "factory",
    record_name: null,
    ...change
});

const provisioned = (project: ProjectSummary, name: string) => ok({
    device: record(name, "gauge", { needs_provisioning: false, in_hub_roster: true, provisioned_revision: 2 }),
    revision: 2,
    resumed: false,
    reconnects: 0,
    project
});

const started = async (script: Script, confirm: (question: string) => boolean = () => true) => {
    const questions: string[] = [];
    const bridge = fake_bridge({
        project_get: () => ok(summary([record("left", "gauge")])),
        recording_list: () => ok({ active: null, recordings: [] }),
        ...script
    });
    const controller = new ConsoleController({
        client: bridge.client,
        confirm: (question) => {
            questions.push(question);
            return confirm(question);
        }
    });
    await controller.initialize();
    return { bridge, controller, questions };
};

const methods = (bridge: FakeBridge): IpcMethod[] => bridge.calls.map((call) => call.method);

describe("device handles", () => {
    it("refuses a handle from an earlier discovery before calling the main process, and replaces every handle on a new one", async () => {
        const scans = [[attached("usb-1", "gauge")], [attached("usb-2", "gauge")]];
        const { bridge, controller } = await started({
            devices_discover: () => ok(scans.shift() ?? []),
            device_provision: () => provisioned(summary([record("left", "gauge", { needs_provisioning: false })]), "left")
        });
        await controller.discover();
        expect(controller.is_current_handle("usb-1")).toBe(true);
        await controller.discover();
        expect(controller.state.discovery).toMatchObject({ generation: 2, devices: [{ device_handle: "usb-2" }] });
        expect(controller.is_current_handle("usb-1")).toBe(false);

        expect(await controller.provision("usb-1", "gauge", "left")).toBe(false);
        expect(methods(bridge)).not.toContain("device_provision");
        expect(controller.state.notices[0]?.error).toMatchObject({ code: "UNKNOWN_DEVICE_HANDLE", title: "That device is from an earlier scan" });
        expect(await controller.start_live("usb-1", 10)).toBe(false);
        expect(methods(bridge)).not.toContain("live_start");

        expect(await controller.provision("usb-2", "gauge", "left")).toBe(true);
        expect(bridge.calls.find((call) => call.method === "device_provision")?.request)
            .toEqual({ device_handle: "usb-2", role: "gauge", name: "left" });
    });
});

describe("the wizard's order", () => {
    it("refuses the Hub while a Gauge needs provisioning, without calling device_provision", async () => {
        const { bridge, controller } = await started({ devices_discover: () => ok([attached("usb-1", "hub")]) });
        await controller.discover();
        expect(await controller.provision("usb-1", "hub", "hub")).toBe(false);
        expect(methods(bridge)).not.toContain("device_provision");
        expect(controller.state.notices[0]).toMatchObject({ tone: "warn", title: "The Hub is provisioned last" });
        expect(controller.state.notices[0]?.text).toContain("Gauge left first");
    });
});

describe("provisioning", () => {
    it("provisions a unit holding another pending transaction in one call, asking nothing (D-088)", async () => {
        const done = summary([record("left", "gauge", { needs_provisioning: false, in_hub_roster: true })]);
        const unit = attached("usb-1", "gauge");
        const pending_unit: DiscoveredDevice = unit.hello === null ? unit : {
            ...unit,
            hello: { ...unit.hello, provisioning_state: "pending-transaction", pending_transaction_id_hex: "ee".repeat(16) }
        };
        const { bridge, controller, questions } = await started({
            devices_discover: () => ok([pending_unit]),
            device_provision: () => provisioned(done, "left")
        });
        await controller.discover();
        expect(await controller.provision("usb-1", "gauge", "left")).toBe(true);
        expect(questions).toStrictEqual([]);
        expect(bridge.calls.filter((call) => call.method === "device_provision").map((call) => call.request))
            .toStrictEqual([{ device_handle: "usb-1", role: "gauge", name: "left" }]);
        expect(controller.state.project).toBe(done);
        expect(controller.state.provisioning?.phase).toBe("done");
        // The device's identity changed, so the Console scans again.
        expect(methods(bridge).filter((method) => method === "devices_discover")).toHaveLength(2);
    });

    it("shows the progress lines of the running provisioning only", async () => {
        let emit: (event: ConsoleEvent) => void = () => undefined;
        const { bridge, controller } = await started({
            devices_discover: () => ok([attached("usb-1", "gauge"), attached("usb-2", "gauge")]),
            device_provision: () => {
                emit({ type: "provision_progress", device_handle: "usb-1", line: "BeginProvision accepted" });
                emit({ type: "provision_progress", device_handle: "usb-2", line: "not this one" });
                return fail("DEVICE_REFUSED", "CommitProvision refused",
                    { kind: "device_refused", stage: "CommitProvision", status: 3, detail_code: 23, human_detail: "CHANNEL_INVALID" });
            }
        });
        emit = bridge.emit;
        await controller.discover();
        expect(await controller.provision("usb-1", "gauge", "left")).toBe(false);
        expect(controller.state.provisioning?.lines).toEqual(["BeginProvision accepted"]);
        expect(controller.state.notices[0]?.error?.detail).toBe("Refused at CommitProvision, status 3, detail 23: CHANNEL_INVALID");
        // A refusal can spend a transaction ID, so the project is read again.
        expect(methods(bridge).at(-1)).toBe("project_get");
    });
});

describe("projects", () => {
    it("offers migration on NEEDS_MIGRATION, and migrates only after a yes", async () => {
        const needs = fail("NEEDS_MIGRATION", "the project's keys are in a 0600 file");
        const migrated = summary([record("gauge-1", "gauge")]);
        const yes = await started({
            project_get: () => ok(null),
            project_open: () => needs,
            project_migrate: () => ok({ keys_moved: 2, from_version: 1, project: migrated })
        });
        expect(await yes.controller.open_project("/projects/bench")).toBe(true);
        expect(yes.questions[0]).toContain("OS-protected store");
        expect(yes.controller.state.project).toBe(migrated);
        expect(yes.controller.state.notices[0]?.text).toContain("Moved 2 keys from the bench file (format 1)");

        const no = await started({ project_get: () => ok(null), project_open: () => needs }, () => false);
        expect(await no.controller.open_project("/projects/bench")).toBe(false);
        expect(methods(no.bridge)).not.toContain("project_migrate");
        expect(no.controller.state.project).toBeNull();
        expect(no.controller.state.notices[0]?.error).toMatchObject({ code: "NEEDS_MIGRATION", message: "the project's keys are in a 0600 file" });
    });

    it("reports each add, replace and remove with its revision, and asks before a replace or remove", async () => {
        const before = summary([record("hub", "hub", { needs_provisioning: false, provisioned_revision: 2 })], 2);
        const after_add = summary([...before.devices.map((d) => ({ ...d, needs_provisioning: true })), record("left", "gauge")], 3);
        const answers = [false, true];
        const { bridge, controller } = await started(
            {
                project_get: () => ok(before),
                project_add_gauge: () => ok(after_add),
                project_remove_device: () => ok(summary([record("hub", "hub")], 4))
            },
            () => answers.shift() ?? false
        );
        expect(await controller.add_gauge(" left ")).toBe(true);
        expect(bridge.calls.at(-1)).toEqual({ method: "project_add_gauge", request: { name: "left" } });
        expect(controller.state.last_change).toMatchObject({ revision_before: 2, revision_after: 3, needing_provisioning: ["Hub", "Gauge left"] });

        expect(await controller.remove_device("left")).toBe(false);
        expect(methods(bridge)).not.toContain("project_remove_device");
        expect(await controller.remove_device("left")).toBe(true);
        expect(controller.state.last_change?.headline).toContain("broadcast key was rotated");
        expect(controller.state.notices[0]?.text).toBe("Now needing provisioning: Hub.");
    });

    it("shows every failure, including a call that rejected, in words with the main process's message", async () => {
        const { controller } = await started({
            project_get: () => ok(null),
            project_create: () => fail("INSIDE_REPOSITORY", "/repo/sti is inside a git work tree"),
            devices_discover: () => Promise.reject(new Error("no handler for obduck:devices_discover"))
        });
        expect(await controller.create_project("/repo/sti", "STI", 6)).toBe(false);
        expect(await controller.discover()).toBe(false);
        const [rejected, refused] = controller.state.notices;
        expect(refused?.error).toMatchObject({
            code: "INSIDE_REPOSITORY",
            title: "Project folders may not be inside a git work tree",
            message: "/repo/sti is inside a git work tree"
        });
        expect(rejected?.error).toMatchObject({ code: "INTERNAL", message: "the devices_discover call did not complete: no handler for obduck:devices_discover" });
        // An operator's slip is answered here, in words, not sent to be refused as a malformed request.
        expect(await controller.create_project("/elsewhere", "STI", 12)).toBe(false);
        expect(controller.state.notices[0]).toMatchObject({ tone: "warn", title: "Choose an ESP-NOW channel" });
    });

    it("sets the project's brightness from 20 to 100 %, refuses any other entry before calling, and unsets it only on its own button (D-101)", async () => {
        const project = summary([record("left", "gauge")]);
        const { bridge, controller } = await started({
            project_get: () => ok(project),
            project_set_display_brightness: (request) => ok({ ...project, display_brightness_percent: request.brightness_percent })
        });
        for (const typed of ["15", "101", "0", "", "  ", "abc", "70.5", "-40", "1e2"]) {
            expect(await controller.set_display_brightness(typed)).toBe(false);
            expect(controller.state.notices[0]).toMatchObject({ tone: "warn", title: "Choose a brightness from 20 to 100 %" });
        }
        expect(methods(bridge)).not.toContain("project_set_display_brightness");

        expect(await controller.set_display_brightness(" 70 % ")).toBe(true);
        expect(bridge.calls.at(-1)).toEqual({ method: "project_set_display_brightness", request: { brightness_percent: 70 } });
        expect(controller.state.project?.display_brightness_percent).toBe(70);
        expect(controller.state.notices[0]).toMatchObject({ title: "Gauge brightness 70 %", text: "Every Gauge takes it at its next layout install." });
        expect(await controller.set_display_brightness("20")).toBe(true);
        expect(await controller.set_display_brightness("100")).toBe(true);

        expect(await controller.set_display_brightness(null)).toBe(true);
        expect(bridge.calls.at(-1)).toEqual({ method: "project_set_display_brightness", request: { brightness_percent: null } });
        expect(controller.state.project?.display_brightness_percent).toBeNull();
    });
});

describe("the live view", () => {
    it("keeps the events that arrive before live_start answers, and names the view's dictionary", async () => {
        let emit: (event: ConsoleEvent) => void = () => undefined;
        const dictionary = { name: "obduck/sigdict-canonical/v1", sha256_hex: "5a".repeat(32) };
        const { bridge, controller } = await started({
            devices_discover: () => ok([attached("usb-1", "hub", { relation: "this_project", record_name: "hub" })]),
            live_start: () => {
                emit({ type: "live_state", live_id: "live-9", state: "connecting", message: null, dictionary, granted_hz: null });
                emit({ type: "live_state", live_id: "live-9", state: "live", message: null, dictionary, granted_hz: 10 });
                return ok({ live_id: "live-9" });
            },
            live_stop: () => ok(null)
        });
        emit = bridge.emit;
        await controller.discover();
        expect(await controller.start_live("usb-1", 10)).toBe(true);
        expect(controller.state.live).toMatchObject({ live_id: "live-9", phase: "live", granted_hz: 10, dictionary, device_label: "Hub hub" });

        bridge.emit({ type: "live_state", live_id: "live-1", state: "failed", message: "old view", dictionary, granted_hz: null });
        bridge.emit({
            type: "live_telemetry",
            live_id: "live-9",
            telemetry: { dictionary_sha256_hex: dictionary.sha256_hex, monotonic_us: 1, sequence: 4, dropped_since_last: 2, coalesced_in_console: 1, groups: [] }
        });
        expect(controller.state.live).toMatchObject({ phase: "live", events_received: 1, device_dropped_total: 2, console_coalesced_total: 1 });

        expect(await controller.start_live("usb-1", 10)).toBe(false);
        expect(await controller.stop_live()).toBe(true);
        expect(bridge.calls.at(-1)).toEqual({ method: "live_stop", request: { live_id: "live-9" } });
        expect(controller.state.live?.phase).toBe("stopped");
    });

    it("shows why a live view could not start", async () => {
        const { controller } = await started({
            devices_discover: () => ok([attached("usb-1", "hub")]),
            live_start: () => fail("NOT_IN_PROJECT", "the device is not provisioned in the open project")
        });
        await controller.discover();
        expect(await controller.start_live("usb-1", 10)).toBe(false);
        expect(controller.state.live?.phase).toBe("failed");
        expect(controller.state.notices[0]?.error).toMatchObject({ code: "NOT_IN_PROJECT" });
    });
});

describe("recordings (D-095)", () => {
    const dictionary = { name: "obduck/sigdict-canonical/v1", sha256_hex: "5a".repeat(32) };
    const recording = (change: Partial<RecordingStatus> = {}): RecordingStatus => ({
        recording_id: "20261224T153012Z-a1b2c3",
        live_id: "live-9",
        file_name: "20261224T153012Z-a1b2c3.obrec",
        source: { role: "hub", device_id_hex: HUB_ID, record_name: "hub" },
        state: "recording",
        started_wall_utc: "2026-12-24T15:30:12.000Z",
        duration_ms: 0,
        events: 0,
        device_dropped: 0,
        console_dropped: 0,
        markers: 0,
        bytes_written: 2700,
        stop_reason: null,
        message: null,
        ...change
    });

    it("records only a live view that is live, marks it, says why it stopped, and exports it", async () => {
        let emit: (event: ConsoleEvent) => void = () => undefined;
        let listed: RecordingStatus | null = null;
        const { bridge, controller } = await started({
            devices_discover: () => ok([attached("usb-1", "hub", { relation: "this_project", record_name: "hub" })]),
            live_start: () => {
                emit({ type: "live_state", live_id: "live-9", state: "live", message: null, dictionary, granted_hz: 20 });
                return ok({ live_id: "live-9" });
            },
            recording_start: () => ok(recording()),
            recording_mark: (request) => ok(recording({ markers: 1, events: 40, duration_ms: 2000 + request.label.length })),
            recording_list: () => ok({ active: listed, recordings: [] }),
            recording_export: (request) => ok({
                recording_id: request.recording_id,
                csv_path: `/projects/sti/recordings/${request.recording_id}.csv`,
                rows: 42,
                columns: 30,
                torn_tail: false,
                ended: true,
                corrupt_lines: 0
            })
        });
        emit = bridge.emit;

        // No live view yet: refused here, before any call.
        expect(await controller.start_recording()).toBe(false);
        expect(controller.state.notices[0]?.error?.code).toBe("NO_LIVE_VIEW");
        expect(methods(bridge)).not.toContain("recording_start");

        await controller.discover();
        await controller.start_live("usb-1", 20);
        expect(await controller.start_recording()).toBe(true);
        expect(bridge.calls.find((call) => call.method === "recording_start")?.request).toEqual({ live_id: "live-9" });
        expect(controller.state.recording.current).toMatchObject({ state: "recording", recording_id: "20261224T153012Z-a1b2c3" });
        // One at a time.
        expect(await controller.start_recording()).toBe(false);
        expect(methods(bridge).filter((method) => method === "recording_start")).toHaveLength(1);

        expect(await controller.mark_recording("   ")).toBe(false);
        expect(await controller.mark_recording("x".repeat(201))).toBe(false);
        expect(await controller.mark_recording("  launch  ")).toBe(true);
        expect(bridge.calls.find((call) => call.method === "recording_mark")?.request).toEqual({
            recording_id: "20261224T153012Z-a1b2c3", label: "launch"
        });
        expect(controller.state.recording.current).toMatchObject({ markers: 1, events: 40 });

        bridge.emit({ type: "recording_state", recording: recording({ events: 60, duration_ms: 3000 }) });
        expect(controller.state.recording.current?.events).toBe(60);

        // The live view ended it: the operator is told why, and the list is read again.
        const list_calls = methods(bridge).filter((method) => method === "recording_list").length;
        bridge.emit({ type: "recording_state", recording: recording({ state: "stopped", stop_reason: "live_view_ended", events: 61 }) });
        expect(controller.state.recording.current?.state).toBe("stopped");
        expect(controller.state.notices[0]).toMatchObject({ tone: "warn", title: "The recording stopped: its live view ended" });
        expect(controller.state.notices[0]?.text).toContain("holds 61 events");
        await new Promise((done) => setTimeout(done, 0));
        expect(methods(bridge).filter((method) => method === "recording_list").length).toBe(list_calls + 1);
        // Its last tick, arriving late, does not bring it back.
        bridge.emit({ type: "recording_state", recording: recording({ events: 60 }) });
        expect(controller.state.recording.current?.state).toBe("stopped");

        expect(await controller.export_recording("20261224T153012Z-a1b2c3")).toBe(true);
        expect(controller.state.notices[0]).toMatchObject({ tone: "success" });
        expect(controller.state.notices[0]?.text).toContain("42 rows, 30 columns, to /projects/sti/recordings/20261224T153012Z-a1b2c3.csv");
        expect(controller.state.recording.last_export?.rows).toBe(42);

        // A storage error is an error notice; a reloaded window learns of a running recording.
        listed = recording({ recording_id: "20261224T160000Z-ffffff" });
        expect(await controller.refresh_recordings()).toBe(true);
        expect(controller.state.recording.current?.recording_id).toBe("20261224T160000Z-ffffff");
        bridge.emit({ type: "recording_state", recording: recording({ recording_id: "20261224T160000Z-ffffff", state: "stopped", stop_reason: "storage_error", message: "the recording could not be written: ENOSPC" }) });
        expect(controller.state.notices[0]).toMatchObject({ tone: "error", title: "The recording stopped: the file could not be written" });
        expect(controller.state.notices[0]?.text).toContain("ENOSPC");
    });

    it("shows the main process's refusal, and forgets the recordings of a closed project", async () => {
        let emit: (event: ConsoleEvent) => void = () => undefined;
        const { bridge, controller } = await started({
            devices_discover: () => ok([attached("usb-1", "bridge", { relation: "this_project", record_name: "bridge-1" })]),
            live_start: () => {
                emit({ type: "live_state", live_id: "live-9", state: "live", message: null, dictionary, granted_hz: 20 });
                return ok({ live_id: "live-9" });
            },
            recording_start: () => fail("RECORDING_STORAGE", "the recording's file could not be created: EACCES"),
            recording_list: () => ok({ active: null, recordings: [] }),
            project_close: () => ok(null)
        });
        emit = bridge.emit;
        await controller.discover();
        await controller.start_live("usb-1", 20);
        expect(await controller.start_recording()).toBe(false);
        expect(controller.state.notices[0]?.error).toMatchObject({ code: "RECORDING_STORAGE", message: "the recording's file could not be created: EACCES" });
        expect(controller.state.recording.current).toBeNull();
        expect(controller.state.recording.in_flight).toBeNull();

        bridge.emit({ type: "recording_state", recording: recording() });
        expect(controller.state.recording.current).not.toBeNull();
        await controller.close_project();
        expect(controller.state.recording).toEqual({ current: null, recordings: [], in_flight: null, last_export: null });
    });
});

describe("Hub commands", () => {
    const hub_status = (change: Partial<HubStatus> = {}): HubStatus => ({
        project_id_hex: "bb".repeat(16),
        project_matches: true,
        hub_device_id_hex: HUB_ID,
        project_revision: 2,
        console_project_revision: 2,
        state_revision: 0,
        boot_nonce_known: true,
        boot_tag: "1a2b3c4d",
        can_mode: "listen_only",
        can_mode_value: 0,
        streaming: true,
        logging: false,
        storage_fault: false,
        configuration_fault: false,
        last_error: 0,
        dictionary_sha256_hex: "dd".repeat(32),
        dictionary_matches: true,
        fw_version: "sim",
        uptime_us: 1_000_000,
        telemetry_plan: { plan_id: 1, name: "powertrain" },
        ...change
    });
    const the_hub = attached("usb-1", "hub", { relation: "this_project", record_name: "hub" });

    it("reads the status, sends a command, and shows the status the Hub holds after it", async () => {
        const { bridge, controller } = await started({
            devices_discover: () => ok([the_hub]),
            hub_get_status: () => ok(hub_status()),
            hub_execute_command: () => ok({
                command: "set_streaming",
                request_id: 0x99,
                attempts: 1,
                state_revision: 1,
                hub_status: hub_status({ streaming: false, state_revision: 1 })
            })
        });
        await controller.discover();
        expect(await controller.read_hub_status("usb-1")).toBe(true);
        expect(controller.state.hub).toMatchObject({ device_handle: "usb-1", status: { streaming: true }, runs: { get_status: { phase: "done" } } });

        expect(await controller.hub_command("usb-1", { kind: "set_streaming", enabled: false })).toBe(true);
        expect(bridge.calls.at(-1)).toEqual({
            method: "hub_execute_command",
            request: { device_handle: "usb-1", command: { kind: "set_streaming", enabled: false } }
        });
        expect(controller.state.hub).toMatchObject({ in_flight: null, status: { streaming: false }, runs: { set_streaming: { phase: "done" } } });
    });

    it("shows a refusal as refused, with a notice in words, and not as done", async () => {
        const { controller } = await started({
            devices_discover: () => ok([the_hub]),
            hub_execute_command: () => fail("REQUEST_ID_CONFLICT", "SetStreaming refused: REQUEST_ID_CONFLICT/NONE. The Hub holds a different command")
        });
        await controller.discover();
        expect(await controller.hub_command("usb-1", { kind: "set_streaming", enabled: true })).toBe(false);
        expect(controller.state.hub.runs.set_streaming).toMatchObject({ phase: "refused", code: "REQUEST_ID_CONFLICT" });
        expect(controller.state.notices[0]?.error).toMatchObject({
            code: "REQUEST_ID_CONFLICT",
            title: "The Hub holds a different command under this request ID"
        });
    });

    it("sends one command at a time, and only to a Hub of the latest scan", async () => {
        let answer: (value: IpcMethodResult<"hub_execute_command">) => void = () => undefined;
        const { bridge, controller } = await started({
            devices_discover: () => ok([the_hub]),
            hub_execute_command: () => new Promise((resolve) => {
                answer = resolve;
            })
        });
        expect(await controller.hub_command("usb-1", { kind: "stop_log" })).toBe(false);
        expect(controller.state.notices[0]?.error).toMatchObject({ code: "UNKNOWN_DEVICE_HANDLE" });
        expect(methods(bridge)).not.toContain("hub_execute_command");

        await controller.discover();
        const first = controller.hub_command("usb-1", { kind: "stop_log" });
        expect(controller.state.hub.in_flight).toBe("stop_log");
        expect(await controller.hub_command("usb-1", { kind: "get_log_status" })).toBe(false);
        expect(controller.state.notices[0]).toMatchObject({ tone: "warn", title: "Wait for the Hub's answer" });
        answer(fail("NEEDS_STORAGE", "StopLog refused: WRONG_STATE/NOT_IMPLEMENTED_IN_THIS_BUILD. This Hub build has no log storage"));
        expect(await first).toBe(false);
        expect(controller.state.hub).toMatchObject({ in_flight: null, log_storage: "absent", runs: { stop_log: { phase: "refused" } } });
        expect(methods(bridge).filter((method) => method === "hub_execute_command")).toHaveLength(1);
    });
});

// --- the real main process behind the bridge ---------------------------------------------------

const DICTIONARY_PATH = resolve(__dirname, "../../../schema/generated/sigdict_canonical_v1.txt");
const scratch_directories: string[] = [];

afterEach(async () => {
    for (const directory of scratch_directories.splice(0)) {
        await rm(directory, { recursive: true, force: true });
    }
});

const fake_backend: EncryptionBackend = {
    is_available: () => true,
    describe: () => "fake-os-backend",
    encrypt_string: (plain_text: string) => Buffer.from(plain_text, "utf8").reverse(),
    decrypt_string: (cipher_text: Buffer) => Buffer.from(cipher_text).reverse().toString("utf8")
};

const group_of = (key: string, path: string): UsbDeviceGroup => ({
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

const wait_for = async (predicate: () => boolean, what: string): Promise<void> => {
    const deadline = Date.now() + 3000;
    while (!predicate()) {
        if (Date.now() > deadline) {
            throw new Error(`timed out waiting for ${what}`);
        }
        await new Promise((done) => setTimeout(done, 5));
    }
};

describe("against the real main process", () => {
    it("creates a project, provisions a Gauge first and the Hub last, shows the Hub's live telemetry, and commands the Hub", async () => {
        const scratch = await mkdtemp(join(tmpdir(), "obduck-renderer-"));
        scratch_directories.push(scratch);
        const secret_store = new SecretStore(join(scratch, "user-data", "project_secrets.json"), fake_backend);
        await secret_store.load();
        const hub = new SimulatedHub({ factory_mac: Uint8Array.of(2, 9, 9, 9, 9, 9) });
        const devices = new Map<string, DeviceLink>([
            ["/dev/gauge", new SimulatedDevice({ role: "gauge" })],
            ["/dev/hub", hub]
        ]);
        const listeners = new Set<(event: ConsoleEvent) => void>();
        const seen: ConsoleEvent[] = [];
        const service = new ConsoleService({
            secret_store,
            secret_store_available: () => true,
            list_usb_devices: () => Promise.resolve([group_of("gauge", "/dev/gauge"), group_of("hub", "/dev/hub")]),
            make_link: (open_path) => {
                const device = devices.get(open_path);
                if (device === undefined) {
                    throw new Error(`no simulated device at ${open_path}`);
                }
                return device;
            },
            load_dictionary: async () => Uint8Array.from(await readFile(DICTIONARY_PATH)),
            choose_directory: () => Promise.resolve(null),
            emit: (event) => {
                seen.push(event);
                for (const listener of listeners) {
                    listener(event);
                }
            },
            session_options: { request_timeout_ms: 300, reconnect_attempts: 3, reconnect_delay_ms: 5, slcan_probe_ms: 5 },
            command_attempts: 3,
            probe_options: { request_timeout_ms: 100, reconnect_attempts: 1, reconnect_delay_ms: 1, slcan_probe_ms: 5 },
            live_flush_interval_ms: 20,
            live_reconnect_delay_ms: 10
        });
        const handlers = new Map<string, (event: unknown, request: unknown) => Promise<unknown>>();
        register_console_ipc({ handle: (channel, listener) => handlers.set(channel, listener) }, service);
        const api: Partial<Record<IpcMethod, unknown>> = {};
        for (const method of IPC_METHODS) {
            api[method] = (request: unknown) => handlers.get(ipc_channel_of(method))?.(null, request);
        }
        const controller = new ConsoleController({
            client: {
                api: api as ConsoleApi,
                on_event: (listener) => {
                    listeners.add(listener);
                    return () => listeners.delete(listener);
                }
            },
            confirm: () => true
        });

        try {
            await controller.initialize();
            const directory = join(scratch, "sti");
            expect(await controller.create_project(directory, "2014 Subaru WRX STI", 6)).toBe(true);
            expect(await controller.add_gauge("left")).toBe(true);
            expect(controller.state.last_change).toMatchObject({ revision_before: 1, revision_after: 2 });
            expect(await controller.discover()).toBe(true);

            const handle_of = (role: string): string =>
                controller.state.discovery.devices.find((device) => device.hello?.role === role)?.device_handle ?? "none";
            const first_hub_handle = handle_of("hub");
            expect(await controller.provision(first_hub_handle, "hub", "hub")).toBe(false);
            expect(seen.filter((event) => event.type === "provision_progress")).toEqual([]);

            expect(await controller.provision(handle_of("gauge"), "gauge", "left")).toBe(true);
            const waiting = build_wizard(controller.state.project!, controller.state.discovery.devices);
            expect(waiting.steps[0]).toMatchObject({ key: "gauge:left", status: "waiting_for_vehicle_unit" });
            expect(waiting.hub_blocked_reason).toBeNull();
            expect(controller.state.provisioning?.lines.some((line) => line.includes("confirmed"))).toBe(true);
            // Provisioning scanned again, so the Hub's earlier handle is dead.
            expect(controller.is_current_handle(first_hub_handle)).toBe(false);

            expect(await controller.provision(handle_of("hub"), "hub", "hub")).toBe(true);
            const done = build_wizard(controller.state.project!, controller.state.discovery.devices);
            expect(done.complete).toBe(true);
            expect(done.steps.map((step) => step.status)).toEqual(["provisioned", "provisioned"]);
            expect(controller.state.discovery.devices.find((device) => device.hello?.role === "hub"))
                .toMatchObject({ relation: "this_project", record_name: "hub" });

            expect(await controller.start_live(handle_of("hub"), 10)).toBe(true);
            expect(controller.state.live?.phase).toBe("live");
            hub.device.send_telemetry({
                monotonic_us: 5000,
                sequence: 1,
                dropped_since_last: 3,
                signals: [{ slot: 0, value: 3000, acquisition_group: 0, valid: true }],
                ages: [{ acquisition_group: 0, age_ms: 20, stale: false }]
            });
            await wait_for(() => controller.state.live?.telemetry !== null, "telemetry");
            expect(controller.state.live).toMatchObject({ device_dropped_total: 3, dictionary: controller.state.project?.dictionary });

            // The Hub panel, while the live view holds the same connection.
            expect(await controller.read_hub_status(handle_of("hub"))).toBe(true);
            expect(controller.state.hub.status).toMatchObject({ project_matches: true, streaming: true, boot_nonce_known: true });
            expect(await controller.hub_command(handle_of("hub"), { kind: "set_streaming", enabled: false })).toBe(true);
            expect(controller.state.hub.status).toMatchObject({ streaming: false, state_revision: 1 });
            expect(hub.streaming).toBe(false);
            expect(await controller.hub_command(handle_of("hub"), { kind: "start_log", plan_id: 1, label: "pull 1" })).toBe(false);
            expect(controller.state.hub).toMatchObject({ log_storage: "absent", runs: { start_log: { phase: "refused", code: "NEEDS_STORAGE" } } });
            expect(controller.state.live?.phase).toBe("live");
            expect(await controller.stop_live()).toBe(true);

            // Nothing the renderer holds carries a key.
            const store = await ProjectStore.open(directory, { os_protected: secret_store, allow_headless_file: false });
            const visible = JSON.stringify([controller.state, seen]);
            for (const key of [store.broadcast_key, ...store.gauges().map((gauge) => store.pair_root_of(gauge))]) {
                expect(visible).not.toContain(key.expose_base64());
                expect(visible).not.toContain(key.expose().toString("hex"));
            }
        } finally {
            await controller.close_project();
            controller.dispose();
        }
    });
});
