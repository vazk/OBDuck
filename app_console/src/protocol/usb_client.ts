// The Console's client for the MVP USB product protocol.
//
// It owns request identity, the `Hello` negotiation gate, the outbound authority guard, the
// routing of responses and events, and the Hub's boot nonce as `ExecuteCommand` needs it
// (`commands.ts`). It owns no I/O: bytes arrive through `consume()` and
// leave as `Uint8Array` records the caller writes. That is what makes it testable without a
// serial port, and it is the same separation `src/serial/` keeps on the other side — that
// module reports what the OS says is attached and never decides that a port is a Hub.
//
// Probing is why this shape matters on macOS. `docs/17-mvp-usb-protocol.md` says interface
// descriptors must name the functions "so the Console does not guess from serial-port order",
// but `node-serialport` exposes no interface number or name on macOS, so the Console cannot
// read them. It identifies an interface by opening it, sending the harmless SLCAN
// version query first (`src/serial/slcan_identification.ts`), and sending `Hello` only to an
// interface that did not answer as SLCAN, in the probe order `src/serial/port_discovery.ts`
// provides. A Hello record begins with the LAWICEL open-channel character, so it is never the
// first thing sent into an unidentified port. See the G2 section of
// `rollout/MVP-PLAN-implementation-notes.md`.

import { guard_outbound_request, mutates_hub_state, TRANSPORT_ORIGIN } from "./authority";
import type { TransportOriginValue } from "./authority";
import { encode_record, make_header, RECORD_ERROR, RecordReader } from "./framing";
import type { UsbHeader } from "./framing";
import {
    decode_get_status_response,
    decode_hello_response,
    decode_response_preamble,
    decode_telemetry_event
} from "./messages";
import type { HelloResponse, ProtocolRange, ResponseStatus, TelemetryEvent } from "./messages";
import {
    BootNonceTracker,
    build_command_request,
    CommandDecodeError,
    decode_execute_command_response,
    wildcard_boot_nonce
} from "./commands";
import type { Command, CommandKind, ExecuteCommandResponse } from "./commands";
import { TelemetrySink } from "./telemetry_sink";
import {
    FLAG_EVENT,
    FLAG_REQUEST,
    FLAG_RESPONSE,
    MAX_PAYLOAD_SIZE,
    MESSAGE_TYPE,
    PROTOCOL_MAJOR,
    PROTOCOL_MINOR,
    STATUS_CODE
} from "./usb_constants";

export interface OutboundAccepted {
    ok: true;
    request_id: number;
    record: Uint8Array;
}

export interface OutboundRefused {
    ok: false;
    detail_code: number;
    reason: string;
}

export type OutboundRequest = OutboundAccepted | OutboundRefused;

export interface ResponseArrival {
    kind: "response";
    message_type: number;
    request_id: number;
    status: ResponseStatus | null;
    /** `ExecuteCommand` only: the decoded answer, or null when it did not decode or its
     * `CommandResult` names another request ID than the header. */
    command: ExecuteCommandResponse | null;
    payload: Uint8Array;
}

export interface EventArrival {
    kind: "event";
    message_type: number;
    payload: Uint8Array;
    telemetry: TelemetryEvent | null;
}

export interface DiscardArrival {
    kind: "discarded";
    reason: string;
    error: string;
}

/**
 * A device speaking a product-protocol major this Console does not implement.
 *
 * The record envelope is bootstrap-stable across majors precisely so this can be reported
 * rather than looking like a broken cable. No payload is decoded: under another major the
 * payload schema is not this one.
 */
export interface VersionMismatchArrival {
    kind: "version_mismatch";
    device_major: number;
    device_minor: number;
}

export type ClientArrival =
    | ResponseArrival
    | EventArrival
    | DiscardArrival
    | VersionMismatchArrival;

/** What an `ExecuteCommand` carried that its answer is read against. */
interface SentCommand {
    kind: CommandKind;
    boot_nonce: Uint8Array;
}

interface PendingRequest {
    message_type: number;
    payload: Uint8Array;
    record: Uint8Array;
    started_at_ms: number;
    /** `ExecuteCommand` only. */
    command: SentCommand | null;
}

