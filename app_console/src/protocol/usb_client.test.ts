// The Console client: request identity, the negotiation gate, response routing, the outbound
// authority guard, and telemetry backpressure.
//
// The device side here is a stub that produces wire records; the real dispatcher is tested in
// `lib_firmware/components/usb_protocol`. What is under test is the Console's behaviour when
// a device answers, answers wrongly, or answers something nobody asked for.

import { describe, expect, it } from "vitest";

import { encode_record, make_header, RecordReader } from "./framing";
import {
    empty_response_status,
    encode_get_status_request,
    encode_get_status_response,
    encode_hello_response,
    encode_telemetry_event
} from "./messages";
import type { HelloResponse, StatusReport, TelemetryEvent } from "./messages";
import { TRANSPORT_ORIGIN } from "./authority";
import { encode_execute_command_response } from "./commands";
import type { CommandResult, ExecuteCommandResponse } from "./commands";
import { CommandRequest as GeneratedCommandRequest } from "./generated/control";
import { UsbClient } from "./usb_client";
import type { ResponseArrival } from "./usb_client";
import {
    DETAIL_CODE,
    DEVICE_ROLE,
    FLAG_EVENT,
    FLAG_RESPONSE,
    MAX_PAYLOAD_SIZE,
    MESSAGE_TYPE,
    PROTOCOL_MAJOR,
    PROVISIONING_STATE,
    STATUS_CODE
} from "./usb_constants";

const DICTIONARY = Uint8Array.from(
    Array.from({ length: 32 }, (_value, index) => (index * 7 + 3) & 0xff)
);

const device_record = (
    message_type: number,
    request_id: number,
    payload: Uint8Array,
    options: { flags?: number; major?: number } = {}
): Uint8Array => {
    const record = encode_record(
        make_header({
            major: options.major ?? PROTOCOL_MAJOR,
            message_type,
            flags: options.flags ?? FLAG_RESPONSE,
            request_id,
            payload_length: payload.length
        }),
        payload
    );
    if (record === null) {
        throw new Error("the stub device produced an unencodable record");
    }
    return record;
};

const hello_payload = (overrides: Partial<HelloResponse> = {}): Uint8Array =>
    encode_hello_response({
        status: empty_response_status(),
        device_kind: DEVICE_ROLE.HUB,
        hardware_revision: "rev-b",
        firmware_version: "0.1.0+test",
        supported: { min_major: 1, max_major: 1, max_minor: 0 },
        provisioning_state: PROVISIONING_STATE.FACTORY,
        factory_wifi_mac: Uint8Array.from([0x7c, 0xdf, 0xa1, 1, 2, 3]),
        device_id: Uint8Array.from(Array.from({ length: 16 }, (_value, index) => 0x10 + index)),
        project_id: new Uint8Array(0),
        project_revision: 0,
        limits: {
            max_record_payload: MAX_PAYLOAD_SIZE,
            max_provision_chunk: 1024,
            max_bundle_bytes: 4096,
            max_pipelined_requests: 1,
            max_telemetry_signals: 16
        },
        pending_transaction_id: new Uint8Array(0),
        ...overrides
    });

const telemetry_payload = (sequence: number, value: number, dropped: number): Uint8Array => {
    const event: TelemetryEvent = {
        dictionary_sha256: DICTIONARY,
        monotonic_us: sequence * 20000,
        signals: [{ slot: 0, value, acquisition_group: 1, valid: true }],
        ages: [{ acquisition_group: 1, age_ms: 16, stale: false }],
        dropped_since_last: dropped,
        sequence
    };
    const encoded = encode_telemetry_event(event);
    if (encoded === null) {
        throw new Error("the stub device produced an unencodable telemetry event");
    }
    return encoded;
};

const negotiate = (
    client: UsbClient,
    limits: { max_pipelined_requests?: number } = {}
): number => {
    const request = client.begin_request(MESSAGE_TYPE.HELLO, new Uint8Array(0));
    if (!request.ok) {
        throw new Error(`Hello was refused: ${request.reason}`);
    }
    const payload = hello_payload({
        limits: {
            max_record_payload: MAX_PAYLOAD_SIZE,
            max_provision_chunk: 1024,
            max_bundle_bytes: 4096,
            max_pipelined_requests: limits.max_pipelined_requests ?? 1,
            max_telemetry_signals: 16
        }
    });
    client.consume(device_record(MESSAGE_TYPE.HELLO, request.request_id, payload));
    return request.request_id;
};

// Like negotiate(), for a client whose ids come from a scripted draw list: the Hello draw
// is consumed from the front of that list first.
const negotiate_with_draws = (
    client: UsbClient,
    draws: number[],
    limits: { max_pipelined_requests?: number } = {}
): void => {
    draws.unshift(0x7777);
    negotiate(client, limits);
};

