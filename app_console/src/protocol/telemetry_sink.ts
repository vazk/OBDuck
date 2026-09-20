// The Console's end of telemetry backpressure.
//
// The Hub drops intermediate events rather than blocking acquisition, and the specification
// says the next event is current state with no replay of what was missed. The Console must
// behave the same way for the same reason one step further down the chain: if the renderer
// is slower than events arrive, queueing them turns a slow frame into a growing backlog of
// values that are already wrong by the time they are drawn.
//
// So this holds one event. A new one replaces whatever has not been rendered and counts the
// replacement, and the render loop asks for the latest when it is ready.

import type { TelemetryEvent } from "./messages";

export class TelemetrySink {
    private latest: TelemetryEvent | null = null;
    private received = 0;
    private rendered = 0;
    private coalesced = 0;
    private reported_drops = 0;

    /** Called for every `TelemetryEvent` that arrives. Never queues and never blocks. */
    accept(event: TelemetryEvent): void {
        if (this.latest !== null) {
            this.coalesced += 1;
        }
        this.latest = event;
        this.received += 1;
        this.reported_drops += event.dropped_since_last;
    }

    /** Called by the render loop. Returns null when nothing new has arrived. */
    take(): TelemetryEvent | null {
        const event = this.latest;
        this.latest = null;
        if (event !== null) {
            this.rendered += 1;
        }
        return event;
    }

    get pending(): boolean {
        return this.latest !== null;
    }

    get received_total(): number {
        return this.received;
    }

    get rendered_total(): number {
        return this.rendered;
    }

    /** Events this Console replaced before rendering them. */
    get coalesced_total(): number {
        return this.coalesced;
    }

    /**
     * Events the *device* dropped, summed from `dropped_since_last`.
     *
     * Worth showing in the UI: it separates "my laptop is slow" from "the Hub could not keep
     * up", and the specification makes the second one expected rather than an error.
     */
    get device_dropped_total(): number {
        return this.reported_drops;
    }

    reset(): void {
        this.latest = null;
        this.received = 0;
        this.rendered = 0;
        this.coalesced = 0;
        this.reported_drops = 0;
    }
}
