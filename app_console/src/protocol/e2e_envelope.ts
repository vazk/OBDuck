// The V1 end-to-end envelopes, the Console's end: vector classes 10 (Console ↔ Hub roster and
// runtime control) and 11 (Console ↔ Gauge management).
//
// `docs/14-wire-format.md` § V1 end-to-end envelopes — frozen is normative (D-097, D-098).
// `schema/testvectors/admin_envelope_v1.json` and `management_envelope_v1.json` pin it; the Hub
// and the Gauge firmware run the same files as targets.
//
// What is here, in the order a request travels:
//
//   - **Keys.** Purpose- and direction-separated HKDF-SHA-256 keys from `project_admin_key`
//     (roster and runtime, each way) and from one Gauge's `device_management_root`, D-044's
//     rules: one Extract under a SHA-256 salt that binds the project and the target, one labelled
//     Expand per key, nothing sliced.
//   - **The envelope.** A 52-byte cleartext header that is the AAD, then ChaCha20-Poly1305 of
//     the body under a random 12-byte nonce. A sender whose random source fails sends nothing.
//   - **The Console's builders.** Each refuses what the Console may not send: a kind that is not
//     the purpose's request, a body over 512 bytes, a transaction ID that is not 16 nonzero
//     bytes, member or peer content the target would refuse, a roster expiry more than 600 s
//     past the challenge, and a runtime deadline more than 10 s past the Hub uptime the Console
//     last read. The target refuses most of these too; refusing here means the Console never asks.
//   - **Reading an answer (D-098).** A sealed answer that opens, under the purpose's
//     target → Console key, and names this request is an outcome. Everything else is not: a plain
//     `CommandResult` refusal is unauthenticated, since the Bridge could drop a sealed `OK` and
//     forge one, so it is shown as an unverified report from the path and settles nothing; a
//     sealed answer that echoes another request's challenge, transaction or request ID is a
//     replay and settles nothing; and a sealed `STATE_REVISION_MISMATCH` does not say whether an
//     earlier copy of the command applied, so it asks for a sealed `GetStatus`. An already-applied
//     answer is `OK` / `NONE` with its field set.
//
// No I/O, no clock and no key storage: `project_admin_key` reaches these functions as bytes and
// is not in the secret store yet (V1-B2). Nothing in a production flow calls this module yet.

import { createHash, createHmac, hkdfSync, randomBytes } from "node:crypto";

import { aead_open, aead_seal, AEAD_NONCE_SIZE, AEAD_TAG_SIZE } from "./aead";
import {
    ADMIN_BOUNDS,
    AdminDecodeError,
    decode_challenge,
    decode_management_result,
    decode_roster_result,
    decode_runtime_result,
    encode_challenge_request,
    encode_management_request,
    encode_roster_request,
    encode_runtime_command
} from "./admin_messages";
import type {
    Challenge,
    InstallManagerPeer,
    ManagementResult,
    RosterOp,
    RosterResult,
    RuntimeResult,
    StageMember
} from "./admin_messages";
import { build_command_request, CommandDecodeError, decode_command_result } from "./commands";
import type { CommandKind, CommandRefusalValue, CommandRequest, CommandResult } from "./commands";
import type { StatusReport } from "./messages";
import { DETAIL_CODE, DEVICE_ROLE, STATUS_CODE } from "./usb_constants";

// --- constants -------------------------------------------------------------------

export const E2E_MAGIC = 0xae;
export const E2E_MAJOR = 1;
export const E2E_MINOR = 0;
export const E2E_HEADER_SIZE = 52;
export const E2E_TAG_SIZE = AEAD_TAG_SIZE;
export const E2E_NONCE_SIZE = AEAD_NONCE_SIZE;
export const E2E_MAX_BODY_SIZE = 512;
export const E2E_MAX_ENVELOPE_SIZE = E2E_HEADER_SIZE + E2E_MAX_BODY_SIZE + E2E_TAG_SIZE;
export const E2E_MIN_ENVELOPE_SIZE = E2E_HEADER_SIZE + E2E_TAG_SIZE;
export const E2E_ID_SIZE = 16;
export const E2E_KEY_SIZE = 32;

export const PURPOSE = {
    ROSTER: 0x01,
    RUNTIME: 0x02,
    MANAGEMENT: 0x03
} as const;

export type PurposeValue = (typeof PURPOSE)[keyof typeof PURPOSE];

export const DIRECTION = {
    CONSOLE_TO_TARGET: 0x01,
    TARGET_TO_CONSOLE: 0x02
} as const;

export const ROSTER_KIND = {
    ADMIN_CHALLENGE_REQUEST: 0x01,
    ADMIN_CHALLENGE: 0x02,
    ROSTER_REQUEST: 0x03,
    ROSTER_RESULT: 0x04
} as const;

export const RUNTIME_KIND = {
    RUNTIME_COMMAND: 0x01,
    RUNTIME_RESULT: 0x02
} as const;

export const MANAGEMENT_KIND = {
    MANAGEMENT_CHALLENGE_REQUEST: 0x01,
    MANAGEMENT_CHALLENGE: 0x02,
    MANAGEMENT_REQUEST: 0x03,
    MANAGEMENT_RESULT: 0x04
} as const;

const REQUEST_KINDS: Readonly<Record<PurposeValue, readonly number[]>> = {
    [PURPOSE.ROSTER]: [ROSTER_KIND.ADMIN_CHALLENGE_REQUEST, ROSTER_KIND.ROSTER_REQUEST],
    [PURPOSE.RUNTIME]: [RUNTIME_KIND.RUNTIME_COMMAND],
    [PURPOSE.MANAGEMENT]: [MANAGEMENT_KIND.MANAGEMENT_CHALLENGE_REQUEST, MANAGEMENT_KIND.MANAGEMENT_REQUEST]
};

