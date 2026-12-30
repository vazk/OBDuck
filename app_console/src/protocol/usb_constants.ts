// Frozen constants of the MVP Console USB product protocol.
//
// `docs/17-mvp-usb-protocol.md` is normative. Nothing here is a tuning knob: every number is
// either quoted from that document or derived from it, and the derivations are checked
// against `schema/testvectors/usb_framing_cases_v1.json` rather than trusted.

/** ASCII `O`. */
export const MAGIC_0 = 0x4f;
/** ASCII `D`. */
export const MAGIC_1 = 0x44;

export const PROTOCOL_MAJOR = 1;
export const PROTOCOL_MINOR = 0;

export const HEADER_SIZE = 16;
export const CRC_SIZE = 2;
export const MIN_DECODED_RECORD_SIZE = HEADER_SIZE + CRC_SIZE;
export const MAX_PAYLOAD_SIZE = 2048;
export const MAX_DECODED_RECORD_SIZE = 2066;
/** The COBS form without its delimiter. */
export const MAX_COBS_RECORD_SIZE = 2075;
export const MAX_WIRE_RECORD_SIZE = MAX_COBS_RECORD_SIZE + 1;

export const DELIMITER = 0x00;

/** Exactly one of the first three is set on every record. */
export const FLAG_REQUEST = 0x0001;
export const FLAG_RESPONSE = 0x0002;
export const FLAG_EVENT = 0x0004;
/** Bits 3 to 15. Zero on transmit, rejected on receive in protocol major 1. */
export const FLAG_RESERVED_MASK = 0xfff8;

/** The data cap on one provisioning chunk. */
export const MAX_PROVISION_CHUNK_BYTES = 1024;

/**
 * The frozen message registry.
 *
 * Values are permanent and are never reinterpreted within a major version. Types the Console
 * does not implement are listed because a registry with holes invites reuse.
 */
export const MESSAGE_TYPE = {
    HELLO: 0x0001,
    GET_STATUS: 0x0002,
    BEGIN_PROVISION: 0x0010,
    WRITE_PROVISION_CHUNK: 0x0011,
    GET_PROVISION_STATUS: 0x0012,
    COMMIT_PROVISION: 0x0013,
    ABORT_PROVISION: 0x0014,
    SUBSCRIBE_TELEMETRY: 0x0020,
    UNSUBSCRIBE_TELEMETRY: 0x0021,
    TELEMETRY_EVENT: 0x0022,
    IDENTIFY_GAUGE: 0x0023,
    LIST_LOGS: 0x0030,
    OPEN_LOG: 0x0031,
    READ_LOG_CHUNK: 0x0032,
    CLOSE_LOG: 0x0033,
    GET_CAN_MODE: 0x0040,
    SET_CAN_MODE: 0x0041,
    SET_DIAGNOSTIC_POLLER: 0x0042,
    EXECUTE_COMMAND: 0x0050,
    // The typed object transfer, step 7b (D-094).
    BEGIN_OBJECT_TRANSFER: 0x0060,
    WRITE_OBJECT_CHUNK: 0x0061,
    GET_OBJECT_TRANSFER_STATUS: 0x0062,
    COMMIT_OBJECT_TRANSFER: 0x0063,
    ABORT_OBJECT_TRANSFER: 0x0064,
    GET_OBJECT_STATUS: 0x0065
} as const;

export type MessageTypeValue = (typeof MESSAGE_TYPE)[keyof typeof MESSAGE_TYPE];

/** The stable top-level status codes. The same numbers as `obduck.ctl.StatusCode`. */
export const STATUS_CODE = {
    OK: 0,
    INVALID_ARGUMENT: 1,
    UNSUPPORTED: 2,
    WRONG_STATE: 3,
    PERMISSION_DENIED: 4,
    BUSY: 5,
    NOT_FOUND: 6,
    INTEGRITY_FAILED: 7,
    OUT_OF_SPACE: 8,
    REQUEST_ID_CONFLICT: 9,
    UNSUPPORTED_MAJOR: 10,
    INTERNAL_ERROR: 11
} as const;

/**
 * `detail_code` in the response preamble.
 *
 * The specification freezes the status codes and says a detail code exists; it does not
 * enumerate them, so this registry is ours. It is pinned by
 * `schema/testvectors/usb_authority_v1.json` so the Console and the firmware cannot drift.
 * Logic may branch on these; it never branches on `human_detail`.
 */