describe("Hello negotiation", () => {
    it("records the device identity and opens the gate", () => {
        const client = new UsbClient();
        expect(client.hello_completed).toBe(false);

        const request = client.begin_request(MESSAGE_TYPE.HELLO, new Uint8Array(0));
        expect(request.ok).toBe(true);
        const arrivals = client.consume(
            device_record(MESSAGE_TYPE.HELLO, (request as { request_id: number }).request_id,
                hello_payload())
        );

        expect(arrivals).toHaveLength(1);
        expect(arrivals[0]?.kind).toBe("response");
        expect(client.hello_completed).toBe(true);
        expect(client.device?.device_kind).toBe(DEVICE_ROLE.HUB);
        expect(client.device?.limits?.max_provision_chunk).toBe(1024);
        expect(client.pending_count).toBe(0);
    });

    it("refuses a state-changing request before negotiation has finished", () => {
        const client = new UsbClient();
        const refused = client.begin_request(MESSAGE_TYPE.SUBSCRIBE_TELEMETRY, new Uint8Array(0));
        expect(refused.ok).toBe(false);
        expect((refused as { reason: string }).reason).toContain("Hello");
    });

    it("lets GetStatus through first, because it is the harmless bootstrap operation", () => {
        const client = new UsbClient();
        const request = client.begin_request(MESSAGE_TYPE.GET_STATUS, new Uint8Array(0));
        expect(request.ok).toBe(true);

        const payload = encode_get_status_response({
            status: empty_response_status(),
            report: null,
            telemetry_subscription_active: false,
            log_read_session_active: false,
            provisioning_state: PROVISIONING_STATE.FACTORY,
            pending_transaction_id: new Uint8Array(0)
        });
        const arrivals = client.consume(
            device_record(MESSAGE_TYPE.GET_STATUS,
                (request as { request_id: number }).request_id, payload)
        );
        expect(arrivals[0]?.kind).toBe("response");
    });

    it("reports a device speaking a major it does not implement", () => {
        // The envelope is bootstrap-stable across majors precisely so this looks like a
        // version mismatch and not a broken cable.
        const client = new UsbClient();
        const request = client.begin_request(MESSAGE_TYPE.HELLO, new Uint8Array(0));
        const arrivals = client.consume(
            device_record(
                MESSAGE_TYPE.HELLO,
                (request as { request_id: number }).request_id,
                new Uint8Array(0),
                { major: 2 }
            )
        );
        expect(arrivals).toHaveLength(1);
        expect(arrivals[0]?.kind).toBe("version_mismatch");
        expect((arrivals[0] as { device_major: number }).device_major).toBe(2);
        expect(client.hello_completed).toBe(false);
    });

    it("surfaces an UNSUPPORTED_MAJOR answer sent under a major it does understand", () => {
        const client = new UsbClient();
        const request = client.begin_request(MESSAGE_TYPE.HELLO, new Uint8Array(0));
        const payload = hello_payload({
            status: { status: STATUS_CODE.UNSUPPORTED_MAJOR, detail_code: 0, human_detail: "" }
        });
        const arrivals = client.consume(
            device_record(MESSAGE_TYPE.HELLO,
                (request as { request_id: number }).request_id, payload)
        );
        expect(arrivals[0]?.kind).toBe("response");
        expect((arrivals[0] as { status: { status: number } }).status.status).toBe(
            STATUS_CODE.UNSUPPORTED_MAJOR
        );
        // The reply is surfaced, but it did not finish negotiation: the firmware opens its own
        // gate only on the OK path, and the Console is not more permissive than the device.
        expect(client.hello_completed).toBe(false);
        expect(client.device).toBeNull();
    });

    it("does not open the gate on a Hello that reports an error", () => {
        // An INTERNAL_ERROR reply still carries identity fields a naive decoder would happily
        // record. Recording them is not the same as having negotiated.
        const client = new UsbClient();
        const request = client.begin_request(MESSAGE_TYPE.HELLO, new Uint8Array(0));
        const payload = hello_payload({
            status: { status: STATUS_CODE.INTERNAL_ERROR, detail_code: 0, human_detail: "" }
        });
        const arrivals = client.consume(
            device_record(MESSAGE_TYPE.HELLO,
                (request as { request_id: number }).request_id, payload)
        );
        expect(arrivals[0]?.kind).toBe("response");
        expect(client.hello_completed).toBe(false);
        expect(client.device).toBeNull();
        // And a state-changing request is still refused before a byte is written.
        const blocked = client.begin_request(MESSAGE_TYPE.SUBSCRIBE_TELEMETRY, new Uint8Array(0));
        expect(blocked.ok).toBe(false);
    });

    it("does not open the gate when the advertised range excludes its own major", () => {
        const client = new UsbClient();
        const request = client.begin_request(MESSAGE_TYPE.HELLO, new Uint8Array(0));
        const payload = hello_payload({ supported: { min_major: 2, max_major: 3, max_minor: 0 } });
        client.consume(
            device_record(MESSAGE_TYPE.HELLO,
                (request as { request_id: number }).request_id, payload)
        );
        expect(client.hello_completed).toBe(false);
    });

    it("does not open the gate when the reply omits the supported range", () => {
        const client = new UsbClient();
        const request = client.begin_request(MESSAGE_TYPE.HELLO, new Uint8Array(0));
        client.consume(
            device_record(MESSAGE_TYPE.HELLO,
                (request as { request_id: number }).request_id,
                hello_payload({ supported: null }))
        );
        expect(client.hello_completed).toBe(false);
    });

    it("opens the gate when the range covers its major, whatever the minor", () => {
        // D-053: a minor difference is never a reason to refuse.
        const client = new UsbClient();
        const request = client.begin_request(MESSAGE_TYPE.HELLO, new Uint8Array(0));
        const payload = hello_payload({ supported: { min_major: 1, max_major: 1, max_minor: 7 } });
        client.consume(
            device_record(MESSAGE_TYPE.HELLO,
                (request as { request_id: number }).request_id, payload)
        );
        expect(client.hello_completed).toBe(true);
    });
});

