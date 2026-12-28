import {
    BUILT_IN_GAUGE_STYLES,
    create_display_document,
    DEFAULT_GAUGE_STYLE_ID,
    default_widget_flags,
    identity_channel
} from "../display_studio/domain/defaults";
import { DISPLAY_UNIT_TEXT, identity_display_unit } from "../display_studio/domain/gauge_enums";
import { read_display_document } from "../display_studio/domain/migrate";
import {
    widget_label,
    type DisplayDocument,
    type DisplayView,
    type GaugeChannel,
    type GaugeInstance,
    type GaugeKind,
    type GaugeScale,
    type SignalCatalogEntry
} from "../display_studio/domain/model";
import {
    DISPLAY_PROFILES,
    type DisplayProfile,
    type DisplayProfileId,
    get_display_profile
} from "../display_studio/domain/profiles";
import {
    EditorSession,
    type EditorEditResult
} from "../display_studio/editor/editor_session";
import { InMemoryDisplayService } from "../display_studio/services/in_memory_display_service";
import { SIGNAL_CATALOG, SIGNAL_CATALOG_ID } from "../display_studio/signals/catalog";
import {
    apply_editor_edit_result,
    next_widget_identity,
    parse_valid_local_draft,
    replace_local_draft,
    suppress_click_after_drag,
    type DragCompletion
} from "./editor_workflow";
import type { ConsoleBridge } from "../ipc/console_ipc";
import { ConsoleController } from "./console_controller";
import { ConsoleView } from "./console_view";
import type { ConsoleMode } from "./console_view";

interface RendererSerialPort {
    path: string;
    open_path: string;
    usb_interface_number: number | null;
}

interface RendererUsbDevice {
    device_key: string;
    vendor_id: string | null;
    product_id: string | null;
    serial_number: string | null;
    manufacturer: string | null;
    has_stable_key: boolean;
    ports: RendererSerialPort[];
}

interface RendererSecretStoreStatus {
    backend: string;
    is_available: boolean;
    store_file_path: string;
    reference_count: number;
    error: string | null;
}

interface RendererBridge {
    list_usb_devices: () => Promise<RendererUsbDevice[]>;
    secret_store_status: () => Promise<RendererSecretStoreStatus>;
    host_versions: { platform: string; electron: string; chrome: string; node: string };
    api: ConsoleBridge["api"];
    on_event: ConsoleBridge["on_event"];
}

type PreviewScenario = "missing" | "normal" | "stale" | "warning";
type ThemeName = "dark" | "light";

interface PreviewReading {
    text: string;
    unit: string;
    ratio: number;
    is_on: boolean;
    state_label: string | null;
}

interface DragState {
    pointer_id: number;
    start_x: number;
    start_y: number;
    panel_width: number;
    panel_height: number;
    selected_ids: readonly string[];
    moved: boolean;
}

const DISPLAY_SERVICE = new InMemoryDisplayService({
    signals: SIGNAL_CATALOG,
    signal_dictionary_id: SIGNAL_CATALOG_ID
});
const LOCAL_DRAFT_PREFIX = "obduck.display-draft.";
const THEME_KEY = "obduck.theme";
const MAX_LABEL_LENGTH = 15;

const sessions = new Map<DisplayProfileId, EditorSession>();
const saved_revisions = new Map<string, number>();
let active_profile_id = Object.keys(DISPLAY_PROFILES)[0] as DisplayProfileId;
let active_session: EditorSession;
let preview_scenario: PreviewScenario = "normal";
let toast_timeout: ReturnType<typeof setTimeout> | undefined;
let validation_generation = 0;
let drag_state: DragState | null = null;
let suppress_next_widget_click = false;
let save_in_flight = false;
/** Display Studio's keyboard shortcuts apply only while its screen is shown. */
let studio_active = false;
/** The Console's controller, once the window is up: Display Studio's install pane is its. */
let console_controller: ConsoleController | null = null;

const required_element = <ElementType extends HTMLElement>(id: string): ElementType => {
    const element = document.getElementById(id);
    if (element === null) {
        throw new Error(`required renderer element '#${id}' is missing`);
    }
    return element as ElementType;
};

const get_bridge = (): RendererBridge => {
    const bridge = (window as unknown as { obduck_console?: RendererBridge }).obduck_console;
    if (bridge === undefined) {
        throw new Error("preload bridge is missing: obduck_console was not exposed");
    }
    return bridge;
};

const set_text = (element_id: string, text: string, class_name = ""): void => {
    const element = document.getElementById(element_id);
    if (element === null) {
        return;
    }
    element.textContent = text;
    element.className = class_name;
};

const signal_by_name = (name: string): SignalCatalogEntry | undefined =>
    SIGNAL_CATALOG.find((signal) => signal.name === name);

const default_signal_for_kind = (kind: GaugeKind): SignalCatalogEntry => {
    const required_type = kind === "lamp" ? "bool" : "f32";
    const signal = SIGNAL_CATALOG.find((candidate) => candidate.type === required_type);
    if (signal === undefined) {
        throw new Error(`signal catalog has no ${required_type} entry`);
    }
    return signal;
};

/** The kinds this editor places: format 1's four, each with one channel. The catalogue's other
 * kinds arrive with the gauge designer (GV8); a document holding one still loads and compiles. */
type PlacedKind = "dial" | "number" | "bar" | "lamp";

/** A widget's one channel, the only one the inspector edits. */
const first_channel = (widget: GaugeInstance): GaugeChannel | undefined => widget.channels[0];

const EMPTY_SCALE: GaugeScale = { minimum: 0, maximum: 1, decimals: 0, dirty_epsilon: 0 };

