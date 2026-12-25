// D-088: the Console runs as a single instance. A second launch hands its turn to the first,
// which brings its window forward, or opens one when none is open (on macOS the Console keeps
// running with every window closed), and exits.
//
// Kept free of Electron imports so it is tested on the host; `main.ts` passes in `app`.

/** The part of Electron's `app` this uses. */
export interface SingleInstanceApp {
    requestSingleInstanceLock(): boolean;
    quit(): void;
    on(event: "second-instance", listener: () => void): unknown;
}

/** The part of a `BrowserWindow` this uses. */
export interface FocusableWindow {
    isMinimized(): boolean;
    restore(): void;
    show(): void;
    focus(): void;
}

/** Restores, shows and focuses the window, if there is one. */
export const bring_forward = (window: FocusableWindow | null): void => {
    if (window === null) {
        return;
    }
    if (window.isMinimized()) {
        window.restore();
    }
    window.show();
    window.focus();
};

/**
 * Takes the single-instance lock. True: this is the only Console, and a later launch brings
 * `current_window()` forward, or calls `open_window` when there is none. Electron emits
 * `second-instance` only after `ready`, so a window can always be opened then. False: another
 * Console runs; this one has asked to quit and must open nothing.
 */
export const claim_single_instance = (
    app: SingleInstanceApp,
    current_window: () => FocusableWindow | null,
    open_window: () => void
): boolean => {
    if (!app.requestSingleInstanceLock()) {
        app.quit();
        return false;
    }
    app.on("second-instance", () => {
        const window = current_window();
        if (window === null) {
            open_window();
            return;
        }
        bring_forward(window);
    });
    return true;
};
