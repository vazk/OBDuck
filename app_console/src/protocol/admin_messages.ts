// The bodies of the V1 end-to-end envelopes, package `obduck.admin`: classes 10 and 11.
//
// `docs/14-wire-format.md` § V1 end-to-end envelopes — frozen defines them by field table, and
// those tables are normative. `schema/admin.proto` does not exist yet, so there is no generated
// codec to adapt, and this module encodes them by hand from the tables, in the canonical form
// the section requires: fields in ascending field-number order, once each, default values
// omitted, and a set message field written even when it is empty. The `obduck.ctl` messages
// they nest (`CommandRequest`, `CommandResult`, `StatusReport`) go through the generated codec
// and the wire guard, as everywhere else in this directory.
//
// The decoder is strict where `wire_guard.ts` is strict: a known field with the wrong wire type,
// a `bytes` field longer than its rule's size, a varint out of its field's domain, or a
// truncated field is a decode failure, never a skip. An unknown field is skipped (D-053). A
// receiver decodes any valid encoding and never re-encodes to compare, so a repeated scalar
// takes its last value and a repeated message field merges, as protobuf says.
//
// The Console encodes the Console → target bodies and decodes the target → Console ones. The
// reverse directions are here too, for tests and simulators; the Console never sends one.

import * as ctl from "./generated/control";
import {
    CommandDecodeError,
    decode_command_result,
    encode_command_request_unchecked,
    encode_command_result
} from "./commands";
import type { CommandRequest, CommandResult } from "./commands";
import { report_from_pb, report_to_pb } from "./messages";
import type { StatusReport } from "./messages";
import { inspect } from "./wire_guard";

// --- the field tables ------------------------------------------------------------

/** The fixed sizes the tables' rules give. A decoder refuses a longer field; the semantic
 * checks after it refuse a shorter one where the rule says exactly. */
export const ADMIN_BOUNDS = {
    CHALLENGE_ID: 16,
    BOOT_NONCE: 16,
    TRANSACTION_ID: 16,
    DEVICE_ID: 16,
    MAC: 6,
    PAIR_ROOT: 32,
    SHA256: 32
} as const;

/** `AdminChallenge` (class 10) and `ManagementChallenge` (class 11): the same fields. */
export interface Challenge {
    challenge_id: Uint8Array;
    boot_nonce: Uint8Array;
    project_revision: number;
    uptime_us: number;
    expires_uptime_us: number;
}

/** `RosterEntry`'s fields under their numbers, plus the configuration hash. */
export interface StageMember {
    device_id: Uint8Array;
    factory_mac: Uint8Array;
    role: number;
    pair_root: Uint8Array;
    logical_address: number;
    configuration_sha256: Uint8Array;
}

export type RosterOp = { kind: "stage_member"; stage_member: StageMember } | { kind: "abort_transaction" };

export interface RosterRequest {
    challenge_id: Uint8Array;
    boot_nonce: Uint8Array;
    current_revision: number;
    next_revision: number;
    transaction_id: Uint8Array;
    expires_uptime_us: number;
    /** Null when no oneof member is set, which a target refuses. */
    op: RosterOp | null;
}

export interface RosterResult {
    challenge_id: Uint8Array;
    transaction_id: Uint8Array;
    status: number;
    detail_code: number;
    project_revision: number;
    pending_revision: number;
    already_applied: boolean;
}

export interface RuntimeCommand {
    deadline_uptime_us: number;
    expected_state_revision: number;
    request: CommandRequest;
}

export interface RuntimeResult {
    result: CommandResult | null;
    /** For `GetStatus` only. */
    status: StatusReport | null;
}

export interface InstallManagerPeer {
    hub_device_id: Uint8Array;
    hub_mac: Uint8Array;
    hub_logical_address: number;
    a_to_c_pair_root: Uint8Array;
}

export type ManagementOp = { kind: "install_manager_peer"; install_manager_peer: InstallManagerPeer };

export interface ManagementRequest {
    challenge_id: Uint8Array;
    boot_nonce: Uint8Array;
    current_revision: number;
    next_revision: number;
    transaction_id: Uint8Array;
    base_configuration_sha256: Uint8Array;
    op: ManagementOp | null;
}

