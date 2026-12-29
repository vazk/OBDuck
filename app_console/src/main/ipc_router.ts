// Every typed IPC method, validated and answered as an `IpcResult`.
//
// A request from the renderer is untrusted input: it is checked against the method's shape
// here before the service sees it, and a malformed one is `INVALID_REQUEST`. Every failure the
// service raises is mapped to one of the contract's codes; nothing crosses as a thrown error,
// because Electron would flatten it to a message.
//
// `register_console_ipc` takes anything with `handle(channel, listener)`, so a test registers
// against a plain object and invokes the handlers exactly as `ipcMain` would.

import { homedir } from "node:os";

import { SIGNAL_NAME_PATTERN } from "../display_studio/compiler/bundle_rules";
import { GAUGE_KINDS, WIRE_DISPLAY_UNIT, WIRE_GAUGE_STYLE, WIRE_VALUE_FONT } from "../display_studio/domain/gauge_enums";
import { DISPLAY_DOCUMENT_FORMAT } from "../display_studio/domain/model";

import {
    ipc_channel_of,
    IPC_METHODS
} from "../ipc/console_ipc";
import type {
    DisplayDocument,
    HubCommand,
    IpcError,
    IpcErrorCode,
    IpcMethod,
    IpcMethodResult,
    IpcRequest,
    IpcResponse,
    LogMarkerKindName
} from "../ipc/console_ipc";
import {
    InsideRepositoryError,
    project_brightness_valid,
    ProjectExistsError,
    ProjectFormatError,
    ProjectNotFoundError,
    RecordConflictError,
    SecretBackendUnavailableError
} from "../provisioning/project_store";
import { ProjectLockedError, ProjectLockReclaimBlockedError } from "../provisioning/project_lock";
import { DeviceIdentityError, WrongDeviceKindError } from "../provisioning/provision_flow";
import {
    DeviceRefusedError,
    LinkLostError,
    NotProductPortError,
    VersionMismatchError
} from "../provisioning/provision_session";
import { MAX_IDENTIFY_DURATION_MS } from "../protocol/usb_constants";
import { RECORDING_ID_PATTERN, RecordingFormatError } from "../recording/recording_format";
import { SecretsFileFormatError } from "../secret_store/headless_file_secrets";
import { MissingSecretError } from "../secret_store/project_secrets";
import { InstallRefusedError } from "../display_install/install_session";
import { ConsoleError } from "./console_service";
import type { ConsoleService } from "./console_service";
import { MAX_LOG_LABEL } from "./hub_commands";
import { InstallCancelledError } from "./install_link";
import { LayoutStorageError } from "./layout_store";
import { DictionaryMismatchError } from "./live_view";
import { MAX_MARKER_LABEL } from "./recorder";
import { RelativePathError, resolve_typed_directory } from "./typed_path";

class InvalidRequest extends Error {}

type Fields = Record<string, unknown>;

const object_of = (raw: unknown): Fields => {
    if (raw === null || typeof raw !== "object" || Array.isArray(raw)) {
        throw new InvalidRequest("the request must be an object");
    }
    return raw as Fields;
};

const string_of = (fields: Fields, key: string, max_length = 4096): string => {
    const value = fields[key];
    if (typeof value !== "string" || value.length === 0 || value.length > max_length) {
        throw new InvalidRequest(`${key} must be a non-empty string of at most ${String(max_length)} characters`);
    }
    return value;
};

/** A project folder the operator typed: `~` is the home directory, and a relative path is
 * refused (`RELATIVE_PATH`) rather than resolved against the main process's working directory. */
const directory_of = (fields: Fields, key: string): string => resolve_typed_directory(string_of(fields, key), homedir());

const integer_of = (fields: Fields, key: string, min: number, max: number): number => {
    const value = fields[key];
    if (typeof value !== "number" || !Number.isInteger(value) || value < min || value > max) {
        throw new InvalidRequest(`${key} must be an integer from ${String(min)} to ${String(max)}`);
    }
    return value;
};

const boolean_of = (fields: Fields, key: string): boolean => {
    const value = fields[key];
    if (typeof value !== "boolean") {
        throw new InvalidRequest(`${key} must be a boolean`);
    }
    return value;
};

const one_of = <T extends string>(fields: Fields, key: string, allowed: readonly T[]): T => {
    const value = fields[key];
    if (typeof value !== "string" || !(allowed as readonly string[]).includes(value)) {
        throw new InvalidRequest(`${key} must be one of ${allowed.join(", ")}`);
    }
    return value as T;
};

const MAX_UINT32 = 0xffffffff;

