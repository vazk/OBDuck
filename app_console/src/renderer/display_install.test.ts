// Display Studio's Install dialog: its view model, and the controller over the IPC bridge.
//
// The view model is checked against hand-built states, so each rule is exercised by exactly the
// state that tests it. The controller is driven twice: against a scripted bridge for the rules it
// keeps before and after a call, and against the real main process (the IPC router,
// `ConsoleService`, the project store, provisioning and a `SimulatedGauge` behind the shipped
// install session) for one operator's whole run: provision, choose, compile, install, edit,
// restore the previous layout, cancel and resume; and for the dialog with no project open.

import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";

import { afterEach, describe, expect, it } from "vitest";

import { create_display_document, single_channel_widget } from "../display_studio/domain/defaults";
import { DISPLAY_PROFILE_IDS } from "../display_studio/domain/profiles";
import { IPC_METHODS, ipc_channel_of } from "../ipc/console_ipc";
import type {
    ConsoleApi,
    ConsoleEvent,
    DeviceSummary,
    DiscoveredDevice,
    DisplayDocument,
    DisplayInstallPlan,
    DisplayLayoutStatus,
    IpcErrorCode,
    IpcMethod,
    IpcMethodResult,
    IpcRequest,
    ProjectSummary
} from "../ipc/console_ipc";
import { ConsoleService } from "../main/console_service";
import { register_console_ipc } from "../main/ipc_router";
import { SilentAfterCommitLink, SimulatedGauge } from "../main/simulated_gauge";
import type { DeviceLink } from "../provisioning/provision_session";
import { SecretStore } from "../secret_store/secret_store";
import type { EncryptionBackend } from "../secret_store/secret_store";
import type { UsbDeviceGroup } from "../serial/serial_types";
import { ConsoleController } from "./console_controller";
import type { ConsoleClient } from "./console_controller";
import {
    auto_selected_gauge,
    display_gauges,
    document_noted,
    initial_display_state,
    install_display,
    install_progress_applied,
    install_target
} from "./display_install_model";
import type { DisplayInstallRun, DisplayPanelState } from "./display_install_model";
import { describe_ipc_error, IPC_ERROR_WORDING, LAYOUT_REFUSAL_WORDING } from "./error_wording";

const GAUGE_ID = "1f".repeat(16);
const OTHER_ID = "2e".repeat(16);
const SHA = "ab".repeat(32);
const OLD_SHA = "cd".repeat(32);

const record = (name: string, device_id_hex: string, change: Partial<DeviceSummary> = {}): DeviceSummary => ({
    name,
    role: "gauge",
    device_id_hex,
    factory_mac_hex: "021122334455",
    hardware: "waveshare-amoled-143",
    logical_address: 0x20,
    provisioned_revision: 2,
    needs_provisioning: false,
    in_hub_roster: true,
    in_provisioned_hub_roster: false,
    pending_transaction_id_hex: null,
    ...change
});

const project = (devices: DeviceSummary[] = [record("left", GAUGE_ID), record("right", OTHER_ID, { provisioned_revision: null })]): ProjectSummary => ({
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
    devices
});

const unit = (device_id_hex: string, change: Partial<DiscoveredDevice> = {}): DiscoveredDevice => ({
    device_handle: "usb-1",
    usb: { device_key: "k", vendor_id: "303a", product_id: "1001", serial_number: "S", has_stable_key: true, port_path: "/dev/cu.gauge", port_paths: [] },
    identification: "product",
    busy: false,
    hello: {
        role: "gauge",
        device_kind: 2,
        hardware: "waveshare-amoled-143",
        firmware: "0.1.0",
        provisioning_state: "provisioned",
        factory_mac_hex: "021122334455",
        device_id_hex,
        project_id_hex: "bb".repeat(16),
        project_revision: 2,
        pending_transaction_id_hex: "",
        max_bundle_bytes: 8192
    },
    compatibility: { compatible: true, console_major: 1, console_minor: 0, device_major: 1, device_minor: 0 },
    relation: "this_project",
    record_name: "left",
    ...change
});

const plan = (change: Partial<DisplayInstallPlan> = {}): DisplayInstallPlan => ({
    device_id_hex: GAUGE_ID,
    record_name: "left",
    document: { id: "road", name: "Road", revision: 1 },
    display_profile_id: DISPLAY_PROFILE_IDS.WAVESHARE_143_CO5300,
    retargeted_from: null,
    panel_known: true,
    ok: true,
    issues: [],
    sha256_hex: SHA,
    encoded_size: 2567,
    max_encoded_bytes: 31308,
    dictionary_sha256_hex: "dd".repeat(32),
    already_active: false,
    brightness_percent: null,
    ...change
});

