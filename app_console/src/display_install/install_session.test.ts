// The install session's cancel: once its signal aborts, it stops at its next await and nothing
// more reaches the Gauge. The Gauge is a `SimulatedGauge` used directly as the session's link,
// with no `InstallLink` around it, so only the session's own hook can stop it. Also its silence
// limit: counted on the monotonic clock, and after the commit went out, an unconfirmed commit.

import { afterEach, describe, expect, it, vi } from "vitest";

import { SilentAfterCommitLink, SimulatedGauge } from "../main/simulated_gauge";
import { encode_record, make_header, RecordReader } from "../protocol/framing";
import * as pb from "../protocol/generated/usb";
import { FLAG_REQUEST, FLAG_RESPONSE, MESSAGE_TYPE, OBJECT_TYPE, PROTOCOL_MAJOR, PROTOCOL_MINOR, STATUS_CODE } from "../protocol/usb_constants";
import { sha256_of } from "./install_plan";
import type { InstallPlan } from "./install_plan";
import { LinkLostError } from "../provisioning/provision_session";
import type { DeviceLink, LinkHandlers } from "../provisioning/provision_session";
import { DisplayInstallSession, InstallCancelledError, InstallRefusedError, ObjectCommitRefusedError } from "./install_session";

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
            format_version: 2,
            encoded_size: size,
            decoded_size_limit: size,
            sha256
        },
        transaction_id: new Uint8Array(16).fill(0x7a),
        display_profile: 2,
        dictionary_sha256: DICTIONARY_SHA256,
        needs: null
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

describe("a commit whose answer is lost, from a Gauge that stays silent", () => {
    it("is unconfirmed, never a lost link, when the silence limit ends the session", async () => {
        const gauge = provisioned_gauge();
        const link = new SilentAfterCommitLink(gauge, false);
        const session = new DisplayInstallSession(link, {
            request_timeout_ms: 30, reconnect_attempts: 25, reconnect_delay_ms: 5, slcan_probe_ms: 1, give_up_after_ms: 150
        });
        const outcome = await session.install(plan_of(200)).catch((error: unknown) => error);
        expect(link.commit_sent).toBe(true);
        expect(outcome).toMatchObject({ kind: "committed_unconfirmed", commit: null });
        expect((outcome as { reason: string }).reason).toMatch(/has not answered for/u);
    });

    it("is unconfirmed, never a lost link, when the reconnect limit ends the session", async () => {
        const gauge = provisioned_gauge();
        const link = new SilentAfterCommitLink(gauge, true);
        const session = new DisplayInstallSession(link, {
            request_timeout_ms: 30, reconnect_attempts: 3, reconnect_delay_ms: 1, slcan_probe_ms: 1, give_up_after_ms: 60_000
        });
        const outcome = await session.install(plan_of(200)).catch((error: unknown) => error);
        expect(link.commit_sent).toBe(true);
        expect(outcome).toMatchObject({ kind: "committed_unconfirmed", commit: null });
        expect((outcome as { reason: string }).reason).toMatch(/could not open the port/u);
    });

    it("is still a lost link when the Gauge falls silent before the commit", async () => {
        const gauge = provisioned_gauge();
        gauge.pull_cable_after_chunks = 2;
        gauge.replug_after_ms = null;
        const session = new DisplayInstallSession(gauge, {
            request_timeout_ms: 30, reconnect_attempts: 3, reconnect_delay_ms: 1, slcan_probe_ms: 1, give_up_after_ms: 60_000
        });
        expect(await session.install(plan_of(200)).catch((error: unknown) => error)).toBeInstanceOf(LinkLostError);
    });
});