const make_widget = (
    id: string,
    kind: GaugeKind,
    label: string,
    signal_name: string,
    x: number,
    y: number,
    width: number,
    height: number
): GaugeInstance => {
    const signal = signal_by_name(signal_name) ?? default_signal_for_kind(kind);
    const scales: Record<string, GaugeScale> = {
        engine_rpm: { minimum: 0, maximum: 8000, decimals: 0, dirty_epsilon: 25 },
        vehicle_speed: { minimum: 0, maximum: 260, decimals: 0, dirty_epsilon: 1 },
        throttle_pct: { minimum: 0, maximum: 100, decimals: 0, dirty_epsilon: 1 },
        coolant_c: { minimum: 40, maximum: 130, decimals: 0, dirty_epsilon: 1 },
        intake_air_c: { minimum: -20, maximum: 80, decimals: 0, dirty_epsilon: 1 },
        map_kpa: { minimum: 20, maximum: 260, decimals: 0, dirty_epsilon: 1 },
        control_module_voltage_v: { minimum: 8, maximum: 16, decimals: 1, dirty_epsilon: 0.1 },
        mil_on: { minimum: 0, maximum: 1, decimals: 0, dirty_epsilon: 1 }
    };

    return {
        id,
        kind,
        style_id: DEFAULT_GAUGE_STYLE_ID,
        bounds: { x, y, width, height },
        variant: 0,
        flags: default_widget_flags(kind),
        param: 0,
        channels: [
            identity_channel(kind, label, signal, scales[signal.name] ?? { minimum: 0, maximum: 100, decimals: 0, dirty_epsilon: 1 })
        ],
        reference_run: []
    };
};

const sample_views = (profile: DisplayProfile): readonly DisplayView[] => {
    if (profile.orientation === "portrait") {
        return [
            {
                id: "view-1",
                name: "Road",
                widgets: [
                    make_widget("speed", "number", "SPEED", "vehicle_speed", 24, 28, 232, 96),
                    make_widget("rpm", "dial", "ENGINE RPM", "engine_rpm", 40, 140, 200, 200),
                    make_widget("throttle", "bar", "THROTTLE", "throttle_pct", 24, 362, 164, 70),
                    make_widget("mil", "lamp", "MIL", "mil_on", 204, 362, 52, 70)
                ]
            },
            {
                id: "view-2",
                name: "Temperatures",
                widgets: [
                    make_widget("coolant", "number", "COOLANT", "coolant_c", 24, 56, 232, 120),
                    make_widget("intake", "number", "INTAKE AIR", "intake_air_c", 24, 196, 232, 120),
                    make_widget("voltage", "bar", "VOLTAGE", "control_module_voltage_v", 24, 352, 232, 72)
                ]
            }
        ];
    }

    return [
        {
            id: "view-1",
            name: "Road",
            widgets: [
                make_widget("rpm", "dial", "ENGINE RPM", "engine_rpm", 56, 104, 210, 210),
                make_widget("speed", "number", "SPEED", "vehicle_speed", 274, 96, 132, 90),
                make_widget("throttle", "bar", "THROTTLE", "throttle_pct", 280, 205, 132, 76),
                make_widget("mil", "lamp", "MIL", "mil_on", 300, 310, 96, 76)
            ]
        },
        {
            id: "view-2",
            name: "Temperatures",
            widgets: [
                make_widget("coolant", "number", "COOLANT", "coolant_c", 70, 95, 145, 100),
                make_widget("intake", "number", "INTAKE AIR", "intake_air_c", 250, 95, 145, 100),
                make_widget("map", "dial", "MANIFOLD", "map_kpa", 84, 220, 170, 170),
                make_widget("voltage", "bar", "VOLTAGE", "control_module_voltage_v", 270, 230, 125, 90)
            ]
        }
    ];
};

const make_sample_document = (profile_id: DisplayProfileId): DisplayDocument => {
    const profile = get_display_profile(profile_id);
    if (profile === undefined) {
        throw new Error(`unknown display profile '${profile_id}'`);
    }
    const document_id = `road-track-${profile.orientation}-${profile.hardware_revision.toLowerCase()}`;
    const base = create_display_document({
        id: document_id,
        name: "Road / track",
        display_profile_id: profile_id
    });
    return { ...base, styles: BUILT_IN_GAUGE_STYLES.map((style) => ({ ...style, colors: { ...style.colors } })), views: sample_views(profile) };
};

const local_draft_key = (profile_id: DisplayProfileId): string => `${LOCAL_DRAFT_PREFIX}${profile_id}`;

const load_local_document = (profile_id: DisplayProfileId): DisplayDocument | null => {
    const serialized = window.localStorage.getItem(local_draft_key(profile_id));
    if (serialized === null) {
        return null;
    }
    try {
        return parse_valid_local_draft(serialized, profile_id, { signals: SIGNAL_CATALOG });
    } catch {
        return null;
    }
};

const session_for_profile = (profile_id: DisplayProfileId): EditorSession => {
    const existing = sessions.get(profile_id);
    if (existing !== undefined) {
        return existing;
    }
    const session = new EditorSession(load_local_document(profile_id) ?? make_sample_document(profile_id));
    sessions.set(profile_id, session);
    return session;
};

const active_state = () => active_session.state();

const active_view = (): DisplayView => {
    const state = active_state();
    const view = state.document.views.find((candidate) => candidate.id === state.selected_view_id);
    if (view === undefined) {
        throw new Error(`selected view '${state.selected_view_id}' is missing`);
    }
    return view;
};

const persist_local_draft = (): void => {
    const state = active_state();
    window.localStorage.setItem(local_draft_key(active_profile_id), JSON.stringify(state.document));
    const status = required_element<HTMLElement>("draft_status");
    status.textContent = "Autosaved locally";
};

const show_toast = (message: string): void => {
    const toast = required_element<HTMLElement>("toast");
    toast.textContent = message;
    toast.hidden = false;
    if (toast_timeout !== undefined) {
        clearTimeout(toast_timeout);
    }
    toast_timeout = setTimeout(() => {
        toast.hidden = true;
    }, 2600);
};

const apply_edit = (result: EditorEditResult, success_message?: string): boolean => {
    return apply_editor_edit_result(result, {
        persist: persist_local_draft,
        render: render_editor,
        notify: show_toast
    }, success_message);
};

const normal_signal_value = (signal_name: string): number | boolean => {
    const values: Readonly<Record<string, number | boolean>> = {
        engine_rpm: 3250,
        vehicle_speed: 72,
        throttle_pct: 38,
        coolant_c: 91,
        intake_air_c: 34,
        map_kpa: 118,
        control_module_voltage_v: 14.2,
        mil_on: false
    };
    return values[signal_name] ?? 0;
};

/** The unit text a channel shows: its display unit's, or nothing on a lamp. */
const unit_text = (channel: GaugeChannel | undefined): string =>
    channel?.unit === null || channel?.unit === undefined ? "" : DISPLAY_UNIT_TEXT[channel.unit];