const layout_status = (change: Partial<DisplayLayoutStatus> = {}): DisplayLayoutStatus => ({
    device_id_hex: GAUGE_ID,
    record_name: "left",
    in_project: true,
    dictionary: { gauge_sha256_hex: "dd".repeat(32), console_sha256_hex: "dd".repeat(32), match: true, message: "This Gauge holds the dictionary this Console ships, so no project is needed." },
    hardware: "waveshare-amoled-143",
    firmware: "0.1.0",
    panel: { wire_profile: 2, profile_id: DISPLAY_PROFILE_IDS.WAVESHARE_143_CO5300, product_name: "Waveshare ESP32-S3 Touch AMOLED 1.43 (CO5300)", controller: "co5300" },
    supported_formats: [2],
    max_encoded_bytes: 31308,
    active: { sha256_hex: SHA, encoded_size: 2567, format_version: 2, kept_in_project: true, document: { id: "road", name: "Road", revision: 1 } },
    previous: { sha256_hex: OLD_SHA, encoded_size: 2000, format_version: 2, kept_in_project: true, document: { id: "track", name: "Track", revision: 3 } },
    boot_outcome: "active",
    boot_outcome_value: 2,
    boot_detail: "",
    built_in_layout: false,
    dictionary_current: true,
    pending_transaction_id_hex: "",
    recorded_sha256_hex: SHA,
    reinstall_previous: { sha256_hex: OLD_SHA, encoded_size: 2000, format_version: 2, kept_in_project: true, document: { id: "track", name: "Track", revision: 3 } },
    ...change
});

const run = (change: Partial<DisplayInstallRun> = {}): DisplayInstallRun => ({
    device_id_hex: GAUGE_ID,
    sha256_hex: SHA,
    title: "Road",
    phase: "transferring",
    acknowledged_bytes: 1024,
    total_bytes: 2567,
    state: "running",
    lines: [],
    error: null,
    resumed: false,
    reconnects: 0,
    commit_sent: false,
    ...change
});

const chosen = (change: Partial<DisplayPanelState> = {}): DisplayPanelState => ({ ...initial_display_state(), device_id_hex: GAUGE_ID, ...change });

const context = { project: project(), devices: [unit(GAUGE_ID)] };

const failed_with = (code: IpcErrorCode): DisplayInstallRun =>
    run({ state: code === "INSTALL_CANCELLED" ? "cancelled" : "failed", error: describe_ipc_error({ code, message: "m", detail: null }) });

