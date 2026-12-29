// Draws the Console's state into the window and sends the operator's actions to the controller.
//
// Everything decided here is presentation; every rule lives in the modules this one imports and
// is tested there. A section is redrawn only when the slice of state it shows changed, so a live
// view at 20 events a second does not rebuild the wizard's selects under the operator's pointer.

import type {
    DeviceSummary,
    DiscoveredDevice,
    DisplayDocument,
    HubCommandKind,
    LogMarkerKindName,
    ProjectSummary
} from "../ipc/console_ipc";
import type { ConsoleController, ConsoleState, Notice, NoticeHold } from "./console_controller";
import { project_brightness_words } from "./brightness_model";
import { MAX_VISIBLE_NOTICES } from "./notice_model";
import { describe_device, device_row_summary, split_attached } from "./device_view";
import { device_icon, toolbar_icon } from "./device_icons";
import { install_display, INSTALL_POLL_MS } from "./display_install_model";
import type { Tone } from "./device_view";
import { hub_display, project_hub_handles } from "./hub_model";
import { is_live_active, live_display, values_expire_at_ms } from "./live_model";
import { device_strip } from "./device_strip_model";
import type { StripItem } from "./device_strip_model";
import { draw_device_strip } from "./device_strip_view";
import { build_wizard, display_name, HUB_RECORD_NAME, record_key, step_address_text } from "./provision_wizard";
import { recording_display } from "./recording_model";
import type { WizardStep } from "./provision_wizard";

export type ConsoleMode = "fleet" | "live" | "studio";

/** How long a row or card the device strip located stays marked. */
const LOCATED_MARK_MS = 1600;

type Child = Node | string | null;

const element = <K extends keyof HTMLElementTagNameMap>(
    tag: K,
    class_name: string | null,
    ...children: Child[]
): HTMLElementTagNameMap[K] => {
    const node = document.createElement(tag);
    if (class_name !== null) {
        node.className = class_name;
    }
    for (const child of children) {
        if (child !== null) {
            node.append(child);
        }
    }
    return node;
};

const by_id = <T extends HTMLElement>(id: string): T => {
    const node = document.getElementById(id);
    if (node === null) {
        throw new Error(`required renderer element '#${id}' is missing`);
    }
    return node as T;
};

const button = (label: string, class_name: string, on_click: () => void, disabled = false): HTMLButtonElement => {
    const node = element("button", class_name, label);
    node.type = "button";
    node.disabled = disabled;
    node.addEventListener("click", on_click);
    return node;
};

const badge = (text: string, tone: Tone): HTMLSpanElement => element("span", `tone-badge tone-${tone}`, text);

const fill_facts = <T extends HTMLElement>(list: T, facts: [string, string][]): T => {
    list.replaceChildren(...facts.flatMap(([term, detail]) => {
        const value = element("dd", null, detail);
        value.title = detail;
        return [element("dt", null, term), value];
    }));
    return list;
};

const facts_list = (class_name: string, facts: [string, string][]): HTMLDListElement => fill_facts(element("dl", class_name), facts);

const short_hex = (hex: string): string => (hex.length > 12 ? `${hex.slice(0, 8)}…${hex.slice(-4)}` : hex);

/** A notice's words: its title, text, and the main process's code, message and detail. */
const notice_body = (notice: Notice): HTMLElement[] => {
    const error = notice.error;
    return [
        element("div", "notice-head", element("strong", null, notice.title)),
        element("p", null, notice.text),
        ...(error === null ? [] : [element("p", "notice-message", `${error.code}: ${error.message}`)]),
        ...(error !== null && error.detail !== null ? [element("p", "notice-message", error.detail)] : [])
    ];
};

// --- project -----------------------------------------------------------------------------------

const record_status = (record: DeviceSummary, project: ProjectSummary): [string, Tone] => {
    const wizard = build_wizard(project, []);
    const step = wizard.steps.find((candidate) => candidate.role === record.role && candidate.record_name === record.name);
    if (step === undefined) {
        return ["", "neutral"];
    }
    const tones: Record<WizardStep["status"], Tone> = {
        needs_provisioning: "warn",
        not_yet_provisioned: "warn",
        waiting_for_vehicle_unit: "neutral",
        provisioned: "good"
    };
    return [step.status_label, tones[step.status]];
};

export class ConsoleView {
    readonly #controller: ConsoleController;
    #mode: ConsoleMode = "fleet";
    #drawn: Partial<ConsoleState> = {};
    #drawn_mode: ConsoleMode | null = null;
    /** The operator's chosen unit per wizard step, kept across redraws while still offered. */
    #chosen = new Map<string, string>();
    /** The telemetry plan the last Hub status named, for the plan and log buttons. */
    #hub_plan_id: number | null = null;
    #on_mode: (mode: ConsoleMode) => void;
    /** Redraws the live view when its values go silent. */
    #live_expiry: ReturnType<typeof setTimeout> | null = null;
    /** Display Studio's document as the editor holds it now. */
    #current_document: () => DisplayDocument;
    /** The layout to be sent, in each preview state the Gauge draws, small. */
    #install_preview: (() => HTMLElement) | undefined;
    /** Looks for Gauges while the Install dialog is open. */
    #install_poll: ReturnType<typeof setInterval> | null = null;
    /** Whether "Show all serial ports" is on, kept across redraws. */
    #show_all_ports = false;
    /** The project brightness the level field was last filled from, so a redraw keeps what the
     * operator is typing until the project's level itself changes. */
    #drawn_brightness: { directory: string; percent: number | null } | null = null;
    /** The attached-device rows the operator expanded, by device handle, kept across redraws. */
    readonly #open_rows = new Set<string>();
    /** The card drawn for each notice showing, by notice ID. */
    #notice_cards = new Map<number, HTMLElement>();

    constructor(
        controller: ConsoleController,
        on_mode: (mode: ConsoleMode) => void,
        current_document: () => DisplayDocument,
        install_preview?: () => HTMLElement
    ) {
        this.#controller = controller;
        this.#on_mode = on_mode;
        this.#current_document = current_document;
        this.#install_preview = install_preview;
    }