const preview_reading = (widget: GaugeInstance): PreviewReading => {
    const channel = first_channel(widget);
    const scale = channel?.scale ?? EMPTY_SCALE;
    const span = scale.maximum - scale.minimum;
    // The preview shows the display unit's value: the dictionary value through the channel's
    // conversion, as the Gauge computes it.
    const raw = normal_signal_value(channel?.signal_name ?? "");
    let value = typeof raw === "boolean" ? raw : (channel?.gain ?? 1) * raw + (channel?.offset ?? 0);
    let state_label: string | null = null;

    if (preview_scenario === "warning") {
        value = widget.kind === "lamp"
            ? true
            : scale.minimum + span * 0.94;
        state_label = "Limit";
    } else if (preview_scenario === "stale") {
        state_label = "Stale";
    } else if (preview_scenario === "missing") {
        state_label = "No data";
    }

    if (preview_scenario === "missing") {
        return { text: "—", unit: unit_text(channel), ratio: 0, is_on: false, state_label };
    }
    const numeric_value = typeof value === "boolean" ? (value ? 1 : 0) : value;
    const ratio = span > 0 ? Math.max(0, Math.min(1, (numeric_value - scale.minimum) / span)) : 0;
    const text = typeof value === "boolean"
        ? (value ? "ON" : "OFF")
        : value.toFixed(Math.max(0, Math.min(3, scale.decimals)));
    return {
        text,
        unit: unit_text(channel),
        ratio,
        is_on: value === true,
        state_label
    };
};

const append_text_element = (
    parent: HTMLElement,
    tag_name: "span" | "strong",
    class_name: string,
    text: string
): HTMLElement => {
    const element = document.createElement(tag_name);
    element.className = class_name;
    element.textContent = text;
    parent.appendChild(element);
    return element;
};

const rgb_hex = (value: number): string => `#${value.toString(16).padStart(6, "0")}`;

const render_gauge_contents = (element: HTMLButtonElement, widget: GaugeInstance): void => {
    const reading = preview_reading(widget);
    append_text_element(element, "span", "widget-selection-label", widget_label(widget));

    // The catalogue's other kinds are drawn as a number until the gauge designer's preview
    // (GV8) draws them as the Gauge does.
    if (widget.kind === "number" || (widget.kind !== "dial" && widget.kind !== "bar" && widget.kind !== "lamp")) {
        element.classList.add("gauge-number");
        append_text_element(element, "strong", "gauge-value", reading.text);
        append_text_element(element, "span", "gauge-unit", reading.unit);
    } else if (widget.kind === "dial") {
        element.classList.add("gauge-dial");
        const face = document.createElement("span");
        face.className = "dial-face";
        face.style.setProperty("--needle-angle", `${String(-120 + reading.ratio * 240)}deg`);
        append_text_element(face, "strong", "dial-value", reading.text);
        element.appendChild(face);
        append_text_element(element, "span", "gauge-unit", reading.unit);
    } else if (widget.kind === "bar") {
        element.classList.add("gauge-bar");
        const readout = document.createElement("span");
        readout.className = "bar-readout";
        append_text_element(readout, "strong", "", reading.text);
        append_text_element(readout, "span", "gauge-unit", reading.unit);
        element.appendChild(readout);
        const track = document.createElement("span");
        track.className = "bar-track";
        const fill = document.createElement("span");
        fill.className = "bar-fill";
        fill.style.setProperty("--fill", `${String(reading.ratio * 100)}%`);
        track.appendChild(fill);
        element.appendChild(track);
    } else {
        element.classList.add("gauge-lamp");
        if (reading.is_on) {
            element.classList.add("is-on");
        }
        const light = document.createElement("span");
        light.className = "lamp-light";
        element.appendChild(light);
        append_text_element(element, "strong", "gauge-state-note", reading.text);
    }

    if (reading.state_label !== null) {
        append_text_element(element, "span", "state-badge", reading.state_label);
        element.classList.add(`is-${preview_scenario}`);
    }
};

const select_widget_from_event = (widget_id: string, event: MouseEvent): void => {
    const state = active_state();
    const selected = new Set(state.selected_widget_ids);
    if (event.shiftKey) {
        if (selected.has(widget_id)) {
            selected.delete(widget_id);
        } else {
            selected.add(widget_id);
        }
        active_session.select_widgets([...selected]);
    } else {
        active_session.select_widgets([widget_id]);
    }
    render_editor();
};

const clear_drag_preview = (): void => {
    document.querySelectorAll<HTMLElement>(".gauge-widget.drag-preview").forEach((element) => {
        element.classList.remove("drag-preview");
        element.style.transform = "";
    });
};

const begin_widget_drag = (widget_id: string, event: PointerEvent): void => {
    if (event.button !== 0 || drag_state !== null) {
        return;
    }
    if (event.shiftKey) {
        return;
    }
    const state = active_state();
    let selected_ids = state.selected_widget_ids;
    if (!selected_ids.includes(widget_id)) {
        active_session.select_widgets([widget_id]);
        selected_ids = [widget_id];
    }
    const panel = required_element<HTMLElement>("display_panel");
    const bounds = panel.getBoundingClientRect();
    drag_state = {
        pointer_id: event.pointerId,
        start_x: event.clientX,
        start_y: event.clientY,
        panel_width: bounds.width,
        panel_height: bounds.height,
        selected_ids,
        moved: false
    };
    panel.setPointerCapture(event.pointerId);
};

const move_widget_drag = (event: PointerEvent): void => {
    if (drag_state === null || drag_state.pointer_id !== event.pointerId) {
        return;
    }
    const delta_x = event.clientX - drag_state.start_x;
    const delta_y = event.clientY - drag_state.start_y;
    drag_state.moved ||= Math.abs(delta_x) + Math.abs(delta_y) > 3;
    drag_state.selected_ids.forEach((id) => {
        const element = document.querySelector<HTMLElement>(`[data-widget-id="${CSS.escape(id)}"]`);
        if (element !== null) {
            element.classList.add("drag-preview");
            element.style.transform = `translate(${String(delta_x)}px, ${String(delta_y)}px)`;
        }
    });
};

