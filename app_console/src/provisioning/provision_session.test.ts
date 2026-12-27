// The Console's side of the transaction, against a device simulated in memory.
//
// The real firmware end of these same exchanges is exercised by `provision_e2e.test.ts`,
// which drives the real tool against the real dispatcher over a pseudo-terminal. This suite
// covers the branches that need a device to misbehave on cue.

import { createHash } from "node:crypto";

import { describe, expect, it } from "vitest";

import {
    CommitRefusedError,
    DeviceRefusedError,
    LinkLostError,
    NotProductPortError,
    ProvisionSession
} from "./provision_session";
import type { DeviceLink, LinkHandlers, ProvisionPlan } from "./provision_session";
import { DETAIL_CODE } from "../protocol/usb_constants";
import { encode_record, make_header, RecordReader } from "../protocol/framing";
import {
    decode_abort_provision_request,
    decode_begin_provision_request,
    decode_commit_provision_request,
    decode_write_provision_chunk_request,
    encode_abort_provision_response,
    encode_begin_provision_response,
    encode_commit_provision_response,
    encode_get_provision_status_response,
    encode_hello_response,
    encode_write_provision_chunk_response
} from "../protocol/messages";
import type { HelloResponse, ResponseStatus } from "../protocol/messages";
import {
    DEVICE_ROLE,
    FLAG_RESPONSE,
    MESSAGE_TYPE,
    PROTOCOL_MAJOR,
    PROTOCOL_MINOR,
    PROVISIONING_STATE,
    STATUS_CODE
} from "../protocol/usb_constants";


// A device simulated in memory. It speaks the real framing through the same encoders the
// Console uses and implements just enough of the transaction to misbehave on cue; it is a test
// double, not a specification. The real firmware's behaviour is what `provision_e2e.test.ts`
// proves, against the actual dispatcher.

const MAX_BUNDLE = 8883;
const PROJECT_ID = Uint8Array.from({ length: 16 }, (_, index) => 0x10 + index);
const DEVICE_ID = Uint8Array.from({ length: 16 }, (_, index) => 0x70 + index);

const SHA256_OF = (bytes: Uint8Array): Uint8Array =>
    Uint8Array.from(createHash("sha256").update(bytes).digest());

interface FakeDeviceOptions {
    answer_as_slcan?: boolean;
    drop_after_chunk_offset?: number;
    die_after_drop?: boolean;
    swallow_commit_reply?: boolean;
    pending_id?: Uint8Array;
    refuse_commit?: ResponseStatus;
    wrong_revision_after_commit?: boolean;
    // The Hub on the bench: its TinyUSB ports vanish as it restarts after a commit, so the
    // reconnect can open the port just before it goes and then fail its first write.
    vanish_after_commit?: boolean;
    /** The revision the device already runs, with this project's identity. */
    initial_revision?: number;
    /** The first commit drops staging without activating, and its answer never leaves: a
     * storage failure, then the restart (docs/17 step 6). */
    lose_unactivated_commit?: boolean;
    /** A refused commit drops staging, as one whose staged bytes fail verification does
     * (D-085). Otherwise the refusal leaves staging as it was. */
    refuse_commit_drops_staging?: boolean;
    /** How many commits `refuse_commit` refuses before one is accepted; every one when unset. */
    refuse_commit_times?: number;
    /** Hello's provisioning_state, in place of the one the fake's state gives. */
    provisioning_state?: number;
    /** Hello's project ID, in place of this project's. */
    project_id?: Uint8Array;
    /** Hello's limits.max_provision_chunk and BeginProvision's max_chunk_bytes. */
    max_provision_chunk?: number;
    max_chunk_bytes?: number;
}

const OK: ResponseStatus = { status: STATUS_CODE.OK, detail_code: 0, human_detail: "" };

const same = (left: Uint8Array, right: Uint8Array): boolean =>
    left.length === right.length && left.every((byte, index) => byte === right[index]);

class FakeDevice implements DeviceLink {
    readonly #options: FakeDeviceOptions;
    #handlers: LinkHandlers = { data: () => undefined, lost: () => undefined };
    #reader = new RecordReader();
    #open = false;

    staged = new Uint8Array(0);
    commits = 0;
    hello_count = 0;
    slcan_queries = 0;
    begun = 0;
    replace_seen = false;
    aborted: Uint8Array[] = [];
    requests: number[] = [];
    chunk_offsets: number[] = [];

