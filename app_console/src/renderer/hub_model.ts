// The Hub panel's state in the renderer, and what it shows: the Hub's status report and step 7's
// commands, each with its in-flight, done and refused state in words.
//
// Rules this module keeps, whatever the view offers:
//
//   - The status shown is the last one the Hub sent. A command that succeeded brings the status
//     read after it; when that read failed, or a command failed in a way that leaves the Hub's
//     state unknown, the status is marked as possibly out of date rather than left looking current.
//   - A refusal is shown as a refusal with the main process's words, never as done. In particular
//     `REQUEST_ID_CONFLICT` is refused, and `COMMAND_UNANSWERED` is "no answer", because the command
//     may or may not have run.
//   - The log commands' `NEEDS_STORAGE` is shown as what it is: this Hub has no log storage yet.
//   - What is decided here branches on the IPC error code and the status report's fields, never on
//     `human_detail`, which is only shown.
//
// No DOM and no IPC, so it is tested without a window.

import type {
    HubCommand,
    HubCommandKind,
    HubCommandResponse,
    HubStatus,
    IpcError,
    IpcErrorCode,
    LogMarkerKindName,
    ProjectSummary
} from "../ipc/console_ipc";
import type { Tone } from "./device_view";
import { describe_ipc_error } from "./error_wording";

export type CommandPhase = "in_flight" | "done" | "refused" | "unanswered" | "failed";

export interface CommandRun {
    kind: HubCommandKind;
    phase: CommandPhase;
    /** What the operator asked, in words: "Stop streaming". */
    asked: string;
    /** What happened, in words. */
    text: string;
    code: IpcErrorCode | null;
}

export interface HubPanelState {
    /** The Hub the status and the runs below are about; a handle from a discovery. */
    device_handle: string | null;
    status: HubStatus | null;
    /** Something since the status was read may have changed the Hub, or it could not be re-read. */
    status_stale: boolean;
    /** The latest run of each command. */
    runs: Partial<Record<HubCommandKind, CommandRun>>;
    /** One command at a time; the main process sends them in order anyway. */
    in_flight: HubCommandKind | null;
    /** `absent` once a log command answered `NEEDS_STORAGE`. */
    log_storage: "unknown" | "absent";
}

export const initial_hub_state = (): HubPanelState => ({
    device_handle: null,
    status: null,
    status_stale: false,
    runs: {},
    in_flight: null,
    log_storage: "unknown"
});

export const MARKER_TITLES: Readonly<Record<LogMarkerKindName, string>> = {
    generic: "Marker",
    run_start: "Run start",
    run_end: "Run end",
    fault: "Fault"
};

/** The operator's words for what a command asks. */
export const asked_words = (command: HubCommand | { kind: "get_status" }): string => {
    switch (command.kind) {
        case "get_status":
            return "Read the status";
        case "set_streaming":
            return command.enabled ? "Start streaming" : "Stop streaming";
        case "select_telemetry_plan":
            return `Select telemetry plan ${String(command.plan_id)}`;
        case "start_log":
            return command.label === "" ? "Start a log" : `Start a log labelled "${command.label}"`;
        case "stop_log":
            return "Stop the log";
        case "add_log_marker":
            return `Add a ${MARKER_TITLES[command.marker].toLowerCase()} marker`;
        case "get_log_status":
            return "Read the log status";
    }
};

const with_run = (state: HubPanelState, run: CommandRun, change: Partial<HubPanelState> = {}): HubPanelState => ({
    ...state,
    ...change,
    runs: { ...state.runs, [run.kind]: run }
});

/** A command or a status read leaves for this Hub. Another Hub's status is not kept. */
export const begin_command = (
    state: HubPanelState,
    device_handle: string,
    command: HubCommand | { kind: "get_status" }
): HubPanelState => {
    const same_hub = state.device_handle === device_handle;
    const base: HubPanelState = same_hub ? state : { ...initial_hub_state(), device_handle };
    return with_run(base, {
        kind: command.kind,
        phase: "in_flight",
        asked: asked_words(command),
        text: "Sent; waiting for the Hub's answer.",
        code: null
    }, { in_flight: command.kind });
};

export const status_read = (state: HubPanelState, status: HubStatus): HubPanelState =>
    with_run(state, {
        kind: "get_status",
        phase: "done",
        asked: asked_words({ kind: "get_status" }),
        text: `Read. State revision ${String(status.state_revision)}.`,
        code: null
    }, { status, status_stale: false, in_flight: null });

const LOG_STATUS_GAP = "The Hub answered OK, but its answer carries no log status for the Console to show " +
    "(ExecuteCommandResponse holds a StatusReport for GetStatus only).";

