// The device strip drawn: the controller's state, through the strip's model, into a small fake
// document (the unit tests run without a browser). It renders on the first draw and updates
// when a project opens and a scan answers.

import { describe, expect, it } from "vitest";

import { IPC_METHODS } from "../ipc/console_ipc";
import type { ConsoleApi, DiscoveredDevice, ProjectSummary } from "../ipc/console_ipc";
import { ConsoleController } from "./console_controller";
import { device_strip } from "./device_strip_model";
import type { StripItem } from "./device_strip_model";
import { draw_device_strip } from "./device_strip_view";

// The fake DOM below must use the DOM's own camelCase names, which the repository's naming rule
// would otherwise refuse.
/* eslint-disable @typescript-eslint/naming-convention */
class FakeElement {
    readonly tag: string;
    readonly namespace: string | null;
    readonly ownerDocument: FakeDocument;
    readonly attributes = new Map<string, string>();
    readonly dataset: Record<string, string> = {};
    readonly listeners = new Map<string, (() => void)[]>();
    children: (FakeElement | string)[] = [];
    className = "";
    title = "";
    type = "";

    constructor(document: FakeDocument, tag: string, namespace: string | null) {
        this.ownerDocument = document;
        this.tag = tag;
        this.namespace = namespace;
    }

    get textContent(): string {
        return this.children.map((child) => (typeof child === "string" ? child : child.textContent)).join("");
    }

    set textContent(text: string) {
        this.children = text === "" ? [] : [text];
    }

    setAttribute(name: string, value: string): void {
        this.attributes.set(name, value);
    }

    getAttribute(name: string): string | null {
        return this.attributes.get(name) ?? null;
    }

    append(...nodes: (FakeElement | string)[]): void {
        this.children.push(...nodes);
    }

    replaceChildren(...nodes: (FakeElement | string)[]): void {
        this.children = nodes;
    }

    addEventListener(type: string, listener: () => void): void {
        this.listeners.set(type, [...(this.listeners.get(type) ?? []), listener]);
    }

    click(): void {
        for (const listener of this.listeners.get("click") ?? []) {
            listener();
        }
    }

    focus(): void {
        this.ownerDocument.activeElement = this;
    }

    all(predicate: (node: FakeElement) => boolean): FakeElement[] {
        return this.children.flatMap((child) =>
            typeof child === "string" ? [] : [...(predicate(child) ? [child] : []), ...child.all(predicate)]);
    }
}

class FakeDocument {
    activeElement: FakeElement | null = null;

    createElement(tag: string): FakeElement {
        return new FakeElement(this, tag, null);
    }

    createElementNS(namespace: string, tag: string): FakeElement {
        return new FakeElement(this, tag, namespace);
    }
}
/* eslint-enable @typescript-eslint/naming-convention */

const GAUGE_ID = "1f".repeat(16);

const PROJECT: ProjectSummary = {
    directory: "/projects/sti",
    name: "STI",
    project_id_hex: "bb".repeat(16),
    console_id_hex: "cc".repeat(16),
    project_revision: 3,
    hub_device_id_hex: "aa".repeat(16),
    espnow_channel: 6,
    secret_store_kind: "os-protected",
    secret_store_backend: "fake",
    dictionary: { name: "obduck_mvp", sha256_hex: "dd".repeat(32) },
    display_brightness_percent: null,
    devices: [{
        name: "left-pillar",
        role: "gauge",
        device_id_hex: GAUGE_ID,
        factory_mac_hex: "021122334455",
        hardware: "gauge-143",
        logical_address: 0x20,
        provisioned_revision: 3,
        needs_provisioning: false,
        in_hub_roster: true,
        in_provisioned_hub_roster: true,
        pending_transaction_id_hex: null
    }]
};

const GAUGE: DiscoveredDevice = {
    device_handle: "usb-1",
    usb: { device_key: "g", vendor_id: "303a", product_id: "1001", serial_number: "G1", has_stable_key: true, port_path: "/dev/cu.gauge", port_paths: ["/dev/cu.gauge"] },
    identification: "product",
    busy: false,
    hello: {
        role: "gauge",
        device_kind: 2,
        hardware: "gauge-143",
        firmware: "0.4.0",
        provisioning_state: "provisioned",
        factory_mac_hex: "021122334455",
        device_id_hex: GAUGE_ID,
        project_id_hex: "bb".repeat(16),
        project_revision: 3,
        pending_transaction_id_hex: "",
        max_bundle_bytes: 8192
    },
    compatibility: { compatible: true, console_major: 1, console_minor: 0, device_major: 1, device_minor: 0 },
    relation: "this_project",
    record_name: "left-pillar"
};

