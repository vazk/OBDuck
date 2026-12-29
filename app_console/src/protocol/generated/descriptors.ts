// GENERATED FILE - DO NOT EDIT.
//
// Written by tools/gen_ts_proto.py from schema/control.proto, usb.proto and their .options.
// Regenerate with `python3 tools/gen_ts_proto.py`; `--check` fails when this file
// is stale. Everything here is derived from the .proto and its .options; change
// those, not this.

//
// What the generated encode/decode does NOT do, in one table.
//
// 1. A known field arriving with the wrong wire type is skipped by the generated
//    decode(), because the protobuf specification permits that. This protocol
//    refuses it - D-053, and the wrong_wire_type_for_known_field case in the
//    rejected corpus. `wire_types` is what a decoder checks before decoding.
// 2. Nothing generated enforces a length. nanopb enforces every max_size and
//    max_count on the firmware, so the Console enforces the same numbers here.
//    A string bound is the character budget: one less than the .options
//    max_size, which sizes a C array that also holds a terminator.
// 3. A well-formed varint may still be out of its field's domain. `bits` says how
//    wide that domain is, so a 2^32 on a uint32 field is refused rather than
//    silently truncated - the uint32_field_beyond_32_bits case in the corpus.
//
// A field number absent from a message's entry is unknown, and an unknown field is
// skipped rather than refused - that is what lets a newer minor add one (D-053).

/** One field of one message: everything about it the wire code has to know. */
export interface FieldSpec {
    /** The field's name in the .proto, for error messages. */
    readonly name: string;
    /** Every wire type this field may legally arrive with. */
    readonly wire_types: readonly number[];
    /** How the field is shaped, which decides what its bound counts. */
    readonly shape: "scalar" | "string" | "bytes" | "message" | "repeated";
    /** 32 or 64: how wide a varint field's domain is, each element's for a repeated
     * one. Absent when not a varint. */
    readonly bits?: 32 | 64;
    /** The submessage's full name, so a walker can recurse into it. */
    readonly message?: string;
    /** Characters, bytes or elements. Absent when the field is not bounded. */
    readonly bound?: number;
}

/** Field number to its specification. */
export type MessageSpec = Readonly<Record<number, FieldSpec>>;

const OBDUCK_CTL_ADD_LOG_MARKER_COMMAND: MessageSpec = {
    1: { name: "kind", wire_types: [0], shape: "scalar", bits: 32 },
};

const OBDUCK_CTL_COMMAND_REQUEST: MessageSpec = {
    1: { name: "sender_id", wire_types: [2], shape: "bytes", bound: 16 },
    2: { name: "request_id", wire_types: [0], shape: "scalar", bits: 32 },
    3: { name: "project_revision", wire_types: [0], shape: "scalar", bits: 32 },
    4: { name: "boot_nonce", wire_types: [2], shape: "bytes", bound: 16 },
    10: { name: "get_status", wire_types: [2], shape: "message", message: "obduck.ctl.GetStatusCommand" },
    11: { name: "set_streaming", wire_types: [2], shape: "message", message: "obduck.ctl.SetStreamingCommand" },
    12: { name: "select_telemetry_plan", wire_types: [2], shape: "message", message: "obduck.ctl.SelectTelemetryPlanCommand" },
    13: { name: "start_log", wire_types: [2], shape: "message", message: "obduck.ctl.StartLogCommand" },
    14: { name: "stop_log", wire_types: [2], shape: "message", message: "obduck.ctl.StopLogCommand" },
    15: { name: "add_log_marker", wire_types: [2], shape: "message", message: "obduck.ctl.AddLogMarkerCommand" },
    16: { name: "get_log_status", wire_types: [2], shape: "message", message: "obduck.ctl.GetLogStatusCommand" },
};

const OBDUCK_CTL_COMMAND_RESULT: MessageSpec = {
    1: { name: "request_id", wire_types: [0], shape: "scalar", bits: 32 },
    2: { name: "status", wire_types: [0], shape: "scalar", bits: 32 },
    3: { name: "detail_code", wire_types: [0], shape: "scalar", bits: 32 },
    4: { name: "state_revision", wire_types: [0], shape: "scalar", bits: 32 },
    5: { name: "human_detail", wire_types: [2], shape: "string", bound: 96 },
};

const OBDUCK_CTL_CTL_ENVELOPE: MessageSpec = {
    1: { name: "msg_type", wire_types: [0], shape: "scalar", bits: 32 },
    2: { name: "critical", wire_types: [0], shape: "scalar", bits: 32 },
    3: { name: "body", wire_types: [2], shape: "bytes", bound: 1034 },
};

const OBDUCK_CTL_DEVICE_INFO: MessageSpec = {
    1: { name: "device_id", wire_types: [2], shape: "bytes", bound: 16 },
    2: { name: "role", wire_types: [0], shape: "scalar", bits: 32 },
    3: { name: "fw_version", wire_types: [2], shape: "string", bound: 32 },
    4: { name: "build_id", wire_types: [2], shape: "string", bound: 48 },
    5: { name: "proto_version", wire_types: [0], shape: "scalar", bits: 32 },
    6: { name: "dictionary_sha256", wire_types: [2], shape: "bytes", bound: 32 },
    7: { name: "capabilities", wire_types: [0], shape: "scalar", bits: 64 },
    8: { name: "hw_rev", wire_types: [2], shape: "string", bound: 24 },
};

const OBDUCK_CTL_ECHO_REQUEST: MessageSpec = {
    1: { name: "sequence", wire_types: [0], shape: "scalar", bits: 32 },
    2: { name: "payload", wire_types: [2], shape: "bytes", bound: 1024 },
};

const OBDUCK_CTL_ECHO_RESPONSE: MessageSpec = {
    1: { name: "sequence", wire_types: [0], shape: "scalar", bits: 32 },
    2: { name: "payload", wire_types: [2], shape: "bytes", bound: 1024 },
};

const OBDUCK_CTL_GET_LOG_STATUS_COMMAND: MessageSpec = {
};

const OBDUCK_CTL_GET_STATUS_COMMAND: MessageSpec = {
};

