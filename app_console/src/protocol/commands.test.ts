// Wire-format class 9, the Console's half: `schema/testvectors/command_authority_v1.json`.
//
// The file's `how_to_run.console` is the contract. For every `local_usb` step: where
// `console_builds` is true, the command encoder produces exactly `payload_hex` from `command`,
// under a header request ID equal to `command.request_id`; where it is false and `command` is
// not null, the encoder refuses to build it; and every `response_hex` decodes into the step's
// status, detail code, result and report. The radio steps exercise `ctl_dispatch`, which is
// firmware, and are left to it with a count rather than silently.
//
// The expected bytes come from `protoc --encode`, so this checks the Console against the
// protobuf compiler and the documents, not against the Hub. The scenarios then drive the
// client's boot-nonce tracking with the decoded answers, in the order the corpus gives them.

import { describe, expect, it } from "vitest";

import {
    as_array,
    as_object,
    as_string,
    boolean_field,
    field_of,
    has_field,
    hex_field,
    hex_from_bytes,
    load_vector,
    number_field,
    string_field
} from "./vector_corpus";
import type { JsonValue } from "./vector_corpus";
import {
    BootNonceTracker,
    build_command_request,
    COMMAND_KINDS,
    COMMAND_REFUSAL,
    CommandDecodeError,
    decode_execute_command_response,
    encode_execute_command_response,
    is_wildcard_nonce,
    wildcard_boot_nonce
} from "./commands";
import type {
    Command,
    CommandContext,
    CommandRefusalValue,
    CommandRequest,
    ExecuteCommandResponse
} from "./commands";
import { expected_dispatch_refusal, PEER_ROLE, TRANSPORT_ORIGIN } from "./authority";
import { encode_record, make_header, RecordReader } from "./framing";
import type { UsbHeader } from "./framing";
import {
    empty_response_status,
    encode_get_status_request,
    encode_get_status_response,
    encode_hello_response
} from "./messages";
import type { StatusReport } from "./messages";
import { UsbClient } from "./usb_client";
import type { CommandDraft } from "./usb_client";
import { inspect } from "./wire_guard";
import {
    DEVICE_ROLE,
    FLAG_REQUEST,
    FLAG_RESPONSE,
    MAX_PAYLOAD_SIZE,
    MESSAGE_TYPE,
    PROVISIONING_STATE,
    STATUS_CODE
} from "./usb_constants";

// --- the corpus ---------------------------------------------------------------

const file = load_vector("command_authority_v1.json");
const fixture = field_of(file, "fixture");
const CONSOLE_SENDER = hex_field(fixture, "console_sender_id");
const BOOT_NONCES = as_object(field_of(fixture, "boot_nonces"));
const scenarios = as_array(field_of(file, "scenarios"));

interface CorpusRequest {
    scenario: string;
    name: string;
    step: JsonValue;
}

const requests: CorpusRequest[] = scenarios.flatMap((scenario) =>
    as_array(field_of(scenario, "steps"))
        .filter((step) => string_field(step, "op") === "request")
        .map((step) => ({
            scenario: string_field(scenario, "name"),
            name: string_field(step, "name"),
            step
        }))
);

const local_steps = requests.filter((entry) => string_field(entry.step, "origin") === "local_usb");
const radio_steps = requests.filter((entry) => string_field(entry.step, "origin") === "radio");

const label_of = (entry: CorpusRequest): string => `${entry.scenario}/${entry.name}`;

const to_command = (value: JsonValue): Command | null => {
    const kind = field_of(value, "kind");
    if (kind === null) {
        return null;
    }
    const args = field_of(value, "args");
    const name = as_string(kind);
    switch (name) {
        case "get_status":
            return { kind: "get_status", args: {} };
        case "set_streaming":
            return { kind: "set_streaming", args: { enabled: boolean_field(args, "enabled") } };
        case "select_telemetry_plan":
            return { kind: "select_telemetry_plan", args: { plan_id: number_field(args, "plan_id") } };
        case "start_log":
            return {
                kind: "start_log",
                args: { plan_id: number_field(args, "plan_id"), label: string_field(args, "label") }
            };
        case "stop_log":
            return { kind: "stop_log", args: {} };
        case "add_log_marker":
            return { kind: "add_log_marker", args: { kind: number_field(args, "kind") } };
        case "get_log_status":
            return { kind: "get_log_status", args: {} };
        default:
            throw new Error(`the corpus names a command this runner does not know: ${name}`);
    }
};

const to_request = (value: JsonValue): CommandRequest => ({
    sender_id: hex_field(value, "sender_id"),
    request_id: number_field(value, "request_id"),
    project_revision: number_field(value, "project_revision"),
    boot_nonce: hex_field(value, "boot_nonce"),
    command: to_command(value)
});

const context_of = (step: JsonValue): CommandContext => ({
    header_request_id: number_field(step, "header_request_id"),
    console_sender_id: CONSOLE_SENDER
});

/**
 * Why the Console must refuse a step the corpus says it does not build. Each such step has
 * exactly one fault, so the answer does not depend on the order the builder checks in; a
 * builder that refuses for some other reason has refused by accident.
 */
