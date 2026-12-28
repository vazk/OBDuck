// The simulated Gauge answers the object family as docs/17 § "Refusal codes" and D-090 say, in
// the order they list, so the Console's tests that run against it meet the firmware's codes: the
// request frames here are built by hand, wrong lengths and all.

import { describe, expect, it } from "vitest";

import { encode_record, make_header, RecordReader } from "../protocol/framing";
import * as pb from "../protocol/generated/usb";
import { encode_hello_request } from "../protocol/messages";
import {
    DETAIL_CODE,
    FLAG_REQUEST,
    FLAG_RESPONSE,
    MESSAGE_TYPE,
    OBJECT_BOOT_OUTCOME,
    OBJECT_TYPE,
    PROTOCOL_MAJOR,
    PROTOCOL_MINOR,
    STATUS_CODE
} from "../protocol/usb_constants";
import { SimulatedGauge } from "./simulated_gauge";

const HARDWARE = "waveshare-amoled-143";
const DEVICE_ID = new Uint8Array(16).fill(0x1f);
const TRANSACTION = new Uint8Array(16).fill(0x7a);
const SHORT_ID = new Uint8Array(15).fill(0x7a);
const SHA = new Uint8Array(32).fill(0x5c);

interface Answer {
    status: number;
    detail_code: number;
    payload: Uint8Array;
}

/** A Gauge with a stable ID, as after provisioning, behind a hand-built request writer. */
const attached = async (provisioned = true): Promise<{ gauge: SimulatedGauge; ask: (type: number, payload: Uint8Array) => Promise<Answer> }> => {
    const gauge = new SimulatedGauge({ hardware: HARDWARE, max_chunk_bytes: 32, max_encoded_bytes: 4096 });
    if (provisioned) {
        gauge.device.device_id = DEVICE_ID;
        gauge.device.project_id = new Uint8Array(16).fill(0x2e);
        gauge.device.revision = 1;
    }
    const reader = new RecordReader();
    const waiting = new Map<number, (answer: Answer) => void>();
    gauge.set_handlers({
        data: (chunk) => {
            for (const outcome of reader.push_chunk(chunk)) {
                const header = outcome.validation.header;
                if (outcome.status !== "record" || header === null || (header.flags & FLAG_RESPONSE) === 0) {
                    continue;
                }
                // Every response opens with the preamble: field 1, the status.
                const status = pb.AbortObjectTransferResponse.decode(outcome.validation.payload).status;
                waiting.get(header.request_id)?.({
                    status: status?.status ?? -1,
                    detail_code: status?.detail_code ?? -1,
                    payload: outcome.validation.payload
                });
                waiting.delete(header.request_id);
            }
        },
        lost: () => undefined
    });
    await gauge.open();
    let request_id = 0;
    const ask = async (message_type: number, payload: Uint8Array): Promise<Answer> => {
        request_id += 1;
        const record = encode_record(
            make_header({ major: PROTOCOL_MAJOR, minor: PROTOCOL_MINOR, message_type, flags: FLAG_REQUEST, request_id, payload_length: payload.length }),
            payload
        );
        if (record === null) {
            throw new Error("the request does not frame");
        }
        const answered = new Promise<Answer>((done) => {
            waiting.set(request_id, done);
        });
        await gauge.write(record);
        return answered;
    };
    await ask(MESSAGE_TYPE.HELLO, encode_hello_request({ console_protocol_major: PROTOCOL_MAJOR, console_protocol_minor: PROTOCOL_MINOR, console_version: "test" }));
    return { gauge, ask };
};

const manifest = (change: Partial<pb.BeginObjectTransferRequest["manifest"]> = {}): NonNullable<pb.BeginObjectTransferRequest["manifest"]> => ({
    object_id: SHA,
    object_type: OBJECT_TYPE.DISPLAY_BUNDLE as NonNullable<pb.BeginObjectTransferRequest["manifest"]>["object_type"],
    target_device_id: DEVICE_ID,
    target_hw: HARDWARE,
    format_version: 2,
    encoded_size: 100,
    decoded_size_limit: 100,
    sha256: SHA,
    ...change
});