describe("the Install dialog's view model", () => {
    it("lists only the attached Gauges by Hello, never another port, and names one outside the project by its ID", () => {
        const hub = unit("aa".repeat(16), { device_handle: "usb-3", hello: { ...unit("").hello!, role: "hub", device_kind: 1, device_id_hex: "aa".repeat(16) } });
        const slcan = unit("", { device_handle: "usb-4", identification: "slcan_only", hello: null });
        const factory = unit("", { device_handle: "usb-2", hello: { ...unit("").hello!, provisioning_state: "factory", factory_mac_hex: "021122abcdef" } });
        const STRANGER_ID = "3d".repeat(16);
        const stranger = unit(STRANGER_ID, { device_handle: "usb-5", usb: { ...unit("").usb, port_path: "/dev/cu.other" } });
        const choices = display_gauges(project(), [unit(GAUGE_ID), hub, slcan, factory, stranger]);
        expect(choices.map((choice) => [choice.device_id_hex, choice.name, choice.provisioned, choice.in_project])).toStrictEqual([
            [GAUGE_ID, "left", true, true],
            ["", "Gauge abcdef", false, false],
            [STRANGER_ID, `Gauge ${STRANGER_ID.slice(0, 8)}`, true, false]
        ]);
        expect(choices[0]?.label).toBe("left · /dev/cu.gauge");
        expect(choices[1]?.detail).toBe("not provisioned");
        expect(display_gauges(null, [unit(GAUGE_ID)])[0]).toMatchObject({ name: `Gauge ${GAUGE_ID.slice(0, 8)}`, in_project: false });
    });

    it("chooses the only Gauge attached, keeps the operator's choice, and lets the operator pick among several", () => {
        const one = display_gauges(null, [unit(GAUGE_ID)]);
        const two = display_gauges(null, [unit(GAUGE_ID), unit(OTHER_ID, { device_handle: "usb-2" })]);
        expect(auto_selected_gauge(null, one)).toBe(GAUGE_ID);
        expect(auto_selected_gauge(null, two)).toBeNull();
        expect(auto_selected_gauge(OTHER_ID, two)).toBe(OTHER_ID);
        // The chosen one unplugged: the one left is chosen; none left: none.
        expect(auto_selected_gauge(OTHER_ID, one)).toBe(GAUGE_ID);
        expect(auto_selected_gauge(GAUGE_ID, [])).toBeNull();
        // A factory Gauge is listed and never chosen.
        expect(auto_selected_gauge(null, display_gauges(null, [unit("", { hello: { ...unit("").hello!, provisioning_state: "factory" } })]))).toBeNull();

        expect(install_display(initial_display_state(), { project: null, devices: [] }).gauge_note).toBe("Plug a Gauge in over USB.");
        expect(install_display(initial_display_state(), { project: null, devices: [unit(GAUGE_ID), unit(OTHER_ID)] }).gauge_note).toBe("Choose the Gauge to install on.");
        expect(install_display(chosen(), { project: null, devices: [unit(GAUGE_ID)] })).toMatchObject({ gauge_title: `Gauge ${GAUGE_ID.slice(0, 8)}`, selected: GAUGE_ID });
        expect(install_display(chosen(), { ...context, devices: [unit(GAUGE_ID, { busy: true })] }).can_identify).toBe(false);
    });

    it("needs no project, and says when the Gauge holds another dictionary", () => {
        const no_project = { project: null, devices: [unit(GAUGE_ID)] };
        const elsewhere = layout_status({ in_project: false, active: { ...layout_status().active!, sha256_hex: OLD_SHA } });
        expect(install_display(chosen({ plan: plan(), status: elsewhere }), no_project)).toMatchObject({
            can_install: true,
            dictionary: { tone: "good" }
        });
        const other = layout_status({ dictionary: { gauge_sha256_hex: "ee".repeat(32), console_sha256_hex: "dd".repeat(32), match: false, message: "This Gauge was provisioned with another dictionary; open its project." } });
        const refused = plan({ ok: false, sha256_hex: null, issues: [{ severity: "error", code: "DICTIONARY_MISMATCH", message: "This Gauge was provisioned with another dictionary; open its project." }] });
        const shown = install_display(chosen({ plan: refused, status: other }), no_project);
        expect(shown).toMatchObject({ can_install: false, dictionary: { text: "This Gauge was provisioned with another dictionary; open its project.", tone: "bad" } });
        expect(shown.plan_issues).toStrictEqual([{ tone: "bad", text: "This Gauge was provisioned with another dictionary; open its project." }]);
    });

    it("offers Install only for an accepted, current plan for the chosen Gauge, one request at a time", () => {
        expect(install_display(chosen(), context).can_install).toBe(false);
        expect(install_display(chosen({ plan: plan() }), context)).toMatchObject({ can_install: true, install_label: "Install" });
        // Once the Gauge reports it active, there is nothing to send.
        expect(install_display(chosen({ plan: plan(), status: layout_status() }), context)).toMatchObject({ can_install: false, install_label: "Installed" });
        expect(install_display(chosen({ plan: plan({ ok: false, sha256_hex: null, issues: [{ severity: "error", code: "LABEL_TOO_LONG", message: "x" }] }) }), context))
            .toMatchObject({ can_install: false, plan_tone: "bad" });
        expect(install_display(chosen({ plan: plan({ device_id_hex: OTHER_ID }) }), context).can_install).toBe(false);
        expect(install_display(chosen({ plan: plan(), plan_stale: true }), context)).toMatchObject({ can_install: false, plan_tone: "warn" });
        expect(install_display(chosen({ plan: plan(), in_flight: "status" }), context).can_install).toBe(false);
        expect(install_display(chosen({ plan: plan() }), { ...context, devices: [] }).can_install).toBe(false);
        const running = install_display(chosen({ plan: plan(), install: run() }), context);
        expect(running).toMatchObject({ can_install: false, can_cancel: true, can_close: false, can_identify: false, can_restore_previous: false });
        expect(running.progress).toMatchObject({ visible: true, percent: 40 });
        expect(install_display(chosen({ plan: plan(), install: run(), cancelling: true }), context).can_cancel).toBe(false);
    });

    it("offers Install without the state strip having been shown", () => {
        expect(install_display(chosen({ plan: plan() }), context)).toMatchObject({ can_install: true, install_label: "Install" });
    });

    it("says which brightness the layout carries, and none when nothing would be sent (D-101)", () => {
        expect(install_display(chosen({ plan: plan({ brightness_percent: 70 }) }), context).brightness).toBe("Brightness: 70 % (project)");
        expect(install_display(chosen({ plan: plan({ brightness_percent: null }) }), context).brightness).toBe("Brightness: the Gauge's built-in level");
        expect(install_display(chosen({ plan: plan({ ok: false, sha256_hex: null, brightness_percent: 70 }) }), context).brightness).toBe("");
        expect(install_display(chosen(), context).brightness).toBe("");
    });

    it("judges a plan stale after an edit, and only then", () => {
        const planned = chosen({ plan: plan(), planned_document: "{\"a\":1}" });
        expect(document_noted(planned, "{\"a\":1}")).toBe(planned);
        expect(document_noted(planned, "{\"a\":2}").plan_stale).toBe(true);
        expect(document_noted(chosen(), "{}")).toStrictEqual(chosen());
    });

    it("offers Resume after a failure the Gauge may still stage, and installs a newer plan instead when there is one", () => {
        for (const code of ["LINK_LOST", "INSTALL_CANCELLED", "DEVICE_REFUSED"] as const) {
            const state = chosen({ install: failed_with(code) });
            expect(install_target(state)).toStrictEqual({ sha256_hex: SHA, title: "Road", resume: true });
            expect(install_display(state, context)).toMatchObject({ can_install: true, install_label: "Resume install" });
        }
        expect(install_target(chosen({ install: failed_with("LAYOUT_REFUSED") }))).toBeNull();
        const newer = chosen({ install: failed_with("LINK_LOST"), plan: plan({ sha256_hex: OLD_SHA }) });
        expect(install_target(newer)).toStrictEqual({ sha256_hex: OLD_SHA, title: "Road", resume: false });
        expect(install_display(newer, context).install_label).toBe("Install");
        expect(install_display(chosen({ install: failed_with("INSTALL_CANCELLED") }), context).progress.text).toMatch(/^Cancelled at 1024 bytes of 2567 bytes/u);
    });

    it("says a cancel after the commit went out may have left the layout active, and does not promise a resume", () => {
        for (const phase of ["committing", "restarting", "confirming"] as const) {
            const cancelled = run({ ...failed_with("INSTALL_CANCELLED"), phase, acknowledged_bytes: 2567 });
            const shown = install_display(chosen({ install: cancelled }), context).progress;
            expect(shown.text).toBe("Cancelled after the commit was sent: the Gauge may have activated Road. Read its status.");
            expect(shown.text).not.toMatch(/Resume/u);
            expect(shown.tone).toBe("warn");
        }
        // The commit went out and its answer was lost: the reconnect is "connecting" again, and
        // the main process's word that the commit was sent still decides.
        const lost_answer = run({ ...failed_with("INSTALL_CANCELLED"), phase: "connecting", commit_sent: true });
        expect(install_display(chosen({ install: lost_answer }), context).progress.text).toMatch(/^Cancelled after the commit was sent/u);
        const before = run({ ...failed_with("INSTALL_CANCELLED"), phase: "transferring" });
        expect(install_display(chosen({ install: before }), context).progress.text).toMatch(/Resume continues the transfer\.$/u);
    });

    it("says what the Gauge runs now, and offers Restore the previous layout for a bundle kept", () => {
        const shown = install_display(chosen({ status: layout_status() }), context);
        expect(shown).toMatchObject({
            current: { label: "Active: Road (revision 1)", tone: "good" },
            can_restore_previous: true,
            restore_label: "Restore the previous layout: Track"
        });
        expect(shown.status_facts.map((fact) => fact.term)).toStrictEqual(["Panel", "Previous", "Firmware"]);

        const fell_back = install_display(chosen({
            status: layout_status({ boot_outcome: "fell_back", boot_detail: "SCALE_INVALID view 0 widget 1", recorded_sha256_hex: "ef".repeat(32) })
        }), context);
        expect(fell_back.current).toMatchObject({ label: "Fell back: Road (revision 1)", tone: "warn" });
        expect(fell_back.current?.text).toMatch(/Refused because: SCALE_INVALID view 0 widget 1\.$/u);
        expect(fell_back.status_facts.some((fact) => fact.term === "Last installed")).toBe(true);

        const built_in = install_display(chosen({
            status: layout_status({ boot_outcome: "none", built_in_layout: true, active: null, previous: null, reinstall_previous: null, recorded_sha256_hex: null })
        }), context);
        expect(built_in).toMatchObject({ current: { label: "Built-in layout" }, can_restore_previous: false, restore_label: "Restore the previous layout" });
        const refused = install_display(chosen({ status: layout_status({ boot_outcome: "refused", built_in_layout: true, boot_detail: "DICTIONARY_MISMATCH" }) }), context);
        expect(refused.current).toMatchObject({ label: "Refused", tone: "bad" });
        expect(install_display(chosen({ status: layout_status({ panel: null }) }), context).status_facts[0]).toMatchObject({ detail: "display did not start", tone: "bad" });
        expect(install_display(chosen({ status: layout_status({ dictionary_current: false }) }), context).status_facts[2]?.tone).toBe("warn");
        // Another Gauge's status is never shown as this one's.
        expect(install_display(chosen({ device_id_hex: OTHER_ID, status: layout_status() }), { ...context, devices: [unit(OTHER_ID)] }).current).toBeNull();
    });

    it("applies progress only to the running install it names", () => {
        const state = chosen({ install: run({ acknowledged_bytes: 0 }) });
        const event = (change: Partial<Extract<ConsoleEvent, { type: "display_install_progress" }>> = {}): ConsoleEvent => ({
            type: "display_install_progress",
            device_id_hex: GAUGE_ID,
            sha256_hex: SHA,
            phase: "transferring",
            acknowledged_bytes: 512,
            total_bytes: 2567,
            line: "sent",
            ...change
        });
        expect(install_progress_applied(state, event()).install).toMatchObject({ acknowledged_bytes: 512, lines: ["sent"] });
        expect(install_progress_applied(state, event({ sha256_hex: OLD_SHA }))).toBe(state);
        expect(install_progress_applied(state, event({ device_id_hex: OTHER_ID }))).toBe(state);
        expect(install_progress_applied(chosen({ install: run({ state: "installed" }) }), event()).install?.acknowledged_bytes).toBe(1024);
    });

    it("has words for every IPC error code and every layout refusal", () => {
        for (const [code, wording] of Object.entries(IPC_ERROR_WORDING)) {
            expect(wording.title.length, code).toBeGreaterThan(10);
            expect(wording.advice.length, code).toBeGreaterThan(10);
        }
        for (const [refusal, words] of Object.entries(LAYOUT_REFUSAL_WORDING)) {
            expect(words.length, refusal).toBeGreaterThan(10);
        }
        const refused = describe_ipc_error({ code: "LAYOUT_REFUSED", message: "m", detail: { kind: "layout_refused", refusal: "DICTIONARY_MISMATCH" } });
        expect(refused.detail).toBe(`DICTIONARY_MISMATCH: ${LAYOUT_REFUSAL_WORDING.DICTIONARY_MISMATCH}`);
    });
});