    #project_revision: number;
    #pending: Uint8Array | null;
    #pending_size = 0;
    #dropped = false;
    #dead = false;
    #commit_processed = false;
    #vanish_on_next_write = false;
    #commits_refused = 0;

    constructor(options: FakeDeviceOptions = {}) {
        this.#options = options;
        this.#project_revision = options.initial_revision ?? 0;
        this.#pending = options.pending_id ?? null;
    }

    set_handlers(handlers: LinkHandlers): void {
        this.#handlers = handlers;
    }

    open(): Promise<void> {
        if (this.#dead) {
            return Promise.reject(new Error("the port is gone"));
        }
        this.#open = true;
        this.#reader = new RecordReader();
        return Promise.resolve();
    }

    close(): Promise<void> {
        this.#open = false;
        return Promise.resolve();
    }

    write(bytes: Uint8Array): Promise<void> {
        if (!this.#open) {
            return Promise.reject(new Error("the port is not open"));
        }
        if (this.#vanish_on_next_write) {
            this.#vanish_on_next_write = false;
            this.#open = false;
            return Promise.reject(new Error("the port is not open"));
        }
        // SLCAN probe: two bytes, `V\r`.
        if (bytes.length === 2 && bytes[0] === 0x56 && bytes[1] === 0x0d) {
            this.slcan_queries += 1;
            if (this.#options.answer_as_slcan === true) {
                queueMicrotask(() => {
                    this.#handlers.data(Uint8Array.from([0x56, 0x30, 0x31, 0x30, 0x31, 0x0d]));
                });
            }
            return Promise.resolve();
        }
        for (const outcome of this.#reader.push_chunk(bytes)) {
            if (outcome.status === "record" && outcome.validation.header !== null) {
                this.#handle_record(outcome.validation.header.message_type, outcome.validation.header.request_id, outcome.validation.payload);
            }
        }
        return Promise.resolve();
    }