const ANSWERS: Partial<Record<keyof ConsoleApi, unknown>> = {
    project_open: { ok: true, value: PROJECT },
    recording_list: { ok: true, value: { active: null, recordings: [] } },
    devices_discover: { ok: true, value: [GAUGE] }
};

const client = (): ConsoleController => {
    const api: Partial<Record<keyof ConsoleApi, unknown>> = {};
    for (const method of IPC_METHODS) {
        api[method] = () => Promise.resolve(ANSWERS[method] ?? { ok: false, error: { code: "INTERNAL", message: `no answer for ${method}`, detail: null } });
    }
    return new ConsoleController({ client: { api: api as ConsoleApi, on_event: () => () => undefined }, confirm: () => false });
};

/** What each item shows: its key, its name, its dot's class and its dot's words. */
const shown = (list: FakeElement): string[][] =>
    list.all((node) => node.tag === "button").map((button) => {
        const dot = button.all((node) => node.className.startsWith("strip-dot"))[0];
        return [button.dataset.stripKey ?? "", button.all((node) => node.className === "strip-name")[0]?.textContent ?? "", dot?.className ?? "", dot?.getAttribute("aria-label") ?? ""];
    });

describe("the device badges in the status bar", () => {
    it("renders the open project's devices with icons and words, updates on each scan, and reports a click", async () => {
        const document = new FakeDocument();
        const list = document.createElement("ul");
        const selected: StripItem[] = [];
        const controller = client();
        const draw = (): void => {
            draw_device_strip(list as unknown as HTMLElement, device_strip(controller.state), (item) => {
                selected.push(item);
            });
        };
        controller.subscribe(draw);
        draw();
        expect(list.getAttribute("aria-label")).toBe("Attached units");
        expect(list.children.map((child) => (typeof child === "string" ? child : child.textContent))).toEqual(["Not scanned"]);

        await controller.open_project("/projects/sti");
        expect(list.getAttribute("aria-label")).toBe("Devices of STI");
        expect(shown(list).map(([key, name, dot]) => [key, name, dot])).toEqual([
            ["hub", "Hub", "strip-dot strip-dot-neutral"],
            ["gauge:left-pillar", "left-pillar", "strip-dot strip-dot-neutral"]
        ]);
        expect(shown(list)[1]?.[3]).toBe("Not scanned yet: Scan to find it.");

        await controller.discover();
        const [hub, gauge] = shown(list);
        expect(hub?.[2]).toBe("strip-dot strip-dot-neutral");
        expect(gauge?.[2]).toBe("strip-dot strip-dot-good");
        expect(gauge?.[3]).toBe("Attached and in step: Provisioned at revision 3, the project's. On /dev/cu.gauge.");

        const button = list.all((node) => node.dataset.stripKey === "gauge:left-pillar")[0]!;
        // The Gauge's icon is Lucide's, drawn inline in the theme's ink and hidden from screen readers.
        const icon = button.all((node) => node.tag === "svg")[0]!;
        expect(icon.namespace).toBe("http://www.w3.org/2000/svg");
        expect(icon.getAttribute("class")).toContain("lucide-gauge");
        expect(icon.getAttribute("stroke")).toBe("currentColor");
        expect(icon.getAttribute("aria-hidden")).toBe("true");
        expect(button.all((node) => node.className === "sr-only")[0]?.textContent).toBe("Gauge ");
        expect(button.title).toContain("Gauge left-pillar. Attached and in step");
        // Attached over USB: the badge says so, in an icon and in words; the Hub, not attached, has no marker.
        const marker = button.all((node) => node.className === "strip-link strip-link-usb")[0]!;
        expect(marker.all((node) => node.tag === "svg")[0]?.getAttribute("class")).toContain("lucide-usb");
        expect(marker.textContent).toBe(" over USB");
        expect(list.all((node) => node.dataset.stripKey === "hub")[0]!.all((node) => node.className.startsWith("strip-link"))).toEqual([]);

        button.click();
        expect(selected.map((item) => item.target)).toEqual([{ kind: "record", key: "gauge:left-pillar" }]);
    });
});