const finish_widget_drag = (event: PointerEvent, completion: DragCompletion): void => {
    if (drag_state === null || drag_state.pointer_id !== event.pointerId) {
        return;
    }
    if (completion === "cancel") {
        suppress_next_widget_click = false;
        drag_state = null;
        clear_drag_preview();
        return;
    }
    const profile = get_display_profile(active_profile_id)!;
    const panel_delta_x = (event.clientX - drag_state.start_x) * profile.width_px / drag_state.panel_width;
    const panel_delta_y = (event.clientY - drag_state.start_y) * profile.height_px / drag_state.panel_height;
    const moved = drag_state.moved;
    suppress_next_widget_click = suppress_click_after_drag(completion, moved);
    drag_state = null;
    clear_drag_preview();
    if (moved) {
        const snap = required_element<HTMLInputElement>("snap_toggle").checked;
        apply_edit(active_session.move_selection(panel_delta_x, panel_delta_y, snap));
    }
};

const render_canvas = (): void => {
    const state = active_state();
    const profile = get_display_profile(state.document.display_profile_id)!;
    const panel = required_element<HTMLElement>("display_panel");
    const layer = required_element<HTMLElement>("widget_layer");
    panel.className = `display-panel ${profile.clip_shape === "circle" ? "circle" : "portrait"}`;
    panel.style.setProperty("--panel-width", String(profile.width_px));
    panel.style.setProperty("--panel-height", String(profile.height_px));
    required_element<HTMLElement>("panel_dimensions").textContent =
        `${String(profile.width_px)} × ${String(profile.height_px)} px`;

    const selected = new Set(state.selected_widget_ids);
    const view = active_view();
    const elements = view.widgets.map((widget) => {
        const element = document.createElement("button");
        element.type = "button";
        element.className = "gauge-widget";
        element.dataset.widgetId = widget.id;
        element.style.left = `${String(widget.bounds.x / profile.width_px * 100)}%`;
        element.style.top = `${String(widget.bounds.y / profile.height_px * 100)}%`;
        element.style.width = `${String(widget.bounds.width / profile.width_px * 100)}%`;
        element.style.height = `${String(widget.bounds.height / profile.height_px * 100)}%`;
        element.setAttribute("aria-label", `${widget_label(widget)}, ${widget.kind} gauge`);
        element.setAttribute("aria-pressed", selected.has(widget.id) ? "true" : "false");
        if (selected.has(widget.id)) {
            element.classList.add("selected");
        }
        const style = state.document.styles.find((candidate) => candidate.id === widget.style_id);
        if (style !== undefined) {
            element.style.setProperty("--gauge-background", rgb_hex(style.colors.background_rgb));
            element.style.setProperty("--gauge-foreground", rgb_hex(style.colors.foreground_rgb));
            element.style.setProperty("--gauge-accent", rgb_hex(style.colors.accent_rgb));
            element.style.setProperty("--gauge-muted", rgb_hex(style.colors.muted_rgb));
            element.style.setProperty("--gauge-warning", rgb_hex(style.colors.warning_rgb));
        }
        render_gauge_contents(element, widget);
        element.addEventListener("click", (event) => {
            if (suppress_next_widget_click) {
                suppress_next_widget_click = false;
                return;
            }
            select_widget_from_event(widget.id, event);
        });
        element.addEventListener("pointerdown", (event) => begin_widget_drag(widget.id, event));
        return element;
    });
    layer.replaceChildren(...elements);
};

const render_views = (): void => {
    const state = active_state();
    const list = required_element<HTMLElement>("view_list");
    const tabs = state.document.views.map((view) => {
        const button = document.createElement("button");
        button.type = "button";
        button.className = "view-tab";
        button.setAttribute("role", "tab");
        button.setAttribute("aria-selected", view.id === state.selected_view_id ? "true" : "false");
        const name = document.createElement("span");
        name.textContent = view.name;
        const count = document.createElement("small");
        count.textContent = String(view.widgets.length);
        button.append(name, count);
        button.addEventListener("click", () => {
            apply_edit(active_session.select_view(view.id));
        });
        return button;
    });
    list.replaceChildren(...tabs);
};

const render_layers = (): void => {
    const state = active_state();
    const selected = new Set(state.selected_widget_ids);
    const list = required_element<HTMLElement>("layer_list");
    const widgets = [...active_view().widgets].reverse();
    if (widgets.length === 0) {
        const note = document.createElement("p");
        note.className = "empty-note";
        note.textContent = "Add a gauge to begin.";
        list.replaceChildren(note);
        return;
    }
    const layers = widgets.map((widget) => {
        const button = document.createElement("button");
        button.type = "button";
        button.className = "layer-button";
        button.setAttribute("aria-pressed", selected.has(widget.id) ? "true" : "false");
        const mark = document.createElement("span");
        mark.className = "layer-kind-mark";
        mark.textContent = widget.kind.slice(0, 1);
        const name = document.createElement("span");
        name.className = "layer-name";
        name.textContent = widget_label(widget);
        const kind = document.createElement("small");
        kind.textContent = widget.kind;
        button.append(mark, name, kind);
        button.addEventListener("click", (event) => select_widget_from_event(widget.id, event));
        return button;
    });
    list.replaceChildren(...layers);
};

const make_form_field = (
    label: string,
    input: HTMLInputElement | HTMLSelectElement,
    mono = false
): HTMLLabelElement => {
    const container = document.createElement("label");
    container.className = `form-field${mono ? " mono" : ""}`;
    const label_element = document.createElement("span");
    label_element.textContent = label;
    container.append(label_element, input);
    return container;
};

const make_text_input = (value: string, max_length?: number): HTMLInputElement => {
    const input = document.createElement("input");
    input.type = "text";
    input.value = value;
    if (max_length !== undefined) {
        input.maxLength = max_length;
    }
    return input;
};

const make_number_input = (value: number): HTMLInputElement => {
    const input = document.createElement("input");
    input.type = "number";
    input.step = "1";
    input.value = String(value);
    return input;
};

const update_selected_widget = (widget_id: string, update: Parameters<EditorSession["update_widget"]>[1]): void => {
    apply_edit(active_session.update_widget(widget_id, update));
};