const expected_refusal = (step: JsonValue): CommandRefusalValue => {
    const command = field_of(step, "command");
    const sender = string_field(command, "sender_id");
    const nonce = string_field(command, "boot_nonce");
    if (number_field(command, "request_id") !== number_field(step, "header_request_id")) {
        return COMMAND_REFUSAL.REQUEST_ID_NOT_THE_HEADERS;
    }
    if (field_of(command, "kind") === null) {
        return COMMAND_REFUSAL.NO_COMMAND;
    }
    if (sender.length !== 32) {
        return COMMAND_REFUSAL.SENDER_ID_LENGTH;
    }
    if (nonce.length !== 32) {
        return COMMAND_REFUSAL.BOOT_NONCE_LENGTH;
    }
    if (sender !== hex_from_bytes(CONSOLE_SENDER)) {
        return COMMAND_REFUSAL.SENDER_NOT_THIS_CONSOLE;
    }
    if (/^0+$/.test(nonce) && string_field(command, "kind") !== "get_status") {
        return COMMAND_REFUSAL.WILDCARD_NONCE;
    }
    throw new Error("the corpus says the Console does not build this step and it has no fault");
};

const hex_or_null = (bytes: Uint8Array | null): string | null =>
    bytes === null ? null : hex_from_bytes(bytes);

// --- a stub device -------------------------------------------------------------

const device_record = (message_type: number, request_id: number, payload: Uint8Array): Uint8Array => {
    const record = encode_record(
        make_header({ message_type, flags: FLAG_RESPONSE, request_id, payload_length: payload.length }),
        payload
    );
    if (record === null) {
        throw new Error("the stub device produced an unencodable record");
    }
    return record;
};

const parse_record = (record: Uint8Array): { header: UsbHeader; payload: Uint8Array } => {
    const outcomes = new RecordReader().push_chunk(record);
    const outcome = outcomes[0];
    if (outcomes.length !== 1 || outcome === undefined || outcome.status !== "record") {
        throw new Error("the client produced a record that does not parse");
    }
    const header = outcome.validation.header;
    if (header === null) {
        throw new Error("the client produced a record without a header");
    }
    return { header, payload: Uint8Array.from(outcome.validation.payload) };
};

const negotiate = (client: UsbClient): void => {
    const request = client.begin_request(MESSAGE_TYPE.HELLO, new Uint8Array(0));
    if (!request.ok) {
        throw new Error(`Hello was refused: ${request.reason}`);
    }
    const payload = encode_hello_response({
        status: empty_response_status(),
        device_kind: DEVICE_ROLE.HUB,
        hardware_revision: "rev-b",
        firmware_version: "0.1.0+test",
        supported: { min_major: 1, max_major: 1, max_minor: 0 },
        provisioning_state: PROVISIONING_STATE.PROVISIONED,
        factory_wifi_mac: Uint8Array.from([0x7c, 0xdf, 0xa1, 1, 2, 3]),
        device_id: new Uint8Array(16).fill(0x10),
        project_id: new Uint8Array(16).fill(0x20),
        project_revision: 2,
        limits: {
            max_record_payload: MAX_PAYLOAD_SIZE,
            max_provision_chunk: 1024,
            max_bundle_bytes: 4096,
            max_pipelined_requests: 1,
            max_telemetry_signals: 16
        },
        pending_transaction_id: new Uint8Array(0)
    });
    client.consume(device_record(MESSAGE_TYPE.HELLO, request.request_id, payload));
    if (!client.hello_completed) {
        throw new Error("the stub Hello did not negotiate");
    }
};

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
    dictionary_sha256: new Uint8Array(32).fill(0x30),
    last_error: 0,
    fw_version: "",
    uptime_us: 0
});

/** The product GetStatus a Console uses to learn the nonce. */
const teach = (client: UsbClient, boot_nonce: Uint8Array): void => {
    const request = client.begin_request(MESSAGE_TYPE.GET_STATUS, encode_get_status_request());
    if (!request.ok) {
        throw new Error(`GetStatus was refused: ${request.reason}`);
    }
    client.consume(device_record(MESSAGE_TYPE.GET_STATUS, request.request_id, encode_get_status_response({
        status: empty_response_status(),
        report: report_with(boot_nonce),
        telemetry_subscription_active: false,
        log_read_session_active: false,
        provisioning_state: PROVISIONING_STATE.PROVISIONED,
        pending_transaction_id: new Uint8Array(0)
    })));
};

// --- class 9: what the Console builds ------------------------------------------

