// The typed IPC contract between the Console's main process and its renderer.
//
// One module, imported by both sides: the main process registers a handler per method, the
// preload script exposes one bridge function per method, and the renderer calls them. Nothing
// else crosses the boundary. In particular:
//
//   - The renderer has no serial access. It names a device by the opaque `device_handle` a
//     discovery returned; only the main process knows which port that is and opens it.
//   - The renderer receives no secret. Every type below is public project data, device
//     identity, or progress text the session writes, none of which carries a key. A test in
//     `../main/console_service.test.ts` scans every answer for the project's keys.
//
// The channel for a method is `obduck:` followed by its name, so the sandboxed preload script,
// which cannot `require` this module at runtime, can build the channel from the method name
// and still have the compiler check both.
//
// Every method answers an `IpcResult`: a value, or an `IpcError` whose `code` is one the method
// declares. Electron flattens a thrown error to its message, so errors travel as data.
//
// This module must stay free of Node imports: the renderer bundle includes it.

import type { InstallRefusal } from "../display_install/install_session";
import type { DisplayDocument } from "../display_studio/domain/model";
import type { SecretStoreStatus } from "../main/ipc_channels";
import type { DeviceRoleName } from "../provisioning/project_store";
import type { RecordingStopReason } from "../recording/recording_format";
import type { SecretStoreKind } from "../secret_store/project_secrets";
import type { UsbDeviceGroup } from "../serial/serial_types";

// Type-only re-exports: erased from both bundles, so no Node module reaches the renderer.
export type { InstallRefusal } from "../display_install/install_session";
export type { DisplayDocument } from "../display_studio/domain/model";
export type { SecretStoreStatus } from "../main/ipc_channels";
export type { DeviceRoleName } from "../provisioning/project_store";
export type { RecordingStopReason } from "../recording/recording_format";
export type { SecretStoreKind } from "../secret_store/project_secrets";

export const IPC_CHANNEL_PREFIX = "obduck:";

/** Main-to-renderer events all travel on this one channel. */
export const CONSOLE_EVENT_CHANNEL = "obduck:event";
export type ConsoleEventChannel = typeof CONSOLE_EVENT_CHANNEL;

// --- errors -----------------------------------------------------------------------------------

export type IpcErrorCode =
    /** The request's shape is not the method's. A renderer bug, never an operator error. */
    | "INVALID_REQUEST"
    /** The method needs an open project. */
    | "NO_PROJECT_OPEN"
    | "PROJECT_EXISTS"
    | "PROJECT_NOT_FOUND"
    /** A typed project folder is relative once a leading `~` is expanded: the operator must give a
     * full path, since the main process's working directory is not one they chose. */
    | "RELATIVE_PATH"
    /** Another Console or `provision_cli` holds this project open (D-088). */
    | "PROJECT_LOCKED"
    /** The project file is not one this Console reads. */
    | "PROJECT_INVALID"
    /** Project directories may not be inside a git work tree. */
    | "INSIDE_REPOSITORY"
    /** The project's keys are in the bench tool's 0600 file; `project_migrate` moves them. */
    | "NEEDS_MIGRATION"
    /** The OS refuses to protect keys (for example Linux with no keyring). Nothing may proceed. */
    | "SECRET_STORE_UNAVAILABLE"
    /** A name taken, a wrong role, a full roster, a missing record. */
    | "RECORD_CONFLICT"
    /** The handle is from an earlier discovery; discover again. */
    | "UNKNOWN_DEVICE_HANDLE"
    /** Another operation holds this device. */
    | "DEVICE_BUSY"
    /** The port answered as SLCAN: it is the Hub's other interface. */
    | "NOT_PRODUCT_PORT"
    /** The port went away or stayed silent. */
    | "LINK_LOST"
    /** The device speaks another product-protocol major. */
    | "VERSION_MISMATCH"
    /** The device is not the role the operator asked for. */
    | "WRONG_DEVICE_KIND"
    /** The device holds an identity this project cannot provision over (another project, or
     * another record's unit). It is recovered by erasing its provisioning partitions
     * (prov_a, prov_b, prov_stage) with esptool, never all of flash: NVS holds the radio epoch. */
    | "DEVICE_IDENTITY"
    /** The device answered, and the answer is no. */
    | "DEVICE_REFUSED"
    /** The bundle builder refused at the desk what the device would refuse at commit. */
    | "BUNDLE_INVALID"
    /** The device is not provisioned in the open project, so it has nothing to show. */
    | "NOT_IN_PROJECT"
    /** `WRONG_STATE` with detail `NONE`: the command named another boot or another project
     * revision. Nothing was applied. The Console has read the Hub's status again; the detail
     * carries it and says which of the two it was. */
    | "HUB_STATE_CHANGED"
    /** A log command answered `WRONG_STATE`: this Hub build has no log storage (WP9). */
    | "NEEDS_STORAGE"
    /** The Hub holds a different command under this request ID. Never a success. */
    | "REQUEST_ID_CONFLICT"
    /** No answer came after every retry of the same bytes. The command may or may not have
     * run; each sets a state, so sending it again is safe. */
    | "COMMAND_UNANSWERED"
    /** No live view by that ID is running, so there is nothing to record. */
    | "NO_LIVE_VIEW"
    /** One recording at a time per project, and one is running (or the recording is still
     * running, so it cannot be exported yet). */
    | "RECORDING_ACTIVE"
    /** No recording by that ID: none running for stop and mark, no file for export. */
    | "RECORDING_NOT_FOUND"
    /** The file is not a recording this Console reads: no header, another format, or a
     * dictionary whose text does not hash to the SHA-256 its header names. */
    | "RECORDING_INVALID"
    /** The recording's file could not be created, read or written. */
    | "RECORDING_STORAGE"
    /** No unit the last scan found is this Gauge: a layout goes to a Gauge by its stable device
     * ID, never by port, so it must be attached and scanned. */
    | "DEVICE_NOT_ATTACHED"
    /** The Console refused to go on with a layout install, before sending or after reading the
     * Gauge's own answers: another device, no provisioning, another dictionary, another panel,
     * firmware without the object transfer. The detail names the refusal. */
    | "LAYOUT_REFUSED"
    /** The layout to install was neither compiled in this session nor kept in the project. */
    | "LAYOUT_NOT_FOUND"
    /** The project's layout folder could not be read or written. */
    | "LAYOUT_STORAGE"
    /** The operator cancelled the install. What the Gauge staged is kept, so Install resumes it. */
    | "INSTALL_CANCELLED"
    | "INTERNAL";