const render_single_widget_inspector = (widget: GaugeInstance): void => {
    const content = required_element<HTMLElement>("inspector_content");
    const title = required_element<HTMLElement>("inspector_title");
    const kind = required_element<HTMLElement>("selection_kind");
    const channel = first_channel(widget);
    title.textContent = widget_label(widget);
    kind.textContent = widget.kind;
    kind.hidden = false;

    const identity_group = document.createElement("section");
    identity_group.className = "inspector-group";
    const identity_title = document.createElement("h3");
    identity_title.textContent = "Gauge";
    const label_input = make_text_input(widget_label(widget), MAX_LABEL_LENGTH);
    label_input.addEventListener("change", () => update_selected_widget(widget.id, { channel: { label: label_input.value } }));

    const signal_select = document.createElement("select");
    const expected_type = widget.kind === "lamp" ? "bool" : "f32";
    SIGNAL_CATALOG.filter((signal) => signal.type === expected_type).forEach((signal) => {
        const option = document.createElement("option");
        option.value = signal.name;
        option.textContent = `${signal.name} · ${signal.unit}`;
        option.selected = signal.name === channel?.signal_name;
        signal_select.appendChild(option);
    });
    signal_select.addEventListener("change", () => {
        // A new signal is shown in its own dictionary unit: the conversion is written for that
        // unit, and the unit step that changes it is the gauge designer's (GV8).
        const signal = signal_by_name(signal_select.value)!;
        update_selected_widget(widget.id, {
            channel: {
                signal_name: signal.name,
                source_unit: signal.unit,
                unit: widget.kind === "lamp" ? null : identity_display_unit(signal.unit),
                gain: 1,
                offset: 0
            }
        });
    });

    // Any style suits any kind in format 2: a style is a drawing rule and a palette.
    const style_select = document.createElement("select");
    active_state().document.styles.forEach((style) => {
        const option = document.createElement("option");
        option.value = style.id;
        option.textContent = style.name;
        option.selected = style.id === widget.style_id;
        style_select.appendChild(option);
    });
    style_select.addEventListener("change", () => update_selected_widget(widget.id, { style_id: style_select.value }));
    identity_group.append(
        identity_title,
        make_form_field("Label", label_input),
        make_form_field("Signal", signal_select, true),
        make_form_field("Style", style_select)
    );

    const geometry_group = document.createElement("section");
    geometry_group.className = "inspector-group";
    const geometry_title = document.createElement("h3");
    geometry_title.textContent = "Position & size";
    const bounds_grid = document.createElement("div");
    bounds_grid.className = "bounds-grid";
    (["x", "y", "width", "height"] as const).forEach((field) => {
        const input = make_number_input(widget.bounds[field]);
        input.addEventListener("change", () => {
            update_selected_widget(widget.id, { bounds: { [field]: Number(input.value) } });
        });
        const labels: Record<typeof field, string> = { x: "X", y: "Y", width: "Width", height: "Height" };
        bounds_grid.appendChild(make_form_field(labels[field], input, true));
    });
    geometry_group.append(geometry_title, bounds_grid);

    const scale_group = document.createElement("section");
    scale_group.className = "inspector-group";
    const scale_title = document.createElement("h3");
    scale_title.textContent = "Scale";
    const scale_grid = document.createElement("div");
    scale_grid.className = "bounds-grid";
    (["minimum", "maximum", "decimals", "dirty_epsilon"] as const).forEach((field) => {
        const input = make_number_input((channel?.scale ?? EMPTY_SCALE)[field]);
        input.step = field === "dirty_epsilon" ? "any" : "1";
        input.addEventListener("change", () => {
            update_selected_widget(widget.id, { channel: { scale: { [field]: Number(input.value) } } });
        });
        const labels: Record<typeof field, string> = {
            minimum: "Minimum",
            maximum: "Maximum",
            decimals: "Decimals",
            dirty_epsilon: "Dirty epsilon"
        };
        scale_grid.appendChild(make_form_field(labels[field], input, true));
    });
    scale_group.append(scale_title, scale_grid);

    const style = active_state().document.styles.find((candidate) => candidate.id === widget.style_id)!;
    const palette_group = document.createElement("section");
    palette_group.className = "inspector-group";
    const palette_title = document.createElement("h3");
    palette_title.textContent = "Shared style colors";
    const palette_grid = document.createElement("div");
    palette_grid.className = "palette-grid";
    const color_labels: Readonly<Record<keyof typeof style.colors, string>> = {
        background_rgb: "Background",
        foreground_rgb: "Text",
        accent_rgb: "Accent",
        muted_rgb: "Muted",
        warning_rgb: "Warning",
        track_rgb: "Track",
        accent2_rgb: "Second accent"
    };
    (Object.keys(color_labels) as Array<keyof typeof style.colors>).forEach((color_name) => {
        const input = document.createElement("input");
        input.type = "color";
        input.value = rgb_hex(style.colors[color_name]);
        input.addEventListener("change", () => {
            apply_edit(active_session.update_style(style.id, {
                colors: { [color_name]: Number.parseInt(input.value.slice(1), 16) }
            }));
        });
        palette_grid.appendChild(make_form_field(color_labels[color_name], input));
    });
    palette_group.append(palette_title, palette_grid);
    content.replaceChildren(identity_group, geometry_group, scale_group, palette_group);
};

