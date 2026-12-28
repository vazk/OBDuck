import {
    clone_display_document,
    clone_widget,
    type DisplayDocument,
    type DisplayView,
    type GaugeChannel,
    type GaugeInstance,
    type GaugeScale,
    type GaugeStyle,
    type PixelBounds,
    type WidgetFlags
} from "../domain/model";
import { get_display_profile } from "../domain/profiles";

export { clone_display_document } from "../domain/model";

export interface EditorSessionState {
    document: DisplayDocument;
    selected_view_id: string;
    selected_widget_ids: readonly string[];
    clipboard_widget_count: number;
    can_undo: boolean;
    can_redo: boolean;
}

/**
 * Asked before every edit is committed, with the document before and after it and what kind of
 * edit it is ("edit", "add", "style", "add_view", "delete_view"): null lets it through, a message
 * blocks it (the designer's block rules and limits). Undo and redo are not asked: they only return
 * to a document the session held.
 */
export type EditorGuard = (before: DisplayDocument, after: DisplayDocument, action: string) => string | null;

export interface EditorSessionOptions {
    grid_size_px?: number;
    paste_offset_px?: number;
    history_limit?: number;
    guard?: EditorGuard;
}

/** A change to one channel. A field left out keeps its value; an optional field set to null is
 * unset. */
export interface EditorChannelUpdate {
    label?: string;
    signal_name?: string;
    source_unit?: string;
    unit?: GaugeChannel["unit"];
    gain?: number;
    offset?: number;
    scale?: Partial<GaugeScale>;
    warn_lo?: number | null;
    warn_hi?: number | null;
    target?: number | null;
    origin?: number | null;
}

export interface EditorWidgetUpdate {
    style_id?: string;
    bounds?: Partial<PixelBounds>;
    variant?: number;
    param?: number;
    flags?: Partial<WidgetFlags>;
    /** Applied to channel `channel_index`, 0 when it is left out: the one channel of a dial,
     * number, bar or lamp. */
    channel?: EditorChannelUpdate;
    channel_index?: number;
}

export type EditorLayerTarget = "back" | "front";
export type EditorAlignment = "bottom" | "horizontal_center" | "left" | "right" | "top" | "vertical_center";
export type EditorDistributionAxis = "horizontal" | "vertical";

export interface EditorStyleUpdate {
    name?: string;
    gauge_style?: GaugeStyle["gauge_style"];
    palette_id?: string;
    font_id?: GaugeStyle["font_id"];
    light_face?: boolean;
    colors?: Partial<DisplayDocument["styles"][number]["colors"]>;
}

export type EditorEditResult =
    | { changed: true }
    /** The guard refused the edit; `message` names the rule or the limit. */
    | { changed: false; reason: "blocked"; message: string }
    | {
          changed: false;
          reason:
              | "bounds_invalid"
              | "channel_not_found"
              | "clipboard_empty"
              | "color_invalid"
              | "duplicate_view_id"
              | "duplicate_widget_id"
              | "last_view"
              | "no_change"
              | "no_selection"
              | "nothing_to_redo"
              | "nothing_to_undo"
              | "style_not_found"
              | "view_not_found"
              | "widget_not_found";
      };

interface HistorySnapshot {
    document: DisplayDocument;
    selected_view_id: string;
    selected_widget_ids: readonly string[];
}

const updated_channel = (channel: GaugeChannel, update: EditorChannelUpdate): GaugeChannel => {
    const { scale, ...fields } = update;
    const next: GaugeChannel = { ...channel, scale: { ...channel.scale, ...scale } };
    for (const [key, value] of Object.entries(fields) as [keyof typeof fields, unknown][]) {
        if (value !== undefined) {
            (next as unknown as Record<string, unknown>)[key] = value;
        }
    }
    return next;
};

const positive_integer = (value: number, name: string): number => {
    if (!Number.isInteger(value) || value <= 0) {
        throw new Error(`${name} must be a positive integer`);
    }
    return value;
};

const selected_widgets = (
    view: DisplayView,
    selected_widget_ids: readonly string[]
): readonly GaugeInstance[] => {
    const selected = new Set(selected_widget_ids);
    return view.widgets.filter((widget) => selected.has(widget.id));
};