export type IpcErrorDetail =
    | { kind: "device_refused"; stage: string; status: number; detail_code: number; human_detail: string }
    | { kind: "version_mismatch"; device_major: number; device_minor: number }
    | { kind: "layout_refused"; refusal: InstallRefusal }
    /** A cancelled layout install: whether CommitObjectTransfer had gone out, so the Gauge may
     * have activated the layout. */
    | { kind: "install_cancelled"; commit_sent: boolean }
    /** PROJECT_LOCKED with no live holder: a stale lock that cannot be reclaimed because a previous
     * Console or `provision_cli` stopped while taking it over, leaving `reclaim_path` behind. The
     * operator removes both files by hand, and only when no other Console is running (D-088). */
    | { kind: "project_lock_reclaim_blocked"; lock_path: string; reclaim_path: string }
    | {
          kind: "hub_command";
          command: HubCommandKind;
          request_id: number;
          status: number;
          /** The status code's stable name, e.g. `WRONG_STATE`. */
          status_name: string;
          detail_code: number;
          detail_name: string;
          /** Diagnostic only: nothing branches on it. */
          human_detail: string;
          /** HUB_STATE_CHANGED: which changed, judged from the status read after the refusal. */
          changed: "boot" | "revision" | "unknown" | null;
          /** The status read after the refusal, or null when that read failed too. */
          hub_status: HubStatus | null;
      };

export interface IpcError<Code extends IpcErrorCode = IpcErrorCode> {
    code: Code;
    /** For the operator. Never carries a key. */
    message: string;
    detail: IpcErrorDetail | null;
}

export type IpcResult<Value, Code extends IpcErrorCode = IpcErrorCode> =
    | { ok: true; value: Value }
    | { ok: false; error: IpcError<Code> };

// --- public project data ---------------------------------------------------------------------

export interface DeviceSummary {
    name: string;
    role: DeviceRoleName;
    device_id_hex: string;
    factory_mac_hex: string | null;
    hardware: string | null;
    /** A Gauge's, 0x20 to 0x3F (D-084). Null for the Hub and a Bridge. */
    logical_address: number | null;
    provisioned_revision: number | null;
    /** The device needs a USB provisioning to hold what the project now says. */
    needs_provisioning: boolean;
    /** A Gauge's: whether the roster the Hub's next bundle carries lists it (it does once its
     * MAC is known). */
    in_hub_roster: boolean;
    /** A Gauge's: whether the configuration the Hub was last provisioned with admits it as the
     * project now describes it: the same ID, MAC and address, under the current broadcast key.
     * False before the Hub's first provisioning. A provisioned Gauge for which this is false is
     * "Waiting for vehicle unit". */
    in_provisioned_hub_roster: boolean;
    /** A transaction the Console wrote down and has not seen finish. */
    pending_transaction_id_hex: string | null;
}

export interface ProjectSummary {
    directory: string;
    name: string;
    project_id_hex: string;
    /** D-084: the Console's `sender_id`. */
    console_id_hex: string;
    project_revision: number;
    /** Reserved at creation, before the Hub is attached (docs/17). */
    hub_device_id_hex: string;
    espnow_channel: number;
    secret_store_kind: SecretStoreKind;
    /** Which store answered, for diagnostics. */
    secret_store_backend: string;
    /** The canonical dictionary the Console provisions and decodes with. */
    dictionary: { name: string; sha256_hex: string };
    devices: DeviceSummary[];
    /** D-101: the level every Gauge of the project shows, 20 to 100 %, or null for unset, when
     * each keeps its built-in level. A Gauge takes it at its next layout install. */
    display_brightness_percent: number | null;
}

// --- devices ---------------------------------------------------------------------------------

export type ProvisioningStateName = "factory" | "provisioned" | "pending-transaction" | "faulted" | "unknown";

/** What a device's Hello said, as public data. */
export interface DeviceHello {
    role: DeviceRoleName | null;
    device_kind: number;
    hardware: string;
    firmware: string;
    provisioning_state: ProvisioningStateName;
    factory_mac_hex: string;
    /** Empty on a factory device. */
    device_id_hex: string;
    project_id_hex: string;
    project_revision: number;
    pending_transaction_id_hex: string;
    max_bundle_bytes: number | null;
}

export interface ProtocolCompatibility {
    compatible: boolean;
    console_major: number;
    console_minor: number;
    /** The device's, when it said: from its Hello's range, or from a refusal under another major. */
    device_major: number | null;
    device_minor: number | null;
}

