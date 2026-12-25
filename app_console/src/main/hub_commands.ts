// Step 7's commands as the main process speaks them: the IPC command to the protocol's, the Hub's
// `StatusReport` to public data, and every refusal to words.
//
// docs/17 § Live telemetry and commands is normative, and D-083 says what an answer carries. The
// preamble's status and detail code decide; `human_detail` is carried for a log line and the
// operator, and nothing here branches on it.
//
// Pure functions only, so `hub_commands.test.ts` checks each mapping without a device.

import type { CanModeName, HubCommand, HubCommandKind, HubStatus, LogMarkerKindName, TelemetryPlan } from "../ipc/console_ipc";
import type { Command } from "../protocol/commands";
import type { StatusReport } from "../protocol/messages";
import { DETAIL_CODE, STATUS_CODE } from "../protocol/usb_constants";
import { hex_of } from "../provisioning/project_store";

/** What the operator calls each command, in the words of `schema/control.proto`. */
export const COMMAND_TITLES: Readonly<Record<HubCommandKind, string>> = {
    get_status: "GetStatus",
    set_streaming: "SetStreaming",
    select_telemetry_plan: "SelectTelemetryPlan",
    start_log: "StartLog",
    stop_log: "StopLog",
    add_log_marker: "AddLogMarker",
    get_log_status: "GetLogStatus"
};

const LOG_COMMANDS: ReadonlySet<HubCommandKind> = new Set(["start_log", "stop_log", "add_log_marker", "get_log_status"]);

export const is_log_command = (kind: HubCommandKind): boolean => LOG_COMMANDS.has(kind);

/** `obduck.ctl.LogMarkerKind`. `UNSPECIFIED` is not a kind a Console sends. */
export const LOG_MARKER_KIND: Readonly<Record<LogMarkerKindName, number>> = {
    generic: 1,
    run_start: 2,
    run_end: 3,
    fault: 4
};

/** `StartLogCommand.label`'s nanopb bound. */
export const MAX_LOG_LABEL = 32;

export const to_protocol_command = (command: HubCommand): Command => {
    switch (command.kind) {
        case "set_streaming":
            return { kind: "set_streaming", args: { enabled: command.enabled } };
        case "select_telemetry_plan":
            return { kind: "select_telemetry_plan", args: { plan_id: command.plan_id } };
        case "start_log":
            return { kind: "start_log", args: { plan_id: command.plan_id, label: command.label } };
        case "stop_log":
            return { kind: "stop_log", args: {} };
        case "add_log_marker":
            return { kind: "add_log_marker", args: { kind: LOG_MARKER_KIND[command.marker] } };
        case "get_log_status":
            return { kind: "get_log_status", args: {} };
    }
};

/** `get_status` and `get_log_status` change nothing. */
export const mutates = (kind: HubCommandKind): boolean => kind !== "get_status" && kind !== "get_log_status";

// --- names -------------------------------------------------------------------------------------

const name_in = (table: Readonly<Record<string, number>>, value: number): string =>
    Object.entries(table).find(([, code]) => code === value)?.[0] ?? `UNKNOWN_${String(value)}`;

export const status_name = (status: number): string => name_in(STATUS_CODE, status);

export const detail_name = (detail_code: number): string => name_in(DETAIL_CODE, detail_code);

const CAN_MODES: readonly CanModeName[] = ["listen_only", "diagnostic", "unrestricted", "programming"];

export const can_mode_name = (value: number): CanModeName => CAN_MODES[value] ?? "unknown";

// --- the telemetry plan ------------------------------------------------------------------------

/**
 * The one plan an MVP Hub holds: its dictionary's topic, whose `plan_id` is `topic.id` (docs/17).
 * Read from the canonical text the project provisions with, so the Console names the same plan
 * the Hub's bundle carries.
 */
export const read_telemetry_plan = (dictionary: Uint8Array): TelemetryPlan => {
    const lines = Buffer.from(dictionary).toString("latin1").split("\n");
    const value_of = (key: string): string | null => {
        const line = lines.find((candidate) => candidate.startsWith(`${key}=`));
        return line === undefined ? null : line.slice(key.length + 1);
    };
    const id = Number(value_of("topic.id"));
    if (!Number.isInteger(id) || id < 0 || id > 0xffffffff) {
        throw new Error("the dictionary names no topic.id, so it defines no telemetry plan");
    }
    return { plan_id: id, name: value_of("topic.name") ?? `topic ${String(id)}` };
};

