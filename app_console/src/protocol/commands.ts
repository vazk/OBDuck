// `ExecuteCommand`, the Console's end: the command it builds and the answer it reads.
//
// `docs/17-mvp-usb-protocol.md` § Live telemetry and commands is normative. The request
// payload is the shared `obduck.ctl.CommandRequest` from `schema/control.proto`; the response
// is `obduck.usb.ExecuteCommandResponse`, the preamble every response carries, the shared
// `CommandResult`, and for a `GetStatus` that succeeded the `StatusReport` (D-082, D-083).
// `schema/testvectors/command_authority_v1.json`, wire-format class 9, pins both ends.
//
// Three things here are rules, not conveniences:
//
//   - **The builder refuses what a Console may not send.** A `sender_id` or `boot_nonce`
//     that is not exactly 16 bytes, a zero request ID, no command, and the all-zero wildcard
//     nonce on anything but `GetStatus` (docs/14: "No other command accepts the zero/wildcard
//     value"). Also a `sender_id` that is not this Console's own, and a payload request ID
//     that is not the header's: docs/17 has the direct Console send "its Console ID as
//     `sender_id`" (D-084 (4)), and makes the payload's request ID equal the header's so one
//     operation has one idempotency identity. The Hub refuses all of these too; refusing here
//     means the Console never asks.
//   - **The decoder runs the wire guard first.** Like every decoder in `messages.ts`, it walks
//     the payload with `wire_guard.inspect()` before ts-proto sees it, so a known field with
//     the wrong wire type, an over-bound field or a malformed varint is refused rather than
//     skipped or truncated. Deleting that call is not a type error.
//   - **The boot nonce is learned, never guessed.** `BootNonceTracker` learns it from a
//     `GetStatus` report that succeeded and forgets it when a command that carried it is
//     refused `WRONG_STATE` with detail `NONE`. D-083 gives a stale nonce and a stale project
//     revision that same answer, so the tracker does not try to tell them apart; a
//     `WRONG_STATE` with any other detail (`HELLO_REQUIRED` at step 1, or the log commands'
//     `NOT_IMPLEMENTED_IN_THIS_BUILD` from a command that ran) says nothing about the nonce.
//
// Logic never branches on `human_detail`.

import * as ctl from "./generated/control";
import * as pb from "./generated/usb";
import { report_from_pb, report_to_pb, status_or_default, status_to_pb, wire_uint32 } from "./messages";
import type { ResponseStatus, StatusReport } from "./messages";
import { BOUNDS, DETAIL_CODE, STATUS_CODE } from "./usb_constants";
import { inspect } from "./wire_guard";

// --- shapes ------------------------------------------------------------------

export type EmptyArgs = Record<string, never>;

/**
 * One command of the MVP operation set. `kind` names the `CommandRequest.command` oneof
 * member and `args` holds that member's fields under their `.proto` names.
 */
export type Command =
    | { kind: "get_status"; args: EmptyArgs }
    | { kind: "set_streaming"; args: { enabled: boolean } }
    | { kind: "select_telemetry_plan"; args: { plan_id: number } }
    | { kind: "start_log"; args: { plan_id: number; label: string } }
    | { kind: "stop_log"; args: EmptyArgs }
    | { kind: "add_log_marker"; args: { kind: number } }
    | { kind: "get_log_status"; args: EmptyArgs };

export type CommandKind = Command["kind"];

/** In field-number order, 10 to 16. */
export const COMMAND_KINDS: readonly CommandKind[] = [
    "get_status",
    "set_streaming",
    "select_telemetry_plan",
    "start_log",
    "stop_log",
    "add_log_marker",
    "get_log_status"
];

/** `obduck.ctl.CommandRequest`. `command` is null when no oneof member is set. */
export interface CommandRequest {
    sender_id: Uint8Array;
    request_id: number;
    project_revision: number;
    boot_nonce: Uint8Array;
    command: Command | null;
}

/** What the builder checks a command against besides its own fields. */
export interface CommandContext {
    /** The enclosing USB header's request ID. docs/17: the payload's MUST equal it. */
    header_request_id: number;
    /** This Console's own `sender_id`, its Console ID (D-084 (4), docs/17). */
    console_sender_id: Uint8Array;
}

/** Why the builder refused. Stable names, so a caller and a test can tell the reasons apart. */
export const COMMAND_REFUSAL = {
    REQUEST_ID_INVALID: "request_id_invalid",
    REQUEST_ID_NOT_THE_HEADERS: "request_id_not_the_headers",
    NO_COMMAND: "no_command",
    SENDER_ID_LENGTH: "sender_id_length",
    BOOT_NONCE_LENGTH: "boot_nonce_length",
    SENDER_NOT_THIS_CONSOLE: "sender_not_this_console",
    WILDCARD_NONCE: "wildcard_nonce",
    OUT_OF_DOMAIN: "out_of_domain"
} as const;

