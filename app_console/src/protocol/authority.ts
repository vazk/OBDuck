// Which message types may travel on which transport, and who may ask for what.
//
// The Console's half of the boundary in `docs/17-mvp-usb-protocol.md` § Local-only safety
// surfaces and in D-048. The firmware dispatcher enforces it on receive; this enforces it on
// send, so a Console cannot emit `SetCanMode` down a path that is not a directly attached
// product USB interface even by mistake.
//
// Both halves are pinned by `schema/testvectors/usb_authority_v1.json`. Neither endpoint may
// carry its own copy of the table: that file is the copy.

import { DETAIL_CODE, MESSAGE_TYPE, STATUS_CODE } from "./usb_constants";

export const TRANSPORT_ORIGIN = {
    /** The directly attached Console product CDC interface. */
    LOCAL_USB: "local_usb",
    /** Anything reached over ESP-NOW, directly or through a Bridge. */
    RADIO: "radio"
} as const;

export type TransportOriginValue = (typeof TRANSPORT_ORIGIN)[keyof typeof TRANSPORT_ORIGIN];

export const PEER_ROLE = {
    UNKNOWN: "unknown",
    CONSOLE: "console",
    GAUGE: "gauge",
    BRIDGE: "bridge"
} as const;

export type PeerRoleValue = (typeof PEER_ROLE)[keyof typeof PEER_ROLE];

const REGISTERED: ReadonlySet<number> = new Set(Object.values(MESSAGE_TYPE));

/**
 * Types accepted only on a directly attached Console product USB interface.
 *
 * `SetCanMode` and `SetDiagnosticPoller` because the specification says so outright;
 * `ExecuteCommand` because MVP gives it no radio alias; the provisioning family because MVP
 * authorizes secret provisioning through direct physical USB possession and V1 wireless
 * provisioning is a separate protocol rather than a radio alias of these types. The typed
 * object transfer and `IdentifyGauge` for the same reason (D-094): MVP's authority to install a
 * layout is physical possession of the port, and V1's radio delivery is its own path.
 */
const LOCAL_USB_ONLY: ReadonlySet<number> = new Set([
    MESSAGE_TYPE.SET_CAN_MODE,
    MESSAGE_TYPE.SET_DIAGNOSTIC_POLLER,
    MESSAGE_TYPE.EXECUTE_COMMAND,
    MESSAGE_TYPE.BEGIN_PROVISION,
    MESSAGE_TYPE.WRITE_PROVISION_CHUNK,
    MESSAGE_TYPE.GET_PROVISION_STATUS,
    MESSAGE_TYPE.COMMIT_PROVISION,
    MESSAGE_TYPE.ABORT_PROVISION,
    MESSAGE_TYPE.IDENTIFY_GAUGE,
    MESSAGE_TYPE.BEGIN_OBJECT_TRANSFER,
    MESSAGE_TYPE.WRITE_OBJECT_CHUNK,
    MESSAGE_TYPE.GET_OBJECT_TRANSFER_STATUS,
    MESSAGE_TYPE.COMMIT_OBJECT_TRANSFER,
    MESSAGE_TYPE.ABORT_OBJECT_TRANSFER,
    MESSAGE_TYPE.GET_OBJECT_STATUS
]);

/**
 * State-changing types. A Gauge peer is refused every one of them (D-048), and a reconnect keeps
 * an interrupted one for a retry. The object transfer's Begin, Write, Commit and Abort are here
 * because they change the receiver's state, though in MVP only a Gauge accepts them (D-094).
 */
const MUTATES_HUB_STATE: ReadonlySet<number> = new Set([
    MESSAGE_TYPE.BEGIN_PROVISION,
    MESSAGE_TYPE.WRITE_PROVISION_CHUNK,
    MESSAGE_TYPE.COMMIT_PROVISION,
    MESSAGE_TYPE.ABORT_PROVISION,
    MESSAGE_TYPE.SUBSCRIBE_TELEMETRY,
    MESSAGE_TYPE.UNSUBSCRIBE_TELEMETRY,
    MESSAGE_TYPE.SET_CAN_MODE,
    MESSAGE_TYPE.SET_DIAGNOSTIC_POLLER,
    MESSAGE_TYPE.EXECUTE_COMMAND,
    MESSAGE_TYPE.BEGIN_OBJECT_TRANSFER,
    MESSAGE_TYPE.WRITE_OBJECT_CHUNK,
    MESSAGE_TYPE.COMMIT_OBJECT_TRANSFER,
    MESSAGE_TYPE.ABORT_OBJECT_TRANSFER
]);