export interface ManagementResult {
    challenge_id: Uint8Array;
    transaction_id: Uint8Array;
    status: number;
    detail_code: number;
    project_revision: number;
    already_applied: boolean;
}

/** A body this Console will not read. `field` and `reason` go into a log; nothing branches on them. */
export class AdminDecodeError extends Error {
    readonly field: string;
    readonly reason: string;

    constructor(field: string, reason: string) {
        super(`${field} ${reason}`);
        this.name = "AdminDecodeError";
        this.field = field;
        this.reason = reason;
    }
}

// --- writing ---------------------------------------------------------------------

const WIRE_VARINT = 0;
const WIRE_LENGTH = 2;
const MAX_UINT32 = 0xffffffff;

const require_integer = (value: number, max: number, name: string): void => {
    if (!Number.isInteger(value) || value < 0 || value > max) {
        throw new RangeError(`${name} must be an integer from 0 to ${max}, received ${String(value)}`);
    }
};

/** Appends protobuf fields in the order it is called, which the encoders keep ascending. */
class Writer {
    readonly #parts: number[] = [];

    #varint(value: number): void {
        // Division rather than shifts: a JavaScript shift is a 32-bit operation and a uint64
        // field may carry up to 2^53 here.
        let rest = value;
        while (rest >= 0x80) {
            this.#parts.push((rest % 0x80) | 0x80);
            rest = Math.floor(rest / 0x80);
        }
        this.#parts.push(rest);
    }

    #key(number: number, wire_type: number): void {
        this.#varint(number * 8 + wire_type);
    }

    uint32(number: number, value: number, name: string): this {
        require_integer(value, MAX_UINT32, name);
        if (value !== 0) {
            this.#key(number, WIRE_VARINT);
            this.#varint(value);
        }
        return this;
    }

    uint64(number: number, value: number, name: string): this {
        require_integer(value, Number.MAX_SAFE_INTEGER, name);
        if (value !== 0) {
            this.#key(number, WIRE_VARINT);
            this.#varint(value);
        }
        return this;
    }

    bool(number: number, value: boolean): this {
        if (value) {
            this.#key(number, WIRE_VARINT);
            this.#varint(1);
        }
        return this;
    }

    bytes(number: number, value: Uint8Array): this {
        if (value.length !== 0) {
            this.#key(number, WIRE_LENGTH);
            this.#varint(value.length);
            this.#parts.push(...value);
        }
        return this;
    }

    /** A set message field, written even when its encoding is empty. */
    message(number: number, encoded: Uint8Array): this {
        this.#key(number, WIRE_LENGTH);
        this.#varint(encoded.length);
        this.#parts.push(...encoded);
        return this;
    }

    finish(): Uint8Array {
        return Uint8Array.from(this.#parts);
    }
}

const challenge_writer = (message: Challenge): Writer =>
    new Writer()
        .bytes(1, message.challenge_id)
        .bytes(2, message.boot_nonce)
        .uint32(3, message.project_revision, "project_revision")
        .uint64(4, message.uptime_us, "uptime_us")
        .uint64(5, message.expires_uptime_us, "expires_uptime_us");

const encode_stage_member = (message: StageMember): Uint8Array =>
    new Writer()
        .bytes(1, message.device_id)
        .bytes(2, message.factory_mac)
        .uint32(3, message.role, "StageMember.role")
        .bytes(4, message.pair_root)
        .uint32(5, message.logical_address, "StageMember.logical_address")
        .bytes(6, message.configuration_sha256)
        .finish();

const encode_install_manager_peer = (message: InstallManagerPeer): Uint8Array =>
    new Writer()
        .bytes(1, message.hub_device_id)
        .bytes(2, message.hub_mac)
        .uint32(3, message.hub_logical_address, "InstallManagerPeer.hub_logical_address")
        .bytes(4, message.a_to_c_pair_root)
        .finish();

/** `AdminChallengeRequest {}` and `ManagementChallengeRequest {}` have no fields. */
export const encode_challenge_request = (): Uint8Array => new Uint8Array(0);