/**
 * How the device relates to the open project:
 *   factory        no stable ID yet; any record may be provisioned onto it.
 *   this_project   provisioned in the open project as `record_name`.
 *   other_project  provisioned in another project; recovered by erasing its provisioning
 *                  partitions with esptool, never all of flash.
 *   faulted        its stored configuration failed validation at boot (D-087), and it is not
 *                  another project's: it runs nothing and needs provisioning again, as
 *                  `record_name` when it still names this project's record.
 *   no_project     no project is open, so nothing can be said.
 */
export type ProjectRelation = "factory" | "this_project" | "other_project" | "faulted" | "no_project";

export interface DiscoveredDevice {
    /** Opaque, valid until the next discovery. The only way the renderer names a device. */
    device_handle: string;
    usb: {
        device_key: string;
        vendor_id: string | null;
        product_id: string | null;
        serial_number: string | null;
        /** False: the device cannot be recognised after a replug into another port. Show it. */
        has_stable_key: boolean;
        /** The interface that answered Hello, for display only. */
        port_path: string | null;
        /** Every serial port the OS listed for this device, for display only. A device with no
         * `vendor_id` is not a USB device (a Bluetooth serial port, say): it is never probed, and
         * its paths are all the window shows of it. */
        port_paths: string[];
    };
    /**
     * product        an interface answered Hello: `hello` is set.
     * incompatible   it answered under another product-protocol major.
     * slcan_only     only the Hub's SLCAN interface answered; no product interface found.
     * silent         no interface answered.
     * not_probed     not an Espressif vendor ID and `include_unknown_vendors` was off, or the
     *                device is busy with another operation (`busy` says which).
     */
    identification: "product" | "incompatible" | "slcan_only" | "silent" | "not_probed";
    busy: boolean;
    hello: DeviceHello | null;
    compatibility: ProtocolCompatibility | null;
    relation: ProjectRelation;
    /** The record this device is, when `relation` is `this_project` or `faulted`. */
    record_name: string | null;
}

// --- requests and answers --------------------------------------------------------------------

export interface ProjectCreateRequest {
    directory: string;
    name: string;
    espnow_channel: number;
}

export interface ProjectOpenRequest {
    directory: string;
}

export interface ProjectMigrateRequest {
    directory: string;
}

export interface ProjectMigrateResponse {
    keys_moved: number;
    from_version: number;
    project: ProjectSummary;
}

export interface ChooseDirectoryRequest {
    purpose: "create" | "open";
}

export interface DeviceNameRequest {
    name: string;
}

export interface DisplayBrightnessRequest {
    /** 20 to 100, or null to unset it (D-101). */
    brightness_percent: number | null;
}

export interface DiscoverRequest {
    /** Probe devices whose USB vendor is not Espressif's too. Off by default: probing writes
     * bytes, and an unknown serial device deserves not to receive them. */
    include_unknown_vendors: boolean;
}

export interface ProvisionRequest {
    device_handle: string;
    role: DeviceRoleName;
    /** The record's name; ignored for the Hub, whose record is bound to the reserved ID. A
     * factory Gauge or Bridge under a new name becomes a new record. */
    name: string;
}

export interface ProvisionResponse {
    device: DeviceSummary;
    revision: number;
    resumed: boolean;
    reconnects: number;
    project: ProjectSummary;
}

export interface LiveStartRequest {
    device_handle: string;
    requested_hz: number;
}

export interface LiveStartResponse {
    /** Names this live view in the events it sends. */
    live_id: string;
}

export interface LiveStopRequest {
    live_id: string;
}

export type EmptyRequest = Record<string, never>;

// --- Hub commands (MVP step 7) ----------------------------------------------------------------

/** `obduck.ctl.CanMode`, by name. "unknown" for a value this Console does not know. */
export type CanModeName = "listen_only" | "diagnostic" | "unrestricted" | "programming" | "unknown";

/** `obduck.ctl.LogMarkerKind`, the kinds a Console may send. */
export type LogMarkerKindName = "generic" | "run_start" | "run_end" | "fault";

/** The state-changing commands and `GetLogStatus`. `GetStatus` is `hub_get_status`. */
export type HubCommand =
    | { kind: "set_streaming"; enabled: boolean }
    | { kind: "select_telemetry_plan"; plan_id: number }
    | { kind: "start_log"; plan_id: number; label: string }
    | { kind: "stop_log" }
    | { kind: "add_log_marker"; marker: LogMarkerKindName }
    | { kind: "get_log_status" };

export type HubCommandKind = HubCommand["kind"] | "get_status";

/** The telemetry plan the project's dictionary defines: in MVP the Hub holds this one only. */
export interface TelemetryPlan {
    plan_id: number;
    name: string;
}

/** The Hub's `StatusReport`, as public data, beside what the open project says. */
export interface HubStatus {
    project_id_hex: string;
    /** The Hub's project is the open one. */
    project_matches: boolean;
    hub_device_id_hex: string;
    /** The revision the Hub's active configuration holds. */
    project_revision: number;
    /** The open project's revision, which every command carries. Commands are refused while
     * the two differ: the Hub then needs provisioning. */
    console_project_revision: number;
    state_revision: number;
    /** Whether the Console holds the Hub's current boot nonce, so a mutation can be sent. */
    boot_nonce_known: boolean;
    /** The first four bytes of the boot nonce, so the operator sees a restart. Not a key. */
    boot_tag: string;
    can_mode: CanModeName;
    can_mode_value: number;
    streaming: boolean;
    logging: boolean;
    storage_fault: boolean;
    configuration_fault: boolean;
    /** The stable error-code registry's value; zero means none. */
    last_error: number;
    dictionary_sha256_hex: string;
    /** The Hub's dictionary is the project's. */
    dictionary_matches: boolean;
    fw_version: string;
    uptime_us: number;
    /** The plan `select_telemetry_plan` and `start_log` name, from the project's dictionary. */
    telemetry_plan: TelemetryPlan;
}

