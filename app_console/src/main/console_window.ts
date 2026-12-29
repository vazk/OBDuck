// Window creation and the IPC surface, kept out of `main.ts` so the startup smoke check in
// `../verify/host_check.ts` exercises the same code the real application runs rather than a
// parallel copy of it.
//
// This file only wires real things into `ConsoleService`: Electron's `safeStorage` behind the
// one `SecretStore`, `node-serialport` behind `SerialLink`, the directory dialog, and
// `webContents.send` for events. The logic is in `console_service.ts`, tested without Electron.

import { readFile } from "node:fs/promises";
import { join, resolve } from "node:path";
import { app, BrowserWindow, dialog, ipcMain } from "electron";
import { CONSOLE_EVENT_CHANNEL } from "../ipc/console_ipc";
import type { ConsoleEvent } from "../ipc/console_ipc";
import { SerialLink } from "../provisioning/serial_link";
import { list_usb_devices } from "../serial/port_discovery";
import { create_safe_storage_backend } from "../secret_store/safe_storage_backend";
import type { EncryptionBackend } from "../secret_store/secret_store";
import { default_store_file_path, SecretStore } from "../secret_store/secret_store";
import { ConsoleService } from "./console_service";
import type { ConsoleServiceDependencies } from "./console_service";
import { IPC_LIST_USB_DEVICES, IPC_SECRET_STORE_STATUS } from "./ipc_channels";
import type { SecretStoreStatus } from "./ipc_channels";
import { register_console_ipc } from "./ipc_router";

const WINDOW_WIDTH = 1280;
const WINDOW_HEIGHT = 820;
const WINDOW_MINIMUM_WIDTH = 760;
const WINDOW_MINIMUM_HEIGHT = 640;

/** The canonical dictionary the Console provisions and decodes with, from the repository's
 * generated schema. A packaged build will carry its own copy (V1 packaging). */
const DICTIONARY_PATH = resolve(__dirname, "../../../schema/generated/sigdict_canonical_v1.txt");

/** Probes give up fast: a silent interface is the answer, not a fault. */
const PROBE_TIMEOUT_MS = 1500;
/** At most this often does a live view forward its latest event to the renderer. */
const LIVE_FLUSH_INTERVAL_MS = 50;
const LIVE_RECONNECT_DELAY_MS = 500;
/** How many times one ExecuteCommand's bytes go out, same request ID, before the Console says
 * it had no answer. */
const COMMAND_ATTEMPTS = 3;

/**
 * Report whether the OS protected-secret store is usable, without touching any secret.
 *
 * The store file is opened so a corrupt or unreadable store surfaces at startup rather than
 * in the middle of provisioning. No value is read and none is logged.
 */
export const read_secret_store_status = async (
    store: SecretStore,
    backend: EncryptionBackend,
    loaded: Promise<void>
): Promise<SecretStoreStatus> => {
    try {
        await loaded;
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

const broadcast_event = (event: ConsoleEvent): void => {
    for (const window of BrowserWindow.getAllWindows()) {
        window.webContents.send(CONSOLE_EVENT_CHANNEL, event);
    }
};

const choose_directory = async (purpose: "create" | "open"): Promise<string | null> => {
    const result = await dialog.showOpenDialog({
        title: purpose === "create" ? "Choose a folder for the new project" : "Open a project folder",
        properties: purpose === "create" ? ["openDirectory", "createDirectory"] : ["openDirectory"]
    });
    return result.canceled ? null : (result.filePaths[0] ?? null);
};

let registered = false;
let console_service: ConsoleService | null = null;

/** D-088: as the process quits, the open project's lock goes with it. */
export const release_project_lock_now = (): void => {
    console_service?.release_project_lock_now();
};

/** D-095: whether quitting must first end a recording. */
export const recording_running = (): boolean => console_service?.recording_running === true;

/** Ends the running recording as `console_closed`: its end record written and flushed. */
export const stop_recording_for_quit = async (): Promise<void> => {
    await console_service?.stop_recording_for_quit();
};

/** What a local capture script may put in place of the real ports, to show the window with a
 * simulated Gauge. The product passes nothing. */
export type IpcHandlerOverrides = Partial<Pick<ConsoleServiceDependencies, "list_usb_devices" | "make_link" | "console_layouts_root">>;

export const register_ipc_handlers = (overrides: IpcHandlerOverrides = {}): void => {
    if (registered) {
        return;
    }
    registered = true;

    // One store for the whole process: two instances over one file would each write their own
    // snapshot and lose the other's keys.
    const backend = create_safe_storage_backend();
    const secret_store = new SecretStore(default_store_file_path(app.getPath("userData")), backend);
    const loaded = secret_store.load();
    // Surfaced by every call that needs the store; the status channel reports it too.
    loaded.catch(() => undefined);

    const service = new ConsoleService({
        secret_store,
        secret_store_available: () => backend.is_available(),
        list_usb_devices,
        make_link: (open_path) => new SerialLink(open_path),
        load_dictionary: async () => Uint8Array.from(await readFile(DICTIONARY_PATH)),
        // A Gauge outside the open project keeps its layouts here, beside the secret store.
        console_layouts_root: app.getPath("userData"),
        choose_directory,
        emit: broadcast_event,
        session_options: {},
        command_attempts: COMMAND_ATTEMPTS,
        probe_options: { request_timeout_ms: PROBE_TIMEOUT_MS, reconnect_attempts: 1, reconnect_delay_ms: 100 },
        live_flush_interval_ms: LIVE_FLUSH_INTERVAL_MS,
        live_reconnect_delay_ms: LIVE_RECONNECT_DELAY_MS,
        recording: { console_version: app.getVersion() },
        ...overrides
    });
    console_service = service;

    ipcMain.handle(IPC_LIST_USB_DEVICES, async () => list_usb_devices());
    ipcMain.handle(IPC_SECRET_STORE_STATUS, async () => read_secret_store_status(secret_store, backend, loaded));
    register_console_ipc(
        {
            handle: (channel, listener) => {
                ipcMain.handle(channel, async (event, request: unknown) => {
                    try {
                        await loaded;
                    } catch (error: unknown) {
                        const message = error instanceof Error ? error.message : String(error);
                        return { ok: false, error: { code: "SECRET_STORE_UNAVAILABLE", message, detail: null } };
                    }
                    return listener(event, request);
                });
            }
        },
        service
    );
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