export const encode_roster_request = (message: RosterRequest): Uint8Array => {
    const writer = new Writer()
        .bytes(1, message.challenge_id)
        .bytes(2, message.boot_nonce)
        .uint32(3, message.current_revision, "RosterRequest.current_revision")
        .uint32(4, message.next_revision, "RosterRequest.next_revision")
        .bytes(5, message.transaction_id)
        .uint64(6, message.expires_uptime_us, "RosterRequest.expires_uptime_us");
    if (message.op?.kind === "stage_member") {
        writer.message(10, encode_stage_member(message.op.stage_member));
    } else if (message.op?.kind === "abort_transaction") {
        writer.message(11, new Uint8Array(0));
    }
    return writer.finish();
};

/** `request` is the existing `CommandRequest`, unchanged and always written. Its encoding is
 * the one `commands.ts` makes; the checks a Console makes before sending are the caller's. */
export const encode_runtime_command = (message: RuntimeCommand): Uint8Array =>
    new Writer()
        .uint64(1, message.deadline_uptime_us, "RuntimeCommand.deadline_uptime_us")
        .uint32(2, message.expected_state_revision, "RuntimeCommand.expected_state_revision")
        .message(3, encode_command_request_unchecked(message.request))
        .finish();

export const encode_management_request = (message: ManagementRequest): Uint8Array => {
    const writer = new Writer()
        .bytes(1, message.challenge_id)
        .bytes(2, message.boot_nonce)
        .uint32(3, message.current_revision, "ManagementRequest.current_revision")
        .uint32(4, message.next_revision, "ManagementRequest.next_revision")
        .bytes(5, message.transaction_id)
        .bytes(6, message.base_configuration_sha256);
    if (message.op !== null) {
        writer.message(10, encode_install_manager_peer(message.op.install_manager_peer));
    }
    return writer.finish();
};

// The target's side, for tests and simulators.

export const encode_challenge = (message: Challenge): Uint8Array => challenge_writer(message).finish();

export const encode_roster_result = (message: RosterResult): Uint8Array =>
    new Writer()
        .bytes(1, message.challenge_id)
        .bytes(2, message.transaction_id)
        .uint32(3, message.status, "RosterResult.status")
        .uint32(4, message.detail_code, "RosterResult.detail_code")
        .uint32(5, message.project_revision, "RosterResult.project_revision")
        .uint32(6, message.pending_revision, "RosterResult.pending_revision")
        .bool(7, message.already_applied)
        .finish();

export const encode_runtime_result = (message: RuntimeResult): Uint8Array => {
    const writer = new Writer();
    if (message.result !== null) {
        writer.message(1, encode_command_result(message.result));
    }
    if (message.status !== null) {
        writer.message(2, ctl.StatusReport.encode(report_to_pb(message.status)).finish());
    }
    return writer.finish();
};

export const encode_management_result = (message: ManagementResult): Uint8Array =>
    new Writer()
        .bytes(1, message.challenge_id)
        .bytes(2, message.transaction_id)
        .uint32(3, message.status, "ManagementResult.status")
        .uint32(4, message.detail_code, "ManagementResult.detail_code")
        .uint32(5, message.project_revision, "ManagementResult.project_revision")
        .bool(6, message.already_applied)
        .finish();

// --- reading ---------------------------------------------------------------------

type FieldShape = "uint32" | "uint64" | "bool" | "bytes" | "message";

interface FieldRule {
    readonly name: string;
    readonly shape: FieldShape;
    /** For `bytes`: the most it may carry. */
    readonly max_size?: number;
}

type MessageRules = Readonly<Record<number, FieldRule>>;

interface Occurrence {
    readonly order: number;
    readonly value: number | Uint8Array;
}

/** Every occurrence of every known field, in the order they arrived. */
type Fields = Map<number, Occurrence[]>;

const MAX_VARINT_BYTES = 10;

