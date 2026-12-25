// Reading G2's exchange corpus, `schema/testvectors/usb_exchanges_v1.json`, and building what a
// runner plays from it.
//
// Test support, like `vector_corpus.ts`: nothing outside `*.test.ts` imports it. The corpus's
// `how_to_run.console` is the contract. Two suites run it: `usb_exchanges.test.ts` puts every
// step through the protocol client, and `../provisioning/usb_exchanges_session.test.ts` plays
// the device's answers to the provisioning session.
//
// The expected bytes are the corpus's, which come from `protoc --encode`. This module builds
// records around them with the Console's framing, which `framing.test.ts` already proves
// against the framing vectors, and it masks, re-encodes and compares protobuf fields with a
// wire walker of its own rather than with the Console's codec, so a codec defect cannot hide
// behind its own output.

import { encode_record, make_header } from "./framing";
import { FLAG_EVENT, FLAG_REQUEST, FLAG_RESPONSE, MESSAGE_TYPE, STATUS_CODE } from "./usb_constants";
import {
    as_array,
    as_number,
    as_object,
    as_string,
    bytes_from_hex,
    field_of,
    has_field,
    hex_from_bytes,
    load_vector,
    number_field,
    string_field
} from "./vector_corpus";
import type { JsonValue } from "./vector_corpus";

export const CONSOLE_ROLES = ["sends", "may_send", "retry", "must_not_send", "runner_built", "setup"] as const;
export type ConsoleRole = (typeof CONSOLE_ROLES)[number];

export interface ExchangeHeader {
    major: number;
    minor: number;
}

export interface PlayedResponse {
    message: string;
    payload: Uint8Array;
    /** `response.header`: the header of a device other than the fixture's. Null means 1.0. */
    header: ExchangeHeader | null;
    /** `status` and/or `detail_code`: the played value is a placeholder the Console must not
     * depend on. */
    placeholder: string[];
}

export interface DrivenWith {
    bundle: string;
    transaction_ids: string[];
}

export interface RequestStep {
    op: "request";
    index: number;
    scenario: string;
    name: string;
    message_type: number;
    request_id: number;
    header: ExchangeHeader;
    payload: Uint8Array;
    fields: JsonValue;
    role: ConsoleRole;
    must: string | null;
    unfixed_fields: string[];
    driven_with: DrivenWith | null;
    retry_of: string | null;
    expect: JsonValue;
    /** Null where the expectation is `{"response": "none"}`. */
    response: PlayedResponse | null;
    alternate_response: PlayedResponse | null;
}

export interface SignalText {
    slot: number;
    value: number;
    acquisition_group: number;
    valid: boolean;
}

export interface AgeText {
    acquisition_group: number;
    age_ms: number;
    stale: boolean;
}

export interface EventStep {
    op: "event";
    index: number;
    scenario: string;
    name: string;
    payload: Uint8Array;
    decode: "ok" | "fails";
    renders: boolean;
    must: string | null;
    /** Read from the step's `protoc_text`, not from the Console's decoder. */
    signals: SignalText[];
    ages: AgeText[];
}

export interface ConnectionStep {
    op: "reconnect" | "reboot" | "reconnect_after_commit";
    index: number;
    scenario: string;
    name: string;
}

export type ExchangeStep = RequestStep | EventStep | ConnectionStep;

export interface ConsoleInputs {
    bundle: string | null;
    transaction_ids: string[];
    dictionary_sha256: Uint8Array | null;
    requested_hz: number | null;
}

export interface ExchangeScenario {
    name: string;
    item: number;
    endpoints: string[];
    inputs: ConsoleInputs | null;
    steps: ExchangeStep[];
}

export interface FixtureBundle {
    name: string;
    bytes: Uint8Array;
    sha256: Uint8Array;
    project_revision: number;
    device_id: Uint8Array;
}

// --- reading -----------------------------------------------------------------

const file = load_vector("usb_exchanges_v1.json");
const fixture = field_of(file, "fixture");

const optional = (value: JsonValue, key: string): JsonValue | null =>
    has_field(value, key) ? field_of(value, key) : null;

const strings = (value: JsonValue | null): string[] =>
    value === null ? [] : as_array(value).map((entry) => as_string(entry));

const read_header = (value: JsonValue): ExchangeHeader => ({
    major: number_field(value, "major"),
    minor: number_field(value, "minor")
});

