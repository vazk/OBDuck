// Test support: a Hub that answers `ExecuteCommand`, behind a `DeviceLink`.
//
// It wraps a `SimulatedDevice` with the Hub's role, which answers Hello, provisioning and the
// telemetry subscription, and adds what step 7 needs: a boot nonce, a result cache keyed by
// (sender_id, boot_nonce, request_id), the streaming flag, the state revision, and the log
// commands' `WRONG_STATE` while there is no storage. It checks a command in docs/17's order:
// the Hello gate, the payload, the boot identity, the cache, the project revision, then runs it.
// Knobs let a test drop an answer, pull the cable instead of answering, or reboot the Hub.
//
// It is a test double, not a specification: wire-format class 9 pins the firmware's real
// behaviour in both endpoints. Nothing in the application imports it.

import { createHash, randomBytes } from "node:crypto";

import { encode_execute_command_response } from "../protocol/commands";
import type { CommandResult, ExecuteCommandResponse } from "../protocol/commands";
import { encode_record, make_header, RecordReader } from "../protocol/framing";
import { CommandRequest } from "../protocol/generated/control";
import type { StatusReport } from "../protocol/messages";
import { DETAIL_CODE, FLAG_RESPONSE, MESSAGE_TYPE, PROTOCOL_MAJOR, PROTOCOL_MINOR, STATUS_CODE } from "../protocol/usb_constants";
import type { DeviceLink, LinkHandlers } from "../provisioning/provision_session";
import { SimulatedDevice } from "../provisioning/simulated_device";
import type { SimulatedDeviceOptions } from "../provisioning/simulated_device";

const hex = (bytes: Uint8Array): string => Buffer.from(bytes).toString("hex");

const COMMAND_NAMES = [
    "get_status",
    "set_streaming",
    "select_telemetry_plan",
    "start_log",
    "stop_log",
    "add_log_marker",
    "get_log_status"
] as const;

export type SimulatedCommandName = (typeof COMMAND_NAMES)[number];

/** One `ExecuteCommand` as it arrived. */
export interface ReceivedCommand {
    request_id: number;
    command: SimulatedCommandName | null;
    sender_id: Uint8Array;
    boot_nonce: Uint8Array;
    project_revision: number;
    payload_request_id: number;
    payload: Uint8Array;
    /** The bytes of the write that carried it: the whole record, as the Console sent it. */
    record: Uint8Array;
}

export class SimulatedHub implements DeviceLink {
    readonly device: SimulatedDevice;
    #handlers: LinkHandlers = { data: () => undefined, lost: () => undefined };
    #reader = new RecordReader();
    #open = false;
    #hello_done = false;
    #cache = new Map<string, { payload_hex: string; response: Uint8Array }>();
    #booted_at = Date.now();

    boot_nonce: Uint8Array = Uint8Array.from(randomBytes(16));
    streaming = true;
    logging = false;
    state_revision = 0;
    /** The one telemetry plan, the dictionary's `topic.id`. */
    plan_id = 1;
    /** Every `ExecuteCommand` received, in order. */
    received: ReceivedCommand[] = [];
    /** The commands that ran, after every check (docs/17 step 6), in order. */
    executed: SimulatedCommandName[] = [];
    /** Answers still to drop: the command runs and is recorded, and its answer never leaves. */
    drop_answers = 0;
    /** Pull the cable instead of answering the next command, which still runs. */
    pull_cable_on_next = false;
    /** Called once the cable was pulled by `pull_cable_on_next`. */
    on_pulled: (() => void) | null = null;

    constructor(options: Partial<SimulatedDeviceOptions> = {}) {
        this.device = new SimulatedDevice({ role: "hub", ...options });
    }

    set_handlers(handlers: LinkHandlers): void {
        this.#handlers = handlers;
        this.device.set_handlers({
            data: (chunk) => {
                this.#handlers.data(chunk);
            },
            lost: () => {
                this.#open = false;
                this.#handlers.lost();
            }
        });
    }

    async open(): Promise<void> {
        await this.device.open();
        this.#open = true;
        this.#hello_done = false;
        this.#reader = new RecordReader();
    }

    async close(): Promise<void> {
        this.#open = false;
        await this.device.close();
    }

    pull_cable(): void {
        this.#open = false;
        this.device.pull_cable();
    }

    plug(): void {
        this.device.plug();
    }

    /** A new boot: a new nonce, an empty cache, and streaming on again with logging stopped (D-049). */
    reboot(): void {
        this.boot_nonce = Uint8Array.from(randomBytes(16));
        this.#cache.clear();
        this.streaming = true;
        this.logging = false;
        this.state_revision = 0;
        this.#booted_at = Date.now();
    }

    async write(bytes: Uint8Array): Promise<void> {
        await this.device.write(bytes);
        for (const outcome of this.#reader.push_chunk(bytes)) {
            if (outcome.status !== "record" || outcome.validation.header === null) {
                continue;
            }
            const header = outcome.validation.header;
            if (header.message_type === MESSAGE_TYPE.HELLO) {
                this.#hello_done = true;
            } else if (header.message_type === MESSAGE_TYPE.EXECUTE_COMMAND) {
                this.#execute(header.request_id, outcome.validation.payload, bytes);
            }
        }
    }