describe("class 9: the command encoder", () => {
    const buildable = local_steps.filter((entry) => field_of(entry.step, "command") !== null);
    const hand_made = local_steps.filter((entry) => field_of(entry.step, "command") === null);

    it.each(buildable.map((entry) => [label_of(entry), entry.step] as const))(
        "%s is built or refused as the corpus says",
        (_label, step) => {
            const built = build_command_request(to_request(field_of(step, "command")), context_of(step));
            if (boolean_field(step, "console_builds")) {
                if (!built.ok) {
                    throw new Error(`refused: ${built.reason}`);
                }
                expect(hex_from_bytes(built.payload)).toBe(string_field(step, "payload_hex"));
            } else {
                expect(built.ok).toBe(false);
                expect(built.ok ? null : built.refusal).toBe(expected_refusal(step));
            }
        }
    );

    it(`has nothing to build for the ${String(hand_made.length)} steps whose bytes are hand-made`, () => {
        // A null command means the payload is not a CommandRequest at all (truncated, over
        // bound, a wrong wire type): there is nothing for an encoder to refuse.
        expect(hand_made.length).toBeGreaterThan(0);
        for (const entry of hand_made) {
            expect(boolean_field(entry.step, "console_builds"), label_of(entry)).toBe(false);
            expect(has_field(entry.step, "payload_note"), label_of(entry)).toBe(true);
        }
    });

    it("builds at least one of every command, and refuses some", () => {
        const built = buildable.filter((entry) => boolean_field(entry.step, "console_builds"));
        const kinds = new Set(built.map((entry) =>
            string_field(field_of(entry.step, "command"), "kind")));
        for (const kind of ["get_status", "set_streaming", "select_telemetry_plan"]) {
            expect(kinds.has(kind), kind).toBe(true);
        }
        expect(buildable.length - built.length).toBeGreaterThan(5);
    });
});

// --- class 9: what the Console reads -------------------------------------------

/**
 * Every answer a step's expectation allows: its `one_of` (the record replayed, or the command
 * run again), or the expectation itself.
 */
const answers_of = (step: JsonValue): JsonValue[] => {
    const expectation = field_of(step, "expect");
    return has_field(expectation, "one_of") ? as_array(field_of(expectation, "one_of")) : [expectation];
};

const local_answers = local_steps.flatMap((entry) =>
    answers_of(entry.step).map((answer, index, all) =>
        [all.length > 1 ? `${label_of(entry)} (${string_field(answer, "answered")})` : label_of(entry), answer] as const));

describe("class 9: the response decoder", () => {
    it.each(local_answers)(
        "%s decodes into the corpus's answer",
        (_label, expectation) => {
            const bytes = hex_field(expectation, "response_hex");
            const decoded = decode_execute_command_response(bytes);

            expect(decoded.status.status).toBe(number_field(expectation, "status"));
            expect(decoded.status.detail_code).toBe(number_field(expectation, "detail_code"));

            const result = field_of(expectation, "result");
            if (result === null) {
                expect(decoded.result).toBeNull();
            } else {
                expect(decoded.result === null ? null : {
                    request_id: decoded.result.request_id,
                    status: decoded.result.status,
                    detail_code: decoded.result.detail_code,
                    state_revision: decoded.result.state_revision
                }).toStrictEqual({
                    request_id: number_field(result, "request_id"),
                    status: number_field(result, "status"),
                    detail_code: number_field(result, "detail_code"),
                    state_revision: number_field(result, "state_revision")
                });
            }

            const report = field_of(expectation, "report");
            if (report === null) {
                expect(decoded.report).toBeNull();
            } else {
                expect(decoded.report).not.toBeNull();
                const actual = decoded.report as StatusReport;
                // Only the fields the corpus fixes; a real report carries others as well.
                for (const key of Object.keys(as_object(report))) {
                    switch (key) {
                        case "boot_nonce":
                            expect(hex_from_bytes(actual.boot_nonce)).toBe(string_field(report, key));
                            break;
                        case "project_revision":
                            expect(actual.project_revision).toBe(number_field(report, key));
                            break;
                        case "state_revision":
                            expect(actual.state_revision).toBe(number_field(report, key));
                            break;
                        case "streaming":
                            expect(actual.streaming).toBe(boolean_field(report, key));
                            break;
                        case "logging":
                            expect(actual.logging).toBe(boolean_field(report, key));
                            break;
                        default:
                            throw new Error(`the corpus fixes a report field this runner ignores: ${key}`);
                    }
                }
            }

            // And back: protoc's bytes, exactly. A decoder that drops a field cannot pass this
            // and the field checks above at the same time.
            expect(hex_from_bytes(encode_execute_command_response(decoded))).toBe(
                string_field(expectation, "response_hex")
            );
        }
    );

    it("agrees with authority.ts about the refusals made before the payload is read", () => {
        const gauge_steps = local_steps.filter((entry) => string_field(entry.step, "peer") === "gauge");
        expect(gauge_steps.length).toBeGreaterThan(0);
        for (const entry of gauge_steps) {
            const expectation = field_of(entry.step, "expect");
            const refusal = expected_dispatch_refusal(
                MESSAGE_TYPE.EXECUTE_COMMAND,
                TRANSPORT_ORIGIN.LOCAL_USB,
                PEER_ROLE.GAUGE
            );
            expect(refusal.status, label_of(entry)).toBe(number_field(expectation, "status"));
            expect(refusal.detail_code, label_of(entry)).toBe(number_field(expectation, "detail_code"));
            expect(field_of(expectation, "result"), label_of(entry)).toBeNull();
        }
    });

    it(`leaves the ${String(radio_steps.length)} radio steps to the firmware's ctl_dispatch`, () => {
        // docs/17: in MVP ExecuteCommand exists only on the Hub's local USB dispatcher, and a
        // radio CommandResult is ctl_dispatch's answer, which only the firmware runs.
        expect(radio_steps.length).toBeGreaterThan(0);
        expect(local_steps.length + radio_steps.length).toBe(requests.length);
    });
});

