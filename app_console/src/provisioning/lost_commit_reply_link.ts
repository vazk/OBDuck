// A serial link that loses the commit's reply, for `provision_e2e.test.ts` only.
//
// A device restarts into a new configuration once the commit's reply has entered its transmit
// queue (docs/17 transaction step 6), so the reply can be lost to the host. The host simulator
// models that with `--settle-ms 0`, but on its own that is a race, not a fault: it writes the
// reply into the pseudo-terminal and closes the pseudo-terminal a few microseconds later. When
// the simulator is descheduled in between, the tool reads the reply first and confirms the
// commit the ordinary way, and a test of the lost reply fails.
//
// This link removes the race on the tool's side. It is the real `SerialLink`, except that once
// a CommitProvision request has been written, nothing the device sends on that connection
// reaches the session. The reply is lost whichever side wins, so the session can only learn
// the outcome from the reconnecting Hello. The next connection is not filtered.
//
// The end-to-end test builds `provision_cli.ts` with its `./serial_link` resolved to this
// file, which is why this exports `SerialLink`. Nothing in the product imports it.

import { RecordReader } from "../protocol/framing";
import { FLAG_REQUEST, MESSAGE_TYPE } from "../protocol/usb_constants";
import type { DeviceLink, LinkHandlers } from "./provision_session";
import { SerialLink as RealSerialLink } from "./serial_link";

export class LostCommitReplyLink implements DeviceLink {
    readonly #serial: RealSerialLink;
    #handlers: LinkHandlers = { data: () => undefined, lost: () => undefined };
    #outbound = new RecordReader();
    #withholding = false;

    constructor(path: string) {
        this.#serial = new RealSerialLink(path);
        this.#serial.set_handlers({
            data: (chunk) => {
                if (!this.#withholding) {
                    this.#handlers.data(chunk);
                }
            },
            lost: () => this.#handlers.lost()
        });
    }

    set_handlers(handlers: LinkHandlers): void {
        this.#handlers = handlers;
    }

    open(): Promise<void> {
        this.#withholding = false;
        this.#outbound = new RecordReader();
        return this.#serial.open();
    }

    write(bytes: Uint8Array): Promise<void> {
        for (const outcome of this.#outbound.push_chunk(bytes)) {
            const header = outcome.validation.header;
            if (outcome.status === "record" && header !== null &&
                header.message_type === MESSAGE_TYPE.COMMIT_PROVISION && (header.flags & FLAG_REQUEST) !== 0) {
                // Before the write, not after it: the reply can arrive before the write's own
                // completion is seen.
                this.#withholding = true;
            }
        }
        return this.#serial.write(bytes);
    }

    close(): Promise<void> {
        return this.#serial.close();
    }
}

export { LostCommitReplyLink as SerialLink };