const begin = (transaction_id: Uint8Array, change: Partial<pb.BeginObjectTransferRequest["manifest"]> = {}): Uint8Array =>
    pb.BeginObjectTransferRequest.encode({ transaction_id, manifest: manifest(change) }).finish();

const chunk = (transaction_id: Uint8Array, offset: number, length: number): Uint8Array =>
    pb.WriteObjectChunkRequest.encode({ transaction_id, offset, data: new Uint8Array(length).fill(offset & 0xff) }).finish();

const commit = (transaction_id: Uint8Array, encoded_size: number): Uint8Array =>
    pb.CommitObjectTransferRequest.encode({ transaction_id, sha256: SHA, encoded_size }).finish();

const abort = (transaction_id: Uint8Array): Uint8Array => pb.AbortObjectTransferRequest.encode({ transaction_id }).finish();

const code = (answer: Answer): [number, number] => [answer.status, answer.detail_code];

describe("the simulated Gauge's object refusals (D-090, docs/17)", () => {
    it("refuses a manifest declaring zero bytes as malformed, and one above the maximum as too large", async () => {
        const { ask } = await attached();
        expect(code(await ask(MESSAGE_TYPE.BEGIN_OBJECT_TRANSFER, begin(TRANSACTION, { encoded_size: 0, decoded_size_limit: 0 }))))
            .toStrictEqual([STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.MALFORMED_PAYLOAD]);
        expect(code(await ask(MESSAGE_TYPE.BEGIN_OBJECT_TRANSFER, begin(TRANSACTION, { encoded_size: 4097, decoded_size_limit: 4097 }))))
            .toStrictEqual([STATUS_CODE.OUT_OF_SPACE, DETAIL_CODE.BUNDLE_TOO_LARGE]);
    });

    it("refuses an identifier of the wrong length as INVALID_IDENTIFIER in a chunk, a commit and an abort", async () => {
        const { gauge, ask } = await attached();
        // Nothing staged comes first for a chunk, as the table orders it.
        expect(code(await ask(MESSAGE_TYPE.WRITE_OBJECT_CHUNK, chunk(SHORT_ID, 0, 10))))
            .toStrictEqual([STATUS_CODE.NOT_FOUND, DETAIL_CODE.NO_TRANSACTION]);
        expect(code(await ask(MESSAGE_TYPE.BEGIN_OBJECT_TRANSFER, begin(TRANSACTION)))[0]).toBe(STATUS_CODE.OK);
        expect(code(await ask(MESSAGE_TYPE.WRITE_OBJECT_CHUNK, chunk(SHORT_ID, 0, 10))))
            .toStrictEqual([STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.INVALID_IDENTIFIER]);
        expect(code(await ask(MESSAGE_TYPE.COMMIT_OBJECT_TRANSFER, commit(SHORT_ID, 100))))
            .toStrictEqual([STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.INVALID_IDENTIFIER]);
        expect(code(await ask(MESSAGE_TYPE.ABORT_OBJECT_TRANSFER, abort(SHORT_ID))))
            .toStrictEqual([STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.INVALID_IDENTIFIER]);
        // None of them touched staging.
        expect(gauge.staging?.staged.length).toBe(0);
        // Another transaction of the right length is still a mismatch.
        expect(code(await ask(MESSAGE_TYPE.WRITE_OBJECT_CHUNK, chunk(new Uint8Array(16).fill(1), 0, 10))))
            .toStrictEqual([STATUS_CODE.NOT_FOUND, DETAIL_CODE.TRANSACTION_MISMATCH]);
    });

    it("refuses a chunk with nothing staged as NOT_FOUND", async () => {
        const { ask } = await attached();
        expect(code(await ask(MESSAGE_TYPE.WRITE_OBJECT_CHUNK, chunk(TRANSACTION, 0, 10))))
            .toStrictEqual([STATUS_CODE.NOT_FOUND, DETAIL_CODE.NO_TRANSACTION]);
    });

    it("checks a commit's size before the transfer's completeness", async () => {
        const { gauge, ask } = await attached();
        await ask(MESSAGE_TYPE.BEGIN_OBJECT_TRANSFER, begin(TRANSACTION));
        await ask(MESSAGE_TYPE.WRITE_OBJECT_CHUNK, chunk(TRANSACTION, 0, 32));
        // Incomplete and naming another size: the size is what is wrong with the request.
        expect(code(await ask(MESSAGE_TYPE.COMMIT_OBJECT_TRANSFER, commit(TRANSACTION, 99))))
            .toStrictEqual([STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.DECLARED_SIZE_MISMATCH]);
        expect(code(await ask(MESSAGE_TYPE.COMMIT_OBJECT_TRANSFER, commit(TRANSACTION, 100))))
            .toStrictEqual([STATUS_CODE.WRONG_STATE, DETAIL_CODE.INCOMPLETE_BUNDLE]);
        expect(gauge.staging?.staged.length).toBe(32);
    });

    it("resumes only the same transaction with an identical manifest", async () => {
        const { ask } = await attached();
        await ask(MESSAGE_TYPE.BEGIN_OBJECT_TRANSFER, begin(TRANSACTION));
        await ask(MESSAGE_TYPE.WRITE_OBJECT_CHUNK, chunk(TRANSACTION, 0, 32));
        // The same SHA-256 under another declared size is another manifest.
        expect(code(await ask(MESSAGE_TYPE.BEGIN_OBJECT_TRANSFER, begin(TRANSACTION, { encoded_size: 101, decoded_size_limit: 101 }))))
            .toStrictEqual([STATUS_CODE.BUSY, DETAIL_CODE.TRANSACTION_BUSY]);
        expect(code(await ask(MESSAGE_TYPE.BEGIN_OBJECT_TRANSFER, begin(new Uint8Array(16).fill(1)))))
            .toStrictEqual([STATUS_CODE.BUSY, DETAIL_CODE.TRANSACTION_BUSY]);
        const resumed = await ask(MESSAGE_TYPE.BEGIN_OBJECT_TRANSFER, begin(TRANSACTION));
        expect(code(resumed)[0]).toBe(STATUS_CODE.OK);
        expect(pb.BeginObjectTransferResponse.decode(resumed.payload)).toMatchObject({ resumed: true, next_offset: 32 });
    });

    it("judges a chunk past the declared size by its end, at the next offset, after contiguity", async () => {
        const { gauge, ask } = await attached();
        await ask(MESSAGE_TYPE.BEGIN_OBJECT_TRANSFER, begin(TRANSACTION));
        await ask(MESSAGE_TYPE.WRITE_OBJECT_CHUNK, chunk(TRANSACTION, 0, 32));
        await ask(MESSAGE_TYPE.WRITE_OBJECT_CHUNK, chunk(TRANSACTION, 32, 32));
        await ask(MESSAGE_TYPE.WRITE_OBJECT_CHUNK, chunk(TRANSACTION, 64, 32));
        // At the next offset, 96, a chunk ending at 104 runs past the 100 declared.
        expect(code(await ask(MESSAGE_TYPE.WRITE_OBJECT_CHUNK, chunk(TRANSACTION, 96, 8))))
            .toStrictEqual([STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.DECLARED_SIZE_MISMATCH]);
        // Neither the next offset nor the previous one: that comes first, whatever its end.
        expect(code(await ask(MESSAGE_TYPE.WRITE_OBJECT_CHUNK, chunk(TRANSACTION, 90, 20))))
            .toStrictEqual([STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.NON_CONTIGUOUS_CHUNK]);
        // The last four bytes end exactly at the declared size.
        expect(code(await ask(MESSAGE_TYPE.WRITE_OBJECT_CHUNK, chunk(TRANSACTION, 96, 4)))[0]).toBe(STATUS_CODE.OK);
        expect(gauge.staging?.staged.length).toBe(100);
    });

    it("refuses a GetObjectStatus that does not decode as malformed, and an unknown type as unsupported", async () => {
        const { ask } = await attached();
        expect(code(await ask(MESSAGE_TYPE.GET_OBJECT_STATUS, Uint8Array.of(0xff, 0xff, 0xff))))
            .toStrictEqual([STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.MALFORMED_PAYLOAD]);
        expect(code(await ask(MESSAGE_TYPE.GET_OBJECT_STATUS, pb.GetObjectStatusRequest.encode({ object_type: 99 as pb.GetObjectStatusRequest["object_type"] }).finish())))
            .toStrictEqual([STATUS_CODE.UNSUPPORTED, DETAIL_CODE.OBJECT_TYPE_UNSUPPORTED]);
    });

    it("reports no built-in layout and no boot outcome on a FACTORY or FAULTED Gauge", async () => {
        const status_of = async (ask: (type: number, payload: Uint8Array) => Promise<Answer>): Promise<pb.GetObjectStatusResponse> => {
            const answer = await ask(MESSAGE_TYPE.GET_OBJECT_STATUS,
                pb.GetObjectStatusRequest.encode({ object_type: OBJECT_TYPE.DISPLAY_BUNDLE as pb.GetObjectStatusRequest["object_type"] }).finish());
            expect(answer.status).toBe(STATUS_CODE.OK);
            return pb.GetObjectStatusResponse.decode(answer.payload);
        };
        const factory = await attached(false);
        expect(await status_of(factory.ask)).toMatchObject({ boot_outcome: OBJECT_BOOT_OUTCOME.NONE, display: { built_in_layout: false } });

        const faulted = await attached();
        faulted.gauge.boot_outcome = OBJECT_BOOT_OUTCOME.REFUSED;
        faulted.gauge.boot_detail = "SCALE_INVALID view 0 widget 0";
        faulted.gauge.device.faulted = true;
        expect(await status_of(faulted.ask)).toMatchObject({ boot_outcome: OBJECT_BOOT_OUTCOME.NONE, boot_detail: "", display: { built_in_layout: false } });

        // A provisioned Gauge with nothing stored shows its built-in layout.
        const provisioned = await attached();
        expect(await status_of(provisioned.ask)).toMatchObject({ boot_outcome: OBJECT_BOOT_OUTCOME.NONE, display: { built_in_layout: true } });
    });

    it("lists format 2 by default and takes it, and as a format 1 Gauge lists 1 and refuses a format 2 manifest", async () => {
        const status_of = async (ask: (type: number, payload: Uint8Array) => Promise<Answer>): Promise<pb.GetObjectStatusResponse> =>
            pb.GetObjectStatusResponse.decode((await ask(MESSAGE_TYPE.GET_OBJECT_STATUS,
                pb.GetObjectStatusRequest.encode({ object_type: OBJECT_TYPE.DISPLAY_BUNDLE as pb.GetObjectStatusRequest["object_type"] }).finish())).payload);
        const current = await attached();
        expect((await status_of(current.ask)).supported_formats).toStrictEqual([2]);
        expect(code(await current.ask(MESSAGE_TYPE.BEGIN_OBJECT_TRANSFER, begin(TRANSACTION)))).toStrictEqual([STATUS_CODE.OK, DETAIL_CODE.NONE]);

        const older = await attached();
        older.gauge.supported_formats = [1];
        expect((await status_of(older.ask)).supported_formats).toStrictEqual([1]);
        expect(code(await older.ask(MESSAGE_TYPE.BEGIN_OBJECT_TRANSFER, begin(TRANSACTION))))
            .toStrictEqual([STATUS_CODE.UNSUPPORTED, DETAIL_CODE.UNSUPPORTED_BUNDLE_FORMAT]);
    });
});
