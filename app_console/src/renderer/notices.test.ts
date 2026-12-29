// The floating notices dismiss themselves by severity, hold still while hovered or focused, never
// go by themselves while they wait for the operator or are not shown, and are kept in the recent
// messages once they go. On fake timers, through the controller over a scripted bridge.

import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";

import { create_display_document } from "../display_studio/domain/defaults";
import { IPC_METHODS } from "../ipc/console_ipc";
import type { ConsoleApi, DisplayInstallPlan, ProjectSummary } from "../ipc/console_ipc";
import { ConsoleController, MAX_NOTICES } from "./console_controller";
import { install_display } from "./display_install_model";
import {
    auto_dismiss_ms,
    ERROR_DISMISS_MS,
    INFO_DISMISS_MS,
    MAX_RECENT_NOTICES,
    MAX_VISIBLE_NOTICES,
    SUCCESS_DISMISS_MS,
    WARN_DISMISS_MS
} from "./notice_model";

const GAUGE_ID = "1f".repeat(16);

const PROJECT: ProjectSummary = {
    directory: "/projects/sti",
    name: "STI",
    project_id_hex: "bb".repeat(16),
    console_id_hex: "cc".repeat(16),
    project_revision: 3,
    hub_device_id_hex: "aa".repeat(16),
    espnow_channel: 6,
    secret_store_kind: "os-protected",
    secret_store_backend: "fake",
    dictionary: { name: "obduck_mvp", sha256_hex: "dd".repeat(32) },
    display_brightness_percent: null,
    devices: [{
        name: "left",
        role: "gauge",
        device_id_hex: GAUGE_ID,
        factory_mac_hex: "021122334455",
        hardware: "gauge-143",
        logical_address: 0x20,
        provisioned_revision: 3,
        needs_provisioning: false,
        in_hub_roster: true,
        in_provisioned_hub_roster: true,
        pending_transaction_id_hex: null
    }]
};

const PLAN: DisplayInstallPlan = {
    device_id_hex: GAUGE_ID,
    record_name: "left",
    document: { id: "road", name: "Road", revision: 1 },
    display_profile_id: "round-466",
    retargeted_from: null,
    panel_known: true,
    ok: true,
    issues: [],
    sha256_hex: "ee".repeat(32),
    encoded_size: 2048,
    max_encoded_bytes: 65536,
    dictionary_sha256_hex: "dd".repeat(32),
    already_active: false,
    brightness_percent: null
};

const ANSWERS: Partial<Record<keyof ConsoleApi, unknown>> = {
    project_open: { ok: true, value: PROJECT },
    recording_list: { ok: true, value: { active: null, recordings: [] } },
    display_identify: { ok: true, value: { device_id_hex: GAUGE_ID, shown_id: "1f1f1f1f", duration_ms: 10_000 } },
    display_install_plan: { ok: true, value: PLAN },
    display_install: {
        ok: true,
        value: { outcome: "committed_unconfirmed", sha256_hex: PLAN.sha256_hex, resumed: false, reconnects: 0, message: "The Gauge did not come back.", status: null }
    },
    display_status: { ok: false, error: { code: "DEVICE_NOT_ATTACHED", message: "the Gauge is not attached", detail: null } },
    project_get: { ok: false, error: { code: "INTERNAL", message: "boom", detail: null } }
};

const controller_of = (): ConsoleController => {
    const api: Partial<Record<keyof ConsoleApi, unknown>> = {};
    for (const method of IPC_METHODS) {
        api[method] = () => Promise.resolve(ANSWERS[method] ?? { ok: false, error: { code: "INTERNAL", message: `no answer for ${method}`, detail: null } });
    }
    return new ConsoleController({ client: { api: api as ConsoleApi, on_event: () => () => undefined }, confirm: () => false });
};

/** A warning notice, raised by asking to create a project with no folder. */
const warn = async (controller: ConsoleController): Promise<number> => {
    await controller.create_project("", "STI", 6);
    return controller.state.notices[0]!.id;
};

const titles = (controller: ConsoleController): string[] => controller.state.notices.map((notice) => notice.title);

let controller: ConsoleController;

beforeEach(() => {
    vi.useFakeTimers();
    controller = controller_of();
});

afterEach(() => {
    controller.dispose();
    vi.useRealTimers();
});

