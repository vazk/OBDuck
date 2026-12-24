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

import { randomBytes } from "node:crypto";

import type {
    DeviceHello,
    DeviceSummary,
    DiscoveredDevice,
    DiscoverRequest,
    IpcErrorCode,
    IpcErrorDetail,
    LiveStartRequest,
    ProjectMigrateResponse,
    ProjectSummary,
    ProtocolCompatibility,
    ProvisioningStateName,
    ProvisionRequest,
    ProvisionResponse,
    ConsoleEvent
} from "../ipc/console_ipc";
import type { HelloResponse } from "../protocol/messages";
import { PROTOCOL_MAJOR, PROTOCOL_MINOR, PROVISIONING_STATE } from "../protocol/usb_constants";
import { hex_of, ProjectStore } from "../provisioning/project_store";
import type { DeviceRecord, SecretBackends } from "../provisioning/project_store";
import { prepare_provision, role_of_kind, run_provision } from "../provisioning/provision_flow";
import {
    NotProductPortError,
    ProvisionSession,
    VersionMismatchError
} from "../provisioning/provision_session";
import type { DeviceLink, SessionOptions } from "../provisioning/provision_session";
import { read_dictionary_labels } from "../provisioning/telemetry_view";
import type { DictionaryLabels } from "../provisioning/telemetry_view";
import type { SecretStore } from "../secret_store/secret_store";
import { select_probe_candidates } from "../serial/port_discovery";
import type { SerialPortDescriptor, UsbDeviceGroup } from "../serial/serial_types";
import { LiveView } from "./live_view";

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
    choose_directory: (purpose: "create" | "open") => Promise<string | null>;
    emit: (event: ConsoleEvent) => void;
    /** Session timing for provisioning and live views. */
    session_options: Partial<SessionOptions>;
    /** Session timing for discovery probes, which should give up quickly. */
    probe_options: Partial<SessionOptions>;
    live_flush_interval_ms: number;
    live_reconnect_delay_ms: number;
}

interface HandleEntry {
    device_key: string;
    open_path: string;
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

export class ConsoleService {
    readonly #deps: ConsoleServiceDependencies;
    #store: ProjectStore | null = null;
    #labels: DictionaryLabels | null = null;
    #handles = new Map<string, HandleEntry>();
    #last_discovery = new Map<string, DiscoveredDevice>();
    #busy = new Set<string>();
    #live = new Map<string, { view: LiveView; open_path: string }>();
    #next_handle = 1;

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
        this.#store = await ProjectStore.create(
            directory,
            { espnow_channel, name, secret_store: "os-protected" },
            this.#backends()
        );
        return this.#summary();
    }

    async open_project(directory: string): Promise<ProjectSummary> {
        this.#require_secret_store();
        await this.close_project();
        this.#store = await ProjectStore.open(directory, this.#backends());
        return this.#summary();
    }

    async migrate_project(directory: string): Promise<ProjectMigrateResponse> {
        this.#require_secret_store();
        await this.close_project();
        const report = await ProjectStore.migrate_to_os_protected(directory, this.#deps.secret_store);
        this.#store = await ProjectStore.open(directory, this.#backends());
        return { keys_moved: report.keys_moved, from_version: report.from_version, project: await this.#summary() };
    }

    async close_project(): Promise<null> {
        for (const live_id of Array.from(this.#live.keys())) {
            await this.stop_live(live_id);
        }
        this.#store = null;
        return null;
    }

    async get_project(): Promise<ProjectSummary | null> {
        return this.#store === null ? null : this.#summary();
    }

    async add_gauge(name: string): Promise<ProjectSummary> {
        return this.#mutate((store) => {
            store.add_gauge(name);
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
                ([, entry]) => entry.device_key === group.device_key && this.#busy.has(entry.open_path)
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
            if (!is_espressif && !request.include_unknown_vendors) {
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
            throw new ConsoleError("DEVICE_BUSY", "another operation holds this device");
        }
        this.#busy.add(entry.open_path);
        const live_id = `live-${randomBytes(6).toString("hex")}`;
        const session = new ProvisionSession(this.#deps.make_link(entry.open_path), {
            ...this.#deps.session_options,
            sender_id: store.console_id
        });
        const view = new LiveView({
            live_id,
            session,
            labels,
            requested_hz: request.requested_hz,
            emit: this.#deps.emit,
            check_device: async (checked) => {
                const device = checked.device;
                if (device === null || hex_of(device.project_id) !== store.document.project_id_hex ||
                    device.provisioning_state === PROVISIONING_STATE.FACTORY) {
                    throw new ConsoleError("NOT_IN_PROJECT", "the device is not provisioned in the open project");
                }
                await Promise.resolve();
            },
            flush_interval_ms: this.#deps.live_flush_interval_ms,
            reconnect_delay_ms: this.#deps.live_reconnect_delay_ms
        });
        try {
            await view.start();
        } catch (error: unknown) {
            this.#busy.delete(entry.open_path);
            await session.close();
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
        this.#busy.delete(live.open_path);
        return null;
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

    async #with_device<T>(open_path: string, work: () => Promise<T>): Promise<T> {
        if (this.#busy.has(open_path)) {
            throw new ConsoleError("DEVICE_BUSY", "another operation holds this device");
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
            this.#labels = read_dictionary_labels(await this.#deps.load_dictionary());
        }
        return this.#labels;
    }

    #device_summary(store: ProjectStore, record: DeviceRecord): DeviceSummary {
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
            pending_transaction_id_hex: record.pending_transaction?.transaction_id_hex ?? null
        };
    }

    async #summary(): Promise<ProjectSummary> {
        const store = this.#require_store();
        const labels = await this.#dictionary_labels();
        const document = store.document;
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
            devices: document.devices.map((record) => this.#device_summary(store, record))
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
            port_path: port?.path ?? null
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
            if (described.device_id_hex === "") {
                relation = "factory";
            } else if (described.project_id_hex === store.document.project_id_hex) {
                relation = "this_project";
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
