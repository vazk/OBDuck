// Electron main process: the entry point, and nothing else.
//
// It registers the IPC handlers and opens the window. Everything those handlers serve is wired
// in `console_window.ts` and decided in `console_service.ts`: the project model and its keys,
// discovery by Hello, the provisioning wizard, the live view, and the Hub's step 7 commands, all
// over the typed contract in `../ipc/console_ipc.ts`. Log retrieval is step 8 and is not here.

import { app, BrowserWindow } from "electron";
import { create_console_window, register_ipc_handlers } from "./console_window";

let main_window: BrowserWindow | null = null;

const open_main_window = (): void => {
    main_window = create_console_window();
    main_window.on("closed", () => {
        main_window = null;
    });
};

void app.whenReady().then(() => {
    register_ipc_handlers();
    open_main_window();

    app.on("activate", () => {
        if (BrowserWindow.getAllWindows().length === 0) {
            open_main_window();
        }
    });
});

app.on("window-all-closed", () => {
    if (process.platform !== "darwin") {
        app.quit();
    }
});