const read_fields = (data: Uint8Array, rules: MessageRules, message: string): Fields => {
    const fail = (reason: string): never => {
        throw new AdminDecodeError(message, reason);
    };
    let offset = 0;
    const varint = (): number => {
        let value = 0;
        let scale = 1;
        for (let count = 1; ; count += 1) {
            if (offset >= data.length) {
                return fail("ends inside a varint");
            }
            const byte = data[offset] as number;
            offset += 1;
            if (count === MAX_VARINT_BYTES && (byte & 0x7f) > 0x01) {
                return fail("has a varint wider than 64 bits");
            }
            value += (byte & 0x7f) * scale;
            if ((byte & 0x80) === 0) {
                return value;
            }
            if (count >= MAX_VARINT_BYTES) {
                return fail("has a varint longer than ten bytes");
            }
            scale *= 0x80;
        }
    };

    const fields: Fields = new Map();
    let order = 0;
    while (offset < data.length) {
        const key = varint();
        const number = Math.floor(key / 8);
        const wire_type = key % 8;
        if (number === 0) {
            fail("has a field numbered 0");
        }
        let value: number | Uint8Array;
        if (wire_type === WIRE_VARINT) {
            value = varint();
        } else if (wire_type === WIRE_LENGTH) {
            const length = varint();
            if (length > data.length - offset) {
                fail(`has a field ${number} that runs past the end`);
            }
            value = data.slice(offset, offset + length);
            offset += length;
        } else if (wire_type === 1) {
            if (data.length - offset < 8) {
                fail("ends inside a fixed64");
            }
            value = 0;
            offset += 8;
        } else if (wire_type === 5) {
            if (data.length - offset < 4) {
                fail("ends inside a fixed32");
            }
            value = 0;
            offset += 4;
        } else {
            return fail(`has wire type ${wire_type}, which is never legal`);
        }

        const rule = rules[number];
        if (rule === undefined) {
            // An unknown field from a newer minor is skipped (D-053).
            continue;
        }
        const wanted = rule.shape === "bytes" || rule.shape === "message" ? WIRE_LENGTH : WIRE_VARINT;
        if (wire_type !== wanted) {
            fail(`${rule.name} arrived with wire type ${wire_type}`);
        }
        if (rule.shape === "uint32" && (value as number) > MAX_UINT32) {
            fail(`${rule.name} does not fit in 32 bits`);
        }
        if (rule.shape === "uint64" && (value as number) > Number.MAX_SAFE_INTEGER) {
            fail(`${rule.name} is above 2^53, which this Console cannot hold exactly`);
        }
        if (rule.shape === "bytes" && rule.max_size !== undefined && (value as Uint8Array).length > rule.max_size) {
            fail(`${rule.name} is longer than ${rule.max_size} bytes`);
        }
        const list = fields.get(number) ?? [];
        list.push({ order, value });
        fields.set(number, list);
        order += 1;
    }
    return fields;
};

const last_number = (fields: Fields, number: number): number => {
    const list = fields.get(number);
    return list === undefined ? 0 : ((list[list.length - 1] as Occurrence).value as number);
};

const last_bytes = (fields: Fields, number: number): Uint8Array => {
    const list = fields.get(number);
    return list === undefined ? new Uint8Array(0) : Uint8Array.from((list[list.length - 1] as Occurrence).value as Uint8Array);
};

/** A message field that arrived several times merges, which is decoding the concatenation. */
const merged_message = (fields: Fields, number: number): Uint8Array | null => {
    const list = fields.get(number);
    if (list === undefined) {
        return null;
    }
    const parts = list.map((entry) => entry.value as Uint8Array);
    const out = new Uint8Array(parts.reduce((total, part) => total + part.length, 0));
    let offset = 0;
    for (const part of parts) {
        out.set(part, offset);
        offset += part.length;
    }
    return out;
};

const CHALLENGE_RULES: MessageRules = {
    1: { name: "challenge_id", shape: "bytes", max_size: ADMIN_BOUNDS.CHALLENGE_ID },
    2: { name: "boot_nonce", shape: "bytes", max_size: ADMIN_BOUNDS.BOOT_NONCE },
    3: { name: "project_revision", shape: "uint32" },
    4: { name: "uptime_us", shape: "uint64" },
    5: { name: "expires_uptime_us", shape: "uint64" }
};