const read_response = (value: JsonValue | null): PlayedResponse | null => {
    if (value === null) {
        return null;
    }
    const header = optional(value, "header");
    return {
        message: string_field(value, "message"),
        payload: bytes_from_hex(string_field(value, "hex")),
        header: header === null ? null : read_header(header),
        placeholder: strings(optional(value, "placeholder"))
    };
};

const as_role = (text: string): ConsoleRole => {
    const role = CONSOLE_ROLES.find((candidate) => candidate === text);
    if (role === undefined) {
        throw new Error(`unknown console role "${text}"`);
    }
    return role;
};

const protoc_blocks = (text: string, name: string): Map<string, string>[] => {
    const blocks: Map<string, string>[] = [];
    for (const match of text.matchAll(new RegExp(`${name} \\{([^}]*)\\}`, "gu"))) {
        const fields = new Map<string, string>();
        for (const pair of (match[1] ?? "").matchAll(/(\w+): ([^\s]+)/gu)) {
            fields.set(pair[1] ?? "", pair[2] ?? "");
        }
        blocks.push(fields);
    }
    return blocks;
};

const read_event = (scenario: string, index: number, step: JsonValue): EventStep => {
    const console_part = field_of(step, "console");
    const text = string_field(step, "protoc_text");
    const decode = string_field(step, "decode");
    if (decode !== "ok" && decode !== "fails") {
        throw new Error(`event decode "${decode}"`);
    }
    return {
        op: "event",
        index,
        scenario,
        name: string_field(step, "name"),
        payload: bytes_from_hex(string_field(step, "payload_hex")),
        decode,
        renders: field_of(console_part, "renders") === true,
        must: has_field(console_part, "must") ? string_field(console_part, "must") : null,
        signals: protoc_blocks(text, "signals").map((fields) => ({
            slot: Number(fields.get("slot") ?? "0"),
            value: Number(fields.get("value") ?? "0"),
            acquisition_group: Number(fields.get("acquisition_group") ?? "0"),
            valid: fields.get("valid") === "true"
        })),
        ages: protoc_blocks(text, "ages").map((fields) => ({
            acquisition_group: Number(fields.get("acquisition_group") ?? "0"),
            age_ms: Number(fields.get("age_ms") ?? "0"),
            stale: fields.get("stale") === "true"
        }))
    };
};

const read_step = (scenario: string, index: number, step: JsonValue): ExchangeStep => {
    const op = string_field(step, "op");
    if (op === "event") {
        return read_event(scenario, index, step);
    }
    if (op === "reconnect" || op === "reboot" || op === "reconnect_after_commit") {
        return { op, index, scenario, name: `${op}@${String(index)}` };
    }
    if (op !== "request") {
        throw new Error(`unknown op "${op}"`);
    }
    const console_part = field_of(step, "console");
    const request = field_of(step, "request");
    const expect = field_of(step, "expect");
    const driven = optional(console_part, "driven_with");
    const none = has_field(expect, "response") && field_of(expect, "response") === "none";
    return {
        op: "request",
        index,
        scenario,
        name: string_field(step, "name"),
        message_type: number_field(step, "message_type"),
        request_id: number_field(step, "request_id"),
        header: read_header(field_of(step, "header")),
        payload: bytes_from_hex(string_field(request, "payload_hex")),
        fields: field_of(request, "fields"),
        role: as_role(string_field(console_part, "role")),
        must: has_field(console_part, "must") ? string_field(console_part, "must") : null,
        unfixed_fields: strings(optional(console_part, "unfixed_fields")),
        driven_with: driven === null
            ? null
            : { bundle: string_field(driven, "bundle"), transaction_ids: strings(field_of(driven, "transaction_ids")) },
        retry_of: has_field(console_part, "retry_of") ? string_field(console_part, "retry_of") : null,
        expect,
        response: none ? null : read_response(field_of(step, "response")),
        alternate_response: read_response(optional(step, "alternate_response"))
    };
};

const read_inputs = (value: JsonValue | null): ConsoleInputs | null => {
    if (value === null) {
        return null;
    }
    const dictionary = optional(value, "dictionary_sha256_hex");
    const hz = optional(value, "requested_hz");
    const bundle = optional(value, "bundle");
    return {
        bundle: bundle === null ? null : as_string(bundle),
        transaction_ids: strings(optional(value, "transaction_ids")),
        dictionary_sha256: dictionary === null ? null : bytes_from_hex(as_string(dictionary)),
        requested_hz: hz === null ? null : as_number(hz)
    };
};