const OBDUCK_CTL_LOG_STATUS: MessageSpec = {
    1: { name: "active", wire_types: [0], shape: "scalar", bits: 32 },
    2: { name: "log_id", wire_types: [2], shape: "bytes", bound: 16 },
    3: { name: "label", wire_types: [2], shape: "string", bound: 32 },
    4: { name: "plan_id", wire_types: [0], shape: "scalar", bits: 32 },
    5: { name: "started_monotonic_us", wire_types: [0], shape: "scalar", bits: 64 },
    6: { name: "bytes_written", wire_types: [0], shape: "scalar", bits: 64 },
    7: { name: "marker_count", wire_types: [0], shape: "scalar", bits: 32 },
    8: { name: "stop_reason", wire_types: [0], shape: "scalar", bits: 32 },
    9: { name: "dictionary_sha256", wire_types: [2], shape: "bytes", bound: 32 },
};

const OBDUCK_CTL_OBJECT_MANIFEST: MessageSpec = {
    1: { name: "object_id", wire_types: [2], shape: "bytes", bound: 32 },
    2: { name: "object_type", wire_types: [0], shape: "scalar", bits: 32 },
    3: { name: "target_device_id", wire_types: [2], shape: "bytes", bound: 16 },
    4: { name: "target_hw", wire_types: [2], shape: "string", bound: 32 },
    5: { name: "format_version", wire_types: [0], shape: "scalar", bits: 32 },
    6: { name: "encoded_size", wire_types: [0], shape: "scalar", bits: 64 },
    7: { name: "decoded_size_limit", wire_types: [0], shape: "scalar", bits: 64 },
    8: { name: "sha256", wire_types: [2], shape: "bytes", bound: 32 },
};

const OBDUCK_CTL_SELECT_TELEMETRY_PLAN_COMMAND: MessageSpec = {
    1: { name: "plan_id", wire_types: [0], shape: "scalar", bits: 32 },
};

const OBDUCK_CTL_SET_STREAMING_COMMAND: MessageSpec = {
    1: { name: "enabled", wire_types: [0], shape: "scalar", bits: 32 },
};

const OBDUCK_CTL_START_LOG_COMMAND: MessageSpec = {
    1: { name: "plan_id", wire_types: [0], shape: "scalar", bits: 32 },
    2: { name: "label", wire_types: [2], shape: "string", bound: 32 },
};

const OBDUCK_CTL_STATUS_REPORT: MessageSpec = {
    1: { name: "project_id", wire_types: [2], shape: "bytes", bound: 16 },
    2: { name: "hub_device_id", wire_types: [2], shape: "bytes", bound: 16 },
    3: { name: "project_revision", wire_types: [0], shape: "scalar", bits: 32 },
    4: { name: "state_revision", wire_types: [0], shape: "scalar", bits: 32 },
    5: { name: "boot_nonce", wire_types: [2], shape: "bytes", bound: 16 },
    6: { name: "can_mode", wire_types: [0], shape: "scalar", bits: 32 },
    7: { name: "streaming", wire_types: [0], shape: "scalar", bits: 32 },
    8: { name: "logging", wire_types: [0], shape: "scalar", bits: 32 },
    9: { name: "storage_fault", wire_types: [0], shape: "scalar", bits: 32 },
    10: { name: "configuration_fault", wire_types: [0], shape: "scalar", bits: 32 },
    11: { name: "dictionary_sha256", wire_types: [2], shape: "bytes", bound: 32 },
    12: { name: "last_error", wire_types: [0], shape: "scalar", bits: 32 },
    13: { name: "fw_version", wire_types: [2], shape: "string", bound: 32 },
    14: { name: "uptime_us", wire_types: [0], shape: "scalar", bits: 64 },
};

const OBDUCK_CTL_STOP_LOG_COMMAND: MessageSpec = {
};

const OBDUCK_DISPLAY_BOUNDS: MessageSpec = {
    1: { name: "x", wire_types: [0], shape: "scalar", bits: 32 },
    2: { name: "y", wire_types: [0], shape: "scalar", bits: 32 },
    3: { name: "width", wire_types: [0], shape: "scalar", bits: 32 },
    4: { name: "height", wire_types: [0], shape: "scalar", bits: 32 },
};

const OBDUCK_DISPLAY_CHANNEL: MessageSpec = {
    1: { name: "label", wire_types: [2], shape: "string", bound: 15 },
    2: { name: "signal_name", wire_types: [2], shape: "string", bound: 39 },
    3: { name: "source_unit", wire_types: [2], shape: "string", bound: 11 },
    4: { name: "unit", wire_types: [0], shape: "scalar", bits: 32 },
    5: { name: "gain", wire_types: [5], shape: "scalar" },
    6: { name: "offset", wire_types: [5], shape: "scalar" },
    7: { name: "minimum", wire_types: [5], shape: "scalar" },
    8: { name: "maximum", wire_types: [5], shape: "scalar" },
    9: { name: "decimals", wire_types: [0], shape: "scalar", bits: 32 },
    10: { name: "dirty_epsilon", wire_types: [5], shape: "scalar" },
    11: { name: "warn_lo", wire_types: [5], shape: "scalar" },
    12: { name: "warn_hi", wire_types: [5], shape: "scalar" },
    13: { name: "target", wire_types: [5], shape: "scalar" },
    14: { name: "origin", wire_types: [5], shape: "scalar" },
};

const OBDUCK_DISPLAY_COLORS: MessageSpec = {
    1: { name: "background_rgb", wire_types: [0], shape: "scalar", bits: 32 },
    2: { name: "foreground_rgb", wire_types: [0], shape: "scalar", bits: 32 },
    3: { name: "accent_rgb", wire_types: [0], shape: "scalar", bits: 32 },
    4: { name: "muted_rgb", wire_types: [0], shape: "scalar", bits: 32 },
    5: { name: "warning_rgb", wire_types: [0], shape: "scalar", bits: 32 },
};