const translate_bounds = (bounds: PixelBounds, delta_x: number, delta_y: number): PixelBounds => ({
    ...bounds,
    x: bounds.x + delta_x,
    y: bounds.y + delta_y
});

const movement_for_group = (
    widgets: readonly GaugeInstance[],
    requested_x: number,
    requested_y: number,
    panel_width: number,
    panel_height: number
): { delta_x: number; delta_y: number } => {
    const minimum_x = Math.min(...widgets.map((widget) => widget.bounds.x));
    const minimum_y = Math.min(...widgets.map((widget) => widget.bounds.y));
    const maximum_x = Math.max(...widgets.map((widget) => widget.bounds.x + widget.bounds.width));
    const maximum_y = Math.max(...widgets.map((widget) => widget.bounds.y + widget.bounds.height));

    return {
        delta_x: Math.max(-minimum_x, Math.min(requested_x, panel_width - maximum_x)),
        delta_y: Math.max(-minimum_y, Math.min(requested_y, panel_height - maximum_y))
    };
};

const bounds_fit_panel = (
    bounds: PixelBounds,
    panel_width: number,
    panel_height: number
): boolean =>
    Number.isInteger(bounds.x) &&
    Number.isInteger(bounds.y) &&
    Number.isInteger(bounds.width) &&
    Number.isInteger(bounds.height) &&
    bounds.x >= 0 &&
    bounds.y >= 0 &&
    bounds.width > 0 &&
    bounds.height > 0 &&
    bounds.x + bounds.width <= panel_width &&
    bounds.y + bounds.height <= panel_height;

/**
 * Framework-independent editor mechanics. This class deliberately knows nothing about DOM,
 * Canvas, Electron, USB, or visual styling; the Phase 3 UI can drive it from any renderer.
 */
export class EditorSession {
    #document: DisplayDocument;
    #selected_view_id: string;
    #selected_widget_ids: string[] = [];
    #clipboard: GaugeInstance[] = [];
    #undo: HistorySnapshot[] = [];
    #redo: HistorySnapshot[] = [];
    #copy_sequence = 0;
    readonly #grid_size_px: number;
    readonly #paste_offset_px: number;
    readonly #history_limit: number;
    readonly #guard: EditorGuard | undefined;

    constructor(document: DisplayDocument, options: EditorSessionOptions = {}) {
        this.#guard = options.guard;
        this.#document = clone_display_document(document);
        this.#selected_view_id = document.default_view_id;
        this.#grid_size_px = positive_integer(options.grid_size_px ?? 8, "grid_size_px");
        this.#paste_offset_px = positive_integer(options.paste_offset_px ?? 12, "paste_offset_px");
        this.#history_limit = positive_integer(options.history_limit ?? 100, "history_limit");

        if (this.#view(this.#selected_view_id) === undefined) {
            throw new Error(`default view '${this.#selected_view_id}' does not exist`);
        }
        if (get_display_profile(document.display_profile_id) === undefined) {
            throw new Error(`display profile '${document.display_profile_id}' does not exist`);
        }
    }