export interface UsbClientOptions {
    origin: TransportOriginValue;
    /** Returns a 32-bit unsigned integer. D-064: request ids are random, so a restarted
     * Console never resumes the sequence of a previous process inside one Hub boot.
     * Injectable so a test is deterministic; the default is the platform CSPRNG. */
    random_request_id: () => number;
    /** Monotonic milliseconds. The client owns no timer: the caller asks `expire_requests()`
     * what has outlived `request_timeout_ms`. Injectable so a test controls time. */
    now_ms: () => number;
    /** How long a request may stay unanswered before `expire_requests()` abandons it. */
    request_timeout_ms: number;
    /** The `sender_id` of every `ExecuteCommand`. docs/17: "The direct Console uses its
     * Console ID as `sender_id`" (D-084 (4)). Null until the Console holds one, and
     * `begin_execute_command()` refuses while it is. */
    sender_id: Uint8Array | null;
}

/** One `ExecuteCommand` as the caller composes it. The client adds the sender, the request
 * id and, unless told otherwise, the boot nonce. */
export interface CommandDraft {
    /** The project revision the operator composed the command against. Not filled in from
     * the Hub's report: docs/17 step 5 exists to refuse a command composed against another. */
    project_revision: number;
    command: Command | null;
    /** Omitted: the nonce this client learned, or for `GetStatus` the wildcard when it has
     * learned none. A mutation is refused rather than sent with a guess. */
    boot_nonce?: Uint8Array;
}

/** Whether a device's advertised range includes the major this Console speaks. The minor is
 * deliberately not consulted: D-053 makes a minor difference never a reason to refuse. */
const range_covers_this_console = (range: ProtocolRange | null): boolean =>
    range !== null && range.min_major <= PROTOCOL_MAJOR && PROTOCOL_MAJOR <= range.max_major;

const DEFAULT_OPTIONS: UsbClientOptions = {
    origin: TRANSPORT_ORIGIN.LOCAL_USB,
    random_request_id: () => globalThis.crypto.getRandomValues(new Uint32Array(1))[0] ?? 0,
    now_ms: () => Date.now(),
    request_timeout_ms: 2000,
    sender_id: null
};

/** How many draws a request id may take before the source is declared broken. A source that
 * keeps returning zero or a pending id is a bug, not something to spin on. */
const MAX_REQUEST_ID_DRAWS = 64;

export class UsbClient {
    private readonly reader = new RecordReader();
    private readonly pending = new Map<number, PendingRequest>();
    // State-changing requests a reconnect cut off. docs/17 lets them be retried with the
    // same id and bytes inside the same Hub boot, so they are kept rather than forgotten.
    private readonly interrupted = new Map<number, PendingRequest>();
    private readonly options: UsbClientOptions;
    private negotiated: HelloResponse | null = null;
    private readonly nonce = new BootNonceTracker();

    readonly telemetry = new TelemetrySink();

    constructor(options: Partial<UsbClientOptions> = {}) {
        this.options = { ...DEFAULT_OPTIONS, ...options };
    }

    get hello_completed(): boolean {
        return this.negotiated !== null;
    }

    get device(): HelloResponse | null {
        return this.negotiated;
    }

    /** The Hub's boot nonce as this client last learned it, or null. A copy. */
    get boot_nonce(): Uint8Array | null {
        return this.nonce.known;
    }

    /**
     * Builds one request record.
     *
     * Refuses before a byte is written when the type may not travel on this transport, when
     * the payload is oversized, or when a state-changing request is attempted before `Hello`
     * negotiation has finished — the last of which the device would refuse anyway, so
     * refusing here turns a round trip into an immediate, explainable error.
     *
     * `ExecuteCommand` is refused here: its payload carries a request id of its own, which must
     * be the header's, so only `begin_execute_command()` may build it.
     */
    begin_request(message_type: number, payload: Uint8Array): OutboundRequest {
        const refused = this.admit(message_type, payload.length);
        if (refused !== null) {
            return refused;
        }
        if (message_type === MESSAGE_TYPE.EXECUTE_COMMAND) {
            return {
                ok: false,
                detail_code: 0,
                reason: "ExecuteCommand is built by begin_execute_command(), which writes one request id into both the header and the payload"
            };
        }
        return this.send(message_type, this.take_request_id(), payload, null);
    }

