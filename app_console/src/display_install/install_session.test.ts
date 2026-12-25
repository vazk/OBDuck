// The install session's cancel: once its signal aborts, it stops at its next await and nothing
// more reaches the Gauge. The Gauge is a `SimulatedGauge` used directly as the session's link,
// with no `InstallLink` around it, so only the session's own hook can stop it.

import { describe, expect, it } from "vitest";

import { SimulatedGauge } from "../main/simulated_gauge";
import { OBJECT_TYPE } from "../protocol/usb_constants";
import { sha256_of } from "./install_plan";
import type { InstallPlan } from "./install_plan";
import { LinkLostError } from "../provisioning/provision_session";
import { DisplayInstallSession, InstallCancelledError } from "./install_session";

const HARDWARE = "waveshare-amoled-143";
const DEVICE_ID = new Uint8Array(16).fill(0x1f);
const DICTIONARY_SHA256 = new Uint8Array(32).fill(0xdd);

/** A Gauge that holds a project's stable ID and dictionary, as after provisioning. */
const provisioned_gauge = (): SimulatedGauge => {
    const gauge = new SimulatedGauge({ hardware: HARDWARE, max_chunk_bytes: 32 });
    gauge.device.device_id = DEVICE_ID;
    gauge.device.revision = 1;
    gauge.holds_other_dictionary = DICTIONARY_SHA256;
    return gauge;
};

/** A plan the session takes to this Gauge. The bytes are never committed here, so they need not
 * decode as a bundle. */
const plan_of = (size: number): InstallPlan => {
    const bundle = Uint8Array.from({ length: size }, (_, index) => index & 0xff);
    const sha256 = sha256_of(bundle);
    return {
        bundle,
        manifest: {
            object_id: sha256,
            object_type: OBJECT_TYPE.DISPLAY_BUNDLE,
            target_device_id: DEVICE_ID,
            target_hw: HARDWARE,
            format_version: 1,
            encoded_size: size,
            decoded_size_limit: size,
            sha256
        },
        transaction_id: new Uint8Array(16).fill(0x7a),
        display_profile: 2,
        dictionary_sha256: DICTIONARY_SHA256
    };
};

const session_on = (gauge: SimulatedGauge, signal: AbortSignal): DisplayInstallSession =>
    new DisplayInstallSession(gauge, { request_timeout_ms: 50, reconnect_attempts: 3, reconnect_delay_ms: 1, slcan_probe_ms: 1, signal });

describe("a Gauge that never comes back", () => {
    it("is given up after the session's silence limit, however many retries each loop allows", async () => {
        const gauge = provisioned_gauge();
        gauge.pull_cable_after_chunks = 2;
        gauge.replug_after_ms = null;
        // Nested, these retries alone would hold the port for 25 x 25 opens x 5 ms, over 3 s.
        const session = new DisplayInstallSession(gauge, {
            request_timeout_ms: 50, reconnect_attempts: 25, reconnect_delay_ms: 5, slcan_probe_ms: 1, give_up_after_ms: 150
        });
        const started = Date.now();
        const caught = await session.install(plan_of(200)).catch((error: unknown) => error);
        const took = Date.now() - started;
        expect(caught).toBeInstanceOf(LinkLostError);
        expect((caught as Error).message).toMatch(/has not answered for/u);
        expect(took).toBeLessThan(1000);
        // What the Gauge staged stays staged for a later install to resume.
        expect(gauge.staging?.staged.length).toBe(64);
    });
});

describe("a cancelled install session", () => {
    it("stops mid-transfer at the chunk it was waiting on, and sends the Gauge nothing more", async () => {
        const gauge = provisioned_gauge();
        gauge.stall_after_chunks = 2;
        const stalled = new Promise<void>((done) => {
            gauge.on_stall = done;
        });
        const cancel = new AbortController();
        const running = session_on(gauge, cancel.signal).install(plan_of(200));
        await stalled;
        const sent_by_cancel = [...gauge.received];
        // From here a session that went on would be answered: a retry, a resume, an abort or a
        // new Begin would all reach the Gauge and show in what it received.
        gauge.stall_after_chunks = null;
        cancel.abort();

        const outcome = await running.catch((error: unknown) => error);
        expect(gauge.received).toStrictEqual(sent_by_cancel);
        expect(outcome).toBeInstanceOf(InstallCancelledError);
        // The three chunks the Gauge took stay staged for a later install to resume.
        expect(gauge.staging?.staged.length).toBe(96);
        expect(gauge.active).toBeNull();
    });

    it("sends nothing at all when cancelled before it starts", async () => {
        const gauge = provisioned_gauge();
        const cancel = new AbortController();
        cancel.abort();
        const caught = await session_on(gauge, cancel.signal).install(plan_of(200)).catch((error: unknown) => error);
        expect(gauge.received).toStrictEqual([]);
        expect(caught).toBeInstanceOf(InstallCancelledError);
        expect(gauge.staging).toBeNull();
    });
});
