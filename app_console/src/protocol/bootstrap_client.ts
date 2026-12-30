// The Console's end of the V1 provisioning bootstrap (vector class 12): the PAKE client and the
// requester's half of the session rules.
//
// `docs/14-wire-format.md` § V1 provisioning bootstrap — frozen is normative (D-096). The
// Console is the PAKE client and the only requester; C is the server and the only responder;
// the Bridge forwards frames it cannot read. The rules this class keeps:
//
//   - **Lockstep.** At most one outstanding request. The first `PAKE_START` has `seq` 1 and
//     every new request takes the next `seq`, a new `PAKE_START` after a reject included. A
//     retransmission repeats the identical frames; a sealed request is never re-encrypted under
//     a used `seq`. `seq` never wraps.
//   - **Responses only for the outstanding `seq`,** of a kind that answers the outstanding
//     request, from this session. Anything else is ignored, and so is a sealed answer whose tag
//     does not verify: it does not consume the outstanding request.
//   - **Aborts.** A `B` outside [1, N − 1], or an M2 that does not verify (compared in constant
//     time), ends the session with an explicit failure and derives no key.
//   - **Attempts.** At most three `PAKE_START`s per typed code and never a silent retry of a
//     code; after `LOCKED_OUT` nothing more is sent. A reject is unauthenticated, so it means
//     only "this attempt failed".
//   - **Retransmission.** At most eight sends of one request, the caller timing them by
//     `retransmit_delay_ms()`; then an explicit failure, never a silent retry.
//
// The client owns no I/O and no clock. Frames go out as `Uint8Array`s the caller hands to the
// Bridge, and arrive through `receive()`. The setup code, `a`, K and the session keys live in
// this object only and are erased at confirm, failure or `close()`.

import { randomBytes } from "node:crypto";

import {
    BOOTSTRAP_KIND,
    BOOTSTRAP_MAJOR,
    BOOTSTRAP_MAX_SEQ,
    derive_session_keys,
    fragment_message,
    frame_fault,
    MAX_INNER_SIZE,
    open_record,
    parse_reject,
    read_frame_header,
    Reassembler,
    record_aad,
    RECORD_DIRECTION,
    REJECT_REASON,
    seal_record,
    SESSION_ID_SIZE,
    SUITE_SRP6A_3072_SHA512
} from "./bootstrap_frame";
import type { SessionKeys } from "./bootstrap_frame";
import {
    SETUP_CODE_PATTERN,
    SRP_LENGTH,
    SRP_PROOF_SIZE,
    SRP_SALT_SIZE,
    SRP_SECRET_SIZE,
    srp_client_public,
    srp_process_challenge,
    srp_verify_m2
} from "./srp6a";
import type { SrpAbortValue, SrpClientProof } from "./srp6a";

/** At most three `PAKE_START`s per typed code. */
export const MAX_STARTS_PER_CODE = 3;
/** One request is sent at most eight times. */
export const MAX_SENDS = 8;
/** First retransmission at 250 ms, doubling to 1 s. */
export const RETRANSMIT_DELAYS_MS: readonly number[] = [250, 500, 1000, 1000, 1000, 1000, 1000];

/** How long to wait after `sends` sends before the next, or null when the request has failed. */
export const retransmit_delay_ms = (sends: number): number | null =>
    sends >= 1 && sends < MAX_SENDS ? (RETRANSMIT_DELAYS_MS[sends - 1] as number) : null;

export const CLIENT_PHASE = {
    /** May send `PAKE_START`. */
    READY: "ready",
    /** Holds a challenge; may send `PAKE_PROOF`, or abandon the attempt with a new start. */
    CHALLENGED: "challenged",
    /** The PAKE completed; sealed records may flow. */
    CONFIRMED: "confirmed",
    /** C answered `LOCKED_OUT`. The window is closed. */
    LOCKED_OUT: "locked_out",
    /** An abort, a request sent eight times, or `seq` exhausted. Explicit, never retried. */
    FAILED: "failed",
    /** `close()`. */
    CLOSED: "closed"
} as const;

export type ClientPhaseValue = (typeof CLIENT_PHASE)[keyof typeof CLIENT_PHASE];

