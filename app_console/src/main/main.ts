// Electron main process: the entry point, and nothing else.
//
// It registers the IPC handlers and opens the window. Everything those handlers serve is wired
// in `console_window.ts` and decided in `console_service.ts`: the project model and its keys,
// discovery by Hello, the provisioning wizard, the live view, the Hub's step 7 commands and
// step 8's recordings, all over the typed contract in `../ipc/console_ipc.ts`.
//
// D-088: one Console at a time. A second launch brings this one's window forward, or opens one
// when every window was closed, and exits (`single_instance.ts`), and the open project's lock is let go as the process quits.
//
// D-095: a recording running when the Console quits is ended first, as `console_closed`, with
// its end record flushed; the quit waits for that, at most `QUIT_RECORDING_WAIT_MS`.

import { app, BrowserWindow } from "electron";
import {
    create_console_window,
    recording_running,
    register_ipc_handlers,
    release_project_lock_now,
    stop_recording_for_quit
} from "./console_window";
import { claim_single_instance } from "./single_instance";

const QUIT_RECORDING_WAIT_MS = 3000;

let main_window: BrowserWindow | null = null;
let recording_ended_for_quit = false;

const open_main_window = (): void => {
    main_window = create_console_window();
    main_window.on("closed", () => {
        main_window = null;
    });
};

if (claim_single_instance(app, () => main_window, open_main_window)) {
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

    app.on("before-quit", (event) => {
        if (recording_ended_for_quit || !recording_running()) {
            return;
        }
        event.preventDefault();
        recording_ended_for_quit = true;
        const waited = new Promise<void>((done) => setTimeout(done, QUIT_RECORDING_WAIT_MS));
        void Promise.race([stop_recording_for_quit(), waited]).finally(() => {
            app.quit();
        });
    });

    app.on("will-quit", () => {
        release_project_lock_now();
    });
}