export interface HubStatusRequest {
    device_handle: string;
}

export interface HubCommandRequest {
    device_handle: string;
    command: HubCommand;
}

export interface HubCommandResponse {
    command: HubCommand["kind"];
    /** The request ID every attempt carried. */
    request_id: number;
    /** How many times the same bytes went out: more than one after a timeout or a reconnect. */
    attempts: number;
    /** The Hub's state revision after the command; it moves only when the state did. */
    state_revision: number;
    /** The status read after the command, or null when that read failed. */
    hub_status: HubStatus | null;
}

// --- recordings (MVP step 8, D-095) ------------------------------------------------------------

/** One recording's progress, as the main process last reported it. */
export interface RecordingStatus {
    recording_id: string;
    /** The live view it records. */
    live_id: string;
    file_name: string;
    source: { role: "hub" | "bridge"; device_id_hex: string; record_name: string | null };
    state: "recording" | "stopped";
    started_wall_utc: string;
    /** On the main process's monotonic clock, from the start to now or to the stop. */
    duration_ms: number;
    /** Event records queued for the file: every event the live view received, less `console_dropped`. */
    events: number;
    /** The device's `dropped_since_last`, summed over the recorded events. */
    device_dropped: number;
    /** Events the live view received that the Console could not write (its queue was full). */
    console_dropped: number;
    markers: number;
    bytes_written: number;
    /** Set once stopped. */
    stop_reason: RecordingStopReason | null;
    /** Why, when the stop had a reason worth words (a storage error, a failed live view). */
    message: string | null;
}

/** A recording file in the project, from its header and, when it has one, its end record. */
export interface RecordingSummary {
    recording_id: string;
    file_name: string;
    bytes: number;
    /** The recording that is running now. */
    recording_now: boolean;
    /** Null when the header was read and its dictionary proven; otherwise why not. */
    problem: string | null;
    started_wall_utc: string | null;
    source: { role: "hub" | "bridge"; device_id_hex: string; record_name: string | null } | null;
    project_revision: number | null;
    dictionary: { name: string; sha256_hex: string } | null;
    granted_hz: number | null;
    /** Null when the file has no end record: it is running, or it was cut short. */
    end: {
        reason: RecordingStopReason;
        duration_ms: number;
        events: number;
        device_dropped: number;
        console_dropped: number;
        markers: number;
    } | null;
}

export interface RecordingStartRequest {
    live_id: string;
}

export interface RecordingStopRequest {
    recording_id: string;
}

export interface RecordingMarkRequest {
    recording_id: string;
    /** The operator's words, 1 to 200 characters. */
    label: string;
}

export interface RecordingListResponse {
    active: RecordingStatus | null;
    /** Newest first. */
    recordings: RecordingSummary[];
}

export interface RecordingExportRequest {
    recording_id: string;
}

export interface RecordingExportResponse {
    recording_id: string;
    /** Beside the recording, the same name with `.csv`. */
    csv_path: string;
    /** Data rows, one per record after the header. */
    rows: number;
    columns: number;
    /** The last line was torn by a cut and was left out. */
    torn_tail: boolean;
    /** The recording has its end record. */
    ended: boolean;
    /** Lines before the last that did not read: each was left out, and the rest exported. */
    corrupt_lines: number;
}

export interface RecordingSeriesRequest {
    recording_id: string;
    /** One or two dictionary signal names. */
    signal_names: string[];
}

/** Named signals of a recording over time: what Display Studio builds an xy reference run from. */
export interface RecordingSeriesResponse {
    recording_id: string;
    signal_names: string[];
    /** Requested names no event carried. */
    missing_signals: string[];
    /** One per event: its `console_ms`, and each signal's value in its dictionary unit, or null
     * where the event had none (invalid, or its group stale). */
    samples: { t_ms: number; values: (number | null)[] }[];
    /** The recording had more events than the Console returns; the rest were left out. */
    truncated: boolean;
    dictionary_sha256_hex: string;
}

// --- layouts on a Gauge (MVP step 7b, D-094) ---------------------------------------------------

/** `obduck.usb.ObjectBootOutcome`, by name; "unknown" for a value this Console has no name for. */
export type LayoutBootOutcome = "none" | "active" | "fell_back" | "refused" | "unknown";

/** A Gauge is named by the stable device ID of its project record, never by a port (D-094). */
export interface DisplayGaugeRequest {
    device_id_hex: string;
}

/** One display slot's bundle, and what the project knows of it. */
export interface StoredLayout {
    sha256_hex: string;
    encoded_size: number;
    format_version: number;
    /** The project, or for a Gauge outside it the Console, keeps this bundle by its hash, so it
     * can be installed again. */
    kept_in_project: boolean;
    /** The Display Studio document it was compiled from, when the project kept it. */
    document: { id: string; name: string; revision: number } | null;
}

