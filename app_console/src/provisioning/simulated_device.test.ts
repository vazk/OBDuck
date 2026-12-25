// The test double answers refusals with the codes the firmware gives (D-090).
//
// The Console's handling is tested against `SimulatedDevice` in several suites, so a refusal it
// invents under another status or detail would let a Console that branches on the wrong code
// pass. These pin the double to docs/17's Refusal codes for the cases it implements.

import { describe, expect, it } from "vitest";

import { encode_record, make_header, RecordReader } from "../protocol/framing";
import {
    decode_response_preamble,
    encode_begin_provision_request,
    encode_commit_provision_request,
    encode_subscribe_telemetry_request,
    encode_write_provision_chunk_request
} from "../protocol/messages";
import type { ResponseStatus } from "../protocol/messages";
import { DETAIL_CODE, FLAG_REQUEST, MESSAGE_TYPE, PROTOCOL_MAJOR, PROTOCOL_MINOR, STATUS_CODE } from "../protocol/usb_constants";
import { SimulatedDevice } from "./simulated_device";

const TRANSACTION_A = new Uint8Array(16).fill(0xa1);
const TRANSACTION_B = new Uint8Array(16).fill(0xb2);
const PROJECT = new Uint8Array(16).fill(0x10);
const DEVICE = new Uint8Array(16).fill(0x70);

/** One request through the double's real framing; the answer's preamble. */
const ask = async (device: SimulatedDevice, message_type: number, payload: Uint8Array): Promise<ResponseStatus | null> => {
    const reader = new RecordReader();
    const answer = new Promise<ResponseStatus | null>((resolve) => {
        device.set_handlers({
            data: (chunk) => {
                for (const outcome of reader.push_chunk(chunk)) {
                    if (outcome.status === "record") {
                        resolve(decode_response_preamble(outcome.validation.payload));
                    }
                }
            },
            lost: () => resolve(null)
        });
    });
    const record = encode_record(make_header({
        major: PROTOCOL_MAJOR,
        minor: PROTOCOL_MINOR,
        message_type,
        flags: FLAG_REQUEST,
        request_id: 7,
        payload_length: payload.length
    }), payload);
    if (record === null) {
        throw new Error("the request does not frame");
    }
    await device.write(record);
    return await answer;
};

const begin = (transaction_id: Uint8Array, sha256: Uint8Array): Uint8Array =>
    encode_begin_provision_request({
        transaction_id,
        manifest: {
            bundle_format_version: 1,
            target_device_id: DEVICE,
            target_hardware: "sim-hw",
            project_id: PROJECT,
            project_revision: 1,
            encoded_size: 4,
            decoded_size_limit: 4,
            sha256
        },
        replace_pending: false
    });

const codes = (status: ResponseStatus | null): [number, number] => [status?.status ?? -1, status?.detail_code ?? -1];

describe("SimulatedDevice refusals", () => {
    it("answers with docs/17's status and detail for each refusal it implements", async () => {
        const device = new SimulatedDevice();
        await device.open();
        const subscribe = encode_subscribe_telemetry_request({ requested_hz: 10, expected_dictionary_sha256: new Uint8Array(32) });
        // S3: a factory device holds no configuration to decode against.
        expect(codes(await ask(device, MESSAGE_TYPE.SUBSCRIBE_TELEMETRY, subscribe))).toStrictEqual([STATUS_CODE.WRONG_STATE, DETAIL_CODE.NONE]);
        // C1 and K2: nothing staged.
        const chunk = encode_write_provision_chunk_request({ transaction_id: TRANSACTION_A, offset: 0, data: Uint8Array.of(1, 2, 3, 4) });
        expect(codes(await ask(device, MESSAGE_TYPE.WRITE_PROVISION_CHUNK, chunk))).toStrictEqual([STATUS_CODE.NOT_FOUND, DETAIL_CODE.NO_TRANSACTION]);
        const commit = encode_commit_provision_request({ transaction_id: TRANSACTION_A, sha256: new Uint8Array(32), encoded_size: 4 });
        expect(codes(await ask(device, MESSAGE_TYPE.COMMIT_PROVISION, commit))).toStrictEqual([STATUS_CODE.NOT_FOUND, DETAIL_CODE.NO_TRANSACTION]);

        // B11: another transaction pending, no replace.
        expect(codes(await ask(device, MESSAGE_TYPE.BEGIN_PROVISION, begin(TRANSACTION_A, new Uint8Array(32))))).toStrictEqual([STATUS_CODE.OK, DETAIL_CODE.NONE]);
        expect(codes(await ask(device, MESSAGE_TYPE.BEGIN_PROVISION, begin(TRANSACTION_B, new Uint8Array(32))))).toStrictEqual([STATUS_CODE.BUSY, DETAIL_CODE.TRANSACTION_BUSY]);

        // K7: staged bytes whose SHA-256 is not the manifest's, which drops staging (D-085).
        expect(codes(await ask(device, MESSAGE_TYPE.WRITE_PROVISION_CHUNK, chunk))).toStrictEqual([STATUS_CODE.OK, DETAIL_CODE.NONE]);
        expect(codes(await ask(device, MESSAGE_TYPE.COMMIT_PROVISION, commit))).toStrictEqual([STATUS_CODE.INTEGRITY_FAILED, DETAIL_CODE.DIGEST_MISMATCH]);
        expect(device.pending).toBeNull();
    });
});