const OBDUCK_DISPLAY_COLORS_V2: MessageSpec = {
    1: { name: "background_rgb", wire_types: [0], shape: "scalar", bits: 32 },
    2: { name: "foreground_rgb", wire_types: [0], shape: "scalar", bits: 32 },
    3: { name: "accent_rgb", wire_types: [0], shape: "scalar", bits: 32 },
    4: { name: "muted_rgb", wire_types: [0], shape: "scalar", bits: 32 },
    5: { name: "warning_rgb", wire_types: [0], shape: "scalar", bits: 32 },
    6: { name: "track_rgb", wire_types: [0], shape: "scalar", bits: 32 },
    7: { name: "accent2_rgb", wire_types: [0], shape: "scalar", bits: 32 },
};

const OBDUCK_DISPLAY_DISPLAY_BUNDLE: MessageSpec = {
    1: { name: "format_version", wire_types: [0], shape: "scalar", bits: 32 },
    2: { name: "target_device_id", wire_types: [2], shape: "bytes", bound: 16 },
    3: { name: "target_hardware", wire_types: [2], shape: "string", bound: 32 },
    4: { name: "display_profile", wire_types: [0], shape: "scalar", bits: 32 },
    5: { name: "dictionary_sha256", wire_types: [2], shape: "bytes", bound: 32 },
    6: { name: "follow_group", wire_types: [0], shape: "scalar", bits: 32 },
    7: { name: "default_view_index", wire_types: [0], shape: "scalar", bits: 32 },
    8: { name: "styles", wire_types: [2], shape: "repeated", message: "obduck.display.Style", bound: 16 },
    9: { name: "views", wire_types: [2], shape: "repeated", message: "obduck.display.View", bound: 8 },
};

const OBDUCK_DISPLAY_DISPLAY_BUNDLE_V2: MessageSpec = {
    1: { name: "format_version", wire_types: [0], shape: "scalar", bits: 32 },
    2: { name: "target_device_id", wire_types: [2], shape: "bytes", bound: 16 },
    3: { name: "target_hardware", wire_types: [2], shape: "string", bound: 32 },
    4: { name: "display_profile", wire_types: [0], shape: "scalar", bits: 32 },
    5: { name: "dictionary_sha256", wire_types: [2], shape: "bytes", bound: 32 },
    6: { name: "follow_group", wire_types: [0], shape: "scalar", bits: 32 },
    7: { name: "default_view_index", wire_types: [0], shape: "scalar", bits: 32 },
    8: { name: "styles", wire_types: [2], shape: "repeated", message: "obduck.display.StyleV2", bound: 16 },
    9: { name: "views", wire_types: [2], shape: "repeated", message: "obduck.display.ViewV2", bound: 8 },
    10: { name: "brightness_percent", wire_types: [0], shape: "scalar", bits: 32 },
};

const OBDUCK_DISPLAY_POINT: MessageSpec = {
    1: { name: "x", wire_types: [5], shape: "scalar" },
    2: { name: "y", wire_types: [5], shape: "scalar" },
};

const OBDUCK_DISPLAY_SCALE: MessageSpec = {
    1: { name: "minimum", wire_types: [5], shape: "scalar" },
    2: { name: "maximum", wire_types: [5], shape: "scalar" },
    3: { name: "decimals", wire_types: [0], shape: "scalar", bits: 32 },
    4: { name: "dirty_epsilon", wire_types: [5], shape: "scalar" },
};

const OBDUCK_DISPLAY_SIGNAL_BINDING: MessageSpec = {
    1: { name: "signal_name", wire_types: [2], shape: "string", bound: 39 },
    2: { name: "expected_unit", wire_types: [2], shape: "string", bound: 11 },
};

const OBDUCK_DISPLAY_STYLE: MessageSpec = {
    1: { name: "kind", wire_types: [0], shape: "scalar", bits: 32 },
    2: { name: "colors", wire_types: [2], shape: "message", message: "obduck.display.Colors" },
};

const OBDUCK_DISPLAY_STYLE_V2: MessageSpec = {
    2: { name: "colors", wire_types: [2], shape: "message", message: "obduck.display.ColorsV2" },
    3: { name: "style", wire_types: [0], shape: "scalar", bits: 32 },
    4: { name: "value_font", wire_types: [0], shape: "scalar", bits: 32 },
    5: { name: "light_face", wire_types: [0], shape: "scalar", bits: 32 },
};

const OBDUCK_DISPLAY_VIEW: MessageSpec = {
    1: { name: "name", wire_types: [2], shape: "string", bound: 23 },
    2: { name: "widgets", wire_types: [2], shape: "repeated", message: "obduck.display.Widget", bound: 8 },
};

const OBDUCK_DISPLAY_VIEW_V2: MessageSpec = {
    1: { name: "name", wire_types: [2], shape: "string", bound: 23 },
    2: { name: "widgets", wire_types: [2], shape: "repeated", message: "obduck.display.WidgetV2", bound: 8 },
    3: { name: "channels", wire_types: [2], shape: "repeated", message: "obduck.display.Channel", bound: 16 },
    4: { name: "reference_points", wire_types: [2], shape: "repeated", message: "obduck.display.Point", bound: 102 },
};

const OBDUCK_DISPLAY_WIDGET: MessageSpec = {
    1: { name: "kind", wire_types: [0], shape: "scalar", bits: 32 },
    2: { name: "style_index", wire_types: [0], shape: "scalar", bits: 32 },
    3: { name: "label", wire_types: [2], shape: "string", bound: 15 },
    4: { name: "signal", wire_types: [2], shape: "message", message: "obduck.display.SignalBinding" },
    5: { name: "scale", wire_types: [2], shape: "message", message: "obduck.display.Scale" },
    6: { name: "bounds", wire_types: [2], shape: "message", message: "obduck.display.Bounds" },
};

const OBDUCK_DISPLAY_WIDGET_V2: MessageSpec = {
    1: { name: "kind", wire_types: [0], shape: "scalar", bits: 32 },
    2: { name: "style_index", wire_types: [0], shape: "scalar", bits: 32 },
    6: { name: "bounds", wire_types: [2], shape: "message", message: "obduck.display.Bounds" },
    7: { name: "channel_count", wire_types: [0], shape: "scalar", bits: 32 },
    8: { name: "variant", wire_types: [0], shape: "scalar", bits: 32 },
    9: { name: "flags", wire_types: [0], shape: "scalar", bits: 32 },
    10: { name: "param", wire_types: [0], shape: "scalar", bits: 32 },
    11: { name: "reference_point_count", wire_types: [0], shape: "scalar", bits: 32 },
};