/** What a Gauge says it shows, from Hello and `GetObjectStatus`, beside the project's record. */
export interface DisplayLayoutStatus {
    device_id_hex: string;
    /** The project record's name, or "Gauge" and the start of its stable ID when the Gauge is not
     * in the open project. */
    record_name: string;
    /** The Gauge is a record of the open project: its layouts are kept there. Otherwise they are
     * kept in the Console's own folder. */
    in_project: boolean;
    /** The dictionary the Gauge holds (GetStatus) against the one the Console compiles with. */
    dictionary: { gauge_sha256_hex: string; console_sha256_hex: string; match: boolean; message: string };
    hardware: string;
    firmware: string;
    /** The panel the Gauge identified at boot, or null when its display did not start. */
    panel: { wire_profile: number; profile_id: string | null; product_name: string | null; controller: string | null } | null;
    supported_formats: number[];
    max_encoded_bytes: number;
    active: StoredLayout | null;
    /** The other slot, when it holds a bundle valid for this Gauge. */
    previous: StoredLayout | null;
    boot_outcome: LayoutBootOutcome;
    boot_outcome_value: number;
    /** The rule that refused a stored bundle at boot. Diagnostic only. */
    boot_detail: string;
    /** No installed bundle is in use: the Gauge shows its built-in layout with a notice. */
    built_in_layout: boolean;
    /** The active bundle was compiled against the dictionary the Gauge holds now. */
    dictionary_current: boolean;
    /** A transfer the Gauge stages; empty when staging is clean. */
    pending_transaction_id_hex: string;
    /** The bundle the project recorded as installed last on this Gauge, or null. */
    recorded_sha256_hex: string | null;
    /** The bundle "Restore the previous layout" installs (D-094: rollback is a reinstall), or null when the
     * project keeps none to go back to. */
    reinstall_previous: StoredLayout | null;
}

/** A project Gauge by its stable ID, or any attached Gauge by the handle the last discovery gave
 * it, so one not yet provisioned can be identified too. */
export type DisplayIdentifyRequest =
    | {
          device_id_hex: string;
          /** 0 ends identification; otherwise 1 to 30000. */
          duration_ms: number;
      }
    | { device_handle: string; duration_ms: number };

export interface DisplayIdentifyResponse {
    /** Empty for a Gauge not yet provisioned. */
    device_id_hex: string;
    /** What the Gauge will show, clamped to 30 s; 0 when identification ended. */
    duration_ms: number;
    /** What the Gauge's identify screen shows: the first 8 hex digits of its stable ID, or, not
     * yet provisioned, the last 6 of its factory MAC. */
    shown_id: string;
}

export interface DisplayInstallPlanRequest {
    device_id_hex: string;
    /** The Display Studio document as the editor holds it. Untrusted: checked field by field. */
    document: DisplayDocument;
}

export interface DisplayPlanIssue {
    severity: "error" | "warning";
    /** The document validator's code, or the bundle rule a Gauge would name. */
    code: string;
    message: string;
}

/** The current layout compiled for one Gauge, judged at the desk. Nothing was sent. */
export interface DisplayInstallPlan {
    device_id_hex: string;
    record_name: string;
    document: { id: string; name: string; revision: number };
    /** The profile the bundle was compiled for. */
    display_profile_id: string;
    /** Set when the document was retargeted to the Gauge's panel, which shares its geometry. */
    retargeted_from: string | null;
    /** The Gauge's panel was known from its last status read; otherwise the document's is used. */
    panel_known: boolean;
    /** The desk would send it: no error below. */
    ok: boolean;
    issues: DisplayPlanIssue[];
    /** Null when the desk refused. */
    sha256_hex: string | null;
    encoded_size: number | null;
    /** The Gauge's limit, from its last status read. */
    max_encoded_bytes: number | null;
    dictionary_sha256_hex: string;
    /** The Gauge's last status read shows this bundle active already. */
    already_active: boolean;
    /** The brightness the bundle carries (D-101): the open project's level, 20 to 100, for one of
     * its Gauges, or null when unset, and the Gauge then keeps its built-in level. A Gauge the
     * open project does not hold, or any Gauge with no project open, gets null. */
    brightness_percent: number | null;
}

export interface DisplayInstallRequest {
    device_id_hex: string;
    /** A bundle compiled by `display_install_plan` in this session, or one the project keeps. */
    sha256_hex: string;
}

export interface DisplayInstallResponse {
    /** installed: the reconnecting Gauge reports it active. already_installed: it was active, so
     * nothing was sent. committed_unconfirmed: the commit was sent (answered, or its answer lost)
     * and the Gauge did not say what it runs: it did not come back, or another device or an
     * unreadable answer came instead. It may have activated the layout; read the status. */
    outcome: "installed" | "already_installed" | "committed_unconfirmed";
    sha256_hex: string;
    resumed: boolean;
    reconnects: number;
    message: string | null;
    /** What the Gauge reported after the install, or null when unconfirmed. */
    status: DisplayLayoutStatus | null;
}

export interface DisplayInstallCancelResponse {
    /** An install was running on that Gauge and has been stopped. */
    cancelled: boolean;
}

/**
 * connecting    opening the port and saying Hello.
 * checking      reading the dictionary and the object status.
 * beginning     opening or resuming the transfer.
 * transferring  sending chunks; `acknowledged_bytes` counts what the Gauge took.
 * committing    asking the Gauge to verify and activate.
 * restarting    the Gauge restarts to show the new layout.
 * confirming    reading what the reconnected Gauge runs.
 */
export type DisplayInstallPhase = "connecting" | "checking" | "beginning" | "transferring" | "committing" | "restarting" | "confirming";