describe("request identity", () => {
    it("draws each id from the random source, skipping zero and ids still pending", () => {
        // D-064: ids are random so a restarted Console can never resume the sequence of
        // a previous process inside one Hub boot. The source is injectable so the two
        // rules layered on it are provable: zero is not a request id, and an id still
        // awaiting its response is not reused within the connection.
        const draws = [0, 5, 5, 9];
        const client = new UsbClient({ random_request_id: () => draws.shift() ?? 0x1234 });
        negotiate_with_draws(client, draws, { max_pipelined_requests: 2 });
        const first = client.begin_request(MESSAGE_TYPE.GET_STATUS, new Uint8Array(0));
        expect((first as { request_id: number }).request_id).toBe(5);
        const second = client.begin_request(MESSAGE_TYPE.GET_STATUS, new Uint8Array(0));
        expect((second as { request_id: number }).request_id).toBe(9);
    });

    it("gives two Consoles started fresh different first ids", () => {
        // The defect this replaces: a counter that began at one in every process, so a
        // restarted Console sent a new command under an id the Hub had already answered.
        const one = new UsbClient();
        const two = new UsbClient();
        const first = one.begin_request(MESSAGE_TYPE.HELLO, new Uint8Array(0));
        const second = two.begin_request(MESSAGE_TYPE.HELLO, new Uint8Array(0));
        expect((first as { request_id: number }).request_id).not.toBe(
            (second as { request_id: number }).request_id
        );
    });

    it("issues nonzero ids and never reuses one inside a connection", () => {
        const client = new UsbClient();
        negotiate(client, { max_pipelined_requests: 64 });
        const seen = new Set<number>();
        for (let index = 0; index < 50; index += 1) {
            const request = client.begin_request(MESSAGE_TYPE.GET_STATUS, new Uint8Array(0));
            expect(request.ok).toBe(true);
            const id = (request as { request_id: number }).request_id;
            expect(id).not.toBe(0);
            expect(seen.has(id)).toBe(false);
            seen.add(id);
        }
    });

    it("retries with the identical bytes it sent the first time", () => {
        // The specification requires a retry to use the same request id and an identical
        // payload; re-encoding from fields that may have moved is how that stops being true.
        const client = new UsbClient();
        negotiate(client);
        const request = client.begin_request(MESSAGE_TYPE.GET_STATUS, new Uint8Array([1, 2, 3]));
        const id = (request as { request_id: number }).request_id;
        const first = (request as { record: Uint8Array }).record;
        const retry = client.retry_request(id);
        expect(retry).not.toBeNull();
        expect(Array.from(retry as Uint8Array)).toStrictEqual(Array.from(first));
    });

    it("forgets an abandoned request without inventing a status", () => {
        // A timeout is a Console-side outcome, not a fabricated device response.
        const client = new UsbClient();
        negotiate(client);
        const request = client.begin_request(MESSAGE_TYPE.GET_STATUS, new Uint8Array(0));
        const id = (request as { request_id: number }).request_id;
        expect(client.pending_count).toBe(1);
        client.abandon_request(id);
        expect(client.pending_count).toBe(0);
        expect(client.retry_request(id)).toBeNull();
    });
});

