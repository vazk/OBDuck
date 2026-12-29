import { create_display_document } from "../display_studio/domain/defaults";
import { read_display_document } from "../display_studio/domain/migrate";
import {
    widget_label,
    type DisplayDocument,
    type DisplayView,
    type GaugeInstance
} from "../display_studio/domain/model";
import {
    DISPLAY_PROFILES,
    type DisplayProfileId,
    get_display_profile
} from "../display_studio/domain/profiles";
import {
    empty_layout,
    example_document,
    layout_fingerprint,
    replacing_loses_work,
    type ExampleScreen
} from "../display_studio/designer/examples";
import { create_gauge, default_palette_of, style_record_for } from "../display_studio/designer/flow";
import type { GaugeStyleId } from "../display_studio/domain/gauge_enums";
import { designer_guard } from "../display_studio/designer/guard";
import {
    EditorSession,
    type EditorEditResult
} from "../display_studio/editor/editor_session";
import { InMemoryDisplayService } from "../display_studio/services/in_memory_display_service";
import { SIGNAL_CATALOG, SIGNAL_CATALOG_ID } from "../display_studio/signals/catalog";
import {
    apply_editor_edit_result,
    parse_valid_local_draft,
    replace_local_draft,
    suppress_click_after_drag,
    type DragCompletion
} from "./editor_workflow";
import type { ConsoleBridge } from "../ipc/console_ipc";
import { ConsoleController } from "./console_controller";
import { ConsoleView } from "./console_view";
import type { ConsoleMode } from "./console_view";
import { DESIGNER_CONTEXT, EXAMPLE_SCREENS } from "./designer_data";
import { layout_record_id, unify_look, unify_notice } from "../display_studio/designer/restyle";
import {
    adjacent_screen,
    fit_strip,
    type ScreenEntry,
    type StripFit
} from "../display_studio/designer/screen_strip";
import { toolbar_icon } from "./device_icons";
import { COMPONENT_DRAG_TYPE, GaugeDesigner } from "./gauge_designer";
import { draw_widget, face_color } from "./preview_draw";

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

type ThemeName = "dark" | "light";

/** The panel the preview is drawn at, to scale: the 1.43 inch board, or the 1.75 inch one. Both
 * are round and 466 × 466, so one layout serves both; this only sizes the preview. */
type PreviewSize = "1.43" | "1.75";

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
const PREVIEW_SIZE_KEY = "obduck.preview-size";
/** The designer's snap (design_rules.json `snap_px`). */
const SNAP_PX = DESIGNER_CONTEXT.catalogue.rules.layout.snap_px;

const sessions = new Map<DisplayProfileId, EditorSession>();
/** Each profile's layout as it was last saved, exported, imported, loaded or started this session;
 * null for an autosaved draft from before. Replacing a layout that differs from it asks first. */
const baselines = new Map<DisplayProfileId, string | null>();
/** The style the examples load in. */
let example_style: GaugeStyleId = "rounded_ring";
const saved_revisions = new Map<string, number>();
let active_profile_id = Object.keys(DISPLAY_PROFILES)[0] as DisplayProfileId;
let active_session: EditorSession;
let toast_timeout: ReturnType<typeof setTimeout> | undefined;
let drag_state: DragState | null = null;
let suppress_next_widget_click = false;
let save_in_flight = false;
/** Whether a drag snaps to the designer's grid. */
let snap_on = true;
let preview_size: PreviewSize = "1.43";
/** What fitted when the screen strip was last drawn: a resize draws it again only when that changes. */
let screens_drawn = "";
/** Display Studio's keyboard shortcuts apply only while its screen is shown. */
let studio_active = false;
/** The Console's controller, once the window is up: Display Studio's Install dialog is its. */
let console_controller: ConsoleController | null = null;
let console_view: ConsoleView | null = null;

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

const new_session = (document: DisplayDocument): EditorSession =>
    new EditorSession(document, { guard: designer_guard(DESIGNER_CONTEXT), grid_size_px: SNAP_PX });

/**
 * The layout a new draft starts from: two predefined gauges of `rounded_ring` in its dark default,
 * on signals the dictionary carries. "Road" is the rim ring (rpm on the rim, speed in the centre);
 * "Temperatures" the quad split (coolant, intake air, voltage, speed).
 */