    /** Opens the Install dialog: the top bar's Install button is the only way in. The Console
     * looks for Gauges every `INSTALL_POLL_MS` until it closes. */
    open_install(): void {
        const dialog = by_id<HTMLDialogElement>("install_dialog");
        if (dialog.open) {
            return;
        }
        const states = by_id("install_states");
        states.replaceChildren(...(this.#install_preview === undefined ? [] : [this.#install_preview()]));
        this.#close_install_menu();
        dialog.showModal();
        const document = this.#current_document();
        void this.#controller.open_install(document);
        if (this.#install_poll !== null) {
            clearInterval(this.#install_poll);
        }
        this.#install_poll = setInterval(() => {
            void this.#controller.poll_install_gauges(document);
        }, INSTALL_POLL_MS);
    }

    #close_install(): void {
        if (!this.#controller.close_install()) {
            return;
        }
        if (this.#install_poll !== null) {
            clearInterval(this.#install_poll);
            this.#install_poll = null;
        }
        this.#close_install_menu();
        const dialog = by_id<HTMLDialogElement>("install_dialog");
        if (dialog.open) {
            dialog.close();
        }
    }

    #close_install_menu(): void {
        by_id("install_menu").hidden = true;
        by_id("install_menu_button").setAttribute("aria-expanded", "false");
    }