describe("request lifecycle", () => {
    it("refuses a request beyond the negotiated pipelining cap", () => {
        // docs/17: ordinary queries may be pipelined up to the device-advertised limit, which
        // is one if omitted. The stub device advertises one, so the second outstanding
        // request is refused here rather than answered BUSY by the device.
        const client = new UsbClient();
        negotiate(client);
        const first = client.begin_request(MESSAGE_TYPE.GET_STATUS, new Uint8Array(0));
        expect(first.ok).toBe(true);
        const second = client.begin_request(MESSAGE_TYPE.GET_STATUS, new Uint8Array(0));
        expect(second.ok).toBe(false);
        expect((second as { reason: string }).reason).toContain("pipelin");
        // Answering the first frees the slot.
        client.consume(device_record(MESSAGE_TYPE.GET_STATUS,
            (first as { request_id: number }).request_id, new Uint8Array(0)));
        expect(client.begin_request(MESSAGE_TYPE.GET_STATUS, new Uint8Array(0)).ok).toBe(true);
    });

    it("expires a request that outlives its timeout and then treats its answer as unsolicited", () => {
        // A timeout is a Console-side outcome. The client owns no timer, so the caller
        // supplies the clock and asks what expired; nothing here invents a device status.
        let now = 0;
        const client = new UsbClient({ now_ms: () => now, request_timeout_ms: 500 });
        negotiate(client);
        const request = client.begin_request(MESSAGE_TYPE.GET_STATUS, new Uint8Array(0));
        const id = (request as { request_id: number }).request_id;
        now = 499;
        expect(client.expire_requests()).toStrictEqual([]);
        now = 500;
        expect(client.expire_requests()).toStrictEqual([id]);
        expect(client.pending_count).toBe(0);
        const late = client.consume(device_record(MESSAGE_TYPE.GET_STATUS, id, new Uint8Array(0)));
        expect(late[0]?.kind).toBe("discarded");
        expect((late[0] as { reason: string }).reason).toBe("unsolicited_response");
    });

    it("keeps a state-changing request across a reconnect so it can be retried with the same bytes", () => {
        // docs/17: a state-changing request may be retried after a USB reconnect inside the
        // same Hub boot, with the same request id and identical payload. A reset therefore
        // interrupts such a request rather than forgetting it; queries are simply dropped.
        const client = new UsbClient();
        negotiate(client);
        const query = client.begin_request(MESSAGE_TYPE.GET_STATUS, new Uint8Array(0));
        client.consume(device_record(MESSAGE_TYPE.GET_STATUS,
            (query as { request_id: number }).request_id, new Uint8Array(0)));
        const mutation = client.begin_request(MESSAGE_TYPE.SUBSCRIBE_TELEMETRY, new Uint8Array([8, 50]));
        const id = (mutation as { request_id: number }).request_id;
        const first_bytes = (mutation as { record: Uint8Array }).record;

        client.connection_reset();
        expect(client.pending_count).toBe(0);
        expect(client.interrupted_count).toBe(1);
        // Not before negotiation: the new connection has not proved it is the same major.
        expect(client.retry_request(id)).toBeNull();

        negotiate(client);
        const retry = client.retry_request(id);
        expect(retry).not.toBeNull();
        expect(Array.from(retry as Uint8Array)).toStrictEqual(Array.from(first_bytes));
        expect(client.pending_count).toBe(1);
        expect(client.interrupted_count).toBe(0);
    });

    it("drops a pending query at reset and does not offer it for retry", () => {
        const client = new UsbClient();
        negotiate(client);
        const query = client.begin_request(MESSAGE_TYPE.GET_STATUS, new Uint8Array(0));
        const id = (query as { request_id: number }).request_id;
        client.connection_reset();
        negotiate(client);
        expect(client.interrupted_count).toBe(0);
        expect(client.retry_request(id)).toBeNull();
    });
});

