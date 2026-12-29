// The Hub panel's view model: each command's in-flight, done and refused state, and what the
// status shows, without a window.

import { describe, expect, it } from "vitest";

import type { HubCommand, HubCommandResponse, HubStatus, IpcError, ProjectSummary } from "../ipc/console_ipc";
import {
    begin_command,
    command_done,
    command_failed,
    format_uptime,
    hub_display,
    initial_hub_state,
    project_hub_handles,
    status_read
} from "./hub_model";
import type { HubPanelState } from "./hub_model";

const PROJECT: ProjectSummary = {
    directory: "/projects/sti",
    name: "STI",
    project_id_hex: "bb".repeat(16),
    console_id_hex: "cc".repeat(16),
    project_revision: 2,
    hub_device_id_hex: "aa".repeat(16),
    espnow_channel: 6,
    secret_store_kind: "os-protected",
    secret_store_backend: "fake",
    dictionary: { name: "obduck_mvp", sha256_hex: "dd".repeat(32) },
    display_brightness_percent: null,
    devices: []
};

const status = (change: Partial<HubStatus> = {}): HubStatus => ({
    project_id_hex: "bb".repeat(16),
    project_matches: true,
    hub_device_id_hex: "aa".repeat(16),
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
    fw_version: "0.4.0",
    uptime_us: 3_725_000_000,
    telemetry_plan: { plan_id: 1, name: "powertrain" },
    ...change
});

const STOP: HubCommand = { kind: "set_streaming", enabled: false };
const HANDLE = "usb-2";
const context = { project: PROJECT, device_handle: HANDLE, operation: null };

const read = (value: HubStatus = status()): HubPanelState =>
    status_read(begin_command(initial_hub_state(), HANDLE, { kind: "get_status" }), value);

const response = (change: Partial<HubCommandResponse> = {}): HubCommandResponse => ({
    command: "set_streaming",
    request_id: 0x1234,
    attempts: 1,
    state_revision: 1,
    hub_status: status({ streaming: false, state_revision: 1 }),
    ...change
});

const hub_error = (code: IpcError["code"], change: { human_detail?: string; hub_status?: HubStatus | null; status_name?: string } = {}): IpcError => ({
    code,
    message: `SetStreaming refused: ${change.status_name ?? "WRONG_STATE"}/NONE. words`,
    detail: {
        kind: "hub_command",
        command: "set_streaming",
        request_id: 0x1234,
        status: 3,
        status_name: change.status_name ?? "WRONG_STATE",
        detail_code: 0,
        detail_name: "NONE",
        human_detail: change.human_detail ?? "",
        changed: code === "HUB_STATE_CHANGED" ? "boot" : null,
        hub_status: change.hub_status ?? null
    }
});

