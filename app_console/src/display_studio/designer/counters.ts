// The designer's counters against the limits (EDITOR_NOTES, "Counters").
//
// The view header counts widgets (n of 8) and channels (n of 16); the bundle header counts views
// (n of 8). Style records (n of 16) are counted for the limit but not shown: the designer gives a
// layout one (D-103). A counter turns to the warning colour at its limit, and an action that would
// pass a limit is blocked with a message that names it. A signal bound to two widgets counts as
// two channels, so the rim-ring recipe uses three. Style records are counted as the bundle carries
// them: the distinct compiled styles the widgets use, which is what `STYLE_LIMIT_EXCEEDED` counts.
// A record no widget uses is not in the bundle.

import type { DesignRules } from "../catalogue/gauge_catalogue";
import type { DisplayDocument, DisplayView, GaugeStyle } from "../domain/model";
import { compiled_style_key } from "../domain/validation";

export interface Counter {
    count: number;
    limit: number;
    /** At the limit: shown in the warning colour. */
    at_limit: boolean;
    /** Past it: the document breaks the limit (it was loaded so, or built elsewhere). */
    over: boolean;
}

const counter = (count: number, limit: number): Counter => ({ count, limit, at_limit: count >= limit, over: count > limit });

export interface ViewCounters {
    widgets: Counter;
    channels: Counter;
}

export interface BundleCounters {
    views: Counter;
    styles: Counter;
}

type Limits = DesignRules["limits"];

export const view_counters = (view: DisplayView, limits: Limits): ViewCounters => ({
    widgets: counter(view.widgets.length, limits.widgets_per_view),
    channels: counter(view.widgets.reduce((sum, widget) => sum + widget.channels.length, 0), limits.channels_per_view)
});

/** The distinct compiled styles the document's widgets use: the records its bundle carries. */
export const used_style_keys = (document: DisplayDocument, extra: readonly GaugeStyle[] = []): Set<string> => {
    const by_id = new Map([...document.styles, ...extra].map((style) => [style.id, style] as const));
    const keys = new Set<string>();
    for (const view of document.views) {
        for (const widget of view.widgets) {
            const style = by_id.get(widget.style_id);
            if (style !== undefined) {
                keys.add(compiled_style_key(style));
            }
        }
    }
    return keys;
};

export const bundle_counters = (document: DisplayDocument, limits: Limits): BundleCounters => ({
    views: counter(document.views.length, limits.views),
    styles: counter(used_style_keys(document).size, limits.styles_per_bundle)
});

/** What an action adds: widgets and channels to one view, views, or style records in use. */
export interface Addition {
    view_id?: string;
    widgets?: number;
    channels?: number;
    views?: number;
    /** The records the widgets will use after the action, beside the ones they use now. */
    styles?: readonly GaugeStyle[];
}

/**
 * Null when the action stays within every limit; otherwise the message that names the first limit
 * it would pass. An action that adds nothing to a counter already past its limit is not blocked by
 * it: only passing a limit is.
 */
export const limit_block = (document: DisplayDocument, addition: Addition, limits: Limits): string | null => {
    const view = document.views.find((candidate) => candidate.id === addition.view_id);
    if (view !== undefined) {
        const counters = view_counters(view, limits);
        const widgets = addition.widgets ?? 0;
        const channels = addition.channels ?? 0;
        if (widgets > 0 && counters.widgets.count + widgets > counters.widgets.limit) {
            return `A view holds at most ${String(limits.widgets_per_view)} widgets: "${view.name}" has ${String(counters.widgets.count)}, and this adds ${String(widgets)}.`;
        }
        if (channels > 0 && counters.channels.count + channels > counters.channels.limit) {
            return `A view holds at most ${String(limits.channels_per_view)} channels, a signal shown twice counting as two: "${view.name}" has ${String(counters.channels.count)}, and this adds ${String(channels)}.`;
        }
    }
    const views = addition.views ?? 0;
    if (views > 0 && document.views.length + views > limits.views) {
        return `A layout holds at most ${String(limits.views)} views.`;
    }
    if (addition.styles !== undefined && addition.styles.length > 0) {
        const before = used_style_keys(document);
        const after = new Set([...before, ...addition.styles.map(compiled_style_key)]);
        if (after.size > before.size && after.size > limits.styles_per_bundle) {
            return `A layout holds at most ${String(limits.styles_per_bundle)} style records, and its widgets use ${String(before.size)}. Point this gauge at a record it already has.`;
        }
    }
    return null;
};