export const SCENARIOS: ExchangeScenario[] = as_array(field_of(file, "scenarios")).map((scenario) => {
    const name = string_field(scenario, "name");
    return {
        name,
        item: number_field(scenario, "item"),
        endpoints: strings(field_of(scenario, "endpoints")),
        inputs: read_inputs(optional(scenario, "console_inputs")),
        steps: as_array(field_of(scenario, "steps")).map((step, index) => read_step(name, index, step))
    };
});

export const CONSOLE_SCENARIOS = SCENARIOS.filter((scenario) => scenario.endpoints.includes("console"));

export const scenario_named = (name: string): ExchangeScenario => {
    const found = SCENARIOS.find((scenario) => scenario.name === name);
    if (found === undefined) {
        throw new Error(`no exchange scenario named "${name}"`);
    }
    return found;
};

export const request_steps = (scenario: ExchangeScenario): RequestStep[] =>
    scenario.steps.filter((step): step is RequestStep => step.op === "request");

export const step_named = (scenario: ExchangeScenario, name: string): RequestStep => {
    const found = request_steps(scenario).find((step) => step.name === name);
    if (found === undefined) {
        throw new Error(`scenario ${scenario.name} has no request step "${name}"`);
    }
    return found;
};

export const fixture_bundle = (name: string): FixtureBundle => {
    const bundle = field_of(field_of(fixture, "bundles"), name);
    return {
        name,
        bytes: bytes_from_hex(string_field(bundle, "encoded_hex")),
        sha256: bytes_from_hex(string_field(bundle, "sha256_hex")),
        project_revision: number_field(bundle, "project_revision"),
        device_id: bytes_from_hex(string_field(bundle, "device_id_hex"))
    };
};

export const fixture_transaction = (name: string): Uint8Array =>
    bytes_from_hex(as_string(field_of(field_of(fixture, "transactions"), name)));

export const FIXTURE_DICTIONARY_SHA256 = bytes_from_hex(string_field(field_of(fixture, "dictionary"), "sha256_hex"));

// --- records -----------------------------------------------------------------

/** The request record the corpus describes, under the step's own request ID. */
export const request_record = (step: RequestStep): Uint8Array => {
    const record = encode_record(
        make_header({
            major: step.header.major,
            minor: step.header.minor,
            message_type: step.message_type,
            flags: FLAG_REQUEST,
            request_id: step.request_id,
            payload_length: step.payload.length
        }),
        step.payload
    );
    if (record === null) {
        throw new Error(`${step.scenario}/${step.name}: the request does not frame`);
    }
    return record;
};

/** A played answer, re-headed with the request ID the Console actually used. */
export const response_record = (
    step: RequestStep,
    request_id: number,
    payload: Uint8Array,
    header: ExchangeHeader | null
): Uint8Array => {
    const record = encode_record(
        make_header({
            major: header?.major ?? 1,
            minor: header?.minor ?? 0,
            message_type: step.message_type,
            flags: FLAG_RESPONSE,
            request_id,
            payload_length: payload.length
        }),
        payload
    );
    if (record === null) {
        throw new Error(`${step.scenario}/${step.name}: the response does not frame`);
    }
    return record;
};

export const event_record = (payload: Uint8Array): Uint8Array => {
    const record = encode_record(
        make_header({
            message_type: MESSAGE_TYPE.TELEMETRY_EVENT,
            flags: FLAG_EVENT,
            request_id: 0,
            payload_length: payload.length
        }),
        payload
    );
    if (record === null) {
        throw new Error("the event does not frame");
    }
    return record;
};

// --- a protobuf wire walker of this module's own ------------------------------

interface WireField {
    number: number;
    wire_type: number;
    /** The whole field, key included. */
    raw: Uint8Array;
    /** The value: a varint's bytes, or a length-delimited field's contents. */
    value: Uint8Array;
}

const read_varint = (data: Uint8Array, start: number): { value: number; next: number } => {
    let value = 0;
    let scale = 1;
    for (let at = start; at < data.length && at < start + 10; at += 1) {
        const byte = data[at] ?? 0;
        value += (byte & 0x7f) * scale;
        scale *= 128;
        if ((byte & 0x80) === 0) {
            return { value, next: at + 1 };
        }
    }
    throw new Error("truncated varint");
};

const write_varint = (value: number): number[] => {
    const out: number[] = [];
    let rest = value;
    do {
        let byte = rest % 128;
        rest = Math.floor(rest / 128);
        if (rest > 0) {
            byte |= 0x80;
        }
        out.push(byte);
    } while (rest > 0);
    return out;
};

