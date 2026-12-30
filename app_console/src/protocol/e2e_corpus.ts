// Reading vector classes 10 and 11 (`admin_envelope_v1.json`, `management_envelope_v1.json`).
//
// Test support, like `vector_corpus.ts`: nothing outside `*.test.ts` imports it. It turns a
// step's `fields` into the messages `admin_messages.ts` encodes, an expected answer into the
// bytes a target would send, and walks a scenario's request steps with what each one needs:
// the request it repeats when it is a replay, and the challenge answer it names.

import {
    as_array,
    as_number,
    as_object,
    boolean_field,
    bytes_from_hex,
    field_of,
    has_field,
    hex_field,
    number_field,
    string_field
} from "./vector_corpus";
import type { JsonValue } from "./vector_corpus";
import type { Command, CommandRequest, CommandResult } from "./commands";
import {
    encode_challenge,
    encode_challenge_request,
    encode_management_request,
    encode_management_result,
    encode_roster_request,
    encode_roster_result,
    encode_runtime_command,
    encode_runtime_result
} from "./admin_messages";
import type {
    Challenge,
    InstallManagerPeer,
    ManagementRequest,
    ManagementResult,
    RosterRequest,
    RosterResult,
    RuntimeCommand,
    RuntimeResult,
    StageMember
} from "./admin_messages";
import type { StatusReport } from "./messages";
import { E2E_MAGIC, E2E_MAJOR, E2E_MINOR, seal_envelope } from "./e2e_envelope";

const bytes_or_empty = (value: JsonValue, key: string): Uint8Array =>
    has_field(value, key) ? hex_field(value, key) : new Uint8Array(0);

const number_or_zero = (value: JsonValue, key: string): number => (has_field(value, key) ? number_field(value, key) : 0);

const boolean_or_false = (value: JsonValue, key: string): boolean => (has_field(value, key) ? boolean_field(value, key) : false);

// --- Console → target bodies ----------------------------------------------------------

export const stage_member_from = (value: JsonValue): StageMember => ({
    device_id: bytes_or_empty(value, "device_id"),
    factory_mac: bytes_or_empty(value, "factory_mac"),
    role: number_or_zero(value, "role"),
    pair_root: bytes_or_empty(value, "pair_root"),
    logical_address: number_or_zero(value, "logical_address"),
    configuration_sha256: bytes_or_empty(value, "configuration_sha256")
});

export const roster_request_from = (fields: JsonValue): RosterRequest => {
    let op: RosterRequest["op"] = null;
    if (has_field(fields, "stage_member")) {
        op = { kind: "stage_member", stage_member: stage_member_from(field_of(fields, "stage_member")) };
    } else if (has_field(fields, "abort_transaction")) {
        op = { kind: "abort_transaction" };
    }
    return {
        challenge_id: bytes_or_empty(fields, "challenge_id"),
        boot_nonce: bytes_or_empty(fields, "boot_nonce"),
        current_revision: number_or_zero(fields, "current_revision"),
        next_revision: number_or_zero(fields, "next_revision"),
        transaction_id: bytes_or_empty(fields, "transaction_id"),
        expires_uptime_us: number_or_zero(fields, "expires_uptime_us"),
        op
    };
};

const command_from = (request: JsonValue): Command | null => {
    if (has_field(request, "get_status")) {
        return { kind: "get_status", args: {} };
    }
    if (has_field(request, "set_streaming")) {
        return { kind: "set_streaming", args: { enabled: boolean_or_false(field_of(request, "set_streaming"), "enabled") } };
    }
    if (has_field(request, "select_telemetry_plan")) {
        return {
            kind: "select_telemetry_plan",
            args: { plan_id: number_or_zero(field_of(request, "select_telemetry_plan"), "plan_id") }
        };
    }
    if (has_field(request, "get_log_status")) {
        return { kind: "get_log_status", args: {} };
    }
    for (const kind of ["start_log", "stop_log", "add_log_marker"]) {
        if (has_field(request, kind)) {
            throw new Error(`the class 10 corpus names ${kind}, which this runner does not read yet`);
        }
    }
    return null;
};