    state(): EditorSessionState {
        return {
            document: clone_display_document(this.#document),
            selected_view_id: this.#selected_view_id,
            selected_widget_ids: [...this.#selected_widget_ids],
            clipboard_widget_count: this.#clipboard.length,
            can_undo: this.#undo.length > 0,
            can_redo: this.#redo.length > 0
        };
    }

    select_view(view_id: string): EditorEditResult {
        if (this.#view(view_id) === undefined) {
            return { changed: false, reason: "view_not_found" };
        }
        if (view_id === this.#selected_view_id && this.#selected_widget_ids.length === 0) {
            return { changed: false, reason: "no_change" };
        }
        this.#selected_view_id = view_id;
        this.#selected_widget_ids = [];
        return { changed: true };
    }

    select_widgets(widget_ids: readonly string[]): void {
        const view = this.#required_view();
        const requested = new Set(widget_ids);
        this.#selected_widget_ids = view.widgets
            .filter((widget) => requested.has(widget.id))
            .map((widget) => widget.id);
    }

    rename_document(name: string): EditorEditResult {
        if (name === this.#document.name) {
            return { changed: false, reason: "no_change" };
        }
        return this.#commit({ ...this.#document, name }, this.#selected_widget_ids);
    }

    add_widget(widget: GaugeInstance): EditorEditResult {
        const view = this.#required_view();
        if (this.#document.views.some((candidate) => candidate.widgets.some((item) => item.id === widget.id))) {
            return { changed: false, reason: "duplicate_widget_id" };
        }
        const profile = this.#required_profile();
        if (!bounds_fit_panel(widget.bounds, profile.width_px, profile.height_px)) {
            return { changed: false, reason: "bounds_invalid" };
        }

        const next_view: DisplayView = { ...view, widgets: [...view.widgets, clone_widget(widget)] };
        return this.#commit(this.#replace_view(next_view), [widget.id], "add");
    }

    update_widget(widget_id: string, update: EditorWidgetUpdate): EditorEditResult {
        const view = this.#required_view();
        const current = view.widgets.find((widget) => widget.id === widget_id);
        if (current === undefined) {
            return { changed: false, reason: "widget_not_found" };
        }

        const channel_index = update.channel_index ?? 0;
        if (update.channel !== undefined && current.channels[channel_index] === undefined) {
            return { changed: false, reason: "channel_not_found" };
        }
        const channel_update = update.channel;
        const next: GaugeInstance = {
            ...clone_widget(current),
            ...(update.style_id === undefined ? {} : { style_id: update.style_id }),
            ...(update.variant === undefined ? {} : { variant: update.variant }),
            ...(update.param === undefined ? {} : { param: update.param }),
            flags: { ...current.flags, ...update.flags },
            bounds: { ...current.bounds, ...update.bounds },
            channels: current.channels.map((channel, index) =>
                index === channel_index && channel_update !== undefined
                    ? updated_channel(channel, channel_update)
                    : { ...channel, scale: { ...channel.scale } })
        };
        const profile = this.#required_profile();
        if (!bounds_fit_panel(next.bounds, profile.width_px, profile.height_px)) {
            return { changed: false, reason: "bounds_invalid" };
        }
        if (JSON.stringify(next) === JSON.stringify(current)) {
            return { changed: false, reason: "no_change" };
        }

        const next_view: DisplayView = {
            ...view,
            widgets: view.widgets.map((widget) => widget.id === widget_id ? next : clone_widget(widget))
        };
        return this.#commit(this.#replace_view(next_view), this.#selected_widget_ids);
    }

    update_style(style_id: string, update: EditorStyleUpdate): EditorEditResult {
        const current = this.#document.styles.find((style) => style.id === style_id);
        if (current === undefined) {
            return { changed: false, reason: "style_not_found" };
        }
        const colors = { ...current.colors, ...update.colors };
        if (Object.values(colors).some((color) => !Number.isInteger(color) || color < 0 || color > 0xffffff)) {
            return { changed: false, reason: "color_invalid" };
        }
        const next: GaugeStyle = {
            ...current,
            ...(update.name === undefined ? {} : { name: update.name }),
            ...(update.gauge_style === undefined ? {} : { gauge_style: update.gauge_style }),
            ...(update.palette_id === undefined ? {} : { palette_id: update.palette_id }),
            ...(update.font_id === undefined ? {} : { font_id: update.font_id }),
            ...(update.light_face === undefined ? {} : { light_face: update.light_face }),
            colors
        };
        if (JSON.stringify(next) === JSON.stringify(current)) {
            return { changed: false, reason: "no_change" };
        }
        // A style record is shared: every widget that names it is redrawn (EDITOR_NOTES).
        return this.#commit({
            ...this.#document,
            styles: this.#document.styles.map((style) => style.id === style_id ? next : style)
        }, this.#selected_widget_ids, "style");
    }

    /**
     * Points widgets of the current view at `record`, adding it when the document has no record of
     * its ID: "Apply to this gauge only" (EDITOR_NOTES). No other widget field changes.
     */
    assign_style(record: GaugeStyle, widget_ids: readonly string[]): EditorEditResult {
        const view = this.#required_view();
        const targets = new Set(widget_ids);
        if (!view.widgets.some((widget) => targets.has(widget.id))) {
            return { changed: false, reason: "widget_not_found" };
        }
        const existing = this.#document.styles.find((style) => style.id === record.id);
        if (existing !== undefined && JSON.stringify(existing) !== JSON.stringify(record)) {
            return { changed: false, reason: "style_not_found" };
        }
        const widgets = view.widgets.map((widget) =>
            targets.has(widget.id) ? { ...clone_widget(widget), style_id: record.id } : clone_widget(widget));
        if (existing !== undefined && widgets.every((widget, index) => widget.style_id === view.widgets[index]?.style_id)) {
            return { changed: false, reason: "no_change" };
        }
        const document = this.#replace_view({ ...view, widgets });
        return this.#commit({
            ...document,
            styles: existing === undefined ? [...document.styles, { ...record, colors: { ...record.colors } }] : document.styles
        }, this.#selected_widget_ids, "style");
    }