const ANSWER_KIND_OF_REQUEST: Readonly<Record<PurposeValue, Readonly<Record<number, number>>>> = {
    [PURPOSE.ROSTER]: {
        [ROSTER_KIND.ADMIN_CHALLENGE_REQUEST]: ROSTER_KIND.ADMIN_CHALLENGE,
        [ROSTER_KIND.ROSTER_REQUEST]: ROSTER_KIND.ROSTER_RESULT
    },
    [PURPOSE.RUNTIME]: { [RUNTIME_KIND.RUNTIME_COMMAND]: RUNTIME_KIND.RUNTIME_RESULT },
    [PURPOSE.MANAGEMENT]: {
        [MANAGEMENT_KIND.MANAGEMENT_CHALLENGE_REQUEST]: MANAGEMENT_KIND.MANAGEMENT_CHALLENGE,
        [MANAGEMENT_KIND.MANAGEMENT_REQUEST]: MANAGEMENT_KIND.MANAGEMENT_RESULT
    }
};

export const is_request_kind = (purpose: number, kind: number): boolean =>
    (REQUEST_KINDS[purpose as PurposeValue] ?? []).includes(kind);

/** The answer kind a target seals for a request kind, or null when `kind` is not a request. */
export const answer_kind_of = (purpose: number, kind: number): number | null =>
    ANSWER_KIND_OF_REQUEST[purpose as PurposeValue]?.[kind] ?? null;

/** A challenge lives 60 s on the target's uptime; a roster expiry is at most 600 s ahead. */
export const CHALLENGE_LIFETIME_US = 60_000_000;
export const ROSTER_EXPIRY_MAX_US = 600_000_000;
/** The Hub refuses a runtime deadline more than 30 s ahead; the Console sets at most 10 s. */
export const RUNTIME_DEADLINE_MAX_US = 30_000_000;
export const CONSOLE_DEADLINE_MAX_US = 10_000_000;

export const GAUGE_ADDRESS_FIRST = 0x20;
export const GAUGE_ADDRESS_LAST = 0x3f;
export const HUB_LOGICAL_ADDRESS = 0x01;

// --- keys ------------------------------------------------------------------------

export const LABEL_ADMIN_SALT = "OBDuck/project-admin/salt/v1";
export const LABEL_ROSTER_C2H = "OBDuck/project-admin/roster/console-to-hub/v1";
export const LABEL_ROSTER_H2C = "OBDuck/project-admin/roster/hub-to-console/v1";
export const LABEL_RUNTIME_C2H = "OBDuck/project-admin/runtime/console-to-hub/v1";
export const LABEL_RUNTIME_H2C = "OBDuck/project-admin/runtime/hub-to-console/v1";
export const LABEL_MANAGEMENT_SALT = "OBDuck/device-management/salt/v1";
export const LABEL_MANAGEMENT_C2D = "OBDuck/device-management/console-to-device/v1";
export const LABEL_MANAGEMENT_D2C = "OBDuck/device-management/device-to-console/v1";

export interface AdminKeys {
    readonly salt: Uint8Array;
    readonly prk: Uint8Array;
    readonly roster_c2h: Uint8Array;
    readonly roster_h2c: Uint8Array;
    readonly runtime_c2h: Uint8Array;
    readonly runtime_h2c: Uint8Array;
}

export interface ManagementKeys {
    readonly salt: Uint8Array;
    readonly prk: Uint8Array;
    readonly mgmt_c2d: Uint8Array;
    readonly mgmt_d2c: Uint8Array;
}

const label_bytes = (label: string): Buffer => Buffer.concat([Buffer.from(label, "ascii"), Buffer.of(0)]);

const require_size = (value: Uint8Array, size: number, name: string): void => {
    if (value.length !== size) {
        throw new RangeError(`${name} must be ${size} bytes, got ${value.length}`);
    }
};

const kdf_salt = (label: string, project_id: Uint8Array, target_id: Uint8Array): Uint8Array =>
    new Uint8Array(createHash("sha256").update(label_bytes(label)).update(project_id).update(target_id).digest());

const kdf_expand = (root: Uint8Array, salt: Uint8Array, label: string): Uint8Array =>
    // hkdfSync is Extract then Expand: each key is its own labelled Expand of the same PRK.
    new Uint8Array(hkdfSync("sha256", root, salt, label_bytes(label), E2E_KEY_SIZE));

/** Class 10's four keys. IDs are raw 16 bytes; the salt is never zero and never skipped. */
export const derive_admin_keys = (
    project_admin_key: Uint8Array,
    project_id: Uint8Array,
    hub_id: Uint8Array
): AdminKeys => {
    require_size(project_admin_key, E2E_KEY_SIZE, "project_admin_key");
    require_size(project_id, E2E_ID_SIZE, "project_id");
    require_size(hub_id, E2E_ID_SIZE, "hub_id");
    const salt = kdf_salt(LABEL_ADMIN_SALT, project_id, hub_id);
    return {
        salt,
        prk: new Uint8Array(createHmac("sha256", salt).update(project_admin_key).digest()),
        roster_c2h: kdf_expand(project_admin_key, salt, LABEL_ROSTER_C2H),
        roster_h2c: kdf_expand(project_admin_key, salt, LABEL_ROSTER_H2C),
        runtime_c2h: kdf_expand(project_admin_key, salt, LABEL_RUNTIME_C2H),
        runtime_h2c: kdf_expand(project_admin_key, salt, LABEL_RUNTIME_H2C)
    };
};

/** Class 11's two keys, from one Gauge's own root. */
export const derive_management_keys = (
    device_management_root: Uint8Array,
    project_id: Uint8Array,
    device_id: Uint8Array
): ManagementKeys => {
    require_size(device_management_root, E2E_KEY_SIZE, "device_management_root");
    require_size(project_id, E2E_ID_SIZE, "project_id");
    require_size(device_id, E2E_ID_SIZE, "device_id");
    const salt = kdf_salt(LABEL_MANAGEMENT_SALT, project_id, device_id);
    return {
        salt,
        prk: new Uint8Array(createHmac("sha256", salt).update(device_management_root).digest()),
        mgmt_c2d: kdf_expand(device_management_root, salt, LABEL_MANAGEMENT_C2D),
        mgmt_d2c: kdf_expand(device_management_root, salt, LABEL_MANAGEMENT_D2C)
    };
};

/**
 * One purpose's exchange with one target, from the Console's side: where it goes and the one
 * key each direction uses. A key of one purpose cannot open another's envelope, and the
 * Console seals with `console_to_target` only and opens with `target_to_console` only, so an
 * answer cannot be reflected as a request.
 */
export interface E2eRoute {
    readonly purpose: PurposeValue;
    readonly project_id: Uint8Array;
    readonly target_id: Uint8Array;
    readonly console_to_target: Uint8Array;
    readonly target_to_console: Uint8Array;
}