const OBDUCK_PROVISIONING_PROVISIONING_BUNDLE: MessageSpec = {
    1: { name: "format_version", wire_types: [0], shape: "scalar", bits: 32 },
    2: { name: "project_id", wire_types: [2], shape: "bytes", bound: 16 },
    3: { name: "project_revision", wire_types: [0], shape: "scalar", bits: 32 },
    4: { name: "device_id", wire_types: [2], shape: "bytes", bound: 16 },
    5: { name: "role", wire_types: [0], shape: "scalar", bits: 32 },
    6: { name: "hardware", wire_types: [2], shape: "string", bound: 32 },
    7: { name: "espnow_channel", wire_types: [0], shape: "scalar", bits: 32 },
    8: { name: "broadcast_key", wire_types: [2], shape: "bytes", bound: 32 },
    9: { name: "signal_dictionary", wire_types: [2], shape: "bytes", bound: 8192 },
    10: { name: "hub_device_id", wire_types: [2], shape: "bytes", bound: 16 },
    11: { name: "hub_pair_root", wire_types: [2], shape: "bytes", bound: 32 },
    12: { name: "roster", wire_types: [2], shape: "repeated", message: "obduck.provisioning.RosterEntry", bound: 8 },
    13: { name: "logical_address", wire_types: [0], shape: "scalar", bits: 32 },
};

const OBDUCK_PROVISIONING_ROSTER_ENTRY: MessageSpec = {
    1: { name: "device_id", wire_types: [2], shape: "bytes", bound: 16 },
    2: { name: "factory_mac", wire_types: [2], shape: "bytes", bound: 6 },
    3: { name: "role", wire_types: [0], shape: "scalar", bits: 32 },
    4: { name: "pair_root", wire_types: [2], shape: "bytes", bound: 32 },
    5: { name: "logical_address", wire_types: [0], shape: "scalar", bits: 32 },
};

const OBDUCK_USB_ABORT_OBJECT_TRANSFER_REQUEST: MessageSpec = {
    1: { name: "transaction_id", wire_types: [2], shape: "bytes", bound: 16 },
};

const OBDUCK_USB_ABORT_OBJECT_TRANSFER_RESPONSE: MessageSpec = {
    1: { name: "status", wire_types: [2], shape: "message", message: "obduck.usb.ResponseStatus" },
    2: { name: "staging_cleared", wire_types: [0], shape: "scalar", bits: 32 },
};

const OBDUCK_USB_ABORT_PROVISION_REQUEST: MessageSpec = {
    1: { name: "transaction_id", wire_types: [2], shape: "bytes", bound: 16 },
};

const OBDUCK_USB_ABORT_PROVISION_RESPONSE: MessageSpec = {
    1: { name: "status", wire_types: [2], shape: "message", message: "obduck.usb.ResponseStatus" },
    2: { name: "staging_cleared", wire_types: [0], shape: "scalar", bits: 32 },
};

const OBDUCK_USB_ACQUISITION_AGE: MessageSpec = {
    1: { name: "acquisition_group", wire_types: [0], shape: "scalar", bits: 32 },
    2: { name: "age_ms", wire_types: [0], shape: "scalar", bits: 32 },
    3: { name: "stale", wire_types: [0], shape: "scalar", bits: 32 },
};

const OBDUCK_USB_BEGIN_OBJECT_TRANSFER_REQUEST: MessageSpec = {
    1: { name: "transaction_id", wire_types: [2], shape: "bytes", bound: 16 },
    2: { name: "manifest", wire_types: [2], shape: "message", message: "obduck.ctl.ObjectManifest" },
};

const OBDUCK_USB_BEGIN_OBJECT_TRANSFER_RESPONSE: MessageSpec = {
    1: { name: "status", wire_types: [2], shape: "message", message: "obduck.usb.ResponseStatus" },
    2: { name: "transaction_id", wire_types: [2], shape: "bytes", bound: 16 },
    3: { name: "next_offset", wire_types: [0], shape: "scalar", bits: 32 },
    4: { name: "max_chunk_bytes", wire_types: [0], shape: "scalar", bits: 32 },
    5: { name: "resumed", wire_types: [0], shape: "scalar", bits: 32 },
};

const OBDUCK_USB_BEGIN_PROVISION_REQUEST: MessageSpec = {
    1: { name: "transaction_id", wire_types: [2], shape: "bytes", bound: 16 },
    2: { name: "manifest", wire_types: [2], shape: "message", message: "obduck.usb.BundleManifest" },
    3: { name: "replace_pending", wire_types: [0], shape: "scalar", bits: 32 },
};

const OBDUCK_USB_BEGIN_PROVISION_RESPONSE: MessageSpec = {
    1: { name: "status", wire_types: [2], shape: "message", message: "obduck.usb.ResponseStatus" },
    2: { name: "transaction_id", wire_types: [2], shape: "bytes", bound: 16 },
    3: { name: "next_offset", wire_types: [0], shape: "scalar", bits: 32 },
    4: { name: "max_chunk_bytes", wire_types: [0], shape: "scalar", bits: 32 },
    5: { name: "resumed", wire_types: [0], shape: "scalar", bits: 32 },
};

const OBDUCK_USB_BUNDLE_MANIFEST: MessageSpec = {
    1: { name: "bundle_format_version", wire_types: [0], shape: "scalar", bits: 32 },
    2: { name: "target_device_id", wire_types: [2], shape: "bytes", bound: 16 },
    3: { name: "target_hardware", wire_types: [2], shape: "string", bound: 32 },
    4: { name: "project_id", wire_types: [2], shape: "bytes", bound: 16 },
    5: { name: "project_revision", wire_types: [0], shape: "scalar", bits: 32 },
    6: { name: "encoded_size", wire_types: [0], shape: "scalar", bits: 64 },
    7: { name: "decoded_size_limit", wire_types: [0], shape: "scalar", bits: 64 },
    8: { name: "sha256", wire_types: [2], shape: "bytes", bound: 32 },
};