// --- class 9: the boot nonce, scenario by scenario -----------------------------

interface ScenarioTrace {
    /** The nonce the client knew after each step it sent, by step name. */
    after: Map<string, string | null>;
    /** How often the runner supplied the GetStatus a scenario leaves implicit. */
    supplied: number;
    learned: number;
    forgotten: number;
    refused_before_hello: number;
}

/**
 * Whether an answer may mean the nonce the Console sent belongs to a boot that has ended, read
 * from the corpus's `decided_at` rather than from the bytes a tracker sees. docs/17's check
 * order weighs the nonce at step 3 and the project revision at step 5, and D-083 answers both
 * with the same WRONG_STATE, so either may be a stale nonce. Every other answer was decided
 * where the nonce plays no part: a WRONG_STATE at step 1 (HELLO_REQUIRED) before the payload was
 * read, an INTERNAL_ERROR at step 3 because the Hub has no nonce to compare. A nonce the Console
 * sent without holding it tells it nothing about the one it holds.
 */
const says_the_nonce_may_be_stale = (
    expectation: JsonValue,
    held: Uint8Array | null,
    sent: Uint8Array
): boolean =>
    number_field(expectation, "status") === STATUS_CODE.WRONG_STATE &&
    [3, 5].includes(number_field(expectation, "decided_at")) &&
    held !== null &&
    hex_from_bytes(held) === hex_from_bytes(sent);

/**
 * Drives one UsbClient through a scenario's local_usb steps the Console builds.
 *
 * A Console builds a command other than GetStatus only with a nonce it has learned, so a
 * command built with the client's own choice of nonce must come out as the corpus's bytes.
 * Where the client knows no nonce at such a step, the scenario has left out the GetStatus that
 * taught it, and the runner supplies one: a product GetStatus answered with that nonce. A
 * GetStatus step is built with the step's nonce, since the corpus varies it on purpose.
 */
const run_scenario = (scenario: JsonValue): ScenarioTrace => {
    let draw = 0x51000000;
    let forced: number | null = null;
    const client = new UsbClient({
        sender_id: CONSOLE_SENDER,
        random_request_id: () => {
            if (forced !== null) {
                const id = forced;
                forced = null;
                return id;
            }
            draw += 1;
            return draw;
        }
    });
    const trace: ScenarioTrace = {
        after: new Map(),
        supplied: 0,
        learned: 0,
        forgotten: 0,
        refused_before_hello: 0
    };
    const scenario_name = string_field(scenario, "name");

    for (const step of as_array(field_of(scenario, "steps"))) {
        const op = string_field(step, "op");
        if (op === "boot" || op === "reconnect") {
            // A boot ends any USB connection; so does a reconnect. Neither tells the Console
            // anything about the nonce.
            client.connection_reset();
            continue;
        }
        if (op === "hello") {
            negotiate(client);
            continue;
        }
        if (string_field(step, "origin") !== "local_usb" || !boolean_field(step, "console_builds")) {
            continue;
        }

        const name = string_field(step, "name");
        const label = `${scenario_name}/${name}`;
        const request = to_request(field_of(step, "command"));
        const command = request.command;
        if (command === null) {
            throw new Error(`${label}: the corpus says the Console builds a step with no command`);
        }
        // A mutation naming a nonce the client never learned is a Console holding another boot's
        // nonce from elsewhere, which the corpus sends to pin the Hub's order; it is built with
        // that nonce given explicitly, as a GetStatus step is.
        const foreign_nonce = command.kind !== "get_status" && client.boot_nonce !== null &&
            hex_from_bytes(client.boot_nonce) !== hex_from_bytes(request.boot_nonce);
        const draft: CommandDraft = command.kind === "get_status" || foreign_nonce
            ? { project_revision: request.project_revision, command, boot_nonce: request.boot_nonce }
            : { project_revision: request.project_revision, command };

        if (!client.hello_completed) {
            // The Hub would answer HELLO_REQUIRED; the Console does not send it at all.
            const refused = client.begin_execute_command(draft);
            expect(refused.ok, label).toBe(false);
            expect(refused.ok ? "" : refused.reason, label).toContain("Hello");
            trace.refused_before_hello += 1;
            trace.after.set(name, hex_or_null(client.boot_nonce));
            continue;
        }

        if (command.kind !== "get_status" && !foreign_nonce) {
            if (client.boot_nonce === null) {
                teach(client, request.boot_nonce);
                trace.supplied += 1;
            }
            expect(hex_or_null(client.boot_nonce), label).toBe(hex_from_bytes(request.boot_nonce));
        }

        const before = client.boot_nonce;
        forced = request.request_id;
        const outbound = client.begin_execute_command(draft);
        if (!outbound.ok) {
            throw new Error(`${label}: ${outbound.reason}`);
        }
        const sent = parse_record(outbound.record);
        expect(outbound.request_id, label).toBe(request.request_id);
        expect(sent.header.request_id, label).toBe(request.request_id);
        expect(sent.header.message_type, label).toBe(MESSAGE_TYPE.EXECUTE_COMMAND);
        expect(sent.header.flags, label).toBe(FLAG_REQUEST);
        expect(hex_from_bytes(sent.payload), label).toBe(string_field(step, "payload_hex"));

        // A one_of step allows a replay or a fresh execution. Neither is about the nonce (both
        // are OK without a report), so the execution is played.
        const answers = answers_of(step);
        const expectation = answers[answers.length - 1] ?? field_of(step, "expect");
        const status = number_field(expectation, "status");
        const arrivals = client.consume(device_record(
            MESSAGE_TYPE.EXECUTE_COMMAND,
            request.request_id,
            hex_field(expectation, "response_hex")
        ));
        expect(arrivals.length, label).toBe(1);
        const arrival = arrivals[0];
        expect(arrival?.kind, label).toBe("response");
        expect(arrival?.kind === "response" ? arrival.command?.status.status : null, label).toBe(status);

        const after = client.boot_nonce;
        const report = field_of(expectation, "report");
        if (status === STATUS_CODE.OK && report !== null) {
            expect(hex_or_null(after), label).toBe(string_field(report, "boot_nonce"));
            trace.learned += 1;
        } else if (says_the_nonce_may_be_stale(expectation, before, request.boot_nonce)) {
            expect(after, label).toBeNull();
            trace.forgotten += 1;
        } else {
            expect(hex_or_null(after), label).toBe(hex_or_null(before));
        }
        trace.after.set(name, hex_or_null(after));
    }
    return trace;
};

