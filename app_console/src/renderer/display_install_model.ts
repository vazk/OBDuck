// What Display Studio's install pane shows, and when each of its controls is offered (D-094).
//
// Pure functions over the pane's state, the open project and the latest discovery, so every rule
// is tested without a window. The controller changes the state; `console_view.ts` draws what
// `install_display` returns and decides nothing.
//
// Rules it keeps:
//
//   - A Gauge is chosen from the project's records and named by its stable device ID. It is
//     usable only when the latest scan found a unit answering with that ID; a port is never
//     chosen.
//   - Install is offered only for a plan the desk accepted, compiled for the chosen Gauge, from
//     the document as it is now. An edit after compiling makes the plan stale.
//   - And only once the designer's state strip was shown for each view as it is now (EDITOR_NOTES,
//     "Preview states"), when the window says so. Resuming a transfer already begun is not held
//     back by it.
//   - One request at a time on the pane, except Cancel, which is offered while an install runs.
//   - A failed or cancelled install whose transfer the Gauge may still stage offers Resume, which
//     installs the same bundle again: the main process resumes from the Gauge's own staging, and
//     a bundle that turned out to be active already is not sent again.
//   - The Gauge's layout status is shown in words: active, fell back, built-in, refused, with the
//     boot detail, and "Reinstall previous" when the project keeps a bundle to go back to.

import type {
    ConsoleEvent,
    DiscoveredDevice,
    DisplayInstallPhase,
    DisplayInstallPlan,
    DisplayLayoutStatus,
    IpcErrorCode,
    LayoutBootOutcome,
    ProjectSummary,
    StoredLayout
} from "../ipc/console_ipc";
import type { Tone } from "./device_view";
import type { OperatorMessage } from "./error_wording";

export type DisplayRequest = "plan" | "status" | "identify" | "install";

export const MAX_INSTALL_LINES = 200;
export const IDENTIFY_DURATION_MS = 10000;

export interface DisplayInstallRun {
    device_id_hex: string;
    sha256_hex: string;
    /** What the operator asked for, in words: the document's name, or "the previous layout". */
    title: string;
    phase: DisplayInstallPhase;
    acknowledged_bytes: number;
    total_bytes: number;
    state: "running" | "installed" | "already_installed" | "unconfirmed" | "failed" | "cancelled";
    lines: string[];
    error: OperatorMessage | null;
    resumed: boolean;
    reconnects: number;
    /** A cancelled install's CommitObjectTransfer had gone out, as the main process said. */
    commit_sent: boolean;
}

export interface DisplayPanelState {
    /** The chosen Gauge's stable device ID. */
    device_id_hex: string | null;
    plan: DisplayInstallPlan | null;
    /** The document the plan was compiled from, as JSON, to tell an edit since. */
    planned_document: string | null;
    plan_stale: boolean;
    status: DisplayLayoutStatus | null;
    in_flight: DisplayRequest | null;
    cancelling: boolean;
    install: DisplayInstallRun | null;
    identified: { shown_id: string; duration_ms: number } | null;
}

export const initial_display_state = (): DisplayPanelState => ({
    device_id_hex: null,
    plan: null,
    planned_document: null,
    plan_stale: false,
    status: null,
    in_flight: null,
    cancelling: false,
    install: null,
    identified: null
});

/** The failures after which the Gauge may still stage the transfer: Install again resumes it. */
const RESUMABLE_CODES: readonly IpcErrorCode[] = ["LINK_LOST", "INSTALL_CANCELLED", "DEVICE_REFUSED", "DEVICE_BUSY"];

export const is_resumable = (code: IpcErrorCode): boolean => RESUMABLE_CODES.includes(code);

/** The phases from the moment CommitObjectTransfer went out: a cancel then may come after the
 * Gauge activated the layout, so only its status says what it runs. */
const COMMIT_SENT_PHASES: readonly DisplayInstallPhase[] = ["committing", "restarting", "confirming"];

export interface DisplayGaugeChoice {
    device_id_hex: string;
    name: string;
    provisioned: boolean;
    /** The latest scan found a unit answering with this ID. */
    attached: boolean;
    busy: boolean;
    label: string;
}

const attached_unit = (device_id_hex: string, devices: readonly DiscoveredDevice[]): DiscoveredDevice | null =>
    devices.find((device) => device.identification === "product" && device.hello?.device_id_hex === device_id_hex) ?? null;