/** Every method: its request, its answer, and the error codes it may return. */
export interface IpcMethods {
    choose_directory: { request: ChooseDirectoryRequest; response: string | null; errors: "INVALID_REQUEST" | "INTERNAL" };
    project_create: {
        request: ProjectCreateRequest;
        response: ProjectSummary;
        errors:
            | "INVALID_REQUEST"
            | "RELATIVE_PATH"
            | "PROJECT_EXISTS"
            | "PROJECT_LOCKED"
            | "INSIDE_REPOSITORY"
            | "SECRET_STORE_UNAVAILABLE"
            | "INTERNAL";
    };
    project_open: {
        request: ProjectOpenRequest;
        response: ProjectSummary;
        errors:
            | "INVALID_REQUEST"
            | "RELATIVE_PATH"
            | "PROJECT_NOT_FOUND"
            | "PROJECT_LOCKED"
            | "PROJECT_INVALID"
            | "INSIDE_REPOSITORY"
            | "NEEDS_MIGRATION"
            | "SECRET_STORE_UNAVAILABLE"
            | "INTERNAL";
    };
    /** Moves a bench project's keys out of its 0600 file into the OS store, then opens it. */
    project_migrate: {
        request: ProjectMigrateRequest;
        response: ProjectMigrateResponse;
        errors:
            | "INVALID_REQUEST"
            | "RELATIVE_PATH"
            | "PROJECT_NOT_FOUND"
            | "PROJECT_LOCKED"
            | "PROJECT_INVALID"
            | "INSIDE_REPOSITORY"
            | "SECRET_STORE_UNAVAILABLE"
            | "INTERNAL";
    };
    project_close: { request: EmptyRequest; response: null; errors: "INVALID_REQUEST" | "INTERNAL" };
    /** The open project, or null. */
    project_get: { request: EmptyRequest; response: ProjectSummary | null; errors: "INVALID_REQUEST" | "INTERNAL" };
    /** Adds a Gauge record (new ID, pair root, address); bumps the revision. */
    project_add_gauge: { request: DeviceNameRequest; response: ProjectSummary; errors: "INVALID_REQUEST" | "NO_PROJECT_OPEN" | "RECORD_CONFLICT" | "INTERNAL" };
    /** Adds a Bridge record; the revision stays (D-069). */
    project_add_bridge: { request: DeviceNameRequest; response: ProjectSummary; errors: "INVALID_REQUEST" | "NO_PROJECT_OPEN" | "RECORD_CONFLICT" | "INTERNAL" };
    /** A new unit in a Gauge's place: new ID, root and address; bumps the revision. */
    project_replace_gauge: { request: DeviceNameRequest; response: ProjectSummary; errors: "INVALID_REQUEST" | "NO_PROJECT_OPEN" | "RECORD_CONFLICT" | "INTERNAL" };
    /** Removes a Gauge or Bridge, rotates the broadcast key; bumps the revision. */
    project_remove_device: { request: DeviceNameRequest; response: ProjectSummary; errors: "INVALID_REQUEST" | "NO_PROJECT_OPEN" | "RECORD_CONFLICT" | "INTERNAL" };
    /** Sets or unsets the project's display brightness (D-101). The revision stays: no
     * provisioning bundle holds it, and each Gauge takes it at its next layout install. */
    project_set_display_brightness: { request: DisplayBrightnessRequest; response: ProjectSummary; errors: "INVALID_REQUEST" | "NO_PROJECT_OPEN" | "INTERNAL" };
    /** Enumerates USB devices and identifies each by probing (SLCAN query, then Hello), never by port order. */
    devices_discover: { request: DiscoverRequest; response: DiscoveredDevice[]; errors: "INVALID_REQUEST" | "INTERNAL" };
    device_provision: {
        request: ProvisionRequest;
        response: ProvisionResponse;
        errors:
            | "INVALID_REQUEST"
            | "NO_PROJECT_OPEN"
            | "UNKNOWN_DEVICE_HANDLE"
            | "DEVICE_BUSY"
            | "NOT_PRODUCT_PORT"
            | "LINK_LOST"
            | "VERSION_MISMATCH"
            | "WRONG_DEVICE_KIND"
            | "DEVICE_IDENTITY"
            | "DEVICE_REFUSED"
            | "BUNDLE_INVALID"
            | "RECORD_CONFLICT"
            | "INTERNAL";
    };
    live_start: {
        request: LiveStartRequest;
        response: LiveStartResponse;
        errors:
            | "INVALID_REQUEST"
            | "NO_PROJECT_OPEN"
            | "UNKNOWN_DEVICE_HANDLE"
            | "DEVICE_BUSY"
            | "NOT_PRODUCT_PORT"
            | "LINK_LOST"
            | "VERSION_MISMATCH"
            | "NOT_IN_PROJECT"
            | "DEVICE_REFUSED"
            | "INTERNAL";
    };
    live_stop: { request: LiveStopRequest; response: null; errors: "INVALID_REQUEST" | "INTERNAL" };
    /** `ExecuteCommand(GetStatus)` with the zero nonce: the Hub's report, and its boot nonce
     * learned for the commands that follow. Shares a live view's connection to the same Hub. */
    hub_get_status: {
        request: HubStatusRequest;
        response: HubStatus;
        errors:
            | "INVALID_REQUEST"
            | "NO_PROJECT_OPEN"
            | "UNKNOWN_DEVICE_HANDLE"
            | "DEVICE_BUSY"
            | "NOT_PRODUCT_PORT"
            | "LINK_LOST"
            | "VERSION_MISMATCH"
            | "WRONG_DEVICE_KIND"
            | "NOT_IN_PROJECT"
            | "DEVICE_REFUSED"
            | "COMMAND_UNANSWERED"
            | "INTERNAL";
    };
    /** One `ExecuteCommand` of step 7's operation set: a fresh random request ID, the project's
     * Console ID and revision, and the Hub's current boot nonce (read first when unknown). A
     * timeout or a reconnect resends the same bytes. Shares a live view's connection. */
    hub_execute_command: {
        request: HubCommandRequest;
        response: HubCommandResponse;
        errors:
            | "INVALID_REQUEST"
            | "NO_PROJECT_OPEN"
            | "UNKNOWN_DEVICE_HANDLE"
            | "DEVICE_BUSY"
            | "NOT_PRODUCT_PORT"
            | "LINK_LOST"
            | "VERSION_MISMATCH"
            | "WRONG_DEVICE_KIND"
            | "NOT_IN_PROJECT"
            | "DEVICE_REFUSED"
            | "HUB_STATE_CHANGED"
            | "NEEDS_STORAGE"
            | "REQUEST_ID_CONFLICT"
            | "COMMAND_UNANSWERED"
            | "INTERNAL";
    };
    /** Starts recording every event a running live view of the Hub or a Bridge receives, to a
     * file in the project's directory. Only the operator starts one; one at a time. */
    recording_start: {
        request: RecordingStartRequest;
        response: RecordingStatus;
        errors:
            | "INVALID_REQUEST"
            | "NO_PROJECT_OPEN"
            | "NO_LIVE_VIEW"
            | "RECORDING_ACTIVE"
            | "WRONG_DEVICE_KIND"
            | "RECORDING_STORAGE"
            | "INTERNAL";
    };
    /** Stops the running recording: writes its end record and flushes it to disk. */
    recording_stop: { request: RecordingStopRequest; response: RecordingStatus; errors: "INVALID_REQUEST" | "RECORDING_NOT_FOUND" | "INTERNAL" };
    /** Adds the operator's marker to the running recording. */
    recording_mark: { request: RecordingMarkRequest; response: RecordingStatus; errors: "INVALID_REQUEST" | "RECORDING_NOT_FOUND" | "INTERNAL" };
    /** The running recording, and every recording file in the project with its header summary. */
    recording_list: {
        request: EmptyRequest;
        response: RecordingListResponse;
        errors: "INVALID_REQUEST" | "NO_PROJECT_OPEN" | "RECORDING_STORAGE" | "INTERNAL";
    };
    /** Reads what an attached project Gauge shows: its panel, both display slots, the boot outcome
     * and any staged transfer. Holds the port as provisioning does, so a busy port is refused. */
    display_status: {
        request: DisplayGaugeRequest;
        response: DisplayLayoutStatus;
        errors:
            | "INVALID_REQUEST"
            | "NO_PROJECT_OPEN"
            | "NOT_IN_PROJECT"
            | "WRONG_DEVICE_KIND"
            | "DEVICE_NOT_ATTACHED"
            | "DEVICE_BUSY"
            | "NOT_PRODUCT_PORT"
            | "LINK_LOST"
            | "VERSION_MISMATCH"
            | "LAYOUT_REFUSED"
            | "DEVICE_REFUSED"
            | "INTERNAL";
    };
    /** `IdentifyGauge`: the Gauge shows its identify screen for `duration_ms`. */
    display_identify: {
        request: DisplayIdentifyRequest;
        response: DisplayIdentifyResponse;
        errors:
            | "INVALID_REQUEST"
            | "NO_PROJECT_OPEN"
            | "NOT_IN_PROJECT"
            | "WRONG_DEVICE_KIND"
            | "DEVICE_NOT_ATTACHED"
            | "UNKNOWN_DEVICE_HANDLE"
            | "DEVICE_BUSY"
            | "NOT_PRODUCT_PORT"
            | "LINK_LOST"
            | "VERSION_MISMATCH"
            | "LAYOUT_REFUSED"
            | "DEVICE_REFUSED"
            | "INTERNAL";
    };
    /** Compiles the editor's document for a project Gauge and judges it as the Gauge would. Sends
     * nothing; a desk refusal is in the answer, not an error. */
    display_install_plan: {
        request: DisplayInstallPlanRequest;
        response: DisplayInstallPlan;
        errors: "INVALID_REQUEST" | "NO_PROJECT_OPEN" | "NOT_IN_PROJECT" | "WRONG_DEVICE_KIND" | "DEVICE_NOT_ATTACHED" | "LAYOUT_STORAGE" | "INTERNAL";
    };
    /** Installs a planned or kept bundle on the attached Gauge: staging, chunks, commit, restart,
     * and the reconnecting Gauge's own report. Progress arrives as `display_install_progress`. */
    display_install: {
        request: DisplayInstallRequest;
        response: DisplayInstallResponse;
        errors:
            | "INVALID_REQUEST"
            | "NO_PROJECT_OPEN"
            | "NOT_IN_PROJECT"
            | "WRONG_DEVICE_KIND"
            | "DEVICE_NOT_ATTACHED"
            | "DEVICE_BUSY"
            | "NOT_PRODUCT_PORT"
            | "LINK_LOST"
            | "VERSION_MISMATCH"
            | "LAYOUT_REFUSED"
            | "DEVICE_REFUSED"
            | "LAYOUT_NOT_FOUND"
            | "LAYOUT_STORAGE"
            | "INSTALL_CANCELLED"
            | "INTERNAL";
    };
    /** Stops the install running on that Gauge. What it staged is kept for Install to resume. */
    display_install_cancel: { request: DisplayGaugeRequest; response: DisplayInstallCancelResponse; errors: "INVALID_REQUEST" | "INTERNAL" };
    /** Writes a recording as CSV beside it: one column per signal, no data as an empty cell. */
    recording_export: {
        request: RecordingExportRequest;
        response: RecordingExportResponse;
        errors:
            | "INVALID_REQUEST"
            | "NO_PROJECT_OPEN"
            | "RECORDING_ACTIVE"
            | "RECORDING_NOT_FOUND"
            | "RECORDING_INVALID"
            | "RECORDING_STORAGE"
            | "INTERNAL";
    };
    /** Reads one or two signals of a stopped recording as a time series. */
    recording_series: {
        request: RecordingSeriesRequest;
        response: RecordingSeriesResponse;
        errors:
            | "INVALID_REQUEST"
            | "NO_PROJECT_OPEN"
            | "RECORDING_ACTIVE"
            | "RECORDING_NOT_FOUND"
            | "RECORDING_INVALID"
            | "RECORDING_STORAGE"
            | "INTERNAL";
    };
}

