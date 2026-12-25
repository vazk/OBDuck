#pragma once

// The frozen message registry from docs/17-mvp-usb-protocol.md § Message registry, and the
// per-type properties the dispatcher enforces.
//
// The numbers are the same numbers as `UsbMessageType` in schema/usb.proto. They are
// duplicated here rather than generated because the registry is frozen and because the
// dispatcher must answer UNSUPPORTED for a type no protobuf definition exists for — a table
// generated only from the payload schema could not name such a type. The shared vector file
// schema/testvectors/usb_authority_v1.json pins both copies plus the Console's, so a
// divergence fails a test in every endpoint rather than being discovered on a bench.

#include <cstdint>

namespace obduck {
namespace usb_protocol {

enum class MessageType : uint16_t {
    HELLO = 0x0001,
    GET_STATUS = 0x0002,

    BEGIN_PROVISION = 0x0010,
    WRITE_PROVISION_CHUNK = 0x0011,
    GET_PROVISION_STATUS = 0x0012,
    COMMIT_PROVISION = 0x0013,
    ABORT_PROVISION = 0x0014,

    SUBSCRIBE_TELEMETRY = 0x0020,
    UNSUBSCRIBE_TELEMETRY = 0x0021,
    TELEMETRY_EVENT = 0x0022,
    IDENTIFY_GAUGE = 0x0023,

    LIST_LOGS = 0x0030,
    OPEN_LOG = 0x0031,
    READ_LOG_CHUNK = 0x0032,
    CLOSE_LOG = 0x0033,

    GET_CAN_MODE = 0x0040,
    SET_CAN_MODE = 0x0041,
    SET_DIAGNOSTIC_POLLER = 0x0042,

    EXECUTE_COMMAND = 0x0050,

    // The typed object transfer (D-094, docs/17 § Object transfer and layout install).
    BEGIN_OBJECT_TRANSFER = 0x0060,
    WRITE_OBJECT_CHUNK = 0x0061,
    GET_OBJECT_TRANSFER_STATUS = 0x0062,
    COMMIT_OBJECT_TRANSFER = 0x0063,
    ABORT_OBJECT_TRANSFER = 0x0064,
    GET_OBJECT_STATUS = 0x0065
};

// docs/17-mvp-usb-protocol.md § Request, response, and event rules. The same numbers as
// obduck.ctl.StatusCode in schema/control.proto: one operation has one result vocabulary.
enum class StatusCode : uint32_t {
    OK = 0,
    INVALID_ARGUMENT = 1,
    UNSUPPORTED = 2,
    WRONG_STATE = 3,
    PERMISSION_DENIED = 4,
    BUSY = 5,
    NOT_FOUND = 6,
    INTEGRITY_FAILED = 7,
    OUT_OF_SPACE = 8,
    REQUEST_ID_CONFLICT = 9,
    UNSUPPORTED_MAJOR = 10,
    INTERNAL_ERROR = 11
};

// True when the type appears in the frozen registry. An unregistered type is answered
// UNSUPPORTED after framing and version validation, never reinterpreted.
bool is_registered_type(uint16_t message_type);

// docs/17-mvp-usb-protocol.md § Local-only safety surfaces, and § Live telemetry and
// commands for ExecuteCommand: these are accepted only on a directly attached Console
// product USB interface. There is no radio message that tunnels or aliases them, so a
// radio-facing dispatcher refuses them whatever the peer's credentials say.
bool is_local_usb_only(uint16_t message_type);

// One of the six object-transfer types, 0x0060 to 0x0065 (D-094). A dispatcher serves them
// only when it was built with an ObjectService (object_service.hpp).
bool is_object_transfer_type(uint16_t message_type);

// Types that change Hub state. D-048: Hub firmware refuses one of these from a Gauge even
// when its pairwise transport authentication is valid. Authority is granted, never claimed
// (invariant 6). The object transfer's Begin, Write, Commit and Abort are here too: the
// registry calls the property "mutates_hub_state" and it is what makes a type state-changing
// everywhere - the Hello gate, the per-connection result cache and the Gauge refusal.
bool mutates_hub_state(uint16_t message_type);

// Types only a Hub implements. A Gauge answers UNSUPPORTED rather than pretending.
bool is_hub_only(uint16_t message_type);

// Whether a device of this kind serves the type. A Hub serves every type; the receive-only
// Bridge (D-069) also serves the telemetry subscription, from the Hub's radio broadcast, and
// no other Hub-only type - ExecuteCommand above all, which exists in MVP only on the Hub's
// direct USB dispatcher. A Gauge serves no Hub-only type. `is_hub_only` stays the frozen
// registry property usb_authority_v1.json pins; this is the role rule built on it.
bool is_served_by(uint16_t message_type, uint32_t device_kind);

// True for the families gate G2 implements. A registered type outside that set is answered
// UNSUPPORTED: a receiver never treats a type it cannot execute as a success.
bool is_implemented_in_g2(uint16_t message_type);

}  // namespace usb_protocol
}  // namespace obduck
