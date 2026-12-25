// G2 items 4 to 6, the protocol client's half: `schema/testvectors/usb_exchanges_v1.json`.
//
// Every request step of every scenario the Console runs goes through `UsbClient` with the
// corpus's request ID forced, as `commands.test.ts` forces them: the record it builds must be
// the corpus's byte for byte, and the played answer, re-headed with that ID, must come back as
// the response to it and decode into the step's expected status, detail code and fields. A retry
// step withholds the earlier answer and asks the client for the request again, which must be the
// same bytes under the same ID; the scenario then runs a second time with the alternate answer.
// Every answer whose status is a placeholder is decoded again under every other non-OK status,
// and under OK where the outcome is not fixed.
//
// What the client cannot build is decoded only, with a count: a request under another header
// version (the client speaks 1.0), a step another party sends (`setup`), and a step the Console
// must not send. What the provisioning session does with the answers, and what it sends on its
// own, is `../provisioning/usb_exchanges_session.test.ts`.

import { describe, expect, it } from "vitest";

import {
    answer_rules,
    CONSOLE_SCENARIOS,
    event_record,
    non_ok_statuses,
    request_record,
    request_steps,
    response_record,
    rule_mismatches,
    SCENARIOS,
    with_status
} from "./exchange_corpus";
import type { ExchangeScenario, PlayedResponse, RequestStep } from "./exchange_corpus";
import {
    decode_abort_provision_response,
    decode_begin_provision_response,
    decode_commit_provision_response,
    decode_get_provision_status_response,
    decode_get_status_response,
    decode_hello_response,
    decode_response_preamble,
    decode_subscribe_telemetry_response,
    decode_unsubscribe_telemetry_response,
    decode_write_provision_chunk_response
} from "./messages";
import type { ResponseStatus } from "./messages";
import { UsbClient } from "./usb_client";
import { hex_from_bytes } from "./vector_corpus";
import { MESSAGE_TYPE, PROTOCOL_MAJOR, PROTOCOL_MINOR, STATUS_CODE } from "./usb_constants";

interface DecodedAnswer {
    decoded: unknown;
    status: ResponseStatus;
}

const with_preamble = <T extends { status: ResponseStatus }>(decoded: T | null): DecodedAnswer | null =>
    decoded === null ? null : { decoded, status: decoded.status };

const DECODERS = new Map<string, (payload: Uint8Array) => DecodedAnswer | null>([
    ["obduck.usb.HelloResponse", (payload) => with_preamble(decode_hello_response(payload))],
    ["obduck.usb.GetStatusResponse", (payload) => with_preamble(decode_get_status_response(payload))],
    ["obduck.usb.BeginProvisionResponse", (payload) => with_preamble(decode_begin_provision_response(payload))],
    ["obduck.usb.WriteProvisionChunkResponse", (payload) => with_preamble(decode_write_provision_chunk_response(payload))],
    ["obduck.usb.GetProvisionStatusResponse", (payload) => with_preamble(decode_get_provision_status_response(payload))],
    ["obduck.usb.CommitProvisionResponse", (payload) => with_preamble(decode_commit_provision_response(payload))],
    ["obduck.usb.AbortProvisionResponse", (payload) => with_preamble(decode_abort_provision_response(payload))],
    ["obduck.usb.SubscribeTelemetryResponse", (payload) => with_preamble(decode_subscribe_telemetry_response(payload))],
    ["obduck.usb.UnsubscribeTelemetryResponse", (payload) => with_preamble(decode_unsubscribe_telemetry_response(payload))],
    ["obduck.usb.ResponsePreamble", (payload) => {
        const status = decode_response_preamble(payload);
        return status === null ? null : { decoded: { status }, status };
    }]
]);

const decode_answer = (response: PlayedResponse, payload: Uint8Array): DecodedAnswer | null => {
    const decoder = DECODERS.get(response.message);
    if (decoder === undefined) {
        throw new Error(`no decoder for ${response.message}`);
    }
    return decoder(payload);
};

const label_of = (step: RequestStep): string => `${step.scenario}/${step.name}`;