export type CommandRefusalValue = (typeof COMMAND_REFUSAL)[keyof typeof COMMAND_REFUSAL];

export type CommandBuild =
    | { ok: true; payload: Uint8Array }
    | { ok: false; refusal: CommandRefusalValue; reason: string };

/** `obduck.ctl.CommandResult`. */
export interface CommandResult {
    request_id: number;
    status: number;
    detail_code: number;
    state_revision: number;
    human_detail: string;
}

/** `obduck.usb.ExecuteCommandResponse`. */
export interface ExecuteCommandResponse {
    /** An omitted preamble is the default one, OK, as for every response type. */
    status: ResponseStatus;
    /** Null when the Hub refused at docs/17's step 1, before it read the payload (D-083). */
    result: CommandResult | null;
    /** Present only for a `GetStatus` that succeeded (D-083). */
    report: StatusReport | null;
}

/**
 * An `ExecuteCommandResponse` this Console will not read. `field` and `reason` come from the
 * wire guard's refusal and go into a log; nothing branches on them.
 */
export class CommandDecodeError extends Error {
    readonly field: string;
    readonly reason: string;

    constructor(field: string, reason: string) {
        super(`${field} ${reason}`);
        this.name = "CommandDecodeError";
        this.field = field;
        this.reason = reason;
    }
}

// --- the wildcard --------------------------------------------------------------

/** Sixteen zero bytes: `GetStatus`'s bootstrap nonce. A fresh array, so no caller can change
 * what the wildcard is by filling one. */
export const wildcard_boot_nonce = (): Uint8Array => new Uint8Array(BOUNDS.BOOT_NONCE);

/** Exactly sixteen zero bytes. A shorter run of zeros is not the wildcard, it is malformed. */
export const is_wildcard_nonce = (nonce: Uint8Array): boolean =>
    nonce.length === BOUNDS.BOOT_NONCE && nonce.every((value) => value === 0);

const same_bytes = (left: Uint8Array, right: Uint8Array): boolean =>
    left.length === right.length && left.every((value, index) => value === right[index]);

const MAX_UINT32 = 0xffffffff;

const is_uint32 = (value: number): boolean =>
    Number.isInteger(value) && value >= 0 && value <= MAX_UINT32;

// --- building ------------------------------------------------------------------

const refuse = (refusal: CommandRefusalValue, reason: string): CommandBuild => ({
    ok: false,
    refusal,
    reason
});

/** The command's own integers. `BinaryWriter.uint32(-1)` writes 0xffffffff without a word. */
const integers_of = (command: Command): [string, number][] => {
    switch (command.kind) {
        case "select_telemetry_plan":
            return [["select_telemetry_plan.plan_id", command.args.plan_id]];
        case "start_log":
            return [["start_log.plan_id", command.args.plan_id]];
        case "add_log_marker":
            return [["add_log_marker.kind", command.args.kind]];
        default:
            return [];
    }
};

const command_to_pb = (message: CommandRequest, command: Command): ctl.CommandRequest => {
    const fields: ctl.CommandRequest = {
        sender_id: message.sender_id,
        request_id: message.request_id,
        project_revision: message.project_revision,
        boot_nonce: message.boot_nonce
    };
    switch (command.kind) {
        case "get_status":
            return { ...fields, get_status: {} };
        case "set_streaming":
            return { ...fields, set_streaming: { enabled: command.args.enabled } };
        case "select_telemetry_plan":
            return { ...fields, select_telemetry_plan: { plan_id: command.args.plan_id } };
        case "start_log":
            return {
                ...fields,
                start_log: { plan_id: command.args.plan_id, label: command.args.label }
            };
        case "stop_log":
            return { ...fields, stop_log: {} };
        case "add_log_marker":
            return { ...fields, add_log_marker: { kind: command.args.kind as ctl.LogMarkerKind } };
        case "get_log_status":
            return { ...fields, get_log_status: {} };
    }
};

/**
 * The `CommandRequest`'s bytes exactly as given, with none of the refusals below. Only for a
 * caller that has made its own checks, or that reproduces a vector's deliberately malformed
 * request; `build_command_request` is the Console's builder.
 */