const wire_fields = (data: Uint8Array): WireField[] => {
    const fields: WireField[] = [];
    let at = 0;
    while (at < data.length) {
        const start = at;
        const key = read_varint(data, at);
        at = key.next;
        const wire_type = key.value % 8;
        const number = Math.floor(key.value / 8);
        let value_start = at;
        if (wire_type === 0) {
            at = read_varint(data, at).next;
        } else if (wire_type === 1) {
            at += 8;
        } else if (wire_type === 5) {
            at += 4;
        } else if (wire_type === 2) {
            const length = read_varint(data, at);
            value_start = length.next;
            at = length.next + length.value;
        } else {
            throw new Error(`wire type ${String(wire_type)}`);
        }
        if (at > data.length) {
            throw new Error("truncated field");
        }
        fields.push({ number, wire_type, raw: data.subarray(start, at), value: data.subarray(value_start, at) });
    }
    return fields;
};

const concat = (parts: readonly (Uint8Array | number[])[]): Uint8Array => {
    const total = parts.reduce((sum, part) => sum + part.length, 0);
    const out = new Uint8Array(total);
    let at = 0;
    for (const part of parts) {
        out.set(part, at);
        at += part.length;
    }
    return out;
};

/** Removes the fields each path names, a path being field numbers from the outside in. */
export const without_fields = (payload: Uint8Array, paths: readonly (readonly number[])[]): Uint8Array => {
    if (paths.length === 0) {
        return payload;
    }
    const parts: (Uint8Array | number[])[] = [];
    for (const field of wire_fields(payload)) {
        const here = paths.filter((path) => path[0] === field.number);
        if (here.some((path) => path.length === 1)) {
            continue;
        }
        if (here.length === 0 || field.wire_type !== 2) {
            parts.push(field.raw);
            continue;
        }
        const inner = without_fields(field.value, here.map((path) => path.slice(1)));
        parts.push(write_varint(field.number * 8 + 2), write_varint(inner.length), inner);
    }
    return concat(parts);
};

// The fields `console.unfixed_fields` names, as field-number paths. A name not listed here is
// a corpus change this runner has not been taught, and fails loudly.
const UNFIXED_FIELD_PATHS: Record<string, readonly number[]> = {
    console_version: [3],
    "manifest.decoded_size_limit": [2, 7]
};

export const unfixed_paths = (step: RequestStep): (readonly number[])[] =>
    step.unfixed_fields.map((name) => {
        const path = UNFIXED_FIELD_PATHS[name];
        if (path === undefined) {
            throw new Error(`${step.scenario}/${step.name}: no field path for unfixed field "${name}"`);
        }
        return path;
    });

/**
 * The same answer with another top-level status code, the preamble re-encoded and the detail
 * code and diagnostic text kept. The corpus's `placeholders` rule: a Console's handling must
 * not depend on a placeholder.
 */
export const with_status = (payload: Uint8Array, status: number): Uint8Array => {
    const parts: (Uint8Array | number[])[] = [];
    let replaced = false;
    for (const field of wire_fields(payload)) {
        if (field.number !== 1 || field.wire_type !== 2) {
            parts.push(field.raw);
            continue;
        }
        const inner: (Uint8Array | number[])[] = [];
        if (status !== 0) {
            inner.push([0x08], write_varint(status));
        }
        for (const preamble_field of wire_fields(field.value)) {
            if (preamble_field.number !== 1) {
                inner.push(preamble_field.raw);
            }
        }
        const encoded = concat(inner);
        parts.push([0x0a], write_varint(encoded.length), encoded);
        replaced = true;
    }
    if (!replaced) {
        throw new Error("the answer has no preamble to re-encode");
    }
    return concat(parts);
};

/** Statuses with no name in this schema. D-091: an unknown status is read as its unsigned
 * number and is a refusal like any other, never OK. The corpus's placeholders rule plays them. */
export const UNKNOWN_STATUSES: readonly number[] = [2 ** 31, 2 ** 32 - 1];

/** Every top-level status but OK, the unknown ones included. */
export const non_ok_statuses = (): number[] =>
    [...Object.values(STATUS_CODE).filter((code) => code !== STATUS_CODE.OK), ...UNKNOWN_STATUSES];

// --- expectations ------------------------------------------------------------

/**
 * Compares a decoded message with an expectation's `fields`, by the corpus's `comparison`
 * rules: a key ending in `_hex` is bytes, compared as hex with empty meaning absent;
 * `{"at_most": n}` is met by 0 to n; a nested object is compared field by field; a field the
 * expectation does not list is not compared. Returns what differs, empty when nothing does.
 */
