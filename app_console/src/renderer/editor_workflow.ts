import { read_display_document } from "../display_studio/domain/migrate";
import type { DisplayDocument, GaugeKind } from "../display_studio/domain/model";
import type { DisplayProfileId } from "../display_studio/domain/profiles";
import {
    validate_display_document,
    type DisplayValidationOptions
} from "../display_studio/domain/validation";
import type { EditorEditResult } from "../display_studio/editor/editor_session";

export interface DraftStorage {
    get_item(key: string): string | null;
    set_item(key: string, value: string): void;
}

export interface EditorEditEffects {
    persist(): void;
    render(): void;
    notify(message: string): void;
}

export const apply_editor_edit_result = (
    result: EditorEditResult,
    effects: EditorEditEffects,
    success_message?: string
): boolean => {
    if (!result.changed) {
        // A rejected form edit must be replaced by the accepted document value immediately.
        effects.render();
        if (result.reason === "blocked") {
            // The designer's block rules and limits name what blocked the edit.
            effects.notify(result.message);
        } else if (result.reason !== "no_change") {
            effects.notify(result.reason.replaceAll("_", " "));
        }
        return false;
    }
    effects.persist();
    effects.render();
    if (success_message !== undefined) {
        effects.notify(success_message);
    }
    return true;
};

export const next_widget_identity = (
    document: DisplayDocument,
    kind: GaugeKind
): { id: string; number: number } => {
    const existing = new Set(
        document.views.flatMap((view) => view.widgets.map((widget) => widget.id))
    );
    let number = 1;
    while (existing.has(`${kind}-${String(number)}`)) {
        number++;
    }
    return { id: `${kind}-${String(number)}`, number };
};

export const parse_valid_local_draft = (
    serialized: string,
    profile_id: DisplayProfileId,
    options: DisplayValidationOptions
): DisplayDocument | null => {
    try {
        // A draft autosaved as v1 is migrated as it loads (D-100).
        const candidate = read_display_document(JSON.parse(serialized) as unknown, options.signals ?? []);
        if (candidate.display_profile_id !== profile_id) {
            return null;
        }
        return validate_display_document(candidate, options).valid ? candidate : null;
    } catch {
        return null;
    }
};

export const replace_local_draft = (
    storage: DraftStorage,
    key: string,
    candidate: DisplayDocument,
    confirm_replacement: () => boolean
): boolean => {
    if (storage.get_item(key) !== null && !confirm_replacement()) {
        return false;
    }
    storage.set_item(key, JSON.stringify(candidate));
    return true;
};

export type DragCompletion = "cancel" | "pointer_up";

export const suppress_click_after_drag = (completion: DragCompletion, moved: boolean): boolean =>
    completion === "pointer_up" && moved;