/** The project's display brightness: null to unset it, or an integer from 20 to 100 (D-101). */
const brightness_of = (fields: Fields): number | null => {
    const value = fields["brightness_percent"];
    if (!project_brightness_valid(value)) {
        throw new InvalidRequest("brightness_percent must be null or an integer from 20 to 100");
    }
    return value;
};

const LOG_MARKERS = ["generic", "run_start", "run_end", "fault"] as const satisfies readonly LogMarkerKindName[];

/** One `HubCommand`, checked field by field: the renderer composes it, so it is untrusted. */
const hub_command_of = (raw: unknown): HubCommand => {
    const fields = object_of(raw);
    const kind = one_of(fields, "kind", [
        "set_streaming",
        "select_telemetry_plan",
        "start_log",
        "stop_log",
        "add_log_marker",
        "get_log_status"
    ] as const);
    switch (kind) {
        case "set_streaming":
            return { kind, enabled: boolean_of(fields, "enabled") };
        case "select_telemetry_plan":
            return { kind, plan_id: integer_of(fields, "plan_id", 0, MAX_UINT32) };
        case "start_log": {
            const label = fields["label"];
            // The bound is the firmware's nanopb bound, in UTF-8 bytes; an empty label is allowed.
            if (typeof label !== "string" || Buffer.byteLength(label, "utf8") > MAX_LOG_LABEL) {
                throw new InvalidRequest(`label must be a string of at most ${String(MAX_LOG_LABEL)} UTF-8 bytes`);
            }
            return { kind, plan_id: integer_of(fields, "plan_id", 0, MAX_UINT32), label };
        }
        case "add_log_marker":
            return { kind, marker: one_of(fields, "marker", LOG_MARKERS) };
        case "stop_log":
        case "get_log_status":
            return { kind };
    }
};

/** A recording's ID names a file in the project, so it is held to its pattern: no path in it. */
const recording_id_of = (fields: Fields): string => {
    const value = string_of(fields, "recording_id", 64);
    if (!RECORDING_ID_PATTERN.test(value)) {
        throw new InvalidRequest("recording_id is not a recording's ID");
    }
    return value;
};

/** One or two dictionary signal names, each held to the dictionary's grammar. */
const signal_names_of = (fields: Fields): string[] => {
    const names = fields["signal_names"];
    if (!Array.isArray(names) || names.length < 1 || names.length > 2 ||
        !names.every((name) => typeof name === "string" && name.length <= 32 && SIGNAL_NAME_PATTERN.test(name))) {
        throw new InvalidRequest("signal_names must be one or two signal names");
    }
    return names as string[];
};

/** A Gauge's stable device ID: 16 bytes as 32 lowercase hex digits. */
const device_id_of = (fields: Fields): string => {
    const value = string_of(fields, "device_id_hex", 32);
    if (!/^[0-9a-f]{32}$/u.test(value)) {
        throw new InvalidRequest("device_id_hex must be 32 lowercase hex digits");
    }
    return value;
};

const sha256_of = (fields: Fields): string => {
    const value = string_of(fields, "sha256_hex", 64);
    if (!/^[0-9a-f]{64}$/u.test(value)) {
        throw new InvalidRequest("sha256_hex must be 64 lowercase hex digits");
    }
    return value;
};

/** Bounds on a document's arrays: well above format 2's, so the compiler names the real limit. */
const MAX_DOCUMENT_STYLES = 64;
const MAX_DOCUMENT_VIEWS = 32;
const MAX_DOCUMENT_WIDGETS = 64;
const MAX_DOCUMENT_CHANNELS = 32;
const MAX_DOCUMENT_POINTS = 256;
const MAX_DOCUMENT_TEXT = 256;

const text_of = (fields: Fields, key: string): string => {
    const value = fields[key];
    if (typeof value !== "string" || value.length > MAX_DOCUMENT_TEXT) {
        throw new InvalidRequest(`${key} must be a string of at most ${String(MAX_DOCUMENT_TEXT)} characters`);
    }
    return value;
};

const number_of = (fields: Fields, key: string): number => {
    const value = fields[key];
    if (typeof value !== "number" || Number.isNaN(value)) {
        throw new InvalidRequest(`${key} must be a number`);
    }
    return value;
};

/** An optional number: null when unset. */
const optional_number_of = (fields: Fields, key: string): number | null =>
    fields[key] === null ? null : number_of(fields, key);

const array_of = (fields: Fields, key: string, max: number): unknown[] => {
    const value = fields[key];
    if (!Array.isArray(value) || value.length > max) {
        throw new InvalidRequest(`${key} must be an array of at most ${String(max)} entries`);
    }
    return value;
};