export const roster_route = (keys: AdminKeys, project_id: Uint8Array, hub_id: Uint8Array): E2eRoute => ({
    purpose: PURPOSE.ROSTER,
    project_id: Uint8Array.from(project_id),
    target_id: Uint8Array.from(hub_id),
    console_to_target: keys.roster_c2h,
    target_to_console: keys.roster_h2c
});

export const runtime_route = (keys: AdminKeys, project_id: Uint8Array, hub_id: Uint8Array): E2eRoute => ({
    purpose: PURPOSE.RUNTIME,
    project_id: Uint8Array.from(project_id),
    target_id: Uint8Array.from(hub_id),
    console_to_target: keys.runtime_c2h,
    target_to_console: keys.runtime_h2c
});

export const management_route = (keys: ManagementKeys, project_id: Uint8Array, device_id: Uint8Array): E2eRoute => ({
    purpose: PURPOSE.MANAGEMENT,
    project_id: Uint8Array.from(project_id),
    target_id: Uint8Array.from(device_id),
    console_to_target: keys.mgmt_c2d,
    target_to_console: keys.mgmt_d2c
});

// --- the envelope ----------------------------------------------------------------

export interface EnvelopeHeader {
    magic: number;
    major: number;
    minor: number;
    purpose: number;
    direction: number;
    kind: number;
    body_length: number;
    project_id: Uint8Array;
    target_id: Uint8Array;
    nonce: Uint8Array;
}

export const write_envelope_header = (header: EnvelopeHeader): Uint8Array => {
    require_size(header.project_id, E2E_ID_SIZE, "project_id");
    require_size(header.target_id, E2E_ID_SIZE, "target_id");
    require_size(header.nonce, E2E_NONCE_SIZE, "nonce");
    const out = new Uint8Array(E2E_HEADER_SIZE);
    const view = new DataView(out.buffer);
    out[0] = header.magic;
    out[1] = header.major;
    out[2] = header.minor;
    out[3] = header.purpose;
    out[4] = header.direction;
    out[5] = header.kind;
    view.setUint16(6, header.body_length, true);
    out.set(header.project_id, 8);
    out.set(header.target_id, 24);
    out.set(header.nonce, 40);
    return out;
};

/**
 * Seals `body` under `key` with exactly the header given: no policy, no random draw. The
 * Console's builders below call it; a vector runner calls it to reproduce an envelope the
 * Console would refuse to send.
 */
export const seal_envelope = (header: Omit<EnvelopeHeader, "body_length">, key: Uint8Array, body: Uint8Array): Uint8Array => {
    const head = write_envelope_header({ ...header, body_length: body.length });
    const sealed = aead_seal(key, header.nonce, head, body);
    const out = new Uint8Array(head.length + sealed.length);
    out.set(head, 0);
    out.set(sealed, head.length);
    return out;
};

export const ENVELOPE_FAULT = {
    /** Shorter than 68 bytes, the wrong magic, or a body length that is not what arrived. */
    MALFORMED: "malformed",
    UNSUPPORTED_MAJOR: "unsupported_major"
} as const;

export type EnvelopeFaultValue = (typeof ENVELOPE_FAULT)[keyof typeof ENVELOPE_FAULT];

export type ParsedEnvelope =
    | { ok: true; header: EnvelopeHeader; aad: Uint8Array; sealed: Uint8Array }
    | { ok: false; fault: EnvelopeFaultValue };

/** The header checks a target makes first, in docs/14's order (1 to 3). */
export const parse_envelope = (data: Uint8Array): ParsedEnvelope => {
    if (data.length < E2E_MIN_ENVELOPE_SIZE || data[0] !== E2E_MAGIC) {
        return { ok: false, fault: ENVELOPE_FAULT.MALFORMED };
    }
    if (data[1] !== E2E_MAJOR) {
        return { ok: false, fault: ENVELOPE_FAULT.UNSUPPORTED_MAJOR };
    }
    const view = new DataView(data.buffer, data.byteOffset, data.byteLength);
    const body_length = view.getUint16(6, true);
    if (body_length > E2E_MAX_BODY_SIZE || data.length !== E2E_HEADER_SIZE + body_length + E2E_TAG_SIZE) {
        return { ok: false, fault: ENVELOPE_FAULT.MALFORMED };
    }
    return {
        ok: true,
        header: {
            magic: data[0] as number,
            major: data[1] as number,
            minor: data[2] as number,
            purpose: data[3] as number,
            direction: data[4] as number,
            kind: data[5] as number,
            body_length,
            project_id: data.slice(8, 24),
            target_id: data.slice(24, 40),
            nonce: data.slice(40, 52)
        },
        aad: data.slice(0, E2E_HEADER_SIZE),
        sealed: data.slice(E2E_HEADER_SIZE)
    };
};

const same_bytes = (left: Uint8Array, right: Uint8Array): boolean =>
    left.length === right.length && left.every((value, index) => value === right[index]);

const is_zero = (value: Uint8Array): boolean => value.every((byte) => byte === 0);

// --- sealing a request -------------------------------------------------------------

/** Why the Console would not build an envelope. Stable names for callers and tests. */
export const E2E_REFUSAL = {
    NOT_A_REQUEST_KIND: "not_a_request_kind",
    WRONG_PURPOSE: "wrong_purpose",
    BODY_TOO_LARGE: "body_too_large",
    RANDOM_SOURCE_FAILED: "random_source_failed",
    CHALLENGE_INVALID: "challenge_invalid",
    TRANSACTION_ID_INVALID: "transaction_id_invalid",
    REVISION_NOT_ABOVE: "revision_not_above",
    EXPIRY_NOT_AHEAD: "expiry_not_ahead",
    EXPIRY_TOO_FAR: "expiry_too_far",
    NO_OP: "no_op",
    MEMBER_INVALID: "member_invalid",
    PEER_INVALID: "peer_invalid",
    BASE_CONFIGURATION_INVALID: "base_configuration_invalid",
    COMMAND_REFUSED: "command_refused",
    DEADLINE_INVALID: "deadline_invalid",
    DEADLINE_TOO_FAR: "deadline_too_far",
    HUB_UPTIME_UNKNOWN: "hub_uptime_unknown",
    UNSPECIFIED_COMMAND: "unspecified_command"
} as const;