export const field_mismatches = (actual: unknown, expected: JsonValue, path = ""): string[] => {
    const wanted = as_object(expected);
    if (actual === null || typeof actual !== "object") {
        return [`${path || "message"}: expected an object, got ${String(actual)}`];
    }
    const record = actual as Record<string, unknown>;
    const out: string[] = [];
    for (const [key, value] of Object.entries(wanted)) {
        const here = path === "" ? key : `${path}.${key}`;
        if (key.endsWith("_hex")) {
            const bytes = record[key.slice(0, -4)];
            if (!(bytes instanceof Uint8Array)) {
                out.push(`${here}: not bytes`);
            } else if (hex_from_bytes(bytes) !== as_string(value)) {
                out.push(`${here}: ${hex_from_bytes(bytes)} is not ${as_string(value)}`);
            }
            continue;
        }
        const got = record[key];
        if (value !== null && typeof value === "object" && !Array.isArray(value) && has_field(value, "at_most")) {
            const bound = number_field(value, "at_most");
            if (typeof got !== "number" || got < 0 || got > bound) {
                out.push(`${here}: ${String(got)} is not at most ${String(bound)}`);
            }
            continue;
        }
        if (value !== null && typeof value === "object" && !Array.isArray(value)) {
            out.push(...field_mismatches(got, value, here));
            continue;
        }
        if (got !== value) {
            out.push(`${here}: ${String(got)} is not ${JSON.stringify(value)}`);
        }
    }
    return out;
};

export interface Expectation {
    outcome: "ok" | "refused" | "not_fixed";
    /** Compared where the expectation states it. */
    status: number | null;
    detail_code: number | null;
    fields: JsonValue | null;
}

const read_expectation = (value: JsonValue): Expectation => {
    const outcome = string_field(value, "outcome");
    if (outcome !== "ok" && outcome !== "refused" && outcome !== "not_fixed") {
        throw new Error(`outcome "${outcome}"`);
    }
    return {
        outcome,
        status: has_field(value, "status") ? number_field(value, "status") : null,
        detail_code: has_field(value, "detail_code") ? number_field(value, "detail_code") : null,
        fields: optional(value, "fields")
    };
};

/**
 * What a step's answer may be: one expectation, two where the device may answer either way
 * (`any_of`), and `same_response_as` resolved to the earlier step's played bytes. Empty where
 * no response is sent.
 */
export interface AnswerRule {
    expectation: Expectation | null;
    /** `same_response_as`: the answer is byte for byte this one. */
    same_as: Uint8Array | null;
}

export const answer_rules = (scenario: ExchangeScenario, step: RequestStep): AnswerRule[] => {
    if (step.response === null) {
        return [];
    }
    const resolve = (value: JsonValue): AnswerRule => {
        if (has_field(value, "same_response_as")) {
            const earlier = step_named(scenario, string_field(value, "same_response_as"));
            if (earlier.response === null) {
                throw new Error(`${step.name}: same_response_as names a step with no response`);
            }
            return { expectation: null, same_as: earlier.response.payload };
        }
        return { expectation: read_expectation(value), same_as: null };
    };
    if (has_field(step.expect, "any_of")) {
        return as_array(field_of(step.expect, "any_of")).map(resolve);
    }
    return [resolve(step.expect)];
};

/** Whether the answer meets the rule, as a list of what does not. `decoded` is the answer
 * decoded by the decoder its `message` names; `status` and `detail` are its preamble. */
export const rule_mismatches = (
    rule: AnswerRule,
    payload: Uint8Array,
    decoded: unknown,
    status: number,
    detail: number
): string[] => {
    if (rule.same_as !== null) {
        return hex_from_bytes(payload) === hex_from_bytes(rule.same_as) ? [] : ["not the earlier step's answer"];
    }
    const expectation = rule.expectation;
    if (expectation === null) {
        return ["no expectation"];
    }
    const out: string[] = [];
    if (expectation.outcome === "ok" && status !== STATUS_CODE.OK) {
        out.push(`status ${String(status)} where OK is due`);
    }
    if (expectation.outcome === "refused" && status === STATUS_CODE.OK) {
        out.push("OK where a refusal is due");
    }
    if (expectation.status !== null && status !== expectation.status) {
        out.push(`status ${String(status)} is not ${String(expectation.status)}`);
    }
    if (expectation.detail_code !== null && detail !== expectation.detail_code) {
        out.push(`detail ${String(detail)} is not ${String(expectation.detail_code)}`);
    }
    if (expectation.fields !== null) {
        out.push(...field_mismatches(decoded, expectation.fields));
    }
    return out;
};