const ids_of = <T extends string>(table: Readonly<Record<T, number>>): readonly T[] => Object.keys(table) as T[];
const STYLE_IDS = ids_of(WIRE_GAUGE_STYLE);
const FONT_IDS = ids_of(WIRE_VALUE_FONT);
const UNIT_IDS = ids_of(WIRE_DISPLAY_UNIT);

/**
 * A Display Studio document, rebuilt field by field from the renderer's object: only the fields
 * the model has, each of its type, the arrays bounded. Whether its values make a valid layout is
 * the compiler's to say, with its own codes; this only keeps a malformed object from reaching it.
 * The renderer migrates a saved v1 document when it loads it, so only v2 crosses.
 */
const document_of = (raw: unknown): DisplayDocument => {
    const fields = object_of(raw);
    if (fields["format"] !== DISPLAY_DOCUMENT_FORMAT) {
        throw new InvalidRequest(`document.format must be ${DISPLAY_DOCUMENT_FORMAT}`);
    }
    return {
        format: DISPLAY_DOCUMENT_FORMAT,
        revision: integer_of(fields, "revision", 0, MAX_UINT32),
        id: text_of(fields, "id"),
        name: text_of(fields, "name"),
        display_profile_id: text_of(fields, "display_profile_id"),
        default_view_id: text_of(fields, "default_view_id"),
        follow_group: boolean_of(fields, "follow_group"),
        styles: array_of(fields, "styles", MAX_DOCUMENT_STYLES).map((entry) => {
            const style = object_of(entry);
            const colors = object_of(style["colors"]);
            return {
                id: text_of(style, "id"),
                name: text_of(style, "name"),
                gauge_style: one_of(style, "gauge_style", STYLE_IDS),
                palette_id: text_of(style, "palette_id"),
                font_id: one_of(style, "font_id", FONT_IDS),
                colors: {
                    background_rgb: number_of(colors, "background_rgb"),
                    foreground_rgb: number_of(colors, "foreground_rgb"),
                    accent_rgb: number_of(colors, "accent_rgb"),
                    muted_rgb: number_of(colors, "muted_rgb"),
                    warning_rgb: number_of(colors, "warning_rgb"),
                    track_rgb: number_of(colors, "track_rgb"),
                    accent2_rgb: number_of(colors, "accent2_rgb")
                },
                light_face: boolean_of(style, "light_face")
            };
        }),
        views: array_of(fields, "views", MAX_DOCUMENT_VIEWS).map((entry) => {
            const view = object_of(entry);
            return {
                id: text_of(view, "id"),
                name: text_of(view, "name"),
                widgets: array_of(view, "widgets", MAX_DOCUMENT_WIDGETS).map((item) => {
                    const widget = object_of(item);
                    const bounds = object_of(widget["bounds"]);
                    const flags = object_of(widget["flags"]);
                    const type_ref = widget["type_ref"];
                    return {
                        id: text_of(widget, "id"),
                        kind: one_of(widget, "kind", GAUGE_KINDS),
                        style_id: text_of(widget, "style_id"),
                        bounds: {
                            x: number_of(bounds, "x"),
                            y: number_of(bounds, "y"),
                            width: number_of(bounds, "width"),
                            height: number_of(bounds, "height")
                        },
                        variant: number_of(widget, "variant"),
                        flags: {
                            show_value: boolean_of(flags, "show_value"),
                            show_label: boolean_of(flags, "show_label"),
                            show_peak: boolean_of(flags, "show_peak"),
                            show_level_bar: boolean_of(flags, "show_level_bar")
                        },
                        param: number_of(widget, "param"),
                        channels: array_of(widget, "channels", MAX_DOCUMENT_CHANNELS).map((value) => {
                            const channel = object_of(value);
                            const scale = object_of(channel["scale"]);
                            return {
                                label: text_of(channel, "label"),
                                signal_name: text_of(channel, "signal_name"),
                                source_unit: text_of(channel, "source_unit"),
                                unit: channel["unit"] === null ? null : one_of(channel, "unit", UNIT_IDS),
                                gain: number_of(channel, "gain"),
                                offset: number_of(channel, "offset"),
                                scale: {
                                    minimum: number_of(scale, "minimum"),
                                    maximum: number_of(scale, "maximum"),
                                    decimals: number_of(scale, "decimals"),
                                    dirty_epsilon: number_of(scale, "dirty_epsilon")
                                },
                                warn_lo: optional_number_of(channel, "warn_lo"),
                                warn_hi: optional_number_of(channel, "warn_hi"),
                                target: optional_number_of(channel, "target"),
                                origin: optional_number_of(channel, "origin")
                            };
                        }),
                        reference_run: array_of(widget, "reference_run", MAX_DOCUMENT_POINTS).map((value) => {
                            const point = object_of(value);
                            return { x: number_of(point, "x"), y: number_of(point, "y") };
                        }),
                        ...(type_ref === undefined ? {} : { type_ref: text_of(widget, "type_ref") })
                    };
                })
            };
        })
    };
};

