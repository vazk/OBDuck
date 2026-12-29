// The renderer's Console logic: projects, discovery, the provisioning wizard and the live view,
// over the typed IPC bridge and nothing else.
//
// It holds one state object and tells its listener after every change; the view draws that
// state and calls back here. It has no DOM and no serial access, and it never sees a key: the
// bridge carries public project data, device identity and progress text only. Tests drive it
// against a fake `ConsoleBridge`.
//
// Rules it keeps, whatever the view offers:
//
//   - A device is named only by the `device_handle` of the latest discovery. A handle from an
//     earlier one is refused here, before any call, with the same words the main process would
//     use; a new discovery replaces every handle the renderer holds.
//   - Gauges first, Hub last: the Hub is refused while `hub_blocked_reason` says so.
//   - Provisioning asks nothing about a pending transaction on the device. The main process
//     resumes the record's own and aborts any other, since only one Console has the project
//     open (D-088).
//   - `NEEDS_MIGRATION` asks the operator, and only a yes calls `project_migrate`.
//   - Every failure becomes a notice in words with the main process's message beside it. None
//     is swallowed.
//   - Live events can arrive before `live_start` answers (the main process says `connecting`
//     and `live` while starting), so they are held until the answer names the view.
//   - Hub commands go one at a time, only to a Hub of the latest discovery, and each shows its
//     in-flight, done or refused state (`hub_model.ts`). A refusal is never shown as done.
//   - A recording (D-095) starts only on the running live view, when it is live, one at a time;
//     one recording request goes at a time; a recording that stops for any reason but the
//     operator says why in a notice (`recording_model.ts`).
//   - A layout (D-094) goes to an attached Gauge named by its stable device ID, never a handle or
//     a port, with or without a project. The Install dialog looks for Gauges every few seconds
//     with the existing discovery, quietly. Install sends only a plan the desk accepted from the
//     document as it is now, or resumes an install the Gauge may still stage; one request to a
//     Gauge goes at a time, and Cancel is offered while an install runs
//     (`display_install_model.ts`).

import type {
    ConsoleBridge,
    ConsoleEvent,
    DeviceRoleName,
    DiscoveredDevice,
    DisplayDocument,
    HubCommand,
    IpcError,
    IpcErrorCode,
    IpcMethod,
    IpcMethodResult,
    IpcRequest,
    ProjectSummary,
    RecordingStatus
} from "../ipc/console_ipc";
import { brightness_from_input } from "./brightness_model";
import { describe_device } from "./device_view";
import { describe_ipc_error, rejected_call_error } from "./error_wording";
import { auto_dismiss_ms, MAX_VISIBLE_NOTICES, with_recent } from "./notice_model";
import type { Notice, NoticeTone } from "./notice_model";
import {
    auto_selected_gauge,
    display_gauges,
    document_noted,
    IDENTIFY_DURATION_MS,
    initial_display_state,
    install_progress_applied,
    install_target,
    previous_layout
} from "./display_install_model";
import type { DisplayPanelState, DisplayRequest } from "./display_install_model";
import { begin_command, command_done, command_failed, initial_hub_state, status_read } from "./hub_model";
import type { HubPanelState } from "./hub_model";
import { apply_live_event, begin_live, is_live_active } from "./live_model";
import type { LiveViewState } from "./live_model";
import { describe_project_change, display_name, hub_blocked_reason } from "./provision_wizard";
import { initial_recording_state, is_recording, MAX_MARKER_LENGTH, recording_reported, STOP_REASON_WORDS } from "./recording_model";
import type { RecordingPanelState, RecordingRequest } from "./recording_model";
import type { ProjectChange, ProjectChangeKind } from "./provision_wizard";

export type ConsoleClient = Pick<ConsoleBridge, "api" | "on_event">;

export type { Notice, NoticeTone } from "./notice_model";

/** What holds a notice still: the pointer over it, or keyboard focus in it. */
export type NoticeHold = "hover" | "focus";

export interface ProvisionRun {
    device_handle: string;
    role: DeviceRoleName;
    name: string;
    lines: string[];
    phase: "running" | "done" | "failed";
}

export interface DiscoveryState {
    /** Counts completed discoveries; a handle is valid only within the latest. */
    generation: number;
    devices: DiscoveredDevice[];
    include_unknown_vendors: boolean;
}

export interface ConsoleState {
    project: ProjectSummary | null;
    /** The one project, discovery or provisioning operation in flight, in words. */
    operation: string | null;
    discovery: DiscoveryState;
    provisioning: ProvisionRun | null;
    last_change: ProjectChange | null;
    live: LiveViewState | null;
    hub: HubPanelState;
    recording: RecordingPanelState;
    /** Display Studio's Install dialog. */
    display: DisplayPanelState;
    /** The notices showing, newest first. */
    notices: Notice[];
    /** Notices that went, by themselves or by Dismiss, newest first (`MAX_RECENT_NOTICES`). */
    recent_notices: Notice[];
}

export interface ConsoleControllerOptions {
    client: ConsoleClient;
    /** Asks the operator a yes-or-no question. */
    confirm: (question: string) => boolean | Promise<boolean>;
    /** The renderer's monotonic clock, ms: when a live event arrived. `performance.now` unless given. */
    now_ms?: () => number;
}

export const MAX_NOTICES = 12;
export const MAX_PROGRESS_LINES = 400;
export const MIN_LIVE_HZ = 1;
export const MAX_LIVE_HZ = 50;
export const MIN_ESPNOW_CHANNEL = 1;
export const MAX_ESPNOW_CHANNEL = 11;
export const MAX_NAME_LENGTH = 64;

const local_error = (code: IpcErrorCode, message: string): IpcError => ({ code, message, detail: null });