export type E2eRefusalValue = (typeof E2E_REFUSAL)[keyof typeof E2E_REFUSAL];

export type E2eBuild<P> =
    | { ok: true; envelope: Uint8Array; pending: P }
    | { ok: false; refusal: E2eRefusalValue; reason: string; command_refusal?: CommandRefusalValue };

/** Draws `count` bytes. The default is the operating system's CSPRNG. */
export type RandomSource = (count: number) => Uint8Array;

export const default_random_source: RandomSource = (count) => Uint8Array.from(randomBytes(count));

const refuse = <P>(refusal: E2eRefusalValue, reason: string): E2eBuild<P> => ({ ok: false, refusal, reason });

/**
 * Seals a Console → target request on `route` under a fresh random nonce. Refuses a kind that
 * is not one of the purpose's requests and a body over 512 bytes, and sends nothing when the
 * random source fails (throws, or returns the wrong length).
 */
export const seal_console_request = <P>(
    route: E2eRoute,
    kind: number,
    body: Uint8Array,
    pending: P,
    random: RandomSource = default_random_source
): E2eBuild<P> => {
    if (!is_request_kind(route.purpose, kind)) {
        return refuse(E2E_REFUSAL.NOT_A_REQUEST_KIND, `kind 0x${kind.toString(16)} is not a request of purpose ${route.purpose}`);
    }
    if (body.length > E2E_MAX_BODY_SIZE) {
        return refuse(E2E_REFUSAL.BODY_TOO_LARGE, `a body is at most ${E2E_MAX_BODY_SIZE} bytes, this one is ${body.length}`);
    }
    let nonce: Uint8Array;
    try {
        nonce = random(E2E_NONCE_SIZE);
    } catch (error) {
        return refuse(E2E_REFUSAL.RANDOM_SOURCE_FAILED, `the random source failed: ${String(error)}`);
    }
    if (nonce.length !== E2E_NONCE_SIZE) {
        return refuse(E2E_REFUSAL.RANDOM_SOURCE_FAILED, `the random source returned ${nonce.length} bytes`);
    }
    const envelope = seal_envelope(
        {
            magic: E2E_MAGIC,
            major: E2E_MAJOR,
            minor: E2E_MINOR,
            purpose: route.purpose,
            direction: DIRECTION.CONSOLE_TO_TARGET,
            kind,
            project_id: route.project_id,
            target_id: route.target_id,
            nonce
        },
        route.console_to_target,
        body
    );
    return { ok: true, envelope, pending };
};

// --- the Console's builders ----------------------------------------------------------

/** What a challenge request leaves pending: the purpose it was asked on. */
export interface PendingChallenge {
    readonly purpose: PurposeValue;
}

/** What a roster or management request leaves pending: the identities its answer must echo. */
export interface PendingTransaction {
    readonly challenge_id: Uint8Array;
    readonly transaction_id: Uint8Array;
}

/** What a runtime command leaves pending. */
export interface PendingRuntime {
    readonly request_id: number;
    /** Null only for a request this Console would not build, as a vector replays one. */
    readonly command: CommandKind | null;
    readonly deadline_uptime_us: number;
}

export const build_challenge_request = (route: E2eRoute, random?: RandomSource): E2eBuild<PendingChallenge> => {
    if (route.purpose === PURPOSE.RUNTIME) {
        return refuse(E2E_REFUSAL.WRONG_PURPOSE, "runtime control has no challenge");
    }
    const kind = route.purpose === PURPOSE.ROSTER ? ROSTER_KIND.ADMIN_CHALLENGE_REQUEST : MANAGEMENT_KIND.MANAGEMENT_CHALLENGE_REQUEST;
    return seal_console_request(route, kind, encode_challenge_request(), { purpose: route.purpose }, random);
};

const challenge_problem = (challenge: Challenge): string | null => {
    if (challenge.challenge_id.length !== ADMIN_BOUNDS.CHALLENGE_ID || challenge.boot_nonce.length !== ADMIN_BOUNDS.BOOT_NONCE) {
        return "a challenge carries a 16-byte ID and the target's 16-byte boot nonce";
    }
    return null;
};

const transaction_problem = (transaction_id: Uint8Array): string | null =>
    transaction_id.length === ADMIN_BOUNDS.TRANSACTION_ID && !is_zero(transaction_id)
        ? null
        : "transaction_id must be 16 random bytes, not all zero";

const is_unicast_mac = (mac: Uint8Array): boolean =>
    mac.length === ADMIN_BOUNDS.MAC && !is_zero(mac) && ((mac[0] as number) & 0x01) === 0;

const is_device_id = (id: Uint8Array): boolean => id.length === E2E_ID_SIZE && !is_zero(id);

const is_root = (root: Uint8Array): boolean => root.length === ADMIN_BOUNDS.PAIR_ROOT && !is_zero(root);

/** docs/14 roster check 9's content rules, which the Console checks before it asks. */
export const stage_member_problem = (member: StageMember, hub_id: Uint8Array): string | null => {
    if (!is_device_id(member.device_id) || same_bytes(member.device_id, hub_id)) {
        return "device_id must be a nonzero 16-byte ID that is not the Hub's";
    }
    if (!is_unicast_mac(member.factory_mac)) {
        return "factory_mac must be a unicast, nonzero MAC";
    }
    if (member.role !== DEVICE_ROLE.GAUGE) {
        return "role must be DEVICE_ROLE_GAUGE";
    }
    if (!is_root(member.pair_root)) {
        return "pair_root must be 32 bytes, not all zero";
    }
    if (member.logical_address < GAUGE_ADDRESS_FIRST || member.logical_address > GAUGE_ADDRESS_LAST) {
        return "logical_address must be 0x20 to 0x3F (D-084)";
    }
    if (member.configuration_sha256.length !== ADMIN_BOUNDS.SHA256) {
        return "configuration_sha256 must be 32 bytes";
    }
    return null;
};