describe("routing what the device sends", () => {
    it("drops a response nobody asked for", () => {
        const client = new UsbClient();
        negotiate(client);
        const arrivals = client.consume(
            device_record(MESSAGE_TYPE.GET_STATUS, 999, new Uint8Array(0))
        );
        expect(arrivals).toHaveLength(1);
        expect(arrivals[0]?.kind).toBe("discarded");
        expect((arrivals[0] as { reason: string }).reason).toBe("unsolicited_response");
    });

    it("drops a response whose type does not match the request it claims to answer", () => {
        const client = new UsbClient();
        negotiate(client);
        const request = client.begin_request(MESSAGE_TYPE.GET_STATUS, new Uint8Array(0));
        const id = (request as { request_id: number }).request_id;

        const arrivals = client.consume(
            device_record(MESSAGE_TYPE.SUBSCRIBE_TELEMETRY, id, new Uint8Array(0))
        );
        expect(arrivals[0]?.kind).toBe("discarded");
        // The request is still outstanding; it was not answered by something else.
        expect(client.pending_count).toBe(1);
    });

    it("drops a request arriving at a Console rather than answering it", () => {
        const client = new UsbClient();
        negotiate(client);
        const arrivals = client.consume(
            device_record(MESSAGE_TYPE.GET_STATUS, 7, new Uint8Array(0), { flags: 0x0001 })
        );
        expect(arrivals[0]?.kind).toBe("discarded");
        expect((arrivals[0] as { reason: string }).reason).toBe("unexpected_request");
    });

    it("reports a malformed stream without losing the next good record", () => {
        const client = new UsbClient();
        negotiate(client);
        const request = client.begin_request(MESSAGE_TYPE.GET_STATUS, new Uint8Array(0));
        const id = (request as { request_id: number }).request_id;
        const good = device_record(MESSAGE_TYPE.GET_STATUS, id, new Uint8Array(0));

        const garbage = Uint8Array.from([0x05, 0x01, 0x02, 0x00, 0x00]);
        const stream = new Uint8Array(garbage.length + good.length);
        stream.set(garbage, 0);
        stream.set(good, garbage.length);

        const arrivals = client.consume(stream);
        expect(arrivals.filter((arrival) => arrival.kind === "discarded").length).toBe(2);
        expect(arrivals[arrivals.length - 1]?.kind).toBe("response");
    });
});

describe("telemetry backpressure on the Console side", () => {
    it("coalesces to the latest event instead of queueing a backlog", () => {
        const client = new UsbClient();
        negotiate(client);

        for (let sequence = 1; sequence <= 100; sequence += 1) {
            client.consume(
                device_record(MESSAGE_TYPE.TELEMETRY_EVENT, 0, telemetry_payload(sequence, sequence, 0),
                    { flags: FLAG_EVENT })
            );
        }

        expect(client.telemetry.received_total).toBe(100);
        expect(client.telemetry.coalesced_total).toBe(99);

        const latest = client.telemetry.take();
        expect(latest?.sequence).toBe(100);
        expect(latest?.signals[0]?.value).toBe(100);
        // No replay of missed live telemetry: there is nothing left behind.
        expect(client.telemetry.take()).toBeNull();
    });

    it("keeps the device's own drop count separate from the Console's", () => {
        const client = new UsbClient();
        negotiate(client);

        client.consume(
            device_record(MESSAGE_TYPE.TELEMETRY_EVENT, 0, telemetry_payload(1, 1, 9),
                { flags: FLAG_EVENT })
        );
        client.consume(
            device_record(MESSAGE_TYPE.TELEMETRY_EVENT, 0, telemetry_payload(2, 2, 4),
                { flags: FLAG_EVENT })
        );

        // 13 events the Hub dropped because this Console was slow to read, and one the
        // Console itself replaced before rendering. They are different numbers and they mean
        // different things.
        expect(client.telemetry.device_dropped_total).toBe(13);
        expect(client.telemetry.coalesced_total).toBe(1);
    });

    it("drops a telemetry event that carries a request id", () => {
        const client = new UsbClient();
        negotiate(client);
        const arrivals = client.consume(
            device_record(MESSAGE_TYPE.TELEMETRY_EVENT, 5, telemetry_payload(1, 1, 0),
                { flags: FLAG_EVENT })
        );
        expect(arrivals[0]?.kind).toBe("discarded");
        expect((arrivals[0] as { error: string }).error).toBe("bad_flags");
        expect(client.telemetry.received_total).toBe(0);
    });
});

describe("the outbound guard inside the client", () => {
    it("refuses to put a local-USB-only type on a radio transport", () => {
        const client = new UsbClient({ origin: TRANSPORT_ORIGIN.RADIO });
        const refused = client.begin_request(MESSAGE_TYPE.SET_CAN_MODE, new Uint8Array(0));
        expect(refused.ok).toBe(false);
        expect((refused as { detail_code: number }).detail_code).toBe(DETAIL_CODE.LOCAL_USB_ONLY);
    });

    it("refuses an oversized payload before encoding anything", () => {
        const client = new UsbClient();
        negotiate(client);
        const refused = client.begin_request(
            MESSAGE_TYPE.WRITE_PROVISION_CHUNK,
            new Uint8Array(MAX_PAYLOAD_SIZE + 1)
        );
        expect(refused.ok).toBe(false);
        expect(client.pending_count).toBe(0);
    });
});

