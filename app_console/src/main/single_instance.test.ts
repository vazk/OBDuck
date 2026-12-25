// D-088: a second Console launch focuses the first window, or opens one, and exits.

import { describe, expect, it } from "vitest";

import { claim_single_instance } from "./single_instance";
import type { FocusableWindow, SingleInstanceApp } from "./single_instance";

interface FakeApp {
    app: SingleInstanceApp;
    quits: () => number;
    launch_again: () => void;
}

/** Electron's `app`, as far as the lock goes: granted or not, and a second launch on cue. */
const fake_app = (granted: boolean): FakeApp => {
    let quits = 0;
    let second_instance: (() => void) | null = null;
    const app: SingleInstanceApp = {
        // eslint-disable-next-line @typescript-eslint/naming-convention -- Electron's own method name
        requestSingleInstanceLock: () => granted,
        quit: () => {
            quits += 1;
        },
        on: (event, listener) => {
            expect(event).toBe("second-instance");
            second_instance = listener;
            return app;
        }
    };
    return { app, quits: () => quits, launch_again: () => second_instance?.() };
};

const fake_window = (): { window: FocusableWindow; calls: string[] } => {
    const calls: string[] = [];
    let minimized = true;
    const window: FocusableWindow = {
        // eslint-disable-next-line @typescript-eslint/naming-convention -- Electron's own method name
        isMinimized: () => minimized,
        restore: () => {
            minimized = false;
            calls.push("restore");
        },
        show: () => calls.push("show"),
        focus: () => calls.push("focus")
    };
    return { window, calls };
};

describe("claim_single_instance", () => {
    it("quits a second Console and opens nothing", () => {
        const fake = fake_app(false);
        let opened = 0;
        expect(claim_single_instance(fake.app, () => null, () => {
            opened += 1;
        })).toBe(false);
        expect(fake.quits()).toBe(1);
        expect(opened).toBe(0);
    });

    it("keeps the first Console, and brings its window forward when another is launched", () => {
        const fake = fake_app(true);
        const { window, calls } = fake_window();
        expect(claim_single_instance(fake.app, () => window, () => {
            throw new Error("a window is open; none is opened");
        })).toBe(true);
        expect(fake.quits()).toBe(0);
        expect(calls).toStrictEqual([]);

        fake.launch_again();
        expect(calls).toStrictEqual(["restore", "show", "focus"]);
        fake.launch_again();
        expect(calls).toStrictEqual(["restore", "show", "focus", "show", "focus"]);
    });

    it("opens a window on a later launch while none is open", () => {
        const fake = fake_app(true);
        let current: FocusableWindow | null = null;
        let opened = 0;
        const { window, calls } = fake_window();
        expect(claim_single_instance(fake.app, () => current, () => {
            opened += 1;
            current = window;
        })).toBe(true);
        fake.launch_again();
        expect(opened).toBe(1);
        // The window just opened is the one shown; a later launch brings it forward.
        fake.launch_again();
        expect(opened).toBe(1);
        expect(calls).toStrictEqual(["restore", "show", "focus"]);
    });
});