type BootName = "boot_1" | "boot_2";

/** What the scenarios imply about the nonce the Console holds, step by step. */
const IMPLIED: Record<string, { supplied: number; after: Record<string, BootName | null> }> = {
    // GetStatus is the bootstrap: the wildcard teaches the nonce, and a GetStatus refused for
    // naming another boot's nonce does not unteach the one the Console holds.
    get_status_is_the_zero_nonce_bootstrap: {
        supplied: 0,
        after: { zero_nonce: "boot_1", current_nonce: "boot_1", another_boots_nonce: "boot_1" }
    },
    // The captured command's refusal makes the Console forget, and the next GetStatus, sent
    // with the wildcard, teaches it the new boot's nonce without help.
    a_stale_nonce_is_refused_after_a_reboot: {
        supplied: 1,
        after: {
            stop_streaming: "boot_1",
            captured_command_replayed: null,
            status_after_reboot: "boot_2",
            same_request_id_new_nonce: "boot_2"
        }
    },
    // D-083 gives a stale revision and a stale nonce the same answer, WRONG_STATE with detail
    // NONE, so the Console cannot tell them apart and forgets on either.
    a_stale_project_revision_is_refused_and_not_recorded: {
        supplied: 3,
        after: { older_revision: null, newer_revision: null, same_request_id_active_revision: "boot_1" }
    },
    a_console_mutation_needs_the_current_nonce: {
        supplied: 1,
        after: { current_nonce_accepted: "boot_1", status_while_stopped: "boot_1" }
    },
    // INTERNAL_ERROR is not WRONG_STATE: it says nothing about the nonce the Console holds.
    a_hub_without_a_boot_identity_accepts_no_command: {
        supplied: 1,
        after: { get_status: null, mutation: "boot_1" }
    },
    refused_before_the_payload_is_read: {
        supplied: 0,
        after: { mutation_before_hello: null, get_status_before_hello: null }
    },
    // A reconnect is not a transition, and the new connection's HELLO_REQUIRED was decided before
    // the nonce was read: the Console keeps its nonce through both.
    a_retry_survives_a_reconnect: {
        supplied: 1,
        after: {
            stop_streaming: "boot_1",
            mutation_before_hello: "boot_1",
            start_streaming: "boot_1",
            retry_stop_streaming: "boot_1"
        }
    },
    // NOT_FOUND and REQUEST_ID_CONFLICT are refusals, but not WRONG_STATE: neither says the
    // nonce is stale.
    selecting_another_plan_is_recorded: {
        supplied: 1,
        after: {
            select_another_plan: "boot_1",
            same_request_id_the_active_plan: "boot_1",
            the_active_plan_under_a_fresh_id: "boot_1"
        }
    },
    // A refusal of a nonce the Console did not send from its own knowledge says nothing about
    // the one it holds, so it keeps it.
    the_nonce_is_checked_before_the_cache: {
        supplied: 1,
        after: {
            stop_streaming: "boot_1",
            same_request_id_another_boots_nonce: "boot_1",
            retry_stop_streaming: "boot_1"
        }
    }
};

const boot_hex = (name: BootName | null): string | null =>
    name === null ? null : as_string(BOOT_NONCES[name] ?? null);

