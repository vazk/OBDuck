// How the issue list names an issue's gauges, and the plain text its Copy button writes.
//
// Each issue names its gauges by type and label (`names.ts`): the designer's own messages already
// do, so the subject names only the gauges a message does not (the validator's messages name a
// field, not a gauge). A predefined gauge is named once however many of its widgets the issue is
// about. An issue about several gauges names two and counts the rest.

import type { GaugeCatalogue } from "../catalogue/gauge_catalogue";
import type { DisplayDocument } from "../domain/model";
import type { DesignIssue } from "./design_check";
import { gauge_name } from "./names";

/** One line of the issue list. */
export interface IssueLine {
    severity: "block" | "warn";
    /** "Blocked", "To fix" or "Warning". */
    label: string;
    /** The view the issue is in, or null for the whole layout. */
    view_id: string | null;
    widget_ids: readonly string[];
    message: string;
}

/** Every gauge an issue is about, named, in order. */
export const issue_gauges = (catalogue: GaugeCatalogue, document: DisplayDocument, issue: Pick<DesignIssue, "view_id" | "widget_ids">): string[] => {
    const views = issue.view_id === null ? document.views : document.views.filter((view) => view.id === issue.view_id);
    const names: string[] = [];
    const groups = new Set<string>();
    for (const id of issue.widget_ids) {
        for (const view of views) {
            const widget = view.widgets.find((candidate) => candidate.id === id);
            if (widget === undefined) {
                continue;
            }
            const group = widget.type_group?.id ?? widget.id;
            if (!groups.has(group)) {
                groups.add(group);
                const members = widget.type_group === undefined ? [widget] : view.widgets.filter((candidate) => candidate.type_group?.id === group);
                names.push(gauge_name(catalogue, widget, members));
            }
        }
    }
    return names;
};

/** The gauges an issue is about that its message does not name; null when there are none. */
export const issue_subject = (catalogue: GaugeCatalogue, document: DisplayDocument, issue: Pick<IssueLine, "view_id" | "widget_ids" | "message">): string | null => {
    const names = issue_gauges(catalogue, document, issue).filter((name) => !issue.message.includes(name));
    if (names.length === 0) {
        return null;
    }
    return names.length <= 2 ? names.join(" and ") : `${names.slice(0, 2).join(", ")} and ${String(names.length - 2)} more`;
};

/** An issue as one line of text: `[Warning] Road · Sweep arc "OIL PRESS": message`. */
export const issue_line_text = (catalogue: GaugeCatalogue, document: DisplayDocument, line: IssueLine): string => {
    const view = line.view_id === null ? null : document.views.find((candidate) => candidate.id === line.view_id);
    const subject = issue_subject(catalogue, document, line);
    const where = [view?.name ?? (line.view_id === null ? "Layout" : null), subject].filter((part): part is string => part !== null).join(" · ");
    return `[${line.label}] ${where === "" ? "" : `${where}: `}${line.message}`;
};

/** Every issue as plain text, one per line, under the layout's name. */
export const issues_plain_text = (catalogue: GaugeCatalogue, document: DisplayDocument, lines: readonly IssueLine[]): string =>
    [`${document.name}: ${String(lines.length)} issue${lines.length === 1 ? "" : "s"}`, ...lines.map((line) => issue_line_text(catalogue, document, line))].join("\n");