// --- the controller against a scripted bridge -------------------------------------------------

type Script = { [M in IpcMethod]?: (request: IpcRequest<M>) => IpcMethodResult<M> | Promise<IpcMethodResult<M>> };

const scripted = (script: Script): { client: ConsoleClient; calls: { method: IpcMethod; request: unknown }[]; emit: (event: ConsoleEvent) => void } => {
    const calls: { method: IpcMethod; request: unknown }[] = [];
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
        client: { api: api as ConsoleApi, on_event: (next) => { listener = next; return () => { listener = null; }; } },
        calls,
        emit: (event) => {
            listener?.(event);
        }
    };
};

const document = (label = "RPM"): DisplayDocument => {
    const base = create_display_document({ id: "road", name: "Road", display_profile_id: DISPLAY_PROFILE_IDS.WAVESHARE_143_CO5300 });
    return {
        ...base,
        views: [{
            ...base.views[0]!,
            widgets: [single_channel_widget({
                id: "rpm",
                kind: "dial",
                label: label,
                signal_name: "engine_rpm",
                source_unit: "rpm",
                scale: { minimum: 0, maximum: 8000, decimals: 0, dirty_epsilon: 25 },
                bounds: { x: 40, y: 40, width: 380, height: 380 }
            })]
        }]
    };
};