/** The answer decodes and meets one of the step's rules. */
const check_answer = (
    scenario: ExchangeScenario,
    step: RequestStep,
    response: PlayedResponse,
    payload: Uint8Array
): DecodedAnswer => {
    const answer = decode_answer(response, payload);
    expect(answer, `${label_of(step)}: the answer does not decode`).not.toBeNull();
    if (answer === null) {
        throw new Error("unreachable");
    }
    const rules = answer_rules(scenario, step);
    const results = rules.map((rule) =>
        rule_mismatches(rule, payload, answer.decoded, answer.status.status, answer.status.detail_code)
    );
    expect(
        results.some((mismatches) => mismatches.length === 0),
        `${label_of(step)}: ${JSON.stringify(results)}`
    ).toBe(true);
    return answer;
};

/**
 * The corpus's `placeholders` rule, at the decoder: a placeholder status is replaced by every
 * other non-OK status, and by OK where the outcome is not fixed, and the answer must still
 * decode into the same refusal (or answer) with the same detail and fields.
 */
const status_variants = (scenario: ExchangeScenario, step: RequestStep, response: PlayedResponse): number[] => {
    if (!response.placeholder.includes("status")) {
        return [];
    }
    const played = decode_answer(response, response.payload)?.status.status;
    const not_fixed = answer_rules(scenario, step).some((rule) => rule.expectation?.outcome === "not_fixed");
    const variants = non_ok_statuses().filter((code) => code !== played);
    return not_fixed && played !== STATUS_CODE.OK ? [STATUS_CODE.OK, ...variants] : variants;
};

const check_variants = (scenario: ExchangeScenario, step: RequestStep, response: PlayedResponse): number => {
    let checked = 0;
    for (const status of status_variants(scenario, step, response)) {
        const payload = with_status(response.payload, status);
        const answer = check_answer(scenario, step, response, payload);
        expect(answer.status.status, `${label_of(step)} under status ${String(status)}`).toBe(status);
        checked += 1;
    }
    return checked;
};

interface ReplayTrace {
    built: string[];
    decoded_only: string[];
    retried: string[];
    events: string[];
    variants: number;
}

/** A client whose request ids are the corpus's where one is forced, fresh draws otherwise. */
const forcing_client = (): { client: UsbClient; force: (request_id: number) => void } => {
    let forced: number | null = null;
    let fresh = 0x5e570000;
    const client = new UsbClient({
        random_request_id: () => {
            if (forced !== null) {
                const request_id = forced;
                forced = null;
                return request_id;
            }
            fresh += 1;
            return fresh;
        },
        now_ms: () => 0,
        request_timeout_ms: 60_000
    });
    return {
        client,
        force: (request_id) => {
            forced = request_id;
        }
    };
};

const covers_console = (status: ResponseStatus, supported: { min_major: number; max_major: number } | null): boolean =>
    status.status === STATUS_CODE.OK && supported !== null &&
    supported.min_major <= PROTOCOL_MAJOR && PROTOCOL_MAJOR <= supported.max_major;

/** After a Hello answer: negotiation finished exactly when the answer was OK and covers major 1,
 * and until it has, the client refuses every state-changing request. */
const check_negotiation = (client: UsbClient, step: RequestStep, answer: DecodedAnswer | null): void => {
    const hello = answer === null ? null : decode_hello_response(step.response?.payload ?? new Uint8Array(0));
    const negotiated = answer !== null && hello !== null && covers_console(answer.status, hello.supported);
    expect(client.hello_completed, label_of(step)).toBe(negotiated);
    const probe = client.begin_request(MESSAGE_TYPE.UNSUBSCRIBE_TELEMETRY, new Uint8Array(0));
    expect(probe.ok, `${label_of(step)}: a state-changing request after this Hello`).toBe(negotiated);
    if (probe.ok) {
        client.abandon_request(probe.request_id);
    }
};