export const CLIENT_REFUSAL = {
    OUTSTANDING: "outstanding",
    WRONG_PHASE: "wrong_phase",
    STARTS_EXHAUSTED: "starts_exhausted",
    SEQ_EXHAUSTED: "seq_exhausted",
    NOTHING_OUTSTANDING: "nothing_outstanding",
    SENDS_EXHAUSTED: "sends_exhausted",
    RANDOM_SOURCE_FAILED: "random_source_failed",
    INNER_TOO_LARGE: "inner_too_large",
    BAD_CODE: "bad_code"
} as const;

export type ClientRefusalValue = (typeof CLIENT_REFUSAL)[keyof typeof CLIENT_REFUSAL];

export type ClientSend = { ok: true; seq: number; frames: Uint8Array[] } | { ok: false; refusal: ClientRefusalValue };

export const IGNORED = {
    MALFORMED: "malformed",
    OTHER_SESSION: "other_session",
    MAJOR: "major",
    UNSOLICITED: "unsolicited",
    OTHER_SEQ: "other_seq",
    UNEXPECTED_KIND: "unexpected_kind",
    /** A sealed answer whose tag does not verify. It consumes nothing. */
    AUTH_FAILED: "auth_failed"
} as const;

export type IgnoredValue = (typeof IGNORED)[keyof typeof IGNORED];

export const CLIENT_ABORT = {
    B_OUT_OF_RANGE: "b_out_of_range",
    U_ZERO: "u_zero",
    BAD_CHALLENGE: "bad_challenge",
    M2_MISMATCH: "m2_mismatch"
} as const;

export type ClientAbortValue = (typeof CLIENT_ABORT)[keyof typeof CLIENT_ABORT];

export type ClientEvent =
    | { kind: "ignored"; why: IgnoredValue }
    | { kind: "incomplete" }
    | { kind: "challenge" }
    | { kind: "confirmed" }
    | { kind: "rejected"; reason: number; attempts_left: number }
    | { kind: "aborted"; reason: ClientAbortValue }
    | { kind: "sealed"; inner: Uint8Array };

export type SecretSource = (count: number) => Uint8Array;

export interface BootstrapClientOptions {
    /** C's `session_id`, from its `DISCOVERY`. */
    session_id: Uint8Array;
    /** The eight digits the operator typed. */
    code: string;
    /** Draws `a`. The default is the operating system's CSPRNG. */
    random_secret?: SecretSource;
    /**
     * The `seq` of the first request, 1 unless this client continues a session whose earlier
     * requests it did not build.
     */
    first_seq?: number;
}

const ANSWERS: Readonly<Record<number, readonly number[]>> = {
    [BOOTSTRAP_KIND.PAKE_START]: [BOOTSTRAP_KIND.PAKE_CHALLENGE, BOOTSTRAP_KIND.PAKE_REJECT],
    [BOOTSTRAP_KIND.PAKE_PROOF]: [BOOTSTRAP_KIND.PAKE_CONFIRM, BOOTSTRAP_KIND.PAKE_REJECT],
    [BOOTSTRAP_KIND.SEALED]: [BOOTSTRAP_KIND.SEALED, BOOTSTRAP_KIND.PAKE_REJECT]
};

interface Outstanding {
    readonly kind: number;
    readonly seq: number;
    readonly frames: readonly Uint8Array[];
    sends: number;
}

interface Attempt {
    readonly secret: Uint8Array;
    readonly a_public: Uint8Array;
}

interface Challenge {
    readonly attempt: Attempt;
    readonly salt: Uint8Array;
    readonly b_public: Uint8Array;
    readonly proof: SrpClientProof;
}

const ABORT_OF: Readonly<Record<SrpAbortValue, ClientAbortValue>> = {
    bad_input: CLIENT_ABORT.BAD_CHALLENGE,
    bad_challenge: CLIENT_ABORT.BAD_CHALLENGE,
    b_out_of_range: CLIENT_ABORT.B_OUT_OF_RANGE,
    u_zero: CLIENT_ABORT.U_ZERO
};

const default_secret: SecretSource = (count) => Uint8Array.from(randomBytes(count));

const wipe = (bytes: Uint8Array | null | undefined): void => {
    bytes?.fill(0);
};

