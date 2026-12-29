// What Display Studio's Install dialog shows, and when each of its controls is offered (D-094).
//
// Pure functions over the dialog's state and the latest discovery, so every rule is tested
// without a window. The controller changes the state; `console_view.ts` draws what
// `install_display` returns and decides nothing.
//
// Rules it keeps:
//
//   - The dialog lists only the attached units whose Hello says they are Gauges; no other serial
//     port is ever shown. A Gauge is chosen by its stable device ID, never by port. One
//     provisioned Gauge attached is chosen by itself; with several, the operator picks.
//   - No project is needed: a Gauge the open project records is named by its record, any other by
//     the start of its stable ID. Whether a layout compiled with the Console's dictionary would
//     activate is the main process's word (`dictionary` in the status).
//   - Install is offered only for a plan the desk accepted, compiled for the chosen Gauge, from
//     the document as it is now. An edit after compiling makes the plan stale.
//   - One request at a time, except Cancel, which is offered while an install runs.
//   - A failed or cancelled install whose transfer the Gauge may still stage offers Resume, which
//     installs the same bundle again: the main process resumes from the Gauge's own staging, and
//     a bundle that turned out to be active already is not sent again.
//   - What the Gauge runs now is said in words: active, fell back, built-in, refused, with the
//     boot detail. "Restore the previous layout" is offered when a bundle to go back to is kept.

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
import { install_brightness_words } from "./brightness_model";
import type { Tone } from "./device_view";
import type { OperatorMessage } from "./error_wording";

export type DisplayRequest = "plan" | "status" | "identify" | "install";

export const MAX_INSTALL_LINES = 200;
export const IDENTIFY_DURATION_MS = 10000;
/** How often the open dialog looks for Gauges on the serial ports. */
export const INSTALL_POLL_MS = 2000;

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
    /** The Install dialog is open: the Console looks for Gauges while it is. */
    dialog_open: boolean;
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
    /** Why reading or compiling for the chosen Gauge failed, in words; null when it did not. */
    error: OperatorMessage | null;
}

export const initial_display_state = (): DisplayPanelState => ({
    dialog_open: false,
    device_id_hex: null,
    plan: null,
    planned_document: null,
    plan_stale: false,
    status: null,
    in_flight: null,
    cancelling: false,
    install: null,
    identified: null,
    error: null
});

/** The failures after which the Gauge may still stage the transfer: Install again resumes it. */
const RESUMABLE_CODES: readonly IpcErrorCode[] = ["LINK_LOST", "INSTALL_CANCELLED", "DEVICE_REFUSED", "DEVICE_BUSY"];

export const is_resumable = (code: IpcErrorCode): boolean => RESUMABLE_CODES.includes(code);

/** The phases from the moment CommitObjectTransfer went out: a cancel then may come after the
 * Gauge activated the layout, so only its status says what it runs. */
const COMMIT_SENT_PHASES: readonly DisplayInstallPhase[] = ["committing", "restarting", "confirming"];

export interface DisplayGaugeChoice {
    /** Empty for a Gauge not yet provisioned, which has no stable ID and takes no layout. */
    device_id_hex: string;
    device_handle: string;
    name: string;
    provisioned: boolean;
    busy: boolean;
    in_project: boolean;
    /** Its port, or why it cannot be chosen. */
    detail: string;
    label: string;
}

/**
 * The attached Gauges of the latest discovery, as Hello identified them; nothing else. A Gauge
 * the open project records is named by its record, any other by the start of its stable ID.
 */
export const display_gauges = (project: ProjectSummary | null, devices: readonly DiscoveredDevice[]): DisplayGaugeChoice[] =>
    devices.filter((device) => device.identification === "product" && device.hello?.role === "gauge").map((device) => {
        const hello = device.hello!;
        const provisioned = hello.provisioning_state === "provisioned" && hello.device_id_hex !== "";
        const record = provisioned
            ? (project?.devices ?? []).find((candidate) => candidate.role === "gauge" && candidate.device_id_hex === hello.device_id_hex) ?? null
            : null;
        const name = record !== null
            ? record.name
            : provisioned ? `Gauge ${hello.device_id_hex.slice(0, 8)}` : `Gauge ${hello.factory_mac_hex.slice(-6)}`;
        const state = !provisioned ? "not provisioned" : device.busy ? "busy" : (device.usb.port_path ?? device.device_handle);
        return {
            device_id_hex: provisioned ? hello.device_id_hex : "",
            device_handle: device.device_handle,
            name,
            provisioned,
            busy: device.busy,
            in_project: record !== null,
            detail: state,
            label: `${name} · ${state}`
        };
    });

