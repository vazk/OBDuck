// Renderer script.
//
// Deliberately has no imports: it is compiled as a plain browser script and loaded with a
// <script> tag, because the renderer runs with context isolation on and no Node access. Its
// only capability is the `obduck_console` bridge that `preload.ts` exposes.
//
// It renders what the W0 adapters report and nothing else. The provisioning wizard, live
// telemetry view and layout editor are steps 6 to 8 and do not belong here.

interface RendererSerialPort {
    path: string;
    open_path: string;
    usb_interface_number: number | null;
}

interface RendererUsbDevice {
    device_key: string;
    vendor_id: string | null;
    product_id: string | null;
    serial_number: string | null;
    manufacturer: string | null;
    has_stable_key: boolean;
    ports: RendererSerialPort[];
}

interface RendererSecretStoreStatus {
    backend: string;
    is_available: boolean;
    store_file_path: string;
    reference_count: number;
    error: string | null;
}

interface RendererBridge {
    list_usb_devices: () => Promise<RendererUsbDevice[]>;
    secret_store_status: () => Promise<RendererSecretStoreStatus>;
    host_versions: { platform: string; electron: string; chrome: string; node: string };
}

const get_bridge = (): RendererBridge => {
    const bridge = (window as unknown as { obduck_console?: RendererBridge }).obduck_console;
    if (bridge === undefined) {
        throw new Error("preload bridge is missing: obduck_console was not exposed");
    }

    return bridge;
};

const set_text = (element_id: string, text: string, class_name = ""): void => {
    const element = document.getElementById(element_id);
    if (element === null) {
        return;
    }

    element.textContent = text;
    element.className = class_name;
};

const describe_port = (port: RendererSerialPort): string => {
    const interface_text = port.usb_interface_number === null ? "unknown" : String(port.usb_interface_number);
    return `${port.path}\t${port.open_path}\t${interface_text}`;
};

const render_device = (device: RendererUsbDevice): HTMLElement => {
    const container = document.createElement("div");
    container.className = "device";

    const title = document.createElement("div");
    title.className = "device-title";
    title.textContent = device.manufacturer ?? "Unnamed device";
    container.appendChild(title);

    const identity = document.createElement("div");
    const vendor = device.vendor_id ?? "----";
    const product = device.product_id ?? "----";
    identity.textContent = `${vendor}:${product}  serial ${device.serial_number ?? "(none)"}`;
    container.appendChild(identity);

    if (!device.has_stable_key) {
        const warning = document.createElement("div");
        warning.className = "warning";
        warning.textContent = "No USB serial number — this device cannot be recognised after a replug.";
        container.appendChild(warning);
    }

    const table = document.createElement("table");
    const header = document.createElement("tr");
    for (const label of ["Reported path", "Path to open", "USB interface"]) {
        const cell = document.createElement("th");
        cell.textContent = label;
        header.appendChild(cell);
    }
    table.appendChild(header);

    for (const port of device.ports) {
        const row = document.createElement("tr");
        for (const field of describe_port(port).split("\t")) {
            const cell = document.createElement("td");
            cell.textContent = field;
            row.appendChild(cell);
        }
        table.appendChild(row);
    }

    container.appendChild(table);
    return container;
};

const render_secret_store_status = (status: RendererSecretStoreStatus): void => {
    if (status.error !== null) {
        set_text("secret_store_status", `${status.backend}: ${status.error}`, "failure");
        return;
    }

    const availability = status.is_available ? "available" : "NOT OS-protected";
    const class_name = status.is_available ? "" : "failure";
    set_text(
        "secret_store_status",
        `${status.backend} — ${availability}; ${String(status.reference_count)} stored reference(s) at ${status.store_file_path}`,
        class_name
    );
};

const refresh = async (): Promise<void> => {
    const bridge = get_bridge();
    const versions = bridge.host_versions;

    set_text(
        "host_versions",
        `${versions.platform} — Electron ${versions.electron}, Chromium ${versions.chrome}, Node ${versions.node}`
    );

    try {
        render_secret_store_status(await bridge.secret_store_status());
    } catch (error: unknown) {
        set_text("secret_store_status", String(error), "failure");
    }

    const list_element = document.getElementById("device_list");
    if (list_element === null) {
        return;
    }

    try {
        const devices = await bridge.list_usb_devices();
        set_text("device_summary", `${String(devices.length)} device(s) reported by the OS.`);
        list_element.replaceChildren(...devices.map(render_device));
    } catch (error: unknown) {
        set_text("device_summary", String(error), "failure");
    }
};

void refresh();