export class BootstrapClient {
    readonly #session_id: Uint8Array;
    readonly #random_secret: SecretSource;
    readonly #reassembler = new Reassembler();
    #code: string;
    #starts_for_code = 0;
    #next_seq: number;
    #phase: ClientPhaseValue = CLIENT_PHASE.READY;
    #outstanding: Outstanding | null = null;
    #attempt: Attempt | null = null;
    #challenge: Challenge | null = null;
    #keys: SessionKeys | null = null;

    constructor(options: BootstrapClientOptions) {
        if (options.session_id.length !== SESSION_ID_SIZE || options.session_id.every((value) => value === 0)) {
            throw new RangeError("a session_id is 8 bytes, never all zero");
        }
        if (!SETUP_CODE_PATTERN.test(options.code)) {
            throw new RangeError("a setup code is eight decimal digits");
        }
        const first_seq = options.first_seq ?? 1;
        if (!Number.isInteger(first_seq) || first_seq < 1 || first_seq > BOOTSTRAP_MAX_SEQ) {
            throw new RangeError("the first seq is 1 to 0xFFFF");
        }
        this.#session_id = Uint8Array.from(options.session_id);
        this.#code = options.code;
        this.#random_secret = options.random_secret ?? default_secret;
        this.#next_seq = first_seq;
    }

    get phase(): ClientPhaseValue {
        return this.#phase;
    }

    get outstanding_seq(): number | null {
        return this.#outstanding?.seq ?? null;
    }

    /** How many times the outstanding request has gone out. */
    get sends(): number {
        return this.#outstanding?.sends ?? 0;
    }

    /** The directional record keys, once the PAKE has completed. */
    get session_keys(): SessionKeys | null {
        return this.#keys;
    }

    /** A new code typed by the operator: up to three more starts, never silently. */
    retype(code: string): ClientRefusalValue | null {
        if (!SETUP_CODE_PATTERN.test(code)) {
            return CLIENT_REFUSAL.BAD_CODE;
        }
        if (this.#phase !== CLIENT_PHASE.READY && this.#phase !== CLIENT_PHASE.CHALLENGED) {
            return CLIENT_REFUSAL.WRONG_PHASE;
        }
        this.#code = code;
        this.#starts_for_code = 0;
        return null;
    }