const replay = (scenario: ExchangeScenario, alternate: boolean): ReplayTrace => {
    const trace: ReplayTrace = { built: [], decoded_only: [], retried: [], events: [], variants: 0 };
    const { client, force } = forcing_client();
    const retried = new Set(request_steps(scenario).flatMap((step) => (step.retry_of === null ? [] : [step.retry_of])));
    const withheld = new Map<string, { request_id: number; record: Uint8Array }>();

    const play = (step: RequestStep, request_id: number, response: PlayedResponse): DecodedAnswer | null => {
        const arrivals = client.consume(response_record(step, request_id, response.payload, response.header));
        expect(arrivals, label_of(step)).toHaveLength(1);
        const arrival = arrivals[0];
        if (response.header !== null && response.header.major !== PROTOCOL_MAJOR) {
            // An answer under a major this Console does not speak is reported, not decoded.
            expect(arrival, label_of(step)).toStrictEqual({
                kind: "version_mismatch",
                device_major: response.header.major,
                device_minor: response.header.minor
            });
            check_answer(scenario, step, response, response.payload);
            // The request is still unanswered: what ends it is the Console's own timeout.
            expect(client.pending_count, label_of(step)).toBe(1);
            client.abandon_request(request_id);
            return null;
        }
        expect(arrival?.kind, label_of(step)).toBe("response");
        if (arrival?.kind !== "response") {
            return null;
        }
        expect(arrival.request_id, label_of(step)).toBe(request_id);
        expect(arrival.message_type, label_of(step)).toBe(step.message_type);
        const answer = check_answer(scenario, step, response, arrival.payload);
        // The client's own reading of the preamble agrees: a refusal is never an OK.
        expect(arrival.status, label_of(step)).toStrictEqual(answer.status);
        return answer;
    };

    for (const step of scenario.steps) {
        if (step.op === "event") {
            const arrivals = client.consume(event_record(step.payload));
            expect(arrivals, `${step.scenario}/${step.name}`).toHaveLength(1);
            const arrival = arrivals[0];
            expect(arrival?.kind).toBe("event");
            if (arrival?.kind === "event") {
                expect(arrival.telemetry === null, `${step.scenario}/${step.name}: decode ${step.decode}`)
                    .toBe(step.decode === "fails");
            }
            trace.events.push(step.name);
            continue;
        }
        if (step.op !== "request") {
            // reconnect, reboot, reconnect_after_commit: to the Console, a new connection.
            client.connection_reset();
            expect(client.hello_completed).toBe(false);
            continue;
        }

        const label = label_of(step);
        const response = step.response;
        const buildable = step.role !== "setup" && step.role !== "must_not_send" &&
            step.header.major === PROTOCOL_MAJOR && step.header.minor === PROTOCOL_MINOR;
        if (!buildable) {
            // Not something this client sends. Its answer is still decoded.
            if (response !== null) {
                check_answer(scenario, step, response, response.payload);
                trace.variants += check_variants(scenario, step, response);
            }
            trace.decoded_only.push(step.name);
            continue;
        }
        expect(response, `${label}: a 1.0 request with no answer`).not.toBeNull();
        if (response === null) {
            continue;
        }

        if (step.role === "retry") {
            const original = step.retry_of === null ? undefined : withheld.get(step.retry_of);
            expect(original, `${label}: nothing was withheld`).toBeDefined();
            if (original === undefined) {
                continue;
            }
            expect(step.request_id, label).toBe(original.request_id);
            const again = client.retry_request(original.request_id);
            expect(again === null ? null : hex_from_bytes(again), `${label}: the retry`).toBe(hex_from_bytes(original.record));
            expect(again === null ? null : hex_from_bytes(again), `${label}: the corpus's retry`).toBe(hex_from_bytes(request_record(step)));
            const played = alternate && step.alternate_response !== null ? step.alternate_response : response;
            play(step, original.request_id, played);
            trace.retried.push(step.name);
            continue;
        }

        force(step.request_id);
        const outbound = client.begin_request(step.message_type, step.payload);
        expect(outbound.ok, `${label}: ${outbound.ok ? "" : outbound.reason}`).toBe(true);
        if (!outbound.ok) {
            continue;
        }
        expect(outbound.request_id, label).toBe(step.request_id);
        expect(hex_from_bytes(outbound.record), `${label}: the request record`).toBe(hex_from_bytes(request_record(step)));
        trace.built.push(step.name);

        if (retried.has(step.name)) {
            // The runner withholds this answer; the retry step plays it. It is decoded here.
            withheld.set(step.name, { request_id: outbound.request_id, record: outbound.record });
            check_answer(scenario, step, response, response.payload);
            continue;
        }
        const answer = play(step, outbound.request_id, response);
        trace.variants += check_variants(scenario, step, response);
        if (step.message_type === MESSAGE_TYPE.HELLO) {
            check_negotiation(client, step, answer);
        }
    }
    expect(client.pending_count, `${scenario.name}: a request was left unanswered`).toBe(0);
    return trace;
};

const has_alternate = (scenario: ExchangeScenario): boolean =>
    request_steps(scenario).some((step) => step.alternate_response !== null);