const ROSTER_RESULT_RULES: MessageRules = {
    1: { name: "challenge_id", shape: "bytes", max_size: ADMIN_BOUNDS.CHALLENGE_ID },
    2: { name: "transaction_id", shape: "bytes", max_size: ADMIN_BOUNDS.TRANSACTION_ID },
    3: { name: "status", shape: "uint32" },
    4: { name: "detail_code", shape: "uint32" },
    5: { name: "project_revision", shape: "uint32" },
    6: { name: "pending_revision", shape: "uint32" },
    7: { name: "already_applied", shape: "bool" }
};

const MANAGEMENT_RESULT_RULES: MessageRules = {
    1: { name: "challenge_id", shape: "bytes", max_size: ADMIN_BOUNDS.CHALLENGE_ID },
    2: { name: "transaction_id", shape: "bytes", max_size: ADMIN_BOUNDS.TRANSACTION_ID },
    3: { name: "status", shape: "uint32" },
    4: { name: "detail_code", shape: "uint32" },
    5: { name: "project_revision", shape: "uint32" },
    6: { name: "already_applied", shape: "bool" }
};

const RUNTIME_RESULT_RULES: MessageRules = {
    1: { name: "result", shape: "message" },
    2: { name: "status", shape: "message" }
};

/** `AdminChallenge` or `ManagementChallenge`, or throws `AdminDecodeError`. */
export const decode_challenge = (data: Uint8Array, message = "obduck.admin.AdminChallenge"): Challenge => {
    const fields = read_fields(data, CHALLENGE_RULES, message);
    return {
        challenge_id: last_bytes(fields, 1),
        boot_nonce: last_bytes(fields, 2),
        project_revision: last_number(fields, 3),
        uptime_us: last_number(fields, 4),
        expires_uptime_us: last_number(fields, 5)
    };
};

export const decode_roster_result = (data: Uint8Array): RosterResult => {
    const fields = read_fields(data, ROSTER_RESULT_RULES, "obduck.admin.RosterResult");
    return {
        challenge_id: last_bytes(fields, 1),
        transaction_id: last_bytes(fields, 2),
        status: last_number(fields, 3),
        detail_code: last_number(fields, 4),
        project_revision: last_number(fields, 5),
        pending_revision: last_number(fields, 6),
        already_applied: last_number(fields, 7) !== 0
    };
};

export const decode_management_result = (data: Uint8Array): ManagementResult => {
    const fields = read_fields(data, MANAGEMENT_RESULT_RULES, "obduck.admin.ManagementResult");
    return {
        challenge_id: last_bytes(fields, 1),
        transaction_id: last_bytes(fields, 2),
        status: last_number(fields, 3),
        detail_code: last_number(fields, 4),
        project_revision: last_number(fields, 5),
        already_applied: last_number(fields, 6) !== 0
    };
};

const STATUS_REPORT_MESSAGE = "obduck.ctl.StatusReport";

export const decode_runtime_result = (data: Uint8Array): RuntimeResult => {
    const fields = read_fields(data, RUNTIME_RESULT_RULES, "obduck.admin.RuntimeResult");
    const result_bytes = merged_message(fields, 1);
    const status_bytes = merged_message(fields, 2);
    let result: CommandResult | null = null;
    if (result_bytes !== null) {
        try {
            result = decode_command_result(result_bytes);
        } catch (error) {
            const detail = error instanceof CommandDecodeError ? error.message : String(error);
            throw new AdminDecodeError("obduck.admin.RuntimeResult.result", detail);
        }
    }
    let status: StatusReport | null = null;
    if (status_bytes !== null) {
        const trouble = inspect(status_bytes, STATUS_REPORT_MESSAGE);
        if (trouble !== null) {
            throw new AdminDecodeError(`obduck.admin.RuntimeResult.status.${trouble.field}`, trouble.reason);
        }
        try {
            status = report_from_pb(ctl.StatusReport.decode(status_bytes));
        } catch (error) {
            throw new AdminDecodeError("obduck.admin.RuntimeResult.status", `did not decode: ${String(error)}`);
        }
    }
    return { result, status };
};