export const command_done = (state: HubPanelState, command: HubCommand, response: HubCommandResponse): HubPanelState => {
    const attempts = response.attempts > 1
        ? ` The same request went out ${String(response.attempts)} times before the Hub answered; it ran once.`
        : "";
    const text = command.kind === "get_log_status"
        ? `${LOG_STATUS_GAP}${attempts}`
        : `Done. The Hub's state revision is ${String(response.state_revision)}.${attempts}` +
            (response.hub_status === null ? " Reading the status afterwards failed, so the status below may be out of date." : "");
    const status = response.hub_status ?? state.status;
    return with_run(state, { kind: command.kind, phase: "done", asked: asked_words(command), text, code: null }, {
        status,
        status_stale: command.kind === "get_log_status" ? state.status_stale : response.hub_status === null,
        in_flight: null
    });
};

const REFUSALS: ReadonlySet<IpcErrorCode> = new Set<IpcErrorCode>([
    "DEVICE_REFUSED",
    "HUB_STATE_CHANGED",
    "NEEDS_STORAGE",
    "REQUEST_ID_CONFLICT",
    "WRONG_DEVICE_KIND",
    "NOT_IN_PROJECT",
    "DEVICE_BUSY",
    "NOT_PRODUCT_PORT",
    "VERSION_MISMATCH"
]);

const phase_of = (code: IpcErrorCode): CommandPhase => {
    if (code === "COMMAND_UNANSWERED") {
        return "unanswered";
    }
    return REFUSALS.has(code) ? "refused" : "failed";
};

export const command_failed = (
    state: HubPanelState,
    command: HubCommand | { kind: "get_status" },
    error: IpcError
): HubPanelState => {
    const words = describe_ipc_error(error);
    const phase = phase_of(error.code);
    const detail = error.detail;
    const fresh = detail?.kind === "hub_command" ? detail.hub_status : null;
    // A refusal changed nothing, so the status stands; an unanswered command may have changed it.
    let status_stale = state.status_stale || phase === "unanswered" || phase === "failed";
    if (fresh !== null) {
        status_stale = false;
    } else if (error.code === "HUB_STATE_CHANGED") {
        status_stale = true;
    }
    return with_run(state, {
        kind: command.kind,
        phase,
        asked: asked_words(command),
        text: `${words.title}. ${error.message}`,
        code: error.code
    }, {
        status: fresh ?? state.status,
        status_stale,
        in_flight: null,
        log_storage: error.code === "NEEDS_STORAGE" ? "absent" : state.log_storage
    });
};

// --- what is shown -----------------------------------------------------------------------------

export interface HubFact {
    term: string;
    detail: string;
    tone: Tone;
}

export interface CommandLine {
    asked: string;
    phase_label: string;
    tone: Tone;
    text: string;
}

export interface HubDisplay {
    heading: string;
    /** Empty before the first status. */
    facts: HubFact[];
    /** Why mutations are refused here, or null when they may be sent. */
    mutation_blocked: string | null;
    /** Why nothing may be sent, or null. */
    blocked: string | null;
    streaming: { on: boolean | null; can_start: boolean; can_stop: boolean };
    plan: { plan_id: number; name: string } | null;
    log_note: string;
    lines: Partial<Record<HubCommandKind, CommandLine>>;
}

const PHASE_WORDS: Readonly<Record<CommandPhase, { label: string; tone: Tone }>> = {
    in_flight: { label: "Waiting", tone: "neutral" },
    done: { label: "Done", tone: "good" },
    refused: { label: "Refused", tone: "bad" },
    unanswered: { label: "No answer", tone: "warn" },
    failed: { label: "Failed", tone: "bad" }
};

const CAN_MODE_WORDS: Readonly<Record<HubStatus["can_mode"], string>> = {
    listen_only: "Listen-only",
    diagnostic: "Diagnostic",
    unrestricted: "Unrestricted",
    programming: "Programming",
    unknown: "Unknown"
};

const short_hex = (hex: string): string => (hex.length > 12 ? `${hex.slice(0, 8)}…${hex.slice(-4)}` : hex);

export const format_uptime = (uptime_us: number): string => {
    const seconds = Math.floor(uptime_us / 1e6);
    const hours = Math.floor(seconds / 3600);
    const minutes = Math.floor((seconds % 3600) / 60);
    const rest = seconds % 60;
    return hours > 0
        ? `${String(hours)} h ${String(minutes)} min`
        : minutes > 0 ? `${String(minutes)} min ${String(rest)} s` : `${String(rest)} s`;
};