// --- the status report -------------------------------------------------------------------------

export interface StatusContext {
    project_id_hex: string;
    console_project_revision: number;
    dictionary_sha256_hex: string;
    telemetry_plan: TelemetryPlan;
    /** The nonce the client holds after reading this report. */
    known_nonce: Uint8Array | null;
}

const same_bytes = (left: Uint8Array, right: Uint8Array): boolean =>
    left.length === right.length && left.every((value, index) => value === right[index]);

export const hub_status_of = (report: StatusReport, context: StatusContext): HubStatus => {
    const project_id_hex = hex_of(report.project_id);
    const dictionary_sha256_hex = hex_of(report.dictionary_sha256);
    const known = context.known_nonce;
    return {
        project_id_hex,
        project_matches: project_id_hex === context.project_id_hex,
        hub_device_id_hex: hex_of(report.hub_device_id),
        project_revision: report.project_revision,
        console_project_revision: context.console_project_revision,
        state_revision: report.state_revision,
        boot_nonce_known: known !== null && same_bytes(known, report.boot_nonce),
        boot_tag: hex_of(report.boot_nonce.subarray(0, 4)),
        can_mode: can_mode_name(report.can_mode),
        can_mode_value: report.can_mode,
        streaming: report.streaming,
        logging: report.logging,
        storage_fault: report.storage_fault,
        configuration_fault: report.configuration_fault,
        last_error: report.last_error,
        dictionary_sha256_hex,
        dictionary_matches: dictionary_sha256_hex === context.dictionary_sha256_hex,
        fw_version: report.fw_version,
        uptime_us: report.uptime_us,
        telemetry_plan: context.telemetry_plan
    };
};

// --- refusals in words -------------------------------------------------------------------------

export type RefusalCode = "DEVICE_REFUSED" | "HUB_STATE_CHANGED" | "NEEDS_STORAGE" | "REQUEST_ID_CONFLICT";

/** Which IPC error a refusal is. `WRONG_STATE` with detail `NONE` is docs/17's steps 3 to 5 (D-083). */
export const refusal_code = (kind: HubCommandKind, status: number, detail_code: number): RefusalCode => {
    if (status === STATUS_CODE.REQUEST_ID_CONFLICT) {
        return "REQUEST_ID_CONFLICT";
    }
    if (status === STATUS_CODE.WRONG_STATE && detail_code === DETAIL_CODE.NONE) {
        return "HUB_STATE_CHANGED";
    }
    if (status === STATUS_CODE.WRONG_STATE && detail_code === DETAIL_CODE.NOT_IMPLEMENTED_IN_THIS_BUILD && is_log_command(kind)) {
        return "NEEDS_STORAGE";
    }
    return "DEVICE_REFUSED";
};

const NOTHING_APPLIED = "Nothing was applied.";

