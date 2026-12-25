// One live view: a subscription to a provisioned Hub's or Bridge's decoded telemetry, kept
// alive across cable bumps, with its backpressure visible.
//
// docs/17 § Live telemetry: `SubscribeTelemetry` names the dictionary the Console decodes with,
// and a device holding another refuses (invariant 1). Events are latest-wins: none is queued or
// replayed, and the device counts what it coalesced in `dropped_since_last`. The main process
// keeps the same rule toward the renderer: it forwards at most one event per flush interval,
// the latest, and counts the ones it replaced in `coalesced_in_console`. Both counts reach the
// renderer, so backpressure is visible rather than silent.
//
// A lost link is normal (a Hub restarts, a cable is bumped): the view says `reconnecting` and
// keeps trying until stopped. A refusal a retry cannot change (another dictionary, another
// protocol major) ends it as `failed`.
//
// The view runs over a `LiveSession`, in the Console a `ConnectionLease` on the device's one
// shared connection (`device_connection.ts`), so the Hub's commands can travel on the same
// connection while the view is live. Reconnecting is the connection's: the view asks it to
// connect, and resubscribes, because a subscription belongs to the connection it was made on.
//
// A group the device marks stale shows every member as no data, never some members a value
// (D-084 (2)), whatever an individual signal's `valid` says. An event waits here up to the flush
// interval, so each is stamped when offered and the time it waited is added to every age the
// device sent: the window then ages the group from an age that was true when it was forwarded.
//
// The project's dictionary labels the values only where the device proves it holds that one, as
// `provision_cli watch` does (`telemetry_view.ts`): a subscribe answer naming another hash is
// refused, and an event naming another hash ends the view as `failed` and is never forwarded.
// Each forwarded event carries the hash it named, so the window shows what the device proved.
//
// A stop is final. Whatever a reconnect was doing when it came, it sends no SubscribeTelemetry
// after it, says nothing after `stopped`, and a failure it then meets is not reported.
//
// A recording (D-095) taps the view: `set_tap` hands it every event as it arrives, after the
// dictionary check and before the coalescing, so it holds every event the view received, not
// only the ones the window was shown.

import type { ConsoleEvent, LiveGroup, LiveState, LiveTelemetry } from "../ipc/console_ipc";
import type { HelloResponse, SubscribeTelemetryResponse, TelemetryEvent } from "../protocol/messages";
import { hex_of } from "../provisioning/project_store";
import { DeviceRefusedError, LinkLostError } from "../provisioning/provision_session";
import { AGE_UNKNOWN } from "../provisioning/telemetry_view";
import type { DictionaryLabels } from "../provisioning/telemetry_view";
import { ConnectionClosedError } from "./device_connection";

/**
 * Names every group and signal in one event from the dictionary it was checked against.
 * `held_ms` is how long the event waited in the main process; it is added to every known age.
 */
export const decode_live_event = (event: TelemetryEvent, labels: DictionaryLabels, coalesced: number, held_ms = 0): LiveTelemetry => {
    const groups: LiveGroup[] = event.ages.map((age) => {
        const never_heard = age.age_ms >= AGE_UNKNOWN;
        const stale = age.stale || never_heard;
        return {
            group_index: age.acquisition_group,
            name: labels.groups[age.acquisition_group] ?? `group ${String(age.acquisition_group)}`,
            age_ms: never_heard ? null : age.age_ms + held_ms,
            max_age_ms: labels.group_max_age_ms[age.acquisition_group] ?? null,
            stale,
            signals: event.signals
                .filter((signal) => signal.acquisition_group === age.acquisition_group)
                .map((signal) => {
                    const label = labels.slots.get(signal.slot);
                    const shown = signal.valid && !stale;
                    return {
                        slot: signal.slot,
                        name: label?.name ?? `slot ${String(signal.slot)}`,
                        unit: label?.unit ?? "",
                        valid: shown,
                        value: shown ? signal.value : null
                    };
                })
        };
    });
    return {
        dictionary_sha256_hex: hex_of(event.dictionary_sha256),
        monotonic_us: event.monotonic_us,
        sequence: event.sequence,
        dropped_since_last: event.dropped_since_last,
        coalesced_in_console: coalesced,
        groups
    };
};