/** The project's Gauges, each with whether the latest scan found it. */
export const display_gauges = (project: ProjectSummary | null, devices: readonly DiscoveredDevice[]): DisplayGaugeChoice[] =>
    (project?.devices ?? []).filter((record) => record.role === "gauge").map((record) => {
        const unit = attached_unit(record.device_id_hex, devices);
        const provisioned = record.provisioned_revision !== null;
        const state = !provisioned
            ? "not provisioned"
            : unit === null
                ? "not attached"
                : unit.busy ? "busy" : `attached · ${unit.usb.port_path ?? unit.device_handle}`;
        return {
            device_id_hex: record.device_id_hex,
            name: record.name,
            provisioned,
            attached: unit !== null,
            busy: unit?.busy ?? false,
            label: `${record.name} · ${record.device_id_hex.slice(0, 8)} · ${state}`
        };
    });

/** A progress event for the running install; anything else leaves the state as it was. */
export const install_progress_applied = (state: DisplayPanelState, event: ConsoleEvent): DisplayPanelState => {
    const run = state.install;
    if (event.type !== "display_install_progress" || run === null || run.state !== "running" ||
        run.device_id_hex !== event.device_id_hex || run.sha256_hex !== event.sha256_hex) {
        return state;
    }
    return {
        ...state,
        install: {
            ...run,
            phase: event.phase,
            acknowledged_bytes: event.acknowledged_bytes,
            total_bytes: event.total_bytes,
            lines: event.line === null ? run.lines : [...run.lines, event.line].slice(-MAX_INSTALL_LINES)
        }
    };
};

/** The pane after the editor's document changed: a plan from another document is stale. */
export const document_noted = (state: DisplayPanelState, document_json: string): DisplayPanelState =>
    state.plan === null || state.plan_stale || state.planned_document === document_json ? state : { ...state, plan_stale: true };

export const BOOT_OUTCOME_WORDS: Readonly<Record<LayoutBootOutcome, { label: string; tone: Tone; explanation: string }>> = {
    none: {
        label: "Built-in layout",
        tone: "neutral",
        explanation: "No layout is installed on this Gauge, so it shows its built-in layout with a notice."
    },
    active: {
        label: "Active",
        tone: "good",
        explanation: "The newest installed layout is the one on screen."
    },
    fell_back: {
        label: "Fell back",
        tone: "warn",
        explanation: "The newest installed layout was refused at boot, so the Gauge shows the one before it."
    },
    refused: {
        label: "Refused",
        tone: "bad",
        explanation: "Every installed layout was refused at boot, so the Gauge shows its built-in layout."
    },
    unknown: {
        label: "Unknown",
        tone: "warn",
        explanation: "The Gauge reported a boot outcome this Console has no name for."
    }
};

export const PHASE_WORDS: Readonly<Record<DisplayInstallPhase, string>> = {
    connecting: "Connecting",
    checking: "Checking the Gauge",
    beginning: "Opening the transfer",
    transferring: "Sending",
    committing: "Committing",
    restarting: "Gauge restarting",
    confirming: "Confirming"
};

const short_hash = (hex: string): string => `${hex.slice(0, 12)}…`;

const bytes_text = (bytes: number): string => (bytes < 10240 ? `${String(bytes)} bytes` : `${(bytes / 1024).toFixed(1)} KiB`);

const layout_text = (layout: StoredLayout | null): string => {
    if (layout === null) {
        return "none";
    }
    const name = layout.document === null ? "not compiled in this project" : `${layout.document.name} (revision ${String(layout.document.revision)})`;
    return `${name} · ${short_hash(layout.sha256_hex)}`;
};

const current_plan = (state: DisplayPanelState): DisplayInstallPlan | null =>
    state.plan !== null && state.plan.device_id_hex === state.device_id_hex ? state.plan : null;

const resumable_run = (state: DisplayPanelState): DisplayInstallRun | null => {
    const run = state.install;
    return run !== null && (run.state === "failed" || run.state === "cancelled") && run.device_id_hex === state.device_id_hex &&
        run.error !== null && is_resumable(run.error.code)
        ? run
        : null;
};

/**
 * What Install sends: the plan the desk accepted for the chosen Gauge from the document as it is
 * now, or, when none, the bundle of an install that may still be staged (Resume). Null when
 * neither.
 */
export const install_target = (state: DisplayPanelState): { sha256_hex: string; title: string; resume: boolean } | null => {
    const plan = current_plan(state);
    if (plan !== null && plan.ok && !state.plan_stale && plan.sha256_hex !== null) {
        const run = resumable_run(state);
        return { sha256_hex: plan.sha256_hex, title: plan.document.name, resume: run !== null && run.sha256_hex === plan.sha256_hex };
    }
    const run = resumable_run(state);
    return run === null ? null : { sha256_hex: run.sha256_hex, title: run.title, resume: true };
};