describe("the controller's Install dialog rules", () => {
    const opened = async (script: Script): Promise<{ controller: ConsoleController; bridge: ReturnType<typeof scripted> }> => {
        const bridge = scripted({ project_get: () => ({ ok: true, value: project() }), recording_list: () => ({ ok: true, value: { active: null, recordings: [] } }), ...script });
        const controller = new ConsoleController({ client: bridge.client, confirm: () => true });
        await controller.initialize();
        return { controller, bridge };
    };

    it("identifies an attached unit by its discovery handle, with no record chosen", async () => {
        const { controller, bridge } = await opened({
            display_identify: () => ({ ok: true, value: { device_id_hex: "", duration_ms: 10000, shown_id: "abcdef" } })
        });
        expect(await controller.identify_unit("usb-7")).toBe(true);
        expect(bridge.calls.filter((call) => call.method === "display_identify").map((call) => call.request))
            .toStrictEqual([{ device_handle: "usb-7", duration_ms: 10000 }]);
        expect(controller.state.notices.at(-1)?.text).toContain("abcdef, the end of its factory MAC");
    });

    it("asks nothing before a Gauge is chosen, and a stale plan is never installed", async () => {
        const { controller, bridge } = await opened({
            display_install_plan: () => ({ ok: true, value: plan() })
        });
        expect(await controller.plan_display_install(document())).toBe(false);
        expect(bridge.calls.some((entry) => entry.method === "display_install_plan")).toBe(false);
        controller.choose_display_gauge(GAUGE_ID);
        expect(await controller.plan_display_install(document())).toBe(true);
        expect(bridge.calls.at(-1)).toStrictEqual({ method: "display_install_plan", request: { device_id_hex: GAUGE_ID, document: document() } });
        controller.note_display_document(document("CHANGED"));
        expect(controller.state.display.plan_stale).toBe(true);
        expect(await controller.install_display()).toBe(false);
        expect(bridge.calls.some((entry) => entry.method === "display_install")).toBe(false);
        expect(controller.state.notices[0]?.title).toBe("Compile the layout first");
    });

    it("shows a refused install in words, keeps it resumable, and reads the status after an unconfirmed commit", async () => {
        let answer: IpcMethodResult<"display_install"> = {
            ok: false,
            error: { code: "LINK_LOST", message: "the port went away", detail: null }
        };
        const { controller, bridge } = await opened({
            display_install_plan: () => ({ ok: true, value: plan() }),
            display_install: () => answer,
            display_status: () => ({ ok: true, value: layout_status() })
        });
        controller.choose_display_gauge(GAUGE_ID);
        await controller.plan_display_install(document());
        expect(await controller.install_display()).toBe(false);
        expect(controller.state.display.install).toMatchObject({ state: "failed", error: { code: "LINK_LOST" } });
        expect(controller.state.notices[0]?.error?.title).toBe(IPC_ERROR_WORDING.LINK_LOST.title);
        expect(install_target(controller.state.display)?.resume).toBe(true);

        answer = { ok: true, value: { outcome: "committed_unconfirmed", sha256_hex: SHA, resumed: false, reconnects: 0, message: "no Hello", status: null } };
        expect(await controller.install_display()).toBe(false);
        expect(controller.state.display.install?.state).toBe("unconfirmed");
        expect(bridge.calls.at(-1)?.method).toBe("display_status");
        expect(controller.state.display.status?.active?.sha256_hex).toBe(SHA);
        expect(await controller.restore_previous_display()).toBe(false);
        expect(bridge.calls.filter((entry) => entry.method === "display_install").map((entry) => entry.request)).toStrictEqual([
            { device_id_hex: GAUGE_ID, sha256_hex: SHA },
            { device_id_hex: GAUGE_ID, sha256_hex: SHA },
            { device_id_hex: GAUGE_ID, sha256_hex: OLD_SHA }
        ]);
    });

    it("applies the main process's progress while the install runs, and sends Cancel for it", async () => {
        let finish: (value: IpcMethodResult<"display_install">) => void = () => undefined;
        const { controller, bridge } = await opened({
            display_install_plan: () => ({ ok: true, value: plan() }),
            display_install: () => new Promise((resolve_answer) => { finish = resolve_answer; }),
            display_install_cancel: () => ({ ok: true, value: { cancelled: true } })
        });
        controller.choose_display_gauge(GAUGE_ID);
        await controller.plan_display_install(document());
        const installing = controller.install_display();
        bridge.emit({ type: "display_install_progress", device_id_hex: GAUGE_ID, sha256_hex: SHA, phase: "transferring", acknowledged_bytes: 1024, total_bytes: 2567, line: "beginning at 0 of 2567" });
        expect(controller.state.display.install).toMatchObject({ phase: "transferring", acknowledged_bytes: 1024, lines: ["beginning at 0 of 2567"] });
        expect(await controller.read_display_status()).toBe(false);
        controller.choose_display_gauge(OTHER_ID);
        expect(controller.state.display.device_id_hex).toBe(GAUGE_ID);
        expect(await controller.cancel_display_install()).toBe(true);
        finish({ ok: false, error: { code: "INSTALL_CANCELLED", message: "cancelled before the commit", detail: null } });
        expect(await installing).toBe(false);
        expect(controller.state.display.install?.state).toBe("cancelled");
        expect(install_display(controller.state.display, context).install_label).toBe("Resume install");
    });

    it("looks for Gauges quietly while the dialog is open, reads and compiles for the only one, and stops when it closes", async () => {
        let devices: DiscoveredDevice[] = [];
        const { controller, bridge } = await opened({
            devices_discover: () => ({ ok: true, value: devices }),
            display_status: () => ({ ok: true, value: layout_status({ boot_outcome: "none", built_in_layout: true, active: null }) }),
            display_install_plan: () => ({ ok: true, value: plan() })
        });
        await controller.open_install(document());
        expect(controller.state.display).toMatchObject({ dialog_open: true, device_id_hex: null });
        expect(controller.state.operation).toBeNull();

        devices = [unit(GAUGE_ID)];
        await controller.poll_install_gauges(document());
        expect(controller.state.display.device_id_hex).toBe(GAUGE_ID);
        expect(controller.state.display.status?.device_id_hex).toBe(GAUGE_ID);
        expect(controller.state.display.plan?.sha256_hex).toBe(SHA);
        expect(install_display(controller.state.display, context).can_install).toBe(true);

        // Polling again asks the Gauge nothing more while it stays chosen.
        const asked = bridge.calls.length;
        await controller.poll_install_gauges(document());
        expect(bridge.calls.slice(asked).map((entry) => entry.method)).toStrictEqual(["devices_discover"]);

        // Unplugged: nothing is chosen.
        devices = [];
        await controller.poll_install_gauges(document());
        expect(controller.state.display.device_id_hex).toBeNull();

        expect(controller.close_install()).toBe(true);
        const closed = bridge.calls.length;
        await controller.poll_install_gauges(document());
        expect(bridge.calls.length).toBe(closed);
        expect(controller.state.notices).toStrictEqual([]);
    });
});

