// Reading the object-transfer exchange corpus, `schema/testvectors/usb_object_exchanges_v1.json`.
//
// Test support, like `vector_corpus.ts` and `exchange_corpus.ts`: nothing outside `*.test.ts`
// imports it. Two suites run the corpus: `object_messages.test.ts` puts every step through the
// Console's codec, and `../display_install/object_exchanges.test.ts` plays the device's answers
// to the install session. The corpus's `how_to_run.console` and `comparison` are the contract.

import { encode_record, make_header } from "./framing";
import { FLAG_RESPONSE } from "./usb_constants";
import {
    as_array,
    as_object,
    bytes_from_hex,
    field_of,
    has_field,
    hex_from_bytes,
    load_vector,
    number_field,
    string_field
} from "./vector_corpus";
import type { JsonValue } from "./vector_corpus";

export interface ObjectExpectation {
    status: number;
    detail_code: number;
    /** `comparison.fields`: for an OK answer, the whole response after the preamble. */
    fields: JsonValue;
    human_detail_starts_with: string | null;
}

export interface ObjectRequestStep {
    op: "request";
    index: number;
    scenario: string;
    name: string;
    message_type: number;
    request_id: number;
    message: string;
    payload: Uint8Array;
    /** The payload is these bytes as written, not protoc's encoding of a message. */
    raw_payload: boolean;
    expect: ObjectExpectation;
    response: Uint8Array;
}

export interface ObjectOpStep {
    op: "hello" | "reconnect" | "reboot" | "corrupt_staged_byte" | "fail_next_store_write" | "replace_slot";
    index: number;
    scenario: string;
}

export type ObjectStep = ObjectRequestStep | ObjectOpStep;

export interface ObjectDevice {
    kind: number;
    device_id: Uint8Array;
    hardware: string;
    provisioning_state: number;
    /** 0: the display did not start. */
    panel: number;
    dictionary_sha256: Uint8Array;
    max_chunk_bytes: number;
    supported_formats: number[];
    max_encoded_bytes: number;
}

export interface ObjectScenario {
    name: string;
    description: string;
    device: ObjectDevice;
    steps: ObjectStep[];
}

export interface CorpusBundle {
    name: string;
    bytes: Uint8Array;
    sha256: Uint8Array;
}

export const OBJECT_CORPUS = load_vector("usb_object_exchanges_v1.json");
const fixture = field_of(OBJECT_CORPUS, "fixture");
const fixture_device = field_of(fixture, "device");

export const FIXTURE_DEVICE: ObjectDevice = {
    kind: number_field(fixture_device, "kind"),
    device_id: bytes_from_hex(string_field(fixture_device, "device_id_hex")),
    hardware: string_field(fixture_device, "hardware"),
    provisioning_state: number_field(fixture_device, "provisioning_state"),
    panel: number_field(fixture_device, "panel"),
    dictionary_sha256: bytes_from_hex(string_field(fixture_device, "dictionary_sha256_hex")),
    max_chunk_bytes: number_field(fixture_device, "max_chunk_bytes"),
    supported_formats: as_array(field_of(fixture_device, "supported_formats")).map(Number),
    max_encoded_bytes: number_field(fixture_device, "max_encoded_bytes")
};

const parse_step = (scenario: string, entry: JsonValue, index: number): ObjectStep => {
    const op = string_field(entry, "op");
    if (op !== "request") {
        return { op: op as ObjectOpStep["op"], index, scenario };
    }
    const request = field_of(entry, "request");
    const expect = field_of(entry, "expect");
    return {
        op: "request",
        index,
        scenario,
        name: string_field(entry, "name"),
        message_type: number_field(entry, "message_type"),
        request_id: number_field(entry, "request_id"),
        message: string_field(request, "message"),
        payload: bytes_from_hex(string_field(request, "payload_hex")),
        raw_payload: has_field(request, "payload_note"),
        expect: {
            status: number_field(expect, "status"),
            detail_code: number_field(expect, "detail_code"),
            fields: has_field(expect, "fields") ? field_of(expect, "fields") : {},
            human_detail_starts_with: has_field(expect, "human_detail_starts_with")
                ? string_field(expect, "human_detail_starts_with")
                : null
        },
        response: bytes_from_hex(string_field(field_of(entry, "response"), "hex"))
    };
};