    mount(): void {
        // The area tabs' icons, which are all a tab shows at narrow widths.
        document.querySelectorAll<HTMLElement>(".mode-icon[data-icon]").forEach((holder) => {
            holder.replaceChildren(toolbar_icon(document, holder.dataset.icon as "project" | "live" | "studio", 18));
        });
        this.#bind();
        this.#controller.subscribe((state) => {
            this.#draw(state);
        });
        this.#draw(this.#controller.state);
    }

    set_mode(mode: ConsoleMode): void {
        this.#mode = mode;
        document.querySelectorAll<HTMLButtonElement>("[data-mode]").forEach((tab) => {
            tab.setAttribute("aria-pressed", tab.dataset.mode === mode ? "true" : "false");
        });
        by_id("fleet_mode").hidden = mode !== "fleet";
        by_id("live_mode").hidden = mode !== "live";
        by_id("main_content").hidden = mode !== "studio";
        document.querySelectorAll<HTMLElement>(".studio-only").forEach((node) => {
            node.hidden = mode !== "studio";
        });
        this.#on_mode(mode);
        this.#draw(this.#controller.state);
    }

    // --- binding -------------------------------------------------------------------------------

    #bind(): void {
        const controller = this.#controller;
        document.querySelectorAll<HTMLButtonElement>("[data-mode]").forEach((tab) => {
            tab.addEventListener("click", () => {
                this.set_mode(tab.dataset.mode as ConsoleMode);
            });
        });

        by_id<HTMLFormElement>("project_create_form").addEventListener("submit", (event) => {
            event.preventDefault();
            void controller.create_project(
                by_id<HTMLInputElement>("create_directory").value,
                by_id<HTMLInputElement>("create_name").value,
                Number(by_id<HTMLInputElement>("create_channel").value)
            );
        });
        by_id<HTMLFormElement>("project_open_form").addEventListener("submit", (event) => {
            event.preventDefault();
            void controller.open_project(by_id<HTMLInputElement>("open_directory").value);
        });
        by_id<HTMLButtonElement>("create_choose_button").addEventListener("click", () => {
            void controller.choose_directory("create").then((chosen) => {
                if (chosen !== null) {
                    by_id<HTMLInputElement>("create_directory").value = chosen;
                }
            });
        });
        by_id<HTMLButtonElement>("open_choose_button").addEventListener("click", () => {
            void controller.choose_directory("open").then((chosen) => {
                if (chosen !== null) {
                    by_id<HTMLInputElement>("open_directory").value = chosen;
                    void controller.open_project(chosen);
                }
            });
        });
        by_id<HTMLButtonElement>("project_close_button").addEventListener("click", () => {
            void controller.close_project();
        });

        const record_name = by_id<HTMLInputElement>("record_name");
        const after_add = (added: boolean): void => {
            if (added) {
                record_name.value = "";
            }
        };
        by_id<HTMLFormElement>("record_add_form").addEventListener("submit", (event) => {
            event.preventDefault();
            void controller.add_gauge(record_name.value).then(after_add);
        });
        by_id<HTMLButtonElement>("add_bridge_button").addEventListener("click", () => {
            void controller.add_bridge(record_name.value).then(after_add);
        });

        const brightness = by_id<HTMLInputElement>("brightness_input");
        by_id<HTMLFormElement>("brightness_form").addEventListener("submit", (event) => {
            event.preventDefault();
            void controller.set_display_brightness(brightness.value);
        });
        by_id<HTMLButtonElement>("brightness_clear_button").addEventListener("click", () => {
            void controller.set_display_brightness(null);
        });

        by_id<HTMLButtonElement>("discover_button").addEventListener("click", () => {
            void controller.discover();
        });
        by_id<HTMLButtonElement>("live_discover_button").addEventListener("click", () => {
            void controller.discover();
        });
        by_id<HTMLInputElement>("show_all_ports").addEventListener("change", (event) => {
            this.#show_all_ports = (event.currentTarget as HTMLInputElement).checked;
            this.#draw_devices(this.#controller.state);
        });
        by_id<HTMLInputElement>("include_unknown_vendors").addEventListener("change", (event) => {
            controller.set_include_unknown_vendors((event.currentTarget as HTMLInputElement).checked);
        });

        by_id<HTMLButtonElement>("live_start_button").addEventListener("click", () => {
            const handle = by_id<HTMLSelectElement>("live_device").value;
            void controller.start_live(handle, Number(by_id<HTMLInputElement>("live_hz").value));
        });
        by_id<HTMLButtonElement>("live_stop_button").addEventListener("click", () => {
            void controller.stop_live();
        });

        by_id<HTMLButtonElement>("recording_start_button").addEventListener("click", () => {
            void controller.start_recording();
        });
        by_id<HTMLButtonElement>("recording_stop_button").addEventListener("click", () => {
            void controller.stop_recording();
        });
        const marker_label = by_id<HTMLInputElement>("recording_marker_label");
        const add_marker = (): void => {
            void controller.mark_recording(marker_label.value).then((marked) => {
                if (marked) {
                    marker_label.value = "";
                }
            });
        };
        by_id<HTMLButtonElement>("recording_mark_button").addEventListener("click", add_marker);
        marker_label.addEventListener("keydown", (event) => {
            if (event.key === "Enter") {
                add_marker();
            }
        });
        by_id<HTMLButtonElement>("recordings_refresh_button").addEventListener("click", () => {
            void controller.refresh_recordings();
        });

        const hub = (): string => by_id<HTMLSelectElement>("hub_device").value;
        const plan_id = (): number | null => this.#hub_plan_id;
        by_id<HTMLButtonElement>("hub_status_button").addEventListener("click", () => {
            void controller.read_hub_status(hub());
        });
        by_id<HTMLButtonElement>("hub_stream_on").addEventListener("click", () => {
            void controller.hub_command(hub(), { kind: "set_streaming", enabled: true });
        });
        by_id<HTMLButtonElement>("hub_stream_off").addEventListener("click", () => {
            void controller.hub_command(hub(), { kind: "set_streaming", enabled: false });
        });
        by_id<HTMLButtonElement>("hub_plan_select").addEventListener("click", () => {
            const plan = plan_id();
            if (plan !== null) {
                void controller.hub_command(hub(), { kind: "select_telemetry_plan", plan_id: plan });
            }
        });
        by_id<HTMLButtonElement>("hub_log_start").addEventListener("click", () => {
            const plan = plan_id();
            if (plan !== null) {
                void controller.hub_command(hub(), { kind: "start_log", plan_id: plan, label: by_id<HTMLInputElement>("hub_log_label").value });
            }
        });
        by_id<HTMLButtonElement>("hub_log_stop").addEventListener("click", () => {
            void controller.hub_command(hub(), { kind: "stop_log" });
        });
        by_id<HTMLButtonElement>("hub_log_status").addEventListener("click", () => {
            void controller.hub_command(hub(), { kind: "get_log_status" });
        });
        by_id<HTMLButtonElement>("hub_marker_add").addEventListener("click", () => {
            const marker = by_id<HTMLSelectElement>("hub_marker_kind").value as LogMarkerKindName;
            void controller.hub_command(hub(), { kind: "add_log_marker", marker });
        });
        by_id<HTMLSelectElement>("hub_device").addEventListener("change", () => {
            this.#draw_hub(this.#controller.state);
        });

        const dialog = by_id<HTMLDialogElement>("install_dialog");
        // Escape closes the dialog, except while an install runs.
        dialog.addEventListener("cancel", (event) => {
            event.preventDefault();
            this.#close_install();
        });
        by_id<HTMLButtonElement>("install_close_button").addEventListener("click", () => this.#close_install());
        by_id<HTMLButtonElement>("install_done_button").addEventListener("click", () => this.#close_install());
        by_id("install_gauges").addEventListener("click", (event) => {
            const choice = (event.target as HTMLElement).closest<HTMLButtonElement>("[data-device-id]");
            if (choice !== null && !choice.disabled) {
                controller.choose_display_gauge(choice.dataset.deviceId ?? null, this.#current_document());
            }
        });
        by_id<HTMLButtonElement>("install_menu_button").addEventListener("click", (event) => {
            const menu = by_id("install_menu");
            menu.hidden = !menu.hidden;
            (event.currentTarget as HTMLButtonElement).setAttribute("aria-expanded", menu.hidden ? "false" : "true");
        });
        dialog.addEventListener("click", (event) => {
            const anchor = dialog.querySelector(".install-menu-anchor");
            if (anchor !== null && !anchor.contains(event.target as Node)) {
                this.#close_install_menu();
            }
        });
        by_id<HTMLButtonElement>("install_identify_button").addEventListener("click", () => {
            this.#close_install_menu();
            void controller.identify_display();
        });
        by_id<HTMLButtonElement>("install_restore_button").addEventListener("click", () => {
            this.#close_install_menu();
            void controller.restore_previous_display();
        });
        by_id<HTMLButtonElement>("install_button").addEventListener("click", () => {
            void controller.install_display();
        });
        by_id<HTMLButtonElement>("install_cancel_button").addEventListener("click", () => {
            void controller.cancel_display_install();
        });
    }

    // --- drawing -------------------------------------------------------------------------------

    #draw(state: ConsoleState): void {
        const drawn = this.#drawn;
        const mode_changed = this.#drawn_mode !== this.#mode;
        const project_changed = drawn.project !== state.project || drawn.operation !== state.operation ||
            drawn.last_change !== state.last_change;
        const devices_changed = drawn.discovery !== state.discovery;
        const provisioning_changed = drawn.provisioning !== state.provisioning;
        const live_changed = drawn.live !== state.live;

        if (project_changed || mode_changed) {
            this.#draw_project(state);
        }
        if (drawn.project !== state.project || devices_changed || drawn.hub !== state.hub || this.#drawn_mode === null) {
            draw_device_strip(by_id("device_strip"), device_strip(state), (item) => {
                this.#locate(item);
            });
        }
        if (project_changed || devices_changed || mode_changed) {
            this.#draw_devices(state);
        }
        if (project_changed || devices_changed || provisioning_changed || mode_changed) {
            this.#draw_wizard(state);
        }
        if (project_changed || devices_changed || live_changed || mode_changed) {
            this.#draw_live(state);
        }
        if (project_changed || devices_changed || drawn.hub !== state.hub || mode_changed) {
            this.#draw_hub(state);
        }
        if (project_changed || live_changed || drawn.recording !== state.recording || mode_changed) {
            this.#draw_recording(state);
        }
        if (project_changed || devices_changed || drawn.display !== state.display || mode_changed) {
            this.#draw_display(state);
        }
        if (drawn.notices !== state.notices) {
            this.#draw_notices(state.notices);
        }
        if (drawn.recent_notices !== state.recent_notices) {
            this.#draw_recent_notices(state.recent_notices);
        }
        this.#drawn = state;
        this.#drawn_mode = this.#mode;
    }

    /** A status-bar badge was clicked: on the Project & provisioning tab, open the attached unit's
     * row, or with none attached show the record's row (or, with no project, the unit's), and mark
     * it for a moment. */
    #locate(item: StripItem): void {
        this.set_mode("fleet");
        const target = item.target;
        const handle = item.device_handle ?? (target.kind === "unit" ? target.device_handle : null);
        let found: HTMLElement | undefined;
        if (handle !== null) {
            this.#open_rows.add(handle);
            this.#draw_devices(this.#controller.state);
            found = Array.from(document.querySelectorAll<HTMLElement>("#discovered_list [data-handle]")).find((node) => node.dataset.handle === handle);
        }
        if (found === undefined && target.kind === "record") {
            found = Array.from(document.querySelectorAll<HTMLElement>("#record_list [data-record-key]")).find((node) => node.dataset.recordKey === target.key);
        }
        if (found === undefined) {
            return;
        }
        const marked = found;
        const reduced = window.matchMedia("(prefers-reduced-motion: reduce)").matches;
        marked.scrollIntoView({ block: "nearest", behavior: reduced ? "auto" : "smooth" });
        marked.tabIndex = -1;
        marked.focus({ preventScroll: true });
        marked.classList.add("is-located");
        setTimeout(() => {
            marked.classList.remove("is-located");
        }, LOCATED_MARK_MS);
    }

    #draw_project(state: ConsoleState): void {
        const project = state.project;
        const busy = state.operation !== null;
        by_id("project_heading").textContent = project === null ? "No project open" : project.name;
        by_id("project_forms").hidden = project !== null;
        by_id("project_details").hidden = project === null;
        const close = by_id<HTMLButtonElement>("project_close_button");
        close.hidden = project === null;
        close.disabled = busy;
        document.querySelectorAll<HTMLButtonElement>(
            "#project_create_form button, #project_open_form button, #record_add_form button, #brightness_form button"
        ).forEach((node) => {
            node.disabled = busy;
        });
        by_id("console_status").textContent = state.operation === null
            ? (project === null ? "No project open" : `${project.name} · revision ${String(project.project_revision)}`)
            : `${state.operation}…`;
        if (project === null) {
            this.#drawn_brightness = null;
            return;
        }

        fill_facts(by_id("project_facts"), [
            ["Revision", String(project.project_revision)],
            ["Folder", project.directory],
            ["Project ID", short_hex(project.project_id_hex)],
            ["Console ID", short_hex(project.console_id_hex)],
            ["Hub ID", `${short_hex(project.hub_device_id_hex)} (reserved)`],
            ["ESP-NOW channel", String(project.espnow_channel)],
            ["Key store", `${project.secret_store_kind} · ${project.secret_store_backend}`],
            ["Dictionary", `${project.dictionary.name} · ${short_hex(project.dictionary.sha256_hex)}`]
        ]);

        this.#draw_brightness(project);

        const rows = project.devices.map((record) => {
            const [status, tone] = record_status(record, project);
            const actions = element("span", "record-actions");
            if (record.role === "gauge") {
                actions.append(button("Replace", "button quiet compact-button", () => {
                    void this.#controller.replace_gauge(record.name);
                }, busy));
            }
            if (record.role !== "hub") {
                actions.append(button("Remove", "button danger-quiet compact-button", () => {
                    void this.#controller.remove_device(record.name);
                }, busy));
            }
            const details = [
                record.logical_address === null ? null : `address 0x${record.logical_address.toString(16)}`,
                `ID ${short_hex(record.device_id_hex)}`,
                record.factory_mac_hex === null ? "MAC not yet known" : `MAC ${record.factory_mac_hex}`,
                record.role === "gauge"
                    ? (record.in_provisioned_hub_roster
                        ? "the Hub admits it"
                        : record.in_hub_roster ? "in the Hub's next roster: the Hub needs provisioning" : "not yet in the Hub's roster")
                    : null
            ].filter((part): part is string => part !== null).join(" · ");
            const row = element("div", "record-row",
                element("div", "record-main", element("strong", null, display_name(record)), badge(status, tone)),
                element("div", "record-detail", details),
                actions);
            row.dataset.recordKey = record_key(record.role, record.name);
            return row;
        });
        if (!project.devices.some((record) => record.role === "hub")) {
            const row = element("div", "record-row",
                element("div", "record-main", element("strong", null, "Hub"), badge("Not provisioned yet: its ID is reserved", "warn")),
                element("div", "record-detail", `ID ${short_hex(project.hub_device_id_hex)} · provisioned last`));
            row.dataset.recordKey = record_key("hub", HUB_RECORD_NAME);
            rows.push(row);
        }
        by_id("record_list").replaceChildren(...(rows.length === 0 ? [element("p", "empty-note", "No devices yet.")] : rows));

        const note = by_id("last_change");
        const change = state.last_change;
        note.hidden = change === null;
        if (change !== null) {
            note.replaceChildren(
                element("strong", null, change.headline),
                element("span", null, change.needing_provisioning.length === 0
                    ? "Nothing needs provisioning."
                    : `Now needing provisioning: ${change.needing_provisioning.join(", ")}.`)
            );
        }
    }

    /** The project's one display brightness (D-101): its level field and what it means. */
    #draw_brightness(project: ProjectSummary): void {
        const percent = project.display_brightness_percent;
        const drawn = this.#drawn_brightness;
        if (drawn === null || drawn.directory !== project.directory || drawn.percent !== percent) {
            by_id<HTMLInputElement>("brightness_input").value = percent === null ? "" : String(percent);
            this.#drawn_brightness = { directory: project.directory, percent };
        }
        by_id("brightness_note").textContent = project_brightness_words(percent);
        const clear = by_id<HTMLButtonElement>("brightness_clear_button");
        clear.disabled = clear.disabled || percent === null;
    }

    #draw_devices(state: ConsoleState): void {
        const discovery = state.discovery;
        by_id<HTMLButtonElement>("discover_button").disabled = state.operation !== null;
        by_id<HTMLButtonElement>("live_discover_button").disabled = state.operation !== null;
        by_id<HTMLInputElement>("include_unknown_vendors").checked = discovery.include_unknown_vendors;
        const { rows, hidden_rows, hidden_ports } = split_attached(discovery.devices);
        let summary: string;
        if (discovery.generation === 0) {
            summary = "Not scanned yet. Devices are identified by asking each interface for Hello, never by port order.";
        } else if (rows.length === 0) {
            summary = `Scan ${String(discovery.generation)}: no OBDuck device found.`;
        } else {
            summary = `Scan ${String(discovery.generation)}: ${String(rows.length)} device${rows.length === 1 ? "" : "s"}. ` +
                "Each is named by this scan only; scanning again renames them all.";
        }
        by_id("discovery_summary").textContent = summary;
        // Forget the rows a scan no longer finds.
        const handles = new Set(discovery.devices.map((device) => device.device_handle));
        for (const handle of this.#open_rows) {
            if (!handles.has(handle)) {
                this.#open_rows.delete(handle);
            }
        }
        by_id("discovered_list").replaceChildren(...rows.map((device) => this.#device_row(device)));

        const hidden = hidden_rows.length + hidden_ports.length;
        by_id<HTMLInputElement>("show_all_ports").checked = this.#show_all_ports;
        by_id("show_all_ports_label").textContent = hidden === 0 ? "Show all serial ports" : `Show all serial ports (${String(hidden)} more)`;
        by_id("other_ports_section").hidden = !this.#show_all_ports;
        const others: HTMLElement[] = hidden_rows.map((device) => this.#device_row(device));
        if (hidden_ports.length > 0) {
            others.push(element("div", "other-ports",
                element("strong", null, `Not USB (${String(hidden_ports.length)})`),
                element("p", "pane-note", "No USB vendor ID, so not USB devices (Bluetooth serial ports, for example). Never probed."),
                element("ul", "other-ports-list", ...hidden_ports.map((path) => element("li", null, path)))));
        }
        if (others.length === 0) {
            others.push(element("p", "pane-note", discovery.generation === 0 ? "Scan to list them." : "No other serial port."));
        }
        by_id("other_ports_list").replaceChildren(...others);
    }

    /** One attached device: a row of its icon, name, role, state and port, which expands to its
     * full card. */
    #device_row(device: DiscoveredDevice): HTMLElement {
        const row = device_row_summary(device);
        const icon = row.role === null ? element("span", "device-icon device-icon-blank") : device_icon(document, row.role);
        const summary = element("summary", "device-row-summary",
            icon,
            element("strong", "device-row-name", row.name),
            // "Hub Hub" says nothing twice: the role shows beside a record's name or an unknown kind.
            element("span", "device-row-role", row.role_label === row.name ? "" : row.role_label),
            badge(row.state.label, row.state.tone),
            element("code", "device-row-port", row.port));
        summary.title = `${row.name}: ${row.state.label}, on ${row.port}`;
        const details = element("details", "device-row", summary, this.#device_card(device));
        details.dataset.handle = device.device_handle;
        details.open = this.#open_rows.has(device.device_handle);
        details.addEventListener("toggle", () => {
            if (details.open) {
                this.#open_rows.add(device.device_handle);
            } else {
                this.#open_rows.delete(device.device_handle);
            }
        });
        return details;
    }

    #device_card(device: DiscoveredDevice): HTMLElement {
        const model = describe_device(device);
        const card = element("div", "device-card",
            element("div", "device-card-head",
                element("strong", null, model.title),
                badge(model.identification.label, model.identification.tone),
                element("code", "handle", model.device_handle)),
            element("p", "device-line", model.identification.explanation),
            model.compatibility === null
                ? null
                : element("p", `device-line${model.compatibility.refused ? " refused" : ""}`, model.compatibility.explanation),
            element("p", `device-line tone-text-${model.relation.tone}`, model.relation.label),
            ...model.warnings.map((warning) => element("p", "device-warning", warning)),
            facts_list("project-facts device-facts", model.facts));
        // Any Gauge that answered Hello can show its identify screen, a factory one included.
        if (device.identification === "product" && device.hello?.role === "gauge") {
            const identify = element("button", "button quiet compact-button", "Identify");
            identify.type = "button";
            // The controller refuses it, with a notice, while another Gauge request is in flight.
            identify.disabled = device.busy;
            identify.addEventListener("click", () => {
                void this.#controller.identify_unit(device.device_handle);
            });
            card.append(identify);
        }
        return card;
    }

    #draw_wizard(state: ConsoleState): void {
        const project = state.project;
        const list = by_id("wizard_steps");
        if (project === null) {
            by_id("wizard_summary").textContent = "Open or create a project to provision devices.";
            list.replaceChildren();
        } else {
            const wizard = build_wizard(project, state.discovery.devices);
            by_id("wizard_summary").textContent = state.discovery.generation === 0
                ? `${wizard.summary} Scan to find the units to provision.`
                : wizard.summary;
            list.replaceChildren(...wizard.steps.map((step) => this.#wizard_step(step, step.key === wizard.next_step_key, state)));
        }

        const run = state.provisioning;
        const section = by_id("provision_log_section");
        section.hidden = run === null;
        if (run !== null) {
            const target = run.role === "hub" ? "the Hub" : run.name;
            const phase = run.phase === "running" ? "running" : run.phase === "done" ? "finished" : "did not finish";
            by_id("provision_log_title").textContent = `Provisioning ${target}: ${phase}`;
            by_id("provision_log").textContent = run.lines.length === 0 ? "Waiting for the device…" : run.lines.join("\n");
        }
    }

    #wizard_step(step: WizardStep, is_next: boolean, state: ConsoleState): HTMLElement {
        const tones: Record<WizardStep["status"], Tone> = {
            needs_provisioning: "warn",
            not_yet_provisioned: "warn",
            waiting_for_vehicle_unit: "neutral",
            provisioned: "good"
        };
        const item = element("li", `wizard-step${is_next ? " is-next" : ""}${step.blocked_reason === null ? "" : " is-blocked"}`,
            element("div", "wizard-step-head",
                element("strong", null, step.title),
                badge(step.status_label, tones[step.status])),
            step_address_text(step) === null ? null : element("span", "wizard-step-detail", step_address_text(step)));
        if (step.blocked_reason !== null) {
            item.append(element("p", "wizard-blocked", step.blocked_reason));
        }
        if (state.discovery.generation === 0) {
            return item;
        }
        if (step.candidates.length === 0) {
            item.append(element("p", "wizard-step-detail", `No ${step.role === "hub" ? "Hub" : step.role === "gauge" ? "Gauge" : "Bridge"} attached. Attach one and scan.`));
            return item;
        }
        const select = element("select", "wizard-select");
        select.setAttribute("aria-label", `Unit to provision as ${step.title}`);
        for (const candidate of step.candidates) {
            const option = element("option", null, candidate.eligible ? candidate.label : `${candidate.label}: not usable`);
            option.value = candidate.device_handle;
            option.disabled = !candidate.eligible;
            select.append(option);
        }
        const eligible = step.candidates.filter((candidate) => candidate.eligible);
        const remembered = this.#chosen.get(step.key);
        const chosen = eligible.find((candidate) => candidate.device_handle === remembered) ?? eligible[0];
        // With nothing usable, the first refused unit stays shown, so the select is never blank.
        select.value = chosen?.device_handle ?? step.candidates[0]?.device_handle ?? "";
        select.addEventListener("change", () => {
            this.#chosen.set(step.key, select.value);
        });
        const run = button(step.status === "provisioned" || step.status === "waiting_for_vehicle_unit" ? "Provision again" : "Provision",
            "button primary compact-button", () => {
                void this.#controller.provision(select.value, step.role, step.record_name);
            }, state.operation !== null || chosen === undefined || step.blocked_reason !== null);
        item.append(element("div", "wizard-step-actions", select, run));
        for (const candidate of step.candidates) {
            if (candidate.reason !== null) {
                item.append(element("p", candidate.eligible ? "wizard-step-detail" : "wizard-refused", `${candidate.label}: ${candidate.reason}`));
            }
        }
        return item;
    }

    /**
     * Draws the live view again when the values it shows go silent, so no value outlives the
     * silence bound on screen for want of an event to redraw it (invariant 2).
     */
    #expire_live_values(state: ConsoleState, expire_at_ms: number | null, now_ms: number): void {
        if (this.#live_expiry !== null) {
            clearTimeout(this.#live_expiry);
            this.#live_expiry = null;
        }
        if (expire_at_ms === null) {
            return;
        }
        this.#live_expiry = setTimeout(() => {
            this.#live_expiry = null;
            if (this.#controller.state.live === state.live) {
                this.#draw_live(this.#controller.state);
            }
        }, Math.max(0, expire_at_ms - now_ms) + 1);
    }

    #draw_live(state: ConsoleState): void {
        const live = state.live;
        const active = is_live_active(live);
        const select = by_id<HTMLSelectElement>("live_device");
        const offered = state.discovery.devices.filter((device) =>
            device.identification === "product" && (device.hello?.role === "hub" || device.hello?.role === "bridge"));
        const previous = select.value;
        select.replaceChildren(...offered.map((device) => {
            const usable = device.relation === "this_project" && !device.busy;
            const model = describe_device(device);
            const option = element("option", null,
                `${model.title}${device.record_name === null ? "" : ` ${device.record_name}`} · ${device.usb.port_path ?? device.device_handle}` +
                    (usable ? "" : device.busy ? " (busy)" : " (not provisioned in this project)"));
            option.value = device.device_handle;
            option.disabled = !usable;
            return option;
        }));
        const usable_handles = offered.filter((device) => device.relation === "this_project" && !device.busy).map((device) => device.device_handle);
        if (usable_handles.includes(previous)) {
            select.value = previous;
        } else if (usable_handles[0] !== undefined) {
            select.value = usable_handles[0];
        }
        select.disabled = active;
        by_id<HTMLButtonElement>("live_start_button").disabled = active || usable_handles.length === 0 || state.project === null;
        by_id<HTMLButtonElement>("live_stop_button").disabled = !active || live?.live_id === null;
        by_id("live_device_note").textContent = state.project === null
            ? "Open a project first."
            : state.discovery.generation === 0
                ? "Scan to find the Hub or a Bridge."
                : usable_handles.length === 0
                    ? "No provisioned Hub or Bridge of this project is attached and free."
                    : "";

        const phase = by_id("live_phase");
        if (live === null) {
            this.#expire_live_values(state, null, 0);
            phase.textContent = "Not started";
            phase.className = "phase-badge tone-neutral";
            by_id("live_device_label").textContent = "";
            by_id("live_explanation").textContent = "Start a live view of a provisioned Hub or Bridge.";
            by_id("live_dictionary").textContent = state.project === null
                ? "—"
                : `${state.project.dictionary.name} · sha256 ${state.project.dictionary.sha256_hex} (the project's)`;
            by_id("live_event_dictionary").textContent = "—";
            by_id("live_rate").textContent = "—";
            by_id("live_backpressure").textContent = "—";
            by_id("live_groups").replaceChildren();
            return;
        }
        const now_ms = this.#controller.now_ms();
        const display = live_display(live, now_ms);
        this.#expire_live_values(state, values_expire_at_ms(live, now_ms), now_ms);
        phase.textContent = display.phase_label;
        phase.className = `phase-badge tone-${display.phase_tone}`;
        by_id("live_device_label").textContent = live.device_label;
        by_id("live_explanation").textContent = display.explanation;
        by_id("live_dictionary").textContent = display.dictionary_text;
        by_id("live_event_dictionary").textContent = display.event_dictionary_text;
        by_id("live_rate").textContent = display.rate_text;
        by_id("live_backpressure").textContent = display.backpressure_text;
        by_id("live_groups").replaceChildren(...display.groups.map((group) => element("section", `live-group${group.stale ? " is-stale" : ""}`,
            element("div", "live-group-head",
                element("strong", null, group.name),
                badge(group.freshness, group.stale ? "warn" : "good")),
            element("table", "live-table", ...group.signals.map((signal) => element("tr", signal.no_data ? "no-data" : null,
                element("th", null, signal.name),
                element("td", "live-value", signal.value_text),
                element("td", "live-unit", signal.no_data ? "" : signal.unit)))))));
    }

    #draw_recording(state: ConsoleState): void {
        const display = recording_display(state.recording, { project_open: state.project !== null, live: state.live });
        const phase = by_id("recording_phase");
        phase.textContent = display.state_label;
        phase.className = `phase-badge tone-${display.tone}`;
        by_id("recording_explanation").textContent = display.explanation;
        by_id("recording_duration").textContent = display.duration_text;
        by_id("recording_counts").textContent = display.counts_text;
        const file = by_id("recording_file");
        file.textContent = display.file_text;
        file.title = display.file_text;
        by_id<HTMLButtonElement>("recording_start_button").disabled = !display.can_start;
        by_id<HTMLButtonElement>("recording_stop_button").disabled = !display.can_stop;
        by_id<HTMLButtonElement>("recording_mark_button").disabled = !display.can_mark;
        by_id<HTMLInputElement>("recording_marker_label").disabled = !display.can_mark;
        by_id<HTMLButtonElement>("recordings_refresh_button").disabled = !display.can_refresh;
        by_id("recording_blocked").textContent = display.start_blocked ?? "";
        const list = by_id("recording_list");
        if (display.rows.length === 0) {
            list.replaceChildren(element("li", "recording-empty", state.project === null ? "Open a project to see its recordings." : "No recordings yet."));
            return;
        }
        list.replaceChildren(...display.rows.map((row) => {
            const item = element("li", `recording-row${row.recording_now ? " is-recording" : ""}`,
                element("div", "recording-row-text",
                    element("strong", null, row.title),
                    element("span", null, row.detail),
                    row.problem === null ? null : element("span", "tone-text-bad", row.problem),
                    row.exported_to === null ? null : element("span", "recording-exported", `CSV: ${row.exported_to}`)),
                button("Export CSV", "button quiet compact-button", () => {
                    void this.#controller.export_recording(row.recording_id);
                }, !row.can_export));
            return item;
        }));
    }

    #draw_hub(state: ConsoleState): void {
        const select = by_id<HTMLSelectElement>("hub_device");
        const handles = project_hub_handles(state.discovery.devices);
        const previous = select.value;
        select.replaceChildren(...handles.map((handle) => {
            const device = state.discovery.devices.find((candidate) => candidate.device_handle === handle);
            const option = element("option", null,
                `Hub · ${device?.usb.port_path ?? handle}${device?.busy === true ? " (in use: a live view or a command)" : ""}`);
            option.value = handle;
            return option;
        }));
        if (handles.includes(previous)) {
            select.value = previous;
        } else if (handles[0] !== undefined) {
            select.value = handles[0];
        }
        const chosen = handles.length === 0 ? null : select.value;
        select.disabled = handles.length < 2;

        const display = hub_display(state.hub, { project: state.project, device_handle: chosen, operation: state.operation });
        this.#hub_plan_id = display.plan?.plan_id ?? null;
        by_id("hub_blocked").textContent = display.blocked ?? display.mutation_blocked ?? "";
        by_id("hub_status_heading").textContent = display.heading;
        const facts = by_id("hub_facts");
        facts.replaceChildren(...display.facts.flatMap((fact) => {
            const value = element("dd", fact.tone === "neutral" ? null : `tone-text-${fact.tone}`, fact.detail);
            value.title = fact.detail;
            return [element("dt", null, fact.term), value];
        }));

        const may_send = display.blocked === null;
        const may_mutate = display.mutation_blocked === null;
        by_id<HTMLButtonElement>("hub_status_button").disabled = !may_send;
        const on = by_id<HTMLButtonElement>("hub_stream_on");
        const off = by_id<HTMLButtonElement>("hub_stream_off");
        on.disabled = !display.streaming.can_start;
        off.disabled = !display.streaming.can_stop;
        on.setAttribute("aria-pressed", display.streaming.on === true ? "true" : "false");
        off.setAttribute("aria-pressed", display.streaming.on === false ? "true" : "false");

        const plan = display.plan;
        by_id("hub_plan_note").textContent = plan === null
            ? "Read the status first: it names the plan. An MVP Hub holds one plan, its dictionary's topic."
            : `Plan ${String(plan.plan_id)}, ${plan.name}: the one plan an MVP Hub holds, its dictionary's topic. Selecting it changes nothing.`;
        by_id<HTMLButtonElement>("hub_plan_select").disabled = !may_mutate || plan === null;

        by_id("hub_log_note").textContent = display.log_note;
        by_id<HTMLButtonElement>("hub_log_start").disabled = !may_mutate || plan === null;
        by_id<HTMLButtonElement>("hub_log_stop").disabled = !may_mutate;
        by_id<HTMLButtonElement>("hub_marker_add").disabled = !may_mutate;
        by_id<HTMLButtonElement>("hub_log_status").disabled = !may_mutate;

        const kinds: HubCommandKind[] = [
            "get_status", "set_streaming", "select_telemetry_plan", "start_log", "stop_log", "add_log_marker", "get_log_status"
        ];
        for (const kind of kinds) {
            const line = display.lines[kind];
            const node = by_id(`hub_line_${kind}`);
            if (line === undefined) {
                node.replaceChildren();
                continue;
            }
            node.replaceChildren(
                element("div", "command-line-head", badge(line.phase_label, line.tone), element("span", null, line.asked)),
                element("div", "command-line-text", line.text));
        }
    }

    #draw_display(state: ConsoleState): void {
        const display = install_display(state.display, { project: state.project, devices: state.discovery.devices });
        by_id("install_gauges").replaceChildren(...display.gauges.map((gauge) => {
            const choice = element("button", "install-gauge", element("strong", null, gauge.name), element("span", null, gauge.detail));
            choice.type = "button";
            choice.setAttribute("role", "radio");
            choice.setAttribute("aria-checked", gauge.provisioned && gauge.device_id_hex === display.selected ? "true" : "false");
            choice.dataset.deviceId = gauge.device_id_hex;
            choice.disabled = !gauge.provisioned || !display.can_close;
            return choice;
        }));
        by_id("install_gauge_note").textContent = display.gauge_note;

        const chosen = display.selected !== null;
        by_id("install_now_section").hidden = !chosen;
        by_id("install_send_section").hidden = !chosen;
        const current = display.current;
        const current_badge = by_id("install_current_badge");
        current_badge.textContent = current?.label ?? (display.reading ? "Reading the Gauge…" : "Not read");
        current_badge.className = `phase-badge tone-${current?.tone ?? "neutral"}`;
        by_id("install_current_text").textContent = current?.text ?? "";
        const dictionary = by_id("install_dictionary");
        dictionary.textContent = display.dictionary?.text ?? "";
        dictionary.className = `install-note${display.dictionary === null ? "" : ` tone-text-${display.dictionary.tone}`}`;
        by_id("install_status_facts").replaceChildren(...display.status_facts.flatMap((fact) => {
            const value = element("dd", fact.tone === "neutral" ? null : `tone-text-${fact.tone}`, fact.detail);
            value.title = fact.detail;
            return [element("dt", null, fact.term), value];
        }));

        const summary = by_id("install_plan_summary");
        summary.textContent = display.plan_summary;
        summary.className = `install-note${display.plan_tone === "neutral" ? "" : ` tone-text-${display.plan_tone}`}`;
        const brightness = by_id("install_brightness");
        brightness.hidden = display.brightness === "";
        brightness.textContent = display.brightness;
        by_id("install_plan_issues").replaceChildren(...display.plan_issues.map((issue) => element("li", `tone-text-${issue.tone}`, issue.text)));

        const error = by_id("install_error");
        error.hidden = display.error === null;
        error.textContent = display.error === null ? "" : `${display.error.title}. ${display.error.advice} (${display.error.message})`;

        const progress = by_id("install_progress");
        progress.hidden = !display.progress.visible;
        by_id<HTMLProgressElement>("install_progress_bar").value = display.progress.percent;
        const progress_text = by_id("install_progress_text");
        progress_text.textContent = display.progress.text;
        progress_text.className = `install-note${display.progress.tone === "neutral" ? "" : ` tone-text-${display.progress.tone}`}`;
        by_id("install_log_details").hidden = display.log === "";
        by_id("install_log").textContent = display.log;

        const install = by_id<HTMLButtonElement>("install_button");
        install.textContent = display.install_label;
        install.disabled = !display.can_install;
        const cancel = by_id<HTMLButtonElement>("install_cancel_button");
        cancel.hidden = display.can_close;
        cancel.disabled = !display.can_cancel;
        by_id<HTMLButtonElement>("install_done_button").disabled = !display.can_close;
        by_id<HTMLButtonElement>("install_close_button").disabled = !display.can_close;
        const restore = by_id<HTMLButtonElement>("install_restore_button");
        restore.textContent = display.restore_label;
        restore.disabled = !display.can_restore_previous;
        by_id<HTMLButtonElement>("install_identify_button").disabled = !display.can_identify;
    }

    /**
     * Draws the notices the window shows. A card stays the same element while its notice shows,
     * and only cards that come or go are inserted or removed, so the pointer over a card or focus
     * in it is not lost when another notice arrives, and the hold it reports stays true.
     */
    #draw_notices(notices: readonly Notice[]): void {
        const stack = by_id("notice_stack");
        const shown = notices.slice(0, MAX_VISIBLE_NOTICES);
        const ids = new Set(shown.map((notice) => notice.id));
        for (const [id, card] of this.#notice_cards) {
            if (!ids.has(id)) {
                card.remove();
                this.#notice_cards.delete(id);
            }
        }
        shown.forEach((notice, index) => {
            const card = this.#notice_cards.get(notice.id) ?? this.#notice_card(notice);
            this.#notice_cards.set(notice.id, card);
            const at = stack.children.item(index);
            if (at !== card) {
                stack.insertBefore(card, at);
            }
        });
    }

    #notice_card(notice: Notice): HTMLElement {
        const card = element("div", `notice notice-${notice.tone}`, ...notice_body(notice));
        card.querySelector(".notice-head")?.append(button("Dismiss", "notice-dismiss", () => {
            this.#controller.dismiss_notice(notice.id);
        }));
        card.setAttribute("role", notice.tone === "error" ? "alert" : "status");
        const hold = (kind: NoticeHold, held: boolean) => (): void => {
            this.#controller.hold_notice(notice.id, kind, held);
        };
        card.addEventListener("mouseenter", hold("hover", true));
        card.addEventListener("mouseleave", hold("hover", false));
        card.addEventListener("focusin", hold("focus", true));
        card.addEventListener("focusout", (event) => {
            if (!(event.relatedTarget instanceof Node && card.contains(event.relatedTarget))) {
                this.#controller.hold_notice(notice.id, "focus", false);
            }
        });
        return card;
    }

    #draw_recent_notices(recent: readonly Notice[]): void {
        const list = by_id("recent_notices");
        by_id("recent_notices_empty").hidden = recent.length > 0;
        list.replaceChildren(...recent.map((notice) => element("li", `recent-notice notice-${notice.tone}`, ...notice_body(notice))));
    }
}