describe("a command's state", () => {
    it("is in flight, then done with the status read after it", () => {
        const sending = begin_command(read(), HANDLE, STOP);
        expect(sending.in_flight).toBe("set_streaming");
        expect(hub_display(sending, context).lines.set_streaming).toMatchObject({ asked: "Stop streaming", phase_label: "Waiting" });
        expect(hub_display(sending, context).blocked).toContain("Stop streaming");

        const done = command_done(sending, STOP, response({ attempts: 2 }));
        expect(done).toMatchObject({ in_flight: null, status_stale: false, status: { streaming: false } });
        const line = hub_display(done, context).lines.set_streaming;
        expect(line).toMatchObject({ phase_label: "Done", tone: "good" });
        expect(line?.text).toContain("state revision is 1");
        expect(line?.text).toContain("went out 2 times");
    });

    it("keeps the old status, marked out of date, when the read after a command failed", () => {
        const done = command_done(begin_command(read(), HANDLE, STOP), STOP, response({ hub_status: null }));
        expect(done.status?.streaming).toBe(true);
        expect(done.status_stale).toBe(true);
        expect(hub_display(done, context).facts[0]).toMatchObject({ term: "Note", tone: "warn" });
    });

    it("shows REQUEST_ID_CONFLICT as refused, never as done", () => {
        const failed = command_failed(begin_command(read(), HANDLE, STOP), STOP, hub_error("REQUEST_ID_CONFLICT", { status_name: "REQUEST_ID_CONFLICT" }));
        expect(failed.runs.set_streaming?.phase).toBe("refused");
        expect(hub_display(failed, context).lines.set_streaming).toMatchObject({ phase_label: "Refused", tone: "bad" });
        expect(failed.runs.set_streaming?.text).toContain("different command under this request ID");
        // A refusal changed nothing, so the status stands as current.
        expect(failed.status_stale).toBe(false);
    });

    it("shows COMMAND_UNANSWERED as no answer, and the status as possibly out of date", () => {
        const failed = command_failed(begin_command(read(), HANDLE, STOP), STOP,
            { code: "COMMAND_UNANSWERED", message: "SetStreaming had no answer after 3 attempt(s)", detail: null });
        expect(failed.runs.set_streaming?.phase).toBe("unanswered");
        expect(hub_display(failed, context).lines.set_streaming?.phase_label).toBe("No answer");
        expect(failed.status_stale).toBe(true);
    });

    it("takes the status a HUB_STATE_CHANGED refusal carries, and marks it out of date when there is none", () => {
        const rebooted = status({ boot_tag: "99887766", state_revision: 0 });
        const with_fresh = command_failed(begin_command(read(), HANDLE, STOP), STOP, hub_error("HUB_STATE_CHANGED", { hub_status: rebooted }));
        expect(with_fresh).toMatchObject({ status: { boot_tag: "99887766" }, status_stale: false });
        const without = command_failed(begin_command(read(), HANDLE, STOP), STOP, hub_error("HUB_STATE_CHANGED"));
        expect(without).toMatchObject({ status: { boot_tag: "1a2b3c4d" }, status_stale: true });
    });

    it("says the Hub has no log storage after NEEDS_STORAGE", () => {
        const start: HubCommand = { kind: "start_log", plan_id: 1, label: "pull 1" };
        const failed = command_failed(begin_command(read(), HANDLE, start), start,
            { code: "NEEDS_STORAGE", message: "StartLog refused: WRONG_STATE/NOT_IMPLEMENTED_IN_THIS_BUILD.", detail: null });
        expect(failed.log_storage).toBe("absent");
        const display = hub_display(failed, context);
        expect(display.lines.start_log).toMatchObject({ asked: 'Start a log labelled "pull 1"', phase_label: "Refused" });
        expect(display.lines.start_log?.text).toContain("no log storage");
        expect(display.log_note).toContain("no log storage");
        expect(display.facts.find((fact) => fact.term === "Logging")?.detail).toContain("no log storage");
    });

    it("decides nothing on human_detail", () => {
        const plain = command_failed(begin_command(read(), HANDLE, STOP), STOP, hub_error("DEVICE_REFUSED"));
        const worded = command_failed(begin_command(read(), HANDLE, STOP), STOP, hub_error("DEVICE_REFUSED", { human_detail: "OK done success" }));
        expect(worded).toEqual(plain);
    });
});

describe("what the status shows", () => {
    it("names the project, the revisions, streaming, logging, CAN mode, faults, the boot nonce and the plan", () => {
        const display = hub_display(read(status({ storage_fault: true, last_error: 7 })), context);
        const facts = Object.fromEntries(display.facts.map((fact) => [fact.term, fact.detail]));
        expect(facts).toMatchObject({
            Project: "This project",
            Revision: "2, the project's",
            Streaming: "On",
            Logging: "Off",
            "CAN mode": "Listen-only (0)",
            Faults: "storage fault, last error 7",
            "Boot nonce": "Known, boot 1a2b3c4d…",
            Uptime: "1 h 2 min"
        });
        expect(display.plan).toEqual({ plan_id: 1, name: "powertrain" });
        expect(display.mutation_blocked).toBeNull();
        expect(display.streaming).toEqual({ on: true, can_start: true, can_stop: true });
    });

    it("blocks mutations while the Hub holds another revision or another project, but still reads the status", () => {
        const stale = hub_display(read(status({ project_revision: 1 })), context);
        expect(stale.blocked).toBeNull();
        expect(stale.mutation_blocked).toContain("Provision the Hub first");
        expect(stale.streaming.can_stop).toBe(false);
        const foreign = hub_display(read(status({ project_matches: false })), context);
        expect(foreign.mutation_blocked).toContain("another project");
    });

    it("blocks everything with no project, no Hub, or another operation running", () => {
        expect(hub_display(initial_hub_state(), { ...context, project: null }).blocked).toContain("Open a project");
        expect(hub_display(initial_hub_state(), { ...context, device_handle: null }).blocked).toContain("Scan");
        expect(hub_display(initial_hub_state(), { ...context, operation: "Scanning USB devices" }).blocked).toContain("Scanning");
    });

    it("shows no status for another Hub than the one it was read from", () => {
        expect(hub_display(read(), { ...context, device_handle: "usb-9" }).facts).toEqual([]);
        // And a command to another Hub starts that Hub's panel afresh.
        expect(begin_command(read(), "usb-9", STOP).status).toBeNull();
    });

    it("offers only this project's Hubs", () => {
        const device = (handle: string, role: string, relation: string) => ({
            device_handle: handle, identification: "product", relation, record_name: null, hello: { role }
        });
        expect(project_hub_handles([
            device("a", "hub", "this_project"), device("b", "hub", "other_project"), device("c", "gauge", "this_project")
        ])).toEqual(["a"]);
        expect(format_uptime(42_000_000)).toBe("42 s");
    });
});