    /**
     * Builds one `ExecuteCommand` record (docs/17 § Live telemetry and commands).
     *
     * One request id, drawn like every other, goes into the header and into the payload. The
     * sender is this Console's configured identity. The boot nonce is the draft's, or the one
     * this client learned, or the wildcard, which `build_command_request()` accepts only on
     * `GetStatus`. Every refusal happens before a byte is written, and a retry is
     * `retry_request()`, which returns these bytes again.
     */
    begin_execute_command(draft: CommandDraft): OutboundRequest {
        const refused = this.admit(MESSAGE_TYPE.EXECUTE_COMMAND, 0);
        if (refused !== null) {
            return refused;
        }
        const sender_id = this.options.sender_id;
        if (sender_id === null) {
            return {
                ok: false,
                detail_code: 0,
                reason: "no sender_id is configured: the direct Console sends its Console ID"
            };
        }
        const boot_nonce = draft.boot_nonce ?? this.nonce.known ?? wildcard_boot_nonce();
        const request_id = this.take_request_id();
        const built = build_command_request(
            {
                sender_id,
                request_id,
                project_revision: draft.project_revision,
                boot_nonce,
                command: draft.command
            },
            { header_request_id: request_id, console_sender_id: sender_id }
        );
        if (!built.ok || draft.command === null) {
            return {
                ok: false,
                detail_code: 0,
                reason: built.ok ? "no command" : `${built.refusal}: ${built.reason}`
            };
        }
        return this.send(MESSAGE_TYPE.EXECUTE_COMMAND, request_id, built.payload, {
            kind: draft.command.kind,
            boot_nonce: Uint8Array.from(boot_nonce)
        });
    }

    /**
     * Rebuilds a request that has not been answered.
     *
     * The specification requires a retry to use the same request id and an identical payload,
     * so this returns the recorded bytes rather than re-encoding from fields that may have
     * been touched since.
     */
    retry_request(request_id: number): Uint8Array | null {
        const pending = this.pending.get(request_id);
        if (pending !== undefined) {
            return pending.record;
        }
        // A request a reconnect interrupted comes back only once the new connection has
        // negotiated, so it is provably the same major, and only within the pipelining cap.
        const interrupted = this.interrupted.get(request_id);
        if (
            interrupted === undefined ||
            !this.hello_completed ||
            this.pending.size >= this.pipelining_cap()
        ) {
            return null;
        }
        this.interrupted.delete(request_id);
        this.pending.set(request_id, { ...interrupted, started_at_ms: this.options.now_ms() });
        return interrupted.record;
    }

    /** Abandons a request the caller has given up on. A timeout is a Console-side outcome,
     * not a fabricated device response, so nothing here invents a status. */
    abandon_request(request_id: number): void {
        this.pending.delete(request_id);
        this.interrupted.delete(request_id);
    }

    /**
     * Abandons every pending request that has outlived `request_timeout_ms` and returns
     * their ids, oldest first. The caller drives this from its own clock; a late answer to
     * an expired request is then an unsolicited response and is dropped.
     */
    expire_requests(): number[] {
        const now = this.options.now_ms();
        const expired: number[] = [];
        for (const [request_id, pending] of this.pending) {
            if (now - pending.started_at_ms >= this.options.request_timeout_ms) {
                expired.push(request_id);
            }
        }
        for (const request_id of expired) {
            this.pending.delete(request_id);
        }
        return expired;
    }

    get pending_count(): number {
        return this.pending.size;
    }

    /** State-changing requests a reconnect cut off and that `retry_request()` can resume. */
    get interrupted_count(): number {
        return this.interrupted.size;
    }