const OBDUCK_USB_COMMIT_OBJECT_TRANSFER_REQUEST: MessageSpec = {
    1: { name: "transaction_id", wire_types: [2], shape: "bytes", bound: 16 },
    2: { name: "sha256", wire_types: [2], shape: "bytes", bound: 32 },
    3: { name: "encoded_size", wire_types: [0], shape: "scalar", bits: 64 },
};

const OBDUCK_USB_COMMIT_OBJECT_TRANSFER_RESPONSE: MessageSpec = {
    1: { name: "status", wire_types: [2], shape: "message", message: "obduck.usb.ResponseStatus" },
    2: { name: "object_type", wire_types: [0], shape: "scalar", bits: 32 },
    3: { name: "active_sha256", wire_types: [2], shape: "bytes", bound: 32 },
    4: { name: "reboot_required", wire_types: [0], shape: "scalar", bits: 32 },
    5: { name: "already_active", wire_types: [0], shape: "scalar", bits: 32 },
};

const OBDUCK_USB_COMMIT_PROVISION_REQUEST: MessageSpec = {
    1: { name: "transaction_id", wire_types: [2], shape: "bytes", bound: 16 },
    2: { name: "sha256", wire_types: [2], shape: "bytes", bound: 32 },
    3: { name: "encoded_size", wire_types: [0], shape: "scalar", bits: 64 },
};

const OBDUCK_USB_COMMIT_PROVISION_RESPONSE: MessageSpec = {
    1: { name: "status", wire_types: [2], shape: "message", message: "obduck.usb.ResponseStatus" },
    2: { name: "activated_project_revision", wire_types: [0], shape: "scalar", bits: 32 },
    3: { name: "reboot_required", wire_types: [0], shape: "scalar", bits: 32 },
    4: { name: "already_active", wire_types: [0], shape: "scalar", bits: 32 },
};

const OBDUCK_USB_DISPLAY_OBJECT_STATUS: MessageSpec = {
    1: { name: "display_profile", wire_types: [0], shape: "scalar", bits: 32 },
    2: { name: "dictionary_current", wire_types: [0], shape: "scalar", bits: 32 },
    3: { name: "built_in_layout", wire_types: [0], shape: "scalar", bits: 32 },
    4: { name: "supported", wire_types: [2], shape: "message", message: "obduck.usb.DisplaySupport" },
};

const OBDUCK_USB_DISPLAY_SUPPORT: MessageSpec = {
    1: { name: "gauge_styles", wire_types: [0, 2], shape: "repeated", bits: 32, bound: 16 },
    2: { name: "value_fonts", wire_types: [0, 2], shape: "repeated", bits: 32, bound: 32 },
    3: { name: "display_units", wire_types: [0, 2], shape: "repeated", bits: 32, bound: 32 },
};

const OBDUCK_USB_EXECUTE_COMMAND_RESPONSE: MessageSpec = {
    1: { name: "status", wire_types: [2], shape: "message", message: "obduck.usb.ResponseStatus" },
    2: { name: "result", wire_types: [2], shape: "message", message: "obduck.ctl.CommandResult" },
    3: { name: "report", wire_types: [2], shape: "message", message: "obduck.ctl.StatusReport" },
};

const OBDUCK_USB_GET_OBJECT_STATUS_REQUEST: MessageSpec = {
    1: { name: "object_type", wire_types: [0], shape: "scalar", bits: 32 },
};

const OBDUCK_USB_GET_OBJECT_STATUS_RESPONSE: MessageSpec = {
    1: { name: "status", wire_types: [2], shape: "message", message: "obduck.usb.ResponseStatus" },
    2: { name: "object_type", wire_types: [0], shape: "scalar", bits: 32 },
    3: { name: "supported_formats", wire_types: [0, 2], shape: "repeated", bits: 32, bound: 4 },
    4: { name: "max_encoded_bytes", wire_types: [0], shape: "scalar", bits: 32 },
    5: { name: "active", wire_types: [2], shape: "message", message: "obduck.usb.StoredObject" },
    6: { name: "previous", wire_types: [2], shape: "message", message: "obduck.usb.StoredObject" },
    7: { name: "boot_outcome", wire_types: [0], shape: "scalar", bits: 32 },
    8: { name: "boot_detail", wire_types: [2], shape: "string", bound: 32 },
    9: { name: "display", wire_types: [2], shape: "message", message: "obduck.usb.DisplayObjectStatus" },
    10: { name: "pending_transaction_id", wire_types: [2], shape: "bytes", bound: 16 },
};

const OBDUCK_USB_GET_OBJECT_TRANSFER_STATUS_REQUEST: MessageSpec = {
};

const OBDUCK_USB_GET_OBJECT_TRANSFER_STATUS_RESPONSE: MessageSpec = {
    1: { name: "status", wire_types: [2], shape: "message", message: "obduck.usb.ResponseStatus" },
    2: { name: "transaction_active", wire_types: [0], shape: "scalar", bits: 32 },
    3: { name: "transaction_id", wire_types: [2], shape: "bytes", bound: 16 },
    4: { name: "object_type", wire_types: [0], shape: "scalar", bits: 32 },
    5: { name: "manifest_sha256", wire_types: [2], shape: "bytes", bound: 32 },
    6: { name: "next_offset", wire_types: [0], shape: "scalar", bits: 32 },
    7: { name: "declared_size", wire_types: [0], shape: "scalar", bits: 64 },
};

const OBDUCK_USB_GET_PROVISION_STATUS_REQUEST: MessageSpec = {
    1: { name: "transaction_id", wire_types: [2], shape: "bytes", bound: 16 },
};

const OBDUCK_USB_GET_PROVISION_STATUS_RESPONSE: MessageSpec = {
    1: { name: "status", wire_types: [2], shape: "message", message: "obduck.usb.ResponseStatus" },
    2: { name: "transaction_active", wire_types: [0], shape: "scalar", bits: 32 },
    3: { name: "transaction_id", wire_types: [2], shape: "bytes", bound: 16 },
    4: { name: "manifest_sha256", wire_types: [2], shape: "bytes", bound: 32 },
    5: { name: "next_offset", wire_types: [0], shape: "scalar", bits: 32 },
    6: { name: "declared_size", wire_types: [0], shape: "scalar", bits: 64 },
};

