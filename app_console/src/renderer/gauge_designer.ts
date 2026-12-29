// Display Studio's gauge designer: the library's two modes and toolbox, the inspector's three
// steps, the counters, the block and warn list, the preview's state control and the state strip,
// and the xy reference run (EDITOR_NOTES.md).
//
// It draws and binds; every rule is `display_studio/designer/`'s. Edits go through the editor
// session, whose guard refuses what the designer blocks, and the host renders after each.

import type { GaugeType, Preset } from "../display_studio/catalogue/gauge_catalogue";
import { palette_sheet_of, style_sheet_of } from "../display_studio/catalogue/gauge_styles";
import { bundle_counters, limit_block, view_counters, type Counter } from "../display_studio/designer/counters";
import { check_design, inactive_fields, palette_is_single_hue, type DesignIssue } from "../display_studio/designer/design_check";
import {
    apply_channel_fields,
    apply_signal,
    apply_unit,
    channel_preset,
    channel_quantity,
    create_custom_widget,
    create_gauge,
    customise,
    default_palette_of,
    edited_fields,
    gauge_members,
    gauge_type_for,
    matching_record,
    next_free_id,
    presets_for_quantity,
    quantities_for_kind,
    signal_choices,
    style_record_for,
    takes_origin_target,
    takes_thresholds,
    unit_step_shown,
    type ChannelFieldUpdate,
    type Panel
} from "../display_studio/designer/flow";
import { issue_gauges, issue_subject, type IssueLine } from "../display_studio/designer/issue_text";
import { gauge_name, KIND_NAMES } from "../display_studio/designer/names";
import { add_gauge, library_action, replace_gauge, replace_view, type LibraryChoice } from "../display_studio/designer/placement";
import { selection_restyle, view_restyle, type RestylePlan } from "../display_studio/designer/restyle";
import {
    DEFAULT_PREVIEW_CONTROL,
    SLIDER_RANGE,
    strip_frames,
    view_preview,
    type PreviewControl,
    type PreviewMode,
    type ViewPreview
} from "../display_studio/designer/preview_state";
import {
    build_reference_run,
    longest_rising_stretch,
    reference_run_needs_rebuild,
    with_reference_run,
    type SeriesSample,
    type TimeRange
} from "../display_studio/designer/reference_run";
import { DISPLAY_UNIT_TEXT, GAUGE_KINDS, type GaugeKind, type GaugeStyleId } from "../display_studio/domain/gauge_enums";
import {
    widget_label,
    type DisplayDocument,
    type DisplayView,
    type GaugeChannel,
    type GaugeInstance,
    type GaugeStyle
} from "../display_studio/domain/model";
import { validate_display_document } from "../display_studio/domain/validation";
import type { EditorEditResult, EditorSession } from "../display_studio/editor/editor_session";
import type { ConsoleApi, RecordingSummary } from "../ipc/console_ipc";
import { DESIGNER_CONTEXT } from "./designer_data";
import { toolbar_icon } from "./device_icons";
import { draw_overlays, face_svg, type FaceFrame } from "./preview_draw";

/** What the designer needs of the window around it. */
export interface DesignerHost {
    session(): EditorSession;
    /** Commits an edit's result: persists and renders on success, says why on refusal. */
    apply(result: EditorEditResult, success_message?: string): boolean;
    notify(message: string): void;
    render(): void;
    panel(): Panel;
    confirm(question: string): boolean;
    /** The typed IPC, for the project's recordings; null outside Electron. */
    api(): ConsoleApi | null;
}

export type DesignerMode = "predefined" | "custom";

const CONTEXT = DESIGNER_CONTEXT;
const CATALOGUE = CONTEXT.catalogue;
const RULES = CATALOGUE.rules;

const FIELD_LABELS: Readonly<Record<string, string>> = {
    minimum: "Minimum",
    maximum: "Maximum",
    decimals: "Decimals",
    dirty_epsilon: "Repaint step",
    warn_lo: "Warn below",
    warn_hi: "Warn above",
    target: "Target",
    origin: "Origin"
};

const by_id = <T extends HTMLElement>(id: string): T => {
    const node = document.getElementById(id);
    if (node === null) {
        throw new Error(`required renderer element '#${id}' is missing`);
    }
    return node as T;
};

const element = <K extends keyof HTMLElementTagNameMap>(tag: K, class_name: string | null, text?: string): HTMLElementTagNameMap[K] => {
    const node = document.createElement(tag);
    if (class_name !== null) {
        node.className = class_name;
    }
    if (text !== undefined) {
        node.textContent = text;
    }
    return node;
};

const option = (value: string, text: string, selected: boolean): HTMLOptionElement => {
    const node = element("option", null, text);
    node.value = value;
    node.selected = selected;
    return node;
};

const field = (label: string, input: HTMLElement, options: { inactive?: string | undefined; mono?: boolean } = {}): HTMLLabelElement => {
    const container = element("label", `form-field${options.mono === true ? " mono" : ""}${options.inactive === undefined ? "" : " is-inactive"}`);
    container.append(element("span", null, label), input);
    if (options.inactive !== undefined) {
        container.title = options.inactive;
    }
    return container;
};

const number_input = (value: number | null, step = "any"): HTMLInputElement => {
    const input = element("input", null);
    input.type = "number";
    input.step = step;
    input.value = value === null ? "" : String(value);
    return input;
};

const group = (title: string): HTMLElement => {
    const section = element("section", "inspector-group");
    section.appendChild(element("h3", null, title));
    return section;
};

/** What a predefined gauge keeps from its type, shown and not editable (EDITOR_NOTES, "Two modes"). */
const FIXED_NOTE = "Fixed by the gauge type — Customise to change";

/** A read-only copy of a field a predefined gauge does not let the user change. */
const fixed_field = (label: string, value: string, options: { mono?: boolean } = {}): HTMLLabelElement => {
    const input = element("input", null);
    input.type = "text";
    input.value = value;
    input.readOnly = true;
    input.disabled = true;
    input.tabIndex = -1;
    const container = field(label, input, options);
    container.classList.add("is-fixed");
    container.title = FIXED_NOTE;
    return container;
};

const document_text = (text: string): Text => window.document.createTextNode(text);

const counter_text = (label: string, counter: Counter): HTMLElement => {
    const node = element("span", `counter${counter.at_limit ? " at-limit" : ""}`, `${label} ${String(counter.count)} of ${String(counter.limit)}`);
    node.title = counter.over ? `Past the limit of ${String(counter.limit)}` : counter.at_limit ? `At the limit of ${String(counter.limit)}` : "";
    return node;
};

/** A reference-run draft: the session the user picked and the range being adjusted. */
interface RunDraft {
    widget_id: string;
    recording_id: string;
    samples: SeriesSample[];
    range: TimeRange;
    proposed: TimeRange | null;
}

/** The preview's sample reading of a signal in its dictionary unit, as the old preview showed. */
const SAMPLE_VALUES: Readonly<Record<string, number>> = {
    engine_rpm: 3250,
    vehicle_speed: 72,
    throttle_pct: 38,
    coolant_c: 91,
    intake_air_c: 34,
    map_kpa: 118,
    control_module_voltage_v: 14.2,
    mil_on: 0
};

const baseline = (widget: GaugeInstance, index: number): number => {
    const channel = widget.channels[index]!;
    const raw = SAMPLE_VALUES[channel.signal_name];
    return raw === undefined
        ? (channel.scale.minimum + channel.scale.maximum) / 2
        : widget.kind === "lamp" ? raw : channel.gain * raw + channel.offset;
};

export class GaugeDesigner {
    readonly #host: DesignerHost;
    #mode: DesignerMode = "predefined";
    #new_style: GaugeStyleId = "rounded_ring";
    #new_palette = default_palette_of(CONTEXT.styles, "rounded_ring");
    #control: PreviewControl = { ...DEFAULT_PREVIEW_CONTROL };
    #strip_open = false;
    #issues_open = false;
    /** What the toolbox was last drawn for; its thumbnails are redrawn only when it changes. */
    #toolbox_key = "";
    /** A custom channel's quantity where its dictionary unit has several (kPa), by widget and channel. */
    readonly #quantity_choice = new Map<string, string>();
    #run_open_for: string | null = null;
    #recordings: RecordingSummary[] | null = null;
    #recordings_note = "";
    #run_draft: RunDraft | null = null;
    readonly #series_cache = new Map<string, SeriesSample[]>();