/** docs/14 management check 7's peer rules. */
export const manager_peer_problem = (peer: InstallManagerPeer, gauge_id: Uint8Array): string | null => {
    if (!is_device_id(peer.hub_device_id) || same_bytes(peer.hub_device_id, gauge_id)) {
        return "hub_device_id must be a nonzero 16-byte ID that is not the Gauge's";
    }
    if (!is_unicast_mac(peer.hub_mac)) {
        return "hub_mac must be a unicast, nonzero MAC";
    }
    if (peer.hub_logical_address !== HUB_LOGICAL_ADDRESS) {
        return "hub_logical_address must be 0x01";
    }
    if (!is_root(peer.a_to_c_pair_root)) {
        return "a_to_c_pair_root must be 32 bytes, not all zero";
    }
    return null;
};

export interface RosterDraft {
    /** The sealed `AdminChallenge` this request answers: its ID and boot nonce are copied. */
    challenge: Challenge;
    current_revision: number;
    next_revision: number;
    transaction_id: Uint8Array;
    /** The pending record's expiry on A's uptime. */
    expires_uptime_us: number;
    op: RosterOp | null;
}

/**
 * A `RosterRequest` bound to `draft.challenge`. The expiry must lie after the challenge was
 * issued and at most 600 s after it: A's uptime when it reads the request is no earlier than
 * the challenge's, so such an expiry is never more than 600 s ahead of it.
 */
export const build_roster_request = (
    route: E2eRoute,
    draft: RosterDraft,
    random?: RandomSource
): E2eBuild<PendingTransaction> => {
    if (route.purpose !== PURPOSE.ROSTER) {
        return refuse(E2E_REFUSAL.WRONG_PURPOSE, "a RosterRequest travels on the roster purpose");
    }
    const challenge_trouble = challenge_problem(draft.challenge);
    if (challenge_trouble !== null) {
        return refuse(E2E_REFUSAL.CHALLENGE_INVALID, challenge_trouble);
    }
    const transaction_trouble = transaction_problem(draft.transaction_id);
    if (transaction_trouble !== null) {
        return refuse(E2E_REFUSAL.TRANSACTION_ID_INVALID, transaction_trouble);
    }
    if (draft.next_revision <= draft.current_revision) {
        return refuse(E2E_REFUSAL.REVISION_NOT_ABOVE, "next_revision must be above current_revision");
    }
    if (draft.expires_uptime_us <= draft.challenge.uptime_us) {
        return refuse(E2E_REFUSAL.EXPIRY_NOT_AHEAD, "the pending record's expiry is already past on A's uptime");
    }
    if (draft.expires_uptime_us > draft.challenge.uptime_us + ROSTER_EXPIRY_MAX_US) {
        return refuse(E2E_REFUSAL.EXPIRY_TOO_FAR, "a pending record expires at most 600 s ahead");
    }
    if (draft.op === null) {
        return refuse(E2E_REFUSAL.NO_OP, "a RosterRequest carries an op");
    }
    if (draft.op.kind === "stage_member") {
        const member_trouble = stage_member_problem(draft.op.stage_member, route.target_id);
        if (member_trouble !== null) {
            return refuse(E2E_REFUSAL.MEMBER_INVALID, member_trouble);
        }
    }
    const body = encode_roster_request({
        challenge_id: draft.challenge.challenge_id,
        boot_nonce: draft.challenge.boot_nonce,
        current_revision: draft.current_revision,
        next_revision: draft.next_revision,
        transaction_id: draft.transaction_id,
        expires_uptime_us: draft.expires_uptime_us,
        op: draft.op
    });
    const pending: PendingTransaction = {
        challenge_id: Uint8Array.from(draft.challenge.challenge_id),
        transaction_id: Uint8Array.from(draft.transaction_id)
    };
    return seal_console_request(route, ROSTER_KIND.ROSTER_REQUEST, body, pending, random);
};

export interface ManagementDraft {
    challenge: Challenge;
    current_revision: number;
    next_revision: number;
    transaction_id: Uint8Array;
    base_configuration_sha256: Uint8Array;
    install_manager_peer: InstallManagerPeer;
}

export const build_management_request = (
    route: E2eRoute,
    draft: ManagementDraft,
    random?: RandomSource
): E2eBuild<PendingTransaction> => {
    if (route.purpose !== PURPOSE.MANAGEMENT) {
        return refuse(E2E_REFUSAL.WRONG_PURPOSE, "a ManagementRequest travels on the management purpose");
    }
    const challenge_trouble = challenge_problem(draft.challenge);
    if (challenge_trouble !== null) {
        return refuse(E2E_REFUSAL.CHALLENGE_INVALID, challenge_trouble);
    }
    const transaction_trouble = transaction_problem(draft.transaction_id);
    if (transaction_trouble !== null) {
        return refuse(E2E_REFUSAL.TRANSACTION_ID_INVALID, transaction_trouble);
    }
    if (draft.next_revision <= draft.current_revision) {
        return refuse(E2E_REFUSAL.REVISION_NOT_ABOVE, "next_revision must be above current_revision");
    }
    if (draft.base_configuration_sha256.length !== ADMIN_BOUNDS.SHA256) {
        return refuse(E2E_REFUSAL.BASE_CONFIGURATION_INVALID, "base_configuration_sha256 must be 32 bytes");
    }
    const peer_trouble = manager_peer_problem(draft.install_manager_peer, route.target_id);
    if (peer_trouble !== null) {
        return refuse(E2E_REFUSAL.PEER_INVALID, peer_trouble);
    }
    const body = encode_management_request({
        challenge_id: draft.challenge.challenge_id,
        boot_nonce: draft.challenge.boot_nonce,
        current_revision: draft.current_revision,
        next_revision: draft.next_revision,
        transaction_id: draft.transaction_id,
        base_configuration_sha256: draft.base_configuration_sha256,
        op: { kind: "install_manager_peer", install_manager_peer: draft.install_manager_peer }
    });
    const pending: PendingTransaction = {
        challenge_id: Uint8Array.from(draft.challenge.challenge_id),
        transaction_id: Uint8Array.from(draft.transaction_id)
    };
    return seal_console_request(route, MANAGEMENT_KIND.MANAGEMENT_REQUEST, body, pending, random);
};

export interface RuntimeDraft {
    request: CommandRequest;
    expected_state_revision: number;
    /** On A's uptime. 0 for `GetStatus`. */
    deadline_uptime_us: number;
}