/**
 * The Gauge the dialog works on after a discovery: the one already chosen while it is still
 * attached, otherwise the only provisioned Gauge attached, otherwise none (the operator picks).
 */
export const auto_selected_gauge = (current: string | null, gauges: readonly DisplayGaugeChoice[]): string | null => {
    const usable = gauges.filter((gauge) => gauge.provisioned);
    if (current !== null && usable.some((gauge) => gauge.device_id_hex === current)) {
        return current;
    }
    return usable.length === 1 ? usable[0]!.device_id_hex : null;
};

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

/** The dialog after the editor's document changed: a plan from another document is stale. */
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

const layout_name = (layout: StoredLayout | null): string => {
    if (layout === null) {
        return "none";
    }
    return layout.document === null
        ? `a layout this Console did not compile (${short_hash(layout.sha256_hex)})`
        : `${layout.document.name} (revision ${String(layout.document.revision)})`;
};

const current_plan = (state: DisplayPanelState): DisplayInstallPlan | null =>
    state.plan !== null && state.plan.device_id_hex === state.device_id_hex ? state.plan : null;

const current_status = (state: DisplayPanelState): DisplayLayoutStatus | null =>
    state.status !== null && state.status.device_id_hex === state.device_id_hex ? state.status : null;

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

/** The bundle "Restore the previous layout" installs for the chosen Gauge, or null. */
export const previous_layout = (state: DisplayPanelState): StoredLayout | null => current_status(state)?.reinstall_previous ?? null;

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
    /** Nothing attached, nothing chosen, or the chosen Gauge's state, in words. */
    gauge_note: string;
    /** The chosen Gauge's name, or empty. */
    gauge_title: string;
    /** What the chosen Gauge runs now; null before its status is read. */
    current: { label: string; tone: Tone; text: string } | null;
    /** Whether the Gauge holds the dictionary the layout is compiled with; null before it is read. */
    dictionary: { text: string; tone: Tone } | null;
    status_facts: DisplayFact[];
    /** The chosen Gauge is being read or compiled for. */
    reading: boolean;
    plan_summary: string;
    plan_tone: Tone;
    plan_issues: DisplayIssueLine[];
    /** The brightness the bundle carries (D-101), in words; empty when nothing would be sent. */
    brightness: string;
    can_install: boolean;
    install_label: string;
    can_cancel: boolean;
    /** The dialog may be closed: no install runs. */
    can_close: boolean;
    can_identify: boolean;
    can_restore_previous: boolean;
    restore_label: string;
    progress: { visible: boolean; percent: number; text: string; tone: Tone };
    log: string;
    error: OperatorMessage | null;
}

export interface InstallContext {
    project: ProjectSummary | null;
    devices: readonly DiscoveredDevice[];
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
        { term: "Previous", detail: layout_name(status.previous), tone: "neutral" }
    ];
    if (status.active !== null && !status.dictionary_current) {
        facts.push({ term: "Its layout", detail: "compiled against another dictionary: some gauges may show no data", tone: "warn" });
    }
    if (status.recorded_sha256_hex !== null && status.recorded_sha256_hex !== status.active?.sha256_hex) {
        facts.push({ term: "Last installed", detail: `${short_hash(status.recorded_sha256_hex)}, which is not the one active`, tone: "warn" });
    }
    if (status.pending_transaction_id_hex !== "") {
        facts.push({ term: "Staged transfer", detail: short_hash(status.pending_transaction_id_hex), tone: "neutral" });
    }
    facts.push({ term: "Firmware", detail: `${status.firmware} · ${status.hardware}`, tone: "neutral" });
    return facts;
};