    #take_seq(): number | null {
        if (this.#next_seq > BOOTSTRAP_MAX_SEQ) {
            this.#fail();
            return null;
        }
        const seq = this.#next_seq;
        this.#next_seq += 1;
        return seq;
    }

    #send(kind: number, seq: number, message: Uint8Array): ClientSend {
        const frames = fragment_message(kind, this.#session_id, seq, message);
        this.#outstanding = { kind, seq, frames, sends: 1 };
        return { ok: true, seq, frames: frames.map((frame) => Uint8Array.from(frame)) };
    }

    /** `PAKE_START`: suite 1 and a fresh A. Abandons a challenge held without a proof. */
    start(): ClientSend {
        if (this.#outstanding !== null) {
            return { ok: false, refusal: CLIENT_REFUSAL.OUTSTANDING };
        }
        if (this.#phase !== CLIENT_PHASE.READY && this.#phase !== CLIENT_PHASE.CHALLENGED) {
            return { ok: false, refusal: CLIENT_REFUSAL.WRONG_PHASE };
        }
        if (this.#starts_for_code >= MAX_STARTS_PER_CODE) {
            return { ok: false, refusal: CLIENT_REFUSAL.STARTS_EXHAUSTED };
        }
        let secret: Uint8Array;
        try {
            secret = Uint8Array.from(this.#random_secret(SRP_SECRET_SIZE));
        } catch {
            return { ok: false, refusal: CLIENT_REFUSAL.RANDOM_SOURCE_FAILED };
        }
        if (secret.length !== SRP_SECRET_SIZE || secret.every((value) => value === 0)) {
            return { ok: false, refusal: CLIENT_REFUSAL.RANDOM_SOURCE_FAILED };
        }
        const seq = this.#take_seq();
        if (seq === null) {
            return { ok: false, refusal: CLIENT_REFUSAL.SEQ_EXHAUSTED };
        }
        this.#forget_attempt();
        const a_public = srp_client_public(secret);
        this.#attempt = { secret, a_public };
        this.#starts_for_code += 1;
        this.#phase = CLIENT_PHASE.READY;
        const message = new Uint8Array(1 + SRP_LENGTH);
        message[0] = SUITE_SRP6A_3072_SHA512;
        message.set(a_public, 1);
        return this.#send(BOOTSTRAP_KIND.PAKE_START, seq, message);
    }

    /** `PAKE_PROOF`: M1 for the challenge held. */
    prove(): ClientSend {
        if (this.#outstanding !== null) {
            return { ok: false, refusal: CLIENT_REFUSAL.OUTSTANDING };
        }
        if (this.#phase !== CLIENT_PHASE.CHALLENGED || this.#challenge === null) {
            return { ok: false, refusal: CLIENT_REFUSAL.WRONG_PHASE };
        }
        const seq = this.#take_seq();
        if (seq === null) {
            return { ok: false, refusal: CLIENT_REFUSAL.SEQ_EXHAUSTED };
        }
        return this.#send(BOOTSTRAP_KIND.PAKE_PROOF, seq, this.#challenge.proof.m1);
    }

    /** A `SEALED` request: `inner` under `k_c2d`, with this request's own `seq` in its nonce. */
    seal(inner: Uint8Array): ClientSend {
        if (this.#outstanding !== null) {
            return { ok: false, refusal: CLIENT_REFUSAL.OUTSTANDING };
        }
        if (this.#phase !== CLIENT_PHASE.CONFIRMED || this.#keys === null) {
            return { ok: false, refusal: CLIENT_REFUSAL.WRONG_PHASE };
        }
        if (inner.length > MAX_INNER_SIZE) {
            return { ok: false, refusal: CLIENT_REFUSAL.INNER_TOO_LARGE };
        }
        const seq = this.#take_seq();
        if (seq === null) {
            return { ok: false, refusal: CLIENT_REFUSAL.SEQ_EXHAUSTED };
        }
        const sealed = seal_record(
            this.#keys.k_c2d,
            RECORD_DIRECTION.CONSOLE_TO_DEVICE,
            record_aad(this.#session_id, seq),
            seq,
            inner
        );
        return this.#send(BOOTSTRAP_KIND.SEALED, seq, sealed);
    }

    /** The outstanding request's identical frames, up to eight sends in all. */
    retransmit(): ClientSend {
        const outstanding = this.#outstanding;
        if (outstanding === null) {
            return { ok: false, refusal: CLIENT_REFUSAL.NOTHING_OUTSTANDING };
        }
        if (outstanding.sends >= MAX_SENDS) {
            this.#fail();
            return { ok: false, refusal: CLIENT_REFUSAL.SENDS_EXHAUSTED };
        }
        outstanding.sends += 1;
        return { ok: true, seq: outstanding.seq, frames: outstanding.frames.map((frame) => Uint8Array.from(frame)) };
    }

    /** One frame from C, relayed by the Bridge. */
    receive(frame: Uint8Array): ClientEvent {
        if (frame_fault(frame) !== null) {
            return { kind: "ignored", why: IGNORED.MALFORMED };
        }
        const header = read_frame_header(frame);
        if (!header.session_id.every((value, index) => value === this.#session_id[index])) {
            return { kind: "ignored", why: IGNORED.OTHER_SESSION };
        }
        if (header.major !== BOOTSTRAP_MAJOR) {
            return { kind: "ignored", why: IGNORED.MAJOR };
        }
        const outstanding = this.#outstanding;
        if (outstanding === null) {
            return { kind: "ignored", why: IGNORED.UNSOLICITED };
        }
        if (header.seq !== outstanding.seq) {
            return { kind: "ignored", why: IGNORED.OTHER_SEQ };
        }
        if (!(ANSWERS[outstanding.kind] ?? []).includes(header.kind)) {
            return { kind: "ignored", why: IGNORED.UNEXPECTED_KIND };
        }
        const complete = this.#reassembler.add(frame);
        if (complete === null) {
            return { kind: "incomplete" };
        }
        switch (complete.kind) {
            case BOOTSTRAP_KIND.PAKE_REJECT:
                return this.#on_reject(complete.message);
            case BOOTSTRAP_KIND.PAKE_CHALLENGE:
                return this.#on_challenge(complete.message);
            case BOOTSTRAP_KIND.PAKE_CONFIRM:
                return this.#on_confirm(complete.message);
            default:
                return this.#on_sealed(complete.message, complete.aad, complete.seq);
        }
    }

    /** Erases every secret and ends the session. */
    close(): void {
        this.#forget_attempt();
        this.#erase_keys();
        this.#outstanding = null;
        this.#reassembler.reset();
        this.#code = "";
        this.#phase = CLIENT_PHASE.CLOSED;
    }

    #on_reject(message: Uint8Array): ClientEvent {
        const reject = parse_reject(message);
        if (reject === null) {
            return { kind: "ignored", why: IGNORED.MALFORMED };
        }
        this.#outstanding = null;
        this.#forget_attempt();
        if (reject.reason === REJECT_REASON.LOCKED_OUT) {
            this.#erase_keys();
            this.#phase = CLIENT_PHASE.LOCKED_OUT;
        } else if (this.#phase === CLIENT_PHASE.CHALLENGED) {
            this.#phase = CLIENT_PHASE.READY;
        }
        return { kind: "rejected", reason: reject.reason, attempts_left: reject.attempts_left };
    }

    #on_challenge(message: Uint8Array): ClientEvent {
        this.#outstanding = null;
        const attempt = this.#attempt;
        if (attempt === null || message.length < SRP_SALT_SIZE + SRP_LENGTH) {
            return this.#abort(CLIENT_ABORT.BAD_CHALLENGE);
        }
        // Bytes after the known fields are ignored.
        const salt = message.slice(0, SRP_SALT_SIZE);
        const b_public = message.slice(SRP_SALT_SIZE, SRP_SALT_SIZE + SRP_LENGTH);
        const outcome = srp_process_challenge(attempt.secret, attempt.a_public, salt, b_public, this.#code);
        if (!outcome.ok) {
            return this.#abort(ABORT_OF[outcome.abort]);
        }
        this.#challenge = { attempt, salt, b_public, proof: outcome.proof };
        this.#phase = CLIENT_PHASE.CHALLENGED;
        return { kind: "challenge" };
    }

    #on_confirm(message: Uint8Array): ClientEvent {
        this.#outstanding = null;
        const challenge = this.#challenge;
        if (challenge === null || message.length < SRP_PROOF_SIZE) {
            return this.#abort(CLIENT_ABORT.M2_MISMATCH);
        }
        const m2 = message.slice(0, SRP_PROOF_SIZE);
        if (!srp_verify_m2(challenge.proof.expected_m2, m2)) {
            return this.#abort(CLIENT_ABORT.M2_MISMATCH);
        }
        this.#keys = derive_session_keys({
            session_id: this.#session_id,
            suite: SUITE_SRP6A_3072_SHA512,
            salt: challenge.salt,
            a_public: challenge.attempt.a_public,
            b_public: challenge.b_public,
            m1: challenge.proof.m1,
            m2,
            session_key: challenge.proof.session_key
        });
        this.#forget_attempt();
        this.#code = "";
        this.#phase = CLIENT_PHASE.CONFIRMED;
        return { kind: "confirmed" };
    }

    #on_sealed(message: Uint8Array, aad: Uint8Array, seq: number): ClientEvent {
        const keys = this.#keys;
        if (keys === null) {
            return { kind: "ignored", why: IGNORED.UNEXPECTED_KIND };
        }
        const inner = open_record(keys.k_d2c, RECORD_DIRECTION.DEVICE_TO_CONSOLE, aad, seq, message);
        if (inner === null) {
            return { kind: "ignored", why: IGNORED.AUTH_FAILED };
        }
        this.#outstanding = null;
        return { kind: "sealed", inner };
    }

    #abort(reason: ClientAbortValue): ClientEvent {
        this.#fail();
        return { kind: "aborted", reason };
    }

    #fail(): void {
        this.#forget_attempt();
        this.#erase_keys();
        this.#outstanding = null;
        this.#code = "";
        this.#phase = CLIENT_PHASE.FAILED;
    }

    #forget_attempt(): void {
        wipe(this.#attempt?.secret);
        if (this.#challenge !== null) {
            wipe(this.#challenge.attempt.secret);
            wipe(this.#challenge.proof.session_key);
        }
        this.#attempt = null;
        this.#challenge = null;
    }

    #erase_keys(): void {
        if (this.#keys !== null) {
            wipe(this.#keys.k_c2d);
            wipe(this.#keys.k_d2c);
            wipe(this.#keys.prk);
        }
        this.#keys = null;
    }
}