export const command_request_from = (request: JsonValue): CommandRequest => ({
    sender_id: bytes_or_empty(request, "sender_id"),
    request_id: number_or_zero(request, "request_id"),
    project_revision: number_or_zero(request, "project_revision"),
    boot_nonce: bytes_or_empty(request, "boot_nonce"),
    command: command_from(request)
});

export const runtime_command_from = (fields: JsonValue): RuntimeCommand => ({
    deadline_uptime_us: number_or_zero(fields, "deadline_uptime_us"),
    expected_state_revision: number_or_zero(fields, "expected_state_revision"),
    request: command_request_from(field_of(fields, "request"))
});

export const install_manager_peer_from = (value: JsonValue): InstallManagerPeer => ({
    hub_device_id: bytes_or_empty(value, "hub_device_id"),
    hub_mac: bytes_or_empty(value, "hub_mac"),
    hub_logical_address: number_or_zero(value, "hub_logical_address"),
    a_to_c_pair_root: bytes_or_empty(value, "a_to_c_pair_root")
});

export const management_request_from = (fields: JsonValue): ManagementRequest => ({
    challenge_id: bytes_or_empty(fields, "challenge_id"),
    boot_nonce: bytes_or_empty(fields, "boot_nonce"),
    current_revision: number_or_zero(fields, "current_revision"),
    next_revision: number_or_zero(fields, "next_revision"),
    transaction_id: bytes_or_empty(fields, "transaction_id"),
    base_configuration_sha256: bytes_or_empty(fields, "base_configuration_sha256"),
    op: has_field(fields, "install_manager_peer")
        ? { kind: "install_manager_peer", install_manager_peer: install_manager_peer_from(field_of(fields, "install_manager_peer")) }
        : null
});

// --- target → Console bodies ----------------------------------------------------------

export const challenge_from = (fields: JsonValue): Challenge => ({
    challenge_id: bytes_or_empty(fields, "challenge_id"),
    boot_nonce: bytes_or_empty(fields, "boot_nonce"),
    project_revision: number_or_zero(fields, "project_revision"),
    uptime_us: number_or_zero(fields, "uptime_us"),
    expires_uptime_us: number_or_zero(fields, "expires_uptime_us")
});

export const roster_result_from = (fields: JsonValue): RosterResult => ({
    challenge_id: bytes_or_empty(fields, "challenge_id"),
    transaction_id: bytes_or_empty(fields, "transaction_id"),
    status: number_or_zero(fields, "status"),
    detail_code: number_or_zero(fields, "detail_code"),
    project_revision: number_or_zero(fields, "project_revision"),
    pending_revision: number_or_zero(fields, "pending_revision"),
    already_applied: boolean_or_false(fields, "already_applied")
});

export const management_result_from = (fields: JsonValue): ManagementResult => ({
    challenge_id: bytes_or_empty(fields, "challenge_id"),
    transaction_id: bytes_or_empty(fields, "transaction_id"),
    status: number_or_zero(fields, "status"),
    detail_code: number_or_zero(fields, "detail_code"),
    project_revision: number_or_zero(fields, "project_revision"),
    already_applied: boolean_or_false(fields, "already_applied")
});

export const command_result_from = (fields: JsonValue): CommandResult => ({
    request_id: number_or_zero(fields, "request_id"),
    status: number_or_zero(fields, "status"),
    detail_code: number_or_zero(fields, "detail_code"),
    state_revision: number_or_zero(fields, "state_revision"),
    human_detail: ""
});