describe("notices that dismiss themselves", () => {
    it("go after a time set by their severity: info and success 5 s, warnings 10 s, errors 15 s", async () => {
        expect([INFO_DISMISS_MS, SUCCESS_DISMISS_MS, WARN_DISMISS_MS, ERROR_DISMISS_MS]).toEqual([5_000, 5_000, 10_000, 15_000]);
        const cases: [string, () => Promise<unknown>, number][] = [
            ["success", () => controller.open_project("/projects/sti"), SUCCESS_DISMISS_MS],
            ["info", () => controller.identify_unit("usb-1"), INFO_DISMISS_MS],
            ["warn", () => controller.create_project("", "STI", 6), WARN_DISMISS_MS],
            ["error", () => controller.read_hub_status("usb-9"), ERROR_DISMISS_MS]
        ];
        for (const [tone, raise, after_ms] of cases) {
            await raise();
            const notice = controller.state.notices[0]!;
            expect(notice.tone).toBe(tone);
            vi.advanceTimersByTime(after_ms - 1);
            expect(controller.state.notices.map((entry) => entry.id)).toContain(notice.id);
            vi.advanceTimersByTime(1);
            expect(controller.state.notices.map((entry) => entry.id)).not.toContain(notice.id);
            expect(controller.state.recent_notices[0]?.id).toBe(notice.id);
        }
    });

    it("hold still while hovered or focused, and count the full time again once left", async () => {
        const id = await warn(controller);
        vi.advanceTimersByTime(WARN_DISMISS_MS - 100);
        controller.hold_notice(id, "hover", true);
        vi.advanceTimersByTime(WARN_DISMISS_MS * 5);
        expect(titles(controller)).toEqual(["Choose a folder for the project"]);

        // Focus moves into it while the pointer is over it; the pointer leaving does not free it.
        controller.hold_notice(id, "focus", true);
        controller.hold_notice(id, "hover", false);
        vi.advanceTimersByTime(WARN_DISMISS_MS * 5);
        expect(controller.state.notices).toHaveLength(1);

        controller.hold_notice(id, "focus", false);
        vi.advanceTimersByTime(WARN_DISMISS_MS - 1);
        expect(controller.state.notices).toHaveLength(1);
        vi.advanceTimersByTime(1);
        expect(controller.state.notices).toHaveLength(0);
        // A hold reported after it went changes nothing.
        controller.hold_notice(id, "hover", true);
        expect(controller.state.notices).toHaveLength(0);
    });

    it("never go by themselves while they wait for the operator's choice", () => {
        for (const tone of ["info", "success", "warn", "error"] as const) {
            expect(auto_dismiss_ms({ tone, awaits_choice: true })).toBeNull();
            expect(auto_dismiss_ms({ tone, awaits_choice: false })).toBeGreaterThan(0);
        }
    });

    it("count down only while shown: one below the visible ones waits its turn, then gets its full time", async () => {
        const oldest = await warn(controller);
        for (let index = 0; index < MAX_VISIBLE_NOTICES; index += 1) {
            vi.advanceTimersByTime(1_000);
            await warn(controller);
        }
        const ids = (): number[] => controller.state.notices.map((notice) => notice.id);
        expect(ids().indexOf(oldest)).toBe(MAX_VISIBLE_NOTICES);
        // It is 4 s now. At 10 s the oldest would have gone had it counted while hidden.
        vi.advanceTimersByTime(6_000);
        expect(ids()).toContain(oldest);
        // At 11 s the first visible one goes, the oldest is shown, and its full time starts.
        vi.advanceTimersByTime(999);
        expect(ids()).toHaveLength(MAX_VISIBLE_NOTICES + 1);
        vi.advanceTimersByTime(1);
        expect(ids()).toHaveLength(MAX_VISIBLE_NOTICES);
        expect(ids().indexOf(oldest)).toBe(MAX_VISIBLE_NOTICES - 1);
        vi.advanceTimersByTime(WARN_DISMISS_MS - 1);
        expect(ids()).toContain(oldest);
        vi.advanceTimersByTime(1);
        expect(ids()).not.toContain(oldest);
    });

    it("are kept in the recent messages, newest first, whether dismissed or timed out, and pushed out ones too", async () => {
        const first = await warn(controller);
        const second = await warn(controller);
        controller.dismiss_notice(second);
        expect(controller.state.recent_notices.map((notice) => notice.id)).toEqual([second]);
        vi.advanceTimersByTime(WARN_DISMISS_MS);
        expect(controller.state.recent_notices.map((notice) => notice.id)).toEqual([first, second]);
        expect(controller.state.recent_notices[0]).toMatchObject({ tone: "warn", title: "Choose a folder for the project" });

        // More notices than the controller keeps: the ones pushed out are not lost either.
        for (let index = 0; index < MAX_NOTICES + 3; index += 1) {
            await warn(controller);
        }
        expect(controller.state.notices).toHaveLength(MAX_NOTICES);
        expect(controller.state.recent_notices).toHaveLength(5);
        // The list keeps the last twenty: 27 notices in all have been raised.
        for (let index = 0; index < 10; index += 1) {
            await warn(controller);
        }
        vi.advanceTimersByTime(WARN_DISMISS_MS * (MAX_NOTICES + 1));
        expect(controller.state.notices).toHaveLength(0);
        expect(controller.state.recent_notices).toHaveLength(MAX_RECENT_NOTICES);
    });

    it("keep an unconfirmed install readable in the Install dialog after its notice has gone", async () => {
        await controller.open_project("/projects/sti");
        controller.choose_display_gauge(GAUGE_ID);
        expect(await controller.plan_display_install(create_display_document({ id: "road", name: "Road" }))).toBe(true);
        expect(await controller.install_display()).toBe(false);
        expect(titles(controller)).toContain("Road is not confirmed");

        vi.advanceTimersByTime(ERROR_DISMISS_MS);
        expect(controller.state.notices).toHaveLength(0);
        expect(controller.state.recent_notices.map((notice) => notice.title)).toContain("Road is not confirmed");
        const pane = install_display(controller.state.display, { project: controller.state.project, devices: [] });
        expect(pane.progress).toMatchObject({
            visible: true,
            text: "The commit was sent, and the Gauge has not confirmed it: it may have activated Road. Read its status.",
            tone: "warn"
        });
    });
});
