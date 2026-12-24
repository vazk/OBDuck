// One live view over a session the test drives by hand: which dictionary it accepts values
// under (invariant 1), and what a stop does to a reconnect that is still under way.

import { readFile } from "node:fs/promises";
import { resolve } from "node:path";

import { describe, expect, it } from "vitest";

import type { ConsoleEvent } from "../ipc/console_ipc";
import type { HelloResponse, SubscribeTelemetryResponse, TelemetryEvent } from "../protocol/messages";
import { PROVISIONING_STATE, STATUS_CODE } from "../protocol/usb_constants";
import { read_dictionary_labels } from "../provisioning/telemetry_view";
import type { DictionaryLabels } from "../provisioning/telemetry_view";
import { DictionaryMismatchError, LiveView } from "./live_view";
import type { LiveSession, LiveViewOptions } from "./live_view";

const DICTIONARY_PATH = resolve(__dirname, "../../../schema/generated/sigdict_canonical_v1.txt");

const hex = (bytes: Uint8Array): string => Buffer.from(bytes).toString("hex");

const HELLO: HelloResponse = {
    status: { status: STATUS_CODE.OK, detail_code: 0, human_detail: "" },
    device_kind: 1,
    hardware_revision: "sim",
    firmware_version: "sim",
    supported: null,
    provisioning_state: PROVISIONING_STATE.PROVISIONED,
    factory_wifi_mac: new Uint8Array(6),
    device_id: new Uint8Array(16).fill(1),
    project_id: new Uint8Array(16).fill(2),
    project_revision: 3,
    limits: null,
    pending_transaction_id: new Uint8Array(0)
};

/** A session whose every step the test can see, and whose connect it can hold. */
class ScriptedSession implements LiveSession {
    device: HelloResponse | null = null;
    telemetry: ((event: TelemetryEvent) => void) | null = null;
    lost: (() => void) | null = null;
    subscribes = 0;
    unsubscribes = 0;
    released = false;
    /** What the device's subscribe answer names; the labels' identity unless set. */
    answer_sha256: Uint8Array | null = null;
    /** When set, the next connect waits for the test to call `let_connect()`. */
    hold_connect = false;
    #held: (() => void) | null = null;
    connect_waiting = false;
    /** Thrown by the held connect once it is let go. */
    fail_held_connect: Error | null = null;
    readonly #identity: Uint8Array;

    constructor(identity: Uint8Array) {
        this.#identity = identity;
    }

    async connect(): Promise<HelloResponse> {
        if (this.hold_connect) {
            this.hold_connect = false;
            this.connect_waiting = true;
            await new Promise<void>((done) => {
                this.#held = done;
            });
            this.connect_waiting = false;
            if (this.fail_held_connect !== null) {
                throw this.fail_held_connect;
            }
        }
        this.device = HELLO;
        return HELLO;
    }

    let_connect(): void {
        this.#held?.();
    }

    on_telemetry(handler: ((event: TelemetryEvent) => void) | null): void {
        this.telemetry = handler;
    }

    on_link_lost(handler: (() => void) | null): void {
        this.lost = handler;
    }

    subscribe_telemetry(): Promise<SubscribeTelemetryResponse> {
        this.subscribes += 1;
        return Promise.resolve({
            status: { status: STATUS_CODE.OK, detail_code: 0, human_detail: "" },
            granted_hz: 10,
            dictionary_sha256: this.answer_sha256 ?? this.#identity,
            max_signals_per_event: 16
        });
    }

    unsubscribe_telemetry(): Promise<void> {
        this.unsubscribes += 1;
        return Promise.resolve();
    }

    release(): Promise<void> {
        this.released = true;
        return Promise.resolve();
    }

    /** The link dies: the device is gone until the next connect. */
    pull(): void {
        this.device = null;
        this.lost?.();
    }
}

const sleep = (ms: number): Promise<void> => new Promise((done) => setTimeout(done, ms));

const wait_for = async (predicate: () => boolean, what: string): Promise<void> => {
    const deadline = Date.now() + 2000;
    while (!predicate()) {
        if (Date.now() > deadline) {
            throw new Error(`timed out waiting for ${what}`);
        }
        await sleep(2);
    }
};

const setup = async (
    change: Partial<LiveViewOptions> = {}
): Promise<{ labels: DictionaryLabels; session: ScriptedSession; view: LiveView; events: ConsoleEvent[] }> => {
    const labels = read_dictionary_labels(Uint8Array.from(await readFile(DICTIONARY_PATH)));
    const session = new ScriptedSession(labels.identity);
    const events: ConsoleEvent[] = [];
    const view = new LiveView({
        live_id: "live-1",
        session,
        labels,
        requested_hz: 10,
        emit: (event) => {
            events.push(event);
        },
        check_device: () => Promise.resolve(),
        flush_interval_ms: 5,
        reconnect_delay_ms: 5,
        ...change
    });
    return { labels, session, view, events };
};

const states = (events: ConsoleEvent[]): string[] => events.flatMap((event) => (event.type === "live_state" ? [event.state] : []));

const event_under = (dictionary_sha256: Uint8Array, sequence: number): TelemetryEvent => ({
    dictionary_sha256,
    monotonic_us: sequence * 1000,
    sequence,
    dropped_since_last: 0,
    signals: [{ slot: 0, value: 3000, acquisition_group: 0, valid: true }],
    ages: [{ acquisition_group: 0, age_ms: 20, stale: false }]
});