const render_inspector = (): void => {
    const state = active_state();
    const selected = new Set(state.selected_widget_ids);
    const widgets = active_view().widgets.filter((widget) => selected.has(widget.id));
    const content = required_element<HTMLElement>("inspector_content");
    const title = required_element<HTMLElement>("inspector_title");
    const kind = required_element<HTMLElement>("selection_kind");

    if (widgets.length === 1) {
        render_single_widget_inspector(widgets[0]!);
        return;
    }

    kind.hidden = true;
    if (widgets.length > 1) {
        title.textContent = `${String(widgets.length)} gauges`;
        const note = document.createElement("p");
        note.className = "multi-selection-note";
        note.textContent = "Move, copy, delete, or change the layer position of this group. Relative spacing is preserved.";
        const bounds = document.createElement("dl");
        bounds.className = "project-facts";
        const left = Math.min(...widgets.map((widget) => widget.bounds.x));
        const top = Math.min(...widgets.map((widget) => widget.bounds.y));
        const right = Math.max(...widgets.map((widget) => widget.bounds.x + widget.bounds.width));
        const bottom = Math.max(...widgets.map((widget) => widget.bounds.y + widget.bounds.height));
        [["Origin", `${String(left)}, ${String(top)}`], ["Group", `${String(right - left)} × ${String(bottom - top)} px`]]
            .forEach(([term, detail]) => {
                const dt = document.createElement("dt");
                dt.textContent = term!;
                const dd = document.createElement("dd");
                dd.textContent = detail!;
                bounds.append(dt, dd);
            });
        const layout_group = document.createElement("section");
        layout_group.className = "inspector-group";
        const layout_title = document.createElement("h3");
        layout_title.textContent = "Arrange selection";
        const actions = document.createElement("div");
        actions.className = "layout-actions";
        const layouts = [
            ["Left", () => active_session.align_selection("left")],
            ["Center X", () => active_session.align_selection("horizontal_center")],
            ["Right", () => active_session.align_selection("right")],
            ["Top", () => active_session.align_selection("top")],
            ["Center Y", () => active_session.align_selection("vertical_center")],
            ["Bottom", () => active_session.align_selection("bottom")],
            ["Space X", () => active_session.distribute_selection("horizontal")],
            ["Space Y", () => active_session.distribute_selection("vertical")]
        ] as const;
        layouts.forEach(([label, action]) => {
            const button = document.createElement("button");
            button.type = "button";
            button.className = "button quiet compact-button";
            button.textContent = label;
            button.addEventListener("click", () => apply_edit(action()));
            actions.appendChild(button);
        });
        layout_group.append(layout_title, actions);
        content.replaceChildren(note, bounds, layout_group);
        return;
    }

    title.textContent = "Nothing selected";
    const note = document.createElement("p");
    note.className = "inspector-empty";
    note.textContent = "Select a gauge on the display or in the layer stack. Its signal, style, geometry, and scale will appear here.";
    const profile = get_display_profile(state.document.display_profile_id)!;
    const facts = document.createElement("dl");
    facts.className = "project-facts";
    [
        ["Canvas", `${String(profile.width_px)} × ${String(profile.height_px)}`],
        ["Controller", profile.panel_controller.toUpperCase()],
        ["Views", String(state.document.views.length)],
        ["Dictionary", SIGNAL_CATALOG_ID.slice(0, 8)]
    ].forEach(([term, detail]) => {
        const dt = document.createElement("dt");
        dt.textContent = term!;
        const dd = document.createElement("dd");
        dd.textContent = detail!;
        facts.append(dt, dd);
    });
    content.replaceChildren(note, facts);
};

const render_validation = async (): Promise<void> => {
    const generation = ++validation_generation;
    const result = await DISPLAY_SERVICE.validate_document(active_state().document);
    if (!result.ok || generation !== validation_generation) {
        return;
    }
    const banner = required_element<HTMLElement>("validation_banner");
    const text = required_element<HTMLElement>("validation_text");
    const symbol = banner.querySelector<HTMLElement>(".status-symbol")!;
    const errors = result.value.issues.filter((issue) => issue.severity === "error");
    const warnings = result.value.issues.filter((issue) => issue.severity === "warning");
    banner.classList.toggle("has-errors", errors.length > 0);
    symbol.textContent = errors.length > 0 ? "!" : "✓";
    if (errors.length > 0) {
        text.textContent = `${String(errors.length)} issue${errors.length === 1 ? "" : "s"}: ${errors[0]!.message}`;
    } else if (warnings.length > 0) {
        text.textContent = `Layout valid · ${String(warnings.length)} dictionary warning${warnings.length === 1 ? "" : "s"}`;
    } else {
        text.textContent = "Layout valid · compile it for a Gauge in the install pane";
    }
};

const render_controls = (): void => {
    const state = active_state();
    const selection_exists = state.selected_widget_ids.length > 0;
    required_element<HTMLButtonElement>("undo_button").disabled = !state.can_undo;
    required_element<HTMLButtonElement>("redo_button").disabled = !state.can_redo;
    required_element<HTMLButtonElement>("copy_button").disabled = !selection_exists;
    required_element<HTMLButtonElement>("delete_button").disabled = !selection_exists;
    required_element<HTMLButtonElement>("bring_front_button").disabled = !selection_exists;
    required_element<HTMLButtonElement>("send_back_button").disabled = !selection_exists;
    required_element<HTMLButtonElement>("paste_button").disabled = state.clipboard_widget_count === 0;
    required_element<HTMLButtonElement>("save_button").disabled = save_in_flight;
    const view = active_view();
    const profile = get_display_profile(active_profile_id)!;
    required_element<HTMLElement>("widget_count").textContent =
        `${String(view.widgets.length)} / ${String(profile.max_widgets_per_view)}`;
    required_element<HTMLInputElement>("project_name").value = state.document.name;
};

const render_editor = (): void => {
    // An edit makes a layout compiled for a Gauge from the earlier document stale.
    console_controller?.note_display_document(active_state().document);
    render_controls();
    render_views();
    render_layers();
    render_canvas();
    render_inspector();
    void render_validation();
};

const default_widget_bounds = (kind: GaugeKind, profile: DisplayProfile, offset: number): GaugeInstance["bounds"] => {
    const base = profile.orientation === "portrait"
        ? (kind === "dial" ? { width: 160, height: 160 } : { width: 176, height: 76 })
        : (kind === "dial" ? { width: 176, height: 176 } : { width: 156, height: 86 });
    return {
        x: Math.min(24 + offset, profile.width_px - base.width - 16),
        y: Math.min(40 + offset, profile.height_px - base.height - 16),
        ...base
    };
};

const add_gauge = (kind: PlacedKind): void => {
    const profile = get_display_profile(active_profile_id)!;
    const signal = default_signal_for_kind(kind);
    const identity = next_widget_identity(active_state().document, kind);
    const labels: Record<PlacedKind, string> = {
        dial: "NEW DIAL",
        number: "NEW VALUE",
        bar: "NEW BAR",
        lamp: "NEW LAMP"
    };
    const widget = make_widget(
        identity.id,
        kind,
        labels[kind],
        signal.name,
        0,
        0,
        10,
        10
    );
    widget.bounds = default_widget_bounds(kind, profile, (identity.number % 5) * 12);
    apply_edit(active_session.add_widget(widget), `${labels[kind]} added`);
};