/** The typed object transfer and `IdentifyGauge`, which step 7b adds to the Console (D-094). */
const OBJECT_FAMILY: ReadonlySet<number> = new Set([
    MESSAGE_TYPE.IDENTIFY_GAUGE,
    MESSAGE_TYPE.BEGIN_OBJECT_TRANSFER,
    MESSAGE_TYPE.WRITE_OBJECT_CHUNK,
    MESSAGE_TYPE.GET_OBJECT_TRANSFER_STATUS,
    MESSAGE_TYPE.COMMIT_OBJECT_TRANSFER,
    MESSAGE_TYPE.ABORT_OBJECT_TRANSFER,
    MESSAGE_TYPE.GET_OBJECT_STATUS
]);

const HUB_ONLY: ReadonlySet<number> = new Set([
    MESSAGE_TYPE.GET_CAN_MODE,
    MESSAGE_TYPE.SET_CAN_MODE,
    MESSAGE_TYPE.SET_DIAGNOSTIC_POLLER,
    MESSAGE_TYPE.EXECUTE_COMMAND,
    MESSAGE_TYPE.SUBSCRIBE_TELEMETRY,
    MESSAGE_TYPE.UNSUBSCRIBE_TELEMETRY,
    MESSAGE_TYPE.TELEMETRY_EVENT,
    MESSAGE_TYPE.LIST_LOGS,
    MESSAGE_TYPE.OPEN_LOG,
    MESSAGE_TYPE.READ_LOG_CHUNK,
    MESSAGE_TYPE.CLOSE_LOG
]);

/**
 * The families gate G2 implements. `usb_authority_v1.json` pins this set as it stood at the
 * gate, so it does not grow: `ExecuteCommand`, which step 7 added, is in
 * `is_implemented_in_this_build()` instead. Logs close in step 8.
 */
const IMPLEMENTED_IN_G2: ReadonlySet<number> = new Set([
    MESSAGE_TYPE.HELLO,
    MESSAGE_TYPE.GET_STATUS,
    MESSAGE_TYPE.BEGIN_PROVISION,
    MESSAGE_TYPE.WRITE_PROVISION_CHUNK,
    MESSAGE_TYPE.GET_PROVISION_STATUS,
    MESSAGE_TYPE.COMMIT_PROVISION,
    MESSAGE_TYPE.ABORT_PROVISION,
    MESSAGE_TYPE.SUBSCRIBE_TELEMETRY,
    MESSAGE_TYPE.UNSUBSCRIBE_TELEMETRY,
    MESSAGE_TYPE.TELEMETRY_EVENT
]);

export const is_registered_type = (message_type: number): boolean =>
    REGISTERED.has(message_type);

export const is_local_usb_only = (message_type: number): boolean =>
    LOCAL_USB_ONLY.has(message_type);

export const mutates_hub_state = (message_type: number): boolean =>
    MUTATES_HUB_STATE.has(message_type);

export const is_hub_only = (message_type: number): boolean => HUB_ONLY.has(message_type);

export const is_implemented_in_g2 = (message_type: number): boolean =>
    IMPLEMENTED_IN_G2.has(message_type);

/**
 * What this build implements: the G2 families, `ExecuteCommand` since step 7, and the object
 * family with `IdentifyGauge` since step 7b. The same rule as the firmware dispatcher's
 * `!is_implemented_in_g2(type) && !(execute_command && commands_available())`, for a Hub whose
 * command target is wired, and its object rule for a Gauge whose object service is wired: each
 * is served by the one device that has the service (D-094), and a device without it answers
 * `NOT_IMPLEMENTED_IN_THIS_BUILD` itself.
 */