const OBDUCK_USB_GET_STATUS_REQUEST: MessageSpec = {
};

const OBDUCK_USB_GET_STATUS_RESPONSE: MessageSpec = {
    1: { name: "status", wire_types: [2], shape: "message", message: "obduck.usb.ResponseStatus" },
    2: { name: "report", wire_types: [2], shape: "message", message: "obduck.ctl.StatusReport" },
    3: { name: "telemetry_subscription_active", wire_types: [0], shape: "scalar", bits: 32 },
    4: { name: "log_read_session_active", wire_types: [0], shape: "scalar", bits: 32 },
    5: { name: "provisioning_state", wire_types: [0], shape: "scalar", bits: 32 },
    6: { name: "pending_transaction_id", wire_types: [2], shape: "bytes", bound: 16 },
};

const OBDUCK_USB_HELLO_REQUEST: MessageSpec = {
    1: { name: "console_protocol_major", wire_types: [0], shape: "scalar", bits: 32 },
    2: { name: "console_protocol_minor", wire_types: [0], shape: "scalar", bits: 32 },
    3: { name: "console_version", wire_types: [2], shape: "string", bound: 32 },
};

const OBDUCK_USB_HELLO_RESPONSE: MessageSpec = {
    1: { name: "status", wire_types: [2], shape: "message", message: "obduck.usb.ResponseStatus" },
    2: { name: "device_kind", wire_types: [0], shape: "scalar", bits: 32 },
    3: { name: "hardware_revision", wire_types: [2], shape: "string", bound: 32 },
    4: { name: "firmware_version", wire_types: [2], shape: "string", bound: 32 },
    5: { name: "supported", wire_types: [2], shape: "message", message: "obduck.usb.ProtocolRange" },
    6: { name: "provisioning_state", wire_types: [0], shape: "scalar", bits: 32 },
    7: { name: "factory_wifi_mac", wire_types: [2], shape: "bytes", bound: 6 },
    8: { name: "device_id", wire_types: [2], shape: "bytes", bound: 16 },
    9: { name: "project_id", wire_types: [2], shape: "bytes", bound: 16 },
    10: { name: "project_revision", wire_types: [0], shape: "scalar", bits: 32 },
    11: { name: "limits", wire_types: [2], shape: "message", message: "obduck.usb.SizeLimits" },
    12: { name: "pending_transaction_id", wire_types: [2], shape: "bytes", bound: 16 },
};

const OBDUCK_USB_IDENTIFY_GAUGE_REQUEST: MessageSpec = {
    1: { name: "duration_ms", wire_types: [0], shape: "scalar", bits: 32 },
};

const OBDUCK_USB_IDENTIFY_GAUGE_RESPONSE: MessageSpec = {
    1: { name: "status", wire_types: [2], shape: "message", message: "obduck.usb.ResponseStatus" },
    2: { name: "duration_ms", wire_types: [0], shape: "scalar", bits: 32 },
};

const OBDUCK_USB_PROTOCOL_RANGE: MessageSpec = {
    1: { name: "min_major", wire_types: [0], shape: "scalar", bits: 32 },
    2: { name: "max_major", wire_types: [0], shape: "scalar", bits: 32 },
    3: { name: "max_minor", wire_types: [0], shape: "scalar", bits: 32 },
};

const OBDUCK_USB_RESPONSE_PREAMBLE: MessageSpec = {
    1: { name: "status", wire_types: [2], shape: "message", message: "obduck.usb.ResponseStatus" },
};

const OBDUCK_USB_RESPONSE_STATUS: MessageSpec = {
    1: { name: "status", wire_types: [0], shape: "scalar", bits: 32 },
    2: { name: "detail_code", wire_types: [0], shape: "scalar", bits: 32 },
    3: { name: "human_detail", wire_types: [2], shape: "string", bound: 96 },
};

const OBDUCK_USB_SIZE_LIMITS: MessageSpec = {
    1: { name: "max_record_payload", wire_types: [0], shape: "scalar", bits: 32 },
    2: { name: "max_provision_chunk", wire_types: [0], shape: "scalar", bits: 32 },
    3: { name: "max_bundle_bytes", wire_types: [0], shape: "scalar", bits: 32 },
    4: { name: "max_pipelined_requests", wire_types: [0], shape: "scalar", bits: 32 },
    5: { name: "max_telemetry_signals", wire_types: [0], shape: "scalar", bits: 32 },
};

const OBDUCK_USB_STORED_OBJECT: MessageSpec = {
    1: { name: "sha256", wire_types: [2], shape: "bytes", bound: 32 },
    2: { name: "encoded_size", wire_types: [0], shape: "scalar", bits: 64 },
    3: { name: "format_version", wire_types: [0], shape: "scalar", bits: 32 },
};

const OBDUCK_USB_SUBSCRIBE_TELEMETRY_REQUEST: MessageSpec = {
    1: { name: "requested_hz", wire_types: [0], shape: "scalar", bits: 32 },
    2: { name: "expected_dictionary_sha256", wire_types: [2], shape: "bytes", bound: 32 },
};

const OBDUCK_USB_SUBSCRIBE_TELEMETRY_RESPONSE: MessageSpec = {
    1: { name: "status", wire_types: [2], shape: "message", message: "obduck.usb.ResponseStatus" },
    2: { name: "granted_hz", wire_types: [0], shape: "scalar", bits: 32 },
    3: { name: "dictionary_sha256", wire_types: [2], shape: "bytes", bound: 32 },
    4: { name: "max_signals_per_event", wire_types: [0], shape: "scalar", bits: 32 },
};