export const encode_command_request_unchecked = (message: CommandRequest): Uint8Array => {
    const fields: ctl.CommandRequest = {
        sender_id: message.sender_id,
        request_id: message.request_id,
        project_revision: message.project_revision,
        boot_nonce: message.boot_nonce
    };
    const encoded = message.command === null ? fields : command_to_pb(message, message.command);
    return ctl.CommandRequest.encode(encoded).finish();
};

/**
 * Builds the `CommandRequest` payload, or says why this Console may not send it.
 *
 * Refusal is a value, not an exception: a command the operator composed against a nonce the
 * Console does not hold is an ordinary outcome. The checks run in docs/17's order where it
 * gives one, and the encoded bytes then go through the wire guard, so nothing leaves that the
 * firmware's nanopb bounds would refuse (a log label over 32 characters, for one).
 */
export const build_command_request = (
    message: CommandRequest,
    context: CommandContext
): CommandBuild => {
    if (!is_uint32(message.request_id) || message.request_id === 0) {
        return refuse(
            COMMAND_REFUSAL.REQUEST_ID_INVALID,
            `request_id must be a nonzero uint32, received ${String(message.request_id)}`
        );
    }
    if (message.request_id !== context.header_request_id) {
        return refuse(
            COMMAND_REFUSAL.REQUEST_ID_NOT_THE_HEADERS,
            "the payload's request_id must be the header's: one operation, one identity"
        );
    }
    const command = message.command;
    if (command === null) {
        return refuse(COMMAND_REFUSAL.NO_COMMAND, "a CommandRequest with no command is refused, never a no-op");
    }
    if (message.sender_id.length !== BOUNDS.DEVICE_ID) {
        return refuse(
            COMMAND_REFUSAL.SENDER_ID_LENGTH,
            `sender_id must be 16 bytes, never padded; received ${String(message.sender_id.length)}`
        );
    }
    if (message.boot_nonce.length !== BOUNDS.BOOT_NONCE) {
        return refuse(
            COMMAND_REFUSAL.BOOT_NONCE_LENGTH,
            `boot_nonce must be 16 bytes, never padded; received ${String(message.boot_nonce.length)}`
        );
    }
    if (!same_bytes(message.sender_id, context.console_sender_id)) {
        return refuse(
            COMMAND_REFUSAL.SENDER_NOT_THIS_CONSOLE,
            "sender_id must be this Console's own provisioned identity"
        );
    }
    if (is_wildcard_nonce(message.boot_nonce) && command.kind !== "get_status") {
        return refuse(
            COMMAND_REFUSAL.WILDCARD_NONCE,
            `only GetStatus may carry the zero nonce; ${command.kind} needs the Hub's current one`
        );
    }
    const integers: [string, number][] = [
        ["project_revision", message.project_revision],
        ...integers_of(command)
    ];
    for (const [field, value] of integers) {
        if (!is_uint32(value)) {
            return refuse(COMMAND_REFUSAL.OUT_OF_DOMAIN, `${field} must be a uint32, received ${String(value)}`);
        }
    }

    const payload = encode_command_request_unchecked(message);
    const trouble = inspect(payload, "obduck.ctl.CommandRequest");
    if (trouble !== null) {
        return refuse(COMMAND_REFUSAL.OUT_OF_DOMAIN, `${trouble.field} ${trouble.reason}`);
    }
    return { ok: true, payload };
};

// --- the answer ----------------------------------------------------------------

const result_to_pb = (message: CommandResult): ctl.CommandResult => ({
    request_id: message.request_id,
    status: message.status as ctl.StatusCode,
    detail_code: message.detail_code,
    state_revision: message.state_revision,
    human_detail: message.human_detail
});

/** `status` is an enum, which ts-proto reads as `int32`; `wire_uint32` gives back the value
 * on the wire, as `messages.ts` does for the preamble and the report. */
const result_from_pb = (message: ctl.CommandResult): CommandResult => ({
    request_id: message.request_id,
    status: wire_uint32(message.status),
    detail_code: message.detail_code,
    state_revision: message.state_revision,
    human_detail: message.human_detail
});

const require_result_integers = (result: CommandResult): void => {
    for (const value of [result.request_id, result.status, result.detail_code, result.state_revision]) {
        if (!is_uint32(value)) {
            throw new RangeError(`CommandResult carries ${String(value)}, which is not a uint32`);
        }
    }
};

/** A bare `CommandResult`: a target's side, for tests and simulators. */
export const encode_command_result = (result: CommandResult): Uint8Array => {
    require_result_integers(result);
    return ctl.CommandResult.encode(result_to_pb(result)).finish();
};

const RESULT_MESSAGE = "obduck.ctl.CommandResult";