/** What a live view needs of its connection. `ConnectionLease` is the Console's. */
export interface LiveSession {
    connect(): Promise<HelloResponse>;
    readonly device: HelloResponse | null;
    on_telemetry(handler: ((event: TelemetryEvent) => void) | null): void;
    /** Called when a connected link dies other than by a release: the reconnect cue. */
    on_link_lost(handler: (() => void) | null): void;
    subscribe_telemetry(requested_hz: number, expected_dictionary_sha256: Uint8Array): Promise<SubscribeTelemetryResponse>;
    unsubscribe_telemetry(): Promise<void>;
    /** The view is done with the connection. */
    release(): Promise<void>;
}

export interface LiveViewOptions {
    live_id: string;
    session: LiveSession;
    labels: DictionaryLabels;
    requested_hz: number;
    emit: (event: ConsoleEvent) => void;
    /** Checked after every connect: throws when the device is not one this view may show. */
    check_device: (session: LiveSession) => Promise<void>;
    flush_interval_ms: number;
    reconnect_delay_ms: number;
    /** The main process's monotonic clock, ms; `performance.now()` unless a test gives one. */
    now_ms?: () => number;
}

/** The device named another dictionary than the one this view decodes with (invariant 1). */
export class DictionaryMismatchError extends Error {}

/** A failure no reconnect can repair. A connection shut down with its project is one. */
const is_permanent = (error: unknown): boolean => !(error instanceof LinkLostError) || error instanceof ConnectionClosedError;

const sleep = (ms: number): Promise<void> => new Promise((done) => setTimeout(done, ms));

export class LiveView {
    readonly #options: LiveViewOptions;
    #stopped = false;
    #granted_hz: number | null = null;
    #pending: TelemetryEvent | null = null;
    /** When `#pending` was offered, on `#now_ms()`. */
    #pending_at_ms = 0;
    #coalesced = 0;
    #flush_timer: ReturnType<typeof setTimeout> | null = null;
    #reconnecting = false;
    #phase: LiveState = "connecting";
    #tap: ((event: TelemetryEvent) => void) | null = null;

    constructor(options: LiveViewOptions) {
        this.#options = options;
    }

    /** The state the view last reported. */
    get phase(): LiveState {
        return this.#phase;
    }

    /** The rate the device granted the last subscription, or null before one. */
    get granted_hz(): number | null {
        return this.#granted_hz;
    }

    get requested_hz(): number {
        return this.#options.requested_hz;
    }

    /** The device's Hello on the view's connection, or null while it has none. */
    get device(): HelloResponse | null {
        return this.#options.session.device;
    }

    get labels(): DictionaryLabels {
        return this.#options.labels;
    }

    /** Every event the view accepts, as it arrives and before coalescing; null removes it. */
    set_tap(tap: ((event: TelemetryEvent) => void) | null): void {
        this.#tap = tap;
    }