const status_facts = (status: HubStatus, log_storage: HubPanelState["log_storage"]): HubFact[] => {
    const faults = [
        status.storage_fault ? "storage fault" : null,
        status.configuration_fault ? "configuration fault" : null,
        status.last_error === 0 ? null : `last error ${String(status.last_error)}`
    ].filter((part): part is string => part !== null);
    const revisions_match = status.project_revision === status.console_project_revision;
    return [
        {
            term: "Project",
            detail: status.project_matches ? "This project" : `Another project, ${short_hex(status.project_id_hex)}`,
            tone: status.project_matches ? "good" : "bad"
        },
        {
            term: "Revision",
            detail: revisions_match
                ? `${String(status.project_revision)}, the project's`
                : `The Hub holds ${String(status.project_revision)}; the project is at ${String(status.console_project_revision)}`,
            tone: revisions_match ? "good" : "warn"
        },
        { term: "State revision", detail: String(status.state_revision), tone: "neutral" },
        { term: "Streaming", detail: status.streaming ? "On" : "Off", tone: status.streaming ? "good" : "warn" },
        {
            term: "Logging",
            detail: (status.logging ? "On" : "Off") + (log_storage === "absent" ? " (no log storage in this Hub build)" : ""),
            tone: "neutral"
        },
        { term: "CAN mode", detail: `${CAN_MODE_WORDS[status.can_mode]} (${String(status.can_mode_value)})`, tone: status.can_mode === "listen_only" ? "good" : "warn" },
        { term: "Faults", detail: faults.length === 0 ? "None" : faults.join(", "), tone: faults.length === 0 ? "good" : "bad" },
        {
            term: "Boot nonce",
            detail: status.boot_nonce_known ? `Known, boot ${status.boot_tag}…` : `Not known (boot ${status.boot_tag}…)`,
            tone: status.boot_nonce_known ? "good" : "warn"
        },
        {
            term: "Dictionary",
            detail: status.dictionary_matches ? `The project's, ${short_hex(status.dictionary_sha256_hex)}` : `Another, ${short_hex(status.dictionary_sha256_hex)}`,
            tone: status.dictionary_matches ? "good" : "bad"
        },
        { term: "Firmware", detail: status.fw_version === "" ? "Not reported" : status.fw_version, tone: "neutral" },
        { term: "Uptime", detail: format_uptime(status.uptime_us), tone: "neutral" }
    ];
};

export interface HubContext {
    project: ProjectSummary | null;
    /** The handle the view would send to, or null when no Hub of this project is attached. */
    device_handle: string | null;
    /** Another Console operation (a scan, a provisioning) is running, in words. */
    operation: string | null;
}

export const hub_display = (state: HubPanelState, context: HubContext): HubDisplay => {
    const status = state.device_handle === context.device_handle ? state.status : null;
    let blocked: string | null = null;
    if (context.project === null) {
        blocked = "Open a project first.";
    } else if (context.device_handle === null) {
        blocked = "Scan to find this project's Hub. Commands go only to the Hub, over its own USB port.";
    } else if (context.operation !== null) {
        blocked = `Wait: ${context.operation}.`;
    } else if (state.in_flight !== null) {
        blocked = `Waiting for the Hub's answer to "${state.runs[state.in_flight]?.asked ?? state.in_flight}".`;
    }
    let mutation_blocked = blocked;
    if (mutation_blocked === null && status !== null) {
        if (!status.project_matches) {
            mutation_blocked = "This Hub holds another project; the Console sends it no command.";
        } else if (status.project_revision !== status.console_project_revision) {
            mutation_blocked = `The Hub holds revision ${String(status.project_revision)} and the project is at ` +
                `${String(status.console_project_revision)}, so it would refuse every command. Provision the Hub first.`;
        }
    }
    const lines: Partial<Record<HubCommandKind, CommandLine>> = {};
    for (const [kind, run] of Object.entries(state.runs) as [HubCommandKind, CommandRun][]) {
        const words = PHASE_WORDS[run.phase];
        lines[kind] = { asked: run.asked, phase_label: words.label, tone: words.tone, text: run.text };
    }
    const facts = status === null ? [] : status_facts(status, state.log_storage);
    if (status !== null && state.status_stale) {
        facts.unshift({ term: "Note", detail: "This status may be out of date: read it again.", tone: "warn" });
    }
    return {
        heading: status === null ? "Status not read yet" : `Hub ${short_hex(status.hub_device_id_hex)}`,
        facts,
        mutation_blocked,
        blocked,
        streaming: {
            on: status?.streaming ?? null,
            can_start: mutation_blocked === null,
            can_stop: mutation_blocked === null
        },
        plan: status?.telemetry_plan ?? null,
        log_note: state.log_storage === "absent"
            ? "This Hub answered that it has no log storage, so it refuses every log command. In MVP the Console records the log: use Record in the live view (D-095)."
            : "Log commands need log storage on the Hub. A Hub build without it refuses them, and the Console says so.",
        lines
    };
};

/** The project's Hub among the discovered devices, by handle. */
export const project_hub_handles = (
    devices: readonly { device_handle: string; identification: string; relation: string; record_name: string | null; hello: { role: string | null } | null }[]
): string[] =>
    devices
        .filter((device) => device.identification === "product" && device.hello?.role === "hub" && device.relation === "this_project")
        .map((device) => device.device_handle);