export const DETAIL_CODE = {
    NONE: 0,
    LOCAL_USB_ONLY: 1,
    GAUGE_MAY_NOT_MUTATE: 2,
    HUB_ONLY: 3,
    NOT_IMPLEMENTED_IN_THIS_BUILD: 4,
    HELLO_REQUIRED: 5,
    MALFORMED_PAYLOAD: 6,
    WRONG_TARGET: 7,
    UNSUPPORTED_BUNDLE_FORMAT: 8,
    ROLLBACK_REVISION: 9,
    BUNDLE_TOO_LARGE: 10,
    TRANSACTION_BUSY: 11,
    NO_TRANSACTION: 12,
    TRANSACTION_MISMATCH: 13,
    NON_CONTIGUOUS_CHUNK: 14,
    OVERLAP_CONFLICT: 15,
    INCOMPLETE_BUNDLE: 16,
    DIGEST_MISMATCH: 17,
    DECLARED_SIZE_MISMATCH: 18,
    DICTIONARY_MISMATCH: 19,
    RATE_REQUIRED: 20,
    INVALID_IDENTIFIER: 21,
    UNKNOWN_MESSAGE_TYPE: 22,
    /** D-068: the bundle arrived intact and a content rule refused it; human_detail names it. */
    BUNDLE_CONTENT_INVALID: 23,
    /** The bundle was acceptable and could not be persisted. Trust the next Hello, not this. */
    CONFIGURATION_STORE_FAILED: 24,
    /** D-094: an object type this device does not accept. */
    OBJECT_TYPE_UNSUPPORTED: 25,
    /** D-094: a `FACTORY` or `FAULTED` device takes no object. */
    NOT_PROVISIONED: 26,
    /** D-094: a Gauge whose panel did not identify takes no display bundle and cannot identify. */
    DISPLAY_UNAVAILABLE: 27,
    // 28 to 39: V1's end-to-end envelopes and join proof (D-097, D-098). No MVP USB request
    // answers them; a target carries them in an envelope's body or a plain refusal.
    ENVELOPE_AUTH_FAILED: 28,
    CHALLENGE_UNKNOWN: 29,
    CHALLENGE_EXPIRED: 30,
    DEADLINE_EXPIRED: 31,
    DEADLINE_TOO_FAR: 32,
    STATE_REVISION_MISMATCH: 33,
    REVISION_CONFLICT: 34,
    TRANSACTION_CONFLICT: 35,
    MEMBER_CONFLICT: 36,
    BASE_CONFIGURATION_MISMATCH: 37,
    /** Registered and never sent: an already-applied answer is `OK` / `NONE` with a field (D-098). */
    ALREADY_APPLIED: 38,
    JOIN_PROOF_INVALID: 39
} as const;

/** `obduck.ctl.ObjectType`: what an object transfer carries. In MVP only a display bundle. */
export const OBJECT_TYPE = {
    UNSPECIFIED: 0,
    SIGNAL_DICTIONARY: 1,
    VEHICLE_PROFILE: 2,
    DISPLAY_BUNDLE: 3,
    RUN_LOG: 4,
    FIRMWARE_IMAGE: 5,
    ECU_PACKAGE: 6
} as const;

/** `obduck.usb.ObjectBootOutcome`: what a device chose at boot for one object type. */
export const OBJECT_BOOT_OUTCOME = {
    UNSPECIFIED: 0,
    NONE: 1,
    ACTIVE: 2,
    FELL_BACK: 3,
    REFUSED: 4
} as const;

/** The data cap on one object chunk. A device may advertise less, which binds the Console. */
export const MAX_OBJECT_CHUNK_BYTES = 1024;

/** `IdentifyGaugeRequest.duration_ms` is clamped to this; 0 ends identification. */
export const MAX_IDENTIFY_DURATION_MS = 30000;

/** `obduck.ctl.DeviceRole`. */
export const DEVICE_ROLE = {
    UNSPECIFIED: 0,
    HUB: 1,
    BRIDGE: 2,
    GAUGE: 3,
    SERVICE_TOOL: 4
} as const;

/** `obduck.usb.ProvisioningState`. */
export const PROVISIONING_STATE = {
    UNSPECIFIED: 0,
    FACTORY: 1,
    PROVISIONED: 2,
    PENDING_TRANSACTION: 3,
    /** The stored configuration failed validation at boot (D-087). */
    FAULTED: 4
} as const;

/**
 * The bounds from `schema/usb.options`.
 *
 * They are repeated here because the Console decodes the same messages the firmware does and
 * must refuse an over-long field for the same reason: a truncated identifier that still
 * compares equal to something is how the wrong unit gets provisioned. `messages.test.ts`
 * drives them from the committed vectors, so a bound that drifts from the options file fails
 * a test rather than being discovered at a bench.
 */
export const BOUNDS = {
    HUMAN_DETAIL: 96,
    VERSION_STRING: 32,
    /** D-093: Hello's hardware string is the one a bundle names, so it has that size. */
    HARDWARE_REVISION: 32,
    HARDWARE_STRING: 32,
    DEVICE_ID: 16,
    PROJECT_ID: 16,
    TRANSACTION_ID: 16,
    BOOT_NONCE: 16,
    SHA256: 32,
    MAC_ADDRESS: 6,
    CHUNK_DATA: MAX_PROVISION_CHUNK_BYTES,
    /** D-081: one topic, which carries at most 16 slots (D-055). */
    TELEMETRY_SIGNALS: 16,
    ACQUISITION_GROUPS: 8,
    /** The typed object transfer (D-094). */
    OBJECT_CHUNK_DATA: MAX_OBJECT_CHUNK_BYTES,
    OBJECT_ID: 32,
    SUPPORTED_FORMATS: 4,
    BOOT_DETAIL: 32
} as const;
