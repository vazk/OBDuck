// The Console's icons, one family: Lucide's `router` for the Hub, `radio-receiver` for the Bridge
// and `gauge` for the Gauge in the device strip, `undo-2` and `redo-2` in Display Studio's
// toolbar, and `crosshair` on each row of its issue list, copied from lucide-static@0.469.0
// (https://unpkg.com/lucide-static@0.469.0/icons/<name>.svg) element for element. They are drawn
// inline with `stroke="currentColor"`, so they take the theme's ink; nothing is fetched at run time.

/*!
 * app_console keeps no third-party notices file, so Lucide's licence is here, beside its data.
 * The /*! form makes the renderer bundle keep it (scripts/bundle_renderer.mjs, legalComments).
 *
 * ISC License
 *
 * Copyright (c) for portions of Lucide are held by Cole Bemis 2013-2022 as part of Feather (MIT).
 * All other copyright (c) for Lucide are held by Lucide Contributors 2022.
 *
 * Permission to use, copy, modify, and/or distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

import type { DeviceRoleName } from "../ipc/console_ipc";

const SVG_NS = "http://www.w3.org/2000/svg";

type IconNode = readonly ["path" | "rect" | "circle" | "line", Readonly<Record<string, string>>];

export interface DeviceIcon {
    /** The Lucide icon's name. */
    lucide_name: string;
    nodes: readonly IconNode[];
}

export const LUCIDE_VERSION = "0.469.0";

export const DEVICE_ICONS: Readonly<Record<DeviceRoleName, DeviceIcon>> = {
    hub: {
        lucide_name: "router",
        nodes: [
            ["rect", { width: "20", height: "8", x: "2", y: "14", rx: "2" }],
            ["path", { d: "M6.01 18H6" }],
            ["path", { d: "M10.01 18H10" }],
            ["path", { d: "M15 10v4" }],
            ["path", { d: "M17.84 7.17a4 4 0 0 0-5.66 0" }],
            ["path", { d: "M20.66 4.34a8 8 0 0 0-11.31 0" }]
        ]
    },
    bridge: {
        lucide_name: "radio-receiver",
        nodes: [
            ["path", { d: "M5 16v2" }],
            ["path", { d: "M19 16v2" }],
            ["rect", { width: "20", height: "8", x: "2", y: "8", rx: "2" }],
            ["path", { d: "M18 12h.01" }]
        ]
    },
    gauge: {
        lucide_name: "gauge",
        nodes: [
            ["path", { d: "m12 14 4-4" }],
            ["path", { d: "M3.34 19a10 10 0 1 1 17.32 0" }]
        ]
    }
};

export type ToolbarIconName = "undo" | "redo" | "select";

export const TOOLBAR_ICONS: Readonly<Record<ToolbarIconName, DeviceIcon>> = {
    undo: {
        lucide_name: "undo-2",
        nodes: [
            ["path", { d: "M9 14 4 9l5-5" }],
            ["path", { d: "M4 9h10.5a5.5 5.5 0 0 1 5.5 5.5a5.5 5.5 0 0 1-5.5 5.5H11" }]
        ]
    },
    redo: {
        lucide_name: "redo-2",
        nodes: [
            ["path", { d: "m15 14 5-5-5-5" }],
            ["path", { d: "M20 9H9.5A5.5 5.5 0 0 0 4 14.5A5.5 5.5 0 0 0 9.5 20H13" }]
        ]
    },
    select: {
        lucide_name: "crosshair",
        nodes: [
            ["circle", { cx: "12", cy: "12", r: "10" }],
            ["line", { x1: "22", x2: "18", y1: "12", y2: "12" }],
            ["line", { x1: "6", x2: "2", y1: "12", y2: "12" }],
            ["line", { x1: "12", x2: "12", y1: "6", y2: "2" }],
            ["line", { x1: "12", x2: "12", y1: "22", y2: "18" }]
        ]
    }
};

const lucide_svg = (document: Document, icon: DeviceIcon, class_name: string, size: number): SVGSVGElement => {
    const svg = document.createElementNS(SVG_NS, "svg");
    const attributes: Record<string, string> = {
        class: `${class_name} lucide lucide-${icon.lucide_name}`,
        viewBox: "0 0 24 24",
        width: String(size),
        height: String(size),
        fill: "none",
        stroke: "currentColor",
        "stroke-width": "2",
        "stroke-linecap": "round",
        "stroke-linejoin": "round",
        "aria-hidden": "true",
        focusable: "false"
    };
    for (const [name, value] of Object.entries(attributes)) {
        svg.setAttribute(name, value);
    }
    for (const [tag, node_attributes] of icon.nodes) {
        const node = document.createElementNS(SVG_NS, tag);
        for (const [name, value] of Object.entries(node_attributes)) {
            node.setAttribute(name, value);
        }
        svg.append(node);
    }
    return svg;
};

/** The role's icon as an inline SVG element, hidden from screen readers: the item names the kind. */
export const device_icon = (document: Document, role: DeviceRoleName): SVGSVGElement => lucide_svg(document, DEVICE_ICONS[role], "device-icon", 16);

/** A toolbar icon as an inline SVG element, hidden from screen readers: the button names it. */
export const toolbar_icon = (document: Document, name: ToolbarIconName, size = 18): SVGSVGElement => lucide_svg(document, TOOLBAR_ICONS[name], "toolbar-icon", size);