describe("reconnecting", () => {
    it("clears negotiation, outstanding requests and telemetry", () => {
        const client = new UsbClient();
        negotiate(client);
        client.begin_request(MESSAGE_TYPE.GET_STATUS, new Uint8Array(0));
        client.consume(
            device_record(MESSAGE_TYPE.TELEMETRY_EVENT, 0, telemetry_payload(1, 1, 0),
                { flags: FLAG_EVENT })
        );

        client.connection_reset();

        expect(client.hello_completed).toBe(false);
        expect(client.pending_count).toBe(0);
        expect(client.telemetry.received_total).toBe(0);
        // And the gate is closed again: the Console must re-negotiate on the new connection.
        expect(
            client.begin_request(MESSAGE_TYPE.SUBSCRIBE_TELEMETRY, new Uint8Array(0)).ok
        ).toBe(false);
    });
});

// --- ExecuteCommand ------------------------------------------------------------

const SENDER = Uint8Array.from(Array.from({ length: 16 }, (_value, index) => 0xa0 + index));
const NONCE_A = Uint8Array.from(Array.from({ length: 16 }, (_value, index) => 0x30 + index));
const NONCE_B = Uint8Array.from(Array.from({ length: 16 }, (_value, index) => 0x90 + index));
const WILDCARD = new Uint8Array(16);

const report_with = (boot_nonce: Uint8Array): StatusReport => ({
    project_id: new Uint8Array(16).fill(0x20),
    hub_device_id: new Uint8Array(16).fill(0x10),
    project_revision: 2,
    state_revision: 4,
    boot_nonce,
    can_mode: 0,
    streaming: true,
    logging: false,
    storage_fault: false,
    configuration_fault: false,
    dictionary_sha256: DICTIONARY,
    last_error: 0,
    fw_version: "",
    uptime_us: 0
});

const result_of = (request_id: number, status: number, state_revision = 0): CommandResult => ({
    request_id,
    status,
    detail_code: 0,
    state_revision,
    human_detail: ""
});

const answered = (request_id: number, report: StatusReport | null = null): ExecuteCommandResponse => ({
    status: empty_response_status(),
    result: result_of(request_id, STATUS_CODE.OK, 4),
    report
});

const refused_with = (request_id: number, status: number, human_detail = ""): ExecuteCommandResponse => ({
    status: { status, detail_code: 0, human_detail },
    result: { ...result_of(request_id, status), human_detail },
    report: null
});

const command_client = (): UsbClient => {
    let draw = 0x2000;
    const client = new UsbClient({
        sender_id: SENDER,
        random_request_id: () => {
            draw += 1;
            return draw;
        }
    });
    negotiate(client);
    return client;
};

const sent_command = (record: Uint8Array): { header_request_id: number; payload: GeneratedCommandRequest } => {
    const outcome = new RecordReader().push_chunk(record)[0];
    if (outcome === undefined || outcome.status !== "record" || outcome.validation.header === null) {
        throw new Error("the client produced a record that does not parse");
    }
    return {
        header_request_id: outcome.validation.header.request_id,
        payload: GeneratedCommandRequest.decode(outcome.validation.payload)
    };
};

const send = (client: UsbClient, request_id: number, response: ExecuteCommandResponse): ResponseArrival => {
    const arrivals = client.consume(device_record(
        MESSAGE_TYPE.EXECUTE_COMMAND,
        request_id,
        encode_execute_command_response(response)
    ));
    const arrival = arrivals[0];
    if (arrivals.length !== 1 || arrival?.kind !== "response") {
        throw new Error("the answer was not delivered as a response");
    }
    return arrival;
};

const begin = (client: UsbClient, draft: Parameters<UsbClient["begin_execute_command"]>[0]): {
    request_id: number;
    record: Uint8Array;
} => {
    const outbound = client.begin_execute_command(draft);
    if (!outbound.ok) {
        throw new Error(`refused: ${outbound.reason}`);
    }
    return outbound;
};

const learn = (client: UsbClient, nonce: Uint8Array): void => {
    const request = begin(client, { project_revision: 2, command: { kind: "get_status", args: {} } });
    send(client, request.request_id, answered(request.request_id, report_with(nonce)));
};

const STOP_STREAMING = { project_revision: 2, command: { kind: "set_streaming", args: { enabled: false } } } as const;