type Handler<M extends IpcMethod> = (service: ConsoleService, raw: unknown) => Promise<IpcResponse<M>>;

/** One validator-and-call per method; the mapped type makes a missing method a compile error. */
const HANDLERS: { [M in IpcMethod]: Handler<M> } = {
    choose_directory: (service, raw) =>
        service.choose_directory(one_of(object_of(raw), "purpose", ["create", "open"] as const)),
    project_create: (service, raw) => {
        const fields = object_of(raw);
        return service.create_project(
            directory_of(fields, "directory"),
            string_of(fields, "name", 64),
            integer_of(fields, "espnow_channel", 1, 11)
        );
    },
    project_open: (service, raw) => service.open_project(directory_of(object_of(raw), "directory")),
    project_migrate: (service, raw) => service.migrate_project(directory_of(object_of(raw), "directory")),
    project_close: (service, raw) => {
        object_of(raw);
        return service.close_project();
    },
    project_get: (service, raw) => {
        object_of(raw);
        return service.get_project();
    },
    project_add_gauge: (service, raw) => service.add_gauge(string_of(object_of(raw), "name", 64)),
    project_add_bridge: (service, raw) => service.add_bridge(string_of(object_of(raw), "name", 64)),
    project_replace_gauge: (service, raw) => service.replace_gauge(string_of(object_of(raw), "name", 64)),
    project_remove_device: (service, raw) => service.remove_device(string_of(object_of(raw), "name", 64)),
    project_set_display_brightness: (service, raw) => service.set_display_brightness(brightness_of(object_of(raw))),
    devices_discover: (service, raw) =>
        service.discover({ include_unknown_vendors: boolean_of(object_of(raw), "include_unknown_vendors") }),
    device_provision: (service, raw) => {
        const fields = object_of(raw);
        const role = one_of(fields, "role", ["hub", "gauge", "bridge"] as const);
        return service.provision({
            device_handle: string_of(fields, "device_handle", 64),
            role,
            name: role === "hub" ? "hub" : string_of(fields, "name", 64)
        });
    },
    live_start: (service, raw) => {
        const fields = object_of(raw);
        return service.start_live({
            device_handle: string_of(fields, "device_handle", 64),
            requested_hz: integer_of(fields, "requested_hz", 1, 50)
        });
    },
    live_stop: (service, raw) => service.stop_live(string_of(object_of(raw), "live_id", 64)),
    hub_get_status: (service, raw) => service.hub_get_status({ device_handle: string_of(object_of(raw), "device_handle", 64) }),
    hub_execute_command: (service, raw) => {
        const fields = object_of(raw);
        return service.hub_execute_command({
            device_handle: string_of(fields, "device_handle", 64),
            command: hub_command_of(fields["command"])
        });
    },
    recording_start: (service, raw) => service.start_recording(string_of(object_of(raw), "live_id", 64)),
    recording_stop: (service, raw) => service.stop_recording(recording_id_of(object_of(raw))),
    recording_mark: (service, raw) => {
        const fields = object_of(raw);
        return service.mark_recording(recording_id_of(fields), string_of(fields, "label", MAX_MARKER_LABEL));
    },
    recording_list: (service, raw) => {
        object_of(raw);
        return service.list_recordings();
    },
    recording_export: (service, raw) => service.export_recording(recording_id_of(object_of(raw))),
    recording_series: (service, raw) => {
        const fields = object_of(raw);
        return service.recording_series(recording_id_of(fields), signal_names_of(fields));
    },
    display_status: (service, raw) => service.display_status({ device_id_hex: device_id_of(object_of(raw)) }),
    display_identify: (service, raw) => {
        const fields = object_of(raw);
        const duration_ms = integer_of(fields, "duration_ms", 0, MAX_IDENTIFY_DURATION_MS);
        // A project Gauge by its stable ID, or any attached unit by its discovery handle, so a
        // Gauge not yet provisioned can be identified too; one or the other, never both.
        if ("device_handle" in fields) {
            if ("device_id_hex" in fields) {
                throw new InvalidRequest("name the Gauge by device_id_hex or by device_handle, not both");
            }
            return service.display_identify({ device_handle: string_of(fields, "device_handle", 64), duration_ms });
        }
        return service.display_identify({ device_id_hex: device_id_of(fields), duration_ms });
    },
    display_install_plan: (service, raw) => {
        const fields = object_of(raw);
        return service.display_install_plan({ device_id_hex: device_id_of(fields), document: document_of(fields["document"]) });
    },
    display_install: (service, raw) => {
        const fields = object_of(raw);
        return service.display_install({ device_id_hex: device_id_of(fields), sha256_hex: sha256_of(fields) });
    },
    display_install_cancel: (service, raw) => service.display_install_cancel({ device_id_hex: device_id_of(object_of(raw)) })
};