const OBDUCK_USB_TELEMETRY_EVENT: MessageSpec = {
    1: { name: "dictionary_sha256", wire_types: [2], shape: "bytes", bound: 32 },
    2: { name: "monotonic_us", wire_types: [0], shape: "scalar", bits: 64 },
    3: { name: "signals", wire_types: [2], shape: "repeated", message: "obduck.usb.TelemetrySignal", bound: 16 },
    4: { name: "ages", wire_types: [2], shape: "repeated", message: "obduck.usb.AcquisitionAge", bound: 8 },
    5: { name: "dropped_since_last", wire_types: [0], shape: "scalar", bits: 32 },
    6: { name: "sequence", wire_types: [0], shape: "scalar", bits: 32 },
};

const OBDUCK_USB_TELEMETRY_SIGNAL: MessageSpec = {
    1: { name: "slot", wire_types: [0], shape: "scalar", bits: 32 },
    2: { name: "value", wire_types: [5], shape: "scalar" },
    3: { name: "acquisition_group", wire_types: [0], shape: "scalar", bits: 32 },
    4: { name: "valid", wire_types: [0], shape: "scalar", bits: 32 },
};

const OBDUCK_USB_UNSUBSCRIBE_TELEMETRY_REQUEST: MessageSpec = {
};

const OBDUCK_USB_UNSUBSCRIBE_TELEMETRY_RESPONSE: MessageSpec = {
    1: { name: "status", wire_types: [2], shape: "message", message: "obduck.usb.ResponseStatus" },
    2: { name: "was_subscribed", wire_types: [0], shape: "scalar", bits: 32 },
};

const OBDUCK_USB_WRITE_OBJECT_CHUNK_REQUEST: MessageSpec = {
    1: { name: "transaction_id", wire_types: [2], shape: "bytes", bound: 16 },
    2: { name: "offset", wire_types: [0], shape: "scalar", bits: 32 },
    3: { name: "data", wire_types: [2], shape: "bytes", bound: 1024 },
};

const OBDUCK_USB_WRITE_OBJECT_CHUNK_RESPONSE: MessageSpec = {
    1: { name: "status", wire_types: [2], shape: "message", message: "obduck.usb.ResponseStatus" },
    2: { name: "next_offset", wire_types: [0], shape: "scalar", bits: 32 },
    3: { name: "duplicate_accepted", wire_types: [0], shape: "scalar", bits: 32 },
};

const OBDUCK_USB_WRITE_PROVISION_CHUNK_REQUEST: MessageSpec = {
    1: { name: "transaction_id", wire_types: [2], shape: "bytes", bound: 16 },
    2: { name: "offset", wire_types: [0], shape: "scalar", bits: 32 },
    3: { name: "data", wire_types: [2], shape: "bytes", bound: 1024 },
};

const OBDUCK_USB_WRITE_PROVISION_CHUNK_RESPONSE: MessageSpec = {
    1: { name: "status", wire_types: [2], shape: "message", message: "obduck.usb.ResponseStatus" },
    2: { name: "next_offset", wire_types: [0], shape: "scalar", bits: 32 },
    3: { name: "duplicate_accepted", wire_types: [0], shape: "scalar", bits: 32 },
};