// --- the controller against the real main process ----------------------------------------------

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
    product_id: "1001",
    serial_number: key,
    location_id: null,
    manufacturer: "Espressif",
    has_stable_key: true,
    ports: [{ path, open_path: path, vendor_id: "303a", product_id: "1001", serial_number: key, manufacturer: "Espressif", location_id: null, pnp_id: null, usb_interface_number: null }]
});

/** The controller over the real main process (the IPC router, `ConsoleService`, the project
 * store, provisioning, the shipped install session) and one attached `SimulatedGauge`, reached
 * through `link_of` each time the main process opens its port. */
const real_console = async (
    gauge: SimulatedGauge,
    link_of: () => DeviceLink = () => gauge
): Promise<{ controller: ConsoleController; scratch: string }> => {
    const scratch = await mkdtemp(join(tmpdir(), "obduck-studio-"));
    scratch_directories.push(scratch);
    const secret_store = new SecretStore(join(scratch, "user-data", "project_secrets.json"), fake_backend);
    await secret_store.load();
    const listeners = new Set<(event: ConsoleEvent) => void>();
    const service = new ConsoleService({
        secret_store,
        secret_store_available: () => true,
        list_usb_devices: () => Promise.resolve([group_of("gauge", "/dev/gauge")]),
        make_link: link_of,
        load_dictionary: async () => Uint8Array.from(await readFile(DICTIONARY_PATH)),
        console_layouts_root: join(scratch, "console-data"),
        choose_directory: () => Promise.resolve(null),
        emit: (event) => {
            for (const listener of listeners) {
                listener(event);
            }
        },
        session_options: { request_timeout_ms: 300, reconnect_attempts: 3, reconnect_delay_ms: 5, slcan_probe_ms: 2 },
        command_attempts: 3,
        probe_options: { request_timeout_ms: 100, reconnect_attempts: 1, reconnect_delay_ms: 1, slcan_probe_ms: 2 },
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
        client: { api: api as ConsoleApi, on_event: (listener) => { listeners.add(listener); return () => listeners.delete(listener); } },
        confirm: () => true
    });
    return { controller, scratch };
};