export interface RuntimeContext {
    /** This Console's own ID, the `sender_id` (D-084 (4)). */
    console_sender_id: Uint8Array;
    /** A's uptime as last read from a sealed `GetStatus`, or null before one. */
    hub_uptime_us: number | null;
}

/**
 * A `RuntimeCommand` around a `CommandRequest` that `commands.ts`'s builder accepts: this
 * Console's sender ID, a nonzero request ID, a command, 16-byte IDs, and the wildcard nonce on
 * `GetStatus` only. `GetStatus` carries deadline 0. Any other command needs A's uptime from a
 * sealed `GetStatus` and a deadline after it by at most 10 s.
 *
 * `GetLogStatus` is refused: docs/14 gives it deadline 0 while A's check 5 refuses a past
 * deadline for everything but `GetStatus`, so as written it can never succeed. That is an open
 * point for the owner, and log commands travel only from V1-B4.
 */
export const build_runtime_command = (
    route: E2eRoute,
    draft: RuntimeDraft,
    context: RuntimeContext,
    random?: RandomSource
): E2eBuild<PendingRuntime> => {
    if (route.purpose !== PURPOSE.RUNTIME) {
        return refuse(E2E_REFUSAL.WRONG_PURPOSE, "a RuntimeCommand travels on the runtime purpose");
    }
    const checked = build_command_request(draft.request, {
        header_request_id: draft.request.request_id,
        console_sender_id: context.console_sender_id
    });
    if (!checked.ok) {
        return { ok: false, refusal: E2E_REFUSAL.COMMAND_REFUSED, reason: checked.reason, command_refusal: checked.refusal };
    }
    const command = draft.request.command;
    if (command === null) {
        return refuse(E2E_REFUSAL.COMMAND_REFUSED, "a CommandRequest with no command is refused");
    }
    if (command.kind === "get_log_status") {
        return refuse(E2E_REFUSAL.UNSPECIFIED_COMMAND, "GetLogStatus's deadline rule is not yet consistent in docs/14");
    }
    if (command.kind === "get_status") {
        if (draft.deadline_uptime_us !== 0) {
            return refuse(E2E_REFUSAL.DEADLINE_INVALID, "GetStatus carries deadline 0");
        }
    } else {
        if (context.hub_uptime_us === null) {
            return refuse(E2E_REFUSAL.HUB_UPTIME_UNKNOWN, "a deadline needs A's uptime from a sealed GetStatus first");
        }
        if (draft.deadline_uptime_us <= context.hub_uptime_us) {
            return refuse(E2E_REFUSAL.DEADLINE_INVALID, "the deadline is not after A's last known uptime");
        }
        if (draft.deadline_uptime_us > context.hub_uptime_us + CONSOLE_DEADLINE_MAX_US) {
            return refuse(E2E_REFUSAL.DEADLINE_TOO_FAR, "the Console sets a deadline at most 10 s ahead");
        }
    }
    let body: Uint8Array;
    try {
        body = encode_runtime_command({
            deadline_uptime_us: draft.deadline_uptime_us,
            expected_state_revision: draft.expected_state_revision,
            request: draft.request
        });
    } catch (error) {
        return refuse(E2E_REFUSAL.DEADLINE_INVALID, String(error));
    }
    const pending: PendingRuntime = {
        request_id: draft.request.request_id,
        command: command.kind,
        deadline_uptime_us: draft.deadline_uptime_us
    };
    return seal_console_request(route, RUNTIME_KIND.RUNTIME_COMMAND, body, pending, random);
};

// --- opening an answer -----------------------------------------------------------------

export const ANSWER_FAULT = {
    MALFORMED: "malformed",
    UNSUPPORTED_MAJOR: "unsupported_major",
    WRONG_ROUTE: "wrong_route",
    NOT_AN_ANSWER: "not_an_answer",
    WRONG_PURPOSE: "wrong_purpose",
    WRONG_KIND: "wrong_kind",
    AUTH_FAILED: "auth_failed"
} as const;

export type AnswerFaultValue = (typeof ANSWER_FAULT)[keyof typeof ANSWER_FAULT];

export type OpenedAnswer = { ok: true; kind: number; body: Uint8Array } | { ok: false; fault: AnswerFaultValue };

/**
 * Opens a target → Console envelope on `route` that answers a request of `request_kind`:
 * the target's own header checks, then the direction, purpose and kind an answer to this
 * request carries, then the tag under the purpose's target → Console key. The Console never
 * opens with its Console → target key, so its own request reflected back does not open.
 */
export const open_target_answer = (route: E2eRoute, request_kind: number, data: Uint8Array): OpenedAnswer => {
    const parsed = parse_envelope(data);
    if (!parsed.ok) {
        return {
            ok: false,
            fault: parsed.fault === ENVELOPE_FAULT.UNSUPPORTED_MAJOR ? ANSWER_FAULT.UNSUPPORTED_MAJOR : ANSWER_FAULT.MALFORMED
        };
    }
    const header = parsed.header;
    if (!same_bytes(header.project_id, route.project_id) || !same_bytes(header.target_id, route.target_id)) {
        return { ok: false, fault: ANSWER_FAULT.WRONG_ROUTE };
    }
    if (header.direction !== DIRECTION.TARGET_TO_CONSOLE) {
        return { ok: false, fault: ANSWER_FAULT.NOT_AN_ANSWER };
    }
    if (header.purpose !== route.purpose) {
        return { ok: false, fault: ANSWER_FAULT.WRONG_PURPOSE };
    }
    if (header.kind !== answer_kind_of(route.purpose, request_kind)) {
        return { ok: false, fault: ANSWER_FAULT.WRONG_KIND };
    }
    const body = aead_open(route.target_to_console, header.nonce, parsed.aad, parsed.sealed);
    if (body === null) {
        return { ok: false, fault: ANSWER_FAULT.AUTH_FAILED };
    }
    return { ok: true, kind: header.kind, body };
};

// --- what an answer settles (D-098) ----------------------------------------------------

/** What reached the Console for one request: a sealed envelope, a plain refusal, or nothing. */
export type E2eAnswer =
    | { kind: "sealed"; envelope: Uint8Array }
    | { kind: "plain"; command_result: Uint8Array }
    | { kind: "none" };

