// The Console's main-process logic behind the typed IPC contract (`../ipc/console_ipc.ts`).
//
// Everything with an effect is injected: the OS-protected secret store, port enumeration, the
// byte link, the dictionary, the directory dialog and the event sink. That is what lets
// `console_service.test.ts` drive every handler without Electron, a window or a port, and it
// keeps `console_window.ts` down to wiring the real ones in.
//
// What the renderer never gets: a serial port (it names a device by an opaque handle from the
// last discovery), a key (every answer is built from public fields here, and a test scans every
// answer for the project's keys), or a log line with a key (the session's report lines name
// offsets, revisions and statuses only).
//
// Provisioning goes through the same `prepare_provision`/`run_provision` and `ProvisionSession`
// the bench tool uses, so the transaction rules (resume, the operator-confirmed replace of a
// pending transaction, confirm-by-Hello, D-085's spent transaction ID) are one implementation.
//
// A live view and the Hub's commands share one `DeviceConnection` per port, which keeps the
// Hub's boot nonce and any interrupted command for as long as the project is open. A port is
// busy while provisioning holds it or a lease on its connection is held; provisioning and
// discovery leave a busy port alone, and a command or a live view on a port provisioning holds
// is refused `DEVICE_BUSY`.
//
// Step 7's commands (docs/17 § Live telemetry and commands): every `ExecuteCommand` carries the
// project's Console ID as `sender_id` (D-084), the project's revision, a fresh CSPRNG request ID
// and the Hub's current boot nonce, which a zero-nonce `GetStatus` learns first when the Console
// holds none. A timeout or a reconnect resends the same bytes (D-064, D-082); a different payload
// never goes under an old ID. Every refusal becomes an IPC error with words: `WRONG_STATE` with
// detail `NONE` reads the status again and says whether the Hub restarted or holds another
// revision, the log commands' `WRONG_STATE` says the Hub has no log storage, and
// `REQUEST_ID_CONFLICT` is never taken for success. Nothing branches on `human_detail`.
//
// Step 7b's layouts (D-094): Display Studio's document is compiled here for one Gauge, named by
// its stable device ID and found among the last discovery's units by the ID its Hello gave, never
// by port. A Gauge the open project records is compiled for as its record says; any other
// attached Gauge, with no project open or outside it, by its own Hello and GetObjectStatus, and
// the Gauge's GetStatus says whether it holds the dictionary the Console compiles with
// (`install_target.ts`). The install runs `DisplayInstallSession` over its own link to that
// port and holds the port as provisioning does, so a port held by provisioning, a live view or a
// command is `DEVICE_BUSY`, and a port a layout install holds is busy to them. Every bundle
// installed is kept by its hash in the project's `layouts/` folder, or the Console's own for a
// Gauge outside the project, with the record of what each Gauge was given (`layout_store.ts`), so
// "Restore the previous layout" is a reinstall (D-094 Q9). A
// transfer the Console began is written down before Begin, so the next install of the same
// bundle resumes it, and after a refused commit the status read decides (D-090). Cancel stops
// the session and answers only once it has stopped and the port is released, so a cancelled
// install never overlaps the next operation on that port.
//
// Step 8's recordings (D-095): the MVP Hub has no log storage, so the Console records the log.
// The operator starts a recording on a running live view of the Hub or a Bridge; it taps the
// view before the window's coalescing (`recorder.ts`) and writes to the project's
// `recordings/` directory. One at a time per project. It stops when the operator stops it, when
// its storage fails, when its live view ends, when the project closes, when the Console quits,
// or when the view reconnects to another unit than the one its header names (another device of
// the project plugged into the same port); each stop writes the reason. Nothing a device sends
// starts, stops or marks one.

import { randomBytes } from "node:crypto";
import { basename } from "node:path";

import type {
    DeviceHello,
    DeviceSummary,
    DiscoveredDevice,
    DiscoverRequest,
    HubCommand,
    HubCommandKind,
    HubCommandRequest,
    HubCommandResponse,
    HubStatus,
    HubStatusRequest,
    IpcErrorCode,
    IpcErrorDetail,
    LiveStartRequest,
    LiveState,
    ProjectMigrateResponse,
    ProjectSummary,
    ProtocolCompatibility,
    ProvisioningStateName,
    ProvisionRequest,
    ProvisionResponse,
    ConsoleEvent,
    DisplayGaugeRequest,
    DisplayIdentifyRequest,
    DisplayIdentifyResponse,
    DisplayInstallCancelResponse,
    DisplayInstallPhase,
    DisplayInstallPlan,
    DisplayInstallPlanRequest,
    DisplayInstallRequest,
    DisplayInstallResponse,
    DisplayLayoutStatus,
    InstallRefusal,
    RecordingExportResponse,
    RecordingSeriesResponse,
    RecordingListResponse,
    RecordingStatus,
    RecordingSummary,
    TelemetryPlan
} from "../ipc/console_ipc";
import { build_install_plan, new_transaction_id } from "../display_install/install_plan";
import { DisplayInstallSession, InstallCancelledError, InstallRefusedError, ObjectCommitRefusedError } from "../display_install/install_session";
import type { InstallOutcome } from "../display_install/install_session";
import { wildcard_boot_nonce } from "../protocol/commands";
import type { Command, ExecuteCommandResponse } from "../protocol/commands";
import type { HelloResponse, StatusReport } from "../protocol/messages";
import { clamp_identify_duration } from "../protocol/object_messages";
import type { GetObjectStatusResponse } from "../protocol/object_messages";
import {
    DETAIL_CODE,
    DEVICE_ROLE,
    OBJECT_TYPE,
    PROTOCOL_MAJOR,
    PROTOCOL_MINOR,
    PROVISIONING_STATE,
    STATUS_CODE
} from "../protocol/usb_constants";
import { ProjectLock } from "../provisioning/project_lock";
import { bytes_of_hex, hex_of, ProjectStore } from "../provisioning/project_store";
import type { DeviceRecord, SecretBackends } from "../provisioning/project_store";
import { prepare_provision, role_of_kind, run_provision } from "../provisioning/provision_flow";
import {
    DeviceRefusedError,
    NotProductPortError,
    ProvisionSession,
    VersionMismatchError
} from "../provisioning/provision_session";
import type { DeviceLink, SessionOptions } from "../provisioning/provision_session";
import { read_dictionary_labels } from "../provisioning/telemetry_view";
import type { DictionaryLabels } from "../provisioning/telemetry_view";
import { export_recording_csv, list_recording_files, open_recording_file, recording_path_of } from "../recording/recording_files";
import type { RecordingFileSummary } from "../recording/recording_files";
import { read_recording_series } from "../recording/recording_series";
import { RecordingFormatError } from "../recording/recording_format";
import type { RecordingSourceRole, RecordingStopReason } from "../recording/recording_format";
import { system_recording_clock } from "../recording/recording_writer";
import type { RecordingClock, RecordingFile } from "../recording/recording_writer";
import type { SecretStore } from "../secret_store/secret_store";
import { select_probe_candidates } from "../serial/port_discovery";
import type { SerialPortDescriptor, UsbDeviceGroup } from "../serial/serial_types";
import { CommandNotSentError, CommandUnansweredError, DeviceConnection } from "./device_connection";
import { dictionary_sha256_of, layout_status_of, plan_layout } from "./display_layouts";
import type { CompiledLayout, KnownGauge } from "./display_layouts";
import { gauge_image_of } from "../display_install/install_plan";
import { dictionary_decision } from "../display_install/install_target";
import type { CommandExchange, ConnectionOptions } from "./device_connection";
import {
    COMMAND_TITLES,
    detail_name,
    hub_status_of,
    mutates,
    read_telemetry_plan,
    refusal_code,
    refusal_words,
    state_changed_words,
    status_name,
    to_protocol_command,
    what_changed
} from "./hub_commands";
import { provisioned_hub_roster } from "./hub_roster";
import { InstallLink } from "./install_link";
import { LayoutStore, record_installed } from "./layout_store";
import type { KeptBundle } from "./layout_store";
import { LiveView } from "./live_view";
import { Recording } from "./recorder";

/** How many compiled layouts the main process holds for `display_install`, newest kept. */
export const MAX_HELD_PLANS = 16;

/** Espressif's USB vendor ID: the Hub's TinyUSB device and the Gauge's USB-Serial-JTAG. */
export const ESPRESSIF_VENDOR_ID = "303a";

/** An error with the contract's code, thrown inside the service and carried to the renderer. */
export class ConsoleError extends Error {
    readonly code: IpcErrorCode;
    readonly detail: IpcErrorDetail | null;

    constructor(code: IpcErrorCode, message: string, detail: IpcErrorDetail | null = null) {
        super(message);
        this.code = code;
        this.detail = detail;
    }
}