    /** The report GetStatus gives now. */
    report(): StatusReport {
        const dictionary = this.device.dictionary;
        return {
            project_id: this.device.project_id,
            hub_device_id: this.device.device_id,
            project_revision: this.device.revision,
            state_revision: this.state_revision,
            boot_nonce: this.boot_nonce,
            can_mode: 0,
            streaming: this.streaming,
            logging: this.logging,
            storage_fault: false,
            configuration_fault: false,
            dictionary_sha256: dictionary === null ? new Uint8Array(32) : Uint8Array.from(createHash("sha256").update(dictionary).digest()),
            last_error: 0,
            fw_version: "sim-hub",
            uptime_us: (Date.now() - this.#booted_at) * 1000
        };
    }

    #send(request_id: number, response: ExecuteCommandResponse): Uint8Array {
        const payload = encode_execute_command_response(response);
        const record = encode_record(
            make_header({
                major: PROTOCOL_MAJOR,
                minor: PROTOCOL_MINOR,
                message_type: MESSAGE_TYPE.EXECUTE_COMMAND,
                flags: FLAG_RESPONSE,
                request_id,
                payload_length: payload.length
            }),
            payload
        );
        if (record === null) {
            throw new Error("the simulated answer does not encode");
        }
        return record;
    }

    #deliver(record: Uint8Array): void {
        if (this.drop_answers > 0) {
            this.drop_answers -= 1;
            return;
        }
        if (this.pull_cable_on_next) {
            this.pull_cable_on_next = false;
            this.pull_cable();
            this.on_pulled?.();
            return;
        }
        queueMicrotask(() => {
            if (this.#open) {
                this.#handlers.data(record);
            }
        });
    }

    #execute(request_id: number, payload: Uint8Array, written: Uint8Array): void {
        const refuse_early = (status: number, detail_code: number): void => {
            this.#deliver(this.#send(request_id, { status: { status, detail_code, human_detail: "" }, result: null, report: null }));
        };
        const answer = (status: number, detail_code: number, human_detail = "", report: StatusReport | null = null): Uint8Array => {
            const result: CommandResult = {
                request_id,
                status,
                detail_code,
                state_revision: status === STATUS_CODE.OK ? this.state_revision : 0,
                human_detail
            };
            return this.#send(request_id, { status: { status, detail_code, human_detail }, result, report });
        };

        // docs/17 step 1: the Hello gate.
        if (!this.#hello_done) {
            refuse_early(STATUS_CODE.WRONG_STATE, DETAIL_CODE.HELLO_REQUIRED);
            return;
        }
        // Step 2: the payload.
        let request: CommandRequest;
        try {
            request = CommandRequest.decode(payload);
        } catch {
            this.#deliver(answer(STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.MALFORMED_PAYLOAD));
            return;
        }
        const command = COMMAND_NAMES.find((name) => request[name] !== undefined) ?? null;
        this.received.push({
            request_id,
            command,
            sender_id: request.sender_id,
            boot_nonce: request.boot_nonce,
            project_revision: request.project_revision,
            payload_request_id: request.request_id,
            payload: Uint8Array.from(payload),
            record: Uint8Array.from(written)
        });
        if (request.request_id !== request_id) {
            this.#deliver(answer(STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.MALFORMED_PAYLOAD));
            return;
        }
        if (command === null) {
            this.#deliver(answer(STATUS_CODE.UNSUPPORTED, DETAIL_CODE.UNKNOWN_MESSAGE_TYPE));
            return;
        }
        if (request.sender_id.length !== 16 || request.boot_nonce.length !== 16) {
            this.#deliver(answer(STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.INVALID_IDENTIFIER));
            return;
        }
        // Step 3: the boot identity.
        const zero = request.boot_nonce.every((byte) => byte === 0);
        if ((zero && command !== "get_status") || (!zero && hex(request.boot_nonce) !== hex(this.boot_nonce))) {
            this.#deliver(answer(STATUS_CODE.WRONG_STATE, DETAIL_CODE.NONE));
            return;
        }
        // Step 4: the result cache.
        const key = `${hex(request.sender_id)}:${hex(request.boot_nonce)}:${String(request_id)}`;
        const cached = this.#cache.get(key);
        if (cached !== undefined) {
            this.#deliver(cached.payload_hex === hex(payload)
                ? cached.response
                : answer(STATUS_CODE.REQUEST_ID_CONFLICT, DETAIL_CODE.NONE));
            return;
        }
        // Step 5: the project revision.
        if (command !== "get_status" && request.project_revision !== this.device.revision) {
            this.#deliver(answer(STATUS_CODE.WRONG_STATE, DETAIL_CODE.NONE));
            return;
        }
        // Step 6: run it, and record what ran.
        this.executed.push(command);
        let response: Uint8Array;
        switch (command) {
            case "get_status":
                this.#deliver(answer(STATUS_CODE.OK, DETAIL_CODE.NONE, "", this.report()));
                return;
            case "set_streaming": {
                const enabled = request.set_streaming?.enabled ?? false;
                if (this.streaming !== enabled) {
                    this.streaming = enabled;
                    this.state_revision += 1;
                }
                response = answer(STATUS_CODE.OK, DETAIL_CODE.NONE);
                break;
            }
            case "select_telemetry_plan":
                response = request.select_telemetry_plan?.plan_id === this.plan_id
                    ? answer(STATUS_CODE.OK, DETAIL_CODE.NONE)
                    : answer(STATUS_CODE.NOT_FOUND, DETAIL_CODE.NONE, "PLAN_NOT_FOUND");
                break;
            case "get_log_status":
                this.#deliver(answer(STATUS_CODE.WRONG_STATE, DETAIL_CODE.NOT_IMPLEMENTED_IN_THIS_BUILD, "NO_LOG_STORAGE"));
                return;
            default:
                // As the firmware before step 8: no storage, so no log to start, stop or mark.
                response = answer(STATUS_CODE.WRONG_STATE, DETAIL_CODE.NOT_IMPLEMENTED_IN_THIS_BUILD, "NO_LOG_STORAGE");
                break;
        }
        this.#cache.set(key, { payload_hex: hex(payload), response });
        this.#deliver(response);
    }
}
