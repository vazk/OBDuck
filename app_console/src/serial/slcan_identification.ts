// Telling the Hub's SLCAN interface from its product interface without sending product bytes
// into the wrong one.
//
// A Hub exposes two CDC interfaces: the Console product protocol and LAWICEL SLCAN for
// can-utils and SavvyCAN. On macOS `node-serialport` reports no interface number or name, so
// the Console has to probe. Probing with a product `Hello` is the wrong first move: a COBS
// record starts with a code byte and then the magic `O`, and `O` is LAWICEL's open-channel
// command. The harmless first move is SLCAN's own version query, which a LAWICEL parser
// answers and a product interface ignores or rejects as a malformed record. `Hello` is sent
// only to an interface that did not answer as SLCAN.
//
// Pure functions only. The probe itself, with its port I/O and timing, belongs to the step-6
// device-discovery code; this module decides what to send first and what an answer means.

/** LAWICEL `V`: report hardware and software version. Read-only on every known firmware. */
export const SLCAN_VERSION_QUERY: Uint8Array = Uint8Array.from([0x56, 0x0d]);

/** A LAWICEL parser answers a command it cannot execute with BELL. */
export const SLCAN_BELL = 0x07;

const CARRIAGE_RETURN = 0x0d;

export type SlcanClassification = "slcan" | "not_slcan" | "undecided";

const is_hex_digit = (byte: number): boolean =>
    (byte >= 0x30 && byte <= 0x39) || (byte >= 0x41 && byte <= 0x46) || (byte >= 0x61 && byte <= 0x66);

/**
 * What the bytes received after the version query say about the interface.
 *
 *   `slcan`      a version reply `Vhhss<CR>`, a lowercase `v` variant some firmwares use, or a
 *                bare BELL: a LAWICEL parser is on the other end.
 *   `not_slcan`  anything else, including the start of a COBS record from a product interface
 *                that treated the query as garbage and resynchronised.
 *   `undecided`  nothing arrived. The caller chooses whether to wait longer or to conclude the
 *                interface is silent; it must not send `Hello` on `undecided`.
 */
export const classify_slcan_reply = (reply: Uint8Array): SlcanClassification => {
    if (reply.length === 0) {
        return "undecided";
    }
    const first = reply[0];
    if (first === SLCAN_BELL) {
        return "slcan";
    }
    if (first === 0x56 || first === 0x76) {
        const end = reply.indexOf(CARRIAGE_RETURN);
        if (end === -1) {
            return "undecided";
        }
        const digits = reply.subarray(1, end);
        if (digits.length === 4 && Array.from(digits).every(is_hex_digit)) {
            return "slcan";
        }
    }
    return "not_slcan";
};

/** `Hello` may be sent only to an interface that has been positively classified as not SLCAN. */
export const hello_probe_allowed = (classification: SlcanClassification): boolean =>
    classification === "not_slcan";