export const UNSETTLED = {
    /** Nothing came back. */
    NO_ANSWER: "no_answer",
    /** A plain `CommandResult`: unauthenticated, an unverified report from the path. */
    PLAIN_REFUSAL: "plain_refusal",
    /** Sealed bytes that do not open on this route, or a body that does not decode or breaks
     * D-090's rule that an `OK` carries `NONE`. */
    UNREADABLE_ANSWER: "unreadable_answer",
    /** Authentic, and for another request: its echoed challenge, transaction or request ID is
     * not this one's. A sealed answer replayed by the path. */
    UNBOUND_ANSWER: "unbound_answer",
    /** A sealed `STATE_REVISION_MISMATCH`: an earlier copy may have applied. Read `GetStatus`. */
    NEEDS_STATUS_READ: "needs_status_read"
} as const;

export type UnsettledValue = (typeof UNSETTLED)[keyof typeof UNSETTLED];

export type E2eOutcome<T> =
    | { settled: true; status: number; detail_code: number; already_applied: boolean; body: T }
    | {
          settled: false;
          reason: UnsettledValue;
          /** A plain refusal's fields, shown as a report from the path and never acted on. */
          unverified: CommandResult | null;
          /** The sealed body, when there was one that opened and decoded. */
          body: T | null;
          /** Why sealed bytes were unreadable, for a log. */
          detail?: string;
      };

const unsettled = <T>(reason: UnsettledValue, body: NoInfer<T> | null = null, detail?: string): E2eOutcome<T> =>
    detail === undefined
        ? { settled: false, reason, unverified: null, body }
        : { settled: false, reason, unverified: null, body, detail };

/** The cases every reader shares: nothing, a plain refusal, or sealed bytes that do not open. */
const open_or_unsettled = <T>(
    route: E2eRoute,
    request_kind: number,
    answer: E2eAnswer
): { opened: Uint8Array } | { outcome: E2eOutcome<T> } => {
    if (answer.kind === "none") {
        return { outcome: unsettled<T>(UNSETTLED.NO_ANSWER) };
    }
    if (answer.kind === "plain") {
        let unverified: CommandResult | null = null;
        try {
            unverified = decode_command_result(answer.command_result);
        } catch (error) {
            if (!(error instanceof CommandDecodeError)) {
                throw error;
            }
        }
        return { outcome: { settled: false, reason: UNSETTLED.PLAIN_REFUSAL, unverified, body: null } };
    }
    const opened = open_target_answer(route, request_kind, answer.envelope);
    if (!opened.ok) {
        return { outcome: unsettled<T>(UNSETTLED.UNREADABLE_ANSWER, null, opened.fault) };
    }
    return { opened: opened.body };
};

/** D-090 part 3 and D-098: every `OK` carries `NONE`, and only an `OK` is already applied. */
const result_rule_problem = (status: number, detail_code: number, already_applied: boolean): string | null => {
    if (status === STATUS_CODE.OK && detail_code !== DETAIL_CODE.NONE) {
        return "an OK answer carries detail NONE";
    }
    if (already_applied && status !== STATUS_CODE.OK) {
        return "only an OK answer is already applied";
    }
    return null;
};

const decode_or_null = <T>(decode: () => T): { value: T } | { error: string } => {
    try {
        return { value: decode() };
    } catch (error) {
        if (error instanceof AdminDecodeError) {
            return { error: error.message };
        }
        throw error;
    }
};

/** An `AdminChallenge` or `ManagementChallenge`: settled once it opens and names a challenge. */
export const read_challenge_answer = (route: E2eRoute, answer: E2eAnswer): E2eOutcome<Challenge> => {
    const request_kind = route.purpose === PURPOSE.ROSTER ? ROSTER_KIND.ADMIN_CHALLENGE_REQUEST : MANAGEMENT_KIND.MANAGEMENT_CHALLENGE_REQUEST;
    const step = open_or_unsettled<Challenge>(route, request_kind, answer);
    if ("outcome" in step) {
        return step.outcome;
    }
    const message = route.purpose === PURPOSE.ROSTER ? "obduck.admin.AdminChallenge" : "obduck.admin.ManagementChallenge";
    const decoded = decode_or_null(() => decode_challenge(step.opened, message));
    if ("error" in decoded) {
        return unsettled(UNSETTLED.UNREADABLE_ANSWER, null, decoded.error);
    }
    const challenge = decoded.value;
    const trouble = challenge_problem(challenge);
    if (trouble !== null || challenge.expires_uptime_us <= challenge.uptime_us) {
        return unsettled(UNSETTLED.UNREADABLE_ANSWER, challenge, trouble ?? "a challenge that has already expired");
    }
    return { settled: true, status: STATUS_CODE.OK, detail_code: DETAIL_CODE.NONE, already_applied: false, body: challenge };
};

const bound_to = (pending: PendingTransaction, challenge_id: Uint8Array, transaction_id: Uint8Array): boolean =>
    same_bytes(challenge_id, pending.challenge_id) && same_bytes(transaction_id, pending.transaction_id);

/**
 * The answer to a `RosterRequest`. A sealed result is an outcome only when it echoes this
 * request's challenge and transaction: a challenge is one-use, so no earlier answer echoes it.
 * A plain refusal or no answer is settled by resending the same request under a fresh
 * challenge, which a Hub that applied it answers `OK` with `already_applied`.
 */
export const read_roster_answer = (
    route: E2eRoute,
    pending: PendingTransaction,
    answer: E2eAnswer
): E2eOutcome<RosterResult> => {
    const step = open_or_unsettled<RosterResult>(route, ROSTER_KIND.ROSTER_REQUEST, answer);
    if ("outcome" in step) {
        return step.outcome;
    }
    const decoded = decode_or_null(() => decode_roster_result(step.opened));
    if ("error" in decoded) {
        return unsettled(UNSETTLED.UNREADABLE_ANSWER, null, decoded.error);
    }
    const result = decoded.value;
    const trouble = result_rule_problem(result.status, result.detail_code, result.already_applied);
    if (trouble !== null) {
        return unsettled(UNSETTLED.UNREADABLE_ANSWER, result, trouble);
    }
    if (!bound_to(pending, result.challenge_id, result.transaction_id)) {
        return unsettled(UNSETTLED.UNBOUND_ANSWER, result);
    }
    return { settled: true, status: result.status, detail_code: result.detail_code, already_applied: result.already_applied, body: result };
};