    /** Feeds received bytes and returns everything that was decided, in order. */
    consume(chunk: Uint8Array): ClientArrival[] {
        const arrivals: ClientArrival[] = [];
        for (const outcome of this.reader.push_chunk(chunk)) {
            if (outcome.status === "discarded") {
                const header = outcome.validation.header;
                if (
                    outcome.validation.error === RECORD_ERROR.UNSUPPORTED_MAJOR &&
                    outcome.validation.crc_valid &&
                    header !== null
                ) {
                    arrivals.push({
                        kind: "version_mismatch",
                        device_major: header.major,
                        device_minor: header.minor
                    });
                    continue;
                }
                arrivals.push({
                    kind: "discarded",
                    reason: outcome.reason,
                    error: outcome.validation.error
                });
                continue;
            }

            const header = outcome.validation.header;
            if (header === null) {
                continue;
            }
            const payload = outcome.validation.payload;

            if ((header.flags & FLAG_EVENT) !== 0) {
                const telemetry =
                    header.message_type === MESSAGE_TYPE.TELEMETRY_EVENT
                        ? decode_telemetry_event(payload)
                        : null;
                if (telemetry !== null) {
                    this.telemetry.accept(telemetry);
                }
                arrivals.push({
                    kind: "event",
                    message_type: header.message_type,
                    payload,
                    telemetry
                });
                continue;
            }

            if ((header.flags & FLAG_RESPONSE) === 0) {
                // A request arriving at a Console is a protocol error. Answering it would
                // invite a loop.
                arrivals.push({ kind: "discarded", reason: "unexpected_request", error: "none" });
                continue;
            }

            const pending = this.pending.get(header.request_id);
            if (pending === undefined || pending.message_type !== header.message_type) {
                // A response nobody asked for, or one whose type does not match the request
                // it claims to answer. Both are dropped rather than delivered to a caller
                // that would read them as its own answer.
                arrivals.push({
                    kind: "discarded",
                    reason: "unsolicited_response",
                    error: "none"
                });
                continue;
            }
            this.pending.delete(header.request_id);

            let command: ExecuteCommandResponse | null = null;
            if (header.message_type === MESSAGE_TYPE.EXECUTE_COMMAND) {
                command = this.read_command_answer(pending, header.request_id, payload);
            } else if (header.message_type === MESSAGE_TYPE.GET_STATUS) {
                // Product GetStatus is the harmless bootstrap and returns the current nonce.
                const status_answer = decode_get_status_response(payload);
                if (status_answer !== null) {
                    this.nonce.on_status_report(status_answer.status, status_answer.report);
                }
            } else if (header.message_type === MESSAGE_TYPE.HELLO) {
                // Negotiation finishes only on a successful reply whose advertised range covers
                // this Console's major. The firmware opens its own gate only on its OK path,
                // and the Console must not be more permissive than the device: an error reply
                // still carries identity fields, and recording them is not negotiating.
                const hello = decode_hello_response(payload);
                if (
                    hello !== null &&
                    hello.status.status === STATUS_CODE.OK &&
                    range_covers_this_console(hello.supported)
                ) {
                    this.negotiated = hello;
                }
            }

            arrivals.push({
                kind: "response",
                message_type: header.message_type,
                request_id: header.request_id,
                status: decode_response_preamble(payload),
                command,
                payload
            });
        }
        return arrivals;
    }

    /**
     * A new connection to the same or a different device. Clears negotiation and drops
     * pending queries, which are cheap to ask again. A pending state-changing request is
     * kept as interrupted: docs/17 lets it be retried after a reconnect inside the same Hub
     * boot with the same id and bytes, and D-064 makes a re-execution harmless if the first
     * attempt did land. The device clears its per-connection cache at the same moment.
     *
     * The boot nonce is kept. An interrupted `ExecuteCommand` carries it in bytes that may not
     * change, and the Hub's boot-scoped cache answers the retry (D-082); a Hub that did reboot
     * refuses the old nonce `WRONG_STATE`, and that refusal is what clears it.
     */
    connection_reset(): void {
        this.reader.reset();
        for (const [request_id, pending] of this.pending) {
            if (mutates_hub_state(pending.message_type)) {
                this.interrupted.set(request_id, pending);
            }
        }
        this.pending.clear();
        this.negotiated = null;
        this.telemetry.reset();
    }

