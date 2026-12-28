// The editor session's guard for the designer: what it refuses to commit.
//
// Two rules. An edit that adds a block (`design_check.ts`: a content shape outside the safe circle,
// a widget below its minimum size, a limit, a label, a scale, a value outside it) is refused with
// that block's message. A style or palette change is the one exception for size: a widget the new
// style's larger minimum leaves too small is flagged, not refused and not resized (EDITOR_NOTES,
// "Changing the style or palette").
//
// And a predefined gauge keeps its type's geometry, flags, variant, param and slots: the user may
// move the whole gauge, and edit the measurement, unit, label, scale and thresholds, but resizing
// one of its widgets, moving one against the others, or changing a flag needs "Customise" first.

import type { EditorGuard } from "../editor/editor_session";
import type { DisplayDocument, GaugeInstance } from "../domain/model";
import { check_design, new_blocks, type DesignerContext, type DesignIssue } from "./design_check";

/** What changed on a predefined gauge's widget that only a custom widget may change, or null. */
const predefined_change = (before: GaugeInstance, after: GaugeInstance): string | null => {
    if (before.bounds.width !== after.bounds.width || before.bounds.height !== after.bounds.height) {
        return "its size";
    }
    if (JSON.stringify(before.flags) !== JSON.stringify(after.flags)) {
        return "what it shows";
    }
    if (before.variant !== after.variant || before.param !== after.param || before.kind !== after.kind) {
        return "its variant or setting";
    }
    if (before.channels.length !== after.channels.length) {
        return "its channels";
    }
    return null;
};

/** The first way `after` breaks a predefined gauge of `before`, as a message, or null. */
export const predefined_violation = (before: DisplayDocument, after: DisplayDocument): string | null => {
    for (const view of after.views) {
        const previous = before.views.find((candidate) => candidate.id === view.id);
        if (previous === undefined) {
            continue;
        }
        const moves = new Map<string, string>();
        for (const widget of view.widgets) {
            const old = previous.widgets.find((candidate) => candidate.id === widget.id);
            if (old?.type_group === undefined || widget.type_group?.id !== old.type_group.id) {
                continue;
            }
            const change = predefined_change(old, widget);
            if (change !== null) {
                return `A predefined gauge keeps its type's layout: press Customise to change ${change}.`;
            }
            const delta = `${String(widget.bounds.x - old.bounds.x)},${String(widget.bounds.y - old.bounds.y)}`;
            const group = old.type_group.id;
            if ((moves.get(group) ?? delta) !== delta) {
                return "A predefined gauge moves as one: press Customise to move its parts apart.";
            }
            moves.set(group, delta);
        }
    }
    return null;
};

/** The designer's guard for an `EditorSession`. */
export const designer_guard = (context: DesignerContext): EditorGuard => {
    // The session asks with the document it holds as `before`, the one it committed last.
    let last: { document: DisplayDocument; issues: DesignIssue[] } | null = null;
    const issues_of = (document: DisplayDocument): DesignIssue[] => {
        if (last?.document !== document) {
            last = { document, issues: check_design(document, context) };
        }
        return last.issues;
    };
    return (before, after, action) => {
        const predefined = predefined_violation(before, after);
        if (predefined !== null) {
            return predefined;
        }
        const blocks = new_blocks(issues_of(before), check_design(after, context))
            .filter((issue) => !(action === "style" && issue.code === "BELOW_MIN_SIZE"));
        return blocks[0]?.message ?? null;
    };
};