export const OBJECT_SCENARIOS: ObjectScenario[] = as_array(field_of(OBJECT_CORPUS, "scenarios")).map((entry) => {
    const name = string_field(entry, "name");
    const overrides = as_object(field_of(entry, "device"));
    return {
        name,
        description: string_field(entry, "description"),
        device: {
            ...FIXTURE_DEVICE,
            ...(overrides["kind"] === undefined ? {} : { kind: Number(overrides["kind"]) }),
            ...(overrides["provisioning_state"] === undefined ? {} : { provisioning_state: Number(overrides["provisioning_state"]) }),
            ...(overrides["panel"] === undefined ? {} : { panel: Number(overrides["panel"]) }),
            ...(overrides["max_chunk_bytes"] === undefined ? {} : { max_chunk_bytes: Number(overrides["max_chunk_bytes"]) })
        },
        steps: as_array(field_of(entry, "steps")).map((step, index) => parse_step(name, step, index))
    };
});

export const object_scenario_named = (name: string): ObjectScenario => {
    const found = OBJECT_SCENARIOS.find((scenario) => scenario.name === name);
    if (found === undefined) {
        throw new Error(`no object scenario named ${name}`);
    }
    return found;
};

export const object_request_steps = (scenario: ObjectScenario): ObjectRequestStep[] =>
    scenario.steps.filter((step): step is ObjectRequestStep => step.op === "request");

export const object_step_named = (scenario: ObjectScenario, name: string): ObjectRequestStep => {
    const found = object_request_steps(scenario).find((step) => step.name === name);
    if (found === undefined) {
        throw new Error(`${scenario.name} has no step named ${name}`);
    }
    return found;
};

export const corpus_bundle = (name: string): CorpusBundle => {
    const entry = field_of(field_of(OBJECT_CORPUS, "bundles"), name);
    return {
        name,
        bytes: bytes_from_hex(string_field(entry, "hex")),
        sha256: bytes_from_hex(string_field(entry, "sha256_hex"))
    };
};

export const corpus_transaction = (name: string): Uint8Array =>
    bytes_from_hex(string_field(field_of(OBJECT_CORPUS, "transaction_ids"), name));

/** A played answer, re-headed with the request ID the Console actually used. */
export const object_response_record = (step: ObjectRequestStep, request_id: number): Uint8Array => {
    const record = encode_record(
        make_header({
            message_type: step.message_type,
            flags: FLAG_RESPONSE,
            request_id,
            payload_length: step.response.length
        }),
        step.response
    );
    if (record === null) {
        throw new Error(`${step.scenario}/${step.name}: the response does not frame`);
    }
    return record;
};

const is_default = (value: unknown): boolean =>
    value === null ||
    value === 0 ||
    value === false ||
    value === "" ||
    (value instanceof Uint8Array && value.length === 0) ||
    (Array.isArray(value) && value.length === 0);

/**
 * Compares a decoded response, its preamble aside, with an expectation's `fields` by the corpus's
 * `comparison` rules: each listed field exactly, null meaning an absent submessage, `_hex` keys
 * as bytes with empty meaning absent; and every field not listed absent or default. Returns what
 * differs, empty when nothing does.
 */
export const object_field_mismatches = (actual: unknown, expected: JsonValue, path = ""): string[] => {
    if (actual === null || typeof actual !== "object") {
        return [`${path || "message"}: expected an object, got ${String(actual)}`];
    }
    const wanted = as_object(expected);
    const listed = new Set(Object.keys(wanted).map((key) => (key.endsWith("_hex") ? key.slice(0, -4) : key)));
    const out: string[] = [];
    for (const [key, value] of Object.entries(actual as Record<string, unknown>)) {
        const here = path === "" ? key : `${path}.${key}`;
        if (path === "" && key === "status") {
            continue;
        }
        if (!listed.has(key)) {
            if (!is_default(value)) {
                out.push(`${here}: unlisted, and not default: ${String(value)}`);
            }
            continue;
        }
        if (Object.prototype.hasOwnProperty.call(wanted, `${key}_hex`)) {
            const hex = wanted[`${key}_hex`];
            if (!(value instanceof Uint8Array) || hex_from_bytes(value) !== hex) {
                out.push(`${here}: ${value instanceof Uint8Array ? hex_from_bytes(value) : String(value)} is not ${String(hex)}`);
            }
            continue;
        }
        const want = wanted[key];
        if (want === null) {
            if (value !== null) {
                out.push(`${here}: present, expected absent`);
            }
        } else if (Array.isArray(want)) {
            if (JSON.stringify(value) !== JSON.stringify(want)) {
                out.push(`${here}: ${JSON.stringify(value)} is not ${JSON.stringify(want)}`);
            }
        } else if (typeof want === "object") {
            out.push(...object_field_mismatches(value, want as JsonValue, here));
        } else if (value !== want) {
            out.push(`${here}: ${String(value)} is not ${JSON.stringify(want)}`);
        }
    }
    for (const key of listed) {
        if (!Object.prototype.hasOwnProperty.call(actual, key)) {
            out.push(`${path === "" ? key : `${path}.${key}`}: listed, but the Console's message has no such field`);
        }
    }
    return out;
};
