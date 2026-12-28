// How the designer names a gauge to the user: by its type, or its kind, and its label, as in
// `Sweep arc "OIL PRESS"`. The block and warn messages, the issue list and the toasts use it.

import type { GaugeCatalogue } from "../catalogue/gauge_catalogue";
import type { GaugeKind } from "../domain/gauge_enums";
import { widget_label, type GaugeInstance } from "../domain/model";

/** Each kind's name and what it shows, as the custom toolbox and the issue list name it. */
export const KIND_NAMES: Readonly<Record<GaugeKind, readonly [string, string]>> = {
    dial: ["Dial", "One value on an arc"],
    number: ["Number", "One value as text"],
    bar: ["Bar", "One value on a track"],
    lamp: ["Lamp", "A boolean signal"],
    dual: ["Dual", "Two values, two arcs"],
    columns: ["Columns", "2 to 8 values, one scale"],
    gforce: ["G-force", "Two accelerations"],
    strip: ["Strip", "One value over time"],
    xy: ["XY", "One value against another"]
};

/**
 * A gauge's name: its type's name (marked when customised), or for a custom widget its kind's;
 * then its label, or the first label among `members` when it has none.
 */
export const gauge_name = (catalogue: GaugeCatalogue, widget: GaugeInstance, members: readonly GaugeInstance[] = [widget]): string => {
    const type = widget.type_ref === undefined ? undefined : catalogue.types.find((candidate) => candidate.type_id === widget.type_ref);
    const base = type === undefined
        ? KIND_NAMES[widget.kind]?.[0] ?? widget.kind
        : widget.type_group === undefined ? `${type.name} (customised)` : type.name;
    const label = widget_label(widget) || members.map(widget_label).find((text) => text !== "") || "";
    return label === "" ? base : `${base} "${label}"`;
};