    #reply(message_type: number, request_id: number, payload: Uint8Array): void {
        const record = encode_record(
            make_header({
                major: PROTOCOL_MAJOR,
                minor: PROTOCOL_MINOR,
                message_type,
                flags: FLAG_RESPONSE,
                request_id,
                payload_length: payload.length
            }),
            payload
        );
        if (record !== null) {
            queueMicrotask(() => {
                this.#handlers.data(record);
            });
        }
    }

    #drop(): void {
        this.#dropped = true;
        this.#open = false;
        if (this.#options.die_after_drop === true) {
            this.#dead = true;
        }
        queueMicrotask(() => {
            this.#handlers.lost();
        });
    }

    #hello_response(): HelloResponse {
        const has_project = this.#project_revision > 0;
        return {
            status: OK,
            device_kind: DEVICE_ROLE.GAUGE,
            hardware_revision: "bench-hw",
            firmware_version: "fake",
            supported: { min_major: PROTOCOL_MAJOR, max_major: PROTOCOL_MAJOR, max_minor: PROTOCOL_MINOR },
            provisioning_state: this.#options.provisioning_state ?? (this.#pending !== null
                ? PROVISIONING_STATE.PENDING_TRANSACTION
                : has_project
                  ? PROVISIONING_STATE.PROVISIONED
                  : PROVISIONING_STATE.FACTORY),
            factory_wifi_mac: Uint8Array.from([2, 1, 2, 3, 4, 5]),
            device_id: has_project ? DEVICE_ID : new Uint8Array(0),
            project_id: has_project ? this.#options.project_id ?? PROJECT_ID : new Uint8Array(0),
            project_revision: this.#project_revision,
            limits: {
                max_record_payload: 2048,
                max_provision_chunk: this.#options.max_provision_chunk ?? 1024,
                max_bundle_bytes: MAX_BUNDLE,
                max_pipelined_requests: 1,
                max_telemetry_signals: 16
            },
            pending_transaction_id: this.#pending ?? new Uint8Array(0)
        };
    }

    #handle_record(message_type: number, request_id: number, payload: Uint8Array): void {
        this.requests.push(message_type);
        switch (message_type) {
            case MESSAGE_TYPE.ABORT_PROVISION: {
                const abort = decode_abort_provision_request(payload);
                if (abort === null) {
                    return;
                }
                this.aborted.push(abort.transaction_id);
                const cleared = this.#pending !== null && same(this.#pending, abort.transaction_id);
                if (cleared) {
                    this.#pending = null;
                    this.staged = new Uint8Array(0);
                }
                this.#reply(message_type, request_id, encode_abort_provision_response({ status: OK, staging_cleared: cleared }));
                break;
            }
            case MESSAGE_TYPE.HELLO: {
                this.hello_count += 1;
                this.#reply(message_type, request_id, encode_hello_response(this.#hello_response()));
                break;
            }
            case MESSAGE_TYPE.GET_PROVISION_STATUS: {
                this.#reply(
                    message_type,
                    request_id,
                    encode_get_provision_status_response({
                        status: OK,
                        transaction_active: this.#pending !== null,
                        transaction_id: this.#pending ?? new Uint8Array(0),
                        manifest_sha256: this.#manifest_sha,
                        next_offset: this.staged.length,
                        declared_size: this.#pending_size
                    })
                );
                break;
            }
            case MESSAGE_TYPE.BEGIN_PROVISION: {
                const begin = decode_begin_provision_request(payload);
                if (begin === null || begin.manifest === null) {
                    return;
                }
                this.begun += 1;
                const resuming = this.#pending !== null && same(this.#pending, begin.transaction_id);
                if (begin.replace_pending) {
                    this.replace_seen = true;
                }
                if (!resuming) {
                    this.staged = new Uint8Array(0);
                    this.#pending = begin.transaction_id;
                    this.#pending_size = begin.manifest.encoded_size;
                    this.#manifest_sha = begin.manifest.sha256;
                }
                this.#reply(
                    message_type,
                    request_id,
                    encode_begin_provision_response({
                        status: OK,
                        transaction_id: begin.transaction_id,
                        next_offset: this.staged.length,
                        max_chunk_bytes: this.#options.max_chunk_bytes ?? 1024,
                        resumed: resuming
                    })
                );
                break;
            }
            case MESSAGE_TYPE.WRITE_PROVISION_CHUNK: {
                const chunk = decode_write_provision_chunk_request(payload);
                if (chunk === null) {
                    return;
                }
                this.chunk_offsets.push(chunk.offset);
                if (chunk.offset === this.staged.length) {
                    const combined = new Uint8Array(this.staged.length + chunk.data.length);
                    combined.set(this.staged);
                    combined.set(chunk.data, this.staged.length);
                    this.staged = combined;
                }
                if (!this.#dropped && this.#options.drop_after_chunk_offset === chunk.offset) {
                    this.#drop();
                    return;
                }
                this.#reply(
                    message_type,
                    request_id,
                    encode_write_provision_chunk_response({
                        status: OK,
                        next_offset: this.staged.length,
                        duplicate_accepted: false
                    })
                );
                break;
            }
            case MESSAGE_TYPE.COMMIT_PROVISION: {
                const commit = decode_commit_provision_request(payload);
                if (commit === null) {
                    return;
                }
                const refusing = this.#options.refuse_commit !== undefined &&
                    (this.#options.refuse_commit_times === undefined || this.#commits_refused < this.#options.refuse_commit_times);
                if (this.#options.refuse_commit !== undefined && refusing) {
                    this.#commits_refused += 1;
                    if (this.#options.refuse_commit_drops_staging === true) {
                        this.#pending = null;
                        this.staged = new Uint8Array(0);
                    }
                    this.#reply(
                        message_type,
                        request_id,
                        encode_commit_provision_response({
                            status: this.#options.refuse_commit,
                            activated_project_revision: 0,
                            reboot_required: false,
                            already_active: false
                        })
                    );
                    return;
                }
                if (this.#options.lose_unactivated_commit === true && !this.#swallowed) {
                    this.#swallowed = true;
                    this.#pending = null;
                    this.staged = new Uint8Array(0);
                    this.#drop();
                    return;
                }
                if (!this.#commit_processed) {
                    this.commits += 1;
                    this.#commit_processed = true;
                }
                this.#project_revision = this.#options.wrong_revision_after_commit === true ? 99 : 3;
                this.#pending = null;
                if (this.#options.swallow_commit_reply === true && !this.#swallowed) {
                    this.#swallowed = true;
                    this.#drop();
                    return;
                }
                this.#reply(
                    message_type,
                    request_id,
                    encode_commit_provision_response({
                        status: OK,
                        activated_project_revision: 3,
                        reboot_required: true,
                        already_active: false
                    })
                );
                if (this.#options.vanish_after_commit === true) {
                    this.#vanish_on_next_write = true;
                }
                break;
            }
            default:
                break;
        }
    }

    #manifest_sha: Uint8Array = new Uint8Array(32);
    #swallowed = false;
}

