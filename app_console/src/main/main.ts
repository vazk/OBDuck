// Electron main process.
//
// W0 scope: open one window and expose the two adapters this wave delivers, so the window
// can prove they run in the real application. There is no project model, no provisioning
// wizard and no telemetry view here — those are steps 6 to 8.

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