export interface ConsoleServiceDependencies {
    /** The Console's one OS-protected store, loaded. */
    secret_store: SecretStore;
    /** False when the OS is not protecting the key; nothing that touches keys may proceed. */
    secret_store_available: () => boolean;
    list_usb_devices: () => Promise<UsbDeviceGroup[]>;
    make_link: (open_path: string) => DeviceLink;
    /** The canonical dictionary text the Console provisions and decodes with. */
    load_dictionary: () => Promise<Uint8Array>;
    /** Where the Console keeps the layouts it installs on a Gauge outside the open project (its
     * own `layouts/` folder under this one). Absent: such a Gauge takes no layout. */
    console_layouts_root?: string;
    choose_directory: (purpose: "create" | "open") => Promise<string | null>;
    emit: (event: ConsoleEvent) => void;
    /** Session timing for provisioning, live views and commands. */
    session_options: Partial<SessionOptions>;
    /** How many times one `ExecuteCommand`'s bytes go out before the Console gives up. */
    command_attempts: number;
    /** Session timing for discovery probes, which should give up quickly. */
    probe_options: Partial<SessionOptions>;
    live_flush_interval_ms: number;
    live_reconnect_delay_ms: number;
    /** The recorder's clock, file and cadence; the real ones unless a test gives its own. */
    recording?: Partial<RecordingDependencies>;
}

export interface RecordingDependencies {
    clock: RecordingClock;
    open_file: (path: string) => Promise<RecordingFile>;
    /** Written into every header beside the device's firmware. */
    console_version: string;
    sync_interval_ms: number;
    progress_interval_ms: number;
    max_queued_lines: number;
}

interface HandleEntry {
    device_key: string;
    open_path: string;
}

/** The Gauge a layout goes to: the open project's record when it has one, otherwise what the
 * attached Gauge's Hello says (D-094: a layout needs no project when the dictionary matches). */
interface InstallTarget {
    name: string;
    device_id_hex: string;
    /** Null for a record not yet provisioned. */
    hardware: string | null;
    provisioned: boolean;
    in_project: boolean;
    /** The folder whose `layouts/` keeps what this Gauge was given. */
    layouts_root: string;
}

const provisioning_state_name = (state: number): ProvisioningStateName => {
    if (state === PROVISIONING_STATE.FACTORY) {
        return "factory";
    }
    if (state === PROVISIONING_STATE.PROVISIONED) {
        return "provisioned";
    }
    if (state === PROVISIONING_STATE.PENDING_TRANSACTION) {
        return "pending-transaction";
    }
    if (state === PROVISIONING_STATE.FAULTED) {
        return "faulted";
    }
    return "unknown";
};

export const describe_hello = (hello: HelloResponse): DeviceHello => ({
    role: role_of_kind(hello.device_kind),
    device_kind: hello.device_kind,
    hardware: hello.hardware_revision,
    firmware: hello.firmware_version,
    provisioning_state: provisioning_state_name(hello.provisioning_state),
    factory_mac_hex: hex_of(hello.factory_wifi_mac),
    device_id_hex: hex_of(hello.device_id),
    project_id_hex: hex_of(hello.project_id),
    project_revision: hello.project_revision,
    pending_transaction_id_hex: hex_of(hello.pending_transaction_id),
    max_bundle_bytes: hello.limits?.max_bundle_bytes ?? null
});

const compatibility_of = (hello: HelloResponse): ProtocolCompatibility => {
    const range = hello.supported;
    return {
        // A device that answered Hello under this major is compatible by construction; its
        // advertised range is reported for the operator.
        compatible: range === null || (range.min_major <= PROTOCOL_MAJOR && PROTOCOL_MAJOR <= range.max_major),
        console_major: PROTOCOL_MAJOR,
        console_minor: PROTOCOL_MINOR,
        device_major: range?.max_major ?? PROTOCOL_MAJOR,
        device_minor: range?.max_minor ?? null
    };
};

interface Refused {
    status: number;
    detail_code: number;
    human_detail: string;
}

/**
 * The refusal an answer carries, or null for a success. The preamble decides, as for every type
 * (D-083); from docs/17's step 2 on the `CommandResult` carries the same codes. An OK preamble
 * with no result, or with a result that is not OK, is not a success either.
 */
const refusal_of = (answer: ExecuteCommandResponse): Refused | null => {
    const result = answer.result;
    if (answer.status.status !== STATUS_CODE.OK) {
        return { status: answer.status.status, detail_code: answer.status.detail_code, human_detail: result?.human_detail ?? answer.status.human_detail };
    }
    if (result === null) {
        return { status: STATUS_CODE.INTERNAL_ERROR, detail_code: 0, human_detail: "the answer carried no CommandResult" };
    }
    if (result.status !== STATUS_CODE.OK) {
        return { status: result.status, detail_code: result.detail_code, human_detail: result.human_detail };
    }
    return null;
};

/** The view stopped or failed. A function, so each call reads the phase afresh. */
const view_ended = (view: LiveView): boolean => view.phase === "stopped" || view.phase === "failed";

/** A recording file as the window lists it. */
const recording_summary_of = (file: RecordingFileSummary, running_id: string | null): RecordingSummary => {
    const header = file.header;
    const end = file.end;
    return {
        recording_id: file.recording_id,
        file_name: basename(file.path),
        bytes: file.bytes,
        recording_now: file.recording_id === running_id,
        problem: file.problem,
        started_wall_utc: header?.started.wall_utc ?? null,
        source: header === null
            ? null
            : { role: header.source.role, device_id_hex: header.source.device_id_hex, record_name: header.source.record_name },
        project_revision: header?.project.revision ?? null,
        dictionary: header === null ? null : { name: header.dictionary.name, sha256_hex: header.dictionary.sha256_hex },
        granted_hz: header?.granted_hz ?? null,
        end: end === null
            ? null
            : {
                reason: end.reason,
                duration_ms: Math.round(end.console_ms),
                events: end.events,
                device_dropped: end.device_dropped,
                console_dropped: end.console_dropped,
                markers: end.markers
            }
    };
};

export class ConsoleService {
    readonly #deps: ConsoleServiceDependencies;
    #store: ProjectStore | null = null;
    /** Held for as long as `#store` is open (D-088). */
    #lock: ProjectLock | null = null;
    #labels: DictionaryLabels | null = null;
    #handles = new Map<string, HandleEntry>();
    #last_discovery = new Map<string, DiscoveredDevice>();
    /** Ports provisioning holds. */
    #busy = new Set<string>();
    /** One per port, for as long as the project is open. */
    #connections = new Map<string, DeviceConnection>();
    #live = new Map<string, { view: LiveView; open_path: string }>();
    #plan: TelemetryPlan | null = null;
    #next_handle = 1;
    /** The canonical text `#labels` was read from: what a recording's header carries. */
    #dictionary_text: Uint8Array | null = null;
    /** The project's one recording, while it runs (D-095). */
    #recording: Recording | null = null;
    /** A `recording_start` is creating its file. */
    #recording_starting = false;
    /** Layouts the desk accepted, by SHA-256, until installed or the project closes. */
    #plans = new Map<string, CompiledLayout>();
    /** Each Gauge's panel, limit and active bundle from its last status read, by stable ID. */
    #known_gauges = new Map<string, KnownGauge>();
    /** The install running on each Gauge, by stable ID, for `display_install_cancel`. */
    #installs = new Map<string, { cancel: () => Promise<void> }>();

    constructor(deps: ConsoleServiceDependencies) {
        this.#deps = deps;
    }

    // --- projects ------------------------------------------------------------------------------

    async choose_directory(purpose: "create" | "open"): Promise<string | null> {
        return this.#deps.choose_directory(purpose);
    }

    async create_project(directory: string, name: string, espnow_channel: number): Promise<ProjectSummary> {
        this.#require_secret_store();
        await this.close_project();
        // A new project's directory may not exist until it is made, so its lock follows.
        const store = await ProjectStore.create(
            directory,
            { espnow_channel, name, secret_store: "os-protected" },
            this.#backends()
        );
        this.#lock = await ProjectLock.acquire(store.directory, { tool: "console" });
        this.#store = store;
        return this.#summary();
    }

    async open_project(directory: string): Promise<ProjectSummary> {
        this.#require_secret_store();
        await this.close_project();
        this.#store = await this.#locked(directory, () => ProjectStore.open(directory, this.#backends()));
        return this.#summary();
    }

    async migrate_project(directory: string): Promise<ProjectMigrateResponse> {
        this.#require_secret_store();
        await this.close_project();
        let from_version = 0;
        let keys_moved = 0;
        this.#store = await this.#locked(directory, async () => {
            const report = await ProjectStore.migrate_to_os_protected(directory, this.#deps.secret_store);
            from_version = report.from_version;
            keys_moved = report.keys_moved;
            return ProjectStore.open(directory, this.#backends());
        });
        return { keys_moved, from_version, project: await this.#summary() };
    }

    /** D-088: takes the project's lock before touching it, and lets it go if opening fails. */
    async #locked(directory: string, open: () => Promise<ProjectStore>): Promise<ProjectStore> {
        const lock = await ProjectLock.acquire(directory, { tool: "console" });
        try {
            const store = await open();
            this.#lock = lock;
            return store;
        } catch (error: unknown) {
            await lock.release();
            throw error;
        }
    }