/**
 * Reads a bare `CommandResult`, as the V1 radio carries a refusal made before an envelope
 * opens (`CtlEnvelope` type 4) and as `RuntimeResult` nests one, or throws
 * `CommandDecodeError`. The wire guard runs first, as for every decoder here.
 */
export const decode_command_result = (data: Uint8Array): CommandResult => {
    const trouble = inspect(data, RESULT_MESSAGE);
    if (trouble !== null) {
        throw new CommandDecodeError(trouble.field, trouble.reason);
    }
    try {
        return result_from_pb(ctl.CommandResult.decode(data));
    } catch (error) {
        throw new CommandDecodeError(RESULT_MESSAGE, `did not decode: ${String(error)}`);
    }
};

/** The Hub's side of the exchange, for tests and simulators: the Console never sends one. */
export const encode_execute_command_response = (message: ExecuteCommandResponse): Uint8Array => {
    if (message.result !== null) {
        require_result_integers(message.result);
    }
    return pb.ExecuteCommandResponse.encode({
        status: status_to_pb(message.status),
        result: message.result === null ? undefined : result_to_pb(message.result),
        report: message.report === null ? undefined : report_to_pb(message.report)
    }).finish();
};

const RESPONSE_MESSAGE = "obduck.usb.ExecuteCommandResponse";

/**
 * Reads an `ExecuteCommandResponse`, or throws `CommandDecodeError`. Nothing else escapes:
 * the generated decoder's own failures (a `uint64` no JavaScript number holds exactly, for
 * one) are re-thrown as the typed error.
 */
export const decode_execute_command_response = (data: Uint8Array): ExecuteCommandResponse => {
    const trouble = inspect(data, RESPONSE_MESSAGE);
    if (trouble !== null) {
        throw new CommandDecodeError(trouble.field, trouble.reason);
    }
    let message: pb.ExecuteCommandResponse;
    try {
        message = pb.ExecuteCommandResponse.decode(data);
    } catch (error) {
        throw new CommandDecodeError(RESPONSE_MESSAGE, `did not decode: ${String(error)}`);
    }
    return {
        status: status_or_default(message.status),
        result: message.result === undefined ? null : result_from_pb(message.result),
        report: message.report === undefined ? null : report_from_pb(message.report)
    };
};

// --- the boot nonce ------------------------------------------------------------

/**
 * The Hub's current boot nonce, as far as this Console knows it.
 *
 * Two transitions and nothing else. A `GetStatus` that succeeded and carries a report names
 * the current boot, whether it came as product `GetStatus` or inside `ExecuteCommand`. A
 * command refused `WRONG_STATE` with detail `NONE` while carrying the nonce held here may have
 * named a boot that has ended, and D-083 gives that the same answer as a stale project
 * revision, so the nonce is forgotten and the next `GetStatus` goes out with the wildcard.
 * D-083 gives every refusal of docs/17's steps 3 to 5 detail `NONE`, so a `WRONG_STATE` with
 * another detail was decided elsewhere: before the payload was read (`HELLO_REQUIRED`), or by
 * a command that passed the nonce check and ran (the log commands' `WRONG_STATE` until there is
 * storage). Neither says the nonce is stale, and forgetting it would cost a needless bootstrap. A reconnect is not
 * a transition: docs/17 lets a command be retried across one inside the same Hub boot, and a
 * Hub that did reboot says so the first time the old nonce reaches it.
 */
export class BootNonceTracker {
    #known: Uint8Array | null = null;

    /** A copy, so a caller cannot change what the tracker holds. */
    get known(): Uint8Array | null {
        return this.#known === null ? null : Uint8Array.from(this.#known);
    }

    on_status_report(status: ResponseStatus, report: StatusReport | null): void {
        if (status.status !== STATUS_CODE.OK || report === null) {
            return;
        }
        // A Hub's nonce is 16 random bytes and never the wildcard. A report naming anything
        // else teaches nothing, and the nonce already held stays until a refusal clears it.
        if (report.boot_nonce.length !== BOUNDS.BOOT_NONCE || is_wildcard_nonce(report.boot_nonce)) {
            return;
        }
        this.#known = Uint8Array.from(report.boot_nonce);
    }

    on_command_answer(sent_nonce: Uint8Array, status: ResponseStatus): void {
        if (
            status.status === STATUS_CODE.WRONG_STATE &&
            status.detail_code === DETAIL_CODE.NONE &&
            this.#known !== null &&
            same_bytes(sent_nonce, this.#known)
        ) {
            this.#known = null;
        }
    }
}