export const status_report_from = (fields: JsonValue): StatusReport => ({
    project_id: bytes_or_empty(fields, "project_id"),
    hub_device_id: bytes_or_empty(fields, "hub_device_id"),
    project_revision: number_or_zero(fields, "project_revision"),
    state_revision: number_or_zero(fields, "state_revision"),
    boot_nonce: bytes_or_empty(fields, "boot_nonce"),
    can_mode: number_or_zero(fields, "can_mode"),
    streaming: boolean_or_false(fields, "streaming"),
    logging: boolean_or_false(fields, "logging"),
    storage_fault: false,
    configuration_fault: false,
    dictionary_sha256: bytes_or_empty(fields, "dictionary_sha256"),
    last_error: 0,
    fw_version: "",
    uptime_us: number_or_zero(fields, "uptime_us")
});

export const runtime_result_from = (fields: JsonValue): RuntimeResult => ({
    result: has_field(fields, "result") ? command_result_from(field_of(fields, "result")) : null,
    status: has_field(fields, "status") ? status_report_from(field_of(fields, "status")) : null
});

// --- scenarios -------------------------------------------------------------------------

export interface RequestStep {
    scenario: string;
    name: string;
    /** `${scenario}/${name}`, the key the runners' tables use. */
    label: string;
    step: JsonValue;
    envelope: Uint8Array;
    uptime_us: number;
    /** The step whose envelope this one repeats byte for byte, when it is a replay. */
    original: JsonValue | null;
    /** True when the step records how it was built (`body`, `sealed_with`). */
    built: boolean;
}

/** Every request step of `scenarios`, in order, with replays tied to the step they repeat. */
export const request_steps = (scenarios: JsonValue[]): RequestStep[] => {
    const out: RequestStep[] = [];
    for (const scenario of scenarios) {
        const scenario_name = string_field(scenario, "name");
        const seen = new Map<string, JsonValue>();
        for (const step of as_array(field_of(scenario, "steps"))) {
            if (string_field(step, "op") !== "request") {
                continue;
            }
            const envelope_hex = string_field(step, "envelope_hex");
            const built = has_field(step, "body");
            const name = string_field(step, "step");
            out.push({
                scenario: scenario_name,
                name,
                label: `${scenario_name}/${name}`,
                step,
                envelope: bytes_from_hex(envelope_hex),
                uptime_us: number_field(step, "uptime_us"),
                original: built ? null : (seen.get(envelope_hex) ?? null),
                built
            });
            if (built && !seen.has(envelope_hex)) {
                seen.set(envelope_hex, step);
            }
        }
    }
    return out;
};

/** The challenge answers a scenario's steps were sealed with, by challenge ID. */
export const challenges_answered = (scenarios: JsonValue[]): Map<string, Challenge> => {
    const out = new Map<string, Challenge>();
    for (const scenario of scenarios) {
        for (const step of as_array(field_of(scenario, "steps"))) {
            if (string_field(step, "op") !== "request" || !has_field(step, "expect")) {
                continue;
            }
            const expect = field_of(step, "expect");
            if (!has_field(expect, "answer") || string_field(expect, "answer") !== "sealed") {
                continue;
            }
            const body = field_of(expect, "body");
            if (has_field(body, "uptime_us") && has_field(body, "expires_uptime_us")) {
                out.set(`${string_field(scenario, "name")}/${string_field(body, "challenge_id")}`, challenge_from(body));
            }
        }
    }
    return out;
};

/** A name from `constants.status_codes` or `detail_codes` as its number. */
export const code_of = (codes: JsonValue, name: string): number => as_number(field_of(as_object(codes), name));

// --- bodies by message name ----------------------------------------------------------------

/** Encodes a step's `body.fields` as the message `body.message` names. */
export const encode_body_from = (body: JsonValue): Uint8Array => {
    const message = string_field(body, "message");
    const fields = field_of(body, "fields");
    switch (message) {
        case "obduck.admin.AdminChallengeRequest":
        case "obduck.admin.ManagementChallengeRequest":
            return encode_challenge_request();
        case "obduck.admin.RosterRequest":
            return encode_roster_request(roster_request_from(fields));
        case "obduck.admin.RuntimeCommand":
            return encode_runtime_command(runtime_command_from(fields));
        case "obduck.admin.ManagementRequest":
            return encode_management_request(management_request_from(fields));
        case "obduck.admin.AdminChallenge":
        case "obduck.admin.ManagementChallenge":
            return encode_challenge(challenge_from(fields));
        case "obduck.admin.RosterResult":
            return encode_roster_result(roster_result_from(fields));
        case "obduck.admin.RuntimeResult":
            return encode_runtime_result(runtime_result_from(fields));
        case "obduck.admin.ManagementResult":
            return encode_management_result(management_result_from(fields));
        default:
            // "(not protobuf)": the step's bytes are deliberately not a message.
            return hex_field(body, "body_hex");
    }
};