describe("class 9: the client's boot nonce, scenario by scenario", () => {
    // A scenario whose every step is one the Console does not build has nothing to drive.
    const local_scenarios = scenarios.filter((scenario) =>
        as_array(field_of(scenario, "steps")).some((step) =>
            string_field(step, "op") === "request" && string_field(step, "origin") === "local_usb" &&
            boolean_field(step, "console_builds")));

    it.each(local_scenarios.map((scenario) => [string_field(scenario, "name"), scenario] as const))(
        "%s",
        (name, scenario) => {
            const trace = run_scenario(scenario);
            const implied = IMPLIED[name];
            if (implied === undefined) {
                return;
            }
            expect(trace.supplied).toBe(implied.supplied);
            for (const [step, boot] of Object.entries(implied.after)) {
                expect(trace.after.has(step), step).toBe(true);
                expect(trace.after.get(step), step).toBe(boot_hex(boot));
            }
        }
    );

    it("learns, forgets and refuses before Hello somewhere in the corpus", () => {
        // Guards the loop above against passing because nothing happened.
        const totals = local_scenarios.map(run_scenario).reduce((sum, trace) => ({
            learned: sum.learned + trace.learned,
            forgotten: sum.forgotten + trace.forgotten,
            refused_before_hello: sum.refused_before_hello + trace.refused_before_hello
        }), { learned: 0, forgotten: 0, refused_before_hello: 0 });
        expect(totals.learned).toBeGreaterThan(5);
        expect(totals.forgotten).toBeGreaterThan(2);
        expect(totals.refused_before_hello).toBe(3);
        expect(Object.keys(IMPLIED).every((name) =>
            local_scenarios.some((scenario) => string_field(scenario, "name") === name))).toBe(true);
    });
});

// --- class 9: every answer, through the tracker ---------------------------------

describe("class 9: what each answer tells the boot-nonce tracker", () => {
    // The client never sends a command before Hello, so the scenarios above cannot play it a
    // HELLO_REQUIRED. Here every local_usb answer the corpus gives to a command carrying a real
    // nonce is played to a tracker holding that nonce, and the tracker must forget exactly when
    // the corpus says the answer was decided where the nonce is weighed (docs/17 steps 3 and 5).
    const cases = local_steps.flatMap((entry) => {
        const command = field_of(entry.step, "command");
        if (command === null) {
            return [];
        }
        const nonce = hex_field(command, "boot_nonce");
        if (nonce.length !== 16 || is_wildcard_nonce(nonce)) {
            return [];
        }
        return answers_of(entry.step).map((answer) => [label_of(entry), nonce, answer] as const);
    });

    it.each(cases)("%s", (_label, nonce, answer) => {
        const tracker = new BootNonceTracker();
        tracker.on_status_report(empty_response_status(), report_with(nonce));
        expect(tracker.known).toStrictEqual(nonce);
        tracker.on_command_answer(nonce, {
            status: number_field(answer, "status"),
            detail_code: number_field(answer, "detail_code"),
            human_detail: ""
        });
        if (says_the_nonce_may_be_stale(answer, nonce, nonce)) {
            expect(tracker.known).toBeNull();
        } else {
            expect(tracker.known).toStrictEqual(nonce);
        }
    });

    it("plays a WRONG_STATE that is about the nonce and one that is not", () => {
        const wrong_state = cases.filter(([, , answer]) => number_field(answer, "status") === STATUS_CODE.WRONG_STATE);
        const decided = new Set(wrong_state.map(([, , answer]) => number_field(answer, "decided_at")));
        expect([...decided].sort()).toStrictEqual([1, 3, 5]);
    });
});

// --- the builder, rule by rule ---------------------------------------------------

const SENDER = Uint8Array.from(Array.from({ length: 16 }, (_value, index) => 0xa0 + index));
const NONCE = Uint8Array.from(Array.from({ length: 16 }, (_value, index) => 0x30 + index));
const REQUEST_ID = 0x0badf00d;

const base_request = (overrides: Partial<CommandRequest> = {}): CommandRequest => ({
    sender_id: SENDER,
    request_id: REQUEST_ID,
    project_revision: 2,
    boot_nonce: NONCE,
    command: { kind: "set_streaming", args: { enabled: false } },
    ...overrides
});

const base_context = (overrides: Partial<CommandContext> = {}): CommandContext => ({
    header_request_id: REQUEST_ID,
    console_sender_id: SENDER,
    ...overrides
});

const one_of_each = (): Command[] => [
    { kind: "get_status", args: {} },
    { kind: "set_streaming", args: { enabled: true } },
    { kind: "select_telemetry_plan", args: { plan_id: 1 } },
    { kind: "start_log", args: { plan_id: 1, label: "bench" } },
    { kind: "stop_log", args: {} },
    { kind: "add_log_marker", args: { kind: 1 } },
    { kind: "get_log_status", args: {} }
];