describe("the dictionary a live view accepts values under (invariant 1)", () => {
    it("refuses a subscribe answer naming another dictionary", async () => {
        const { session, view, events } = await setup();
        session.answer_sha256 = new Uint8Array(32).fill(0xee);
        await expect(view.start()).rejects.toBeInstanceOf(DictionaryMismatchError);
        await expect(view.start()).rejects.toThrow(/ee{31}/u);
        expect(states(events)).not.toContain("live");
    });

    it("forwards an event under the project's dictionary with the hash it proved, and fails on one under another", async () => {
        const { labels, session, view, events } = await setup();
        await view.start();
        session.telemetry?.(event_under(labels.identity, 1));
        await wait_for(() => events.some((event) => event.type === "live_telemetry"), "telemetry");
        const forwarded = events.find((event) => event.type === "live_telemetry");
        expect(forwarded?.type === "live_telemetry" ? forwarded.telemetry.dictionary_sha256_hex : null).toBe(hex(labels.identity));

        session.telemetry?.(event_under(new Uint8Array(32).fill(0xab), 2));
        await sleep(20);
        const sequences = events.flatMap((event) => (event.type === "live_telemetry" ? [event.telemetry.sequence] : []));
        expect(sequences).toEqual([1]);
        const last = events.at(-1);
        expect(last).toMatchObject({ type: "live_state", state: "failed" });
        expect(last?.type === "live_state" ? last.message : "").toContain("ab".repeat(32));
        expect(session.released).toBe(true);
    });

    it("gives each group its strictest member's max age, for the window to age it by (D-084 (2))", async () => {
        const { labels, session, view, events } = await setup();
        await view.start();
        // passive_engine and passive_vehicle allow 200 ms; polled_obd's strictest member 1500 ms.
        expect(labels.group_max_age_ms).toEqual([200, 200, 1500]);
        session.telemetry?.({
            ...event_under(labels.identity, 1),
            ages: [{ acquisition_group: 0, age_ms: 20, stale: false }, { acquisition_group: 2, age_ms: 300, stale: false }]
        });
        await wait_for(() => events.some((event) => event.type === "live_telemetry"), "telemetry");
        const forwarded = events.find((event) => event.type === "live_telemetry");
        const groups = forwarded?.type === "live_telemetry" ? forwarded.telemetry.groups : [];
        expect(groups.map((group) => [group.name, group.max_age_ms])).toEqual([["passive_engine", 200], ["polled_obd", 1500]]);
    });
});

describe("the time an event waits in the main process", () => {
    it("is added to every group age the device sent, and a group never heard stays so", async () => {
        let clock = 1000;
        const { labels, session, view, events } = await setup({ now_ms: () => clock });
        await view.start();
        session.telemetry?.({
            ...event_under(labels.identity, 1),
            ages: [{ acquisition_group: 0, age_ms: 20, stale: false }, { acquisition_group: 2, age_ms: 0xffffffff, stale: true }]
        });
        // Held 40 ms on the main process's clock before the flush forwards it.
        clock = 1040;
        await wait_for(() => events.some((event) => event.type === "live_telemetry"), "telemetry");
        const forwarded = events.find((event) => event.type === "live_telemetry");
        const groups = forwarded?.type === "live_telemetry" ? forwarded.telemetry.groups : [];
        expect(groups.map((group) => group.age_ms)).toEqual([60, null]);
    });

    it("is measured from the latest event offered, not the first one it replaced", async () => {
        let clock = 1000;
        const { labels, session, view, events } = await setup({ now_ms: () => clock });
        await view.start();
        session.telemetry?.(event_under(labels.identity, 1));
        clock = 1030;
        session.telemetry?.(event_under(labels.identity, 2));
        clock = 1035;
        await wait_for(() => events.some((event) => event.type === "live_telemetry"), "telemetry");
        const forwarded = events.find((event) => event.type === "live_telemetry");
        expect(forwarded?.type === "live_telemetry" ? forwarded.telemetry.groups[0]?.age_ms : null).toBe(25);
    });
});

describe("a stop during the first subscribe", () => {
    it("sends no SubscribeTelemetry when the stop comes while the device is being checked", async () => {
        let stop: (() => Promise<void>) | null = null;
        const { session, view, events } = await setup({
            check_device: async () => {
                await stop?.();
            }
        });
        stop = () => view.stop();
        await view.start();
        expect(session.subscribes).toBe(0);
        expect(states(events)).toEqual(["connecting", "stopped"]);
    });
});

describe("a stop while a reconnect is under way", () => {
    it("never resubscribes and never says live after stopped", async () => {
        const { session, view, events } = await setup();
        await view.start();
        expect(session.subscribes).toBe(1);

        session.hold_connect = true;
        session.pull();
        await wait_for(() => session.connect_waiting, "the reconnect's connect");
        await view.stop();
        session.let_connect();
        await sleep(30);

        expect(session.subscribes).toBe(1);
        expect(states(events)).toEqual(["connecting", "live", "reconnecting", "stopped"]);
    });

    it("does not report a reconnect that fails after the stop as a failure", async () => {
        const { session, view, events } = await setup();
        await view.start();
        session.hold_connect = true;
        session.pull();
        await wait_for(() => session.connect_waiting, "the reconnect's connect");
        // The stop gave the lease back, so the held connect is refused when it resumes.
        session.fail_held_connect = new Error("this lease was released");
        await view.stop();
        session.let_connect();
        await sleep(30);
        expect(states(events).at(-1)).toBe("stopped");
    });
});