    /** Adds several widgets in one step, as a predefined gauge's recipe does, and selects them,
     * with the style records they need that the document does not have yet. */
    add_widgets(widgets: readonly GaugeInstance[], new_styles: readonly GaugeStyle[] = []): EditorEditResult {
        if (widgets.length === 0) {
            return { changed: false, reason: "no_change" };
        }
        const view = this.#required_view();
        const existing = new Set(this.#document.views.flatMap((candidate) => candidate.widgets.map((item) => item.id)));
        const fresh = new Set<string>();
        for (const widget of widgets) {
            if (existing.has(widget.id) || fresh.has(widget.id)) {
                return { changed: false, reason: "duplicate_widget_id" };
            }
            fresh.add(widget.id);
        }
        const profile = this.#required_profile();
        if (widgets.some((widget) => !bounds_fit_panel(widget.bounds, profile.width_px, profile.height_px))) {
            return { changed: false, reason: "bounds_invalid" };
        }
        const next_view: DisplayView = { ...view, widgets: [...view.widgets, ...widgets.map(clone_widget)] };
        const document = this.#replace_view(next_view);
        const known = new Set(document.styles.map((style) => style.id));
        const styles = [...document.styles, ...new_styles.filter((style) => !known.has(style.id)).map((style) => ({ ...style, colors: { ...style.colors } }))];
        return this.#commit({ ...document, styles }, widgets.map((widget) => widget.id), "add");
    }

    /**
     * Swaps widgets of the current view for others in one step, and selects the new ones: a gauge
     * type clicked with a gauge selected replaces it (EDITOR_NOTES, "The basic flow"). The new
     * widgets take the layer of the first one removed. Undo brings the old ones back.
     */
    swap_widgets(removed_ids: readonly string[], widgets: readonly GaugeInstance[], new_styles: readonly GaugeStyle[] = []): EditorEditResult {
        const view = this.#required_view();
        const removed = new Set(removed_ids);
        if (removed.size === 0 || [...removed].some((id) => !view.widgets.some((widget) => widget.id === id))) {
            return { changed: false, reason: "widget_not_found" };
        }
        if (widgets.length === 0) {
            return { changed: false, reason: "no_change" };
        }
        const kept = new Set(this.#document.views.flatMap((candidate) => candidate.widgets.map((item) => item.id)).filter((id) => !removed.has(id)));
        const fresh = new Set<string>();
        for (const widget of widgets) {
            if (kept.has(widget.id) || fresh.has(widget.id)) {
                return { changed: false, reason: "duplicate_widget_id" };
            }
            fresh.add(widget.id);
        }
        const profile = this.#required_profile();
        if (widgets.some((widget) => !bounds_fit_panel(widget.bounds, profile.width_px, profile.height_px))) {
            return { changed: false, reason: "bounds_invalid" };
        }
        const at = view.widgets.findIndex((widget) => removed.has(widget.id));
        const remaining = view.widgets.filter((widget) => !removed.has(widget.id)).map(clone_widget);
        const before_count = view.widgets.slice(0, at).filter((widget) => !removed.has(widget.id)).length;
        const next_widgets = [...remaining.slice(0, before_count), ...widgets.map(clone_widget), ...remaining.slice(before_count)];
        const document = this.#replace_view({ ...view, widgets: next_widgets });
        const known = new Set(document.styles.map((style) => style.id));
        const styles = [...document.styles, ...new_styles.filter((style) => !known.has(style.id)).map((style) => ({ ...style, colors: { ...style.colors } }))];
        return this.#commit({ ...document, styles }, widgets.map((widget) => widget.id), "replace");
    }

    /**
     * Restyles in one step: each update is applied to its record, as `update_style` does, and then
     * `assign` points widgets of the current view at a record, adding it when the document has no
     * record of its ID. The left panel's style and palette with nothing selected restyle a whole
     * view this way (EDITOR_NOTES, "Changing the style or palette").
     */
    restyle(updates: readonly { style_id: string; update: EditorStyleUpdate }[], assign: { record: GaugeStyle; widget_ids: readonly string[] } | null = null): EditorEditResult {
        let styles = this.#document.styles.map((style) => ({ ...style, colors: { ...style.colors } }));
        for (const { style_id, update } of updates) {
            const current = styles.find((style) => style.id === style_id);
            if (current === undefined) {
                return { changed: false, reason: "style_not_found" };
            }
            const colors = { ...current.colors, ...update.colors };
            if (Object.values(colors).some((color) => !Number.isInteger(color) || color < 0 || color > 0xffffff)) {
                return { changed: false, reason: "color_invalid" };
            }
            const next: GaugeStyle = {
                ...current,
                ...(update.name === undefined ? {} : { name: update.name }),
                ...(update.gauge_style === undefined ? {} : { gauge_style: update.gauge_style }),
                ...(update.palette_id === undefined ? {} : { palette_id: update.palette_id }),
                ...(update.font_id === undefined ? {} : { font_id: update.font_id }),
                ...(update.light_face === undefined ? {} : { light_face: update.light_face }),
                colors
            };
            styles = styles.map((style) => style.id === style_id ? next : style);
        }
        let document: DisplayDocument = { ...this.#document, styles };
        if (assign !== null && assign.widget_ids.length > 0) {
            const existing = styles.find((style) => style.id === assign.record.id);
            if (existing !== undefined && JSON.stringify(existing) !== JSON.stringify(assign.record)) {
                return { changed: false, reason: "style_not_found" };
            }
            const view = this.#required_view();
            const targets = new Set(assign.widget_ids);
            const widgets = view.widgets.map((widget) => targets.has(widget.id) ? { ...clone_widget(widget), style_id: assign.record.id } : clone_widget(widget));
            const views = document.views.map((candidate) => candidate.id === view.id ? { ...view, widgets } : candidate);
            document = {
                ...document,
                views,
                styles: existing === undefined ? [...styles, { ...assign.record, colors: { ...assign.record.colors } }] : styles
            };
        }
        if (JSON.stringify(document) === JSON.stringify(this.#document)) {
            return { changed: false, reason: "no_change" };
        }
        return this.#commit(document, this.#selected_widget_ids, "style");
    }

    /**
     * Replaces widgets of the current view by ID, in one step: what the designer's flow computes
     * (a unit written to every channel that shows a type channel, Customise, a reference run).
     */
    replace_widgets(replacements: readonly GaugeInstance[], action = "edit"): EditorEditResult {
        const view = this.#required_view();
        const by_id = new Map(replacements.map((widget) => [widget.id, widget] as const));
        if ([...by_id.keys()].some((id) => !view.widgets.some((widget) => widget.id === id))) {
            return { changed: false, reason: "widget_not_found" };
        }
        const profile = this.#required_profile();
        if (replacements.some((widget) => !bounds_fit_panel(widget.bounds, profile.width_px, profile.height_px))) {
            return { changed: false, reason: "bounds_invalid" };
        }
        const widgets = view.widgets.map((widget) => clone_widget(by_id.get(widget.id) ?? widget));
        if (JSON.stringify(widgets) === JSON.stringify(view.widgets)) {
            return { changed: false, reason: "no_change" };
        }
        return this.#commit(this.#replace_view({ ...view, widgets }), this.#selected_widget_ids, action);
    }

    /** Adds an empty view after the others and selects it. */
    add_view(view_id: string, name: string): EditorEditResult {
        if (this.#view(view_id) !== undefined) {
            return { changed: false, reason: "duplicate_view_id" };
        }
        const document = { ...this.#document, views: [...this.#document.views, { id: view_id, name, widgets: [] }] };
        const result = this.#commit(document, [], "add_view");
        if (result.changed) {
            this.#selected_view_id = view_id;
        }
        return result;
    }

    /** Removes a view; the layout keeps at least one, and the default moves to the first. */
    delete_view(view_id: string): EditorEditResult {
        if (this.#view(view_id) === undefined) {
            return { changed: false, reason: "view_not_found" };
        }
        if (this.#document.views.length === 1) {
            return { changed: false, reason: "last_view" };
        }
        const views = this.#document.views.filter((view) => view.id !== view_id);
        const default_view_id = this.#document.default_view_id === view_id ? views[0]!.id : this.#document.default_view_id;
        const result = this.#commit({ ...this.#document, views, default_view_id }, [], "delete_view");
        if (result.changed && this.#selected_view_id === view_id) {
            this.#selected_view_id = default_view_id;
        }
        return result;
    }

    rename_view(view_id: string, name: string): EditorEditResult {
        const view = this.#view(view_id);
        if (view === undefined) {
            return { changed: false, reason: "view_not_found" };
        }
        if (view.name === name) {
            return { changed: false, reason: "no_change" };
        }
        return this.#commit({
            ...this.#document,
            views: this.#document.views.map((candidate) => candidate.id === view_id ? { ...candidate, name } : candidate)
        }, this.#selected_widget_ids);
    }

    align_selection(alignment: EditorAlignment): EditorEditResult {
        const view = this.#required_view();
        const widgets = selected_widgets(view, this.#selected_widget_ids);
        if (widgets.length < 2) {
            return { changed: false, reason: "no_selection" };
        }
        const left = Math.min(...widgets.map((widget) => widget.bounds.x));
        const top = Math.min(...widgets.map((widget) => widget.bounds.y));
        const right = Math.max(...widgets.map((widget) => widget.bounds.x + widget.bounds.width));
        const bottom = Math.max(...widgets.map((widget) => widget.bounds.y + widget.bounds.height));
        const horizontal_center = (left + right) / 2;
        const vertical_center = (top + bottom) / 2;
        const selected = new Set(this.#selected_widget_ids);
        const next_widgets = view.widgets.map((widget) => {
            if (!selected.has(widget.id)) {
                return clone_widget(widget);
            }
            const x = alignment === "left"
                ? left
                : alignment === "right"
                    ? right - widget.bounds.width
                    : alignment === "horizontal_center"
                        ? Math.round(horizontal_center - widget.bounds.width / 2)
                        : widget.bounds.x;
            const y = alignment === "top"
                ? top
                : alignment === "bottom"
                    ? bottom - widget.bounds.height
                    : alignment === "vertical_center"
                        ? Math.round(vertical_center - widget.bounds.height / 2)
                        : widget.bounds.y;
            return { ...clone_widget(widget), bounds: { ...widget.bounds, x, y } };
        });
        if (next_widgets.every((widget, index) => JSON.stringify(widget.bounds) === JSON.stringify(view.widgets[index]?.bounds))) {
            return { changed: false, reason: "no_change" };
        }
        return this.#commit(this.#replace_view({ ...view, widgets: next_widgets }), this.#selected_widget_ids);
    }

    distribute_selection(axis: EditorDistributionAxis): EditorEditResult {
        const view = this.#required_view();
        const widgets = [...selected_widgets(view, this.#selected_widget_ids)];
        if (widgets.length < 3) {
            return { changed: false, reason: "no_change" };
        }
        const horizontal = axis === "horizontal";
        widgets.sort((left, right) => horizontal
            ? left.bounds.x - right.bounds.x
            : left.bounds.y - right.bounds.y);
        const first = widgets[0]!;
        const last = widgets[widgets.length - 1]!;
        const start = horizontal ? first.bounds.x : first.bounds.y;
        const end = horizontal
            ? last.bounds.x + last.bounds.width
            : last.bounds.y + last.bounds.height;
        const occupied = widgets.reduce((sum, widget) =>
            sum + (horizontal ? widget.bounds.width : widget.bounds.height), 0);
        const gap = (end - start - occupied) / (widgets.length - 1);
        let cursor = start;
        const replacement_by_id = new Map<string, GaugeInstance>();
        widgets.forEach((widget) => {
            const bounds = horizontal
                ? { ...widget.bounds, x: Math.round(cursor) }
                : { ...widget.bounds, y: Math.round(cursor) };
            replacement_by_id.set(widget.id, { ...clone_widget(widget), bounds });
            cursor += (horizontal ? widget.bounds.width : widget.bounds.height) + gap;
        });
        const next_widgets = view.widgets.map((widget) => replacement_by_id.get(widget.id) ?? clone_widget(widget));
        if (next_widgets.every((widget, index) => JSON.stringify(widget.bounds) === JSON.stringify(view.widgets[index]?.bounds))) {
            return { changed: false, reason: "no_change" };
        }
        return this.#commit(this.#replace_view({ ...view, widgets: next_widgets }), this.#selected_widget_ids);
    }

    reorder_selection(target: EditorLayerTarget): EditorEditResult {
        const view = this.#required_view();
        if (this.#selected_widget_ids.length === 0) {
            return { changed: false, reason: "no_selection" };
        }
        const selected_ids = new Set(this.#selected_widget_ids);
        const selected = view.widgets.filter((widget) => selected_ids.has(widget.id)).map(clone_widget);
        const unselected = view.widgets.filter((widget) => !selected_ids.has(widget.id)).map(clone_widget);
        const widgets = target === "front" ? [...unselected, ...selected] : [...selected, ...unselected];
        if (widgets.every((widget, index) => widget.id === view.widgets[index]?.id)) {
            return { changed: false, reason: "no_change" };
        }

        return this.#commit(this.#replace_view({ ...view, widgets }), this.#selected_widget_ids);
    }

    move_selection(delta_x: number, delta_y: number, snap_to_grid = true): EditorEditResult {
        const view = this.#required_view();
        const widgets = selected_widgets(view, this.#selected_widget_ids);
        if (widgets.length === 0) {
            return { changed: false, reason: "no_selection" };
        }

        let requested_x = Math.trunc(delta_x);
        let requested_y = Math.trunc(delta_y);
        if (snap_to_grid) {
            const minimum_x = Math.min(...widgets.map((widget) => widget.bounds.x));
            const minimum_y = Math.min(...widgets.map((widget) => widget.bounds.y));
            requested_x = Math.round((minimum_x + requested_x) / this.#grid_size_px) * this.#grid_size_px - minimum_x;
            requested_y = Math.round((minimum_y + requested_y) / this.#grid_size_px) * this.#grid_size_px - minimum_y;
        }

        const profile = this.#required_profile();
        const movement = movement_for_group(
            widgets,
            requested_x,
            requested_y,
            profile.width_px,
            profile.height_px
        );
        if (movement.delta_x === 0 && movement.delta_y === 0) {
            return { changed: false, reason: "no_change" };
        }

        const selected = new Set(this.#selected_widget_ids);
        const next_view: DisplayView = {
            ...view,
            widgets: view.widgets.map((widget) =>
                selected.has(widget.id)
                    ? { ...clone_widget(widget), bounds: translate_bounds(widget.bounds, movement.delta_x, movement.delta_y) }
                    : clone_widget(widget)
            )
        };
        return this.#commit(this.#replace_view(next_view), this.#selected_widget_ids);
    }

    delete_selection(): EditorEditResult {
        const view = this.#required_view();
        if (this.#selected_widget_ids.length === 0) {
            return { changed: false, reason: "no_selection" };
        }
        const selected = new Set(this.#selected_widget_ids);
        const next_view: DisplayView = {
            ...view,
            widgets: view.widgets.filter((widget) => !selected.has(widget.id)).map(clone_widget)
        };
        return this.#commit(this.#replace_view(next_view), []);
    }

    copy_selection(): number {
        this.#clipboard = selected_widgets(this.#required_view(), this.#selected_widget_ids).map(clone_widget);
        return this.#clipboard.length;
    }

    paste(): EditorEditResult {
        if (this.#clipboard.length === 0) {
            return { changed: false, reason: "clipboard_empty" };
        }
        const view = this.#required_view();
        const profile = this.#required_profile();
        const movement = movement_for_group(
            this.#clipboard,
            this.#paste_offset_px,
            this.#paste_offset_px,
            profile.width_px,
            profile.height_px
        );
        // A pasted predefined gauge is a gauge of its own: its widgets share a new group ID.
        const group_ids = new Map<string, string>();
        const pasted = this.#clipboard.map((widget) => {
            const group = widget.type_group;
            if (group !== undefined && !group_ids.has(group.id)) {
                group_ids.set(group.id, this.#next_copy_id(group.id));
            }
            return {
                ...clone_widget(widget),
                id: this.#next_copy_id(widget.id),
                bounds: translate_bounds(widget.bounds, movement.delta_x, movement.delta_y),
                ...(group === undefined ? {} : { type_group: { id: group_ids.get(group.id)!, type_channels: [...group.type_channels] } })
            };
        });
        const next_view: DisplayView = { ...view, widgets: [...view.widgets.map(clone_widget), ...pasted] };
        return this.#commit(this.#replace_view(next_view), pasted.map((widget) => widget.id));
    }

    undo(): EditorEditResult {
        const previous = this.#undo.pop();
        if (previous === undefined) {
            return { changed: false, reason: "nothing_to_undo" };
        }
        this.#redo.push(this.#snapshot());
        this.#restore(previous);
        return { changed: true };
    }

    redo(): EditorEditResult {
        const next = this.#redo.pop();
        if (next === undefined) {
            return { changed: false, reason: "nothing_to_redo" };
        }
        this.#undo.push(this.#snapshot());
        this.#restore(next);
        return { changed: true };
    }

    #view(view_id: string): DisplayView | undefined {
        return this.#document.views.find((view) => view.id === view_id);
    }

    #required_view(): DisplayView {
        return this.#view(this.#selected_view_id)!;
    }

    #required_profile() {
        return get_display_profile(this.#document.display_profile_id)!;
    }

    #replace_view(replacement: DisplayView): DisplayDocument {
        return {
            ...this.#document,
            views: this.#document.views.map((view) =>
                view.id === replacement.id
                    ? { ...replacement, widgets: replacement.widgets.map(clone_widget) }
                    : { ...view, widgets: view.widgets.map(clone_widget) }
            )
        };
    }

    #commit(document: DisplayDocument, selected_widget_ids: readonly string[], action = "edit"): EditorEditResult {
        const blocked = this.#guard?.(this.#document, document, action) ?? null;
        if (blocked !== null) {
            return { changed: false, reason: "blocked", message: blocked };
        }
        this.#undo.push(this.#snapshot());
        if (this.#undo.length > this.#history_limit) {
            this.#undo.shift();
        }
        this.#redo = [];
        this.#document = clone_display_document(document);
        this.#selected_widget_ids = [...selected_widget_ids];
        return { changed: true };
    }

    #snapshot(): HistorySnapshot {
        return {
            document: clone_display_document(this.#document),
            selected_view_id: this.#selected_view_id,
            selected_widget_ids: [...this.#selected_widget_ids]
        };
    }

    #restore(snapshot: HistorySnapshot): void {
        this.#document = clone_display_document(snapshot.document);
        this.#selected_view_id = snapshot.selected_view_id;
        this.#selected_widget_ids = [...snapshot.selected_widget_ids];
    }

    #next_copy_id(source_id: string): string {
        const existing = new Set(
            this.#document.views.flatMap((view) => view.widgets.map((widget) => widget.id))
        );
        while (true) {
            this.#copy_sequence += 1;
            const candidate = `${source_id}-copy-${String(this.#copy_sequence)}`;
            if (!existing.has(candidate)) {
                return candidate;
            }
        }
    }
}