const save_draft = async (): Promise<void> => {
    if (save_in_flight) {
        return;
    }
    save_in_flight = true;
    required_element<HTMLButtonElement>("save_button").disabled = true;
    const document_state = active_state().document;
    const expected_revision = saved_revisions.get(document_state.id);
    try {
        const result = await DISPLAY_SERVICE.save_document({
            document: document_state,
            ...(expected_revision === undefined ? {} : { expected_revision })
        });
        if (!result.ok) {
            show_toast(`Save failed: ${result.error.kind.replaceAll("_", " ")}`);
            return;
        }
        saved_revisions.set(document_state.id, result.value.revision);
        required_element<HTMLElement>("draft_status").textContent =
            `Saved revision ${String(result.value.revision)} · mock service`;
        show_toast("Draft saved in this Console session");
    } finally {
        save_in_flight = false;
        required_element<HTMLButtonElement>("save_button").disabled = false;
    }
};

const export_document = (): void => {
    const document_state = active_state().document;
    const blob = new Blob([`${JSON.stringify(document_state, null, 2)}\n`], { type: "application/json" });
    const url = URL.createObjectURL(blob);
    const anchor = document.createElement("a");
    anchor.href = url;
    anchor.download = `${document_state.id}.json`;
    anchor.click();
    URL.revokeObjectURL(url);
    show_toast("Editable project exported");
};

const import_document = async (file: File): Promise<void> => {
    try {
        // A project saved as v1 is migrated as it loads (D-100).
        const candidate = read_display_document(JSON.parse(await file.text()) as unknown, SIGNAL_CATALOG);
        const validation = await DISPLAY_SERVICE.validate_document(candidate);
        if (!validation.ok) {
            show_toast("Project validation did not complete");
            return;
        }
        const profile = get_display_profile(candidate.display_profile_id);
        if (profile === undefined || !validation.value.valid) {
            const first_error = validation.value.issues.find((issue) => issue.severity === "error");
            show_toast(first_error?.message ?? "This project uses an unknown display profile");
            return;
        }
        const replaced = replace_local_draft(
            {
                get_item: (key) => window.localStorage.getItem(key),
                set_item: (key, value) => window.localStorage.setItem(key, value)
            },
            local_draft_key(profile.id),
            candidate,
            () => window.confirm(
                "Replace the autosaved draft for this display profile? This cannot be undone."
            )
        );
        if (!replaced) {
            show_toast("Import cancelled · existing draft kept");
            return;
        }
        active_profile_id = profile.id;
        active_session = new EditorSession(candidate);
        sessions.set(profile.id, active_session);
        required_element<HTMLSelectElement>("display_profile").value = profile.id;
        required_element<HTMLElement>("draft_status").textContent = "Imported · autosaved locally";
        render_editor();
        show_toast("Editable project imported");
    } catch (error: unknown) {
        show_toast(`Import failed: ${error instanceof Error ? error.message : String(error)}`);
    }
};

const describe_port = (port: RendererSerialPort): string => {
    const interface_text = port.usb_interface_number === null ? "unknown" : String(port.usb_interface_number);
    return `${port.path}\t${port.open_path}\t${interface_text}`;
};

const render_device = (device: RendererUsbDevice): HTMLElement => {
    const container = document.createElement("div");
    container.className = "device";
    append_text_element(container, "strong", "device-title", device.manufacturer ?? "Unnamed device");
    const identity = document.createElement("div");
    const vendor = device.vendor_id ?? "----";
    const product = device.product_id ?? "----";
    identity.textContent = `${vendor}:${product}  serial ${device.serial_number ?? "(none)"}`;
    container.appendChild(identity);
    if (!device.has_stable_key) {
        append_text_element(container, "span", "warning", "No USB serial number — identity changes after a replug.");
    }
    const table = document.createElement("table");
    const header = document.createElement("tr");
    ["Reported path", "Path to open", "USB interface"].forEach((label) => {
        const cell = document.createElement("th");
        cell.textContent = label;
        header.appendChild(cell);
    });
    table.appendChild(header);
    device.ports.forEach((port) => {
        const row = document.createElement("tr");
        describe_port(port).split("\t").forEach((field) => {
            const cell = document.createElement("td");
            cell.textContent = field;
            row.appendChild(cell);
        });
        table.appendChild(row);
    });
    container.appendChild(table);
    return container;
};

const render_secret_store_status = (status: RendererSecretStoreStatus): void => {
    if (status.error !== null) {
        set_text("secret_store_status", `${status.backend}: ${status.error}`, "failure");
        return;
    }
    const availability = status.is_available ? "available" : "NOT OS-protected";
    set_text(
        "secret_store_status",
        `${status.backend} — ${availability}; ${String(status.reference_count)} stored reference(s) at ${status.store_file_path}`,
        status.is_available ? "" : "failure"
    );
};

const refresh_host_status = async (): Promise<void> => {
    const bridge = get_bridge();
    const versions = bridge.host_versions;
    set_text(
        "host_versions",
        `${versions.platform} — Electron ${versions.electron}, Chromium ${versions.chrome}, Node ${versions.node}`
    );
    try {
        render_secret_store_status(await bridge.secret_store_status());
    } catch (error: unknown) {
        set_text("secret_store_status", String(error), "failure");
    }

    const list = required_element<HTMLElement>("device_list");
    try {
        const devices = await bridge.list_usb_devices();
        set_text("device_summary", `${String(devices.length)} device(s) reported by the OS.`);
        required_element<HTMLElement>("connection_label").textContent =
            devices.length === 0 ? "No display connected" : `${String(devices.length)} serial device${devices.length === 1 ? "" : "s"}`;
        required_element<HTMLElement>("system_toggle").querySelector(".connection-dot")?.classList.toggle("connected", devices.length > 0);
        list.replaceChildren(...devices.map(render_device));
    } catch (error: unknown) {
        set_text("device_summary", String(error), "failure");
        required_element<HTMLElement>("connection_label").textContent = "Device check failed";
    }
};

const apply_theme = (theme: ThemeName): void => {
    document.documentElement.dataset.theme = theme;
    window.localStorage.setItem(THEME_KEY, theme);
    required_element<HTMLButtonElement>("theme_toggle").setAttribute(
        "aria-label",
        theme === "light" ? "Switch to dark theme" : "Switch to light theme"
    );
};

