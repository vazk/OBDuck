// The Console's icons, one family: Lucide's `router` for the Hub, `radio-receiver` for the Bridge
// and `gauge` for the Gauge in the status bar's device badges and the attached-device rows, `usb`
// and `radio` for how a device is attached, `folder-cog`, `activity` and `palette` for the three
// area tabs, `undo-2`, `redo-2`, `chevron-down`, `triangle-alert` and `plus` in Display Studio's
// toolbar and screens, `ellipsis` on a screen's menu button, `info` on the status bar's system
// button, and `crosshair` on each row of its issue list, copied from lucide-static@0.469.0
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

export type ToolbarIconName =
    | "undo" | "redo" | "select" | "usb" | "radio" | "project" | "live" | "studio" | "chevron" | "alert" | "plus" | "ellipsis" | "info";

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
    },
    usb: {
        lucide_name: "usb",
        nodes: [
            ["circle", { cx: "10", cy: "7", r: "1" }],
            ["circle", { cx: "4", cy: "20", r: "1" }],
            ["path", { d: "M4.7 19.3 19 5" }],
            ["path", { d: "m21 3-3 1 2 2Z" }],
            ["path", { d: "M9.26 7.68 5 12l2 5" }],
            ["path", { d: "m10 14 5 2 3.5-3.5" }],
            ["path", { d: "m18 12 1-1 1 1-1 1Z" }]
        ]
    },
    radio: {
        lucide_name: "radio",
        nodes: [
            ["path", { d: "M4.9 19.1C1 15.2 1 8.8 4.9 4.9" }],
            ["path", { d: "M7.8 16.2c-2.3-2.3-2.3-6.1 0-8.5" }],
            ["circle", { cx: "12", cy: "12", r: "2" }],
            ["path", { d: "M16.2 7.8c2.3 2.3 2.3 6.1 0 8.5" }],
            ["path", { d: "M19.1 4.9C23 8.8 23 15.1 19.1 19" }]
        ]
    },
    project: {
        lucide_name: "folder-cog",
        nodes: [
            ["circle", { cx: "18", cy: "18", r: "3" }],
            ["path", { d: "M10.3 20H4a2 2 0 0 1-2-2V5a2 2 0 0 1 2-2h3.9a2 2 0 0 1 1.69.9l.81 1.2a2 2 0 0 0 1.67.9H20a2 2 0 0 1 2 2v3.3" }],
            ["path", { d: "m21.7 19.4-.9-.3" }],
            ["path", { d: "m15.2 16.9-.9-.3" }],
            ["path", { d: "m16.6 21.7.3-.9" }],
            ["path", { d: "m19.1 15.2.3-.9" }],
            ["path", { d: "m19.6 21.7-.4-1" }],
            ["path", { d: "m16.8 15.3-.4-1" }],
            ["path", { d: "m14.3 19.6 1-.4" }],
            ["path", { d: "m20.7 16.8 1-.4" }]
        ]
    },
    live: {
        lucide_name: "activity",
        nodes: [
            ["path", { d: "M22 12h-2.48a2 2 0 0 0-1.93 1.46l-2.35 8.36a.25.25 0 0 1-.48 0L9.24 2.18a.25.25 0 0 0-.48 0l-2.35 8.36A2 2 0 0 1 4.49 12H2" }]
        ]
    },
    studio: {
        lucide_name: "palette",
        nodes: [
            ["circle", { cx: "13.5", cy: "6.5", r: ".5", fill: "currentColor" }],
            ["circle", { cx: "17.5", cy: "10.5", r: ".5", fill: "currentColor" }],
            ["circle", { cx: "8.5", cy: "7.5", r: ".5", fill: "currentColor" }],
            ["circle", { cx: "6.5", cy: "12.5", r: ".5", fill: "currentColor" }],
            ["path", { d: "M12 2C6.5 2 2 6.5 2 12s4.5 10 10 10c.926 0 1.648-.746 1.648-1.688 0-.437-.18-.835-.437-1.125-.29-.289-.438-.652-.438-1.125a1.64 1.64 0 0 1 1.668-1.668h1.996c3.051 0 5.555-2.503 5.555-5.554C21.965 6.012 17.461 2 12 2z" }]
        ]
    },
    chevron: {
        lucide_name: "chevron-down",
        nodes: [
            ["path", { d: "m6 9 6 6 6-6" }]
        ]
    },
    alert: {
        lucide_name: "triangle-alert",
        nodes: [
            ["path", { d: "m21.73 18-8-14a2 2 0 0 0-3.48 0l-8 14A2 2 0 0 0 4 21h16a2 2 0 0 0 1.73-3" }],
            ["path", { d: "M12 9v4" }],
            ["path", { d: "M12 17h.01" }]
        ]
    },
    plus: {
        lucide_name: "plus",
        nodes: [
            ["path", { d: "M5 12h14" }],
            ["path", { d: "M12 5v14" }]
        ]
    },
    ellipsis: {
        lucide_name: "ellipsis",
        nodes: [
            ["circle", { cx: "12", cy: "12", r: "1" }],
            ["circle", { cx: "19", cy: "12", r: "1" }],
            ["circle", { cx: "5", cy: "12", r: "1" }]
        ]
    },
    info: {
        lucide_name: "info",
        nodes: [
            ["circle", { cx: "12", cy: "12", r: "10" }],
            ["path", { d: "M12 16v-4" }],
            ["path", { d: "M12 8h.01" }]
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