    /** The checks every request passes before an id is drawn, in the order the device makes
     * them: authority, size, the Hello gate, then the pipelining cap. Null when admitted. */
    private admit(message_type: number, payload_length: number): OutboundRefused | null {
        const guard = guard_outbound_request(message_type, this.options.origin);
        if (!guard.allowed) {
            return { ok: false, detail_code: guard.detail_code, reason: guard.reason };
        }
        if (payload_length > MAX_PAYLOAD_SIZE) {
            return {
                ok: false,
                detail_code: 0,
                reason: `payload of ${payload_length} bytes exceeds the ${MAX_PAYLOAD_SIZE}-byte cap`
            };
        }
        if (message_type !== MESSAGE_TYPE.HELLO && message_type !== MESSAGE_TYPE.GET_STATUS &&
            !this.hello_completed) {
            return {
                ok: false,
                detail_code: 0,
                reason: "Hello negotiation must finish before any state-changing request"
            };
        }

        const cap = this.pipelining_cap();
        if (this.pending.size >= cap) {
            return {
                ok: false,
                detail_code: 0,
                reason: `the device allows ${cap} pipelined request(s) and ${this.pending.size} outstanding`
            };
        }
        return null;
    }

    private send(
        message_type: number,
        request_id: number,
        payload: Uint8Array,
        command: SentCommand | null
    ): OutboundRequest {
        const header = this.make_request_header(message_type, request_id, payload.length);
        const record = encode_record(header, payload);
        if (record === null) {
            return { ok: false, detail_code: 0, reason: "record could not be encoded" };
        }
        this.pending.set(request_id, {
            message_type,
            payload,
            record,
            started_at_ms: this.options.now_ms(),
            command
        });
        return { ok: true, request_id, record };
    }

    /**
     * Decodes an `ExecuteCommand` answer and moves the boot nonce on it. The preamble decides,
     * as it does for every type (D-083); `human_detail` decides nothing. A `CommandResult` naming
     * another request ID than the header is refused as an answer that did not decode: docs/17
     * gives one operation one identity, so it is not this request's result.
     */
    private read_command_answer(
        pending: PendingRequest,
        header_request_id: number,
        payload: Uint8Array
    ): ExecuteCommandResponse | null {
        let answer: ExecuteCommandResponse;
        try {
            answer = decode_execute_command_response(payload);
        } catch (error) {
            if (error instanceof CommandDecodeError) {
                return null;
            }
            throw error;
        }
        if (answer.result !== null && answer.result.request_id !== header_request_id) {
            return null;
        }
        const sent = pending.command;
        if (sent !== null) {
            this.nonce.on_command_answer(sent.boot_nonce, answer.status);
            if (sent.kind === "get_status") {
                this.nonce.on_status_report(answer.status, answer.report);
            }
        }
        return answer;
    }

    private pipelining_cap(): number {
        // docs/17: ordinary queries may be pipelined up to the device-advertised limit, which
        // is one if omitted. Before negotiation nothing has been advertised.
        const advertised = this.negotiated?.limits?.max_pipelined_requests;
        return advertised === undefined || advertised === 0 ? 1 : advertised;
    }

    private take_request_id(): number {
        // D-064: random, so a restarted Console never resumes the sequence of a previous
        // process inside one Hub boot and receives another command's recorded result. Two
        // rules sit on top of the draw: zero is not a request id, it marks an event; and an
        // id still awaiting its response is not reused inside the connection, which the
        // device would answer with REQUEST_ID_CONFLICT.
        for (let attempt = 0; attempt < MAX_REQUEST_ID_DRAWS; attempt += 1) {
            const id = this.options.random_request_id() >>> 0;
            if (id !== 0 && !this.pending.has(id)) {
                return id;
            }
        }
        throw new Error("UsbClient: the request id source produced no usable id");
    }

    private make_request_header(
        message_type: number,
        request_id: number,
        payload_length: number
    ): UsbHeader {
        return make_header({
            major: PROTOCOL_MAJOR,
            minor: PROTOCOL_MINOR,
            message_type,
            flags: FLAG_REQUEST,
            request_id,
            payload_length
        });
    }
}