const initialize_profile_select = (): void => {
    const select = required_element<HTMLSelectElement>("display_profile");
    Object.values(DISPLAY_PROFILES).forEach((profile) => {
        const option = document.createElement("option");
        option.value = profile.id;
        option.textContent = `${profile.width_px}×${profile.height_px} · ${profile.hardware_revision}`;
        select.appendChild(option);
    });
    select.value = active_profile_id;
    select.addEventListener("change", () => {
        active_profile_id = select.value as DisplayProfileId;
        active_session = session_for_profile(active_profile_id);
        render_editor();
        show_toast("Target canvas changed");
    });
};

const is_form_control = (target: EventTarget | null): boolean =>
    target instanceof HTMLInputElement || target instanceof HTMLSelectElement || target instanceof HTMLTextAreaElement;

const handle_keyboard_shortcuts = (event: KeyboardEvent): void => {
    if (!studio_active || is_form_control(event.target)) {
        return;
    }
    const modifier = event.metaKey || event.ctrlKey;
    if (modifier && event.key.toLowerCase() === "z") {
        event.preventDefault();
        apply_edit(event.shiftKey ? active_session.redo() : active_session.undo());
        return;
    }
    if (modifier && event.key.toLowerCase() === "c") {
        event.preventDefault();
        active_session.copy_selection();
        render_editor();
        show_toast("Gauge selection copied");
        return;
    }
    if (modifier && event.key.toLowerCase() === "v") {
        event.preventDefault();
        apply_edit(active_session.paste(), "Gauge selection pasted");
        return;
    }
    if (event.key === "Backspace" || event.key === "Delete") {
        event.preventDefault();
        apply_edit(active_session.delete_selection(), "Gauge removed · undo is available");
        return;
    }
    const directions: Readonly<Record<string, readonly [number, number]>> = {
        ArrowLeft: [-1, 0],
        ArrowRight: [1, 0],
        ArrowUp: [0, -1],
        ArrowDown: [0, 1]
    };
    const direction = directions[event.key];
    if (direction !== undefined) {
        event.preventDefault();
        const distance = event.shiftKey ? 8 : 1;
        apply_edit(active_session.move_selection(direction[0] * distance, direction[1] * distance, false));
    }
};

const bind_static_controls = (): void => {
    document.querySelectorAll<HTMLButtonElement>("[data-gauge-kind]").forEach((button) => {
        button.addEventListener("click", () => add_gauge(button.dataset.gaugeKind as PlacedKind));
    });
    required_element<HTMLSelectElement>("preview_scenario").addEventListener("change", (event) => {
        preview_scenario = (event.currentTarget as HTMLSelectElement).value as PreviewScenario;
        render_canvas();
    });
    required_element<HTMLButtonElement>("undo_button").addEventListener("click", () => apply_edit(active_session.undo()));
    required_element<HTMLButtonElement>("redo_button").addEventListener("click", () => apply_edit(active_session.redo()));
    required_element<HTMLButtonElement>("copy_button").addEventListener("click", () => {
        active_session.copy_selection();
        render_editor();
        show_toast("Gauge selection copied");
    });
    required_element<HTMLButtonElement>("paste_button").addEventListener("click", () => {
        apply_edit(active_session.paste(), "Gauge selection pasted");
    });
    required_element<HTMLButtonElement>("delete_button").addEventListener("click", () => {
        apply_edit(active_session.delete_selection(), "Gauge removed · undo is available");
    });
    required_element<HTMLButtonElement>("bring_front_button").addEventListener("click", () => {
        apply_edit(active_session.reorder_selection("front"));
    });
    required_element<HTMLButtonElement>("send_back_button").addEventListener("click", () => {
        apply_edit(active_session.reorder_selection("back"));
    });
    required_element<HTMLInputElement>("project_name").addEventListener("change", (event) => {
        const name = (event.currentTarget as HTMLInputElement).value.trim();
        if (name.length === 0) {
            render_controls();
            show_toast("Configuration name cannot be empty");
            return;
        }
        apply_edit(active_session.rename_document(name));
    });
    required_element<HTMLButtonElement>("save_button").addEventListener("click", () => void save_draft());
    required_element<HTMLButtonElement>("export_button").addEventListener("click", export_document);
    required_element<HTMLButtonElement>("import_button").addEventListener("click", () => {
        required_element<HTMLInputElement>("import_file").click();
    });
    required_element<HTMLInputElement>("import_file").addEventListener("change", (event) => {
        const input = event.currentTarget as HTMLInputElement;
        const file = input.files?.[0];
        if (file !== undefined) {
            void import_document(file);
        }
        input.value = "";
    });
    required_element<HTMLButtonElement>("theme_toggle").addEventListener("click", () => {
        apply_theme(document.documentElement.dataset.theme === "dark" ? "light" : "dark");
    });
    required_element<HTMLButtonElement>("system_toggle").addEventListener("click", (event) => {
        const button = event.currentTarget as HTMLButtonElement;
        const drawer = required_element<HTMLElement>("system_drawer");
        drawer.hidden = !drawer.hidden;
        button.setAttribute("aria-expanded", drawer.hidden ? "false" : "true");
    });
    const panel = required_element<HTMLElement>("display_panel");
    panel.addEventListener("pointermove", move_widget_drag);
    panel.addEventListener("pointerup", (event) => finish_widget_drag(event, "pointer_up"));
    panel.addEventListener("pointercancel", (event) => finish_widget_drag(event, "cancel"));
    document.addEventListener("keydown", handle_keyboard_shortcuts);
};

const initialize = (): void => {
    const stored_theme = window.localStorage.getItem(THEME_KEY);
    const preferred_theme: ThemeName = window.matchMedia("(prefers-color-scheme: dark)").matches ? "dark" : "light";
    apply_theme(stored_theme === "dark" || stored_theme === "light" ? stored_theme : preferred_theme);
    active_session = session_for_profile(active_profile_id);
    initialize_profile_select();
    bind_static_controls();
    render_editor();
    void refresh_host_status();

    const bridge = get_bridge();
    const controller = new ConsoleController({
        client: { api: bridge.api, on_event: bridge.on_event },
        confirm: (question) => window.confirm(question)
    });
    const view = new ConsoleView(controller, (mode: ConsoleMode) => {
        studio_active = mode === "studio";
        if (studio_active) {
            render_editor();
        }
    }, () => active_state().document);
    console_controller = controller;
    view.mount();
    view.set_mode("fleet");
    void controller.initialize();
};

initialize();