describe("the command builder", () => {
    const refusals: [string, CommandRequest, CommandContext, CommandRefusalValue][] = [
        ["a zero request id", base_request({ request_id: 0 }), base_context({ header_request_id: 0 }),
            COMMAND_REFUSAL.REQUEST_ID_INVALID],
        ["a request id beyond 32 bits", base_request({ request_id: 0x100000000 }),
            base_context({ header_request_id: 0x100000000 }), COMMAND_REFUSAL.REQUEST_ID_INVALID],
        ["a fractional request id", base_request({ request_id: 1.5 }),
            base_context({ header_request_id: 1.5 }), COMMAND_REFUSAL.REQUEST_ID_INVALID],
        ["a request id that is not the header's", base_request(),
            base_context({ header_request_id: REQUEST_ID + 1 }), COMMAND_REFUSAL.REQUEST_ID_NOT_THE_HEADERS],
        ["no command", base_request({ command: null }), base_context(), COMMAND_REFUSAL.NO_COMMAND],
        ["a 15-byte sender_id", base_request({ sender_id: SENDER.subarray(0, 15) }), base_context(),
            COMMAND_REFUSAL.SENDER_ID_LENGTH],
        ["a 17-byte sender_id", base_request({ sender_id: new Uint8Array(17) }), base_context(),
            COMMAND_REFUSAL.SENDER_ID_LENGTH],
        ["an empty sender_id", base_request({ sender_id: new Uint8Array(0) }), base_context(),
            COMMAND_REFUSAL.SENDER_ID_LENGTH],
        ["a 15-byte boot_nonce", base_request({ boot_nonce: NONCE.subarray(0, 15) }), base_context(),
            COMMAND_REFUSAL.BOOT_NONCE_LENGTH],
        ["a 17-byte boot_nonce", base_request({ boot_nonce: new Uint8Array(17).fill(1) }), base_context(),
            COMMAND_REFUSAL.BOOT_NONCE_LENGTH],
        ["no boot_nonce, even for GetStatus",
            base_request({ boot_nonce: new Uint8Array(0), command: { kind: "get_status", args: {} } }),
            base_context(), COMMAND_REFUSAL.BOOT_NONCE_LENGTH],
        ["another device's sender_id", base_request({ sender_id: new Uint8Array(16).fill(0x6b) }),
            base_context(), COMMAND_REFUSAL.SENDER_NOT_THIS_CONSOLE],
        ["a project revision below zero", base_request({ project_revision: -1 }), base_context(),
            COMMAND_REFUSAL.OUT_OF_DOMAIN],
        ["a plan id beyond 32 bits",
            base_request({ command: { kind: "select_telemetry_plan", args: { plan_id: 0x100000000 } } }),
            base_context(), COMMAND_REFUSAL.OUT_OF_DOMAIN],
        ["a negative marker kind",
            base_request({ command: { kind: "add_log_marker", args: { kind: -1 } } }),
            base_context(), COMMAND_REFUSAL.OUT_OF_DOMAIN],
        ["a 33-character log label",
            base_request({ command: { kind: "start_log", args: { plan_id: 1, label: "x".repeat(33) } } }),
            base_context(), COMMAND_REFUSAL.OUT_OF_DOMAIN]
    ];

    it.each(refusals)("refuses %s", (_name, request, context, refusal) => {
        const built = build_command_request(request, context);
        expect(built.ok).toBe(false);
        expect(built.ok ? null : built.refusal).toBe(refusal);
        expect(built.ok ? "" : built.reason).not.toBe("");
    });

    it.each(COMMAND_KINDS.filter((kind) => kind !== "get_status"))(
        "refuses the wildcard nonce on %s",
        (kind) => {
            const command = one_of_each().find((entry) => entry.kind === kind) ?? null;
            const built = build_command_request(
                base_request({ command, boot_nonce: wildcard_boot_nonce() }),
                base_context()
            );
            expect(built.ok).toBe(false);
            expect(built.ok ? null : built.refusal).toBe(COMMAND_REFUSAL.WILDCARD_NONCE);
        }
    );

    it("accepts the wildcard nonce on GetStatus, which is the bootstrap", () => {
        const built = build_command_request(
            base_request({ command: { kind: "get_status", args: {} }, boot_nonce: wildcard_boot_nonce() }),
            base_context()
        );
        expect(built.ok).toBe(true);
    });

    it("builds every command into a payload the wire guard accepts", () => {
        const commands = one_of_each();
        expect(commands.map((command) => command.kind)).toStrictEqual([...COMMAND_KINDS]);
        for (const command of commands) {
            const built = build_command_request(base_request({ command }), base_context());
            if (!built.ok) {
                throw new Error(`${command.kind}: ${built.reason}`);
            }
            expect(inspect(built.payload, "obduck.ctl.CommandRequest"), command.kind).toBeNull();
        }
    });

    it("accepts a log label of exactly the 32 characters the schema allows", () => {
        const built = build_command_request(
            base_request({ command: { kind: "start_log", args: { plan_id: 1, label: "y".repeat(32) } } }),
            base_context()
        );
        expect(built.ok).toBe(true);
    });

    it("names the wildcard as sixteen zero bytes and nothing shorter", () => {
        expect(wildcard_boot_nonce()).toStrictEqual(new Uint8Array(16));
        expect(is_wildcard_nonce(new Uint8Array(16))).toBe(true);
        expect(is_wildcard_nonce(new Uint8Array(15))).toBe(false);
        expect(is_wildcard_nonce(new Uint8Array(0))).toBe(false);
        expect(is_wildcard_nonce(NONCE)).toBe(false);
        // A fresh array each time: a caller that fills one cannot change the wildcard.
        wildcard_boot_nonce().fill(7);
        expect(is_wildcard_nonce(wildcard_boot_nonce())).toBe(true);
    });
});

