// D-088: the Console runs as a single instance. A second launch hands its turn to the first,
// which brings its window forward, and exits.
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
 * `current_window()` forward. False: another Console runs; this one has asked to quit and must
 * open nothing.
 */
export const claim_single_instance = (
    app: SingleInstanceApp,
    current_window: () => FocusableWindow | null
): boolean => {
    if (!app.requestSingleInstanceLock()) {
        app.quit();
        return false;
    }
    app.on("second-instance", () => {
        bring_forward(current_window());
    });
    return true;
};
