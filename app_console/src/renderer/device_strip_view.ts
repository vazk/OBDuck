// Draws the device badges (`device_strip_model.ts`) into the status bar. Presentation only:
// every state and its words come from the model.
//
// Each badge is a button: the kind's icon, the name, a USB or radio marker when the unit is
// attached, and a dot whose tooltip and `aria-label` say the state in words. It uses only `createElement`, `createElementNS`, attributes and
// `replaceChildren`, so a test draws it into a small fake document.

import { device_icon, toolbar_icon } from "./device_icons";
import { ROLE_TITLES } from "./device_view";
import type { DeviceStrip, StripItem } from "./device_strip_model";

const text_element = (document: Document, tag: "span" | "li", class_name: string, text: string): HTMLElement => {
    const node = document.createElement(tag);
    node.className = class_name;
    node.textContent = text;
    return node;
};

export const draw_device_strip = (list: HTMLElement, strip: DeviceStrip, on_select: (item: StripItem) => void): void => {
    const document = list.ownerDocument;
    list.setAttribute("aria-label", strip.title);
    const focused = (document.activeElement as HTMLElement | null)?.dataset?.stripKey;
    let refocus: HTMLButtonElement | null = null;
    const children: HTMLElement[] = strip.items.map((item) => {
        const entry = document.createElement("li");
        entry.className = `strip-item strip-${item.tone}`;
        const button = document.createElement("button");
        button.type = "button";
        button.className = "strip-button";
        button.dataset.stripKey = item.key;
        const words = `${item.state}: ${item.detail}`;
        button.title = `${item.accessible_name}. ${words}`;
        // The icon is hidden from screen readers, so the kind is said in words before the name.
        const kind = text_element(document, "span", "sr-only", item.label === ROLE_TITLES[item.role] ? "" : `${ROLE_TITLES[item.role]} `);
        const dot = document.createElement("span");
        dot.className = `strip-dot strip-dot-${item.tone}`;
        dot.setAttribute("role", "img");
        dot.setAttribute("aria-label", words);
        dot.title = words;
        button.append(device_icon(document, item.role), kind, text_element(document, "span", "strip-name", item.label));
        if (item.link !== null) {
            const marker = document.createElement("span");
            marker.className = `strip-link strip-link-${item.link}`;
            marker.title = item.link === "usb" ? "Attached over USB" : "Heard over the radio";
            marker.append(toolbar_icon(document, item.link, 12), text_element(document, "span", "sr-only", item.link === "usb" ? " over USB" : " over the radio"));
            button.append(marker);
        }
        button.append(dot);
        button.addEventListener("click", () => {
            on_select(item);
        });
        if (item.key === focused) {
            refocus = button;
        }
        entry.append(button);
        return entry;
    });
    if (children.length === 0 && strip.empty_text !== null) {
        children.push(text_element(document, "li", "strip-empty", strip.empty_text));
    }
    list.replaceChildren(...children);
    (refocus as HTMLButtonElement | null)?.focus();
};