describe("the silence limit's clock", () => {
    afterEach(() => {
        vi.restoreAllMocks();
    });

    it("is monotonic: a wall clock that steps forward between readings does not end it", async () => {
        const gauge = provisioned_gauge();
        gauge.pull_cable_after_chunks = 2;
        gauge.replug_after_ms = 20;
        const session = new DisplayInstallSession(gauge, {
            request_timeout_ms: 200, reconnect_attempts: 25, reconnect_delay_ms: 5, slcan_probe_ms: 1, give_up_after_ms: 60_000
        });
        // NTP, a sleep or the operator steps the wall clock: here two minutes forward between any
        // two readings, so any silence measured on it is past the minute's limit.
        const wall = Date.now.bind(Date);
        let stepped = 0;
        vi.spyOn(Date, "now").mockImplementation(() => wall() + (stepped += 120_000));
        const outcome = await session.install(plan_of(200)).catch((error: unknown) => error);
        // The cable pull is survived and the transfer resumed: the bytes need not decode, so the
        // commit is refused, but the session got that far.
        expect(outcome).not.toBeInstanceOf(LinkLostError);
        expect(outcome).toBeInstanceOf(ObjectCommitRefusedError);
        expect(gauge.received.filter((type) => type === MESSAGE_TYPE.COMMIT_OBJECT_TRANSFER)).toHaveLength(1);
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

// --- a hung port: an open or a write that never completes -------------------------------------

/** The request types in a chunk of outbound bytes. */
const requests_in = (reader: RecordReader, bytes: Uint8Array): number[] =>
    reader.push_chunk(bytes)
        .filter((outcome) => outcome.status === "record" && outcome.validation.header !== null &&
            (outcome.validation.header.flags & FLAG_REQUEST) !== 0)
        .map((outcome) => outcome.validation.header?.message_type ?? 0);

/** A link that hangs: from its `hang_open_from`th open on, an open never completes, and the write
 * carrying a request of type `hang_write_on` never completes either, as a write whose drain blocks
 * because the device stopped reading. What hangs never reaches the device behind it. */
class HangingLink implements DeviceLink {
    readonly #inner: DeviceLink;
    #outbound = new RecordReader();
    opens = 0;
    hang_open_from: number | null = null;
    hang_write_on: number | null = null;
    hung = false;

    constructor(inner: DeviceLink) {
        this.#inner = inner;
    }

    set_handlers(handlers: LinkHandlers): void {
        this.#inner.set_handlers(handlers);
    }

    async open(): Promise<void> {
        this.opens += 1;
        if (this.hang_open_from !== null && this.opens >= this.hang_open_from) {
            this.hung = true;
            return new Promise<void>(() => undefined);
        }
        this.#outbound = new RecordReader();
        await this.#inner.open();
    }

    async write(bytes: Uint8Array): Promise<void> {
        if (this.hang_write_on !== null && requests_in(this.#outbound, bytes).includes(this.hang_write_on)) {
            this.hung = true;
            return new Promise<void>(() => undefined);
        }
        await this.#inner.write(bytes);
    }

    async close(): Promise<void> {
        await this.#inner.close();
    }
}

const STILL_WAITING = "still waiting";

/** The install's outcome, or STILL_WAITING if it has not ended within `ms`. */
const ended_within = async (running: Promise<unknown>, ms: number): Promise<unknown> =>
    await Promise.race([
        running.catch((error: unknown) => error),
        new Promise((done) => setTimeout(() => done(STILL_WAITING), ms))
    ]);

const hanging_session = (link: DeviceLink): DisplayInstallSession =>
    new DisplayInstallSession(link, {
        request_timeout_ms: 60_000, reconnect_attempts: 25, reconnect_delay_ms: 5, slcan_probe_ms: 1, give_up_after_ms: 200
    });

/** The commit is answered OK, `reboot_required`, as by a Gauge that took it, and the port goes as
 * that Gauge restarts. From then on the port is `then`'s: another device on the same path, or the
 * same Gauge, which never saw the commit and still runs what it ran. */
class PlayedCommitLink implements DeviceLink {
    readonly #first: SimulatedGauge;
    readonly #then: DeviceLink;
    #handlers: LinkHandlers = { data: () => undefined, lost: () => undefined };
    #outbound = new RecordReader();
    #restarted = false;

    constructor(first: SimulatedGauge, then: DeviceLink) {
        this.#first = first;
        this.#then = then;
    }

    set_handlers(handlers: LinkHandlers): void {
        this.#handlers = handlers;
        const forward = (now: () => boolean): LinkHandlers => ({
            data: (chunk) => {
                if (now()) {
                    this.#handlers.data(chunk);
                }
            },
            lost: () => {
                if (now()) {
                    this.#handlers.lost();
                }
            }
        });
        if (this.#then === this.#first) {
            this.#first.set_handlers(forward(() => true));
            return;
        }
        this.#first.set_handlers(forward(() => !this.#restarted));
        this.#then.set_handlers(forward(() => this.#restarted));
    }

    async open(): Promise<void> {
        this.#outbound = new RecordReader();
        await (this.#restarted ? this.#then : this.#first).open();
    }

    async write(bytes: Uint8Array): Promise<void> {
        if (this.#restarted) {
            await this.#then.write(bytes);
            return;
        }
        for (const outcome of this.#outbound.push_chunk(bytes)) {
            const header = outcome.validation.header;
            if (outcome.status === "record" && header !== null && header.message_type === MESSAGE_TYPE.COMMIT_OBJECT_TRANSFER &&
                (header.flags & FLAG_REQUEST) !== 0) {
                this.#answer_commit(header.request_id);
                return;
            }
        }
        await this.#first.write(bytes);
    }

    async close(): Promise<void> {
        await (this.#restarted ? this.#then : this.#first).close();
    }

    #answer_commit(request_id: number): void {
        const payload = pb.CommitObjectTransferResponse.encode({
            status: { status: STATUS_CODE.OK, detail_code: 0, human_detail: "" },
            object_type: OBJECT_TYPE.DISPLAY_BUNDLE as pb.CommitObjectTransferResponse["object_type"],
            active_sha256: new Uint8Array(32).fill(0xaa),
            reboot_required: true,
            already_active: false
        }).finish();
        const record = encode_record(make_header({
            major: PROTOCOL_MAJOR, minor: PROTOCOL_MINOR, message_type: MESSAGE_TYPE.COMMIT_OBJECT_TRANSFER,
            flags: FLAG_RESPONSE, request_id, payload_length: payload.length
        }), payload);
        if (record === null) {
            throw new Error("the played answer does not frame");
        }
        queueMicrotask(() => {
            this.#handlers.data(record);
            queueMicrotask(() => {
                // The Gauge restarts: the port goes, and what answers on it next is `then`.
                const same_gauge = this.#then === this.#first;
                this.#restarted = true;
                this.#first.replug_after_ms = same_gauge ? 5 : null;
                this.#first.restart();
                if (!same_gauge) {
                    this.#handlers.lost();
                }
            });
        });
    }
}

describe("a port call that never completes", () => {
    it("ends the install within the silence limit when the port never opens", async () => {
        const link = new HangingLink(provisioned_gauge());
        link.hang_open_from = 1;
        const outcome = await ended_within(hanging_session(link).install(plan_of(200)), 1500);
        expect(link.hung).toBe(true);
        expect(outcome).toBeInstanceOf(LinkLostError);
        expect((outcome as Error).message).toMatch(/has not answered for/u);
    });

    it("ends the install within the silence limit, as a lost link, when a chunk's write never drains", async () => {
        const gauge = provisioned_gauge();
        const link = new HangingLink(gauge);
        link.hang_write_on = MESSAGE_TYPE.WRITE_OBJECT_CHUNK;
        const outcome = await ended_within(hanging_session(link).install(plan_of(200)), 1500);
        expect(link.hung).toBe(true);
        expect(outcome).toBeInstanceOf(LinkLostError);
        expect((outcome as Error).message).toMatch(/has not answered for/u);
        expect(gauge.received).not.toContain(MESSAGE_TYPE.COMMIT_OBJECT_TRANSFER);
    });

    it("is unconfirmed, within the silence limit, when the commit's write never drains", async () => {
        const gauge = provisioned_gauge();
        const link = new HangingLink(gauge);
        link.hang_write_on = MESSAGE_TYPE.COMMIT_OBJECT_TRANSFER;
        const outcome = await ended_within(hanging_session(link).install(plan_of(200)), 1500);
        expect(link.hung).toBe(true);
        expect(outcome).toMatchObject({ kind: "committed_unconfirmed", commit: null });
        expect((outcome as { reason: string }).reason).toMatch(/has not answered for/u);
    });

    it("is unconfirmed, within the silence limit, when the port never opens again after the commit", async () => {
        // After the restart the port is a hung one's: no open on it ever completes.
        const restarted = new HangingLink(other_gauge());
        restarted.hang_open_from = 1;
        const outcome = await ended_within(hanging_session(new PlayedCommitLink(provisioned_gauge(), restarted)).install(plan_of(200)), 1500);
        expect(restarted.hung).toBe(true);
        expect(outcome).toMatchObject({ kind: "committed_unconfirmed", commit: { reboot_required: true } });
        expect((outcome as { reason: string }).reason).toMatch(/has not answered for/u);
    });
});

// --- after the commit, until this plan's Gauge has answered GetObjectStatus -------------------

/** Another Gauge of the same hardware, provisioned with another stable ID. */
const other_gauge = (options: { major?: number; device_id?: Uint8Array } = {}): SimulatedGauge => {
    const gauge = new SimulatedGauge({ hardware: HARDWARE, max_chunk_bytes: 32, ...(options.major === undefined ? {} : { major: options.major }) });
    gauge.device.device_id = options.device_id ?? new Uint8Array(16).fill(0x2e);
    gauge.device.revision = 1;
    gauge.holds_other_dictionary = DICTIONARY_SHA256;
    return gauge;
};

const confirming_session = (link: DeviceLink): DisplayInstallSession =>
    new DisplayInstallSession(link, {
        request_timeout_ms: 200, reconnect_attempts: 10, reconnect_delay_ms: 5, slcan_probe_ms: 1, give_up_after_ms: 5_000
    });

describe("a commit the Gauge took, and the reconnect after its restart", () => {
    it("is unconfirmed, not WRONG_DEVICE, when another Gauge answers on that port", async () => {
        const outcome = await confirming_session(new PlayedCommitLink(provisioned_gauge(), other_gauge())).install(plan_of(200))
            .catch((error: unknown) => error);
        expect(outcome).not.toBeInstanceOf(InstallRefusedError);
        expect(outcome).toMatchObject({ kind: "committed_unconfirmed", commit: { reboot_required: true } });
        expect((outcome as { reason: string }).reason).toMatch(/^another device answered: WRONG_DEVICE/u);
    });

    it("is unconfirmed when the device that answers refuses the protocol version", async () => {
        const newer = other_gauge({ major: PROTOCOL_MAJOR + 1, device_id: DEVICE_ID });
        const outcome = await confirming_session(new PlayedCommitLink(provisioned_gauge(), newer)).install(plan_of(200))
            .catch((error: unknown) => error);
        expect(outcome).toMatchObject({ kind: "committed_unconfirmed", commit: { reboot_required: true } });
        expect((outcome as { reason: string }).reason).toMatch(/refused the protocol version/u);
    });

    it("is still NOT_CONFIRMED when this plan's Gauge answers that another layout is active", async () => {
        const gauge = provisioned_gauge();
        const outcome = await confirming_session(new PlayedCommitLink(gauge, gauge)).install(plan_of(200))
            .catch((error: unknown) => error);
        expect(outcome).toBeInstanceOf(InstallRefusedError);
        expect((outcome as InstallRefusedError).refusal).toBe("NOT_CONFIRMED");
    });
});

describe("a commit whose answer was lost, and the reconnect after it", () => {
    it("is unconfirmed, not WRONG_DEVICE, when another Gauge answers on that port", async () => {
        // The commit reaches the first Gauge and its answer is lost with the cable; another Gauge
        // is on the port when the session comes back.
        const first = new SilentAfterCommitLink(provisioned_gauge(), true);
        const other = other_gauge();
        const swapping: DeviceLink = {
            set_handlers: (handlers) => {
                first.set_handlers(handlers);
                other.set_handlers(handlers);
            },
            open: async () => {
                await (first.commit_sent ? other : first).open();
            },
            write: async (bytes) => {
                await (first.commit_sent ? other : first).write(bytes);
            },
            close: async () => {
                await (first.commit_sent ? other : first).close();
            }
        };
        const outcome = await confirming_session(swapping).install(plan_of(200)).catch((error: unknown) => error);
        expect(first.commit_sent).toBe(true);
        expect(outcome).not.toBeInstanceOf(InstallRefusedError);
        expect(outcome).toMatchObject({ kind: "committed_unconfirmed", commit: null });
        expect((outcome as { reason: string }).reason).toMatch(/^another device answered: WRONG_DEVICE/u);
    });

    it("is unconfirmed when the device that answers refuses the protocol version", async () => {
        const first = new SilentAfterCommitLink(provisioned_gauge(), true);
        const newer = other_gauge({ major: PROTOCOL_MAJOR + 1, device_id: DEVICE_ID });
        const swapping: DeviceLink = {
            set_handlers: (handlers) => {
                first.set_handlers(handlers);
                newer.set_handlers(handlers);
            },
            open: async () => {
                await (first.commit_sent ? newer : first).open();
            },
            write: async (bytes) => {
                await (first.commit_sent ? newer : first).write(bytes);
            },
            close: async () => {
                await (first.commit_sent ? newer : first).close();
            }
        };
        const outcome = await confirming_session(swapping).install(plan_of(200)).catch((error: unknown) => error);
        expect(outcome).toMatchObject({ kind: "committed_unconfirmed", commit: null });
        expect((outcome as { reason: string }).reason).toMatch(/refused the protocol version/u);
    });
});