    async close_project(): Promise<null> {
        // Before its live view stops, so the recording says why it ended.
        await this.#end_recording("project_closed", null);
        for (const live_id of Array.from(this.#live.keys())) {
            await this.stop_live(live_id);
        }
        for (const install of Array.from(this.#installs.values())) {
            await install.cancel();
        }
        this.#plans.clear();
        this.#known_gauges.clear();
        // The nonce and any interrupted command belong to this project's Console ID. Shut down,
        // not closed: a command still in flight is neither reconnected nor resent.
        for (const connection of this.#connections.values()) {
            await connection.shut_down();
        }
        this.#connections.clear();
        this.#store = null;
        const lock = this.#lock;
        this.#lock = null;
        await lock?.release();
        return null;
    }

    /** For the process quitting: lets the project's lock go without waiting for the ports. A
     * process that dies without this leaves a lock the next taker reclaims (D-088). */
    release_project_lock_now(): void {
        const lock = this.#lock;
        this.#lock = null;
        lock?.release_now();
    }

    async get_project(): Promise<ProjectSummary | null> {
        return this.#store === null ? null : this.#summary();
    }

    async add_gauge(name: string): Promise<ProjectSummary> {
        return this.#mutate((store) => {
            store.add_gauge(name);
        });
    }

    /** D-101: the project's one display brightness, or null to unset it. */
    async set_display_brightness(percent: number | null): Promise<ProjectSummary> {
        return this.#mutate((store) => {
            store.set_display_brightness(percent);
        });
    }

    async add_bridge(name: string): Promise<ProjectSummary> {
        return this.#mutate((store) => {
            store.add_bridge(name);
        });
    }

    async replace_gauge(name: string): Promise<ProjectSummary> {
        return this.#mutate((store) => {
            store.replace_gauge(name);
        });
    }

    async remove_device(name: string): Promise<ProjectSummary> {
        return this.#mutate((store) => {
            store.remove_device(name);
        });
    }

    // --- devices -------------------------------------------------------------------------------

    /** Identifies every attached device by probing its interfaces, never by port order. */
    async discover(request: DiscoverRequest): Promise<DiscoveredDevice[]> {
        const groups = await this.#deps.list_usb_devices();
        const handles = new Map<string, HandleEntry>();
        const discovered = new Map<string, DiscoveredDevice>();
        const results: DiscoveredDevice[] = [];

        for (const group of groups) {
            const busy_entry = Array.from(this.#handles.entries()).find(
                ([, entry]) => entry.device_key === group.device_key && this.#is_busy(entry.open_path)
            );
            if (busy_entry !== undefined) {
                // A device in use keeps its handle and its last identification; probing it would
                // open a port another operation holds.
                const [handle, entry] = busy_entry;
                const previous = this.#last_discovery.get(handle);
                const kept: DiscoveredDevice = previous === undefined
                    ? this.#unprobed(handle, group, true)
                    : { ...previous, busy: true };
                handles.set(handle, entry);
                discovered.set(handle, kept);
                results.push(kept);
                continue;
            }

            const handle = `usb-${String(this.#next_handle)}`;
            this.#next_handle += 1;
            const is_espressif = group.vendor_id?.toLowerCase() === ESPRESSIF_VENDOR_ID;
            let device: DiscoveredDevice;
            // A port with no USB vendor ID is not a USB device (a Bluetooth serial port, a
            // motherboard UART): "Probe other vendors" is for USB devices, so it is never probed.
            if (group.vendor_id === null || (!is_espressif && !request.include_unknown_vendors)) {
                device = this.#unprobed(handle, group, false);
            } else {
                device = await this.#probe(handle, group);
            }
            const port = device.usb.port_path === null
                ? null
                : group.ports.find((candidate) => candidate.path === device.usb.port_path) ?? null;
            if (port !== null) {
                handles.set(handle, { device_key: group.device_key, open_path: port.open_path });
            }
            discovered.set(handle, device);
            results.push(device);
        }
        this.#handles = handles;
        this.#last_discovery = discovered;
        return results;
    }

    async provision(request: ProvisionRequest): Promise<ProvisionResponse> {
        const store = this.#require_store();
        const dictionary = await this.#deps.load_dictionary();
        const entry = this.#require_handle(request.device_handle);
        return this.#with_device(entry.open_path, async () => {
            const session = new ProvisionSession(this.#deps.make_link(entry.open_path), {
                ...this.#deps.session_options,
                sender_id: store.console_id,
                report: (line) => {
                    this.#deps.emit({ type: "provision_progress", device_handle: request.device_handle, line });
                }
            });
            try {
                const hello = await session.connect();
                let prepared;
                try {
                    prepared = await prepare_provision(store, hello, request, dictionary);
                } catch (error: unknown) {
                    // A refusal at the desk may have added a record in memory; the file decides.
                    await this.#reload();
                    throw error;
                }
                const result = await run_provision(store, session, prepared);
                return {
                    device: this.#device_summary(store, prepared.record),
                    revision: result.revision,
                    resumed: result.resumed,
                    reconnects: result.reconnects,
                    project: await this.#summary()
                };
            } finally {
                await session.close();
            }
        });
    }

    // --- live view -----------------------------------------------------------------------------

    async start_live(request: LiveStartRequest): Promise<{ live_id: string }> {
        const store = this.#require_store();
        const labels = await this.#dictionary_labels();
        const entry = this.#require_handle(request.device_handle);
        if (this.#busy.has(entry.open_path)) {
            throw new ConsoleError("DEVICE_BUSY", "provisioning holds this device");
        }
        const live_id = `live-${randomBytes(6).toString("hex")}`;
        // A command to the same Hub travels on this connection too.
        const session = this.#connection_for(store, entry.open_path).lease();
        const view = new LiveView({
            live_id,
            session,
            labels,
            requested_hz: request.requested_hz,
            emit: (event) => {
                this.#deps.emit(event);
                if (event.type === "live_state") {
                    this.#live_state_changed(live_id, event.state, event.granted_hz, event.message);
                }
            },
            check_device: async (checked) => {
                const device = checked.device;
                if (device === null || hex_of(device.project_id) !== store.document.project_id_hex ||
                    device.provisioning_state === PROVISIONING_STATE.FACTORY) {
                    throw new ConsoleError("NOT_IN_PROJECT", "the device is not provisioned in the open project");
                }
                if (device.provisioning_state === PROVISIONING_STATE.FAULTED) {
                    throw new ConsoleError("NOT_IN_PROJECT", "configuration fault: provision again");
                }
                await Promise.resolve();
            },
            flush_interval_ms: this.#deps.live_flush_interval_ms,
            reconnect_delay_ms: this.#deps.live_reconnect_delay_ms
        });
        try {
            await view.start();
        } catch (error: unknown) {
            await session.release();
            throw error;
        }
        this.#live.set(live_id, { view, open_path: entry.open_path });
        return { live_id };
    }

    async stop_live(live_id: string): Promise<null> {
        const live = this.#live.get(live_id);
        if (live === undefined) {
            return null;
        }
        this.#live.delete(live_id);
        await live.view.stop();
        // The view's `stopped` has begun the recording's stop; this waits for its end record.
        if (this.#recording?.live_id === live_id) {
            await this.#end_recording("live_view_ended", null);
        }
        return null;
    }

    // --- recordings (MVP step 8, D-095) --------------------------------------------------------

    /** Starts recording a running live view of the Hub or a Bridge. Only the operator asks. */
    async start_recording(live_id: string): Promise<RecordingStatus> {
        const store = this.#require_store();
        const live = this.#live.get(live_id);
        if (live === undefined || view_ended(live.view)) {
            throw new ConsoleError("NO_LIVE_VIEW", `no live view ${live_id} is running; start one first`);
        }
        if (this.#recording !== null || this.#recording_starting) {
            throw new ConsoleError(
                "RECORDING_ACTIVE",
                this.#recording === null
                    ? "a recording is starting; one at a time per project"
                    : `recording ${this.#recording.recording_id} is running; one at a time per project`
            );
        }
        const device = live.view.device;
        if (live.view.phase !== "live" || device === null) {
            throw new ConsoleError("NO_LIVE_VIEW", `live view ${live_id} is ${live.view.phase}; record once it is live`);
        }
        let role: RecordingSourceRole;
        if (device.device_kind === DEVICE_ROLE.HUB) {
            role = "hub";
        } else if (device.device_kind === DEVICE_ROLE.BRIDGE) {
            role = "bridge";
        } else {
            throw new ConsoleError("WRONG_DEVICE_KIND", "a recording is of the Hub or a Bridge, and this live view is of neither");
        }
        const labels = live.view.labels;
        const dictionary_text = this.#dictionary_text;
        if (dictionary_text === null || this.#labels !== labels) {
            throw new ConsoleError("INTERNAL", "the dictionary the live view proved is not the one the Console holds");
        }
        const options = this.#deps.recording ?? {};
        const device_id_hex = hex_of(device.device_id);
        this.#recording_starting = true;
        let recording: Recording;
        try {
            recording = await Recording.start({
                project_directory: store.directory,
                project: { project_id_hex: store.document.project_id_hex, name: store.document.name, revision: store.revision },
                hub_device_id_hex: store.document.hub_device_id_hex,
                console_id_hex: store.document.console_id_hex,
                console_version: options.console_version ?? "unknown",
                live_id,
                source: {
                    role,
                    device_id_hex,
                    record_name: store.device_by_id(device_id_hex)?.name ?? null,
                    hardware: device.hardware_revision,
                    firmware: device.firmware_version
                },
                requested_hz: live.view.requested_hz,
                granted_hz: live.view.granted_hz,
                dictionary_text,
                labels,
                clock: options.clock ?? system_recording_clock,
                open_file: options.open_file ?? open_recording_file,
                ...(options.sync_interval_ms === undefined ? {} : { sync_interval_ms: options.sync_interval_ms }),
                ...(options.progress_interval_ms === undefined ? {} : { progress_interval_ms: options.progress_interval_ms }),
                ...(options.max_queued_lines === undefined ? {} : { max_queued_lines: options.max_queued_lines }),
                on_state: (status) => {
                    this.#recording_state_changed(status);
                }
            }, (started) => {
                this.#recording = started;
                live.view.set_tap((event) => {
                    // An event may arrive before the reconnect's `live` says who answered.
                    if (!this.#stopped_for_another_source(started, live.view)) {
                        started.receive(event);
                    }
                });
            });
        } catch (error: unknown) {
            throw new ConsoleError("RECORDING_STORAGE", `the recording's file could not be created: ${error instanceof Error ? error.message : String(error)}`);
        } finally {
            this.#recording_starting = false;
        }
        const stopping = recording.stopping;
        if (stopping !== null) {
            const status = await stopping;
            if (status.stop_reason === "storage_error") {
                throw new ConsoleError("RECORDING_STORAGE", status.message ?? "the recording's header could not be written");
            }
            return status;
        }
        // The view may have ended, or the project closed, while the header was written.
        if (this.#store !== store) {
            return recording.stop("project_closed", null);
        }
        if (!this.#live.has(live_id) || view_ended(live.view)) {
            return recording.stop("live_view_ended", null);
        }
        return recording.status();
    }

    async stop_recording(recording_id: string): Promise<RecordingStatus> {
        const recording = this.#running_recording(recording_id);
        return recording.stop("operator", null);
    }

    async mark_recording(recording_id: string, label: string): Promise<RecordingStatus> {
        return Promise.resolve(this.#running_recording(recording_id).mark(label));
    }

    async list_recordings(): Promise<RecordingListResponse> {
        const store = this.#require_store();
        let files: RecordingFileSummary[];
        try {
            files = await list_recording_files(store.directory);
        } catch (error: unknown) {
            throw new ConsoleError("RECORDING_STORAGE", `the project's recordings could not be listed: ${error instanceof Error ? error.message : String(error)}`);
        }
        const active = this.#recording?.running === true ? this.#recording.status() : null;
        return {
            active,
            recordings: files.map((file) => recording_summary_of(file, active?.recording_id ?? null))
        };
    }

    async export_recording(recording_id: string): Promise<RecordingExportResponse> {
        const store = this.#require_store();
        if (this.#recording?.recording_id === recording_id) {
            throw new ConsoleError("RECORDING_ACTIVE", `recording ${recording_id} is still running; stop it, then export it`);
        }
        const path = recording_path_of(store.directory, recording_id);
        try {
            const exported = await export_recording_csv(path);
            return { recording_id, ...exported };
        } catch (error: unknown) {
            if (error instanceof RecordingFormatError) {
                throw error;
            }
            if ((error as NodeJS.ErrnoException).code === "ENOENT") {
                throw new ConsoleError("RECORDING_NOT_FOUND", `the project has no recording ${recording_id}`);
            }
            throw new ConsoleError("RECORDING_STORAGE", `recording ${recording_id} could not be exported: ${error instanceof Error ? error.message : String(error)}`);
        }
    }

    /** One or two signals of a stopped recording as a time series, for an xy reference run. */
    async recording_series(recording_id: string, signal_names: readonly string[]): Promise<RecordingSeriesResponse> {
        const store = this.#require_store();
        if (this.#recording?.recording_id === recording_id && this.#recording.running) {
            throw new ConsoleError("RECORDING_ACTIVE", `recording ${recording_id} is still running; stop it, then use it`);
        }
        const path = recording_path_of(store.directory, recording_id);
        try {
            return { recording_id, ...await read_recording_series(path, signal_names) };
        } catch (error: unknown) {
            if (error instanceof RecordingFormatError) {
                throw error;
            }
            if ((error as NodeJS.ErrnoException).code === "ENOENT") {
                throw new ConsoleError("RECORDING_NOT_FOUND", `the project has no recording ${recording_id}`);
            }
            throw new ConsoleError("RECORDING_STORAGE", `recording ${recording_id} could not be read: ${error instanceof Error ? error.message : String(error)}`);
        }
    }

    /** Whether a recording is running: the Console waits for its end record before quitting. */
    get recording_running(): boolean {
        return this.#recording?.running === true;
    }

    /** For the Console quitting: ends the recording with its reason, flushed and closed. */
    async stop_recording_for_quit(): Promise<void> {
        await this.#end_recording("console_closed", null);
    }

    #running_recording(recording_id: string): Recording {
        const recording = this.#recording;
        if (recording === null || !recording.running || recording.recording_id !== recording_id) {
            throw new ConsoleError("RECORDING_NOT_FOUND", `no recording ${recording_id} is running`);
        }
        return recording;
    }

    async #end_recording(reason: RecordingStopReason, message: string | null): Promise<RecordingStatus | null> {
        const recording = this.#recording;
        if (recording === null) {
            return null;
        }
        return recording.stop(reason, message);
    }

    #recording_state_changed(status: RecordingStatus): void {
        if (status.state === "stopped" && this.#recording?.recording_id === status.recording_id) {
            this.#recording = null;
            this.#live.get(status.live_id)?.view.set_tap(null);
        }
        this.#deps.emit({ type: "recording_state", recording: status });
    }

    /** The recording follows its live view: a gap is written as one, and its end ends it. */
    #live_state_changed(live_id: string, state: LiveState, granted_hz: number | null, message: string | null): void {
        const recording = this.#recording;
        if (recording === null || recording.live_id !== live_id) {
            return;
        }
        if (state === "live" && this.#stopped_for_another_source(recording, this.#live.get(live_id)?.view ?? null)) {
            return;
        }
        if (state === "reconnecting" || state === "live") {
            recording.link(state, granted_hz, message);
        } else if (state === "stopped" || state === "failed") {
            void recording.stop("live_view_ended", state === "failed" ? message : null);
        }
    }

    /**
     * A reconnect may reach another unit of the project on the same port, which the live view
     * accepts. The recording is of the unit its header names and of no other, so it stops then,
     * saying which unit answered. True when it stopped.
     */
    #stopped_for_another_source(recording: Recording, view: LiveView | null): boolean {
        const device = view?.device ?? null;
        const recorded = recording.status().source;
        const answered = device === null ? "" : hex_of(device.device_id);
        if (answered === recorded.device_id_hex) {
            return false;
        }
        void recording.stop("source_changed",
            `the live view reconnected to ${answered === "" ? "a unit with no stable ID" : answered}, not the ` +
                `${recorded.role} ${recorded.record_name ?? recorded.device_id_hex} this recording is of`);
        return true;
    }

    // --- layouts on a Gauge (MVP step 7b, D-094) -----------------------------------------------

    /** What an attached project Gauge shows: its panel, both slots, the boot outcome, staging. */
    async display_status(request: DisplayGaugeRequest): Promise<DisplayLayoutStatus> {
        const target = this.#install_target(request.device_id_hex);
        const entry = this.#attached_gauge(request.device_id_hex);
        return this.#with_device(entry.open_path, async () => {
            const session = this.#display_session(this.#deps.make_link(entry.open_path), () => undefined);
            try {
                const hello = await session.connect();
                this.#check_gauge_hello(hello, target);
                const report = (await session.get_status()).report;
                const objects = await this.#read_object_status(session);
                return await this.#layout_status(target, hello, objects, report === null ? "" : hex_of(report.dictionary_sha256));
            } finally {
                await session.close();
            }
        });
    }

    /** `IdentifyGauge`: the attached Gauge shows its identify screen. A project Gauge is named by
     * its stable ID; any attached Gauge, an unprovisioned one included, by its discovery handle. */
    async display_identify(request: DisplayIdentifyRequest): Promise<DisplayIdentifyResponse> {
        if ("device_handle" in request) {
            return this.#identify_unit(request.device_handle, request.duration_ms);
        }
        const target = this.#install_target(request.device_id_hex);
        const entry = this.#attached_gauge(request.device_id_hex);
        return this.#with_device(entry.open_path, async () => {
            const session = this.#display_session(this.#deps.make_link(entry.open_path), () => undefined);
            try {
                this.#check_gauge_hello(await session.connect(), target);
                let answer;
                try {
                    answer = await session.identify(clamp_identify_duration(request.duration_ms));
                } catch (error: unknown) {
                    throw this.#object_refusal(error);
                }
                return { device_id_hex: target.device_id_hex, duration_ms: answer.duration_ms, shown_id: target.device_id_hex.slice(0, 8) };
            } finally {
                await session.close();
            }
        });
    }

    /** A Gauge by the handle the last scan gave it: whatever Hello says it is, as long as it is a
     * Gauge. docs/17: an unprovisioned one shows the last 6 hex digits of its factory MAC. */
    async #identify_unit(device_handle: string, duration_ms: number): Promise<DisplayIdentifyResponse> {
        const entry = this.#require_handle(device_handle);
        return this.#with_device(entry.open_path, async () => {
            const session = this.#display_session(this.#deps.make_link(entry.open_path), () => undefined);
            try {
                const hello = await session.connect();
                if (hello.device_kind !== DEVICE_ROLE.GAUGE) {
                    throw new ConsoleError("WRONG_DEVICE_KIND", "the unit on that port is not a Gauge, and only a Gauge has an identify screen");
                }
                let answer;
                try {
                    answer = await session.identify(clamp_identify_duration(duration_ms));
                } catch (error: unknown) {
                    throw this.#object_refusal(error);
                }
                const device_id_hex = hex_of(hello.device_id);
                return {
                    device_id_hex,
                    duration_ms: answer.duration_ms,
                    shown_id: device_id_hex === "" ? hex_of(hello.factory_wifi_mac).slice(-6) : device_id_hex.slice(0, 8)
                };
            } finally {
                await session.close();
            }
        });
    }

    /** The editor's document compiled for a project Gauge and judged at the desk. Sends nothing. */
    async display_install_plan(request: DisplayInstallPlanRequest): Promise<DisplayInstallPlan> {
        const target = this.#install_target(request.device_id_hex);
        const dictionary_text = await this.#deps.load_dictionary();
        // D-101: the project's level goes to the project's own Gauges. A Gauge it does not hold,
        // or any Gauge with no project open, gets it unset and keeps its built-in level.
        const brightness_percent = target.in_project ? this.#store?.display_brightness_percent ?? null : null;
        if (target.hardware === null || !target.provisioned) {
            const document = request.document;
            return {
                device_id_hex: target.device_id_hex,
                record_name: target.name,
                document: { id: document.id, name: document.name, revision: document.revision },
                display_profile_id: document.display_profile_id,
                retargeted_from: null,
                panel_known: false,
                ok: false,
                issues: [{
                    severity: "error",
                    code: "NOT_PROVISIONED",
                    message: `${target.name} has not been provisioned yet: it has no stable ID or dictionary to install a layout against. Provision it first.`
                }],
                sha256_hex: null,
                encoded_size: null,
                max_encoded_bytes: null,
                dictionary_sha256_hex: hex_of(dictionary_sha256_of(dictionary_text)),
                already_active: false,
                brightness_percent
            };
        }
        let planned;
        try {
            planned = plan_layout(
                request.document,
                { device_id_hex: target.device_id_hex, record_name: target.name, hardware: target.hardware, dictionary_text, brightness_percent },
                this.#known_gauges.get(target.device_id_hex) ?? null
            );
        } catch (error: unknown) {
            // The router checked the shape; a document that still breaks the compiler is not one
            // the editor produced.
            throw new ConsoleError("INVALID_REQUEST", `the document could not be compiled: ${error instanceof Error ? error.message : String(error)}`);
        }
        if (planned.compiled !== null) {
            this.#plans.delete(planned.compiled.sha256_hex);
            this.#plans.set(planned.compiled.sha256_hex, planned.compiled);
            while (this.#plans.size > MAX_HELD_PLANS) {
                const oldest = this.#plans.keys().next().value;
                if (oldest === undefined) {
                    break;
                }
                this.#plans.delete(oldest);
            }
        }
        return planned.plan;
    }

    /** Installs a planned or kept bundle on the attached Gauge, and records what it then runs. */
    async display_install(request: DisplayInstallRequest): Promise<DisplayInstallResponse> {
        const record = this.#install_target(request.device_id_hex);
        const entry = this.#attached_gauge(request.device_id_hex);
        if (this.#installs.has(record.device_id_hex)) {
            throw new ConsoleError("DEVICE_BUSY", `an install on ${record.name} is already running`);
        }
        // Settles once the install has stopped and the port is released: what a cancel waits for.
        let release = (): void => undefined;
        const released = new Promise<void>((done) => {
            release = done;
        });
        // Cancel is taken from the moment the install is asked for, before its first await: a
        // cancel that comes before the port is held stops it there, and nothing is sent.
        const abort = new AbortController();
        let link: InstallLink | null = null;
        this.#installs.set(record.device_id_hex, {
            cancel: async () => {
                // The session stops at its next await and sends nothing more; the closed link
                // fails whatever port call it was waiting on. The answer waits until the install
                // has stopped and the port is released, so the next operation on this port can
                // never overlap it.
                abort.abort();
                await link?.cancel();
                await released;
            }
        });
        const nothing_sent = (): ConsoleError => new ConsoleError("INSTALL_CANCELLED",
            "cancelled before the install reached the Gauge: nothing was sent, and the Gauge's active layout is unchanged.",
            { kind: "install_cancelled", commit_sent: false });
        const stop_if_cancelled = (): void => {
            if (abort.signal.aborted) {
                throw nothing_sent();
            }
        };
        try {
            const layouts = new LayoutStore(record.layouts_root);
            const planned = this.#plans.get(request.sha256_hex) ?? null;
            const bundle: KeptBundle | null = planned ?? await layouts.read(request.sha256_hex);
            if (bundle === null) {
                throw new ConsoleError("LAYOUT_NOT_FOUND",
                    `no layout ${request.sha256_hex.slice(0, 12)}… was compiled in this session or is kept in the project; compile it again`);
            }
            if (hex_of(bundle.model.target_device_id) !== record.device_id_hex) {
                throw this.#layout_refused("WRONG_DEVICE", `that bundle was compiled for ${hex_of(bundle.model.target_device_id)}, not ${record.name}`);
            }
            stop_if_cancelled();
            return await this.#with_device(entry.open_path, async () => {
                stop_if_cancelled();
                if (planned !== null) {
                    await layouts.keep(planned);
                }
                const assignment = await layouts.assignment(record.device_id_hex);
                stop_if_cancelled();
                const resuming = assignment.pending?.sha256_hex === bundle.sha256_hex;
                const transaction_id = resuming && assignment.pending !== null
                    ? bytes_of_hex(assignment.pending.transaction_id_hex)
                    : new_transaction_id();
                const plan = build_install_plan(bundle.bytes, bundle.model, transaction_id);
                // Written down before Begin, so a crash or a pulled cable leaves a resumable record.
                await layouts.update(record.device_id_hex, (current) => ({
                    ...current,
                    pending: { transaction_id_hex: hex_of(transaction_id), sha256_hex: bundle.sha256_hex }
                }));
                const total_bytes = bundle.bytes.length;
                let phase: DisplayInstallPhase = "connecting";
                let acknowledged_bytes = 0;
                const progress = (line: string | null): void => {
                    this.#deps.emit({
                        type: "display_install_progress",
                        device_id_hex: record.device_id_hex,
                        sha256_hex: bundle.sha256_hex,
                        phase,
                        acknowledged_bytes,
                        total_bytes,
                        line
                    });
                };
                const install_link = new InstallLink(this.#deps.make_link(entry.open_path), (moved) => {
                    phase = moved.phase;
                    acknowledged_bytes = moved.acknowledged_bytes;
                    progress(null);
                });
                link = install_link;
                // A cancel from here on also closes the link; one that came before has aborted
                // the signal, and the session stops before its first request.
                const session = this.#display_session(install_link, progress, abort.signal);
                progress(resuming ? "resuming the transfer this Console began on this Gauge" : null);
                try {
                    const outcome = await session.install(plan);
                    return await this.#installed(layouts, record, session, bundle, outcome);
                } catch (error: unknown) {
                    if (error instanceof InstallCancelledError && !install_link.begin_sent) {
                        // Cancelled before Begin, while the port was opened or the Gauge checked:
                        // this install staged nothing, so the transfer written down for it is taken
                        // back, and whatever the record named before stands again.
                        await layouts.update(record.device_id_hex, (current) => ({ ...current, pending: assignment.pending }))
                            .catch(() => undefined);
                        if (!install_link.wrote) {
                            throw nothing_sent();
                        }
                    }
                    throw await this.#install_failed(layouts, record, install_link, error);
                } finally {
                    await session.close();
                }
            });
        } finally {
            this.#installs.delete(record.device_id_hex);
            release();
        }
    }

    /** Stops the install running on that Gauge, and answers once it has stopped and released the
     * port. Its staging stays for Install to resume. */
    async display_install_cancel(request: DisplayGaugeRequest): Promise<DisplayInstallCancelResponse> {
        const running = this.#installs.get(request.device_id_hex);
        if (running === undefined) {
            return { cancelled: false };
        }
        await running.cancel();
        return { cancelled: true };
    }

    async #installed(
        layouts: LayoutStore,
        record: InstallTarget,
        session: DisplayInstallSession,
        bundle: KeptBundle,
        outcome: InstallOutcome
    ): Promise<DisplayInstallResponse> {
        if (outcome.kind === "committed_unconfirmed") {
            // The record keeps the transfer: the next install asks the Gauge first, and stops if
            // the bundle turns out to be active.
            return {
                outcome: outcome.kind,
                sha256_hex: bundle.sha256_hex,
                resumed: false,
                reconnects: 0,
                message: (outcome.commit === null
                    ? "the commit was sent and its answer was lost, and the Gauge has not confirmed it"
                    : "the Gauge accepted the commit and has not confirmed it") +
                    `: ${outcome.reason}. It may have activated the layout: read its status.`,
                status: null
            };
        }
        await layouts.update(record.device_id_hex, (current) => record_installed(current, {
            sha256_hex: bundle.sha256_hex,
            document: bundle.document,
            installed_utc: new Date().toISOString()
        }));
        const hello = session.device;
        // The Gauge activated it, so it holds the dictionary the bundle was compiled against.
        const status = hello === null ? null : await this.#layout_status(record, hello, outcome.status, hex_of(bundle.model.dictionary_sha256));
        return {
            outcome: outcome.kind,
            sha256_hex: bundle.sha256_hex,
            resumed: outcome.kind === "installed" ? outcome.resumed : false,
            reconnects: outcome.kind === "installed" ? outcome.reconnects : 0,
            message: null,
            status
        };
    }

    /** What a failed install leaves in the record, and the error the window gets. */
    async #install_failed(layouts: LayoutStore, record: InstallTarget, link: InstallLink, error: unknown): Promise<unknown> {
        const forget = async (): Promise<void> => {
            await layouts.update(record.device_id_hex, (current) => ({ ...current, pending: null })).catch(() => undefined);
        };
        if (error instanceof InstallCancelledError) {
            return new ConsoleError("INSTALL_CANCELLED", link.commit_sent
                ? "cancelled after the commit was sent: the Gauge may have activated the layout. Read its status to see what it runs."
                : link.begin_sent
                    ? "cancelled before the commit: the Gauge's active layout is unchanged, and Install resumes the staged transfer."
                    : "cancelled before the transfer began: the Gauge's active layout is unchanged.",
            { kind: "install_cancelled", commit_sent: link.commit_sent });
        }
        if (error instanceof ObjectCommitRefusedError) {
            // D-090: the status read after the refusal decides between resuming and beginning again.
            if (error.staging_kept === false) {
                await forget();
            }
            const words = error.staging_kept === true
                ? "The Gauge still stages the transfer, so Install resumes it."
                : error.staging_kept === false
                    ? "The Gauge dropped the staged transfer, so Install begins again."
                    : "Whether the Gauge still stages the transfer is not known; Install asks it first.";
            return new ConsoleError("DEVICE_REFUSED", `${error.message}. The active layout is unchanged. ${words}`, {
                kind: "device_refused",
                stage: error.what,
                status: error.status,
                detail_code: error.detail_code,
                human_detail: error.human_detail
            });
        }
        if (error instanceof InstallRefusedError) {
            if (error.refusal === "STORE_FAILED" || error.refusal === "NOT_CONFIRMED" || error.refusal === "TRANSACTION_MISMATCH") {
                await forget();
            }
            return this.#layout_refused(error.refusal, error.message);
        }
        if (error instanceof DeviceRefusedError) {
            if (error.what === "BeginObjectTransfer") {
                // Nothing was staged; the next install draws a fresh transaction.
                await forget();
            }
            return this.#object_refusal(error);
        }
        // A lost link keeps the record's transfer: Install resumes it from the Gauge's staging.
        return error;
    }

    #display_session(link: DeviceLink, report: (line: string) => void, signal: AbortSignal | null = null): DisplayInstallSession {
        const session = this.#deps.session_options;
        return new DisplayInstallSession(link, {
            report,
            signal,
            ...(session.request_timeout_ms === undefined ? {} : { request_timeout_ms: session.request_timeout_ms }),
            ...(session.reconnect_attempts === undefined ? {} : { reconnect_attempts: session.reconnect_attempts }),
            ...(session.reconnect_delay_ms === undefined ? {} : { reconnect_delay_ms: session.reconnect_delay_ms }),
            ...(session.slcan_probe_ms === undefined ? {} : { slcan_probe_ms: session.slcan_probe_ms }),
            ...(session.random_request_id === undefined ? {} : { random_request_id: session.random_request_id })
        });
    }

    /** The project's Gauge with this stable ID. A layout is assigned to a record, never a port. */
    #gauge_record(store: ProjectStore, device_id_hex: string): DeviceRecord {
        const record = store.device_by_id(device_id_hex);
        if (record === null) {
            throw new ConsoleError("NOT_IN_PROJECT", `the open project has no device ${device_id_hex.slice(0, 8)}…`);
        }
        if (record.role !== "gauge") {
            throw new ConsoleError("WRONG_DEVICE_KIND", `${record.name} is a ${record.role}, and only a Gauge takes a layout`);
        }
        return record;
    }

    /**
     * The Gauge a layout goes to. The open project's record names it when the project has one with
     * this stable ID, and its layouts are kept in the project. Any other attached Gauge is named
     * by its Hello, and its layouts are kept in the Console's own folder: a layout compiled with
     * the Console's dictionary needs no project when the Gauge holds that dictionary.
     */
    #install_target(device_id_hex: string): InstallTarget {
        const store = this.#store;
        if (store !== null && store.device_by_id(device_id_hex) !== null) {
            const record = this.#gauge_record(store, device_id_hex);
            return {
                name: record.name,
                device_id_hex: record.device_id_hex,
                hardware: record.hardware,
                provisioned: record.hardware !== null && record.provisioned_revision !== null,
                in_project: true,
                layouts_root: store.directory
            };
        }
        const unit = Array.from(this.#last_discovery.values()).find(
            (device) => device.identification === "product" && device.hello !== null && device.hello.device_id_hex === device_id_hex
        );
        const hello = unit?.hello ?? null;
        if (hello === null || device_id_hex === "") {
            throw new ConsoleError("DEVICE_NOT_ATTACHED",
                `no unit the last scan found is ${device_id_hex.slice(0, 8)}…; attach the Gauge over USB`);
        }
        if (hello.role !== "gauge") {
            throw new ConsoleError("WRONG_DEVICE_KIND", `the unit ${device_id_hex.slice(0, 8)}… is a ${hello.role}, and only a Gauge takes a layout`);
        }
        const root = this.#deps.console_layouts_root;
        if (root === undefined) {
            throw new ConsoleError("LAYOUT_STORAGE", "this Console has no folder of its own for layouts: open the Gauge's project");
        }
        return {
            name: `Gauge ${device_id_hex.slice(0, 8)}`,
            device_id_hex,
            hardware: hello.hardware,
            provisioned: hello.provisioning_state === "provisioned",
            in_project: false,
            layouts_root: root
        };
    }

    /** The port of the unit the last discovery identified by this stable ID. */
    #attached_gauge(device_id_hex: string): HandleEntry {
        for (const [handle, device] of this.#last_discovery) {
            const entry = this.#handles.get(handle);
            if (entry !== undefined && device.identification === "product" && device.hello?.device_id_hex === device_id_hex) {
                return entry;
            }
        }
        throw new ConsoleError("DEVICE_NOT_ATTACHED",
            `no unit the last scan found is ${device_id_hex.slice(0, 8)}…; attach the Gauge and scan again`);
    }

    /** Hello must show this record's Gauge before anything else is asked of it. */
    #check_gauge_hello(hello: HelloResponse, record: InstallTarget): void {
        if (hello.device_kind !== DEVICE_ROLE.GAUGE) {
            throw this.#layout_refused("NOT_A_GAUGE", "the unit that answered is not a Gauge");
        }
        if (hex_of(hello.device_id) !== record.device_id_hex) {
            throw this.#layout_refused("WRONG_DEVICE", `the unit that answered is ${hex_of(hello.device_id) || "a factory unit"}, not ${record.name}`);
        }
        if (record.hardware !== null && hello.hardware_revision !== record.hardware) {
            throw this.#layout_refused("WRONG_HARDWARE",
                `the unit reports hardware '${hello.hardware_revision}', and ${record.name} was provisioned as '${record.hardware}'`);
        }
    }

    async #read_object_status(session: DisplayInstallSession): Promise<GetObjectStatusResponse> {
        try {
            return await session.get_object_status(OBJECT_TYPE.DISPLAY_BUNDLE);
        } catch (error: unknown) {
            throw this.#object_refusal(error);
        }
    }

    /** A device refusal of the object family in the contract's words, where it has some. */
    #object_refusal(error: unknown): unknown {
        if (!(error instanceof DeviceRefusedError)) {
            return error;
        }
        if (error.status === STATUS_CODE.UNSUPPORTED && error.what !== "BeginObjectTransfer") {
            return this.#layout_refused("OBJECT_TRANSFER_UNSUPPORTED", `${error.message}: this Gauge's firmware takes no layout; update it`);
        }
        // D-090 part 1: a detail is read only together with its status. Under any other status it
        // leaves that status's general handling in place.
        if (error.status === STATUS_CODE.WRONG_STATE && error.detail_code === DETAIL_CODE.DISPLAY_UNAVAILABLE) {
            return this.#layout_refused("DISPLAY_UNAVAILABLE", `${error.message}: the Gauge's display did not start`);
        }
        if (error.status === STATUS_CODE.WRONG_STATE && error.detail_code === DETAIL_CODE.NOT_PROVISIONED) {
            return this.#layout_refused("NOT_PROVISIONED", `${error.message}: provision the Gauge first`);
        }
        return error;
    }

    #layout_refused(refusal: InstallRefusal, message: string): ConsoleError {
        return new ConsoleError("LAYOUT_REFUSED", message, { kind: "layout_refused", refusal });
    }

    async #layout_status(
        record: InstallTarget,
        hello: HelloResponse,
        objects: GetObjectStatusResponse,
        gauge_dictionary_hex: string
    ): Promise<DisplayLayoutStatus> {
        const layouts = new LayoutStore(record.layouts_root);
        const assignment = await layouts.assignment(record.device_id_hex);
        const console_dictionary_hex = hex_of(dictionary_sha256_of(await this.#deps.load_dictionary()));
        // A project provisions with the Console's dictionary: it holds no other of its own.
        const decision = dictionary_decision(gauge_dictionary_hex, console_dictionary_hex, this.#store === null ? null : console_dictionary_hex);
        const status = await layout_status_of(objects, {
            device_id_hex: record.device_id_hex,
            record_name: record.name,
            in_project: record.in_project,
            dictionary: {
                gauge_sha256_hex: gauge_dictionary_hex,
                console_sha256_hex: console_dictionary_hex,
                match: decision.match,
                message: decision.message
            },
            hardware: hello.hardware_revision,
            firmware: hello.firmware_version,
            installed_history: assignment.installed.map((entry) => entry.sha256_hex),
            describe: async (sha256_hex) => {
                const document = await layouts.describe(sha256_hex);
                return { kept: document !== null, document };
            }
        });
        this.#known_gauges.set(record.device_id_hex, {
            wire_profile: status.panel?.wire_profile ?? 0,
            max_encoded_bytes: status.max_encoded_bytes,
            active_sha256_hex: status.active?.sha256_hex ?? null,
            supported_formats: [...status.supported_formats],
            image: gauge_image_of(objects),
            dictionary_sha256_hex: gauge_dictionary_hex
        });
        return status;
    }

    // --- Hub commands (MVP step 7) -------------------------------------------------------------

    /** `ExecuteCommand(GetStatus)` with the zero nonce: the report, and the nonce learned. */
    async hub_get_status(request: HubStatusRequest): Promise<HubStatus> {
        const store = this.#require_store();
        const plan = await this.#telemetry_plan();
        return this.#with_hub(store, request.device_handle, async (connection) => {
            const report = await this.#read_status(store, connection);
            return this.#hub_status(store, connection, report, plan);
        });
    }

    async hub_execute_command(request: HubCommandRequest): Promise<HubCommandResponse> {
        const store = this.#require_store();
        const plan = await this.#telemetry_plan();
        const command = request.command;
        return this.#with_hub(store, request.device_handle, async (connection) => {
            // A mutation needs the Hub's current nonce, and the wildcard is GetStatus's alone.
            if (connection.boot_nonce === null) {
                await this.#read_status(store, connection);
            }
            const sent_nonce = connection.boot_nonce;
            const exchange = await this.#execute(connection, store, to_protocol_command(command), command.kind);
            const answer = this.#answer_of(exchange, command.kind);
            const refused = refusal_of(answer);
            if (refused !== null) {
                throw await this.#refusal(store, connection, plan, command, exchange.request_id, sent_nonce, refused);
            }
            let hub_status: HubStatus | null = null;
            if (mutates(command.kind)) {
                // The status after the change, so the window shows what the Hub now holds.
                try {
                    hub_status = this.#hub_status(store, connection, await this.#read_status(store, connection), plan);
                } catch {
                    hub_status = null;
                }
            }
            return {
                command: command.kind,
                request_id: exchange.request_id,
                attempts: exchange.attempts,
                state_revision: answer.result?.state_revision ?? 0,
                hub_status
            };
        });
    }

    /** Holds the port for one command's exchanges, on the connection a live view may share. */
    async #with_hub<T>(store: ProjectStore, device_handle: string, work: (connection: DeviceConnection) => Promise<T>): Promise<T> {
        const entry = this.#require_handle(device_handle);
        if (this.#busy.has(entry.open_path)) {
            throw new ConsoleError("DEVICE_BUSY", "provisioning holds this device; commands wait until it finishes");
        }
        const lease = this.#connection_for(store, entry.open_path).lease();
        try {
            const hello = await lease.connect();
            if (hello.device_kind !== DEVICE_ROLE.HUB) {
                throw new ConsoleError("WRONG_DEVICE_KIND", "only the Hub takes commands, and this device is not a Hub");
            }
            if (hex_of(hello.device_id) !== store.document.hub_device_id_hex ||
                hex_of(hello.project_id) !== store.document.project_id_hex ||
                hello.provisioning_state === PROVISIONING_STATE.FACTORY) {
                throw new ConsoleError("NOT_IN_PROJECT", "this Hub is not the open project's provisioned Hub");
            }
            if (hello.provisioning_state === PROVISIONING_STATE.FAULTED) {
                // D-087: it refuses every mutation anyway; say why before asking.
                throw new ConsoleError("NOT_IN_PROJECT", "configuration fault: provision again");
            }
            return await work(lease.connection);
        } finally {
            await lease.release();
        }
    }

    async #execute(
        connection: DeviceConnection,
        store: ProjectStore,
        command: Command,
        kind: HubCommandKind,
        boot_nonce?: Uint8Array
    ): Promise<CommandExchange> {
        const what = COMMAND_TITLES[kind];
        try {
            return await connection.execute(
                boot_nonce === undefined
                    ? { project_revision: store.revision, command }
                    : { project_revision: store.revision, command, boot_nonce },
                what
            );
        } catch (error: unknown) {
            if (error instanceof CommandUnansweredError) {
                throw new ConsoleError("COMMAND_UNANSWERED", error.message);
            }
            if (error instanceof CommandNotSentError) {
                throw new ConsoleError("INTERNAL", error.message);
            }
            throw error;
        }
    }

    /** An answer that did not decode is a failure, never a success (D-083). */
    #answer_of(exchange: CommandExchange, kind: HubCommandKind): ExecuteCommandResponse {
        const answer = exchange.arrival.command;
        if (answer === null) {
            throw new ConsoleError(
                "DEVICE_REFUSED",
                `the Hub's answer to ${COMMAND_TITLES[kind]} did not decode, or answered another request, so nothing is taken to have run`,
                { kind: "device_refused", stage: COMMAND_TITLES[kind], status: STATUS_CODE.INTERNAL_ERROR, detail_code: 0, human_detail: "" }
            );
        }
        return answer;
    }

    /** GetStatus with the zero nonce, whatever nonce the Console holds: the bootstrap. */
    async #read_status(store: ProjectStore, connection: DeviceConnection): Promise<StatusReport> {
        const exchange = await this.#execute(connection, store, { kind: "get_status", args: {} }, "get_status", wildcard_boot_nonce());
        const answer = this.#answer_of(exchange, "get_status");
        const refused = refusal_of(answer);
        if (refused !== null || answer.report === null) {
            const status = refused?.status ?? STATUS_CODE.OK;
            const detail_code = refused?.detail_code ?? 0;
            throw new ConsoleError(
                "DEVICE_REFUSED",
                refused === null
                    ? "the Hub answered GetStatus OK without a status report"
                    : `GetStatus refused: ${status_name(status)}/${detail_name(detail_code)}. ${refusal_words("get_status", status, detail_code, null)}`,
                { kind: "device_refused", stage: "GetStatus", status, detail_code, human_detail: refused?.human_detail ?? "" }
            );
        }
        return answer.report;
    }

    #hub_status(store: ProjectStore, connection: DeviceConnection, report: StatusReport, plan: TelemetryPlan): HubStatus {
        return hub_status_of(report, {
            project_id_hex: store.document.project_id_hex,
            console_project_revision: store.revision,
            dictionary_sha256_hex: this.#labels === null ? "" : hex_of(this.#labels.identity),
            telemetry_plan: plan,
            known_nonce: connection.boot_nonce
        });
    }

    async #refusal(
        store: ProjectStore,
        connection: DeviceConnection,
        plan: TelemetryPlan,
        command: HubCommand,
        request_id: number,
        sent_nonce: Uint8Array | null,
        refused: Refused
    ): Promise<ConsoleError> {
        const code = refusal_code(command.kind, refused.status, refused.detail_code);
        const plan_id = command.kind === "select_telemetry_plan" || command.kind === "start_log" ? command.plan_id : null;
        let words = refusal_words(command.kind, refused.status, refused.detail_code, plan_id);
        let changed: "boot" | "revision" | "unknown" | null = null;
        let hub_status: HubStatus | null = null;
        if (code === "HUB_STATE_CHANGED") {
            // docs/17 steps 3 and 5 give a stale nonce and a stale revision this one answer. The
            // client has forgotten the nonce; the status read now says which it was.
            let fresh: StatusReport | null = null;
            try {
                fresh = await this.#read_status(store, connection);
                hub_status = this.#hub_status(store, connection, fresh, plan);
            } catch {
                fresh = null;
            }
            changed = what_changed(sent_nonce, fresh, store.revision);
            words = state_changed_words(command.kind, changed, fresh, store.revision);
        }
        const detail: IpcErrorDetail = {
            kind: "hub_command",
            command: command.kind,
            request_id,
            status: refused.status,
            status_name: status_name(refused.status),
            detail_code: refused.detail_code,
            detail_name: detail_name(refused.detail_code),
            human_detail: refused.human_detail,
            changed,
            hub_status
        };
        return new ConsoleError(code, `${COMMAND_TITLES[command.kind]} refused: ${detail.status_name}/${detail.detail_name}. ${words}`, detail);
    }

    async #telemetry_plan(): Promise<TelemetryPlan> {
        if (this.#plan === null) {
            await this.#dictionary_labels();
            this.#plan = read_telemetry_plan(await this.#deps.load_dictionary());
        }
        return this.#plan;
    }

    // --- internals -----------------------------------------------------------------------------

    #backends(): SecretBackends {
        // The Electron Console never reads the 0600 file except to migrate out of it.
        return { os_protected: this.#deps.secret_store, allow_headless_file: false };
    }

    #require_secret_store(): void {
        if (!this.#deps.secret_store_available()) {
            throw new ConsoleError(
                "SECRET_STORE_UNAVAILABLE",
                `${this.#deps.secret_store.backend_description} reports no OS-protected encryption; no project keys can be stored`
            );
        }
    }

    #require_store(): ProjectStore {
        if (this.#store === null) {
            throw new ConsoleError("NO_PROJECT_OPEN", "open or create a project first");
        }
        return this.#store;
    }

    #require_handle(handle: string): HandleEntry {
        const entry = this.#handles.get(handle);
        if (entry === undefined) {
            throw new ConsoleError("UNKNOWN_DEVICE_HANDLE", `${handle} is not from the last discovery; discover again`);
        }
        return entry;
    }

    /** Provisioning holds the port, or a live view or a command holds its connection. */
    #is_busy(open_path: string): boolean {
        return this.#busy.has(open_path) || (this.#connections.get(open_path)?.in_use ?? false);
    }

    #connection_for(store: ProjectStore, open_path: string): DeviceConnection {
        let connection = this.#connections.get(open_path);
        if (connection === undefined) {
            const session = this.#deps.session_options;
            const options: Partial<ConnectionOptions> = {
                sender_id: store.console_id,
                command_attempts: this.#deps.command_attempts,
                ...(session.request_timeout_ms === undefined ? {} : { request_timeout_ms: session.request_timeout_ms }),
                ...(session.reconnect_attempts === undefined ? {} : { reconnect_attempts: session.reconnect_attempts }),
                ...(session.reconnect_delay_ms === undefined ? {} : { reconnect_delay_ms: session.reconnect_delay_ms }),
                ...(session.slcan_probe_ms === undefined ? {} : { slcan_probe_ms: session.slcan_probe_ms }),
                ...(session.random_request_id === undefined ? {} : { random_request_id: session.random_request_id })
            };
            connection = new DeviceConnection(this.#deps.make_link(open_path), options);
            this.#connections.set(open_path, connection);
        }
        return connection;
    }

    async #with_device<T>(open_path: string, work: () => Promise<T>): Promise<T> {
        if (this.#is_busy(open_path)) {
            throw new ConsoleError("DEVICE_BUSY", "another operation holds this device: a provisioning, a layout install, a live view or a Hub command");
        }
        this.#busy.add(open_path);
        try {
            return await work();
        } finally {
            this.#busy.delete(open_path);
        }
    }

    async #mutate(change: (store: ProjectStore) => void): Promise<ProjectSummary> {
        const store = this.#require_store();
        try {
            change(store);
        } catch (error: unknown) {
            await this.#reload();
            throw error;
        }
        await store.save();
        return this.#summary();
    }

    async #reload(): Promise<void> {
        if (this.#store !== null) {
            this.#store = await ProjectStore.open(this.#store.directory, this.#backends());
        }
    }

    async #dictionary_labels(): Promise<DictionaryLabels> {
        if (this.#labels === null) {
            const text = await this.#deps.load_dictionary();
            this.#labels = read_dictionary_labels(text);
            this.#dictionary_text = text;
        }
        return this.#labels;
    }

    #device_summary(store: ProjectStore, record: DeviceRecord, admitted = provisioned_hub_roster(store)): DeviceSummary {
        return {
            name: record.name,
            role: record.role,
            device_id_hex: record.device_id_hex,
            factory_mac_hex: record.factory_mac_hex,
            hardware: record.hardware,
            logical_address: record.logical_address,
            provisioned_revision: record.provisioned_revision,
            needs_provisioning: store.needs_provisioning(record),
            in_hub_roster: record.role === "gauge" && record.factory_mac_hex !== null,
            in_provisioned_hub_roster: record.role === "gauge" && admitted.has(record.device_id_hex),
            pending_transaction_id_hex: record.pending_transaction?.transaction_id_hex ?? null
        };
    }

    async #summary(): Promise<ProjectSummary> {
        const store = this.#require_store();
        const labels = await this.#dictionary_labels();
        const document = store.document;
        const admitted = provisioned_hub_roster(store);
        return {
            directory: store.directory,
            name: document.name,
            project_id_hex: document.project_id_hex,
            console_id_hex: document.console_id_hex,
            project_revision: document.project_revision,
            hub_device_id_hex: document.hub_device_id_hex,
            espnow_channel: document.espnow_channel,
            secret_store_kind: store.secret_store_kind,
            secret_store_backend: store.secrets_description,
            dictionary: { name: labels.name, sha256_hex: hex_of(labels.identity) },
            devices: document.devices.map((record) => this.#device_summary(store, record, admitted)),
            display_brightness_percent: store.display_brightness_percent
        };
    }

    #unprobed(handle: string, group: UsbDeviceGroup, busy: boolean): DiscoveredDevice {
        return {
            device_handle: handle,
            usb: this.#usb_of(group, null),
            identification: "not_probed",
            busy,
            hello: null,
            compatibility: null,
            relation: this.#store === null ? "no_project" : "factory",
            record_name: null
        };
    }

    #usb_of(group: UsbDeviceGroup, port: SerialPortDescriptor | null): DiscoveredDevice["usb"] {
        return {
            device_key: group.device_key,
            vendor_id: group.vendor_id,
            product_id: group.product_id,
            serial_number: group.serial_number,
            has_stable_key: group.has_stable_key,
            port_path: port?.path ?? null,
            port_paths: group.ports.map((candidate) => candidate.path)
        };
    }

    /** SLCAN query first, then Hello, on each interface in the defined probe order. */
    async #probe(handle: string, group: UsbDeviceGroup): Promise<DiscoveredDevice> {
        let saw_slcan = false;
        for (const port of select_probe_candidates(group)) {
            const session = new ProvisionSession(this.#deps.make_link(port.open_path), this.#deps.probe_options);
            try {
                const hello = await session.connect();
                return this.#identified(handle, group, port, hello);
            } catch (error: unknown) {
                if (error instanceof NotProductPortError) {
                    saw_slcan = true;
                } else if (error instanceof VersionMismatchError) {
                    return {
                        device_handle: handle,
                        usb: this.#usb_of(group, port),
                        identification: "incompatible",
                        busy: false,
                        hello: null,
                        compatibility: {
                            compatible: false,
                            console_major: PROTOCOL_MAJOR,
                            console_minor: PROTOCOL_MINOR,
                            device_major: error.device_major,
                            device_minor: error.device_minor
                        },
                        relation: this.#store === null ? "no_project" : "other_project",
                        record_name: null
                    };
                }
                // A silent interface (LinkLostError) or any other failure on one interface is
                // that interface's; try the next.
            } finally {
                await session.close();
            }
        }
        return {
            ...this.#unprobed(handle, group, false),
            identification: saw_slcan ? "slcan_only" : "silent"
        };
    }

    #identified(handle: string, group: UsbDeviceGroup, port: SerialPortDescriptor, hello: HelloResponse): DiscoveredDevice {
        const described = describe_hello(hello);
        let relation: DiscoveredDevice["relation"] = "no_project";
        let record_name: string | null = null;
        const store = this.#store;
        if (store !== null) {
            const faulted = described.provisioning_state === "faulted";
            if (described.device_id_hex === "") {
                // A faulted unit whose stored bundle would not even decode keeps no IDs.
                relation = faulted ? "faulted" : "factory";
            } else if (described.project_id_hex === store.document.project_id_hex) {
                // D-087: a faulted unit runs nothing, so it is never shown as this project's
                // healthy unit. It keeps its IDs, so it is still offered for its own record.
                relation = faulted ? "faulted" : "this_project";
                record_name = store.device_by_id(described.device_id_hex)?.name ?? null;
            } else {
                relation = "other_project";
            }
        }
        return {
            device_handle: handle,
            usb: this.#usb_of(group, port),
            identification: "product",
            busy: false,
            hello: described,
            compatibility: compatibility_of(hello),
            relation,
            record_name
        };
    }
}