/** What a refusal means, for the operator. Every status code has words. */
export const refusal_words = (kind: HubCommandKind, status: number, detail_code: number, plan_id: number | null): string => {
    const what = COMMAND_TITLES[kind];
    switch (status) {
        case STATUS_CODE.REQUEST_ID_CONFLICT:
            return `The Hub holds a different command under this request ID, so it did not run ${what}. ${NOTHING_APPLIED} ` +
                "Request IDs are random, so this is a rare collision or another Console's command; read the status before sending again.";
        case STATUS_CODE.WRONG_STATE:
            if (detail_code === DETAIL_CODE.NONE) {
                return `The Hub refused ${what} as naming another boot or another project revision. ${NOTHING_APPLIED}`;
            }
            if (detail_code === DETAIL_CODE.NOT_IMPLEMENTED_IN_THIS_BUILD) {
                return is_log_command(kind)
                    ? `This Hub build has no log storage, so it refuses ${what}. In MVP the Console records the log instead (D-095). ${NOTHING_APPLIED}`
                    : `This Hub build does not implement ${what}. ${NOTHING_APPLIED}`;
            }
            if (detail_code === DETAIL_CODE.HELLO_REQUIRED) {
                return `The Hub had not finished Hello on this connection, so it refused ${what}. ${NOTHING_APPLIED} Read the status again.`;
            }
            return `The Hub is not in a state that allows ${what}. ${NOTHING_APPLIED}`;
        case STATUS_CODE.INVALID_ARGUMENT:
            return `The Hub could not read ${what} as sent. This is a fault in the Console, not in the Hub. ${NOTHING_APPLIED}`;
        case STATUS_CODE.UNSUPPORTED:
            return `The Hub does not support ${what}. ${NOTHING_APPLIED}`;
        case STATUS_CODE.PERMISSION_DENIED:
            if (detail_code === DETAIL_CODE.LOCAL_USB_ONLY) {
                return `The Hub accepts ${what} only from the Console on its own USB port. ${NOTHING_APPLIED}`;
            }
            if (detail_code === DETAIL_CODE.GAUGE_MAY_NOT_MUTATE) {
                return `The Hub took this connection for a Gauge's, and a Gauge may not change the Hub's state. ${NOTHING_APPLIED}`;
            }
            return `The Hub does not permit ${what} from this Console. ${NOTHING_APPLIED}`;
        case STATUS_CODE.BUSY:
            return `The Hub is busy and did not run ${what}. ${NOTHING_APPLIED} Try again.`;
        case STATUS_CODE.NOT_FOUND:
            return kind === "select_telemetry_plan" || kind === "start_log"
                ? `The Hub holds no telemetry plan ${String(plan_id)}: in MVP it holds only its dictionary's. ${NOTHING_APPLIED}`
                : `The Hub found nothing for ${what} to act on. ${NOTHING_APPLIED}`;
        case STATUS_CODE.INTERNAL_ERROR:
            return `The Hub has no boot identity or failed inside, so it accepts no command. ${NOTHING_APPLIED} This is a Hub fault; restarting it may clear it.`;
        case STATUS_CODE.OUT_OF_SPACE:
            return `The Hub has no room for ${what}. ${NOTHING_APPLIED}`;
        case STATUS_CODE.INTEGRITY_FAILED:
            return `The Hub found ${what} damaged. ${NOTHING_APPLIED}`;
        case STATUS_CODE.UNSUPPORTED_MAJOR:
            return `The Hub speaks another protocol major and refused ${what}. ${NOTHING_APPLIED}`;
        default:
            return `The Hub refused ${what} with a status this Console does not know. ${NOTHING_APPLIED}`;
    }
};

/** Why the Hub refused `WRONG_STATE`, judged from the status read after it. */
export const what_changed = (
    sent_nonce: Uint8Array | null,
    fresh: StatusReport | null,
    console_project_revision: number
): "boot" | "revision" | "unknown" => {
    if (fresh === null) {
        return "unknown";
    }
    if (sent_nonce !== null && !same_bytes(sent_nonce, fresh.boot_nonce)) {
        return "boot";
    }
    if (fresh.project_revision !== console_project_revision) {
        return "revision";
    }
    return "unknown";
};

export const state_changed_words = (
    kind: HubCommandKind,
    changed: "boot" | "revision" | "unknown",
    fresh: StatusReport | null,
    console_project_revision: number
): string => {
    const what = COMMAND_TITLES[kind];
    if (changed === "boot") {
        return `The Hub restarted since the Console learned its boot, so it refused ${what} as a command from the old boot. ` +
            `${NOTHING_APPLIED} The status was read again; send the command again if you still want it.`;
    }
    if (changed === "revision" && fresh !== null) {
        return `The Hub runs project revision ${String(fresh.project_revision)} and this project is at revision ` +
            `${String(console_project_revision)}, so it refused ${what}. ${NOTHING_APPLIED} ` +
            "Provision the Hub so it holds the project's revision, then send the command.";
    }
    return `The Hub refused ${what} as naming another boot or another project revision. ${NOTHING_APPLIED} ` +
        (fresh === null ? "Reading its status again failed too." : "The status was read again.");
};