export type IpcMethod = keyof IpcMethods;
export type IpcRequest<M extends IpcMethod> = IpcMethods[M]["request"];
export type IpcResponse<M extends IpcMethod> = IpcMethods[M]["response"];
export type IpcMethodErrors<M extends IpcMethod> = IpcMethods[M]["errors"];
export type IpcMethodResult<M extends IpcMethod> = IpcResult<IpcResponse<M>, IpcMethodErrors<M>>;

export const ipc_channel_of = (method: IpcMethod): string => `${IPC_CHANNEL_PREFIX}${method}`;

/** Every method, once. The compiler checks the list against `IpcMethods` both ways. */
export const IPC_METHODS = [
    "choose_directory",
    "project_create",
    "project_open",
    "project_migrate",
    "project_close",
    "project_get",
    "project_add_gauge",
    "project_add_bridge",
    "project_replace_gauge",
    "project_remove_device",
    "project_set_display_brightness",
    "devices_discover",
    "device_provision",
    "live_start",
    "live_stop",
    "hub_get_status",
    "hub_execute_command",
    "recording_start",
    "recording_stop",
    "recording_mark",
    "recording_list",
    "recording_export",
    "recording_series",
    "display_status",
    "display_identify",
    "display_install_plan",
    "display_install",
    "display_install_cancel"
] as const satisfies readonly IpcMethod[];