    constructor(host: DesignerHost) {
        this.#host = host;
    }

    // --- reading the session ------------------------------------------------------------------

    #state() {
        return this.#host.session().state();
    }

    #view(): DisplayView {
        const state = this.#state();
        return state.document.views.find((view) => view.id === state.selected_view_id)!;
    }

    #selected(): GaugeInstance[] {
        const ids = new Set(this.#state().selected_widget_ids);
        return this.#view().widgets.filter((widget) => ids.has(widget.id));
    }

    #style_of(document: DisplayDocument, widget: GaugeInstance): GaugeStyle | undefined {
        return document.styles.find((style) => style.id === widget.style_id);
    }

    /** Clicking a widget of a predefined gauge selects the whole gauge: it moves as one. */
    expand_selection(view: DisplayView, ids: readonly string[]): string[] {
        const wanted = new Set(ids);
        const expanded = new Set<string>();
        for (const widget of view.widgets) {
            if (wanted.has(widget.id)) {
                gauge_members(view, widget).forEach((member) => expanded.add(member.id));
            }
        }
        return view.widgets.filter((widget) => expanded.has(widget.id)).map((widget) => widget.id);
    }

    /** What the canvas draws: each widget in its preview state. */
    preview(view: DisplayView, selected_ids: readonly string[]): ViewPreview {
        return view_preview(view, this.#control, selected_ids, baseline);
    }

    /** Draws the overlays on top of the canvas's widgets. */
    draw_overlays(layer: HTMLElement, preview: ViewPreview, document: DisplayDocument, view: DisplayView): void {
        const first = view.widgets[0];
        const style = first === undefined ? document.styles[0] : this.#style_of(document, first);
        draw_overlays(layer, preview, style, this.#host.panel());
    }

    /** For the Install dialog: the layout to be sent, every view in each state the Gauge draws,
     * small, with the strip's own drawers. */
    install_preview(): HTMLElement {
        const document = this.#state().document;
        const panel = this.#host.panel();
        const container = element("div", "install-state-views");
        for (const view of document.views) {
            if (document.views.length > 1) {
                container.appendChild(element("p", "install-state-view", view.name));
            }
            const frames = element("div", "strip-frames");
            frames.replaceChildren(...strip_frames(view).map(({ state: strip_state, preview }) => {
                const frame = element("figure", "strip-frame");
                const face = element("div", "strip-panel circle");
                face.appendChild(face_svg(view.widgets, preview, (widget) => this.#style_of(document, widget), panel, "strip-face"));
                frame.append(face, element("figcaption", null, strip_state.label));
                return frame;
            }));
            container.appendChild(frames);
        }
        return container;
    }

    // --- committing ---------------------------------------------------------------------------

    /** Replaces widgets in one step, then rebuilds any reference run whose inputs it changed. */
    #replace(widgets: readonly GaugeInstance[], message?: string): boolean {
        const before = this.#view();
        const applied = this.#host.apply(this.#host.session().replace_widgets(widgets), message);
        if (applied) {
            const after = this.#view();
            for (const widget of after.widgets) {
                const old = before.widgets.find((candidate) => candidate.id === widget.id);
                if (old !== undefined && reference_run_needs_rebuild(old, widget)) {
                    void this.#rebuild_run(widget);
                }
            }
        }
        return applied;
    }

    // --- the library: modes, step 1 and the toolbox -------------------------------------------

    bind(): void {
        document.querySelectorAll<HTMLButtonElement>("[data-designer-mode]").forEach((button) => {
            button.addEventListener("click", () => {
                this.#mode = button.dataset.designerMode === "custom" ? "custom" : "predefined";
                this.render_library();
            });
        });
        by_id<HTMLSelectElement>("new_style").addEventListener("change", (event) => {
            const gauge_style = (event.currentTarget as HTMLSelectElement).value as GaugeStyleId;
            const { palette_id } = this.#library_style();
            const keeps = style_sheet_of(CONTEXT.styles, gauge_style).palettes.some((palette) => palette.palette_id === palette_id);
            this.#restyle(gauge_style, keeps ? palette_id : default_palette_of(CONTEXT.styles, gauge_style));
        });
        by_id<HTMLSelectElement>("new_palette").addEventListener("change", (event) => {
            this.#restyle(this.#library_style().gauge_style, (event.currentTarget as HTMLSelectElement).value);
        });
        document.querySelectorAll<HTMLButtonElement>("[data-preview-mode]").forEach((button) => {
            button.addEventListener("click", () => {
                const mode = button.dataset.previewMode as PreviewMode;
                this.#control = { ...this.#control, mode, value: this.#control.value.kind === "position" ? this.#control.value : { kind: "position", position: 0.5 } };
                this.#host.render();
            });
        });
        by_id<HTMLInputElement>("state_value").addEventListener("input", (event) => {
            const position = Number((event.currentTarget as HTMLInputElement).value);
            this.#control = { ...this.#control, mode: "value", value: { kind: "position", position } };
            this.#host.render();
        });
        by_id<HTMLInputElement>("state_badge").addEventListener("change", (event) => {
            this.#control = { ...this.#control, degraded_badge: (event.currentTarget as HTMLInputElement).checked };
            this.#host.render();
        });
        by_id<HTMLInputElement>("state_notice").addEventListener("change", (event) => {
            this.#control = { ...this.#control, built_in_notice: (event.currentTarget as HTMLInputElement).checked };
            this.#host.render();
        });
        by_id<HTMLButtonElement>("strip_button").addEventListener("click", () => {
            this.#strip_open = !this.#strip_open;
            this.#host.render();
        });
        const toggle_issues = (): void => {
            this.#issues_open = !this.#issues_open;
            this.render_issues();
        };
        by_id<HTMLButtonElement>("issues_toggle").addEventListener("click", toggle_issues);
        by_id<HTMLButtonElement>("issues_count_button").addEventListener("click", toggle_issues);
    }

    /** A record in `gauge_style` and `palette_id`: the document's own when it has one that
     * compiles the same, else a new one. */
    #candidate_record(document: DisplayDocument, gauge_style: GaugeStyleId = this.#new_style, palette_id: string = this.#new_palette): { style: GaugeStyle; is_new: boolean } {
        const record = style_record_for(CONTEXT.styles, gauge_style, palette_id, next_free_id(document, `${gauge_style}-${palette_id}`));
        const existing = matching_record(document, record);
        return existing === undefined ? { style: record, is_new: true } : { style: existing, is_new: false };
    }

    /** A layout was put on screen (a sample, a new layout, a file): new gauges take the style of
     * its first gauge, as the library then shows. An empty layout keeps the current one. */
    follow_layout(document: DisplayDocument): void {
        const first = document.views.flatMap((view) => view.widgets)[0];
        const record = first === undefined ? undefined : this.#style_of(document, first);
        if (record !== undefined && palette_sheet_of(CONTEXT.styles, record.palette_id) !== undefined) {
            this.#new_style = record.gauge_style;
            this.#new_palette = record.palette_id;
        }
    }

    /**
     * A library entry clicked (EDITOR_NOTES, "Adding and replacing a gauge"). One gauge type per
     * screen: a plain click replaces every gauge of the view with it, in one undo step, keeping the
     * measurements its channels can. With one gauge selected on a view of several, it replaces
     * that gauge, keeping its place and style record. "+ Add to screen", or Shift+click, adds it
     * alongside, in free space when the view has some.
     */
    #pick(choice: LibraryChoice, add: boolean): void {
        const name = choice.kind === "type" ? choice.type.name : KIND_NAMES[choice.widget_kind][0];
        const document = this.#state().document;
        const view = this.#view();
        const panel = this.#host.panel();
        const action = library_action(view, this.#state().selected_widget_ids, add);
        if (action.action === "select_one") {
            this.#host.notify("Select one gauge to replace it, or press Esc and click to replace the whole screen. Shift+click adds alongside.");
            return;
        }
        if (action.action === "replace_view") {
            // In the style the library shows: the selected gauge's, or the one new gauges take.
            const shown = this.#library_style();
            const { style, is_new } = this.#candidate_record(document, shown.gauge_style, shown.palette_id);
            const widgets = replace_view(CONTEXT, document, view, choice, style, panel);
            const blocked = limit_block(document, {
                view_id: view.id,
                widgets: widgets.length - view.widgets.length,
                channels: widgets.reduce((sum, widget) => sum + widget.channels.length, 0) - view.widgets.reduce((sum, widget) => sum + widget.channels.length, 0),
                styles: [style]
            }, RULES.limits);
            if (blocked !== null) {
                this.#host.notify(blocked);
                return;
            }
            this.#host.apply(this.#host.session().swap_widgets(view.widgets.map((widget) => widget.id), widgets, is_new ? [style] : []),
                action.gauges === 1
                    ? `"${view.name}" is now ${name}: it replaced its gauge · undo brings it back`
                    : `"${view.name}" is now ${name}: it replaced its ${String(action.gauges)} gauges · undo brings them back`);
            return;
        }
        if (action.action === "replace_gauge") {
            const replaced = action.members;
            const record = this.#style_of(document, replaced[0]!);
            const { style, is_new } = record === undefined ? this.#candidate_record(document) : { style: record, is_new: false };
            const widgets = replace_gauge(CONTEXT, document, replaced, choice, style, panel);
            const blocked = limit_block(document, {
                view_id: view.id,
                widgets: widgets.length - replaced.length,
                channels: widgets.reduce((sum, widget) => sum + widget.channels.length, 0) - replaced.reduce((sum, widget) => sum + widget.channels.length, 0),
                styles: [style]
            }, RULES.limits);
            if (blocked !== null) {
                this.#host.notify(blocked);
                return;
            }
            const old_name = gauge_name(CATALOGUE, replaced[0]!, replaced);
            this.#host.apply(this.#host.session().swap_widgets(replaced.map((widget) => widget.id), widgets, is_new ? [style] : []),
                `${old_name} replaced by ${name} · undo brings it back`);
            return;
        }
        const { style, is_new } = this.#candidate_record(document);
        const { widgets, placement } = add_gauge(CONTEXT, document, view, choice, style, panel);
        const blocked = limit_block(document, {
            view_id: view.id,
            widgets: widgets.length,
            channels: widgets.reduce((sum, widget) => sum + widget.channels.length, 0),
            styles: [style]
        }, RULES.limits);
        if (blocked !== null) {
            this.#host.notify(blocked);
            return;
        }
        this.#host.apply(this.#host.session().add_widgets(widgets, is_new ? [style] : []), placement === "no_free_area"
            ? `${name} added at its default size: no free space fits it, so it overlaps`
            : placement === "free_area" ? `${name} added in the largest free space` : `${name} added`);
    }

    /** The style and palette the library shows: the selected gauge's record's, or with nothing
     * selected the one new gauges take. */
    #library_style(): { gauge_style: GaugeStyleId; palette_id: string } {
        const first = this.#selected()[0];
        const record = first === undefined ? undefined : this.#style_of(this.#state().document, first);
        return record === undefined
            ? { gauge_style: this.#new_style, palette_id: this.#new_palette }
            : { gauge_style: record.gauge_style, palette_id: record.palette_id };
    }

    /**
     * The left panel's or the inspector's style and palette changed: with a selection, the records
     * the selection uses change (a shared record redraws every widget naming it); with nothing
     * selected, every gauge of the view is restyled in one step, and new gauges take the style.
     */
    #restyle(gauge_style: GaugeStyleId, palette_id: string): void {
        const document = this.#state().document;
        const view = this.#view();
        const selected = this.#selected();
        let plan: RestylePlan;
        let message: string;
        if (selected.length > 0) {
            plan = selection_restyle(document, view.id, selected.map((widget) => widget.id), CONTEXT.styles, gauge_style, palette_id);
            message = selected.length === 1 || new Set(selected.map((widget) => widget.type_group?.id ?? widget.id)).size === 1
                ? "Restyled the selected gauge"
                : "Restyled the selected gauges";
        } else {
            this.#new_style = gauge_style;
            this.#new_palette = palette_id;
            plan = view_restyle(document, view.id, CONTEXT.styles, gauge_style, palette_id);
            message = `Restyled every gauge in "${view.name}" · new gauges take this style`;
        }
        if (plan.updates.length === 0 && plan.assign === null) {
            this.render_library();
            return;
        }
        if (plan.assign !== null) {
            const blocked = limit_block(document, { styles: [plan.assign.record] }, RULES.limits);
            if (blocked !== null) {
                this.#host.notify(blocked);
                this.render_library();
                return;
            }
        }
        this.#host.apply(this.#host.session().restyle(plan.updates, plan.assign), message);
    }

    /** "+" after the last screen: an empty screen, selected. */
    add_screen(): void {
        const document = this.#state().document;
        const blocked = limit_block(document, { views: 1 }, RULES.limits);
        if (blocked !== null) {
            this.#host.notify(blocked);
            return;
        }
        const id = next_free_id(document, "view");
        this.#host.apply(this.#host.session().add_view(id, `Screen ${String(document.views.length + 1)}`), "Screen added");
    }

    /** A screen's menu, or Properties: deletes it, asking first when it holds gauges. */
    delete_screen(view_id: string): void {
        const document = this.#state().document;
        const view = document.views.find((candidate) => candidate.id === view_id);
        if (view === undefined) {
            return;
        }
        if (document.views.length <= 1) {
            this.#host.notify("A layout keeps at least one screen.");
            return;
        }
        if (view.widgets.length > 0 && !this.#host.confirm(`Delete the screen "${view.name}" and its gauge? Undo brings it back.`)) {
            return;
        }
        this.#host.apply(this.#host.session().delete_view(view.id), `Screen "${view.name}" deleted · undo brings it back`);
    }

    render_library(): void {
        document.querySelectorAll<HTMLButtonElement>("[data-designer-mode]").forEach((button) => {
            button.setAttribute("aria-pressed", button.dataset.designerMode === this.#mode ? "true" : "false");
        });
        // The selected gauge's style and palette, or with nothing selected the view's next.
        const { gauge_style, palette_id } = this.#library_style();
        const selected = this.#selected();
        const style_select = by_id<HTMLSelectElement>("new_style");
        style_select.replaceChildren(...CONTEXT.styles.styles.map((sheet) => option(sheet.style_id, sheet.name, sheet.style_id === gauge_style)));
        const palette_select = by_id<HTMLSelectElement>("new_palette");
        palette_select.replaceChildren(...this.#palette_options(gauge_style, palette_id));
        const palette = palette_sheet_of(CONTEXT.styles, palette_id);
        const notes: string[] = [];
        if (palette?.light_face === true) {
            notes.push("Light face: it glares at night, and the Gauge caps its brightness.");
        }
        if (palette !== undefined && palette.home_style !== gauge_style) {
            notes.push(`${palette.name} is ${style_sheet_of(CONTEXT.styles, palette.home_style).name}'s palette, not tuned for this style.`);
        }
        if (palette !== undefined && palette_is_single_hue(RULES, palette)) {
            notes.push("Single-hue: dual's two arcs and an xy reference run differ only in lightness.");
        }
        const note = by_id("new_style_note");
        note.textContent = notes.join(" ");
        note.hidden = notes.length === 0;
        by_id("library_scope_note").textContent = this.#scope_note(selected);

        // Each entry shows what it builds: drawn by the preview's own drawers, in the shown style
        // and palette, at the sample readings. Redrawn only when what it draws changes.
        const panel = this.#host.panel();
        const key = `${this.#mode}|${gauge_style}|${palette_id}|${String(panel.width_px)}x${String(panel.height_px)}`;
        if (key === this.#toolbox_key) {
            this.#library_hints();
            return;
        }
        this.#toolbox_key = key;
        const toolbox = by_id("gauge_toolbox");
        const thumbnail_style = style_record_for(CONTEXT.styles, gauge_style, palette_id, "library-thumbnail");
        if (this.#mode === "predefined") {
            const types = RULES.toolbox.order
                .map((type_id) => CATALOGUE.types.find((type) => type.type_id === type_id))
                .filter((type): type is GaugeType => type !== undefined);
            toolbox.replaceChildren(...types.map((type) => {
                const { card, button } = this.#library_card({ kind: "type", type }, type.name);
                button.dataset.typeId = type.type_id;
                button.classList.add("type-template");
                const text = element("span", null);
                text.append(element("strong", null, type.name), element("small", null, type.purpose));
                if (!type.runs_on_current_dictionary) {
                    text.append(element("small", "template-flag", "Needs signals this dictionary lacks"));
                }
                button.append(this.#type_thumbnail(type, thumbnail_style), text);
                return card;
            }));
        } else {
            toolbox.replaceChildren(...GAUGE_KINDS.filter((kind) => RULES.toolbox.custom_kinds.includes(kind)).map((kind) => {
                const { card, button } = this.#library_card({ kind: "custom", widget_kind: kind }, KIND_NAMES[kind][0]);
                button.dataset.gaugeKind = kind;
                const text = element("span", null);
                text.append(element("strong", null, KIND_NAMES[kind][0]), element("small", null, KIND_NAMES[kind][1]));
                button.append(this.#kind_thumbnail(kind, thumbnail_style), text);
                return card;
            }));
        }
        this.#library_hints();
    }

    /**
     * One library entry: the card, whose click replaces (Shift+click adds), and its "+ Add" button,
     * which adds alongside. The caller fills the card's button with its thumbnail and text.
     */
    #library_card(choice: LibraryChoice, name: string): { card: HTMLElement; button: HTMLButtonElement } {
        const card = element("div", "gauge-template-card");
        const button = element("button", "gauge-template");
        button.type = "button";
        button.dataset.gaugeName = name;
        button.addEventListener("click", (event) => this.#pick(choice, event.shiftKey));
        const add = element("button", "template-add", "+ Add");
        add.type = "button";
        add.dataset.addGauge = choice.kind === "type" ? choice.type.type_id : choice.widget_kind;
        add.setAttribute("aria-label", `Add ${name} to the screen, alongside its gauges`);
        add.title = `Add ${name} to the screen, alongside its gauges, in the largest free space (or Shift+click the card)`;
        add.addEventListener("click", () => this.#pick(choice, true));
        card.append(button, add);
        return { card, button };
    }

    /** What a click on an entry does now, as each card's tooltip says it. */
    #click_hint(name: string): string {
        const view = this.#view();
        const action = library_action(view, this.#state().selected_widget_ids, false);
        switch (action.action) {
            case "add":
                return `Click to put ${name} on the empty screen.`;
            case "replace_gauge":
                return `Click to replace ${gauge_name(CATALOGUE, action.members[0]!, action.members)} with ${name}, keeping the measurements it can. Shift+click or + Add adds it alongside.`;
            case "select_one":
                return `Several gauges are selected: select one to replace it with ${name}. Shift+click or + Add adds it alongside.`;
            case "replace_view":
                return `Click to replace ${action.gauges === 1 ? "the gauge" : `all ${String(action.gauges)} gauges`} on "${view.name}" with ${name}. Shift+click or + Add adds it alongside.`;
        }
    }

    /** Each card's tooltip, for the selection as it is now: redrawn on every render, unlike the
     * thumbnails. */
    #library_hints(): void {
        by_id("gauge_toolbox").querySelectorAll<HTMLButtonElement>(".gauge-template").forEach((button) => {
            button.title = this.#click_hint(button.dataset.gaugeName ?? "it");
        });
    }

    /** The note under the palette: what a type click does, and what the style and palette change. */
    #scope_note(selected: readonly GaugeInstance[]): string {
        const view = this.#view();
        const action = library_action(view, this.#state().selected_widget_ids, false);
        const gauge = selected.length === 0 ? "" : gauge_name(CATALOGUE, selected[0]!, selected);
        switch (action.action) {
            case "add":
                return "One gauge type per screen: a type fills the empty screen, and + Add (or Shift+click) adds more beside it. Style and palette apply to the gauges added next.";
            case "replace_gauge":
                return `A type replaces ${gauge}, keeping the measurements it can; + Add (or Shift+click) adds it beside the others. Style and palette restyle ${gauge}. Esc clears the selection.`;
            case "select_one":
                return "Style and palette restyle the selected gauges. Select one gauge to replace it, or press Esc to replace the whole screen; + Add (or Shift+click) adds beside them.";
            case "replace_view":
                return selected.length === 0
                    ? `One gauge type per screen: a type replaces every gauge in "${view.name}"; + Add (or Shift+click) adds it beside them. Style and palette restyle every gauge in "${view.name}" and the gauges added next.`
                    : `One gauge type per screen: a type replaces ${gauge}, the screen's only gauge; + Add (or Shift+click) adds it beside. Style and palette restyle ${gauge}. Esc clears the selection.`;
        }
    }

    /** `widgets` at rest (the preview's sample readings), drawn whole: a thumbnail. */
    thumbnail(widgets: readonly GaugeInstance[], style_of: (widget: GaugeInstance) => GaugeStyle | undefined, class_name: string, frame?: FaceFrame): SVGSVGElement {
        const preview = view_preview({ id: "thumbnail", name: "", widgets: [...widgets] }, DEFAULT_PREVIEW_CONTROL, [], baseline);
        return face_svg(widgets, preview, style_of, this.#host.panel(), class_name, frame);
    }

    /** A gauge type as the toolbox builds it, on the whole face. */
    #type_thumbnail(type: GaugeType, style: GaugeStyle): HTMLElement {
        const holder = element("span", "library-thumb");
        try {
            holder.appendChild(this.thumbnail(create_gauge(CONTEXT, this.#state().document, type, style, this.#host.panel()), () => style, "library-face"));
        } catch {
            holder.classList.add("kind-mark", `kind-${type.recipe[0]?.kind ?? "number"}`);
        }
        return holder;
    }

    /** One custom widget of `kind`, framed close: radial kinds on a round face, the others on a
     * rounded square. */
    #kind_thumbnail(kind: GaugeKind, style: GaugeStyle): HTMLElement {
        const holder = element("span", "library-thumb");
        const widget = create_custom_widget(CONTEXT, this.#state().document, kind, style, this.#host.panel());
        const { x, y, width, height } = widget.bounds;
        const side = Math.max(width, height) * 1.12;
        const frame: FaceFrame = {
            x: x + width / 2 - side / 2,
            y: y + height / 2 - side / 2,
            width: side,
            height: side,
            round: kind === "dial" || kind === "dual" || kind === "gforce"
        };
        holder.appendChild(this.thumbnail([widget], () => style, frame.round ? "library-face" : "library-face is-square", frame));
        return holder;
    }

    /** A style's own palettes, then every other style's under "From other styles". */
    #palette_options(gauge_style: string, selected: string): HTMLElement[] {
        const own = style_sheet_of(CONTEXT.styles, gauge_style);
        const own_group = element("optgroup", null);
        own_group.label = own.name;
        own_group.append(...own.palettes.map((palette) =>
            option(palette.palette_id, `${palette.name}${palette.light_face ? " (light)" : ""}`, palette.palette_id === selected)));
        const other_group = element("optgroup", null);
        other_group.label = "From other styles";
        other_group.append(...CONTEXT.styles.styles.filter((sheet) => sheet.style_id !== gauge_style).flatMap((sheet) =>
            sheet.palettes.map((palette) => option(palette.palette_id, `${palette.name} · ${sheet.name}`, palette.palette_id === selected))));
        return [own_group, other_group];
    }

    // --- counters -------------------------------------------------------------------------------

    /** The layout's and the screen's counters against their limits, for Properties. */
    counters(): HTMLElement {
        const document = this.#state().document;
        const bundle = bundle_counters(document, RULES.limits);
        const counters = view_counters(this.#view(), RULES.limits);
        const line = element("p", "counter-line");
        line.setAttribute("aria-label", "Counters");
        line.append(
            counter_text("Screens", bundle.views),
            counter_text("Styles", bundle.styles),
            counter_text("Components", counters.widgets),
            counter_text("Channels", counters.channels)
        );
        return line;
    }

    // --- block and warn -------------------------------------------------------------------------

    render_issues(): void {
        const document = this.#state().document;
        // The view on screen first, then the layout's own, then the other views'.
        const here = this.#state().selected_view_id;
        const rank = (issue: DesignIssue): number => issue.view_id === here ? 0 : issue.view_id === null ? 1 : 2;
        const issues = check_design(document, CONTEXT).sort((left, right) => rank(left) - rank(right));
        const known = new Set(issues.map((issue) => issue.message));
        const errors = validate_display_document(document, { signals: CONTEXT.signals }).issues
            .filter((issue) => issue.severity === "error" && !known.has(issue.message));
        const blocks = issues.filter((issue) => issue.severity === "block");
        const warnings = issues.filter((issue) => issue.severity === "warn");
        const banner = by_id("validation_banner");
        const symbol = banner.querySelector<HTMLElement>(".status-symbol")!;
        banner.classList.toggle("has-errors", blocks.length + errors.length > 0);
        banner.classList.toggle("has-warnings", blocks.length + errors.length === 0 && warnings.length > 0);
        symbol.textContent = blocks.length + errors.length > 0 ? "!" : warnings.length > 0 ? "△" : "✓";
        const text = by_id("validation_text");
        if (blocks.length > 0) {
            text.textContent = `${String(blocks.length)} blocked · ${String(warnings.length)} warning${warnings.length === 1 ? "" : "s"}: ${blocks[0]!.message}`;
        } else if (errors.length > 0) {
            text.textContent = `${String(errors.length)} to fix before compiling: ${errors[0]!.message}`;
        } else if (warnings.length > 0) {
            text.textContent = `Layout valid · ${String(warnings.length)} warning${warnings.length === 1 ? "" : "s"}`;
        } else {
            text.textContent = "Layout valid";
        }
        const toggle = by_id<HTMLButtonElement>("issues_toggle");
        const count = blocks.length + errors.length + warnings.length;
        const counted = by_id<HTMLButtonElement>("issues_count_button");
        by_id("issues_count_text").textContent = String(count);
        counted.classList.toggle("has-blocks", blocks.length + errors.length > 0);
        counted.classList.toggle("has-warnings", blocks.length + errors.length === 0 && warnings.length > 0);
        counted.setAttribute("aria-expanded", this.#issues_open ? "true" : "false");
        counted.setAttribute("aria-label", count === 0 ? "No issues" : `${String(count)} issue${count === 1 ? "" : "s"}: ${this.#issues_open ? "hide" : "show"} them`);
        counted.title = count === 0 ? "No issues" : `${String(blocks.length + errors.length)} blocked, ${String(warnings.length)} warning${warnings.length === 1 ? "" : "s"}`;
        toggle.hidden = count === 0;
        toggle.textContent = this.#issues_open ? "Hide" : `Show ${String(count)}`;
        toggle.setAttribute("aria-expanded", this.#issues_open ? "true" : "false");
        const list = by_id("issue_list");
        list.hidden = !this.#issues_open || count === 0;
        window.document.querySelector(".workspace")?.classList.toggle("issues-open", !list.hidden);
        const lines: IssueLine[] = [
            ...blocks.map((issue): IssueLine => ({ severity: "block", label: "Blocked", view_id: issue.view_id, widget_ids: issue.widget_ids, message: issue.message })),
            ...errors.map((issue): IssueLine => ({ severity: "block", label: "To fix", view_id: null, widget_ids: [], message: issue.message })),
            ...warnings.map((issue): IssueLine => ({ severity: "warn", label: "Warning", view_id: issue.view_id, widget_ids: issue.widget_ids, message: issue.message }))
        ];
        const views = new Map(document.views.map((view) => [view.id, view.name] as const));
        // Plain text: select it and copy it as any text. Only the row's own button selects the gauge,
        // so a drag across the text never changes the selection.
        list.replaceChildren(...lines.map((issue) => {
            const item = element("li", `issue-line issue-${issue.severity}`);
            const text = element("span", "issue-text");
            // Each issue names its gauges, and its view when it is not the one on screen.
            const subject = issue_subject(CATALOGUE, document, issue);
            const where = [issue.view_id !== null && issue.view_id !== here ? views.get(issue.view_id) ?? null : null, subject]
                .filter((part): part is string => part !== null).join(" · ");
            if (where !== "") {
                text.append(element("strong", "issue-subject", where), document_text(" "));
            }
            text.append(document_text(issue.message));
            item.append(element("span", "issue-severity", issue.label), text);
            if (issue.widget_ids.length > 0) {
                const select = element("button", "issue-select");
                select.type = "button";
                const names = issue_gauges(CATALOGUE, document, issue);
                const label = `Select ${names.length === 1 ? names[0]! : "these gauges"}`;
                select.title = label;
                select.setAttribute("aria-label", label);
                select.append(toolbar_icon(window.document, "select", 14));
                select.addEventListener("click", () => {
                    const session = this.#host.session();
                    if (issue.view_id !== null && issue.view_id !== this.#state().selected_view_id) {
                        session.select_view(issue.view_id);
                    }
                    session.select_widgets(this.expand_selection(this.#view(), issue.widget_ids));
                    this.#host.render();
                });
                item.append(select);
            }
            return item;
        }));
    }

    // --- the state control and the strip --------------------------------------------------------

    render_state_bar(): void {
        document.querySelectorAll<HTMLButtonElement>("[data-preview-mode]").forEach((button) => {
            button.setAttribute("aria-pressed", button.dataset.previewMode === this.#control.mode ? "true" : "false");
        });
        const slider = by_id<HTMLInputElement>("state_value");
        slider.min = String(SLIDER_RANGE.minimum);
        slider.max = String(SLIDER_RANGE.maximum);
        const position = this.#control.value.kind === "position" ? this.#control.value.position : 0.5;
        slider.value = String(position);
        slider.disabled = this.#control.mode !== "value";
        by_id("state_value_text").textContent = position < 0 ? "below min" : position > 1 ? "above max" : `${String(Math.round(position * 100))} %`;
        by_id<HTMLInputElement>("state_badge").checked = this.#control.degraded_badge;
        by_id<HTMLInputElement>("state_notice").checked = this.#control.built_in_notice;
        const selected = this.#selected();
        by_id("state_target").textContent = selected.length === 0 ? "Applies to the whole view" : `Applies to the ${String(selected.length)} selected`;
        const strip_button = by_id<HTMLButtonElement>("strip_button");
        strip_button.setAttribute("aria-pressed", this.#strip_open ? "true" : "false");
        strip_button.textContent = this.#strip_open ? "Hide state strip" : "State strip";
    }

    render_strip(): void {
        const strip = by_id("state_strip");
        strip.hidden = !this.#strip_open;
        window.document.querySelector(".workspace")?.classList.toggle("strip-open", this.#strip_open);
        if (!this.#strip_open) {
            return;
        }
        const state = this.#state();
        const view = this.#view();
        const panel = this.#host.panel();
        by_id("strip_title").textContent = `"${view.name}" in every state`;
        by_id("strip_frames").replaceChildren(...strip_frames(view).map(({ state: strip_state, preview }) => {
            const frame = element("figure", "strip-frame");
            const face = element("div", "strip-panel circle");
            // The same drawers as the canvas, the whole face as one drawing.
            face.appendChild(face_svg(view.widgets, preview, (widget) => this.#style_of(state.document, widget), panel, "strip-face"));
            frame.append(face, element("figcaption", null, strip_state.label));
            return frame;
        }));
    }

    // --- the inspector --------------------------------------------------------------------------

    /** Draws the inspector for the selection; false when it is not the designer's (several
     * widgets that are not one gauge, or none), so the window draws its own. */
    render_inspector(content: HTMLElement, title: HTMLElement, chip: HTMLElement): boolean {
        const selected = this.#selected();
        const view = this.#view();
        const first = selected[0];
        if (first === undefined) {
            return false;
        }
        const members = gauge_members(view, first);
        const one_gauge = first.type_group !== undefined && members.length === selected.length && members.every((member) => selected.some((item) => item.id === member.id));
        if (one_gauge) {
            this.#render_predefined(content, title, chip, members);
            return true;
        }
        if (selected.length === 1) {
            this.#render_custom(content, title, chip, first);
            return true;
        }
        return false;
    }

    #style_group(members: readonly GaugeInstance[]): HTMLElement {
        const document = this.#state().document;
        const section = group("Style and palette");
        const record = this.#style_of(document, members[0]!);
        if (record === undefined) {
            section.append(element("p", "designer-note", "This gauge names a style record the layout does not have."));
            return section;
        }
        const style_select = element("select", null);
        style_select.append(...CONTEXT.styles.styles.map((sheet) => option(sheet.style_id, sheet.name, sheet.style_id === record.gauge_style)));
        const palette_select = element("select", null);
        palette_select.append(...this.#palette_options(record.gauge_style, record.palette_id));
        // The same change as the library's: the selection's record, shared by every widget naming
        // it, so every one is redrawn. No widget field changes.
        style_select.addEventListener("change", () => {
            const gauge_style = style_select.value as GaugeStyleId;
            const keeps = style_sheet_of(CONTEXT.styles, gauge_style).palettes.some((palette) => palette.palette_id === record.palette_id);
            this.#restyle(gauge_style, keeps ? record.palette_id : default_palette_of(CONTEXT.styles, gauge_style));
        });
        palette_select.addEventListener("change", () => this.#restyle(record.gauge_style, palette_select.value));
        const users = document.views.flatMap((view) => view.widgets).filter((widget) => widget.style_id === record.id);
        const own = users.every((widget) => members.some((member) => member.id === widget.id));
        const share = element("p", "designer-note", own
            ? `Record "${record.name}" is this gauge's own.`
            : `Record "${record.name}" is shared by ${String(users.length)} widgets: a change redraws all of them.`);
        const only = element("button", "button quiet compact-button", "Apply to this gauge only");
        only.type = "button";
        only.disabled = own;
        only.title = "Gives this gauge a style record of its own. It counts against the 16.";
        only.addEventListener("click", () => {
            const copy: GaugeStyle = { ...record, colors: { ...record.colors }, id: next_free_id(document, `${record.gauge_style}-${record.palette_id}`) };
            const blocked = limit_block(document, { styles: [copy] }, RULES.limits);
            if (blocked !== null) {
                this.#host.notify(blocked);
                return;
            }
            this.#host.apply(this.#host.session().assign_style(copy, members.map((member) => member.id)), "This gauge has its own style record now");
        });
        section.append(field("Style", style_select), field("Palette", palette_select), share, only);
        return section;
    }

    #inactive_reason(widget: GaugeInstance): (name: string) => string | undefined {
        const record = this.#style_of(this.#state().document, widget);
        if (record === undefined) {
            return () => undefined;
        }
        const sheet = style_sheet_of(CONTEXT.styles, record.gauge_style).kinds[widget.kind];
        const inactive = new Set(inactive_fields(sheet, widget));
        return (name) => inactive.has(name) ? `Kept, and not drawn by ${style_sheet_of(CONTEXT.styles, record.gauge_style).name}.` : undefined;
    }

    /** One channel's measurement, then its unit and scale. A predefined gauge's fields that the
     * type fixes are shown read-only. */
    #channel_group(widget: GaugeInstance, index: number, title: string, predefined: boolean): HTMLElement {
        const view = this.#view();
        const channel = widget.channels[index]!;
        const section = group(title);
        const key = `${widget.id}:${String(index)}`;
        const inferred = channel_quantity(CATALOGUE, widget, index);
        const chosen = this.#quantity_choice.get(key);
        const quantity = (chosen === undefined ? undefined : CATALOGUE.quantities.find((candidate) => candidate.id === chosen &&
            candidate.dictionary_unit === channel.source_unit)) ?? inferred;
        const inactive = this.#inactive_reason(widget);

        // A custom channel may show any quantity of its kind's value type.
        if (!predefined && widget.kind !== "lamp") {
            const quantity_select = element("select", null);
            quantity_select.append(...quantities_for_kind(CATALOGUE, widget.kind).map((candidate) =>
                option(candidate.id, candidate.id.replaceAll("_", " "), candidate.id === quantity?.id)));
            quantity_select.addEventListener("change", () => {
                const next = CATALOGUE.quantities.find((candidate) => candidate.id === quantity_select.value)!;
                this.#quantity_choice.set(key, next.id);
                const choices = signal_choices(CATALOGUE, next, CONTEXT.signals);
                const signal = channel.source_unit === next.dictionary_unit
                    ? channel.signal_name
                    : choices.listed[0]?.name ?? choices.proposed[0] ?? "";
                this.#replace(apply_signal(CATALOGUE, view, widget.id, index, signal, next));
            });
            section.append(field("Quantity", quantity_select));
        } else if (predefined && widget.kind !== "lamp" && quantity !== undefined) {
            section.append(fixed_field("Quantity", quantity.id.replaceAll("_", " ")));
        }

        // The measurement.
        if (quantity !== undefined) {
            const choices = signal_choices(CATALOGUE, quantity, CONTEXT.signals);
            const signal_select = element("select", null);
            const listed = element("optgroup", null);
            listed.label = "In this dictionary";
            listed.append(...choices.listed.map((signal) => option(signal.name, `${signal.name} · ${signal.unit}`, signal.name === channel.signal_name)));
            const proposed = element("optgroup", null);
            proposed.label = "Not in this dictionary";
            proposed.append(...choices.proposed.map((name) => option(name, `${name} · shows unavailable`, name === channel.signal_name)));
            signal_select.append(listed);
            if (choices.proposed.length > 0) {
                signal_select.append(proposed);
            }
            if (![...choices.listed.map((signal) => signal.name), ...choices.proposed].includes(channel.signal_name)) {
                signal_select.prepend(option(channel.signal_name, channel.signal_name === "" ? "Choose a signal" : `${channel.signal_name} · not listed`, true));
            }
            signal_select.addEventListener("change", () => {
                this.#replace(apply_signal(CATALOGUE, view, widget.id, index, signal_select.value, quantity));
            });
            section.append(field("Measurement", signal_select, { mono: true }));
            if (choices.proposed.includes(channel.signal_name)) {
                section.append(element("p", "designer-note tone-text-warn",
                    "Not in this dictionary: the gauge shows unavailable until the dictionary carries it."));
            }
        }

        // The label.
        const update = (change: ChannelFieldUpdate): void => {
            this.#replace(apply_channel_fields(this.#view(), widget.id, index, change));
        };
        const label = element("input", null);
        label.type = "text";
        label.maxLength = RULES.limits.label_max_chars;
        label.value = channel.label;
        label.addEventListener("change", () => update({ label: label.value }));
        section.append(field("Label", label, { inactive: inactive("show_label") }));
        if (widget.kind === "lamp") {
            return section;
        }

        // The unit, hidden when the quantity has one; and a custom channel's preset.
        section.append(element("h4", "inspector-subheading", unit_step_shown(quantity) ? "Unit" : "Scale"));
        if (quantity !== undefined) {
            const preset = channel_preset(CATALOGUE, widget, index, quantity);
            const choose = (unit: GaugeChannel["unit"], next_preset: Preset | undefined): void => {
                if (unit === null) {
                    return;
                }
                const edited = edited_fields(CATALOGUE, widget, index);
                if (edited.length > 0 && !this.#host.confirm(
                    `Replace your edited ${edited.map((name) => FIELD_LABELS[name] ?? name).join(", ")} with the ${DISPLAY_UNIT_TEXT[unit] || unit} preset?`)) {
                    this.#host.render();
                    return;
                }
                this.#replace(apply_unit(view, widget.id, index, { quantity, unit, preset: next_preset }));
            };
            if (unit_step_shown(quantity)) {
                const unit_select = element("select", null);
                unit_select.append(...quantity.options.map((unit) =>
                    option(unit.unit, `${unit.text || unit.unit}${unit.note === null ? "" : ` · ${unit.note}`}`, unit.unit === channel.unit)));
                unit_select.addEventListener("change", () => choose(unit_select.value as GaugeChannel["unit"], preset));
                section.append(field("Unit", unit_select));
            }
            const presets = presets_for_quantity(CATALOGUE, quantity.id);
            if (!predefined && presets.length > 1) {
                const preset_select = element("select", null);
                preset_select.append(...presets.map((candidate) => option(candidate.id, candidate.id.replaceAll("_", " "), candidate.id === preset?.id)));
                preset_select.addEventListener("change", () => choose(channel.unit, presets.find((candidate) => candidate.id === preset_select.value)));
                section.append(field("Preset", preset_select));
            }
        }

        // The scale and thresholds; origin and target where the kind takes them, which a
        // predefined gauge keeps from its type.
        const grid = element("div", "bounds-grid");
        const shared_columns = widget.kind === "columns" && index > 0;
        for (const name of ["minimum", "maximum", "decimals", "dirty_epsilon"] as const) {
            const input = number_input(channel.scale[name], name === "decimals" ? "1" : "any");
            input.disabled = shared_columns;
            input.addEventListener("change", () => update({ scale: { [name]: Number(input.value) } }));
            grid.append(field(FIELD_LABELS[name]!, input, { mono: true }));
        }
        const optional = (name: "warn_lo" | "warn_hi" | "target" | "origin"): void => {
            const input = number_input(channel[name]);
            input.placeholder = "unset";
            input.addEventListener("change", () => update({ [name]: input.value.trim() === "" ? null : Number(input.value) }));
            grid.append(field(FIELD_LABELS[name]!, input, { mono: true, ...(inactive(name) === undefined ? {} : { inactive: inactive(name)! }) }));
        };
        if (takes_thresholds(widget.kind, index)) {
            optional("warn_lo");
            optional("warn_hi");
        }
        if (takes_origin_target(widget.kind)) {
            if (predefined) {
                for (const name of ["target", "origin"] as const) {
                    grid.append(fixed_field(FIELD_LABELS[name]!, channel[name] === null ? "unset" : String(channel[name]), { mono: true }));
                }
            } else {
                optional("target");
                optional("origin");
            }
        }
        section.append(grid);
        if (shared_columns) {
            section.append(element("p", "designer-note", "Columns share one unit and scale: set them on the first column."));
        }
        return section;
    }

    #render_predefined(content: HTMLElement, title: HTMLElement, chip: HTMLElement, members: readonly GaugeInstance[]): void {
        const first = members[0]!;
        const type = gauge_type_for(CATALOGUE, first);
        title.textContent = type?.name ?? "Predefined gauge";
        chip.textContent = "Predefined";
        chip.hidden = false;
        const intro = element("div", "designer-intro");
        intro.append(element("p", "designer-note", `${type?.purpose ?? ""} You choose its measurements, units, labels, scales and thresholds; its layout is the type's.`));
        const customise_button = element("button", "button quiet compact-button", "Customise");
        customise_button.type = "button";
        customise_button.addEventListener("click", () => {
            this.#replace(customise(members), "Customised · undo is the only way back");
        });
        intro.append(customise_button);
        const sections: HTMLElement[] = [intro, this.#style_group(members)];
        // One group per type channel, edited through the first widget that shows it.
        const shown = new Set<number>();
        const channels = members.reduce((sum, widget) => sum + new Set(widget.type_group!.type_channels).size, 0);
        for (const widget of members) {
            widget.type_group!.type_channels.forEach((type_channel, index) => {
                if (shown.has(type_channel)) {
                    return;
                }
                shown.add(type_channel);
                const role = type?.channels[type_channel]?.role ?? `channel ${String(type_channel + 1)}`;
                sections.push(this.#channel_group(widget, index, channels === 1 ? "Measurement" : `Measurement · ${role}`, true));
            });
        }
        sections.push(this.#fixed_group(members));
        content.replaceChildren(...sections);
    }

    /** A predefined gauge's geometry, flags and parts: shown, greyed, and changed only after
     * Customise (EDITOR_NOTES, "Two modes"). */
    #fixed_group(members: readonly GaugeInstance[]): HTMLElement {
        const section = group("Geometry and parts");
        section.classList.add("is-fixed-group");
        section.append(element("p", "designer-note fixed-note", FIXED_NOTE));
        const left = Math.min(...members.map((widget) => widget.bounds.x));
        const top = Math.min(...members.map((widget) => widget.bounds.y));
        const right = Math.max(...members.map((widget) => widget.bounds.x + widget.bounds.width));
        const bottom = Math.max(...members.map((widget) => widget.bounds.y + widget.bounds.height));
        const bounds = element("div", "bounds-grid");
        bounds.append(
            fixed_field("X", String(left), { mono: true }),
            fixed_field("Y", String(top), { mono: true }),
            fixed_field("Width", String(right - left), { mono: true }),
            fixed_field("Height", String(bottom - top), { mono: true })
        );
        section.append(bounds, element("p", "designer-note", "Drag the gauge to move it whole."));
        for (const widget of members) {
            const part = element("div", "fixed-part");
            const adjustable = RULES.adjustable_by_kind[widget.kind];
            const variant = adjustable["variant"] as { values?: number[]; meaning?: string } | undefined;
            // "0 = the full sweep, 1 = …": the variant's own words.
            const meaning = variant?.meaning?.split(", ").find((text) => text.startsWith(`${String(widget.variant)} =`));
            part.append(element("h4", "inspector-subheading", `${KIND_NAMES[widget.kind][0]} · ${widget_label(widget) || widget.id}`));
            if (members.length > 1) {
                part.append(fixed_field("Slot", `${String(widget.bounds.width)} × ${String(widget.bounds.height)} at ${String(widget.bounds.x)}, ${String(widget.bounds.y)}`, { mono: true }));
            }
            if (variant?.values !== undefined) {
                part.append(fixed_field("Variant", meaning ?? String(widget.variant)));
            }
            const flags = adjustable["flags"] as Record<string, boolean> | undefined;
            if (flags !== undefined) {
                const boxes = element("div", "flag-grid");
                for (const name of Object.keys(flags) as (keyof GaugeInstance["flags"])[]) {
                    const box = element("input", null);
                    box.type = "checkbox";
                    box.checked = widget.flags[name];
                    box.disabled = true;
                    box.tabIndex = -1;
                    const label = element("label", "toggle-field is-fixed");
                    label.title = FIXED_NOTE;
                    label.append(box, element("span", null, name.replace("show_", "").replaceAll("_", " ")));
                    boxes.append(label);
                }
                part.append(boxes);
            }
            section.append(part);
        }
        return section;
    }

    #render_custom(content: HTMLElement, title: HTMLElement, chip: HTMLElement, widget: GaugeInstance): void {
        title.textContent = widget_label(widget) || KIND_NAMES[widget.kind][0];
        chip.textContent = widget.kind;
        chip.hidden = false;
        const sections: HTMLElement[] = [];
        const type = gauge_type_for(CATALOGUE, widget);
        if (type !== undefined) {
            sections.push(element("p", "designer-note", `Customised from ${type.name}.`));
        }
        sections.push(this.#style_group([widget]));
        widget.channels.forEach((_, index) => {
            sections.push(this.#channel_group(widget, index, widget.channels.length === 1 ? "Measurement" : `Measurement · channel ${String(index + 1)}`, false));
        });
        sections.push(this.#widget_group(widget));
        if (widget.kind === "xy") {
            sections.push(this.#reference_run_group(widget));
        }
        content.replaceChildren(...sections);
    }

    /** What `adjustable_by_kind` lets a custom widget change, and its position and size. */
    #widget_group(widget: GaugeInstance): HTMLElement {
        const section = group("Widget");
        const adjustable = RULES.adjustable_by_kind[widget.kind];
        const inactive = this.#inactive_reason(widget);
        const update = (change: Parameters<EditorSession["update_widget"]>[1]): void => {
            this.#host.apply(this.#host.session().update_widget(widget.id, change));
        };
        const variant = adjustable["variant"] as { values?: number[]; meaning?: string } | undefined;
        if (variant?.values !== undefined) {
            const select = element("select", null);
            select.append(...variant.values.map((value) => option(String(value), `${String(value)}${variant.meaning === undefined ? "" : ` · ${variant.meaning.split(", ")[value] ?? ""}`}`, value === widget.variant)));
            select.addEventListener("change", () => update({ variant: Number(select.value) }));
            section.append(field("Variant", select, inactive("variant") === undefined ? {} : { inactive: inactive("variant")! }));
        }
        const param = adjustable["param"] as { meaning?: string; min?: number; max?: number } | undefined;
        if (param !== undefined) {
            const input = number_input(widget.param, "1");
            input.min = String(param.min ?? 0);
            input.max = String(param.max ?? 0);
            input.placeholder = "0 is the default";
            input.addEventListener("change", () => update({ param: Number(input.value) }));
            section.append(field(param.meaning === undefined ? "Setting" : param.meaning.charAt(0).toUpperCase() + param.meaning.slice(1), input, { mono: true }));
        }
        const flags = adjustable["flags"] as Record<string, boolean> | undefined;
        if (flags !== undefined) {
            const boxes = element("div", "flag-grid");
            for (const name of Object.keys(flags) as (keyof GaugeInstance["flags"])[]) {
                const box = element("input", null);
                box.type = "checkbox";
                box.checked = widget.flags[name];
                box.addEventListener("change", () => update({ flags: { [name]: box.checked } }));
                const label = element("label", `toggle-field${inactive(name) === undefined ? "" : " is-inactive"}`);
                label.title = inactive(name) ?? "";
                label.append(box, element("span", null, name.replace("show_", "").replaceAll("_", " ")));
                boxes.append(label);
            }
            section.append(boxes);
        }
        const bounds = element("div", "bounds-grid");
        for (const name of ["x", "y", "width", "height"] as const) {
            const input = number_input(widget.bounds[name], "1");
            input.addEventListener("change", () => update({ bounds: { [name]: Number(input.value) } }));
            bounds.append(field(name === "x" ? "X" : name === "y" ? "Y" : name.charAt(0).toUpperCase() + name.slice(1), input, { mono: true }));
        }
        section.append(bounds);
        return section;
    }

    // --- the xy reference run -------------------------------------------------------------------

    async #load_recordings(): Promise<void> {
        const api = this.#host.api();
        if (api === null) {
            this.#recordings = [];
            this.#recordings_note = "Recordings are read by the Console's main process.";
            return;
        }
        const result = await api.recording_list({});
        if (!result.ok) {
            this.#recordings = [];
            this.#recordings_note = result.error.code === "NO_PROJECT_OPEN"
                ? "Open a project: its recordings are the sessions a run is built from."
                : result.error.message;
        } else {
            this.#recordings = result.value.recordings.filter((recording) => recording.problem === null && !recording.recording_now);
            this.#recordings_note = this.#recordings.length === 0 ? "The project has no stopped recording yet. Record a pull in Live telemetry." : "";
        }
        this.#host.render();
    }

    async #series(recording_id: string, widget: GaugeInstance): Promise<SeriesSample[] | string> {
        const api = this.#host.api();
        const [x, y] = widget.channels;
        if (api === null || x === undefined || y === undefined) {
            return "Recordings are read by the Console's main process.";
        }
        const key = JSON.stringify([recording_id, x.signal_name, y.signal_name]);
        const cached = this.#series_cache.get(key);
        if (cached !== undefined) {
            return cached;
        }
        const result = await api.recording_series({ recording_id, signal_names: [x.signal_name, y.signal_name] });
        if (!result.ok) {
            return result.error.message;
        }
        if (result.value.missing_signals.length > 0) {
            return `The session has no ${result.value.missing_signals.join(" or ")}.`;
        }
        const samples = result.value.samples.map((sample) => ({ t_ms: sample.t_ms, x: sample.values[0] ?? null, y: sample.values[1] ?? null }));
        this.#series_cache.set(key, samples);
        return samples;
    }

    async #open_session(widget: GaugeInstance, recording_id: string): Promise<void> {
        const samples = await this.#series(recording_id, widget);
        if (typeof samples === "string") {
            this.#host.notify(samples);
            return;
        }
        const proposed = longest_rising_stretch(samples);
        const first = samples[0]?.t_ms ?? 0;
        const last = samples[samples.length - 1]?.t_ms ?? 0;
        this.#run_draft = { widget_id: widget.id, recording_id, samples, proposed, range: proposed ?? { start_ms: first, end_ms: last } };
        if (proposed === null) {
            this.#host.notify("The x signal never rises in this session: choose the range by hand.");
        }
        this.#host.render();
    }

    /** Rebuilds a stored run from its session after a unit or scale change; never converts it. */
    async #rebuild_run(widget: GaugeInstance): Promise<void> {
        const source = widget.reference_source;
        const [x, y] = widget.channels;
        if (source === undefined || x === undefined || y === undefined) {
            return;
        }
        const samples = await this.#series(source.recording_id, widget);
        const current = this.#view().widgets.find((candidate) => candidate.id === widget.id);
        if (current === undefined) {
            return;
        }
        const built = typeof samples === "string" ? null : build_reference_run(samples, source, x, y);
        if (built?.ok === true) {
            this.#host.apply(this.#host.session().replace_widgets([with_reference_run(current, built.points, source)]), "Reference run rebuilt from its session");
        } else {
            this.#host.apply(this.#host.session().replace_widgets([with_reference_run(current, [], undefined)]),
                `Reference run removed: ${typeof samples === "string" ? samples : built?.ok === false ? built.reason : "it could not be rebuilt"}`);
        }
    }

    #reference_run_group(widget: GaugeInstance): HTMLElement {
        const section = group("Reference run");
        const [x, y] = widget.channels;
        if (widget.reference_run.length > 0) {
            const source = widget.reference_source;
            section.append(element("p", "designer-note", source === undefined
                ? `${String(widget.reference_run.length)} points, from a file with no session to rebuild from.`
                : `${String(widget.reference_run.length)} points from ${source.recording_id}, ${(source.start_ms / 1000).toFixed(1)} to ${(source.end_ms / 1000).toFixed(1)} s. A unit or scale change rebuilds it from the session.`));
            const remove = element("button", "button quiet compact-button", "Remove run");
            remove.type = "button";
            remove.addEventListener("click", () => this.#replace([with_reference_run(widget, [], undefined)], "Reference run removed"));
            section.append(remove);
        } else {
            section.append(element("p", "designer-note", "No run: the widget draws no reference line."));
        }
        const open = this.#run_open_for === widget.id;
        const toggle = element("button", "button quiet compact-button", open ? "Close" : "Build from a session…");
        toggle.type = "button";
        toggle.addEventListener("click", () => {
            this.#run_open_for = open ? null : widget.id;
            this.#run_draft = null;
            if (!open && this.#recordings === null) {
                void this.#load_recordings();
            }
            this.#host.render();
        });
        section.append(toggle);
        if (!open || x === undefined || y === undefined) {
            return section;
        }
        if (this.#recordings === null) {
            section.append(element("p", "designer-note", "Reading the project's recordings…"));
            return section;
        }
        if (this.#recordings_note !== "") {
            section.append(element("p", "designer-note", this.#recordings_note));
        }
        if (this.#recordings.length > 0) {
            const select = element("select", null);
            const draft = this.#run_draft?.widget_id === widget.id ? this.#run_draft : null;
            select.append(option("", "Choose a session", draft === null), ...this.#recordings.map((recording) => option(
                recording.recording_id,
                `${recording.started_wall_utc ?? recording.recording_id} · ${recording.end === null ? "cut short" : `${(recording.end.duration_ms / 1000).toFixed(0)} s`}`,
                recording.recording_id === draft?.recording_id)));
            select.addEventListener("change", () => {
                if (select.value !== "") {
                    void this.#open_session(widget, select.value);
                }
            });
            section.append(field("Session", select));
            if (draft !== null) {
                section.append(...this.#draft_controls(widget, draft, x, y));
            }
        }
        return section;
    }

    #draft_controls(widget: GaugeInstance, draft: RunDraft, x: GaugeChannel, y: GaugeChannel): HTMLElement[] {
        const origin = draft.samples[0]?.t_ms ?? 0;
        const seconds = (ms: number): string => ((ms - origin) / 1000).toFixed(2);
        const grid = element("div", "bounds-grid");
        const start = number_input(Number(seconds(draft.range.start_ms)), "0.05");
        const end = number_input(Number(seconds(draft.range.end_ms)), "0.05");
        const adjust = (): void => {
            this.#run_draft = { ...draft, range: { start_ms: origin + Number(start.value) * 1000, end_ms: origin + Number(end.value) * 1000 } };
            this.#host.render();
        };
        start.addEventListener("change", adjust);
        end.addEventListener("change", adjust);
        grid.append(field("From (s)", start, { mono: true }), field("To (s)", end, { mono: true }));
        const nodes: HTMLElement[] = [];
        nodes.push(element("p", "designer-note", draft.proposed === null
            ? "x never rises in this session."
            : `Proposed: the longest rise of ${x.signal_name}, ${seconds(draft.proposed.start_ms)} to ${seconds(draft.proposed.end_ms)} s.`));
        nodes.push(grid);
        const built = build_reference_run(draft.samples, draft.range, x, y);
        nodes.push(element("p", `designer-note${built.ok ? "" : " tone-text-warn"}`, built.ok
            ? `${String(built.points.length)} points across ${x.signal_name}'s scale, ${String(x.scale.minimum)} to ${String(x.scale.maximum)} ${x.unit === null ? "" : DISPLAY_UNIT_TEXT[x.unit]}.`
            : built.reason));
        const store = element("button", "button primary compact-button", "Store the run");
        store.type = "button";
        store.disabled = !built.ok;
        store.addEventListener("click", () => {
            if (!built.ok) {
                return;
            }
            const source = { recording_id: draft.recording_id, start_ms: draft.range.start_ms, end_ms: draft.range.end_ms };
            if (this.#replace([with_reference_run(widget, built.points, source)], "Reference run stored")) {
                this.#run_open_for = null;
                this.#run_draft = null;
                this.#host.render();
            }
        });
        nodes.push(store);
        return nodes;
    }
}