describe("against the real main process", () => {
    it("provisions a Gauge, compiles and installs a layout by its stable ID, reinstalls the previous one, and resumes after a cancel", async () => {
        const gauge = new SimulatedGauge({ max_chunk_bytes: 48 });
        const { controller, scratch } = await real_console(gauge);
        try {
            await controller.initialize();
            expect(await controller.create_project(join(scratch, "sti"), "STI", 6)).toBe(true);
            expect(await controller.add_gauge("left")).toBe(true);
            expect(await controller.discover()).toBe(true);
            const handle = controller.state.discovery.devices[0]?.device_handle ?? "none";
            expect(await controller.provision(handle, "gauge", "left")).toBe(true);
            const gauge_id = controller.state.project?.devices.find((device) => device.name === "left")?.device_id_hex ?? "";
            expect(display_gauges(controller.state.project, controller.state.discovery.devices)[0]).toMatchObject({ name: "left", provisioned: true, in_project: true });

            controller.choose_display_gauge(gauge_id);
            expect(await controller.read_display_status()).toBe(true);
            expect(install_display(controller.state.display, { project: controller.state.project, devices: controller.state.discovery.devices }))
                .toMatchObject({ current: { label: "Built-in layout" }, can_restore_previous: false });
            expect(await controller.identify_display()).toBe(true);
            expect(controller.state.display.identified?.shown_id).toBe(gauge_id.slice(0, 8));

            expect(await controller.plan_display_install(document("FIRST"))).toBe(true);
            const first = controller.state.display.plan?.sha256_hex;
            expect(await controller.install_display()).toBe(true);
            expect(controller.state.display.install).toMatchObject({ state: "installed", acknowledged_bytes: controller.state.display.plan?.encoded_size });
            expect(controller.state.display.install?.lines.length).toBeGreaterThan(0);
            expect(controller.state.display.status?.active?.sha256_hex).toBe(first);

            controller.note_display_document(document("SECOND"));
            expect(controller.state.display.plan_stale).toBe(true);
            expect(await controller.plan_display_install(document("SECOND"))).toBe(true);
            expect(await controller.install_display()).toBe(true);
            expect(controller.state.display.status?.reinstall_previous?.sha256_hex).toBe(first);
            expect(await controller.restore_previous_display()).toBe(true);
            expect(controller.state.display.status?.active?.sha256_hex).toBe(first);

            // Cancel mid-transfer, then resume from what the Gauge staged. The cancel waits for the
            // stalled chunk, not for a time, and answers only once the install has stopped, so the
            // resume never shares the Gauge with it.
            expect(await controller.plan_display_install(document("THIRD"))).toBe(true);
            gauge.stall_after_chunks = 1;
            const stalled = new Promise<void>((done) => {
                gauge.on_stall = done;
            });
            const installing = controller.install_display();
            await stalled;
            gauge.on_stall = null;
            expect(controller.state.display.install?.state).toBe("running");
            expect(await controller.cancel_display_install()).toBe(true);
            expect(await installing).toBe(false);
            expect(controller.state.display.install?.state).toBe("cancelled");
            const received_by_cancel = gauge.received.length;
            gauge.stall_after_chunks = null;
            expect(install_target(controller.state.display)?.resume).toBe(true);
            // Nothing reached the Gauge between the cancel's answer and the resume.
            expect(gauge.received.length).toBe(received_by_cancel);
            expect(await controller.install_display()).toBe(true);
            expect(controller.state.display.install).toMatchObject({ state: "installed", resumed: true });
        } finally {
            await controller.close_project();
            controller.dispose();
        }
    });
    it("says a commit whose answer was lost may have activated the layout, and never that it was not installed", async () => {
        const gauge = new SimulatedGauge({ max_chunk_bytes: 48 });
        // The Gauge acts on the commit and restarts, its answer is lost, and it does not come back.
        let lose_commit_answer = false;
        const { controller, scratch } = await real_console(gauge, () => lose_commit_answer ? new SilentAfterCommitLink(gauge, false) : gauge);
        try {
            await controller.initialize();
            expect(await controller.create_project(join(scratch, "sti"), "STI", 6)).toBe(true);
            expect(await controller.add_gauge("left")).toBe(true);
            expect(await controller.discover()).toBe(true);
            expect(await controller.provision(controller.state.discovery.devices[0]?.device_handle ?? "none", "gauge", "left")).toBe(true);
            const gauge_id = controller.state.project?.devices.find((device) => device.name === "left")?.device_id_hex ?? "";
            controller.choose_display_gauge(gauge_id);
            expect(await controller.plan_display_install(document("LOST"))).toBe(true);
            const planned = controller.state.display.plan?.sha256_hex;

            lose_commit_answer = true;
            gauge.replug_after_ms = null;
            expect(await controller.install_display()).toBe(false);
            expect(gauge.commits).toBe(1);
            expect(controller.state.display.install?.state).toBe("unconfirmed");
            const shown = install_display(controller.state.display, { project: controller.state.project, devices: controller.state.discovery.devices });
            expect(shown.progress).toMatchObject({
                text: "The commit was sent, and the Gauge has not confirmed it: it may have activated Road. Read its status.",
                tone: "warn"
            });
            expect(shown.progress.text).not.toMatch(/not installed|Resume/u);
            const notice = controller.state.notices.find((entry) => entry.title === "Road is not confirmed");
            expect(notice?.text).toMatch(/^the commit was sent and its answer was lost, .*It may have activated the layout: read its status\.$/u);

            // The Gauge's own status, once it is back, says what it runs: the layout was activated.
            lose_commit_answer = false;
            gauge.plug();
            expect(await controller.read_display_status()).toBe(true);
            expect(controller.state.display.status?.active?.sha256_hex).toBe(planned);
        } finally {
            await controller.close_project();
            controller.dispose();
        }
    });

    it("installs from the dialog with no project open, on the Gauge it finds by itself", async () => {
        const gauge = new SimulatedGauge({ max_chunk_bytes: 64 });
        const { controller, scratch } = await real_console(gauge);
        try {
            await controller.initialize();
            // Provisioned once by some project, which is then closed.
            expect(await controller.create_project(join(scratch, "sti"), "STI", 6)).toBe(true);
            expect(await controller.add_gauge("left")).toBe(true);
            expect(await controller.discover()).toBe(true);
            expect(await controller.provision(controller.state.discovery.devices[0]?.device_handle ?? "none", "gauge", "left")).toBe(true);
            expect(await controller.close_project()).toBe(true);
            expect(controller.state.project).toBeNull();

            await controller.open_install(document("NOPROJ"));
            const gauge_id = Buffer.from(gauge.device.device_id).toString("hex");
            expect(controller.state.display.device_id_hex).toBe(gauge_id);
            const shown = install_display(controller.state.display, { project: null, devices: controller.state.discovery.devices });
            expect(shown).toMatchObject({
                gauge_title: `Gauge ${gauge_id.slice(0, 8)}`,
                current: { label: "Built-in layout" },
                dictionary: { tone: "good" },
                can_install: true
            });
            expect(await controller.install_display()).toBe(true);
            expect(controller.state.display.install?.state).toBe("installed");
            expect(controller.state.display.status?.in_project).toBe(false);
            expect(Buffer.from(gauge.active?.sha256 ?? []).toString("hex")).toBe(controller.state.display.plan?.sha256_hex);
            expect(controller.close_install()).toBe(true);
        } finally {
            controller.dispose();
        }
    });
});