type UnlistedMethod = Exclude<IpcMethod, (typeof IPC_METHODS)[number]>;
// Fails to compile when a method is added to `IpcMethods` without being listed above.
export const IPC_METHODS_ARE_COMPLETE: [UnlistedMethod] extends [never] ? true : never = true;

// --- events ----------------------------------------------------------------------------------

/** One group's freshness and its members, as the device judged them (invariant 2). */
export interface LiveGroup {
    group_index: number;
    name: string;
    /** The Hub's age, ms; null when the group was never heard. */
    age_ms: number | null;
    /** The smallest `max_age_ms` the group's members declare (D-084 (2)); null when the dictionary
     * names no such group. The window ages the group from `age_ms` and blanks it past this. */
    max_age_ms: number | null;
    stale: boolean;
    signals: { slot: number; name: string; unit: string; valid: boolean; value: number | null }[];
}

export interface LiveTelemetry {
    /** The dictionary this event itself named, full hash. The main process forwards an event only
     * when it is the project's (invariant 1); the window shows it and checks it again. */
    dictionary_sha256_hex: string;
    /** The Hub's monotonic time, microseconds. Times and ages are the Hub's (D-069). */
    monotonic_us: number;
    sequence: number;
    /** Events the device coalesced since the last one it sent (latest wins). */
    dropped_since_last: number;
    /** Events the main process coalesced because the renderer had not taken the last one. */
    coalesced_in_console: number;
    groups: LiveGroup[];
}

/**
 * connecting     opening and subscribing.
 * live           subscribed; telemetry events follow.
 * reconnecting   the link went away; the main process keeps trying until stopped.
 * stopped        stopped by `live_stop` or a project close.
 * failed         gave up, with `message`, for a reason a retry cannot fix (another
 *                dictionary, another project, another protocol major).
 */
export type LiveState = "connecting" | "live" | "reconnecting" | "stopped" | "failed";

export type ConsoleEvent =
    | { type: "provision_progress"; device_handle: string; line: string }
    | {
          type: "live_state";
          live_id: string;
          state: LiveState;
          message: string | null;
          /** The dictionary values are named by (invariant 1): the project's. */
          dictionary: { name: string; sha256_hex: string };
          granted_hz: number | null;
      }
    | { type: "live_telemetry"; live_id: string; telemetry: LiveTelemetry }
    /** A recording started, stopped, took a marker, or ticked: about once a second while running. */
    | { type: "recording_state"; recording: RecordingStatus }
    /** A layout install moved on: a new phase, acknowledged bytes, or a line from the session. */
    | {
          type: "display_install_progress";
          device_id_hex: string;
          sha256_hex: string;
          phase: DisplayInstallPhase;
          acknowledged_bytes: number;
          total_bytes: number;
          line: string | null;
      };

// --- the preload bridge ----------------------------------------------------------------------

export type ConsoleApi = {
    [M in IpcMethod]: (request: IpcRequest<M>) => Promise<IpcMethodResult<M>>;
};

/** What `window.obduck_console` is. */
export interface ConsoleBridge {
    /** W0's two adapters, kept for the existing renderer. They reject on failure. */
    list_usb_devices: () => Promise<UsbDeviceGroup[]>;
    secret_store_status: () => Promise<SecretStoreStatus>;
    /** Every typed method. */
    api: ConsoleApi;
    /** Subscribes to main-process events; returns the unsubscribe function. */
    on_event: (listener: (event: ConsoleEvent) => void) => () => void;
    host_versions: { platform: string; electron: string; chrome: string; node: string };
}