export const initial_console_state = (): ConsoleState => ({
    project: null,
    operation: null,
    discovery: { generation: 0, devices: [], include_unknown_vendors: false },
    provisioning: null,
    last_change: null,
    live: null,
    hub: initial_hub_state(),
    recording: initial_recording_state(),
    display: initial_display_state(),
    notices: [],
    recent_notices: []
});

export class ConsoleController {
    readonly #client: ConsoleClient;
    readonly #confirm: ConsoleControllerOptions["confirm"];
    #state: ConsoleState = initial_console_state();
    #listeners = new Set<(state: ConsoleState) => void>();
    #next_notice = 1;
    /** Live events that arrived while `live_start` had not yet answered, with when. */
    #early_live_events: { event: ConsoleEvent; at_ms: number }[] = [];
    readonly #now_ms: () => number;
    #unsubscribe: (() => void) | null = null;
    /** The Install dialog's discovery is in flight. */
    #install_polling = false;
    /** Each showing notice's countdown and what holds it still. */
    #notice_clocks = new Map<number, { timer: ReturnType<typeof setTimeout> | null; hover: boolean; focus: boolean }>();

    constructor(options: ConsoleControllerOptions) {
        this.#client = options.client;
        this.#confirm = options.confirm;
        this.#now_ms = options.now_ms ?? (() => performance.now());
    }

    /** The clock live events are timed by, for the window to judge their silence by. */
    now_ms(): number {
        return this.#now_ms();
    }

    get state(): ConsoleState {
        return this.#state;
    }

    subscribe(listener: (state: ConsoleState) => void): () => void {
        this.#listeners.add(listener);
        return () => {
            this.#listeners.delete(listener);
        };
    }