/** A device seen from the session's side of the link: every chunk it hands over is kept. */
class TappedLink implements DeviceLink {
    readonly received: Uint8Array[] = [];
    readonly #device: FakeDevice;

    constructor(device: FakeDevice) {
        this.#device = device;
    }

    set_handlers(handlers: LinkHandlers): void {
        this.#device.set_handlers({
            data: (chunk) => {
                this.received.push(chunk);
                handlers.data(chunk);
            },
            lost: () => {
                handlers.lost();
            }
        });
    }

    open(): Promise<void> {
        return this.#device.open();
    }

    write(bytes: Uint8Array): Promise<void> {
        return this.#device.write(bytes);
    }

    close(): Promise<void> {
        return this.#device.close();
    }
}


const OPTIONS = {
    report: () => undefined,
    request_timeout_ms: 150,
    reconnect_attempts: 8,
    reconnect_delay_ms: 2,
    slcan_probe_ms: 2
};

const plan_for = (bundle: Uint8Array): ProvisionPlan => ({
    bundle,
    manifest: {
        bundle_format_version: 1,
        target_device_id: DEVICE_ID,
        target_hardware: "bench-hw",
        project_id: PROJECT_ID,
        project_revision: 3,
        encoded_size: bundle.length,
        decoded_size_limit: bundle.length,
        sha256: SHA256_OF(bundle)
    },
    transaction_id: Uint8Array.from({ length: 16 }, (_, index) => 0x40 + index)
});

const bundle_of = (length: number): Uint8Array => Uint8Array.from({ length }, (_, index) => index & 0xff);