const make_sample_document = (profile_id: DisplayProfileId): DisplayDocument => {
    const profile = get_display_profile(profile_id);
    if (profile === undefined) {
        throw new Error(`unknown display profile '${profile_id}'`);
    }
    const base = create_display_document({
        id: `road-track-${profile.hardware_revision.toLowerCase()}`,
        name: "Road / track",
        display_profile_id: profile_id
    });
    const style = style_record_for(DESIGNER_CONTEXT.styles, "rounded_ring", default_palette_of(DESIGNER_CONTEXT.styles, "rounded_ring"), "rounded_ring-activity_rings-1");
    const panel = { width_px: profile.width_px, height_px: profile.height_px };
    const document = { ...base, styles: [style], views: [] as DisplayView[] };
    const gauge = (type_id: string, within: DisplayDocument): GaugeInstance[] =>
        create_gauge(DESIGNER_CONTEXT, within, DESIGNER_CONTEXT.catalogue.types.find((type) => type.type_id === type_id)!, style, panel);
    const road = gauge("rim_ring_centre", document);
    const temperatures = gauge("quad_split", { ...document, views: [{ id: "view-1", name: "Road", widgets: road }] });
    return {
        ...document,
        views: [
            { id: "view-1", name: "Road", widgets: road },
            { id: "view-2", name: "Temperatures", widgets: temperatures }
        ]
    };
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

/** `document` with one style and one palette (D-103), and the notice naming what that changed, or
 * null when it already had one. */
const one_look = (document: DisplayDocument): { document: DisplayDocument; notice: string | null } => {
    const unified = unify_look(document);
    return { document: unified.document, notice: unify_notice(unified) };
};

const session_for_profile = (profile_id: DisplayProfileId): EditorSession => {
    const existing = sessions.get(profile_id);
    if (existing !== undefined) {
        return existing;
    }
    const draft = load_local_document(profile_id);
    const { document, notice } = one_look(draft ?? make_sample_document(profile_id));
    if (notice !== null) {
        show_toast(notice, NOTICE_MS);
    }
    const session = new_session(document);
    sessions.set(profile_id, session);
    // A sample the Console just made is no one's work; an autosaved draft may be.
    baselines.set(profile_id, draft === null ? layout_fingerprint(document) : null);
    return session;
};

const mark_baseline = (): void => {
    baselines.set(active_profile_id, layout_fingerprint(active_state().document));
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

/** How long a toast shows; a notice of what opening a layout changed shows longer. */
const TOAST_MS = 3600;
const NOTICE_MS = 9000;

const show_toast = (message: string, shown_ms = TOAST_MS): void => {
    const toast = required_element<HTMLElement>("toast");
    toast.textContent = message;
    toast.hidden = false;
    if (toast_timeout !== undefined) {
        clearTimeout(toast_timeout);
    }
    toast_timeout = setTimeout(() => {
        toast.hidden = true;
    }, shown_ms);
};

const apply_edit = (result: EditorEditResult, success_message?: string): boolean => {
    return apply_editor_edit_result(result, {
        persist: persist_local_draft,
        render: render_editor,
        notify: show_toast
    }, success_message);
};

const designer = new GaugeDesigner({
    session: () => active_session,
    apply: apply_edit,
    notify: show_toast,
    render: () => render_editor(),
    panel: () => {
        const profile = get_display_profile(active_profile_id)!;
        return { width_px: profile.width_px, height_px: profile.height_px };
    },
    confirm: (question) => window.confirm(question),
    api: () => (window as unknown as { obduck_console?: RendererBridge }).obduck_console?.api ?? null
});

const select_widget_from_event = (widget_id: string, event: MouseEvent): void => {
    const state = active_state();
    const view = active_view();
    const clicked = designer.expand_selection(view, [widget_id]);
    if (event.shiftKey) {
        const selected = new Set(state.selected_widget_ids);
        const remove = clicked.every((id) => selected.has(id));
        clicked.forEach((id) => remove ? selected.delete(id) : selected.add(id));
        active_session.select_widgets([...selected]);
    } else {
        active_session.select_widgets(clicked);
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
        // A predefined gauge is dragged whole.
        selected_ids = designer.expand_selection(active_view(), [widget_id]);
        active_session.select_widgets(selected_ids);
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
        apply_edit(active_session.move_selection(panel_delta_x, panel_delta_y, snap_on));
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
    // Drawn to scale: 1.75 inch at the panel's 466 px, 1.43 inch smaller in proportion, each held
    // to the room the centre leaves.
    panel.style.setProperty("--preview-scale", preview_size === "1.75" ? "1" : String(1.43 / 1.75));

    const selected = new Set(state.selected_widget_ids);
    const view = active_view();
    // Each widget is drawn from its preview state and its style, by GV5's tables.
    const preview = designer.preview(view, state.selected_widget_ids);
    panel.style.setProperty("--panel-face", face_color(view.widgets, (widget) =>
        state.document.styles.find((candidate) => candidate.id === widget.style_id)));
    const elements = view.widgets.map((widget, index) => {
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
        draw_widget(element, widget, preview.widgets[index]!, style);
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
    required_element<HTMLElement>("empty_canvas").hidden = view.widgets.length > 0;
    designer.draw_overlays(layer, preview, state.document, view);
};

/** One neighbour in the screen strip: its gauges drawn small, its name and place. A click selects
 * it; its context menu renames or deletes it. */
const screen_thumb = (entry: ScreenEntry): HTMLElement => {
    const state = active_state();
    const view = state.document.views.find((candidate) => candidate.id === entry.view_id)!;
    const button = document.createElement("button");
    button.type = "button";
    button.className = "screen-thumb";
    button.dataset.viewId = entry.view_id;
    button.setAttribute("aria-label", `Screen ${String(entry.index + 1)}, ${entry.name}: select it`);
    button.title = `${entry.name}: click to edit it, right-click to rename or delete it`;
    const face = document.createElement("span");
    face.className = "screen-thumb-face";
    if (view.widgets.length > 0) {
        face.appendChild(designer.thumbnail(view.widgets, (widget) => state.document.styles.find((style) => style.id === widget.style_id), "screen-thumb-drawing"));
    } else {
        face.classList.add("is-empty");
    }
    const name = document.createElement("span");
    name.className = "screen-thumb-name";
    name.textContent = entry.name;
    button.append(face, name);
    button.addEventListener("click", () => {
        apply_edit(active_session.select_view(entry.view_id));
    });
    button.addEventListener("contextmenu", (event) => {
        event.preventDefault();
        open_screen_menu(entry.view_id, button);
    });
    return button;
};

/** A count of the screens beyond the neighbours shown; a click selects the nearest of them. */
const screen_more = (count: number, next: string | null, before: boolean): HTMLElement | null => {
    if (count === 0 || next === null) {
        return null;
    }
    const button = document.createElement("button");
    button.type = "button";
    button.className = "screen-more";
    button.textContent = before ? `‹ ${String(count)}` : `${String(count)} ›`;
    button.setAttribute("aria-label", `${String(count)} more screen${count === 1 ? "" : "s"} ${before ? "before" : "after"}: select the nearest`);
    button.addEventListener("click", () => {
        apply_edit(active_session.select_view(next));
    });
    return button;
};

/** The strip that fits the centre now. The selected screen's full size is the target size, held to
 * the height the workspace leaves it, as the panel's own width is (`--panel-reserve`). */
const screens_fit = (): StripFit => {
    const state = active_state();
    const workspace = document.querySelector<HTMLElement>(".workspace");
    const target_px = get_display_profile(active_profile_id)!.width_px * (preview_size === "1.75" ? 1 : 1.43 / 1.75);
    const reserve = workspace === null ? Number.NaN : Number.parseFloat(getComputedStyle(workspace).getPropertyValue("--panel-reserve"));
    const panel_px = Number.isFinite(reserve) ? Math.min(target_px, window.innerHeight - reserve) : target_px;
    return fit_strip(state.document, state.selected_view_id, DESIGNER_CONTEXT.catalogue.rules.limits.views, workspace?.clientWidth ?? 0, panel_px);
};

const fit_key = (fit: StripFit): string =>
    JSON.stringify([fit.strip.before.map((entry) => entry.view_id), fit.strip.after.map((entry) => entry.view_id), fit.room]);

/** The layout's screens side by side, in swipe order: the selected one full size in the centre,
 * its neighbours smaller either side, and "+" after the last. */
const render_screens = (): void => {
    const fit = screens_fit();
    const { strip, room } = fit;
    screens_drawn = fit_key(fit);
    const add = document.createElement("button");
    add.type = "button";
    add.className = "screen-add";
    add.disabled = !strip.can_add;
    add.setAttribute("aria-label", "Add a screen");
    add.title = strip.can_add ? "Add a screen after the last" : `A layout holds at most ${String(DESIGNER_CONTEXT.catalogue.rules.limits.views)} screens`;
    add.replaceChildren(toolbar_icon(document, "plus", 18));
    add.addEventListener("click", () => designer.add_screen());
    const more_before = screen_more(strip.hidden_before.count, strip.hidden_before.next, true);
    const more_after = screen_more(strip.hidden_after.count, strip.hidden_after.next, false);
    // The count after the neighbours and "+" share one column, the count above.
    const ends = document.createElement("div");
    ends.className = "screen-ends";
    ends.append(...(more_after === null ? [] : [more_after]), add);
    const before = [...(more_before === null ? [] : [more_before]), ...strip.before.map(screen_thumb)];
    const after = [...strip.after.map(screen_thumb), ends];
    required_element<HTMLElement>("screens_before").replaceChildren(...before);
    required_element<HTMLElement>("screens_after").replaceChildren(...after);
    const holder = required_element<HTMLElement>("screen_strip");
    holder.classList.toggle("is-compact", room.compact);
    holder.classList.toggle("is-centred", room.centred);
    holder.style.setProperty("--side-reserve", `${String(room.reserve_px)}px`);
    holder.style.setProperty("--neighbour-face", `${String(room.face_px)}px`);
    required_element<HTMLElement>("screen_caption_name").textContent = strip.selected.name;
    required_element<HTMLElement>("screen_caption_place").textContent = strip.total === 1 ? "" : `${String(strip.selected.index + 1)} of ${String(strip.total)}`;
};

/** The screen menu, for `view_id`, below `anchor`. */
const open_screen_menu = (view_id: string, anchor: HTMLElement): void => {
    const menu = required_element<HTMLElement>("screen_menu");
    menu.dataset.viewId = view_id;
    const bounds = anchor.getBoundingClientRect();
    const host = menu.offsetParent?.getBoundingClientRect() ?? { left: 0, top: 0 };
    menu.style.left = `${String(Math.round(bounds.left - host.left))}px`;
    menu.style.top = `${String(Math.round(bounds.bottom - host.top + 4))}px`;
    required_element<HTMLButtonElement>("screen_delete_item").disabled = active_state().document.views.length <= 1;
    menu.hidden = false;
    required_element<HTMLButtonElement>("screen_menu_button").setAttribute("aria-expanded", "true");
    menu.querySelector<HTMLButtonElement>("button:not(:disabled)")?.focus();
};

const close_screen_menu = (): void => {
    required_element<HTMLElement>("screen_menu").hidden = true;
    required_element<HTMLButtonElement>("screen_menu_button").setAttribute("aria-expanded", "false");
};

/** Rename: the screen selected with nothing in it selected, so Properties shows its name, focused. */
const rename_screen = (view_id: string): void => {
    active_session.select_view(view_id);
    active_session.select_widgets([]);
    render_editor();
    const input = document.getElementById("screen_name_input") as HTMLInputElement | null;
    input?.focus();
    input?.select();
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
        name.textContent = widget_label(widget) || widget.kind;
        const kind = document.createElement("small");
        kind.textContent = widget.type_group === undefined ? widget.kind : `${widget.kind} · type`;
        button.append(mark, name, kind);
        button.addEventListener("click", (event) => select_widget_from_event(widget.id, event));
        return button;
    });
    list.replaceChildren(...layers);
};

const render_inspector = (): void => {
    const state = active_state();
    const selected = new Set(state.selected_widget_ids);
    const widgets = active_view().widgets.filter((widget) => selected.has(widget.id));
    const content = required_element<HTMLElement>("inspector_content");
    const title = required_element<HTMLElement>("inspector_title");
    const kind = required_element<HTMLElement>("selection_kind");

    // One custom widget, or one predefined gauge: the designer's three steps.
    if (designer.render_inspector(content, title, kind)) {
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

    render_screen_properties(content, title);
};

/** A labelled group of Properties. */
const inspector_group = (heading: string, ...children: HTMLElement[]): HTMLElement => {
    const section = document.createElement("section");
    section.className = "inspector-group";
    const title = document.createElement("h3");
    title.textContent = heading;
    section.append(title, ...children);
    return section;
};

/** Properties with nothing selected: the screen (its name) and the layout (the preview's size,
 * snap, and the counters). */
const render_screen_properties = (content: HTMLElement, title: HTMLElement): void => {
    const state = active_state();
    const view = active_view();
    title.textContent = "Screen";

    const name = document.createElement("input");
    name.id = "screen_name_input";
    name.type = "text";
    name.maxLength = 32;
    name.value = view.name;
    name.addEventListener("change", () => {
        const text = name.value.trim();
        if (text === "") {
            name.value = view.name;
            show_toast("A screen needs a name");
            return;
        }
        apply_edit(active_session.rename_view(view.id, text));
    });
    const name_field = document.createElement("label");
    name_field.className = "form-field";
    const name_label = document.createElement("span");
    name_label.textContent = "Name";
    name_field.append(name_label, name);
    const remove = document.createElement("button");
    remove.type = "button";
    remove.className = "button danger-quiet compact-button";
    remove.textContent = "Delete screen";
    remove.disabled = state.document.views.length <= 1;
    remove.title = remove.disabled ? "A layout keeps at least one screen" : "Delete this screen; undo brings it back";
    remove.addEventListener("click", () => designer.delete_screen(view.id));

    const size = document.createElement("div");
    size.className = "segmented size-toggle";
    size.setAttribute("role", "group");
    size.setAttribute("aria-label", "Target size");
    for (const value of ["1.43", "1.75"] as const) {
        const button = document.createElement("button");
        button.type = "button";
        button.textContent = `${value}″`;
        button.setAttribute("aria-pressed", preview_size === value ? "true" : "false");
        button.title = `Draw the preview at the ${value} inch panel's size`;
        button.addEventListener("click", () => set_preview_size(value));
        size.append(button);
    }
    const size_field = document.createElement("div");
    size_field.className = "form-field";
    const size_label = document.createElement("span");
    size_label.textContent = "Target size";
    size_field.append(size_label, size);

    const snap = document.createElement("input");
    snap.type = "checkbox";
    snap.checked = snap_on;
    snap.addEventListener("change", () => {
        snap_on = snap.checked;
    });
    const snap_field = document.createElement("label");
    snap_field.className = "toggle-field";
    const snap_label = document.createElement("span");
    snap_label.textContent = `Snap to ${String(SNAP_PX)} px`;
    snap_field.append(snap, snap_label);

    content.replaceChildren(
        inspector_group("Screen", name_field, remove),
        // Snap moves components; a Gauge types screen has none to move.
        inspector_group("Layout", size_field, ...designer.mode() === "custom" ? [snap_field] : [], designer.counters())
    );
};

const set_preview_size = (size: PreviewSize): void => {
    preview_size = size;
    try {
        window.localStorage.setItem(PREVIEW_SIZE_KEY, size);
    } catch {
        // A preference only: the preview works without it.
    }
    render_editor();
};

const render_controls = (): void => {
    const state = active_state();
    const selection_exists = state.selected_widget_ids.length > 0;
    required_element<HTMLButtonElement>("undo_button").disabled = !state.can_undo;
    required_element<HTMLButtonElement>("redo_button").disabled = !state.can_redo;
    required_element<HTMLButtonElement>("bring_front_button").disabled = !selection_exists;
    required_element<HTMLButtonElement>("send_back_button").disabled = !selection_exists;
    required_element<HTMLButtonElement>("save_button").disabled = save_in_flight;
    required_element<HTMLInputElement>("project_name").value = state.document.name;
};

const render_editor = (): void => {
    // An edit makes a layout compiled for a Gauge from the earlier document stale.
    console_controller?.note_display_document(active_state().document);
    render_controls();
    // The library shows the layout's look, and draws in it.
    designer.render_library();
    render_screens();
    render_layers();
    render_canvas();
    designer.render_strip();
    render_inspector();
    designer.render_issues();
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
        baselines.set(active_profile_id, layout_fingerprint(document_state));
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
    mark_baseline();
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
        const { document: imported, notice } = one_look(candidate);
        const replaced = replace_local_draft(
            {
                get_item: (key) => window.localStorage.getItem(key),
                set_item: (key, value) => window.localStorage.setItem(key, value)
            },
            local_draft_key(profile.id),
            imported,
            () => window.confirm(
                "Replace the autosaved draft for this display profile? This cannot be undone."
            )
        );
        if (!replaced) {
            show_toast("Import cancelled · existing draft kept");
            return;
        }
        active_profile_id = profile.id;
        active_session = new_session(imported);
        sessions.set(profile.id, active_session);
        designer.follow_layout(imported);
        mark_baseline();
        required_element<HTMLElement>("draft_status").textContent = "Imported · autosaved locally";
        render_editor();
        if (notice === null) {
            show_toast("Editable project imported");
        } else {
            show_toast(`Editable project imported. ${notice}`, NOTICE_MS);
        }
    } catch (error: unknown) {
        show_toast(`Import failed: ${error instanceof Error ? error.message : String(error)}`);
    }
};

/**
 * Puts `document` on screen in place of the active layout, asking first when that loses work
 * (`replacing_loses_work`), with one style and one palette. The draft is autosaved; undo starts
 * afresh.
 */
const replace_layout = (opened: DisplayDocument, message: string): boolean => {
    const { document, notice } = one_look(opened);
    const current = active_state().document;
    if (replacing_loses_work(current, baselines.get(active_profile_id) ?? null) && !window.confirm(
        `Replace "${current.name}"? Its changes since it was last saved or exported are lost; undo does not bring them back.`
    )) {
        show_toast("Kept the layout on screen");
        return false;
    }
    active_session = new_session(document);
    sessions.set(active_profile_id, active_session);
    // A sample in needle_dial: the gauges picked next take needle_dial too.
    designer.follow_layout(document);
    persist_local_draft();
    mark_baseline();
    render_editor();
    if (notice === null) {
        show_toast(message);
    } else {
        show_toast(`${message}. ${notice}`, NOTICE_MS);
    }
    return true;
};

/** The Layout menu, opened under its button. */
const open_layout_menu = (): void => {
    close_examples();
    required_element<HTMLElement>("layout_menu").hidden = false;
    required_element<HTMLButtonElement>("layout_menu_button").setAttribute("aria-expanded", "true");
    required_element<HTMLElement>("layout_menu").querySelector<HTMLButtonElement>("button:not(:disabled)")?.focus();
};

const close_layout_menu = (): void => {
    required_element<HTMLElement>("layout_menu").hidden = true;
    required_element<HTMLButtonElement>("layout_menu_button").setAttribute("aria-expanded", "false");
};

const new_layout = (): void => {
    replace_layout(empty_layout(active_profile_id, `layout-${Date.now().toString(36)}`), "New layout · add a gauge from the library");
};

const close_examples = (): void => {
    required_element<HTMLElement>("examples_menu").hidden = true;
    required_element<HTMLButtonElement>("examples_button").setAttribute("aria-expanded", "false");
};

const load_example = (example: ExampleScreen): void => {
    close_examples();
    replace_layout(example_document(example, active_profile_id, DESIGNER_CONTEXT, example_style), `Sample screen "${example.name}" loaded`);
};

/** The examples menu: a style, and each example drawn in it with its note. */
const render_examples = (): void => {
    const style_select = required_element<HTMLSelectElement>("examples_style");
    style_select.replaceChildren(...DESIGNER_CONTEXT.styles.styles.map((sheet) => {
        const option = document.createElement("option");
        option.value = sheet.style_id;
        option.textContent = sheet.style_id === "rounded_ring" ? `${sheet.name} (as drawn)` : sheet.name;
        option.selected = sheet.style_id === example_style;
        return option;
    }));
    required_element<HTMLElement>("examples_list").replaceChildren(...EXAMPLE_SCREENS.map((example) => {
        const button = document.createElement("button");
        button.type = "button";
        button.className = "example-entry";
        button.dataset.example = example.key;
        const face = document.createElement("span");
        face.className = "example-face";
        try {
            const sample = example_document(example, active_profile_id, DESIGNER_CONTEXT, example_style);
            const view = sample.views[0];
            if (view !== undefined) {
                face.appendChild(designer.thumbnail(view.widgets, (widget) => sample.styles.find((style) => style.id === widget.style_id), "example-drawing"));
            }
        } catch {
            face.classList.add("is-missing");
        }
        const text = document.createElement("span");
        const name = document.createElement("strong");
        name.textContent = example.name;
        const note = document.createElement("small");
        note.textContent = example.note;
        text.append(name, note);
        button.append(face, text);
        button.addEventListener("click", () => load_example(example));
        return button;
    }));
};

const open_examples = (): void => {
    render_examples();
    required_element<HTMLElement>("examples_menu").hidden = false;
    required_element<HTMLButtonElement>("examples_button").setAttribute("aria-expanded", "true");
    required_element<HTMLElement>("examples_list").querySelector<HTMLButtonElement>("button")?.focus();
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
        // Every serial port the OS lists, Bluetooth ones included: for troubleshooting only. The
        // status bar shows OBDuck units, never this count.
        set_text("device_summary", `${String(devices.length)} serial port${devices.length === 1 ? "" : "s"} reported by the OS.`);
        list.replaceChildren(...devices.map(render_device));
    } catch (error: unknown) {
        set_text("device_summary", String(error), "failure");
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

const clear_selection = (): void => {
    active_session.select_widgets([]);
    render_editor();
};

const is_form_control = (target: EventTarget | null): boolean =>
    target instanceof HTMLInputElement || target instanceof HTMLSelectElement || target instanceof HTMLTextAreaElement;

/** Whether the user has text selected in the window. */
const has_text_selection = (): boolean => {
    const selection = window.getSelection();
    return selection !== null && !selection.isCollapsed && selection.toString().trim() !== "";
};

const handle_keyboard_shortcuts = (event: KeyboardEvent): void => {
    if (!studio_active || is_form_control(event.target)) {
        return;
    }
    const modifier = event.metaKey || event.ctrlKey;
    if ((event.key === "PageUp" || event.key === "PageDown") && !modifier) {
        // The previous or next screen in swipe order.
        const next = adjacent_screen(active_state().document, active_state().selected_view_id, event.key === "PageUp" ? -1 : 1);
        if (next !== null) {
            event.preventDefault();
            apply_edit(active_session.select_view(next));
        }
        return;
    }
    if (event.key === "Escape" && required_element<HTMLElement>("examples_menu").hidden && active_state().selected_widget_ids.length > 0) {
        // With nothing selected, a type from the library replaces the whole screen, not one gauge.
        event.preventDefault();
        clear_selection();
        return;
    }
    if (modifier && event.key.toLowerCase() === "z") {
        event.preventDefault();
        apply_edit(event.shiftKey ? active_session.redo() : active_session.undo());
        return;
    }
    if (modifier && event.key.toLowerCase() === "c" && has_text_selection()) {
        // Selected text, such as the issue list's, is copied as text, as anywhere else.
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
        // A pasted gauge takes the layout's look (D-103).
        apply_edit(active_session.paste(layout_record_id(active_state().document)), "Gauge selection pasted");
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
    designer.bind();
    required_element<HTMLButtonElement>("system_toggle").replaceChildren(toolbar_icon(document, "info", 15));
    required_element<HTMLButtonElement>("undo_button").replaceChildren(toolbar_icon(document, "undo"));
    required_element<HTMLButtonElement>("redo_button").replaceChildren(toolbar_icon(document, "redo"));
    required_element<HTMLButtonElement>("undo_button").addEventListener("click", () => apply_edit(active_session.undo()));
    required_element<HTMLButtonElement>("redo_button").addEventListener("click", () => apply_edit(active_session.redo()));
    // A click beside the gauges, on the stage or the face's empty part, clears the selection.
    required_element<HTMLElement>("display_stage").addEventListener("click", (event) => {
        if (suppress_next_widget_click) {
            suppress_next_widget_click = false;
            return;
        }
        const target = event.target as Element | null;
        if (target === null || target.closest(".gauge-widget, .empty-canvas") !== null || active_state().selected_widget_ids.length === 0) {
            return;
        }
        clear_selection();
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
            show_toast("A layout needs a name");
            return;
        }
        apply_edit(active_session.rename_document(name));
    });
    required_element<HTMLElement>("layout_menu_button").replaceChildren("Layout", toolbar_icon(document, "chevron", 14));
    required_element<HTMLButtonElement>("layout_menu_button").addEventListener("click", (event) => {
        event.stopPropagation();
        if (required_element<HTMLElement>("layout_menu").hidden) {
            open_layout_menu();
        } else {
            close_layout_menu();
        }
    });
    required_element<HTMLButtonElement>("save_button").addEventListener("click", () => {
        close_layout_menu();
        void save_draft();
    });
    required_element<HTMLButtonElement>("new_layout_button").addEventListener("click", () => {
        close_layout_menu();
        new_layout();
    });
    required_element<HTMLButtonElement>("examples_button").addEventListener("click", (event) => {
        event.stopPropagation();
        close_layout_menu();
        open_examples();
    });
    document.querySelector(".issue-count-icon")?.replaceChildren(toolbar_icon(document, "alert", 14));
    required_element<HTMLButtonElement>("screen_menu_button").replaceChildren(toolbar_icon(document, "ellipsis", 16));
    required_element<HTMLButtonElement>("screen_menu_button").addEventListener("click", (event) => {
        event.stopPropagation();
        const menu = required_element<HTMLElement>("screen_menu");
        if (menu.hidden) {
            open_screen_menu(active_state().selected_view_id, event.currentTarget as HTMLElement);
        } else {
            close_screen_menu();
        }
    });
    required_element<HTMLButtonElement>("screen_rename_item").addEventListener("click", () => {
        const view_id = required_element<HTMLElement>("screen_menu").dataset.viewId ?? active_state().selected_view_id;
        close_screen_menu();
        rename_screen(view_id);
    });
    required_element<HTMLButtonElement>("screen_delete_item").addEventListener("click", () => {
        const view_id = required_element<HTMLElement>("screen_menu").dataset.viewId ?? active_state().selected_view_id;
        close_screen_menu();
        designer.delete_screen(view_id);
    });
    required_element<HTMLElement>("display_stage").addEventListener("contextmenu", (event) => {
        if ((event.target as Element | null)?.closest(".gauge-widget") !== null) {
            return;
        }
        event.preventDefault();
        open_screen_menu(active_state().selected_view_id, required_element<HTMLElement>("screen_menu_button"));
    });
    required_element<HTMLButtonElement>("empty_examples_button").addEventListener("click", (event) => {
        event.stopPropagation();
        open_examples();
    });
    required_element<HTMLSelectElement>("examples_style").addEventListener("change", (event) => {
        example_style = (event.currentTarget as HTMLSelectElement).value as GaugeStyleId;
        render_examples();
    });
    document.addEventListener("click", (event) => {
        const target = event.target as Node | null;
        const inside = (id: string): boolean => target !== null && required_element<HTMLElement>(id).contains(target);
        if (!required_element<HTMLElement>("examples_menu").hidden && !inside("examples_menu")) {
            close_examples();
        }
        if (!required_element<HTMLElement>("layout_menu").hidden && !inside("layout_menu")) {
            close_layout_menu();
        }
        if (!required_element<HTMLElement>("screen_menu").hidden && !inside("screen_menu")) {
            close_screen_menu();
        }
    });
    document.addEventListener("keydown", (event) => {
        if (event.key !== "Escape") {
            return;
        }
        if (!required_element<HTMLElement>("examples_menu").hidden) {
            close_examples();
            required_element<HTMLButtonElement>("layout_menu_button").focus();
        } else if (!required_element<HTMLElement>("layout_menu").hidden) {
            close_layout_menu();
            required_element<HTMLButtonElement>("layout_menu_button").focus();
        } else if (!required_element<HTMLElement>("screen_menu").hidden) {
            close_screen_menu();
        }
    });
    required_element<HTMLButtonElement>("install_open_button").addEventListener("click", () => {
        console_view?.open_install();
    });
    required_element<HTMLButtonElement>("export_button").addEventListener("click", () => {
        close_layout_menu();
        export_document();
    });
    required_element<HTMLButtonElement>("import_button").addEventListener("click", () => {
        close_layout_menu();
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
    // A Custom component dragged from the Design column is added where it is dropped.
    panel.addEventListener("dragover", (event) => {
        if (event.dataTransfer?.types.includes(COMPONENT_DRAG_TYPE) === true && designer.mode() === "custom") {
            event.preventDefault();
            event.dataTransfer.dropEffect = "copy";
            panel.classList.add("is-drop-target");
        }
    });
    panel.addEventListener("dragleave", () => panel.classList.remove("is-drop-target"));
    panel.addEventListener("drop", (event) => {
        panel.classList.remove("is-drop-target");
        const kind = event.dataTransfer?.getData(COMPONENT_DRAG_TYPE) ?? "";
        if (kind === "") {
            return;
        }
        event.preventDefault();
        const profile = get_display_profile(active_profile_id)!;
        const bounds = panel.getBoundingClientRect();
        designer.drop_component(kind,
            (event.clientX - bounds.left) * profile.width_px / bounds.width,
            (event.clientY - bounds.top) * profile.height_px / bounds.height);
    });
    document.addEventListener("keydown", handle_keyboard_shortcuts);
    // The neighbours that fit beside the selected screen, and their size, change with the centre's
    // width and with the height the States strip and the Issues panel leave the selected screen.
    new ResizeObserver(() => {
        if (studio_active && fit_key(screens_fit()) !== screens_drawn) {
            render_screens();
        }
    }).observe(document.querySelector<HTMLElement>(".workbench")!);
};

const initialize = (): void => {
    const stored_theme = window.localStorage.getItem(THEME_KEY);
    const preferred_theme: ThemeName = window.matchMedia("(prefers-color-scheme: dark)").matches ? "dark" : "light";
    apply_theme(stored_theme === "dark" || stored_theme === "light" ? stored_theme : preferred_theme);
    try {
        preview_size = window.localStorage.getItem(PREVIEW_SIZE_KEY) === "1.75" ? "1.75" : "1.43";
    } catch {
        preview_size = "1.43";
    }
    active_session = session_for_profile(active_profile_id);
    bind_static_controls();
    designer.render_library();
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
    }, () => active_state().document, () => designer.install_preview());
    console_controller = controller;
    console_view = view;
    view.mount();
    view.set_mode("fleet");
    void controller.initialize();
};

initialize();