describe("ExecuteCommand in the client", () => {
    it("writes the one id it draws into both the header and the payload", () => {
        // docs/17: the payload request_id MUST equal the header's. One CSPRNG draw, used twice;
        // zero is still not a request id.
        const draws = [0, 0x1234abcd];
        const client = new UsbClient({ sender_id: SENDER, random_request_id: () => draws.shift() ?? 0x99 });
        negotiate_with_draws(client, draws);
        const request = begin(client, { project_revision: 2, command: { kind: "get_status", args: {} } });
        const sent = sent_command(request.record);
        expect(request.request_id).toBe(0x1234abcd);
        expect(sent.header_request_id).toBe(0x1234abcd);
        expect(sent.payload.request_id).toBe(0x1234abcd);
        expect(Array.from(sent.payload.sender_id)).toStrictEqual(Array.from(SENDER));
    });

    it("refuses to put ExecuteCommand on a radio transport", () => {
        const client = new UsbClient({ origin: TRANSPORT_ORIGIN.RADIO, sender_id: SENDER });
        const refused = client.begin_execute_command(STOP_STREAMING);
        expect(refused.ok).toBe(false);
        expect((refused as { detail_code: number }).detail_code).toBe(DETAIL_CODE.LOCAL_USB_ONLY);
    });

    it("will not frame an ExecuteCommand payload it did not build", () => {
        // A payload built elsewhere carries its own request_id, and the header would carry a
        // second one: two identities for one operation.
        const client = command_client();
        const refused = client.begin_request(MESSAGE_TYPE.EXECUTE_COMMAND, new Uint8Array([0x10, 0x01]));
        expect(refused.ok).toBe(false);
        expect(client.pending_count).toBe(0);
    });

    it("refuses before Hello and without a sender identity", () => {
        const early = new UsbClient({ sender_id: SENDER });
        const before_hello = early.begin_execute_command(STOP_STREAMING);
        expect(before_hello.ok).toBe(false);
        expect((before_hello as { reason: string }).reason).toContain("Hello");

        const anonymous = new UsbClient();
        negotiate(anonymous);
        const no_sender = anonymous.begin_execute_command({
            project_revision: 2,
            command: { kind: "get_status", args: {} }
        });
        expect(no_sender.ok).toBe(false);
        expect((no_sender as { reason: string }).reason).toContain("sender_id");
        expect(anonymous.pending_count).toBe(0);
    });

    it("asks GetStatus with the wildcard and refuses a mutation until it knows the nonce", () => {
        const client = command_client();
        expect(client.boot_nonce).toBeNull();
        const refused = client.begin_execute_command(STOP_STREAMING);
        expect(refused.ok).toBe(false);
        expect(client.pending_count).toBe(0);

        const status = begin(client, { project_revision: 2, command: { kind: "get_status", args: {} } });
        expect(Array.from(sent_command(status.record).payload.boot_nonce)).toStrictEqual(Array.from(WILDCARD));
    });

    it("learns the nonce from an ExecuteCommand GetStatus and puts it in the next mutation", () => {
        const client = command_client();
        learn(client, NONCE_A);
        expect(Array.from(client.boot_nonce ?? [])).toStrictEqual(Array.from(NONCE_A));

        const mutation = begin(client, STOP_STREAMING);
        expect(Array.from(sent_command(mutation.record).payload.boot_nonce)).toStrictEqual(Array.from(NONCE_A));
        // What the client hands out is a copy.
        client.boot_nonce?.fill(0);
        expect(Array.from(client.boot_nonce ?? [])).toStrictEqual(Array.from(NONCE_A));
    });

    it("learns the nonce from a product GetStatus too", () => {
        const client = command_client();
        const request = client.begin_request(MESSAGE_TYPE.GET_STATUS, encode_get_status_request());
        const id = (request as { request_id: number }).request_id;
        client.consume(device_record(MESSAGE_TYPE.GET_STATUS, id, encode_get_status_response({
            status: empty_response_status(),
            report: report_with(NONCE_B),
            telemetry_subscription_active: false,
            log_read_session_active: false,
            provisioning_state: PROVISIONING_STATE.PROVISIONED,
            pending_transaction_id: new Uint8Array(0)
        })));
        expect(Array.from(client.boot_nonce ?? [])).toStrictEqual(Array.from(NONCE_B));
    });

    it("does not learn from a GetStatus that was refused", () => {
        const client = command_client();
        const request = begin(client, { project_revision: 2, command: { kind: "get_status", args: {} } });
        send(client, request.request_id, {
            ...refused_with(request.request_id, STATUS_CODE.INTERNAL_ERROR),
            report: report_with(NONCE_A)
        });
        expect(client.boot_nonce).toBeNull();
    });

    it("refuses an answer whose CommandResult names another request ID than its header", () => {
        // docs/17: one operation, one identity. A result for another request is not this one's,
        // whatever its status says, so it is neither delivered nor learned from.
        const client = command_client();
        const request = begin(client, { project_revision: 2, command: { kind: "get_status", args: {} } });
        const arrival = send(client, request.request_id, {
            ...answered(request.request_id, report_with(NONCE_A)),
            result: result_of(request.request_id + 1, STATUS_CODE.OK, 4)
        });
        expect(arrival.command).toBeNull();
        expect(client.boot_nonce).toBeNull();
        expect(client.pending_count).toBe(0);
    });

    it("forgets the nonce when a command that carried it is refused WRONG_STATE", () => {
        const client = command_client();
        learn(client, NONCE_A);
        const mutation = begin(client, STOP_STREAMING);
        const arrival = send(client, mutation.request_id, refused_with(mutation.request_id, STATUS_CODE.WRONG_STATE));
        expect(arrival.command?.status.status).toBe(STATUS_CODE.WRONG_STATE);
        expect(client.boot_nonce).toBeNull();
        // And the next mutation waits for a GetStatus rather than repeating a stale nonce.
        expect(client.begin_execute_command(STOP_STREAMING).ok).toBe(false);
    });

    it("forgets on WRONG_STATE whatever human_detail says", () => {
        const client = command_client();
        learn(client, NONCE_A);
        const mutation = begin(client, STOP_STREAMING);
        send(client, mutation.request_id,
            refused_with(mutation.request_id, STATUS_CODE.WRONG_STATE, "boot nonce is current"));
        expect(client.boot_nonce).toBeNull();
    });

    it("keeps the nonce on a WRONG_STATE whose detail is not NONE", () => {
        // D-083: steps 3 to 5 refuse with detail NONE. HELLO_REQUIRED is step 1, and the log
        // commands' NOT_IMPLEMENTED_IN_THIS_BUILD comes from a command that passed the nonce check.
        const client = command_client();
        learn(client, NONCE_A);
        for (const detail_code of [DETAIL_CODE.HELLO_REQUIRED, DETAIL_CODE.NOT_IMPLEMENTED_IN_THIS_BUILD]) {
            const mutation = begin(client, STOP_STREAMING);
            const refused = refused_with(mutation.request_id, STATUS_CODE.WRONG_STATE);
            send(client, mutation.request_id, {
                ...refused,
                status: { ...refused.status, detail_code },
                result: refused.result === null ? null : { ...refused.result, detail_code }
            });
            expect(Array.from(client.boot_nonce ?? []), String(detail_code)).toStrictEqual(Array.from(NONCE_A));
        }
    });

    it("keeps the nonce when the refused command carried another one", () => {
        const client = command_client();
        learn(client, NONCE_A);
        const stale = begin(client, {
            project_revision: 2,
            command: { kind: "get_status", args: {} },
            boot_nonce: NONCE_B
        });
        send(client, stale.request_id, refused_with(stale.request_id, STATUS_CODE.WRONG_STATE));
        expect(Array.from(client.boot_nonce ?? [])).toStrictEqual(Array.from(NONCE_A));
    });

    it("keeps the nonce on refusals that are not WRONG_STATE", () => {
        const client = command_client();
        learn(client, NONCE_A);
        for (const status of [STATUS_CODE.REQUEST_ID_CONFLICT, STATUS_CODE.INTERNAL_ERROR,
            STATUS_CODE.PERMISSION_DENIED]) {
            const mutation = begin(client, STOP_STREAMING);
            send(client, mutation.request_id, refused_with(mutation.request_id, status));
            expect(Array.from(client.boot_nonce ?? []), String(status)).toStrictEqual(Array.from(NONCE_A));
        }
    });

    it("retries with the same id and identical bytes, before and after a reconnect", () => {
        // docs/17 and D-082: a retry inside one Hub boot, across a cable bump included, is the
        // same request id and the same payload, so the Hub's boot cache can answer it.
        const client = command_client();
        learn(client, NONCE_A);
        const mutation = begin(client, STOP_STREAMING);
        expect(Array.from(client.retry_request(mutation.request_id) ?? [])).toStrictEqual(
            Array.from(mutation.record));

        client.connection_reset();
        expect(client.interrupted_count).toBe(1);
        negotiate(client);
        const retry = client.retry_request(mutation.request_id);
        expect(Array.from(retry ?? [])).toStrictEqual(Array.from(mutation.record));

        const arrival = send(client, mutation.request_id, answered(mutation.request_id));
        expect(arrival.command?.result?.request_id).toBe(mutation.request_id);
        expect(Array.from(client.boot_nonce ?? [])).toStrictEqual(Array.from(NONCE_A));
    });

    it("delivers an answer that does not decode without throwing or touching the nonce", () => {
        const client = command_client();
        learn(client, NONCE_A);
        const mutation = begin(client, STOP_STREAMING);
        // Field 1 as a varint: a ResponseStatus never arrives that way (D-053).
        const arrivals = client.consume(device_record(
            MESSAGE_TYPE.EXECUTE_COMMAND, mutation.request_id, Uint8Array.from([0x08, 0x03])));
        expect(arrivals[0]?.kind).toBe("response");
        expect((arrivals[0] as ResponseArrival).command).toBeNull();
        expect(Array.from(client.boot_nonce ?? [])).toStrictEqual(Array.from(NONCE_A));
    });
});