describe("ProvisionSession", () => {
    it("provisions a device from Hello to a confirming reconnect", async () => {
        const device = new FakeDevice();
        const session = new ProvisionSession(device, OPTIONS);
        const bundle = bundle_of(3000);
        const plan = plan_for(bundle);

        await session.connect();
        const result = await session.provision(plan);

        expect(result.revision).toBe(3);
        expect(result.device.provisioning_state).toBe(2);
        expect(device.staged).toEqual(bundle);
        expect(device.commits).toBe(1);
        // The reconnect that proves the revision.
        expect(device.hello_count).toBeGreaterThanOrEqual(2);
    });

    it("sends the SLCAN query first and refuses a port that answers it", async () => {
        const device = new FakeDevice({ answer_as_slcan: true });
        const session = new ProvisionSession(device, OPTIONS);
        await expect(session.connect()).rejects.toBeInstanceOf(NotProductPortError);
        expect(device.hello_count).toBe(0);
        expect(device.slcan_queries).toBe(1);
    });

    it("resumes from the device's own offset after a disconnect mid-transfer", async () => {
        const device = new FakeDevice({ drop_after_chunk_offset: 1024 });
        const session = new ProvisionSession(device, OPTIONS);
        const bundle = bundle_of(3000);
        await session.connect();
        const result = await session.provision(plan_for(bundle));

        expect(result.reconnects).toBeGreaterThanOrEqual(1);
        expect(result.resumed).toBe(true);
        expect(device.staged).toEqual(bundle);
        // The resume re-sent nothing already staged: offset 1024 was the first write after it.
        expect(device.chunk_offsets).toEqual([0, 1024, 2048]);
    });

    it("confirms when the port vanishes under the reconnect's first write, as the Hub's does", async () => {
        // Seen on the bench (2026-12-22): the tool reported "failed: the port is not open" for a
        // Hub that had in fact activated the bundle, because the probe write before Hello was
        // not treated as a lost link.
        const device = new FakeDevice({ vanish_after_commit: true });
        const session = new ProvisionSession(device, OPTIONS);
        await session.connect();
        const result = await session.provision(plan_for(bundle_of(100)));
        expect(result.revision).toBe(3);
        expect(device.commits).toBe(1);
    });

    it("trusts the reconnecting Hello when the commit's reply never arrived", async () => {
        const device = new FakeDevice({ swallow_commit_reply: true });
        const session = new ProvisionSession(device, { ...OPTIONS, request_timeout_ms: 30 });
        const bundle = bundle_of(100);
        await session.connect();
        const result = await session.provision(plan_for(bundle));
        expect(result.revision).toBe(3);
        expect(device.commits).toBe(1);
    });

    it("does not take a same-revision Hello for a commit whose answer was lost, and commits again (D-086)", async () => {
        // The device already runs revision 3. The commit fails to activate and its answer is
        // lost; the reconnecting Hello still says revision 3 with nothing pending, which proves
        // nothing about this commit.
        const device = new FakeDevice({ initial_revision: 3, lose_unactivated_commit: true });
        const lines: string[] = [];
        const session = new ProvisionSession(device, { ...OPTIONS, report: (line: string) => lines.push(line) });
        const bundle = bundle_of(100);
        await session.connect();
        const result = await session.provision(plan_for(bundle));
        expect(lines).not.toContain("commit confirmed by the reconnecting Hello");
        expect(device.begun).toBe(2);
        expect(device.commits).toBe(1);
        expect(device.staged).toEqual(bundle);
        expect(result.revision).toBe(3);
    });

    it("aborts a pending transaction that is not this one, unasked, then begins its own (D-088)", async () => {
        const unknown = Uint8Array.from({ length: 16 }, () => 0x77);
        const device = new FakeDevice({ pending_id: unknown });
        const session = new ProvisionSession(device, OPTIONS);
        const bundle = bundle_of(100);
        await session.connect();
        await session.provision(plan_for(bundle));
        expect(device.aborted).toEqual([unknown]);
        expect(device.replace_seen).toBe(false);
        const abort_at = device.requests.indexOf(MESSAGE_TYPE.ABORT_PROVISION);
        expect(abort_at).toBeGreaterThan(-1);
        expect(device.requests.indexOf(MESSAGE_TYPE.BEGIN_PROVISION)).toBeGreaterThan(abort_at);
        expect(device.staged).toEqual(bundle);
    });

    it("carries the device's reason when it refuses", async () => {
        const device = new FakeDevice({
            refuse_commit: { status: STATUS_CODE.INVALID_ARGUMENT, detail_code: DETAIL_CODE.BUNDLE_CONTENT_INVALID, human_detail: "CHANNEL_INVALID" }
        });
        const session = new ProvisionSession(device, OPTIONS);
        await session.connect();
        const error = await session.provision(plan_for(bundle_of(100))).catch((failure: unknown) => failure);
        expect(error).toBeInstanceOf(DeviceRefusedError);
        const refused = error as DeviceRefusedError;
        expect(refused.detail_code).toBe(DETAIL_CODE.BUNDLE_CONTENT_INVALID);
        expect(refused.human_detail).toBe("CHANNEL_INVALID");
        expect(refused.message).toContain("CHANNEL_INVALID");
    });

    it("reads GetProvisionStatus after a refused commit and reports whether staging survived (D-090)", async () => {
        const refusal = { status: STATUS_CODE.WRONG_STATE, detail_code: DETAIL_CODE.INCOMPLETE_BUNDLE, human_detail: "" };
        for (const drops of [false, true]) {
            const device = new FakeDevice({ refuse_commit: refusal, refuse_commit_drops_staging: drops });
            const session = new ProvisionSession(device, OPTIONS);
            await session.connect();
            const error = await session.provision(plan_for(bundle_of(100))).catch((failure: unknown) => failure);
            expect(error).toBeInstanceOf(CommitRefusedError);
            const refused = error as CommitRefusedError;
            expect(refused.what).toBe("CommitProvision");
            expect(refused.detail_code).toBe(DETAIL_CODE.INCOMPLETE_BUNDLE);
            // The code is not what says whether staging survived: the status read after it is.
            expect(refused.staging_kept).toBe(!drops);
            const commit_at = device.requests.lastIndexOf(MESSAGE_TYPE.COMMIT_PROVISION);
            expect(device.requests.slice(commit_at + 1)).toStrictEqual([MESSAGE_TYPE.GET_PROVISION_STATUS]);
        }
    });

    it("resumes a transfer the device kept after a commit refused before it judged the bytes (D-099)", async () => {
        // docs/17 K7, K8 and K12: no digest, or a staging read that failed during the hash or
        // after it matched. Each is INTERNAL_ERROR / NONE and keeps staging, and the Console
        // learns that from GetProvisionStatus, not from the code.
        for (const reason of ["DIGEST_UNAVAILABLE", "STAGING_READ_FAILED"]) {
            const device = new FakeDevice({
                refuse_commit: { status: STATUS_CODE.INTERNAL_ERROR, detail_code: DETAIL_CODE.NONE, human_detail: reason },
                refuse_commit_times: 1
            });
            const session = new ProvisionSession(device, OPTIONS);
            const plan = plan_for(bundle_of(2500));
            await session.connect();
            const error = await session.provision(plan).catch((failure: unknown) => failure);
            expect(error).toBeInstanceOf(CommitRefusedError);
            const refused = error as CommitRefusedError;
            expect(refused.status).toBe(STATUS_CODE.INTERNAL_ERROR);
            expect(refused.human_detail).toBe(reason);
            expect(refused.staging_kept).toBe(true);

            const chunks_before = device.chunk_offsets.length;
            const result = await session.provision(plan);
            expect(result.resumed).toBe(true);
            expect(device.chunk_offsets.length).toBe(chunks_before);
            expect(device.commits).toBe(1);
            expect(device.staged).toEqual(plan.bundle);
        }
    });

    it("begins nothing on a provisioning state it has no name for (D-091)", async () => {
        const device = new FakeDevice({ provisioning_state: 99 });
        const session = new ProvisionSession(device, OPTIONS);
        await session.connect();
        await expect(session.provision(plan_for(bundle_of(100)))).rejects.toThrow(/provisioning state 99/u);
        expect(device.requests).toStrictEqual([MESSAGE_TYPE.HELLO]);
    });

    it("begins nothing Hello shows the device would refuse: a lower revision or another project (D-090)", async () => {
        const stale = new FakeDevice({ initial_revision: 4 });
        const stale_session = new ProvisionSession(stale, OPTIONS);
        await stale_session.connect();
        await expect(stale_session.provision(plan_for(bundle_of(100)))).rejects.toThrow(/runs revision 4 .* bundle is revision 3/u);
        expect(stale.requests).toStrictEqual([MESSAGE_TYPE.HELLO]);

        const foreign = new FakeDevice({ initial_revision: 2, project_id: Uint8Array.from({ length: 16 }, () => 0xee) });
        const foreign_session = new ProvisionSession(foreign, OPTIONS);
        await foreign_session.connect();
        await expect(foreign_session.provision(plan_for(bundle_of(100)))).rejects.toThrow(/belongs to project eeee/u);
        expect(foreign.requests).toStrictEqual([MESSAGE_TYPE.HELLO]);
    });

    it("sends no chunk larger than the device advertises, in Hello or in Begin's answer (D-090)", async () => {
        const by_hello = new FakeDevice({ max_provision_chunk: 512 });
        const hello_session = new ProvisionSession(by_hello, OPTIONS);
        await hello_session.connect();
        await hello_session.provision(plan_for(bundle_of(1300)));
        expect(by_hello.chunk_offsets).toStrictEqual([0, 512, 1024]);

        const by_begin = new FakeDevice({ max_chunk_bytes: 400 });
        const begin_session = new ProvisionSession(by_begin, OPTIONS);
        await begin_session.connect();
        await begin_session.provision(plan_for(bundle_of(1300)));
        expect(by_begin.chunk_offsets).toStrictEqual([0, 400, 800, 1200]);
        expect(by_begin.staged).toEqual(bundle_of(1300));
    });

    it("fails rather than reports success when the device comes back at another revision", async () => {
        const device = new FakeDevice({ wrong_revision_after_commit: true });
        const session = new ProvisionSession(device, OPTIONS);
        await session.connect();
        await expect(session.provision(plan_for(bundle_of(100)))).rejects.toThrow(/revision/u);
    });

    it("gives up with an error, not silence, when the port never comes back", async () => {
        const device = new FakeDevice({ drop_after_chunk_offset: 0, die_after_drop: true });
        const session = new ProvisionSession(device, OPTIONS);
        await session.connect();
        await expect(session.provision(plan_for(bundle_of(2500)))).rejects.toBeInstanceOf(LinkLostError);
    });

    it("is handed only whole response records by the fake, each one the framing accepts", async () => {
        // Guards this file's own fake. The session's reader discards what it cannot frame and
        // says nothing, so a fake that also emitted garbage would pass every test above.
        const tapped = new TappedLink(new FakeDevice());
        const session = new ProvisionSession(tapped, OPTIONS);
        await session.connect();
        await session.provision(plan_for(bundle_of(3000)));

        expect(tapped.received.length).toBeGreaterThan(5);
        for (const chunk of tapped.received) {
            const outcomes = new RecordReader().push_chunk(chunk);
            expect(outcomes.map((outcome) => outcome.status)).toStrictEqual(["record"]);
            expect(outcomes[0]?.validation.header?.flags).toBe(FLAG_RESPONSE);
        }
    });
});