    /** Listens for main-process events and reads the project the main process holds open. */
    async initialize(): Promise<void> {
        if (this.#unsubscribe === null) {
            this.#unsubscribe = this.#client.on_event((event) => {
                this.handle_event(event);
            });
        }
        const result = await this.#call("project_get", {});
        if (result.ok) {
            this.#set({ project: result.value });
            if (result.value !== null) {
                // A recording may be running from before the window was reloaded.
                await this.refresh_recordings();
            }
        } else {
            this.#error(result.error);
        }
    }

    dispose(): void {
        this.#unsubscribe?.();
        this.#unsubscribe = null;
        for (const clock of this.#notice_clocks.values()) {
            if (clock.timer !== null) {
                clearTimeout(clock.timer);
            }
        }
        this.#notice_clocks.clear();
    }

    /** The operator dismissed a notice; it is kept in the recent messages. */
    dismiss_notice(id: number): void {
        const gone = this.#state.notices.filter((notice) => notice.id === id);
        if (gone.length === 0) {
            return;
        }
        this.#set({
            notices: this.#state.notices.filter((notice) => notice.id !== id),
            recent_notices: with_recent(this.#state.recent_notices, gone)
        });
        this.#sync_notice_clocks();
    }

    /** The pointer entered or left a notice, or focus moved into or out of it. A held notice
     * does not count down; once nothing holds it, its count starts again from the full time. */
    hold_notice(id: number, hold: NoticeHold, held: boolean): void {
        const clock = this.#notice_clocks.get(id);
        if (clock === undefined) {
            return;
        }
        clock[hold] = held;
        if (clock.timer !== null) {
            clearTimeout(clock.timer);
            clock.timer = null;
        }
        this.#sync_notice_clocks();
    }

    // --- projects ------------------------------------------------------------------------------

    async choose_directory(purpose: "create" | "open"): Promise<string | null> {
        const result = await this.#call("choose_directory", { purpose });
        if (!result.ok) {
            this.#error(result.error);
            return null;
        }
        return result.value;
    }

    async create_project(directory: string, name: string, espnow_channel: number): Promise<boolean> {
        const trimmed = name.trim();
        if (directory.trim() === "") {
            this.#notice("warn", "Choose a folder for the project", "The new project needs an empty folder outside any repository.");
            return false;
        }
        if (trimmed.length === 0 || trimmed.length > MAX_NAME_LENGTH) {
            this.#notice("warn", "Name the project", `A project name is 1 to ${String(MAX_NAME_LENGTH)} characters.`);
            return false;
        }
        if (!Number.isInteger(espnow_channel) || espnow_channel < MIN_ESPNOW_CHANNEL || espnow_channel > MAX_ESPNOW_CHANNEL) {
            this.#notice("warn", "Choose an ESP-NOW channel",
                `The channel is ${String(MIN_ESPNOW_CHANNEL)} to ${String(MAX_ESPNOW_CHANNEL)}.`);
            return false;
        }
        return this.#exclusive("Creating the project", async () => {
            const result = await this.#call("project_create", { directory: directory.trim(), name: trimmed, espnow_channel });
            if (!result.ok) {
                this.#error(result.error);
                return false;
            }
            this.#project_replaced(result.value);
            this.#notice("success", `Created ${result.value.name}`,
                `Revision ${String(result.value.project_revision)}. The Hub's ID is reserved; provision the Gauges first.`);
            return true;
        });
    }

    async open_project(directory: string): Promise<boolean> {
        if (directory.trim() === "") {
            this.#notice("warn", "Choose a project folder", "Choose the folder that holds project.json.");
            return false;
        }
        return this.#exclusive("Opening the project", async () => {
            const result = await this.#call("project_open", { directory });
            if (result.ok) {
                this.#project_replaced(result.value);
                this.#notice("success", `Opened ${result.value.name}`, `Revision ${String(result.value.project_revision)}.`);
                return true;
            }
            if (result.error.code !== "NEEDS_MIGRATION") {
                this.#error(result.error);
                return false;
            }
            const agreed = await this.#confirm(
                "This project's keys are still in the bench tool's 0600 file. " +
                    "Move them into the OS-protected store and open the project? The bench file is no longer used afterwards."
            );
            if (!agreed) {
                this.#error(result.error);
                return false;
            }
            const migrated = await this.#call("project_migrate", { directory });
            if (!migrated.ok) {
                this.#error(migrated.error);
                return false;
            }
            this.#project_replaced(migrated.value.project);
            this.#notice("success", `Opened ${migrated.value.project.name}`,
                `Moved ${String(migrated.value.keys_moved)} key${migrated.value.keys_moved === 1 ? "" : "s"} from the bench file ` +
                    `(format ${String(migrated.value.from_version)}) into the OS-protected store.`);
            return true;
        });
    }

    async close_project(): Promise<boolean> {
        return this.#exclusive("Closing the project", async () => {
            const result = await this.#call("project_close", {});
            if (!result.ok) {
                this.#error(result.error);
                return false;
            }
            this.#project_replaced(null);
            return true;
        });
    }

    async add_gauge(name: string): Promise<boolean> {
        return this.#change("add_gauge", name, "project_add_gauge");
    }

    async add_bridge(name: string): Promise<boolean> {
        return this.#change("add_bridge", name, "project_add_bridge");
    }

    async replace_gauge(name: string): Promise<boolean> {
        const agreed = await this.#confirm(
            `Replace Gauge ${name} with a new unit? It gets a new ID, pair root and address; ` +
                "the outgoing unit is no longer this record; to use it again, erase its provisioning partitions (prov_a, prov_b, prov_stage) with esptool, never all of flash: NVS holds the radio epoch. " +
                "The broadcast key is rotated, so every device needs provisioning."
        );
        return agreed && this.#change("replace_gauge", name, "project_replace_gauge");
    }

    async remove_device(name: string): Promise<boolean> {
        const agreed = await this.#confirm(
            `Remove ${name} from the project? The broadcast key is rotated, so every remaining device needs provisioning.`
        );
        return agreed && this.#change("remove_device", name, "project_remove_device");
    }

    /**
     * Sets the project's display brightness from what the operator typed, or unsets it with null
     * (D-101). A level outside 20 to 100 % is refused here, before any call.
     */
    async set_display_brightness(input: string | null): Promise<boolean> {
        if (this.#state.project === null) {
            this.#error(local_error("NO_PROJECT_OPEN", "open or create a project first"));
            return false;
        }
        let brightness_percent: number | null = null;
        if (input !== null) {
            const parsed = brightness_from_input(input);
            if (!parsed.ok) {
                this.#notice("warn", "Choose a brightness from 20 to 100 %", parsed.message);
                return false;
            }
            brightness_percent = parsed.percent;
        }
        return this.#exclusive("Changing the project", async () => {
            const result = await this.#call("project_set_display_brightness", { brightness_percent });
            if (!result.ok) {
                this.#error(result.error);
                return false;
            }
            this.#set({ project: result.value });
            this.#notice("info",
                brightness_percent === null ? "Gauge brightness unset" : `Gauge brightness ${String(brightness_percent)} %`,
                brightness_percent === null
                    ? "Each Gauge goes back to its built-in level at its next layout install."
                    : "Every Gauge takes it at its next layout install.");
            return true;
        });
    }

    // --- devices -------------------------------------------------------------------------------

    set_include_unknown_vendors(include: boolean): void {
        this.#set({ discovery: { ...this.#state.discovery, include_unknown_vendors: include } });
    }

    /** Whether the renderer may name this device: only a handle from the latest discovery. */
    is_current_handle(device_handle: string): boolean {
        return this.#state.discovery.devices.some((device) => device.device_handle === device_handle);
    }

    async discover(): Promise<boolean> {
        return this.#exclusive("Scanning USB devices", () => this.#discover());
    }

    async provision(device_handle: string, role: DeviceRoleName, name: string): Promise<boolean> {
        if (this.#state.operation !== null) {
            this.#notice("warn", "Wait for the current operation", `${this.#state.operation} is still running.`);
            return false;
        }
        const project = this.#state.project;
        if (project === null) {
            this.#error(local_error("NO_PROJECT_OPEN", "open or create a project first"));
            return false;
        }
        if (!this.is_current_handle(device_handle)) {
            this.#error(local_error("UNKNOWN_DEVICE_HANDLE", `${device_handle} is not from the last discovery; discover again`));
            return false;
        }
        if (role === "hub") {
            const blocked = hub_blocked_reason(project);
            if (blocked !== null) {
                this.#notice("warn", "The Hub is provisioned last", blocked);
                return false;
            }
        }
        const title = role === "hub" ? "the Hub" : name;
        return this.#exclusive(`Provisioning ${title}`, async () => {
            this.#set({ provisioning: { device_handle, role, name, lines: [], phase: "running" } });
            const result = await this.#call("device_provision", { device_handle, role, name });
            if (result.ok) {
                this.#finish_provisioning("done");
                const value = result.value;
                this.#set({ project: value.project });
                this.#notice("success", `Provisioned ${display_name(value.device)}`,
                    `It holds revision ${String(value.revision)}` +
                        (value.resumed ? ", resumed from an earlier transfer" : "") +
                        (value.reconnects > 0 ? `, after ${String(value.reconnects)} reconnect(s)` : "") + ".");
                // Its identity changed, so the last discovery's description of it is stale.
                await this.#discover();
                return true;
            }
            this.#finish_provisioning("failed");
            this.#error(result.error);
            // A refusal can change what the project wrote down (a spent transaction ID).
            await this.#refresh_project();
            return false;
        });
    }

    // --- live view -----------------------------------------------------------------------------

    async start_live(device_handle: string, requested_hz: number): Promise<boolean> {
        if (is_live_active(this.#state.live)) {
            this.#notice("warn", "A live view is already running", "Stop it before starting another.");
            return false;
        }
        if (!Number.isInteger(requested_hz) || requested_hz < MIN_LIVE_HZ || requested_hz > MAX_LIVE_HZ) {
            this.#notice("warn", "Choose a rate", `The live rate is ${String(MIN_LIVE_HZ)} to ${String(MAX_LIVE_HZ)} Hz.`);
            return false;
        }
        const device = this.#state.discovery.devices.find((candidate) => candidate.device_handle === device_handle);
        if (device === undefined) {
            this.#error(local_error("UNKNOWN_DEVICE_HANDLE", `${device_handle} is not from the last discovery; discover again`));
            return false;
        }
        const label = device.record_name === null ? describe_device(device).title : `${describe_device(device).title} ${device.record_name}`;
        this.#early_live_events = [];
        this.#set({ live: begin_live(device_handle, label, requested_hz) });
        const result = await this.#call("live_start", { device_handle, requested_hz });
        const live = this.#state.live;
        if (live === null) {
            return false;
        }
        if (!result.ok) {
            this.#early_live_events = [];
            this.#set({ live: { ...live, phase: "failed", message: describe_ipc_error(result.error).title } });
            this.#error(result.error);
            return false;
        }
        let started: LiveViewState = { ...live, live_id: result.value.live_id };
        for (const early of this.#early_live_events) {
            started = apply_live_event(started, early.event, early.at_ms);
        }
        this.#early_live_events = [];
        this.#set({ live: started });
        return true;
    }

    async stop_live(): Promise<boolean> {
        const live = this.#state.live;
        if (live === null || live.live_id === null || !is_live_active(live)) {
            return false;
        }
        const result = await this.#call("live_stop", { live_id: live.live_id });
        if (!result.ok) {
            this.#error(result.error);
            return false;
        }
        const current = this.#state.live;
        if (current !== null && current.live_id === live.live_id) {
            this.#set({ live: { ...current, phase: "stopped", message: null } });
        }
        return true;
    }

    // --- Hub commands (MVP step 7) -------------------------------------------------------------

    /** Reads the Hub's status: a zero-nonce GetStatus, which also teaches the main process the boot nonce. */
    async read_hub_status(device_handle: string): Promise<boolean> {
        if (!this.#hub_may_send(device_handle)) {
            return false;
        }
        this.#set({ hub: begin_command(this.#state.hub, device_handle, { kind: "get_status" }) });
        const result = await this.#call("hub_get_status", { device_handle });
        if (result.ok) {
            this.#set({ hub: status_read(this.#state.hub, result.value) });
            return true;
        }
        this.#set({ hub: command_failed(this.#state.hub, { kind: "get_status" }, result.error) });
        this.#error(result.error);
        return false;
    }

    /** One command of step 7's operation set. The main process draws its request ID and nonce. */
    async hub_command(device_handle: string, command: HubCommand): Promise<boolean> {
        if (!this.#hub_may_send(device_handle)) {
            return false;
        }
        this.#set({ hub: begin_command(this.#state.hub, device_handle, command) });
        const result = await this.#call("hub_execute_command", { device_handle, command });
        if (result.ok) {
            this.#set({ hub: command_done(this.#state.hub, command, result.value) });
            return true;
        }
        this.#set({ hub: command_failed(this.#state.hub, command, result.error) });
        this.#error(result.error);
        return false;
    }

    #hub_may_send(device_handle: string): boolean {
        if (this.#state.project === null) {
            this.#error(local_error("NO_PROJECT_OPEN", "open or create a project first"));
            return false;
        }
        if (this.#state.hub.in_flight !== null) {
            this.#notice("warn", "Wait for the Hub's answer", "One Hub command at a time: the last one has not been answered yet.");
            return false;
        }
        if (!this.is_current_handle(device_handle)) {
            this.#error(local_error("UNKNOWN_DEVICE_HANDLE", `${device_handle} is not from the last discovery; discover again`));
            return false;
        }
        return true;
    }

    // --- recordings (MVP step 8, D-095) --------------------------------------------------------

    /** Records the running live view: every event it receives, written in the main process. */
    async start_recording(): Promise<boolean> {
        const live = this.#state.live;
        if (this.#state.project === null) {
            this.#error(local_error("NO_PROJECT_OPEN", "open or create a project first"));
            return false;
        }
        if (is_recording(this.#state.recording)) {
            this.#notice("warn", "A recording is running", "One at a time. Stop it before starting another.");
            return false;
        }
        if (live === null || live.live_id === null || live.phase !== "live") {
            this.#error(local_error("NO_LIVE_VIEW", "start a live view of the Hub or a Bridge, and record once it is live"));
            return false;
        }
        const live_id = live.live_id;
        return this.#recording_request("start", async () => {
            const result = await this.#call("recording_start", { live_id });
            if (!result.ok) {
                this.#error(result.error);
                return false;
            }
            this.#recording_status(result.value);
            await this.#list_recordings();
            return true;
        });
    }

    async stop_recording(): Promise<boolean> {
        const current = this.#state.recording.current;
        if (current === null || current.state !== "recording") {
            return false;
        }
        return this.#recording_request("stop", async () => {
            const result = await this.#call("recording_stop", { recording_id: current.recording_id });
            if (!result.ok) {
                this.#error(result.error);
                // It may have stopped on its own meanwhile; the list says what is on disk.
                await this.#list_recordings();
                return false;
            }
            this.#recording_status(result.value);
            await this.#list_recordings();
            return true;
        });
    }

    async mark_recording(label: string): Promise<boolean> {
        const current = this.#state.recording.current;
        if (current === null || current.state !== "recording") {
            this.#notice("warn", "No recording is running", "A marker goes into the running recording; start one first.");
            return false;
        }
        const trimmed = label.trim();
        if (trimmed.length === 0 || trimmed.length > MAX_MARKER_LENGTH) {
            this.#notice("warn", "Write the marker", `A marker is 1 to ${String(MAX_MARKER_LENGTH)} characters.`);
            return false;
        }
        return this.#recording_request("mark", async () => {
            const result = await this.#call("recording_mark", { recording_id: current.recording_id, label: trimmed });
            if (!result.ok) {
                this.#error(result.error);
                return false;
            }
            this.#recording_status(result.value);
            return true;
        });
    }

    async refresh_recordings(): Promise<boolean> {
        if (this.#state.project === null) {
            return false;
        }
        return this.#recording_request("list", () => this.#list_recordings());
    }

    async export_recording(recording_id: string): Promise<boolean> {
        if (this.#state.project === null) {
            this.#error(local_error("NO_PROJECT_OPEN", "open or create a project first"));
            return false;
        }
        return this.#recording_request("export", async () => {
            const result = await this.#call("recording_export", { recording_id });
            if (!result.ok) {
                this.#error(result.error);
                return false;
            }
            const exported = result.value;
            this.#set({ recording: { ...this.#state.recording, last_export: exported } });
            this.#notice("success", `Exported ${recording_id}`,
                `${String(exported.rows)} rows, ${String(exported.columns)} columns, to ${exported.csv_path}.` +
                    (exported.ended ? "" : " The recording has no end record: it was cut short.") +
                    (exported.torn_tail ? " Its torn last line was left out." : "") +
                    (exported.corrupt_lines === 0
                        ? ""
                        : ` ${String(exported.corrupt_lines)} corrupt line(s) did not read and were left out.`));
            return true;
        });
    }

    // --- layouts on a Gauge (MVP step 7b, D-094) -----------------------------------------------

    /** Opens the Install dialog for this document and looks for Gauges at once. The view calls
     * `poll_install_gauges` every `INSTALL_POLL_MS` while it stays open. */
    async open_install(document: DisplayDocument): Promise<void> {
        const display = this.#state.display;
        // A finished install's result belongs to the last opening; a running one is kept.
        const running = display.install?.state === "running";
        this.#set_display({
            ...display,
            dialog_open: true,
            error: null,
            install: running ? display.install : null,
            // The document may have changed since the dialog was last open: compile it again.
            plan: running ? display.plan : null,
            planned_document: running ? display.planned_document : null,
            plan_stale: false
        });
        await this.poll_install_gauges(document, true);
    }

    /** Closes the Install dialog. Not while an install runs: it is cancelled first. */
    close_install(): boolean {
        if (this.#state.display.install?.state === "running") {
            this.#notice("warn", "An install is running", "Wait for it to finish, or cancel it, before closing.");
            return false;
        }
        this.#set_display({ ...this.#state.display, dialog_open: false });
        return true;
    }

    /**
     * Looks for Gauges on the serial ports with the existing discovery, quietly: no operation is
     * shown and a failure is not raised as a notice, since it repeats every few seconds. Chooses
     * the only Gauge attached, keeps the operator's choice while it stays attached, and reads and
     * compiles for a Gauge newly chosen. Skipped while another request or operation runs.
     */
    async poll_install_gauges(document: DisplayDocument, force = false): Promise<void> {
        const display = this.#state.display;
        if (!display.dialog_open || this.#install_polling || this.#state.operation !== null ||
            display.in_flight !== null || display.install?.state === "running") {
            return;
        }
        this.#install_polling = true;
        try {
            const include_unknown_vendors = this.#state.discovery.include_unknown_vendors;
            const result = await this.#call("devices_discover", { include_unknown_vendors });
            if (!result.ok || !this.#state.display.dialog_open) {
                return;
            }
            this.#set({
                discovery: {
                    generation: this.#state.discovery.generation + 1,
                    devices: result.value,
                    include_unknown_vendors: this.#state.discovery.include_unknown_vendors
                }
            });
        } finally {
            this.#install_polling = false;
        }
        const now = this.#state.display;
        if (now.in_flight !== null || now.install?.state === "running") {
            return;
        }
        const chosen = auto_selected_gauge(now.device_id_hex, display_gauges(this.#state.project, this.#state.discovery.devices));
        if (chosen !== now.device_id_hex) {
            this.#set_display({ ...initial_display_state(), dialog_open: true, device_id_hex: chosen });
            if (chosen !== null) {
                await this.#prepare_install(chosen, document);
            }
            return;
        }
        if (chosen !== null && (force || (now.status === null && now.error === null))) {
            await this.#prepare_install(chosen, document);
        }
    }

    /** Chooses the Gauge to work on, by its stable device ID. With a document, as the Install
     * dialog does, it also reads what the Gauge runs and compiles the document for it. */
    choose_display_gauge(device_id_hex: string | null, document: DisplayDocument | null = null): void {
        const display = this.#state.display;
        if (display.install?.state === "running") {
            if (display.device_id_hex !== device_id_hex) {
                this.#notice("warn", "An install is running", "Wait for it to finish, or cancel it, before choosing another Gauge.");
            }
            return;
        }
        if (display.device_id_hex !== device_id_hex) {
            this.#set_display({ ...initial_display_state(), dialog_open: display.dialog_open, device_id_hex });
        }
        if (device_id_hex !== null && document !== null) {
            void this.#prepare_install(device_id_hex, document);
        }
    }

    /** Reads what the Gauge runs, then compiles the document for it. A failure is kept for the
     * dialog, in words, and raised once as a notice. */
    async #prepare_install(device_id_hex: string, document: DisplayDocument): Promise<void> {
        if (this.#state.display.in_flight !== null) {
            return;
        }
        this.#set_display({ ...this.#state.display, error: null });
        const read = await this.#display_request("status", () => this.#read_display_status(device_id_hex));
        if (!read || this.#state.display.device_id_hex !== device_id_hex) {
            return;
        }
        await this.plan_display_install(document);
    }

    /** The editor's document changed: a plan compiled from another document is stale. */
    note_display_document(document: DisplayDocument): void {
        const next = document_noted(this.#state.display, JSON.stringify(document));
        if (next !== this.#state.display) {
            this.#set_display(next);
        }
    }

    /** Compiles the editor's document for the chosen Gauge and shows the desk's judgement. */
    async plan_display_install(document: DisplayDocument): Promise<boolean> {
        const device_id_hex = this.#display_gauge();
        if (device_id_hex === null) {
            return false;
        }
        const document_json = JSON.stringify(document);
        return this.#display_request("plan", async () => {
            const result = await this.#call("display_install_plan", { device_id_hex, document });
            if (!result.ok) {
                this.#set_display({ ...this.#state.display, error: describe_ipc_error(result.error) });
                this.#error(result.error);
                return false;
            }
            this.#set_display({ ...this.#state.display, plan: result.value, planned_document: document_json, plan_stale: false });
            return result.value.ok;
        });
    }

    /** Reads what the chosen Gauge shows. */
    async read_display_status(): Promise<boolean> {
        const device_id_hex = this.#display_gauge();
        if (device_id_hex === null) {
            return false;
        }
        return this.#display_request("status", () => this.#read_display_status(device_id_hex));
    }

    /** The chosen Gauge shows its identify screen for ten seconds. */
    async identify_display(): Promise<boolean> {
        const device_id_hex = this.#display_gauge();
        if (device_id_hex === null) {
            return false;
        }
        return this.#display_request("identify", async () => {
            const result = await this.#call("display_identify", { device_id_hex, duration_ms: IDENTIFY_DURATION_MS });
            if (!result.ok) {
                this.#error(result.error);
                return false;
            }
            this.#set_display({ ...this.#state.display, identified: { shown_id: result.value.shown_id, duration_ms: result.value.duration_ms } });
            this.#notice("info", "Identifying the Gauge",
                `For ${String(Math.round(result.value.duration_ms / 1000))} s the Gauge shows IDENTIFY and ${result.value.shown_id}, the start of its stable ID.`);
            return true;
        });
    }

    /** An attached Gauge, by the handle the last scan gave it, shows its identify screen for ten
     * seconds: how an operator tells which unit is which before it is provisioned. */
    async identify_unit(device_handle: string): Promise<boolean> {
        return this.#display_request("identify", async () => {
            const result = await this.#call("display_identify", { device_handle, duration_ms: IDENTIFY_DURATION_MS });
            if (!result.ok) {
                this.#error(result.error);
                return false;
            }
            const what = result.value.device_id_hex === "" ? "the end of its factory MAC" : "the start of its stable ID";
            this.#notice("info", "Identifying the Gauge",
                `For ${String(Math.round(result.value.duration_ms / 1000))} s the Gauge shows IDENTIFY and ${result.value.shown_id}, ${what}.`);
            return true;
        });
    }

    /** Installs the accepted plan, or resumes the install the Gauge may still stage. */
    async install_display(): Promise<boolean> {
        const target = install_target(this.#state.display);
        if (target === null) {
            this.#notice("warn", "Compile the layout first", "Install sends a layout the desk accepted for this Gauge, compiled from the document as it is now.");
            return false;
        }
        return this.#install_display(target.sha256_hex, target.title);
    }

    /** Rolls back by installing the previous bundle the project, or the Console, keeps (D-094 Q9). */
    async restore_previous_display(): Promise<boolean> {
        const previous = previous_layout(this.#state.display);
        if (previous === null) {
            this.#notice("warn", "No previous layout to go back to", "Every bundle installed from this Console is kept, and none other than the active one is kept for this Gauge.");
            return false;
        }
        return this.#install_display(previous.sha256_hex, previous.document === null ? "the previous layout" : previous.document.name);
    }

    /** Stops the running install. What the Gauge staged is kept, so Resume continues it. */
    async cancel_display_install(): Promise<boolean> {
        const run = this.#state.display.install;
        if (run === null || run.state !== "running" || this.#state.display.cancelling) {
            return false;
        }
        this.#set_display({ ...this.#state.display, cancelling: true });
        const result = await this.#call("display_install_cancel", { device_id_hex: run.device_id_hex });
        this.#set_display({ ...this.#state.display, cancelling: false });
        if (!result.ok) {
            this.#error(result.error);
            return false;
        }
        return result.value.cancelled;
    }

    async #install_display(sha256_hex: string, title: string): Promise<boolean> {
        const device_id_hex = this.#display_gauge();
        if (device_id_hex === null) {
            return false;
        }
        return this.#display_request("install", async () => {
            const total_bytes = this.#state.display.plan?.sha256_hex === sha256_hex ? this.#state.display.plan.encoded_size ?? 0 : 0;
            this.#set_display({
                ...this.#state.display,
                install: {
                    device_id_hex,
                    sha256_hex,
                    title,
                    phase: "connecting",
                    acknowledged_bytes: 0,
                    total_bytes,
                    state: "running",
                    lines: [],
                    error: null,
                    resumed: false,
                    reconnects: 0,
                    commit_sent: false
                }
            });
            const result = await this.#call("display_install", { device_id_hex, sha256_hex });
            const run = this.#state.display.install;
            if (run === null) {
                return false;
            }
            if (!result.ok) {
                const words = describe_ipc_error(result.error);
                this.#set_display({
                    ...this.#state.display,
                    install: {
                        ...run,
                        state: result.error.code === "INSTALL_CANCELLED" ? "cancelled" : "failed",
                        error: words,
                        commit_sent: result.error.detail?.kind === "install_cancelled" && result.error.detail.commit_sent
                    }
                });
                this.#error(result.error);
                return false;
            }
            const value = result.value;
            const state = value.outcome === "committed_unconfirmed" ? "unconfirmed" : value.outcome;
            this.#set_display({
                ...this.#state.display,
                install: { ...run, state, resumed: value.resumed, reconnects: value.reconnects },
                status: value.status ?? this.#state.display.status
            });
            if (value.outcome === "committed_unconfirmed") {
                this.#notice("warn", `${title} is not confirmed`, value.message ?? "The Gauge has not confirmed the commit. Read its status.");
                // The Gauge's own report decides; it may simply still be restarting.
                await this.#read_display_status(device_id_hex);
                return false;
            }
            this.#notice("success", value.outcome === "installed" ? `Installed ${title}` : `${title} was already active`,
                value.outcome === "installed"
                    ? "The Gauge restarted and reports it active." +
                        (value.resumed ? " Resumed from an earlier transfer." : "") +
                        (value.reconnects > 0 ? ` ${String(value.reconnects)} reconnect(s).` : "")
                    : "Nothing was sent.");
            return true;
        });
    }

    async #read_display_status(device_id_hex: string): Promise<boolean> {
        const result = await this.#call("display_status", { device_id_hex });
        if (!result.ok) {
            if (this.#state.display.device_id_hex === device_id_hex) {
                this.#set_display({ ...this.#state.display, error: describe_ipc_error(result.error) });
            }
            this.#error(result.error);
            return false;
        }
        if (this.#state.display.device_id_hex === device_id_hex) {
            this.#set_display({ ...this.#state.display, status: result.value });
        }
        return true;
    }

    /** The chosen Gauge, or null with a notice saying why nothing can be asked of it. No project
     * is needed: the main process names a Gauge outside one by its Hello. */
    #display_gauge(): string | null {
        const device_id_hex = this.#state.display.device_id_hex;
        if (device_id_hex === null) {
            this.#notice("warn", "Choose a Gauge", "Plug a Gauge in over USB, and choose it.");
            return null;
        }
        return device_id_hex;
    }

    async #display_request(request: DisplayRequest, work: () => Promise<boolean>): Promise<boolean> {
        if (this.#state.display.in_flight !== null) {
            this.#notice("warn", "Wait for the Gauge's last request", "One request to a Gauge at a time.");
            return false;
        }
        this.#set_display({ ...this.#state.display, in_flight: request });
        try {
            return await work();
        } finally {
            this.#set_display({ ...this.#state.display, in_flight: null });
        }
    }

    #set_display(display: DisplayPanelState): void {
        this.#set({ display });
    }

    /** One main-process event. Public so a test can deliver one directly. */
    handle_event(event: ConsoleEvent): void {
        if (event.type === "provision_progress") {
            this.#progress(event.device_handle, event.line);
            return;
        }
        if (event.type === "display_install_progress") {
            const next = install_progress_applied(this.#state.display, event);
            if (next !== this.#state.display) {
                this.#set_display(next);
            }
            return;
        }
        if (event.type === "recording_state") {
            this.#recording_status(event.recording);
            return;
        }
        const live = this.#state.live;
        if (live === null) {
            return;
        }
        if (live.live_id === null) {
            if (live.phase === "starting") {
                this.#early_live_events.push({ event, at_ms: this.#now_ms() });
            }
            return;
        }
        const next = apply_live_event(live, event, this.#now_ms());
        if (next !== live) {
            this.#set({ live: next });
            if (next.phase === "failed" && live.phase !== "failed") {
                this.#notice("error", "The live view failed", next.message ?? "It gave up for a reason a retry cannot fix.");
            }
        }
    }

    // --- internals -----------------------------------------------------------------------------

    async #recording_request(request: RecordingRequest, work: () => Promise<boolean>): Promise<boolean> {
        if (this.#state.recording.in_flight !== null) {
            this.#notice("warn", "Wait for the recording's last request", "One recording request at a time.");
            return false;
        }
        this.#set({ recording: { ...this.#state.recording, in_flight: request } });
        try {
            return await work();
        } finally {
            this.#set({ recording: { ...this.#state.recording, in_flight: null } });
        }
    }

    async #list_recordings(): Promise<boolean> {
        const result = await this.#call("recording_list", {});
        if (!result.ok) {
            this.#error(result.error);
            return false;
        }
        let recording: RecordingPanelState = { ...this.#state.recording, recordings: result.value.recordings };
        if (result.value.active !== null) {
            recording = recording_reported(recording, result.value.active);
        }
        this.#set({ recording });
        return true;
    }

    /** A report on a recording: an answer or a `recording_state`. A stop the operator did not
     * ask for is told in a notice, and the list is read again so it shows the finished file. */
    #recording_status(status: RecordingStatus): void {
        const before = this.#state.recording;
        const next = recording_reported(before, status);
        if (next === before) {
            return;
        }
        this.#set({ recording: next });
        const newly_stopped = status.state === "stopped" && before.current?.state === "recording" &&
            before.current.recording_id === status.recording_id;
        if (!newly_stopped) {
            return;
        }
        if (status.stop_reason !== null && status.stop_reason !== "operator") {
            const words = STOP_REASON_WORDS[status.stop_reason];
            this.#notice(status.stop_reason === "storage_error" ? "error" : "warn", `The recording ${words}`,
                `${status.file_name} holds ${String(status.events)} event${status.events === 1 ? "" : "s"}.` +
                    (status.message === null ? "" : ` ${status.message}`));
        }
        if (this.#state.recording.in_flight === null && this.#state.project !== null) {
            void this.refresh_recordings();
        }
    }

    async #call<M extends IpcMethod>(method: M, request: IpcRequest<M>): Promise<IpcMethodResult<M>> {
        try {
            const call = this.#client.api[method] as (request: IpcRequest<M>) => Promise<IpcMethodResult<M>>;
            return await call(request);
        } catch (reason: unknown) {
            return { ok: false, error: rejected_call_error(method, reason) } as IpcMethodResult<M>;
        }
    }

    async #exclusive(operation: string, work: () => Promise<boolean>): Promise<boolean> {
        if (this.#state.operation !== null) {
            this.#notice("warn", "Wait for the current operation", `${this.#state.operation} is still running.`);
            return false;
        }
        this.#set({ operation });
        try {
            return await work();
        } finally {
            this.#set({ operation: null });
        }
    }

    async #discover(): Promise<boolean> {
        const include_unknown_vendors = this.#state.discovery.include_unknown_vendors;
        const result = await this.#call("devices_discover", { include_unknown_vendors });
        if (!result.ok) {
            this.#error(result.error);
            return false;
        }
        // Every handle from the previous discovery is dead now; the list is replaced whole.
        this.#set({
            discovery: {
                generation: this.#state.discovery.generation + 1,
                devices: result.value,
                include_unknown_vendors: this.#state.discovery.include_unknown_vendors
            }
        });
        return true;
    }

    async #change(
        kind: ProjectChangeKind,
        name: string,
        method: "project_add_gauge" | "project_add_bridge" | "project_replace_gauge" | "project_remove_device"
    ): Promise<boolean> {
        const before = this.#state.project;
        if (before === null) {
            this.#error(local_error("NO_PROJECT_OPEN", "open or create a project first"));
            return false;
        }
        const trimmed = name.trim();
        if (trimmed.length === 0 || trimmed.length > MAX_NAME_LENGTH) {
            this.#notice("warn", "Name the device", `A device name is 1 to ${String(MAX_NAME_LENGTH)} printable characters.`);
            return false;
        }
        return this.#exclusive("Changing the project", async () => {
            const result = await this.#call(method, { name: trimmed });
            if (!result.ok) {
                this.#error(result.error);
                return false;
            }
            const change = describe_project_change(kind, trimmed, before, result.value);
            this.#set({ project: result.value, last_change: change });
            this.#notice("info", change.headline,
                change.needing_provisioning.length === 0
                    ? "Nothing needs provisioning."
                    : `Now needing provisioning: ${change.needing_provisioning.join(", ")}.`);
            return true;
        });
    }

    async #refresh_project(): Promise<void> {
        const result = await this.#call("project_get", {});
        if (result.ok) {
            this.#set({ project: result.value });
        } else {
            this.#error(result.error);
        }
    }

    #project_replaced(project: ProjectSummary | null): void {
        // A discovery's relations were judged against the previous project; scan again.
        this.#set({
            project,
            last_change: null,
            provisioning: null,
            hub: initial_hub_state(),
            recording: initial_recording_state(),
            display: initial_display_state(),
            discovery: { ...this.#state.discovery, devices: [] }
        });
        if (project !== null) {
            void this.refresh_recordings();
        }
    }

    #progress(device_handle: string, line: string): void {
        const run = this.#state.provisioning;
        if (run === null || run.device_handle !== device_handle || run.phase !== "running") {
            return;
        }
        const lines = [...run.lines, line].slice(-MAX_PROGRESS_LINES);
        this.#set({ provisioning: { ...run, lines } });
    }

    #finish_provisioning(phase: "done" | "failed"): void {
        const run = this.#state.provisioning;
        if (run !== null) {
            this.#set({ provisioning: { ...run, phase } });
        }
    }

    #error(error: IpcError): void {
        const words = describe_ipc_error(error);
        const tone: NoticeTone = error.code === "NEEDS_MIGRATION" ? "warn" : "error";
        this.#push_notice({ tone, title: words.title, text: words.advice, error: words });
    }

    #notice(tone: NoticeTone, title: string, text: string): void {
        this.#push_notice({ tone, title, text, error: null });
    }

    #push_notice(notice: Omit<Notice, "id" | "awaits_choice"> & { awaits_choice?: boolean }): void {
        const entry: Notice = { awaits_choice: false, ...notice, id: this.#next_notice };
        this.#next_notice += 1;
        const all = [entry, ...this.#state.notices];
        this.#set({
            notices: all.slice(0, MAX_NOTICES),
            recent_notices: with_recent(this.#state.recent_notices, all.slice(MAX_NOTICES))
        });
        this.#sync_notice_clocks();
    }

    /** Counts down each notice the window shows that nothing holds and that does not wait for
     * the operator; stops the count of every other one. */
    #sync_notice_clocks(): void {
        const showing = new Set(this.#state.notices.map((notice) => notice.id));
        for (const [id, clock] of this.#notice_clocks) {
            if (!showing.has(id)) {
                if (clock.timer !== null) {
                    clearTimeout(clock.timer);
                }
                this.#notice_clocks.delete(id);
            }
        }
        this.#state.notices.forEach((notice, index) => {
            let clock = this.#notice_clocks.get(notice.id);
            if (clock === undefined) {
                clock = { timer: null, hover: false, focus: false };
                this.#notice_clocks.set(notice.id, clock);
            }
            const after_ms = auto_dismiss_ms(notice);
            const counting = index < MAX_VISIBLE_NOTICES && !clock.hover && !clock.focus && after_ms !== null;
            if (!counting && clock.timer !== null) {
                clearTimeout(clock.timer);
                clock.timer = null;
            } else if (counting && clock.timer === null) {
                clock.timer = setTimeout(() => {
                    this.#notice_clocks.delete(notice.id);
                    this.dismiss_notice(notice.id);
                }, after_ms);
            }
        });
    }

    #set(change: Partial<ConsoleState>): void {
        this.#state = { ...this.#state, ...change };
        for (const listener of this.#listeners) {
            listener(this.#state);
        }
    }
}