export interface DisplayFact {
    term: string;
    detail: string;
    tone: Tone;
}

export interface DisplayIssueLine {
    tone: Tone;
    text: string;
}

export interface InstallDisplay {
    gauges: DisplayGaugeChoice[];
    selected: string | null;
    gauge_note: string;
    can_scan: boolean;
    can_read_status: boolean;
    can_identify: boolean;
    can_plan: boolean;
    can_install: boolean;
    install_label: string;
    /** Why Install waits for the state strip, or empty. */
    strip_note: string;
    can_cancel: boolean;
    can_reinstall_previous: boolean;
    reinstall_label: string;
    status_heading: string;
    status_tone: Tone;
    status_explanation: string;
    status_facts: DisplayFact[];
    plan_summary: string;
    plan_tone: Tone;
    plan_issues: DisplayIssueLine[];
    progress: { visible: boolean; percent: number; text: string; tone: Tone };
    log: string;
}

export interface InstallContext {
    project: ProjectSummary | null;
    devices: readonly DiscoveredDevice[];
    /** A project or discovery operation is running. */
    operation: string | null;
    /** Whether Display Studio's state strip was shown for each view, and the views it was not. */
    strip?: { ready: boolean; missing: readonly string[] };
}

const status_facts = (status: DisplayLayoutStatus): DisplayFact[] => {
    const facts: DisplayFact[] = [
        {
            term: "Panel",
            detail: status.panel === null
                ? "display did not start"
                : status.panel.product_name ?? `profile ${String(status.panel.wire_profile)}, unknown to this Console`,
            tone: status.panel === null ? "bad" : "neutral"
        },
        { term: "Active", detail: status.built_in_layout ? "built-in layout" : layout_text(status.active), tone: "neutral" },
        { term: "Previous", detail: layout_text(status.previous), tone: "neutral" }
    ];
    if (status.active !== null) {
        facts.push({
            term: "Dictionary",
            detail: status.dictionary_current ? "current" : "changed since it was compiled: some widgets may show no data; recompile",
            tone: status.dictionary_current ? "good" : "warn"
        });
    }
    if (status.boot_detail !== "") {
        facts.push({ term: "Refused because", detail: status.boot_detail, tone: "warn" });
    }
    if (status.recorded_sha256_hex !== null && status.recorded_sha256_hex !== status.active?.sha256_hex) {
        facts.push({ term: "Project recorded", detail: `${short_hash(status.recorded_sha256_hex)}, which is not the one active`, tone: "warn" });
    }
    if (status.pending_transaction_id_hex !== "") {
        facts.push({ term: "Staged transfer", detail: short_hash(status.pending_transaction_id_hex), tone: "neutral" });
    }
    facts.push({ term: "Firmware", detail: `${status.firmware} · ${status.hardware}`, tone: "neutral" });
    return facts;
};

