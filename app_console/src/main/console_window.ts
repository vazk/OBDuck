// Window creation and the IPC surface, kept out of `main.ts` so the startup smoke check in
// `../verify/host_check.ts` exercises the same code the real application runs rather than a
// parallel copy of it.

import { join } from "node:path";
import { app, BrowserWindow, ipcMain } from "electron";
import { list_usb_devices } from "../serial/port_discovery";
import { create_safe_storage_backend } from "../secret_store/safe_storage_backend";
import { default_store_file_path, SecretStore } from "../secret_store/secret_store";
import { IPC_LIST_USB_DEVICES, IPC_SECRET_STORE_STATUS } from "./ipc_channels";
import type { SecretStoreStatus } from "./ipc_channels";

const WINDOW_WIDTH = 1280;
const WINDOW_HEIGHT = 820;
const WINDOW_MINIMUM_WIDTH = 760;
const WINDOW_MINIMUM_HEIGHT = 640;

/**
 * Report whether the OS protected-secret store is usable, without touching any secret.
 *
 * The store file is opened so a corrupt or unreadable store surfaces at startup rather than
 * in the middle of provisioning. No value is read and none is logged.
 */
export const read_secret_store_status = async (): Promise<SecretStoreStatus> => {
    const backend = create_safe_storage_backend();
    const store = new SecretStore(default_store_file_path(app.getPath("userData")), backend);

    try {
        await store.load();
    } catch (error: unknown) {
        return {
            backend: backend.describe(),
            is_available: backend.is_available(),
            store_file_path: store.store_file_path,
            reference_count: 0,
            error: error instanceof Error ? error.message : String(error)
        };
    }

    return {
        backend: backend.describe(),
        is_available: backend.is_available(),
        store_file_path: store.store_file_path,
        reference_count: store.list_references().length,
        error: null
    };
};

export const register_ipc_handlers = (): void => {
    ipcMain.handle(IPC_LIST_USB_DEVICES, async () => list_usb_devices());
    ipcMain.handle(IPC_SECRET_STORE_STATUS, async () => read_secret_store_status());
};

/** Create the Console window. `show: false` is what the startup smoke check uses. */
export const create_console_window = (options: { show?: boolean } = {}): BrowserWindow => {
    const window = new BrowserWindow({
        width: WINDOW_WIDTH,
        height: WINDOW_HEIGHT,
        minWidth: WINDOW_MINIMUM_WIDTH,
        minHeight: WINDOW_MINIMUM_HEIGHT,
        show: options.show ?? true,
        title: "OBDuck Console",
        webPreferences: {
            preload: join(__dirname, "preload.js"),
            contextIsolation: true,
            nodeIntegration: false,
            sandbox: true
        }
    });

    void window.loadFile(join(__dirname, "..", "renderer", "index.html"));
    return window;
};