const error_of = (code: IpcErrorCode, error: Error): IpcError => ({ code, message: error.message, detail: null });

/** Maps whatever the service threw to the contract's error. Messages name rules, never values. */
export const to_ipc_error = (error: unknown): IpcError => {
    if (error instanceof ConsoleError) {
        return { code: error.code, message: error.message, detail: error.detail };
    }
    if (error instanceof InvalidRequest) {
        return error_of("INVALID_REQUEST", error);
    }
    if (error instanceof DeviceRefusedError) {
        return {
            code: "DEVICE_REFUSED",
            message: error.message,
            detail: {
                kind: "device_refused",
                stage: error.what,
                status: error.status,
                detail_code: error.detail_code,
                human_detail: error.human_detail
            }
        };
    }
    if (error instanceof InstallRefusedError) {
        return { code: "LAYOUT_REFUSED", message: error.message, detail: { kind: "layout_refused", refusal: error.refusal } };
    }
    if (error instanceof ProjectLockReclaimBlockedError) {
        return {
            code: "PROJECT_LOCKED",
            message: error.message,
            detail: { kind: "project_lock_reclaim_blocked", lock_path: error.path, reclaim_path: error.reclaim_path }
        };
    }
    if (error instanceof VersionMismatchError) {
        return {
            code: "VERSION_MISMATCH",
            message: error.message,
            detail: { kind: "version_mismatch", device_major: error.device_major, device_minor: error.device_minor }
        };
    }
    const table: [new (...args: never[]) => Error, IpcErrorCode][] = [
        [NotProductPortError, "NOT_PRODUCT_PORT"],
        [LinkLostError, "LINK_LOST"],
        [WrongDeviceKindError, "WRONG_DEVICE_KIND"],
        [DeviceIdentityError, "DEVICE_IDENTITY"],
        [ProjectExistsError, "PROJECT_EXISTS"],
        [ProjectNotFoundError, "PROJECT_NOT_FOUND"],
        [RelativePathError, "RELATIVE_PATH"],
        [ProjectLockedError, "PROJECT_LOCKED"],
        [ProjectFormatError, "PROJECT_INVALID"],
        [InsideRepositoryError, "INSIDE_REPOSITORY"],
        [RecordConflictError, "RECORD_CONFLICT"],
        [MissingSecretError, "PROJECT_INVALID"],
        [SecretsFileFormatError, "PROJECT_INVALID"],
        [DictionaryMismatchError, "NOT_IN_PROJECT"],
        [RecordingFormatError, "RECORDING_INVALID"],
        [LayoutStorageError, "LAYOUT_STORAGE"],
        [InstallCancelledError, "INSTALL_CANCELLED"]
    ];
    for (const [type, code] of table) {
        if (error instanceof type) {
            return error_of(code, error);
        }
    }
    if (error instanceof SecretBackendUnavailableError) {
        return error_of(error.kind === "headless-file" ? "NEEDS_MIGRATION" : "SECRET_STORE_UNAVAILABLE", error);
    }
    if (error instanceof RangeError) {
        // The bundle builder's and the project model's bound checks.
        return error_of("BUNDLE_INVALID", error);
    }
    return { code: "INTERNAL", message: error instanceof Error ? error.message : String(error), detail: null };
};

/** Validates and answers one call. Never throws. */
export const answer = async <M extends IpcMethod>(
    service: ConsoleService,
    method: M,
    raw: IpcRequest<M> | unknown
): Promise<IpcMethodResult<M>> => {
    try {
        const handler = HANDLERS[method] as Handler<M>;
        const value = await handler(service, raw);
        return { ok: true, value };
    } catch (error: unknown) {
        return { ok: false, error: to_ipc_error(error) } as IpcMethodResult<M>;
    }
};

export interface IpcRegistrar {
    handle(channel: string, listener: (event: unknown, request: unknown) => Promise<unknown>): void;
}

export const register_console_ipc = (registrar: IpcRegistrar, service: ConsoleService): void => {
    for (const method of IPC_METHODS) {
        registrar.handle(ipc_channel_of(method), (_event, request) => answer(service, method, request));
    }
};