export const is_implemented_in_this_build = (message_type: number): boolean =>
    is_implemented_in_g2(message_type) ||
    message_type === MESSAGE_TYPE.EXECUTE_COMMAND ||
    OBJECT_FAMILY.has(message_type);

/** Whether a type belongs to the typed object transfer or is `IdentifyGauge` (D-094). */
export const is_object_family = (message_type: number): boolean => OBJECT_FAMILY.has(message_type);

export interface GuardResult {
    allowed: boolean;
    /** The top-level status a device answers with. `OK` when allowed. */
    status: number;
    detail_code: number;
    reason: string;
}

const ALLOWED: GuardResult = {
    allowed: true,
    status: STATUS_CODE.OK,
    detail_code: DETAIL_CODE.NONE,
    reason: ""
};

/**
 * Whether the Console may put this request on this transport at all.
 *
 * A refusal here is not a UI convenience. The device refuses the same request for the same
 * reason, and a Console that sends it anyway has told an operator that a safety surface is
 * reachable over the radio when it is not.
 */
export const guard_outbound_request = (
    message_type: number,
    origin: TransportOriginValue
): GuardResult => {
    if (!is_registered_type(message_type)) {
        return {
            allowed: false,
            status: STATUS_CODE.UNSUPPORTED,
            detail_code: DETAIL_CODE.UNKNOWN_MESSAGE_TYPE,
            reason: `message type 0x${message_type.toString(16)} is not in the frozen registry`
        };
    }
    if (is_local_usb_only(message_type) && origin !== TRANSPORT_ORIGIN.LOCAL_USB) {
        return {
            allowed: false,
            status: STATUS_CODE.PERMISSION_DENIED,
            detail_code: DETAIL_CODE.LOCAL_USB_ONLY,
            reason: "this type is accepted only on a directly attached Console product USB interface"
        };
    }
    if (!is_implemented_in_this_build(message_type)) {
        return {
            allowed: false,
            status: STATUS_CODE.UNSUPPORTED,
            detail_code: DETAIL_CODE.NOT_IMPLEMENTED_IN_THIS_BUILD,
            reason: "this message family is not implemented in this build"
        };
    }
    return ALLOWED;
};

/**
 * What a Hub dispatcher answers a peer, expressed as a pure function so the Console and the
 * firmware can be checked against the same corpus.
 *
 * The Console does not run a dispatcher — it is the client — but it must agree about where
 * the boundary is, because it is what tells an operator why a request was refused.
 */
export const expected_dispatch_refusal = (
    message_type: number,
    origin: TransportOriginValue,
    peer_role: PeerRoleValue
): GuardResult => {
    if (!is_registered_type(message_type)) {
        return {
            allowed: false,
            status: STATUS_CODE.UNSUPPORTED,
            detail_code: DETAIL_CODE.UNKNOWN_MESSAGE_TYPE,
            reason: "unregistered message type"
        };
    }
    if (is_local_usb_only(message_type) && origin !== TRANSPORT_ORIGIN.LOCAL_USB) {
        return {
            allowed: false,
            status: STATUS_CODE.PERMISSION_DENIED,
            detail_code: DETAIL_CODE.LOCAL_USB_ONLY,
            reason: "local USB only"
        };
    }
    // Transport authentication is deliberately not an input: a Gauge that proved it holds the
    // pairwise key is still a Gauge (D-048).
    if (mutates_hub_state(message_type) && peer_role === PEER_ROLE.GAUGE) {
        return {
            allowed: false,
            status: STATUS_CODE.PERMISSION_DENIED,
            detail_code: DETAIL_CODE.GAUGE_MAY_NOT_MUTATE,
            reason: "a Gauge has no Hub-mutation authority"
        };
    }
    // A Hub serves no object: its dispatcher has no object service in MVP (D-094).
    if (!is_implemented_in_this_build(message_type) || is_object_family(message_type)) {
        return {
            allowed: false,
            status: STATUS_CODE.UNSUPPORTED,
            detail_code: DETAIL_CODE.NOT_IMPLEMENTED_IN_THIS_BUILD,
            reason: "not implemented in this build"
        };
    }
    return ALLOWED;
};