/** The answer to a `ManagementRequest`, by the same rules as a roster answer. */
export const read_management_answer = (
    route: E2eRoute,
    pending: PendingTransaction,
    answer: E2eAnswer
): E2eOutcome<ManagementResult> => {
    const step = open_or_unsettled<ManagementResult>(route, MANAGEMENT_KIND.MANAGEMENT_REQUEST, answer);
    if ("outcome" in step) {
        return step.outcome;
    }
    const decoded = decode_or_null(() => decode_management_result(step.opened));
    if ("error" in decoded) {
        return unsettled(UNSETTLED.UNREADABLE_ANSWER, null, decoded.error);
    }
    const result = decoded.value;
    const trouble = result_rule_problem(result.status, result.detail_code, result.already_applied);
    if (trouble !== null) {
        return unsettled(UNSETTLED.UNREADABLE_ANSWER, result, trouble);
    }
    if (!bound_to(pending, result.challenge_id, result.transaction_id)) {
        return unsettled(UNSETTLED.UNBOUND_ANSWER, result);
    }
    return { settled: true, status: result.status, detail_code: result.detail_code, already_applied: result.already_applied, body: result };
};

/**
 * The answer to a `RuntimeCommand`. Bound by the request ID, which a resend keeps and the
 * Hub's cache keys on. A sealed `STATE_REVISION_MISMATCH` is not an outcome: the Console reads
 * `GetStatus` once the deadline has passed and sees whether its desired state holds. A sealed
 * `OK` to `GetStatus` carries the report.
 */
export const read_runtime_answer = (
    route: E2eRoute,
    pending: PendingRuntime,
    answer: E2eAnswer
): E2eOutcome<RuntimeResult> => {
    const step = open_or_unsettled<RuntimeResult>(route, RUNTIME_KIND.RUNTIME_COMMAND, answer);
    if ("outcome" in step) {
        return step.outcome;
    }
    const decoded = decode_or_null(() => decode_runtime_result(step.opened));
    if ("error" in decoded) {
        return unsettled(UNSETTLED.UNREADABLE_ANSWER, null, decoded.error);
    }
    const body = decoded.value;
    const result = body.result;
    if (result === null) {
        return unsettled(UNSETTLED.UNREADABLE_ANSWER, body, "a RuntimeResult carries its CommandResult");
    }
    const trouble = result_rule_problem(result.status, result.detail_code, false);
    if (trouble !== null) {
        return unsettled(UNSETTLED.UNREADABLE_ANSWER, body, trouble);
    }
    if (result.request_id !== pending.request_id) {
        return unsettled(UNSETTLED.UNBOUND_ANSWER, body);
    }
    if (pending.command === "get_status" && result.status === STATUS_CODE.OK && body.status === null) {
        return unsettled(UNSETTLED.UNREADABLE_ANSWER, body, "GetStatus's OK carries the StatusReport");
    }
    if (result.status === STATUS_CODE.WRONG_STATE && result.detail_code === DETAIL_CODE.STATE_REVISION_MISMATCH) {
        return unsettled(UNSETTLED.NEEDS_STATUS_READ, body);
    }
    return { settled: true, status: result.status, detail_code: result.detail_code, already_applied: false, body };
};

// --- the Hub as the Console last read it ------------------------------------------------

/**
 * A's boot nonce, uptime and state revision as the Console last read them from sealed answers:
 * a `GetStatus` report sets all three; a sealed `OK` result moves the state revision; a sealed
 * `WRONG_STATE` / `NONE` to a command that carried the known nonce forgets it, as
 * `BootNonceTracker` does on USB (D-083). Plain refusals never reach it.
 */
export class HubRuntimeView {
    #boot_nonce: Uint8Array | null = null;
    #uptime_us: number | null = null;
    #state_revision: number | null = null;
    #project_revision: number | null = null;

    get boot_nonce(): Uint8Array | null {
        return this.#boot_nonce === null ? null : Uint8Array.from(this.#boot_nonce);
    }

    get uptime_us(): number | null {
        return this.#uptime_us;
    }

    get state_revision(): number | null {
        return this.#state_revision;
    }

    get project_revision(): number | null {
        return this.#project_revision;
    }

    on_settled(pending: PendingRuntime, sent_boot_nonce: Uint8Array, outcome: E2eOutcome<RuntimeResult>): void {
        if (!outcome.settled) {
            return;
        }
        const report: StatusReport | null = outcome.body.status;
        if (pending.command === "get_status" && outcome.status === STATUS_CODE.OK && report !== null) {
            this.#boot_nonce = Uint8Array.from(report.boot_nonce);
            this.#uptime_us = report.uptime_us;
            this.#state_revision = report.state_revision;
            this.#project_revision = report.project_revision;
            return;
        }
        if (outcome.status === STATUS_CODE.OK && outcome.body.result !== null) {
            this.#state_revision = outcome.body.result.state_revision;
            return;
        }
        if (
            outcome.status === STATUS_CODE.WRONG_STATE &&
            outcome.detail_code === DETAIL_CODE.NONE &&
            this.#boot_nonce !== null &&
            same_bytes(sent_boot_nonce, this.#boot_nonce)
        ) {
            this.#boot_nonce = null;
            this.#uptime_us = null;
            this.#state_revision = null;
        }
    }
}

/**
 * Whether the Console may report a runtime command as timed out: only once A's uptime, as the
 * Console estimates it, has passed the command's deadline, so no command reported as failed
 * can still run (docs/14). Until then a missing or plain answer stays unknown.
 */
export const timeout_reportable = (deadline_uptime_us: number, estimated_hub_uptime_us: number): boolean =>
    estimated_hub_uptime_us > deadline_uptime_us;

/**
 * Whether a sealed `GetStatus` report shows a command's desired state, which is how the
 * Console settles a runtime command whose answer was lost, plain, or `STATE_REVISION_MISMATCH`
 * (D-098). Null when the report cannot tell: it carries streaming and logging, not the plan.
 */
export const desired_state_holds = (command: CommandRequest["command"], report: StatusReport): boolean | null => {
    if (command === null) {
        return null;
    }
    switch (command.kind) {
        case "set_streaming":
            return report.streaming === command.args.enabled;
        case "start_log":
            return report.logging;
        case "stop_log":
            return !report.logging;
        default:
            return null;
    }
};