describe("usb_exchanges_v1.json through UsbClient", () => {
    it("names only the roles and ops this runner knows", () => {
        // `exchange_corpus.ts` throws on an unknown role, op or unfixed field when it loads.
        expect(SCENARIOS.length).toBe(31);
        expect(CONSOLE_SCENARIOS.length).toBe(29);
    });

    for (const scenario of CONSOLE_SCENARIOS) {
        const variants = has_alternate(scenario) ? [false, true] : [false];
        for (const alternate of variants) {
            it(`${scenario.name}${alternate ? ", alternate answer at the retry" : ""}`, () => {
                const trace = replay(scenario, alternate);
                expect(trace.built.length + trace.decoded_only.length + trace.retried.length).toBe(request_steps(scenario).length);
            });
        }
    }

    it("builds every step it can, and decodes the rest with a reason", () => {
        const totals = { built: 0, decoded_only: [] as string[], retried: 0, events: 0, variants: 0 };
        for (const scenario of CONSOLE_SCENARIOS) {
            const trace = replay(scenario, false);
            totals.built += trace.built.length;
            totals.decoded_only.push(...trace.decoded_only.map((name) => `${scenario.name}/${name}`));
            totals.retried += trace.retried.length;
            totals.events += trace.events.length;
            totals.variants += trace.variants;
        }
        // A request under another header version, another party's setup, or a request the
        // Console must not send. Anything new here is a corpus change to look at.
        expect(totals.decoded_only.sort()).toStrictEqual([
            "console_does_not_begin_a_rollback/begin",
            "console_does_not_begin_into_another_project/begin",
            "console_finds_another_transaction_pending/other_begin",
            "console_finds_another_transaction_pending/other_chunk_0",
            "console_finds_another_transaction_pending/other_hello",
            "console_meets_an_unknown_provisioning_state/begin",
            "console_respects_the_advertised_bundle_limit/begin",
            "hello_under_an_unsupported_major/begin_provision_major_2",
            "hello_under_an_unsupported_major/get_status_major_2",
            "hello_under_an_unsupported_major/hello_major_2",
            "hello_with_a_newer_console_minor/get_status_minor_1",
            "hello_with_a_newer_console_minor/hello_minor_1",
            "hello_with_a_newer_console_minor/unregistered_type_minor_1",
            "refusals_before_any_byte/begin_rollback",
            "refusals_before_any_byte/begin_wrong_target"
        ]);
        // Every other request step is built here: 125 of 138 when written. A floor, not an
        // exact count, so a corpus regenerated with a step more or less still runs whole.
        const requests = CONSOLE_SCENARIOS.reduce((sum, scenario) => sum + request_steps(scenario).length, 0);
        expect(totals.built).toBe(requests - totals.retried - totals.decoded_only.length);
        expect(totals.built).toBeGreaterThanOrEqual(100);
        expect(totals.retried).toBe(2);
        expect(totals.events).toBe(7);
        // D-090 fixed every played refusal's status. The one placeholder left is the answer to a
        // request the Console must not send, played under every other status, the unknown
        // ones included (D-091).
        expect(totals.variants).toBeGreaterThanOrEqual(12);
    });

    it("keeps the negotiation gate shut after an UNSUPPORTED_MAJOR Hello answer", () => {
        // hello_under_an_unsupported_major/hello_major_2's must: no state-changing request on
        // that connection. The client sends only major 1, so the step's played answer is given
        // to the client's own Hello: an error reply carries identity fields, and recording them
        // is not negotiating.
        const scenario = CONSOLE_SCENARIOS.find((entry) => entry.name === "hello_under_an_unsupported_major");
        const step = scenario === undefined ? undefined : request_steps(scenario).find((entry) => entry.name === "hello_major_2");
        if (scenario === undefined || step === undefined || step.response === null) {
            throw new Error("hello_major_2 is missing");
        }
        const { client, force } = forcing_client();
        force(step.request_id);
        const hello = client.begin_request(MESSAGE_TYPE.HELLO, request_steps(scenario).find((entry) => entry.name === "hello_major_1")?.payload ?? new Uint8Array(0));
        expect(hello.ok).toBe(true);
        const arrivals = client.consume(response_record(step, step.request_id, step.response.payload, null));
        expect(arrivals[0]?.kind).toBe("response");
        expect(client.hello_completed).toBe(false);
        expect(client.begin_request(MESSAGE_TYPE.BEGIN_PROVISION, new Uint8Array(0)).ok).toBe(false);
        expect(client.begin_request(MESSAGE_TYPE.SUBSCRIBE_TELEMETRY, new Uint8Array(0)).ok).toBe(false);
    });
});