    #now_ms(): number {
        return this.#options.now_ms === undefined ? performance.now() : this.#options.now_ms();
    }

    get live_id(): string {
        return this.#options.live_id;
    }

    /** Connects and subscribes once; a failure here is the caller's to report. */
    async start(): Promise<void> {
        this.#state("connecting", null);
        await this.#subscribe();
        // Only once live: a loss during the first attempt is the caller's failure, not a cue.
        this.#options.session.on_link_lost(() => {
            void this.#reconnect();
        });
    }

    async stop(): Promise<void> {
        if (this.#stopped) {
            return;
        }
        this.#stopped = true;
        this.#clear_flush();
        const session = this.#options.session;
        session.on_telemetry(null);
        session.on_link_lost(null);
        await session.unsubscribe_telemetry().catch(() => undefined);
        await session.release();
        this.#state("stopped", null);
    }

    /** Connects, checks and subscribes, stepping aside at each wait once the view is stopped. */
    async #subscribe(): Promise<void> {
        const session = this.#options.session;
        await session.connect();
        if (this.#stopped) {
            return;
        }
        await this.#options.check_device(session);
        // Checked again right before the request: a stop's UnsubscribeTelemetry, once asked
        // for, is never followed by a SubscribeTelemetry from this view.
        if (this.#stopped) {
            return;
        }
        session.on_telemetry((event) => {
            this.#offer(event);
        });
        const granted = await session.subscribe_telemetry(this.#options.requested_hz, this.#options.labels.identity);
        if (this.#stopped) {
            return;
        }
        const expected = hex_of(this.#options.labels.identity);
        const named = hex_of(granted.dictionary_sha256);
        if (named !== expected) {
            session.on_telemetry(null);
            throw new DictionaryMismatchError(
                `the device's subscription names dictionary ${named || "none"}, not the project's ${this.#options.labels.name} ${expected}`
            );
        }
        this.#granted_hz = granted.granted_hz;
        this.#state("live", null);
    }

    async #reconnect(): Promise<void> {
        if (this.#stopped || this.#reconnecting) {
            return;
        }
        this.#reconnecting = true;
        this.#clear_flush();
        this.#state("reconnecting", "the link went away");
        try {
            while (!this.#stopped) {
                await sleep(this.#options.reconnect_delay_ms);
                if (this.#stopped) {
                    return;
                }
                try {
                    await this.#subscribe();
                    return;
                } catch (error: unknown) {
                    if (this.#stopped) {
                        // A stop gave the lease back; what this attempt met then is not news.
                        return;
                    }
                    if (is_permanent(error)) {
                        this.#fail(error);
                        return;
                    }
                }
            }
        } finally {
            this.#reconnecting = false;
        }
    }

    #fail(error: unknown): void {
        if (this.#stopped) {
            return;
        }
        this.#stopped = true;
        this.#clear_flush();
        this.#options.session.on_link_lost(null);
        this.#options.session.on_telemetry(null);
        void this.#options.session.release();
        const message = error instanceof DeviceRefusedError || error instanceof Error ? error.message : String(error);
        this.#state("failed", message);
    }

    /** Latest wins: one pending event, flushed on a timer, the replaced ones counted. */
    #offer(event: TelemetryEvent): void {
        if (this.#stopped) {
            return;
        }
        const expected = hex_of(this.#options.labels.identity);
        const named = hex_of(event.dictionary_sha256);
        if (named !== expected) {
            // Values under a dictionary the view cannot prove it holds are not shown (invariant 1),
            // and a device that sends them is not one a retry makes right.
            this.#fail(new DictionaryMismatchError(
                `the device sent an event under dictionary ${named || "none"}, not the project's ${this.#options.labels.name} ${expected}`
            ));
            return;
        }
        // Before the coalescing: a recording holds every event, not the window's latest.
        this.#tap?.(event);
        if (this.#pending !== null) {
            this.#coalesced += 1;
        }
        this.#pending = event;
        this.#pending_at_ms = this.#now_ms();
        if (this.#flush_timer === null) {
            this.#flush_timer = setTimeout(() => {
                this.#flush();
            }, this.#options.flush_interval_ms);
        }
    }

    #flush(): void {
        this.#flush_timer = null;
        const event = this.#pending;
        if (event === null || this.#stopped) {
            return;
        }
        this.#pending = null;
        const coalesced = this.#coalesced;
        this.#coalesced = 0;
        const held_ms = Math.max(0, Math.round(this.#now_ms() - this.#pending_at_ms));
        this.#options.emit({
            type: "live_telemetry",
            live_id: this.#options.live_id,
            telemetry: decode_live_event(event, this.#options.labels, coalesced, held_ms)
        });
    }

    #clear_flush(): void {
        if (this.#flush_timer !== null) {
            clearTimeout(this.#flush_timer);
            this.#flush_timer = null;
        }
        this.#pending = null;
    }

    #state(state: LiveState, message: string | null): void {
        this.#phase = state;
        if (state === "stopped" || state === "failed") {
            this.#tap = null;
        }
        this.#options.emit({
            type: "live_state",
            live_id: this.#options.live_id,
            state,
            message,
            dictionary: { name: this.#options.labels.name, sha256_hex: hex_of(this.#options.labels.identity) },
            granted_hz: state === "live" ? this.#granted_hz : null
        });
    }
}
