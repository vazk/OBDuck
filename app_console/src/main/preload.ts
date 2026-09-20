// Preload script. Runs sandboxed, with context isolation on.
//
// Only `require("electron")` is available here, so the channel names are written out as
// literals and typed against `IpcChannel` — a type-only import, erased at compile time, so
// nothing is required at runtime.

import { contextBridge, ipcRenderer } from "electron";
import type { IpcChannel, SecretStoreStatus } from "./ipc_channels";
import type { UsbDeviceGroup } from "../serial/serial_types";

const CHANNEL_LIST_USB_DEVICES: IpcChannel = "obduck:list-usb-devices";
const CHANNEL_SECRET_STORE_STATUS: IpcChannel = "obduck:secret-store-status";

const CONSOLE_BRIDGE = {
    list_usb_devices: (): Promise<UsbDeviceGroup[]> => {
        return ipcRenderer.invoke(CHANNEL_LIST_USB_DEVICES) as Promise<UsbDeviceGroup[]>;
    },
    secret_store_status: (): Promise<SecretStoreStatus> => {
        return ipcRenderer.invoke(CHANNEL_SECRET_STORE_STATUS) as Promise<SecretStoreStatus>;
    },
    host_versions: {
        platform: process.platform,
        electron: process.versions["electron"] ?? "unknown",
        chrome: process.versions["chrome"] ?? "unknown",
        node: process.versions["node"] ?? "unknown"
    }
};

contextBridge.exposeInMainWorld("obduck_console", CONSOLE_BRIDGE);
