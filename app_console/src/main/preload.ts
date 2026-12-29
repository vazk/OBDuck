// Preload script. Runs sandboxed, with context isolation on.
//
// Only `require("electron")` is available here, so nothing from `../ipc/console_ipc.ts` is
// imported at runtime: the method list is written out below and the channel is built from the
// method name exactly as `ipc_channel_of` builds it. Both are typed against the contract, so a
// method missing from the list, a misspelt one, or a wrong request type is a compile error.
// Type-only imports are erased, so nothing is required at runtime.

import { contextBridge, ipcRenderer } from "electron";
import type { IpcRendererEvent } from "electron";
import type {
    ConsoleApi,
    ConsoleBridge,
    ConsoleEvent,
    ConsoleEventChannel,
    IpcMethod,
    IpcMethodResult,
    IpcRequest
} from "../ipc/console_ipc";
import type { IpcChannel, SecretStoreStatus } from "./ipc_channels";
import type { UsbDeviceGroup } from "../serial/serial_types";

const CHANNEL_LIST_USB_DEVICES: IpcChannel = "obduck:list-usb-devices";
const CHANNEL_SECRET_STORE_STATUS: IpcChannel = "obduck:secret-store-status";
const EVENT_CHANNEL: ConsoleEventChannel = "obduck:event";

const METHODS = [
    "choose_directory",
    "project_create",
    "project_open",
    "project_migrate",
    "project_close",
    "project_get",
    "project_add_gauge",
    "project_add_bridge",
    "project_replace_gauge",
    "project_remove_device",
    "project_set_display_brightness",
    "devices_discover",
    "device_provision",
    "live_start",
    "live_stop",
    "hub_get_status",
    "hub_execute_command",
    "recording_start",
    "recording_stop",
    "recording_mark",
    "recording_list",
    "recording_export",
    "recording_series",
    "display_status",
    "display_identify",
    "display_install_plan",
    "display_install",
    "display_install_cancel"
] as const satisfies readonly IpcMethod[];

type UnlistedMethod = Exclude<IpcMethod, (typeof METHODS)[number]>;
const METHODS_ARE_COMPLETE: [UnlistedMethod] extends [never] ? true : never = true;

const invoke = <M extends IpcMethod>(method: M, request: IpcRequest<M>): Promise<IpcMethodResult<M>> =>
    ipcRenderer.invoke(`obduck:${method}`, request) as Promise<IpcMethodResult<M>>;

const build_api = (): ConsoleApi => {
    const api: Partial<Record<IpcMethod, unknown>> = {};
    for (const method of METHODS) {
        api[method] = (request: IpcRequest<typeof method>) => invoke(method, request);
    }
    return api as ConsoleApi;
};

const CONSOLE_BRIDGE: ConsoleBridge = {
    list_usb_devices: (): Promise<UsbDeviceGroup[]> => {
        return ipcRenderer.invoke(CHANNEL_LIST_USB_DEVICES) as Promise<UsbDeviceGroup[]>;
    },
    secret_store_status: (): Promise<SecretStoreStatus> => {
        return ipcRenderer.invoke(CHANNEL_SECRET_STORE_STATUS) as Promise<SecretStoreStatus>;
    },
    api: build_api(),
    on_event: (listener: (event: ConsoleEvent) => void): (() => void) => {
        const forward = (_event: IpcRendererEvent, payload: ConsoleEvent): void => {
            listener(payload);
        };
        ipcRenderer.on(EVENT_CHANNEL, forward);
        return () => {
            ipcRenderer.removeListener(EVENT_CHANNEL, forward);
        };
    },
    host_versions: {
        platform: process.platform,
        electron: process.versions["electron"] ?? "unknown",
        chrome: process.versions["chrome"] ?? "unknown",
        node: process.versions["node"] ?? "unknown"
    }
};

if (METHODS_ARE_COMPLETE) {
    contextBridge.exposeInMainWorld("obduck_console", CONSOLE_BRIDGE);
}