/** Everything the install pane shows, and which of its controls are offered. */
export const install_display = (state: DisplayPanelState, context: InstallContext): InstallDisplay => {
    const gauges = display_gauges(context.project, context.devices);
    const selected = gauges.find((gauge) => gauge.device_id_hex === state.device_id_hex) ?? null;
    const run = state.install;
    const running = run !== null && run.state === "running";
    const idle = state.in_flight === null && !running;
    const reachable = selected !== null && selected.provisioned && selected.attached && !selected.busy;

    let gauge_note: string;
    if (context.project === null) {
        gauge_note = "Open a project to install a layout on one of its Gauges.";
    } else if (gauges.length === 0) {
        gauge_note = "The project has no Gauge. Add one in Project & provisioning.";
    } else if (selected === null) {
        gauge_note = "Choose the Gauge to install on.";
    } else if (!selected.provisioned) {
        gauge_note = `${selected.name} is not provisioned yet. Provision it first: a layout needs its stable ID and dictionary.`;
    } else if (!selected.attached) {
        gauge_note = `Attach ${selected.name} by USB and scan. It is found by its stable ID, never by port.`;
    } else if (selected.busy) {
        gauge_note = `${selected.name} is busy with another operation.`;
    } else {
        gauge_note = `${selected.name} is attached.`;
    }

    const plan = current_plan(state);
    let plan_summary: string;
    let plan_tone: Tone = "neutral";
    if (plan === null) {
        plan_summary = "Compile the layout for this Gauge to see its size and the desk's check.";
    } else if (!plan.ok) {
        plan_summary = `Refused at the desk: nothing would be sent. ${plan.issues.filter((issue) => issue.severity === "error").length} error(s).`;
        plan_tone = "bad";
    } else {
        plan_summary = `${plan.document.name}: ${bytes_text(plan.encoded_size ?? 0)}` +
            (plan.max_encoded_bytes === null ? "" : ` of ${bytes_text(plan.max_encoded_bytes)}`) +
            ` · sha256 ${short_hash(plan.sha256_hex ?? "")}` +
            (plan.retargeted_from === null ? "" : ` · retargeted to this Gauge's panel`) +
            (plan.panel_known ? "" : " · panel not yet read: read the status to check it") +
            (plan.already_active ? " · already active on this Gauge" : "");
        plan_tone = plan.already_active ? "neutral" : "good";
        if (state.plan_stale) {
            plan_summary = `The layout changed since it was compiled. Compile again. (${plan_summary})`;
            plan_tone = "warn";
        }
    }
    const plan_issues: DisplayIssueLine[] = plan === null
        ? []
        : plan.issues.map((issue) => ({ tone: issue.severity === "error" ? "bad" : "warn", text: `${issue.code}: ${issue.message}` }));

    const resumable = resumable_run(state) !== null;
    const target = install_target(state);
    const strip_ok = context.strip === undefined || context.strip.ready || target?.resume === true;
    const previous = state.status !== null && state.status.device_id_hex === state.device_id_hex ? state.status.reinstall_previous : null;

    const status = state.status !== null && state.status.device_id_hex === state.device_id_hex ? state.status : null;
    const outcome = status === null ? null : BOOT_OUTCOME_WORDS[status.boot_outcome];

    let progress: InstallDisplay["progress"] = { visible: false, percent: 0, text: "", tone: "neutral" };
    if (run !== null && run.device_id_hex === state.device_id_hex) {
        const percent = run.total_bytes === 0 ? 0 : Math.min(100, Math.round((run.acknowledged_bytes * 100) / run.total_bytes));
        const counts = `${bytes_text(run.acknowledged_bytes)} of ${bytes_text(run.total_bytes)}`;
        const texts: Record<DisplayInstallRun["state"], [string, Tone]> = {
            running: [`${PHASE_WORDS[run.phase]} ${run.title}: ${counts}`, "neutral"],
            installed: [`Installed ${run.title}: the Gauge confirmed it after restarting` +
                (run.resumed ? ", resumed from an earlier transfer" : "") +
                (run.reconnects > 0 ? `, after ${String(run.reconnects)} reconnect(s)` : ""), "good"],
            already_installed: [`${run.title} was already active on this Gauge: nothing was sent`, "good"],
            unconfirmed: [`The commit was sent, and the Gauge has not confirmed it: it may have activated ${run.title}. Read its status.`, "warn"],
            failed: [`${run.title} was not installed: ${run.error?.title ?? "failed"}` + (resumable ? ". Resume continues the transfer." : ""), "bad"],
            cancelled: run.commit_sent || COMMIT_SENT_PHASES.includes(run.phase)
                ? [`Cancelled after the commit was sent: the Gauge may have activated ${run.title}. Read its status.`, "warn"]
                : [`Cancelled at ${counts}. Resume continues the transfer.`, "warn"]
        };
        const [text, tone] = texts[run.state];
        progress = { visible: true, percent: run.state === "installed" || run.state === "already_installed" ? 100 : percent, text, tone };
    }

    return {
        gauges,
        selected: selected?.device_id_hex ?? null,
        gauge_note,
        can_scan: context.operation === null && !running,
        can_read_status: idle && reachable,
        can_identify: idle && reachable,
        can_plan: idle && selected !== null && context.project !== null,
        can_install: idle && reachable && target !== null && strip_ok,
        install_label: target?.resume === true ? "Resume install" : "Install",
        strip_note: strip_ok || context.strip === undefined
            ? ""
            : `Show the state strip for ${context.strip.missing.map((name) => `"${name}"`).join(", ")} before installing: it shows each view in every state the Gauge draws.`,
        can_cancel: running && !state.cancelling,
        can_reinstall_previous: idle && reachable && previous !== null,
        reinstall_label: previous === null
            ? "Reinstall previous"
            : `Reinstall previous${previous.document === null ? "" : `: ${previous.document.name}`}`,
        status_heading: status === null ? "Status not read" : outcome?.label ?? "",
        status_tone: outcome?.tone ?? "neutral",
        status_explanation: status === null
            ? (reachable ? "Read the status to see what the Gauge shows." : "")
            : (outcome?.explanation ?? ""),
        status_facts: status === null ? [] : status_facts(status),
        plan_summary,
        plan_tone,
        plan_issues,
        progress,
        log: run !== null && run.device_id_hex === state.device_id_hex ? run.lines.join("\n") : ""
    };
};