/** Encodes an expected sealed answer's `body` for the purpose and answer kind it names. */
export const encode_answer_from = (purpose: number, kind: number, fields: JsonValue): Uint8Array => {
    if (purpose === 2) {
        return encode_runtime_result(runtime_result_from(fields));
    }
    if (kind === 2) {
        return encode_challenge(challenge_from(fields));
    }
    return purpose === 1
        ? encode_roster_result(roster_result_from(fields))
        : encode_management_result(management_result_from(fields));
};

const hex_of = (bytes: Uint8Array): string => Array.from(bytes, (value) => value.toString(16).padStart(2, "0")).join("");

/**
 * Where a decoded message disagrees with a step's `fields`: every expected field must be there
 * with its value, a hex string standing for bytes. Fields the vector leaves out are not checked.
 */
export const field_mismatches = (actual: unknown, expected: JsonValue, path = ""): string[] => {
    const out: string[] = [];
    for (const [key, want] of Object.entries(as_object(expected))) {
        const here = path === "" ? key : `${path}.${key}`;
        const got = (actual as Record<string, unknown> | null)?.[key];
        if (want !== null && typeof want === "object" && !Array.isArray(want)) {
            out.push(...field_mismatches(got ?? null, want, here));
        } else if (typeof want === "string") {
            if (!(got instanceof Uint8Array) || hex_of(got) !== want) {
                out.push(`${here}: want ${want}, got ${got instanceof Uint8Array ? hex_of(got) : String(got)}`);
            }
        } else if (got !== want) {
            out.push(`${here}: want ${String(want)}, got ${String(got)}`);
        }
    }
    return out;
};

export type HeaderChange = "project_id" | "target_id" | "major";

/**
 * Re-seals a step that records how it was built: its body from `fields`, its header from the
 * step and the fixture, under `key`, then its recorded tampering. `changes` names header fields
 * the step changed without recording them; each is taken from the step's bytes and must differ
 * from the canonical value, so a stale list fails. The tag covers the header, so everything
 * else still has to come out exactly.
 */
export const reseal_step = (
    entry: RequestStep,
    key: Uint8Array,
    project_id: Uint8Array,
    target_id: Uint8Array,
    changes: readonly HeaderChange[]
): Uint8Array => {
    const step = entry.step;
    const header = {
        magic: E2E_MAGIC,
        major: E2E_MAJOR,
        minor: E2E_MINOR,
        purpose: number_field(step, "purpose"),
        direction: number_field(step, "direction"),
        kind: number_field(step, "kind"),
        project_id,
        target_id,
        nonce: hex_field(step, "nonce_hex")
    };
    for (const change of changes) {
        if (change === "major") {
            if (entry.envelope[1] === E2E_MAJOR) {
                throw new Error(`${entry.label} is listed as changing major, and does not`);
            }
            header.major = entry.envelope[1] as number;
            continue;
        }
        const at = change === "project_id" ? 8 : 24;
        const value = entry.envelope.slice(at, at + 16);
        if (hex_of(value) === hex_of(header[change])) {
            throw new Error(`${entry.label} is listed as changing ${change}, and does not`);
        }
        header[change] = value;
    }
    const sealed = seal_envelope(header, key, encode_body_from(field_of(step, "body")));
    if (has_field(step, "tampered_offset")) {
        const at = number_field(step, "tampered_offset");
        sealed[at] = (sealed[at] as number) ^ number_field(step, "tampered_xor");
    }
    return sealed;
};