/** What the Gauge runs now, in words. */
const current_layout = (status: DisplayLayoutStatus): InstallDisplay["current"] => {
    const words = BOOT_OUTCOME_WORDS[status.boot_outcome];
    if (status.built_in_layout && status.boot_outcome !== "refused") {
        return { label: BOOT_OUTCOME_WORDS.none.label, tone: "neutral", text: BOOT_OUTCOME_WORDS.none.explanation };
    }
    const detail = status.boot_detail === "" ? "" : ` Refused because: ${status.boot_detail}.`;
    if (status.boot_outcome === "refused") {
        return { label: words.label, tone: words.tone, text: `${words.explanation}${detail}` };
    }
    return { label: `${words.label}: ${layout_name(status.active)}`, tone: words.tone, text: `${words.explanation}${detail}` };
};

/** Everything the Install dialog shows, and which of its controls are offered. */
export const install_display = (state: DisplayPanelState, context: InstallContext): InstallDisplay => {
    const gauges = display_gauges(context.project, context.devices);
    const selected = state.device_id_hex === null ? null : gauges.find((gauge) => gauge.device_id_hex === state.device_id_hex) ?? null;
    const run = state.install;
    const running = run !== null && run.state === "running";
    const idle = state.in_flight === null && !running;
    const reachable = selected !== null && selected.provisioned && !selected.busy;

    let gauge_note: string;
    if (gauges.length === 0) {
        gauge_note = "Plug a Gauge in over USB.";
    } else if (selected === null) {
        gauge_note = gauges.some((gauge) => gauge.provisioned)
            ? "Choose the Gauge to install on."
            : "This Gauge is not provisioned yet. Provision it first: a layout needs its stable ID and dictionary.";
    } else if (selected.busy) {
        gauge_note = `${selected.name} is busy with another operation.`;
    } else {
        gauge_note = selected.in_project ? `${selected.name}, a Gauge of the open project.` : `${selected.name}, attached over USB.`;
    }

    const status = current_status(state);
    const plan = current_plan(state);
    let plan_summary: string;
    let plan_tone: Tone = "neutral";
    if (plan === null) {
        plan_summary = selected === null ? "" : "Compiling the layout for this Gauge…";
    } else if (!plan.ok) {
        plan_summary = "This layout cannot go to this Gauge: nothing would be sent.";
        plan_tone = "bad";
    } else {
        plan_summary = `${plan.document.name}: ${bytes_text(plan.encoded_size ?? 0)}` +
            (plan.max_encoded_bytes === null ? "" : ` of ${bytes_text(plan.max_encoded_bytes)}`) +
            (plan.retargeted_from === null ? "" : " · fitted to this Gauge's panel") +
            (plan.already_active ? " · already active on this Gauge" : "");
        plan_tone = plan.already_active ? "neutral" : "good";
        if (state.plan_stale) {
            plan_summary = `The layout changed since it was compiled. (${plan_summary})`;
            plan_tone = "warn";
        }
    }
    const plan_issues: DisplayIssueLine[] = plan === null
        ? []
        : plan.issues.map((issue) => ({ tone: issue.severity === "error" ? "bad" : "warn", text: issue.message }));

    const resumable = resumable_run(state) !== null;
    const target = install_target(state);
    const previous = previous_layout(state);
    // The Gauge's own report shows the layout active already: nothing to send.
    const active_already = target !== null && !target.resume && status?.active?.sha256_hex === target.sha256_hex && !status.built_in_layout;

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
        gauge_title: selected?.name ?? "",
        current: status === null ? null : current_layout(status),
        dictionary: status === null ? null : { text: status.dictionary.message, tone: status.dictionary.match ? "good" : "bad" },
        status_facts: status === null ? [] : status_facts(status),
        reading: state.in_flight === "status" || state.in_flight === "plan",
        plan_summary,
        plan_tone,
        plan_issues,
        brightness: plan?.ok === true ? `Brightness: ${install_brightness_words(plan.brightness_percent)}` : "",
        can_install: idle && reachable && target !== null && !active_already,
        install_label: target?.resume === true ? "Resume install" : active_already ? "Installed" : "Install",
        can_cancel: running && !state.cancelling,
        can_close: !running,
        can_identify: idle && reachable,
        can_restore_previous: idle && reachable && previous !== null,
        restore_label: previous?.document === null || previous === null
            ? "Restore the previous layout"
            : `Restore the previous layout: ${previous.document.name}`,
        progress,
        log: run !== null && run.device_id_hex === state.device_id_hex ? run.lines.join("\n") : "",
        error: state.error
    };
};
