// The byte link a layout install runs over: the port's own link, watched and cancellable.
//
// The install session (`../display_install/install_session.ts`) drives the whole transaction and
// reconnects by itself. Two things the window needs are not its business, so they are done here,
// around the link, without touching what goes over it:
//
//   - Progress. The records the session writes and reads are framed by the Console's own
//     framing, so this reads a copy of each: which request went out names the phase, and each
//     `WriteObjectChunk` answer's `next_offset` is the count of bytes the Gauge took. Nothing is
//     inferred from the session's report lines.
//   - Cancel's second guard. The session's own signal stops it (`install_session.ts`); this link
//     closes the port, so a write or an open the session was waiting on fails at once, refuses
//     every later write and open with `InstallCancelledError`, and tells the session the link
//     was lost. Nothing reaches the port through it after the cancel. What the Gauge staged stays
//     staged: a later install of the same bundle resumes it.

import { InstallCancelledError } from "../display_install/install_session";
import { RecordReader } from "../protocol/framing";
import { decode_commit_object_transfer_response, decode_write_object_chunk_response } from "../protocol/object_messages";
import { FLAG_RESPONSE, MESSAGE_TYPE, STATUS_CODE } from "../protocol/usb_constants";
import type { DeviceLink, LinkHandlers } from "../provisioning/provision_session";
import type { DisplayInstallPhase } from "../ipc/console_ipc";

export { InstallCancelledError };

const PHASE_OF_REQUEST: ReadonlyMap<number, DisplayInstallPhase> = new Map([
    [MESSAGE_TYPE.HELLO, "connecting"],
    [MESSAGE_TYPE.GET_STATUS, "checking"],
    [MESSAGE_TYPE.GET_OBJECT_STATUS, "checking"],
    [MESSAGE_TYPE.GET_OBJECT_TRANSFER_STATUS, "beginning"],
    [MESSAGE_TYPE.ABORT_OBJECT_TRANSFER, "beginning"],
    [MESSAGE_TYPE.BEGIN_OBJECT_TRANSFER, "beginning"],
    [MESSAGE_TYPE.WRITE_OBJECT_CHUNK, "transferring"],
    [MESSAGE_TYPE.COMMIT_OBJECT_TRANSFER, "committing"]
]);

export interface InstallProgress {
    phase: DisplayInstallPhase;
    acknowledged_bytes: number;
}

export class InstallLink implements DeviceLink {
    readonly #inner: DeviceLink;
    readonly #on_progress: (progress: InstallProgress) => void;
    #handlers: LinkHandlers = { data: () => undefined, lost: () => undefined };
    #outbound = new RecordReader();
    #inbound = new RecordReader();
    #cancelled = false;
    #phase: DisplayInstallPhase = "connecting";
    #acknowledged = 0;
    #wrote = false;
    #begin_sent = false;
    #commit_sent = false;
    #committed = false;

    constructor(inner: DeviceLink, on_progress: (progress: InstallProgress) => void) {
        this.#inner = inner;
        this.#on_progress = on_progress;
    }

    get cancelled(): boolean {
        return this.#cancelled;
    }

    /** Any byte was handed to the port: before that, the Gauge has heard nothing of this install. */
    get wrote(): boolean {
        return this.#wrote;
    }

    /** A BeginObjectTransfer went out: before that, this install staged nothing on the Gauge. */
    get begin_sent(): boolean {
        return this.#begin_sent;
    }

    /** A CommitObjectTransfer went out: the Gauge may have activated the bundle. */
    get commit_sent(): boolean {
        return this.#commit_sent;
    }

    set_handlers(handlers: LinkHandlers): void {
        this.#handlers = handlers;
        this.#inner.set_handlers({
            data: (chunk) => {
                if (this.#cancelled) {
                    return;
                }
                this.#watch_inbound(chunk);
                this.#handlers.data(chunk);
            },
            lost: () => {
                if (this.#committed && !this.#cancelled) {
                    // The answered commit restarts the Gauge; the link going is that restart.
                    this.#set_phase("restarting");
                }
                this.#handlers.lost();
            }
        });
    }

    async open(): Promise<void> {
        if (this.#cancelled) {
            throw new InstallCancelledError("the install was cancelled");
        }
        this.#outbound = new RecordReader();
        this.#inbound = new RecordReader();
        await this.#inner.open();
        if (this.#committed) {
            this.#set_phase("confirming");
        }
    }

    async write(bytes: Uint8Array): Promise<void> {
        if (this.#cancelled) {
            throw new InstallCancelledError("the install was cancelled");
        }
        this.#wrote = true;
        this.#watch_outbound(bytes);
        await this.#inner.write(bytes);
    }

    async close(): Promise<void> {
        // Once cancelled the port is not this install's any more: another operation may hold it.
        if (!this.#cancelled) {
            await this.#inner.close();
        }
    }

    /** Closes the port for good, and the session hears the link go. A port that hangs its close
     * holds this up no longer than `SerialLink`'s close bound, `CLOSE_TIMEOUT_MS`. */
    async cancel(): Promise<void> {
        if (this.#cancelled) {
            return;
        }
        this.#cancelled = true;
        await this.#inner.close().catch(() => undefined);
        this.#handlers.lost();
    }

    #set_phase(phase: DisplayInstallPhase): void {
        if (phase !== this.#phase) {
            this.#phase = phase;
            this.#on_progress({ phase, acknowledged_bytes: this.#acknowledged });
        }
    }

    #watch_outbound(bytes: Uint8Array): void {
        for (const outcome of this.#outbound.push_chunk(bytes)) {
            const header = outcome.validation.header;
            if (outcome.status !== "record" || header === null || (header.flags & FLAG_RESPONSE) !== 0) {
                continue;
            }
            if (header.message_type === MESSAGE_TYPE.BEGIN_OBJECT_TRANSFER) {
                this.#begin_sent = true;
            } else if (header.message_type === MESSAGE_TYPE.COMMIT_OBJECT_TRANSFER) {
                this.#commit_sent = true;
            }
            const phase = PHASE_OF_REQUEST.get(header.message_type);
            if (phase === undefined) {
                continue;
            }
            // After an answered commit, Hello and GetObjectStatus are the confirmation.
            this.#set_phase(this.#committed ? "confirming" : phase);
        }
    }

    #watch_inbound(chunk: Uint8Array): void {
        for (const outcome of this.#inbound.push_chunk(chunk)) {
            const header = outcome.validation.header;
            if (outcome.status !== "record" || header === null || (header.flags & FLAG_RESPONSE) === 0) {
                continue;
            }
            if (header.message_type === MESSAGE_TYPE.WRITE_OBJECT_CHUNK) {
                const answer = decode_write_object_chunk_response(outcome.validation.payload);
                if (answer !== null && answer.status.status === STATUS_CODE.OK && answer.next_offset !== this.#acknowledged) {
                    this.#acknowledged = answer.next_offset;
                    this.#on_progress({ phase: this.#phase, acknowledged_bytes: this.#acknowledged });
                }
            } else if (header.message_type === MESSAGE_TYPE.COMMIT_OBJECT_TRANSFER) {
                const answer = decode_commit_object_transfer_response(outcome.validation.payload);
                this.#committed = answer !== null && answer.status.status === STATUS_CODE.OK && answer.reboot_required;
            }
        }
    }
}