/** Every message in the schema, by its fully qualified name. */
export const MESSAGES: Readonly<Record<string, MessageSpec>> = {
    "obduck.ctl.AddLogMarkerCommand": OBDUCK_CTL_ADD_LOG_MARKER_COMMAND,
    "obduck.ctl.CommandRequest": OBDUCK_CTL_COMMAND_REQUEST,
    "obduck.ctl.CommandResult": OBDUCK_CTL_COMMAND_RESULT,
    "obduck.ctl.CtlEnvelope": OBDUCK_CTL_CTL_ENVELOPE,
    "obduck.ctl.DeviceInfo": OBDUCK_CTL_DEVICE_INFO,
    "obduck.ctl.EchoRequest": OBDUCK_CTL_ECHO_REQUEST,
    "obduck.ctl.EchoResponse": OBDUCK_CTL_ECHO_RESPONSE,
    "obduck.ctl.GetLogStatusCommand": OBDUCK_CTL_GET_LOG_STATUS_COMMAND,
    "obduck.ctl.GetStatusCommand": OBDUCK_CTL_GET_STATUS_COMMAND,
    "obduck.ctl.LogStatus": OBDUCK_CTL_LOG_STATUS,
    "obduck.ctl.ObjectManifest": OBDUCK_CTL_OBJECT_MANIFEST,
    "obduck.ctl.SelectTelemetryPlanCommand": OBDUCK_CTL_SELECT_TELEMETRY_PLAN_COMMAND,
    "obduck.ctl.SetStreamingCommand": OBDUCK_CTL_SET_STREAMING_COMMAND,
    "obduck.ctl.StartLogCommand": OBDUCK_CTL_START_LOG_COMMAND,
    "obduck.ctl.StatusReport": OBDUCK_CTL_STATUS_REPORT,
    "obduck.ctl.StopLogCommand": OBDUCK_CTL_STOP_LOG_COMMAND,
    "obduck.display.Bounds": OBDUCK_DISPLAY_BOUNDS,
    "obduck.display.Channel": OBDUCK_DISPLAY_CHANNEL,
    "obduck.display.Colors": OBDUCK_DISPLAY_COLORS,
    "obduck.display.ColorsV2": OBDUCK_DISPLAY_COLORS_V2,
    "obduck.display.DisplayBundle": OBDUCK_DISPLAY_DISPLAY_BUNDLE,
    "obduck.display.DisplayBundleV2": OBDUCK_DISPLAY_DISPLAY_BUNDLE_V2,
    "obduck.display.Point": OBDUCK_DISPLAY_POINT,
    "obduck.display.Scale": OBDUCK_DISPLAY_SCALE,
    "obduck.display.SignalBinding": OBDUCK_DISPLAY_SIGNAL_BINDING,
    "obduck.display.Style": OBDUCK_DISPLAY_STYLE,
    "obduck.display.StyleV2": OBDUCK_DISPLAY_STYLE_V2,
    "obduck.display.View": OBDUCK_DISPLAY_VIEW,
    "obduck.display.ViewV2": OBDUCK_DISPLAY_VIEW_V2,
    "obduck.display.Widget": OBDUCK_DISPLAY_WIDGET,
    "obduck.display.WidgetV2": OBDUCK_DISPLAY_WIDGET_V2,
    "obduck.provisioning.ProvisioningBundle": OBDUCK_PROVISIONING_PROVISIONING_BUNDLE,
    "obduck.provisioning.RosterEntry": OBDUCK_PROVISIONING_ROSTER_ENTRY,
    "obduck.usb.AbortObjectTransferRequest": OBDUCK_USB_ABORT_OBJECT_TRANSFER_REQUEST,
    "obduck.usb.AbortObjectTransferResponse": OBDUCK_USB_ABORT_OBJECT_TRANSFER_RESPONSE,
    "obduck.usb.AbortProvisionRequest": OBDUCK_USB_ABORT_PROVISION_REQUEST,
    "obduck.usb.AbortProvisionResponse": OBDUCK_USB_ABORT_PROVISION_RESPONSE,
    "obduck.usb.AcquisitionAge": OBDUCK_USB_ACQUISITION_AGE,
    "obduck.usb.BeginObjectTransferRequest": OBDUCK_USB_BEGIN_OBJECT_TRANSFER_REQUEST,
    "obduck.usb.BeginObjectTransferResponse": OBDUCK_USB_BEGIN_OBJECT_TRANSFER_RESPONSE,
    "obduck.usb.BeginProvisionRequest": OBDUCK_USB_BEGIN_PROVISION_REQUEST,
    "obduck.usb.BeginProvisionResponse": OBDUCK_USB_BEGIN_PROVISION_RESPONSE,
    "obduck.usb.BundleManifest": OBDUCK_USB_BUNDLE_MANIFEST,
    "obduck.usb.CommitObjectTransferRequest": OBDUCK_USB_COMMIT_OBJECT_TRANSFER_REQUEST,
    "obduck.usb.CommitObjectTransferResponse": OBDUCK_USB_COMMIT_OBJECT_TRANSFER_RESPONSE,
    "obduck.usb.CommitProvisionRequest": OBDUCK_USB_COMMIT_PROVISION_REQUEST,
    "obduck.usb.CommitProvisionResponse": OBDUCK_USB_COMMIT_PROVISION_RESPONSE,
    "obduck.usb.DisplayObjectStatus": OBDUCK_USB_DISPLAY_OBJECT_STATUS,
    "obduck.usb.DisplaySupport": OBDUCK_USB_DISPLAY_SUPPORT,
    "obduck.usb.ExecuteCommandResponse": OBDUCK_USB_EXECUTE_COMMAND_RESPONSE,
    "obduck.usb.GetObjectStatusRequest": OBDUCK_USB_GET_OBJECT_STATUS_REQUEST,
    "obduck.usb.GetObjectStatusResponse": OBDUCK_USB_GET_OBJECT_STATUS_RESPONSE,
    "obduck.usb.GetObjectTransferStatusRequest": OBDUCK_USB_GET_OBJECT_TRANSFER_STATUS_REQUEST,
    "obduck.usb.GetObjectTransferStatusResponse": OBDUCK_USB_GET_OBJECT_TRANSFER_STATUS_RESPONSE,
    "obduck.usb.GetProvisionStatusRequest": OBDUCK_USB_GET_PROVISION_STATUS_REQUEST,
    "obduck.usb.GetProvisionStatusResponse": OBDUCK_USB_GET_PROVISION_STATUS_RESPONSE,
    "obduck.usb.GetStatusRequest": OBDUCK_USB_GET_STATUS_REQUEST,
    "obduck.usb.GetStatusResponse": OBDUCK_USB_GET_STATUS_RESPONSE,
    "obduck.usb.HelloRequest": OBDUCK_USB_HELLO_REQUEST,
    "obduck.usb.HelloResponse": OBDUCK_USB_HELLO_RESPONSE,
    "obduck.usb.IdentifyGaugeRequest": OBDUCK_USB_IDENTIFY_GAUGE_REQUEST,
    "obduck.usb.IdentifyGaugeResponse": OBDUCK_USB_IDENTIFY_GAUGE_RESPONSE,
    "obduck.usb.ProtocolRange": OBDUCK_USB_PROTOCOL_RANGE,
    "obduck.usb.ResponsePreamble": OBDUCK_USB_RESPONSE_PREAMBLE,
    "obduck.usb.ResponseStatus": OBDUCK_USB_RESPONSE_STATUS,
    "obduck.usb.SizeLimits": OBDUCK_USB_SIZE_LIMITS,
    "obduck.usb.StoredObject": OBDUCK_USB_STORED_OBJECT,
    "obduck.usb.SubscribeTelemetryRequest": OBDUCK_USB_SUBSCRIBE_TELEMETRY_REQUEST,
    "obduck.usb.SubscribeTelemetryResponse": OBDUCK_USB_SUBSCRIBE_TELEMETRY_RESPONSE,
    "obduck.usb.TelemetryEvent": OBDUCK_USB_TELEMETRY_EVENT,
    "obduck.usb.TelemetrySignal": OBDUCK_USB_TELEMETRY_SIGNAL,
    "obduck.usb.UnsubscribeTelemetryRequest": OBDUCK_USB_UNSUBSCRIBE_TELEMETRY_REQUEST,
    "obduck.usb.UnsubscribeTelemetryResponse": OBDUCK_USB_UNSUBSCRIBE_TELEMETRY_RESPONSE,
    "obduck.usb.WriteObjectChunkRequest": OBDUCK_USB_WRITE_OBJECT_CHUNK_REQUEST,
    "obduck.usb.WriteObjectChunkResponse": OBDUCK_USB_WRITE_OBJECT_CHUNK_RESPONSE,
    "obduck.usb.WriteProvisionChunkRequest": OBDUCK_USB_WRITE_PROVISION_CHUNK_REQUEST,
    "obduck.usb.WriteProvisionChunkResponse": OBDUCK_USB_WRITE_PROVISION_CHUNK_RESPONSE,
};

/** Look a message up, or throw: an absent one would otherwise go unchecked. */
export const spec_of = (message: string): MessageSpec => {
    const found = MESSAGES[message];
    if (found === undefined) {
        throw new Error(`no descriptor is generated for ${message}`);
    }
    return found;
};