// --- the decoder, beyond the corpus ----------------------------------------------

const decode_error_of = (bytes: Uint8Array): CommandDecodeError | null => {
    try {
        decode_execute_command_response(bytes);
        return null;
    } catch (error) {
        if (error instanceof CommandDecodeError) {
            return error;
        }
        throw error;
    }
};

describe("the ExecuteCommandResponse decoder", () => {
    it("reads an omitted preamble as OK and omitted result and report as absent", () => {
        // An omitted ResponseStatus is the default one, as for every response type. Result and
        // report are different: D-083 says which answers carry them, so absence is information.
        const decoded: ExecuteCommandResponse = decode_execute_command_response(new Uint8Array(0));
        expect(decoded.status).toStrictEqual(empty_response_status());
        expect(decoded.result).toBeNull();
        expect(decoded.report).toBeNull();
    });

    it("reads an empty result as a present result with every field at its default", () => {
        const decoded = decode_execute_command_response(Uint8Array.from([0x0a, 0x00, 0x12, 0x00]));
        expect(decoded.result).toStrictEqual({
            request_id: 0,
            status: 0,
            detail_code: 0,
            state_revision: 0,
            human_detail: ""
        });
    });

    it("reads a status code at or above 2^31 as the value on the wire, never as a negative", () => {
        // ts-proto reads an enum as int32; the wire guard holds it to 32 bits, unsigned.
        const varint = [0xff, 0xff, 0xff, 0xff, 0x0f];
        const decoded = decode_execute_command_response(Uint8Array.from([
            0x0a, 0x06, 0x08, ...varint,
            0x12, 0x06, 0x10, ...varint
        ]));
        expect(decoded.status.status).toBe(0xffffffff);
        expect(decoded.result?.status).toBe(0xffffffff);
    });

    it("skips a field from a newer minor", () => {
        const decoded = decode_execute_command_response(Uint8Array.from([0x0a, 0x00, 0x48, 0x01]));
        expect(decoded.status.status).toBe(STATUS_CODE.OK);
    });

    const refused: [string, Uint8Array, string][] = [
        ["a result sent as a varint", Uint8Array.from([0x0a, 0x00, 0x10, 0x01]), "result"],
        ["a result request id beyond 32 bits",
            Uint8Array.from([0x12, 0x06, 0x08, 0x80, 0x80, 0x80, 0x80, 0x10]), "request_id"],
        ["a result human_detail of 97 characters",
            Uint8Array.from([0x12, 0x63, 0x2a, 0x61, ...new Array<number>(97).fill(0x41)]), "human_detail"],
        ["a report boot_nonce of 17 bytes",
            Uint8Array.from([0x1a, 0x13, 0x2a, 0x11, ...new Array<number>(17).fill(0x3c)]), "boot_nonce"],
        ["a result that claims more bytes than arrived",
            Uint8Array.from([0x0a, 0x00, 0x12, 0x08, 0x08, 0xc4]), "result"]
    ];

    it.each(refused)("refuses %s with its typed error", (_name, bytes, field) => {
        const error = decode_error_of(bytes);
        expect(error).not.toBeNull();
        expect(error?.field).toContain(field);
        expect(error?.reason).not.toBe("");
    });

    it("refuses a report uptime no JavaScript number holds exactly with its typed error", () => {
        // 2^60 passes the wire walk (it is a valid uint64) and fails inside the generated
        // decoder, which must still surface as the typed error and never as anything else.
        const uptime = [0x70, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x10];
        const bytes = Uint8Array.from([0x1a, uptime.length, ...uptime]);
        expect(decode_error_of(bytes)).not.toBeNull();
    });

    it("decodes the same answer whatever human_detail says", () => {
        const plain = encode_execute_command_response({
            status: { status: STATUS_CODE.WRONG_STATE, detail_code: 0, human_detail: "" },
            result: { request_id: 9, status: STATUS_CODE.WRONG_STATE, detail_code: 0, state_revision: 0,
                human_detail: "" },
            report: null
        });
        const chatty = encode_execute_command_response({
            status: { status: STATUS_CODE.WRONG_STATE, detail_code: 0, human_detail: "nonce ok" },
            result: { request_id: 9, status: STATUS_CODE.WRONG_STATE, detail_code: 0, state_revision: 0,
                human_detail: "OK" },
            report: null
        });
        const one = decode_execute_command_response(plain);
        const two = decode_execute_command_response(chatty);
        expect(two.status.status).toBe(one.status.status);
        expect(two.result?.status).toBe(one.result?.status);
        expect(two.status.human_detail).toBe("nonce ok");
    });
});
