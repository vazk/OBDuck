// Electron main process: the entry point, and nothing else.
//
// It registers the IPC handlers and opens the window. Everything those handlers serve is wired
// in `console_window.ts` and decided in `console_service.ts`: the project model and its keys,
// discovery by Hello, the provisioning wizard, the live view, and the Hub's step 7 commands, all
// over the typed contract in `../ipc/console_ipc.ts`. Log retrieval is step 8 and is not here.
//
// D-088: one Console at a time. A second launch brings this one's window forward and exits
// (`single_instance.ts`), and the open project's lock is let go as the process quits.

import { app, BrowserWindow } from "electron";
import { create_console_window, register_ipc_handlers, release_project_lock_now } from "./console_window";
import { claim_single_instance } from "./single_instance";

let main_window: BrowserWindow | null = null;

const open_main_window = (): void => {
    main_window = create_console_window();
    main_window.on("closed", () => {
        main_window = null;
    });
};

if (claim_single_instance(app, () => main_window)) {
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

    app.on("will-quit", () => {
        release_project_lock_now();
    });
}
