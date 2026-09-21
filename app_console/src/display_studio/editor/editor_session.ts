import type {
    DisplayDocument,
    DisplayView,
    GaugeInstance,
    PixelBounds
} from "../domain/model";
import { get_display_profile } from "../domain/profiles";

export interface EditorSessionState {
    document: DisplayDocument;
    selected_view_id: string;
    selected_widget_ids: readonly string[];
    clipboard_widget_count: number;
    can_undo: boolean;
    can_redo: boolean;
}

export interface EditorSessionOptions {
    grid_size_px?: number;
    paste_offset_px?: number;
    history_limit?: number;
}

export type EditorEditResult =
    | { changed: true }
    | {
          changed: false;
          reason:
              | "bounds_invalid"
              | "clipboard_empty"
              | "duplicate_widget_id"
              | "no_change"
              | "no_selection"
              | "nothing_to_redo"
              | "nothing_to_undo"
              | "view_not_found";
      };

interface HistorySnapshot {
    document: DisplayDocument;
    selected_view_id: string;
    selected_widget_ids: readonly string[];
}

const clone_widget = (widget: GaugeInstance): GaugeInstance => ({
    ...widget,
    signal: { ...widget.signal },
    scale: { ...widget.scale },
    bounds: { ...widget.bounds }
});

export const clone_display_document = (document: DisplayDocument): DisplayDocument => ({
    ...document,
    styles: document.styles.map((style) => ({
        ...style,
        colors: { ...style.colors }
    })),
    views: document.views.map((view) => ({
        ...view,
        widgets: view.widgets.map(clone_widget)
    }))
});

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

    constructor(document: DisplayDocument, options: EditorSessionOptions = {}) {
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
        this.#commit(this.#replace_view(next_view), [widget.id]);
        return { changed: true };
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
        this.#commit(this.#replace_view(next_view), this.#selected_widget_ids);
        return { changed: true };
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
        this.#commit(this.#replace_view(next_view), []);
        return { changed: true };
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
        const pasted = this.#clipboard.map((widget) => ({
            ...clone_widget(widget),
            id: this.#next_copy_id(widget.id),
            bounds: translate_bounds(widget.bounds, movement.delta_x, movement.delta_y)
        }));
        const next_view: DisplayView = { ...view, widgets: [...view.widgets.map(clone_widget), ...pasted] };
        this.#commit(this.#replace_view(next_view), pasted.map((widget) => widget.id));
        return { changed: true };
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

    #commit(document: DisplayDocument, selected_widget_ids: readonly string[]): void {
        this.#undo.push(this.#snapshot());
        if (this.#undo.length > this.#history_limit) {
            this.#undo.shift();
        }
        this.#redo = [];
        this.#document = clone_display_document(document);
        this.#selected_widget_ids = [...selected_widget_ids];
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
