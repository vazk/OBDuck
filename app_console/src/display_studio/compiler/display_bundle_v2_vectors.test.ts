// Wire-format vector class 17: display bundle format 2, `schema/testvectors/display_bundle_v2.json`.
//
// The Console column of docs/14's endpoint rule (D-100):
//
//   - encode: the encoder produces `hex` byte for byte from `model`, twice the same, and the
//     compiler produces it from the case's document form wherever the case's style order is the
//     compiler's. The generated decoder reads `hex` back to `model` (a test over ts-proto:
//     production code never decodes a bundle), and the bundle rules accept it at install and at
//     boot. A case that names a `catalogue_screen` is one of the catalogue's example screens:
//     the compiler also produces its `hex` from that screen as `document_from_screen` reads it.
//   - decode_only: the generated decoder reads `hex` to `model`, and both stages accept it.
//     Re-encoding the model is the producer's form, which is minimal's bytes: no unknown field,
//     fields in number order, and +0 where the case holds -0.
//   - refused: refused at the desk. The bundle rules name the case's `rule` first, with exactly
//     its indices, at install and at boot as a Gauge does; the wire guard refuses exactly the
//     DECODE_FAILED byte strings; and where a document can break the same rule, the document
//     validator raises it for the case's document form.
//   - dictionary: the install verdict from the bundle rules, and at boot an accepted bundle whose
//     listed channels resolve to UNAVAILABLE against the fixture dictionary.

import { createHash } from "node:crypto";
import { readFileSync } from "node:fs";
import { resolve } from "node:path";

import { describe, expect, it } from "vitest";

import {
    DisplayBundleV2,
    DisplayProfile as WireProfile,
    DisplayUnit as WireUnit,
    GaugeStyle as WireStyle,
    ValueFont as WireFont,
    WidgetKind as WireKind
} from "../../protocol/generated/display";
import type * as wire from "../../protocol/generated/display";
import { inspect } from "../../protocol/wire_guard";
import {
    as_array,
    as_object,
    bytes_from_hex,
    field_of,
    has_field,
    hex_from_bytes,
    load_vector,
    number_field,
    string_field
} from "../../protocol/vector_corpus";
import type { JsonValue } from "../../protocol/vector_corpus";
import {
    WIRE_DISPLAY_UNIT,
    WIRE_GAUGE_STYLE,
    WIRE_VALUE_FONT,
    WIRE_WIDGET_FLAG,
    WIRE_WIDGET_KIND_V2,
    WIDGET_FLAG_MASK
} from "../domain/gauge_enums";
import { load_catalogue_screens, load_gauge_catalogue } from "../catalogue/load";
import { document_from_screen } from "../catalogue/screens";
import { DISPLAY_DOCUMENT_FORMAT } from "../domain/model";
import type { DisplayDocument, GaugeChannel, SignalCatalogEntry } from "../domain/model";
import { get_display_profile_for_wire } from "../domain/profiles";
import { validate_display_document } from "../domain/validation";
import type {
    BundleChannelModel,
    BundleDevice,
    BundleImage,
    BundleInstallTarget,
    BundleIssue,
    BundleRule,
    DisplayBundleModel
} from "./bundle_rules";
import { owned_spans, unavailable_channels, validate_bundle_model } from "./bundle_rules";
import { compile_display_bundle, encode_display_bundle } from "./encode";

const file = load_vector("display_bundle_v2.json");
const fixture = field_of(file, "fixture");
const sections = {
    encode: as_array(field_of(file, "encode")),
    decode_only: as_array(field_of(file, "decode_only")),
    refused: as_array(field_of(file, "refused")),
    dictionary: as_array(field_of(file, "dictionary"))
};

// --- the fixture -----------------------------------------------------------------

/** The fixture dictionary's active signals, read from its canonical text. A retired name is not
 * one of them: it resolves to UNAVAILABLE like an unknown one. */
const fixture_signals = (): SignalCatalogEntry[] => {
    const text = string_field(field_of(fixture, "dictionary"), "canonical_text");
    const slots = new Map<string, Record<string, string>>();
    for (const line of text.split("\n")) {
        const match = /^slot\.(\d{3})\.([a-z_]+)=(.*)$/u.exec(line);
        if (match === null) {
            continue;
        }
        const [, slot = "", key = "", value = ""] = match;
        slots.set(slot, { ...(slots.get(slot) ?? {}), [key]: value });
    }
    return [...slots.values()]
        .filter((slot) => slot["status"] === "active")
        .map((slot) => ({ name: slot["name"] ?? "", unit: slot["unit"] ?? "", type: slot["type"] === "bool" ? "bool" : "f32" }));
};

const SIGNALS = fixture_signals();
const FIXTURE_DICTIONARY_SHA256 = bytes_from_hex(string_field(field_of(fixture, "dictionary"), "sha256_hex"));
const MAX_ENCODED_BYTES = number_field(fixture, "max_encoded_bytes");

const enum_value = (table: object, label: string) => (name: string): number => {
    const value = (table as Record<string, number | undefined>)[name];
    if (value === undefined) {
        throw new Error(`no ${label} named ${name}`);
    }
    return value;
};

const PROFILE = enum_value(WireProfile, "display profile");
const KIND = enum_value(WireKind, "widget kind");
const STYLE = enum_value(WireStyle, "gauge style");
const FONT = enum_value(WireFont, "value font");
const UNIT = enum_value(WireUnit, "display unit");

const image_list = (key: string, by_name: (name: string) => number): number[] =>
    as_array(field_of(field_of(fixture, "image"), key)).map((name) => by_name(String(name)));

const IMAGE: BundleImage = {
    gauge_styles: image_list("gauge_styles", STYLE),
    value_fonts: image_list("value_fonts", FONT),
    display_units: image_list("display_units", UNIT)
};

interface FixtureDevice {
    device: BundleDevice;
    install: BundleInstallTarget;
}

const fixture_device = (name: string): FixtureDevice => {
    const entry = field_of(field_of(fixture, "devices"), name);
    return {
        device: {
            device_id: bytes_from_hex(string_field(entry, "device_id_hex")),
            hardware: string_field(entry, "hardware")
        },
        install: {
            display_profile: PROFILE(string_field(entry, "panel")),
            dictionary_sha256: FIXTURE_DICTIONARY_SHA256,
            signals: SIGNALS
        }
    };
};

// --- models, as the vectors write them -------------------------------------------

/** A model's float, as the binary32 it stands for. The file writes most as their binary32 values
 * exactly; `value_too_wide_negative_rounds_to_zero` writes its minimum as the authored -0.0004,
 * and the bytes carry that value's binary32. */
const float_of = (value: JsonValue): number => Math.fround(json_float(value));

const json_float = (value: JsonValue): number => {
    if (value === "NaN") {
        return Number.NaN;
    }
    if (value === "Infinity") {
        return Number.POSITIVE_INFINITY;
    }
    if (value === "-Infinity") {
        return Number.NEGATIVE_INFINITY;
    }
    if (typeof value !== "number") {
        throw new Error(`not a float: ${JSON.stringify(value)}`);
    }
    return value;
};

const enum_of = (value: JsonValue, by_name: (name: string) => number): number =>
    typeof value === "number" ? value : by_name(String(value));

const optional_float = (value: JsonValue, key: string): number | null =>
    has_field(value, key) ? float_of(field_of(value, key)) : null;

const channel_from_json = (channel: JsonValue): BundleChannelModel => ({
    label: string_field(channel, "label"),
    signal_name: string_field(channel, "signal_name"),
    source_unit: string_field(channel, "source_unit"),
    unit: enum_of(field_of(channel, "unit"), UNIT),
    gain: float_of(field_of(channel, "gain")),
    offset: float_of(field_of(channel, "offset")),
    minimum: float_of(field_of(channel, "minimum")),
    maximum: float_of(field_of(channel, "maximum")),
    decimals: number_field(channel, "decimals"),
    dirty_epsilon: float_of(field_of(channel, "dirty_epsilon")),
    warn_lo: optional_float(channel, "warn_lo"),
    warn_hi: optional_float(channel, "warn_hi"),
    target: optional_float(channel, "target"),
    origin: optional_float(channel, "origin")
});

const model_from_json = (value: JsonValue): DisplayBundleModel => ({
    format_version: number_field(value, "format_version"),
    target_device_id: bytes_from_hex(string_field(value, "target_device_id_hex")),
    target_hardware: string_field(value, "target_hardware"),
    display_profile: enum_of(field_of(value, "display_profile"), PROFILE),
    dictionary_sha256: bytes_from_hex(string_field(value, "dictionary_sha256_hex")),
    follow_group: field_of(value, "follow_group") === true,
    default_view_index: number_field(value, "default_view_index"),
    brightness_percent: number_field(value, "brightness_percent"),
    styles: as_array(field_of(value, "styles")).map((style) => ({
        colors: has_field(style, "colors")
            ? {
                background_rgb: number_field(field_of(style, "colors"), "background_rgb"),
                foreground_rgb: number_field(field_of(style, "colors"), "foreground_rgb"),
                accent_rgb: number_field(field_of(style, "colors"), "accent_rgb"),
                muted_rgb: number_field(field_of(style, "colors"), "muted_rgb"),
                warning_rgb: number_field(field_of(style, "colors"), "warning_rgb"),
                track_rgb: number_field(field_of(style, "colors"), "track_rgb"),
                accent2_rgb: number_field(field_of(style, "colors"), "accent2_rgb")
            }
            : null,
        style: enum_of(field_of(style, "style"), STYLE),
        value_font: enum_of(field_of(style, "value_font"), FONT),
        light_face: field_of(style, "light_face") === true
    })),
    views: as_array(field_of(value, "views")).map((view) => ({
        name: string_field(view, "name"),
        widgets: as_array(field_of(view, "widgets")).map((widget) => ({
            kind: enum_of(field_of(widget, "kind"), KIND),
            style_index: number_field(widget, "style_index"),
            bounds: has_field(widget, "bounds")
                ? {
                    x: number_field(field_of(widget, "bounds"), "x"),
                    y: number_field(field_of(widget, "bounds"), "y"),
                    width: number_field(field_of(widget, "bounds"), "width"),
                    height: number_field(field_of(widget, "bounds"), "height")
                }
                : null,
            channel_count: number_field(widget, "channel_count"),
            variant: number_field(widget, "variant"),
            flags: number_field(widget, "flags"),
            param: number_field(widget, "param"),
            reference_point_count: number_field(widget, "reference_point_count")
        })),
        channels: as_array(field_of(view, "channels")).map(channel_from_json),
        reference_points: as_array(field_of(view, "reference_points")).map((point) => ({
            x: float_of(field_of(point, "x")),
            y: float_of(field_of(point, "y"))
        }))
    }))
});

/** What the generated decoder read, as a model. Test only. */
const model_from_wire = (message: wire.DisplayBundleV2): DisplayBundleModel => ({
    format_version: message.format_version,
    target_device_id: message.target_device_id,
    target_hardware: message.target_hardware,
    display_profile: message.display_profile,
    dictionary_sha256: message.dictionary_sha256,
    follow_group: message.follow_group,
    default_view_index: message.default_view_index,
    brightness_percent: message.brightness_percent,
    styles: message.styles.map((style) => ({
        colors: style.colors === undefined ? null : { ...style.colors },
        style: style.style,
        value_font: style.value_font,
        light_face: style.light_face
    })),
    views: message.views.map((view) => ({
        name: view.name,
        widgets: view.widgets.map((widget) => ({
            kind: widget.kind,
            style_index: widget.style_index,
            bounds: widget.bounds === undefined ? null : { ...widget.bounds },
            channel_count: widget.channel_count,
            variant: widget.variant,
            flags: widget.flags,
            param: widget.param,
            reference_point_count: widget.reference_point_count
        })),
        channels: view.channels.map((channel) => ({
            label: channel.label,
            signal_name: channel.signal_name,
            source_unit: channel.source_unit,
            unit: channel.unit,
            gain: channel.gain,
            offset: channel.offset,
            minimum: channel.minimum,
            maximum: channel.maximum,
            decimals: channel.decimals,
            dirty_epsilon: channel.dirty_epsilon,
            warn_lo: channel.warn_lo ?? null,
            warn_hi: channel.warn_hi ?? null,
            target: channel.target ?? null,
            origin: channel.origin ?? null
        })),
        reference_points: view.reference_points.map((point) => ({ x: point.x, y: point.y }))
    }))
});

/** A comparable form: bytes as hex, and -0, NaN and the infinities as words, so that -0 and +0
 * are different models. */
const canonical = (model: DisplayBundleModel): string =>
    JSON.stringify(model, (_key, value: unknown) => {
        if (value instanceof Uint8Array) {
            return hex_from_bytes(value);
        }
        if (typeof value === "number" && (Object.is(value, -0) || !Number.isFinite(value))) {
            return Object.is(value, -0) ? "-0" : String(value);
        }
        return value;
    });

const sha256_hex = (bytes: Uint8Array): string => createHash("sha256").update(bytes).digest("hex");

// --- verdicts --------------------------------------------------------------------

interface Verdict {
    accepted: boolean;
    rule: string | null;
    indices: Record<string, number>;
}

const verdict_of = (entry: JsonValue, stage: "install" | "boot"): Verdict => {
    const verdict = field_of(field_of(entry, "verdicts"), stage);
    if (field_of(verdict, "accepted") === true) {
        return { accepted: true, rule: null, indices: {} };
    }
    const indices = as_object(field_of(verdict, "indices"));
    return {
        accepted: false,
        rule: string_field(verdict, "rule"),
        indices: Object.fromEntries(Object.entries(indices).map(([key, value]) => [key, Number(value)]))
    };
};

/** The bundle rules' answer, shaped as a verdict: the first rule and every index it names. */
const rules_verdict = (issues: readonly BundleIssue[]): Verdict => {
    const first = issues[0];
    if (first === undefined) {
        return { accepted: true, rule: null, indices: {} };
    }
    const indices: Record<string, number> = {};
    for (const key of ["view", "widget", "channel", "style"] as const) {
        const value = first[key];
        if (value !== undefined) {
            indices[key] = value;
        }
    }
    return { accepted: false, rule: first.rule, indices };
};

const judge = (model: DisplayBundleModel, device: FixtureDevice): { install: Verdict; boot: Verdict } => ({
    install: rules_verdict(validate_bundle_model(model, { device: device.device, install: device.install, image: IMAGE })),
    boot: rules_verdict(validate_bundle_model(model, { device: device.device, image: IMAGE }))
});

const unavailable_of = (entry: JsonValue): number[][] =>
    as_array(field_of(field_of(field_of(entry, "verdicts"), "boot"), "unavailable_channels"))
        .map((triple) => as_array(triple).map(Number));

const named = (entries: JsonValue[]): [string, JsonValue][] =>
    entries.map((entry) => [string_field(entry, "name"), entry]);

const case_named = (entries: JsonValue[], name: string): JsonValue => {
    const found = entries.find((entry) => string_field(entry, "name") === name);
    if (found === undefined) {
        throw new Error(`no case ${name}`);
    }
    return found;
};

// --- the document form -----------------------------------------------------------

const id_of = <T extends string>(table: Readonly<Record<T, number>>, value: number): T | undefined =>
    (Object.keys(table) as T[]).find((key) => table[key] === value);

/**
 * The authoring document whose compiled form is `model`, or null when no document can express
 * it: an envelope rule, a profile, kind, style, font or unit with no ID, an absent submessage, a
 * flag bit WidgetFlag does not define, or counts that do not add up to the view's lists. Indices
 * become IDs, so a reference out of range names an ID that does not exist.
 */
const document_form = (model: DisplayBundleModel, name: string): DisplayDocument | null => {
    const profile = get_display_profile_for_wire(model.display_profile);
    if (profile === undefined || model.styles.some((style) => style.colors === null ||
        id_of(WIRE_GAUGE_STYLE, style.style) === undefined || id_of(WIRE_VALUE_FONT, style.value_font) === undefined)) {
        return null;
    }
    const expressible = model.views.every((view) =>
        view.widgets.every((widget) => widget.bounds !== null && id_of(WIRE_WIDGET_KIND_V2, widget.kind) !== undefined &&
            (widget.flags & ~WIDGET_FLAG_MASK) === 0) &&
        view.widgets.reduce((sum, widget) => sum + widget.channel_count, 0) === view.channels.length &&
        view.widgets.reduce((sum, widget) => sum + widget.reference_point_count, 0) === view.reference_points.length &&
        view.channels.every((channel) => channel.unit === 0 || id_of(WIRE_DISPLAY_UNIT, channel.unit) !== undefined));
    if (!expressible) {
        return null;
    }
    return {
        format: DISPLAY_DOCUMENT_FORMAT,
        revision: 1,
        id: `class-17-${name}`,
        name,
        display_profile_id: profile.id,
        default_view_id: `view-${String(model.default_view_index)}`,
        follow_group: model.follow_group,
        styles: model.styles.map((style, index) => ({
            id: `style-${String(index)}`,
            name: `Style ${String(index)}`,
            gauge_style: id_of(WIRE_GAUGE_STYLE, style.style)!,
            palette_id: "class_17",
            font_id: id_of(WIRE_VALUE_FONT, style.value_font)!,
            colors: { ...style.colors! },
            light_face: style.light_face
        })),
        views: model.views.map((view, view_index) => {
            const channel_spans = owned_spans(view.widgets.map((widget) => widget.channel_count), view.channels.length);
            const point_spans = owned_spans(view.widgets.map((widget) => widget.reference_point_count), view.reference_points.length);
            return {
                id: `view-${String(view_index)}`,
                name: view.name,
                widgets: view.widgets.map((widget, widget_index) => ({
                    id: `widget-${String(view_index)}-${String(widget_index)}`,
                    kind: id_of(WIRE_WIDGET_KIND_V2, widget.kind)!,
                    style_id: `style-${String(widget.style_index)}`,
                    bounds: { ...widget.bounds! },
                    variant: widget.variant,
                    flags: {
                        show_value: (widget.flags & WIRE_WIDGET_FLAG.show_value) !== 0,
                        show_label: (widget.flags & WIRE_WIDGET_FLAG.show_label) !== 0,
                        show_peak: (widget.flags & WIRE_WIDGET_FLAG.show_peak) !== 0,
                        show_level_bar: (widget.flags & WIRE_WIDGET_FLAG.show_level_bar) !== 0
                    },
                    param: widget.param,
                    channels: view.channels.slice(...channel_spans[widget_index]!).map((channel): GaugeChannel => ({
                        label: channel.label,
                        signal_name: channel.signal_name,
                        source_unit: channel.source_unit,
                        unit: channel.unit === 0 ? null : id_of(WIRE_DISPLAY_UNIT, channel.unit)!,
                        gain: channel.gain,
                        offset: channel.offset,
                        scale: { minimum: channel.minimum, maximum: channel.maximum, decimals: channel.decimals, dirty_epsilon: channel.dirty_epsilon },
                        warn_lo: channel.warn_lo,
                        warn_hi: channel.warn_hi,
                        target: channel.target,
                        origin: channel.origin
                    })),
                    reference_run: view.reference_points.slice(...point_spans[widget_index]!).map((point) => ({ ...point }))
                }))
            };
        })
    };
};

/** The document validator's code for a bundle rule: the same name, but for the two that a
 * document breaks by naming an ID that does not exist. */
const DOCUMENT_CODE: Readonly<Record<string, string>> = {
    STYLE_REFERENCE_OUT_OF_RANGE: "STYLE_UNKNOWN",
    DEFAULT_VIEW_OUT_OF_RANGE: "DEFAULT_VIEW_UNKNOWN"
};

/** A bound display.options sets is DECODE_FAILED on the wire; a document breaks it as one of
 * these. */
const DOCUMENT_BOUND_CODES = new Set([
    "VIEW_LIMIT_EXCEEDED", "STYLE_LIMIT_EXCEEDED", "WIDGET_LIMIT_EXCEEDED", "CHANNEL_LIMIT_EXCEEDED",
    "REFERENCE_POINT_LIMIT_EXCEEDED", "VIEW_NAME_TOO_LONG", "LABEL_TOO_LONG", "SIGNAL_NAME_TOO_LONG", "SOURCE_UNIT_TOO_LONG"
]);

/** The envelope's rules: the compiler writes the envelope from the Gauge's own identity, so no
 * document holds any of it. */
const ENVELOPE_RULES = new Set([
    "FORMAT_UNSUPPORTED", "ID_INVALID", "DEVICE_MISMATCH", "HARDWARE_MISMATCH", "DISPLAY_PROFILE_MISMATCH", "DICTIONARY_MISMATCH"
]);

/** The project's rules: the compiler writes the brightness from the project's setting, a compile
 * option, so no document holds it (D-101). */
const PROJECT_RULES = new Set(["BRIGHTNESS_INVALID"]);

/** Refused cases a document cannot break the way their bytes do: a lamp's numeric fields, which
 * the compiler never writes whatever the document holds, and seventeen style records, which a
 * document may keep as long as its widgets use at most sixteen distinct ones. */
const NOT_A_DOCUMENT_FAULT = new Set(["lamp_with_gain", "lamp_with_scale", "threshold_on_lamp", "target_on_lamp", "seventeen_styles"]);

const document_errors = (document: DisplayDocument): string[] =>
    validate_display_document(document, { signals: SIGNALS }).issues
        .filter((issue) => issue.severity === "error")
        .map((issue) => issue.code);

/** Encode cases whose model is not the compiler's own output: their styles are in another order
 * than the compiler sorts them into, which a Gauge accepts and the Console never emits. */
const NOT_THE_COMPILERS_ORDER = new Set(["maximal"]);

/** Encode cases that are the catalogue's example screens, each naming its screen file. The
 * generator converts the screen from docs/14 on its own, so here the Console's own reading of the
 * screen, `document_from_screen`, and its compiler must reach the same bytes. */
const catalogue_cases = sections.encode.filter((entry) => has_field(entry, "catalogue_screen"));
const REPOSITORY = resolve(process.cwd(), "..");
const CATALOGUE = load_gauge_catalogue(REPOSITORY);

// --- the suites ------------------------------------------------------------------

describe("class 17: the fixture", () => {
    it("reads the dictionary the vectors carry, not signals.yaml", () => {
        expect(SIGNALS).toStrictEqual([
            { name: "engine_rpm", unit: "rpm", type: "f32" },
            { name: "coolant_c", unit: "degC", type: "f32" },
            { name: "map_kpa", unit: "kPa", type: "f32" },
            { name: "mil_on", unit: "bool", type: "bool" },
            { name: "vehicle_speed", unit: "kph", type: "f32" },
            { name: "throttle_pct", unit: "pct", type: "f32" },
            { name: "intake_air_c", unit: "degC", type: "f32" },
            { name: "control_module_voltage_v", unit: "V", type: "f32" }
        ]);
        expect(sha256_hex(new TextEncoder().encode(string_field(field_of(fixture, "dictionary"), "canonical_text"))))
            .toBe(hex_from_bytes(FIXTURE_DICTIONARY_SHA256));
    });

    it("has an image with every value display.proto lists, which the Console assumes of a Gauge", async () => {
        const { FULL_BUNDLE_IMAGE } = await import("./bundle_rules");
        expect([...IMAGE.gauge_styles].sort()).toStrictEqual([...FULL_BUNDLE_IMAGE.gauge_styles].sort());
        expect([...IMAGE.value_fonts].sort()).toStrictEqual([...FULL_BUNDLE_IMAGE.value_fonts].sort());
        expect([...IMAGE.display_units].sort()).toStrictEqual([...FULL_BUNDLE_IMAGE.display_units].sort());
    });
});

describe("class 17: encode cases", () => {
    it.each(named(sections.encode))("%s encodes to the case's bytes", (name, entry) => {
        const model = model_from_json(field_of(entry, "model"));
        const device = fixture_device(string_field(entry, "device"));
        const encoded = encode_display_bundle(model, { device: device.device, image: IMAGE });
        if (!encoded.ok) {
            throw new Error(`${name} refused: ${JSON.stringify(encoded.issues)}`);
        }
        expect(hex_from_bytes(encoded.bytes)).toBe(string_field(entry, "hex"));
        expect(encoded.bytes.length).toBe(number_field(entry, "encoded_size"));
        expect(sha256_hex(encoded.bytes)).toBe(string_field(entry, "sha256_hex"));
        expect(encoded.bytes.length).toBeLessThanOrEqual(MAX_ENCODED_BYTES);
        // Twice, the same bytes.
        const again = encode_display_bundle(model, { device: device.device });
        expect(again.ok && hex_from_bytes(again.bytes)).toBe(string_field(entry, "hex"));
    });

    it.each(named(sections.encode))("%s decodes back to its model and is accepted at install and boot", (_name, entry) => {
        const model = model_from_json(field_of(entry, "model"));
        const bytes = bytes_from_hex(string_field(entry, "hex"));
        expect(inspect(bytes, "obduck.display.DisplayBundleV2")).toBeNull();
        expect(canonical(model_from_wire(DisplayBundleV2.decode(bytes)))).toBe(canonical(model));
        const verdicts = judge(model, fixture_device(string_field(entry, "device")));
        expect(verdicts.install).toStrictEqual(verdict_of(entry, "install"));
        expect(verdicts.boot.accepted).toBe(true);
        expect(unavailable_channels(model, SIGNALS)).toStrictEqual(unavailable_of(entry));
    });

    it.each(named(sections.encode.filter((entry) => has_field(entry, "float_bits"))))(
        "%s writes the binary32 nearest each authored value",
        (_name, entry) => {
            const bits = as_object(field_of(entry, "float_bits"));
            const view = new DataView(new ArrayBuffer(4));
            for (const [key, value] of Object.entries(as_object(field_of(entry, "authored")))) {
                view.setFloat32(0, Math.fround(float_of(value)));
                expect(view.getUint32(0).toString(16).padStart(8, "0"), key).toBe(bits[key]);
            }
        }
    );

    it.each(named(sections.encode))("%s as a document passes the document validator", (name, entry) => {
        const document = document_form(model_from_json(field_of(entry, "model")), name);
        expect(document).not.toBeNull();
        expect(document_errors(document as DisplayDocument)).toStrictEqual([]);
    });

    it.each(named(sections.encode).filter(([name]) => !NOT_THE_COMPILERS_ORDER.has(name)))(
        "%s compiles from its document to the case's bytes",
        (name, entry) => {
            const model = model_from_json(field_of(entry, "model"));
            let document = document_form(model, name) as DisplayDocument;
            if (has_field(entry, "authored")) {
                // The values an author typed, which the encoder must round as binary32 does.
                const authored = as_object(field_of(entry, "authored"));
                const typed = (key: string, fallback: number): number => key in authored ? json_float(authored[key]!) : fallback;
                const view = document.views[0]!;
                const widget = view.widgets[0]!;
                const channel = widget.channels[0]!;
                document = {
                    ...document,
                    views: [{
                        ...view,
                        widgets: [{
                            ...widget,
                            channels: [{
                                ...channel,
                                gain: typed("gain", channel.gain),
                                offset: typed("offset", channel.offset),
                                scale: {
                                    ...channel.scale,
                                    minimum: typed("minimum", channel.scale.minimum),
                                    maximum: typed("maximum", channel.scale.maximum),
                                    dirty_epsilon: typed("dirty_epsilon", channel.scale.dirty_epsilon)
                                }
                            }, ...widget.channels.slice(1)]
                        }, ...view.widgets.slice(1)]
                    }, ...document.views.slice(1)]
                };
            }
            const device = fixture_device(string_field(entry, "device"));
            // The brightness is the project's, so it reaches the compiler as an option.
            const compiled = compile_display_bundle(document, {
                signals: SIGNALS,
                target: { ...device.device, dictionary_sha256: model.dictionary_sha256 },
                image: IMAGE,
                brightness_percent: model.brightness_percent
            });
            if (!compiled.ok) {
                throw new Error(`${name} did not compile: ${JSON.stringify([compiled.issues, compiled.bundle_issues])}`);
            }
            expect(hex_from_bytes(compiled.bytes)).toBe(string_field(entry, "hex"));
        }
    );

    it.each(named(catalogue_cases))(
        "%s: the catalogue's screen, read and compiled as the designer does, is the case's bytes",
        (name, entry) => {
            const screen = JSON.parse(readFileSync(resolve(REPOSITORY, string_field(entry, "catalogue_screen")), "utf8")) as unknown;
            const device = fixture_device(string_field(entry, "device"));
            const profile = get_display_profile_for_wire(device.install.display_profile);
            if (profile === undefined) {
                throw new Error(`${name}: no profile for the device's panel`);
            }
            // Read with the catalogue's recipes, as "Sample screens" loads it, and without them.
            for (const recipes of [{ catalogue: CATALOGUE }, {}]) {
                const document = document_from_screen(screen, { id: name, name, display_profile_id: profile.id, ...recipes });
                expect(document_errors(document)).toStrictEqual([]);
                const compiled = compile_display_bundle(document, {
                    signals: SIGNALS,
                    target: { ...device.device, dictionary_sha256: FIXTURE_DICTIONARY_SHA256 },
                    image: IMAGE
                });
                if (!compiled.ok) {
                    throw new Error(`${name} did not compile: ${JSON.stringify([compiled.issues, compiled.bundle_issues])}`);
                }
                expect(hex_from_bytes(compiled.bytes)).toBe(string_field(entry, "hex"));
            }
        }
    );

    it("pins every rounded_ring screen of the catalogue as an encode case", () => {
        expect(catalogue_cases.map((entry) => string_field(entry, "catalogue_screen")))
            .toStrictEqual(load_catalogue_screens(REPOSITORY, "rounded_ring").map(([file_name]) => `schema/gauge_catalogue/screens/rounded_ring/${file_name}`));
        expect(catalogue_cases).toHaveLength(6);
    });

    it("compiles most cases from a document, and encodes all from their models", () => {
        expect(sections.encode).toHaveLength(27);
        expect([...NOT_THE_COMPILERS_ORDER].every((name) => sections.encode.some((entry) => string_field(entry, "name") === name))).toBe(true);
    });

    it("holds the largest case within the format's largest encoding", () => {
        const maximal = case_named(sections.encode, "maximal");
        expect(number_field(maximal, "encoded_size")).toBeLessThanOrEqual(number_field(maximal, "max_encoded_bytes"));
        expect(number_field(maximal, "max_encoded_bytes")).toBe(MAX_ENCODED_BYTES);
    });
});

describe("class 17: decode-only cases", () => {
    const minimal_hex = string_field(case_named(sections.encode, "minimal"), "hex");

    it.each(named(sections.decode_only))("%s decodes to its model, which both stages accept", (_name, entry) => {
        const model = model_from_json(field_of(entry, "model"));
        const bytes = bytes_from_hex(string_field(entry, "hex"));
        expect(inspect(bytes, "obduck.display.DisplayBundleV2")).toBeNull();
        expect(canonical(model_from_wire(DisplayBundleV2.decode(bytes)))).toBe(canonical(model));
        const verdicts = judge(model, fixture_device(string_field(entry, "device")));
        expect(verdicts.install.accepted).toBe(true);
        expect(verdicts.boot.accepted).toBe(true);
        expect(unavailable_channels(model, SIGNALS)).toStrictEqual(unavailable_of(entry));
    });

    it.each(named(sections.decode_only))("%s re-encodes in the producer's form, which is minimal's", (_name, entry) => {
        // No unknown field, fields in number order, and +0 where the case holds -0.
        const encoded = encode_display_bundle(model_from_json(field_of(entry, "model")));
        expect(encoded.ok && hex_from_bytes(encoded.bytes)).toBe(minimal_hex);
    });

    it("never writes -0: a minimum of -0 is written as +0, which is omitted", () => {
        const entry = case_named(sections.decode_only, "negative_zero_minimum");
        const model = model_from_json(field_of(entry, "model"));
        expect(Object.is(model.views[0]?.channels[0]?.minimum, -0)).toBe(true);
        const encoded = encode_display_bundle(model);
        if (!encoded.ok) {
            throw new Error("refused");
        }
        expect(Object.is(DisplayBundleV2.decode(encoded.bytes).views[0]?.channels[0]?.minimum, 0)).toBe(true);
        expect(hex_from_bytes(encoded.bytes)).not.toBe(string_field(entry, "hex"));
    });
});

describe("class 17: refused cases", () => {
    it.each(named(sections.refused))("%s is refused at the desk for the case's rule and indices", (name, entry) => {
        const install = verdict_of(entry, "install");
        const boot = verdict_of(entry, "boot");
        const bytes = bytes_from_hex(string_field(entry, "hex"));
        const refusal = inspect(bytes, "obduck.display.DisplayBundleV2");
        // The wire guard holds the bytes to display.options, as nanopb does: it refuses exactly
        // the cases that do not decode.
        expect(refusal !== null, `${name}: wire guard`).toBe(install.rule === "DECODE_FAILED");
        if (!has_field(entry, "model")) {
            expect(install.rule).toBe("DECODE_FAILED");
            return;
        }
        const model = model_from_json(field_of(entry, "model"));
        if (refusal === null) {
            expect(canonical(model_from_wire(DisplayBundleV2.decode(bytes))), `${name}: the model is the bytes`).toBe(canonical(model));
        }
        const verdicts = judge(model, fixture_device(string_field(entry, "device")));
        expect(verdicts.install).toStrictEqual(install);
        expect(verdicts.boot).toStrictEqual(boot);
    });

    it.each(named(sections.refused).filter(([name, entry]) => has_field(entry, "model") && !NOT_A_DOCUMENT_FAULT.has(name) &&
        !ENVELOPE_RULES.has(verdict_of(entry, "install").rule ?? "") && !PROJECT_RULES.has(verdict_of(entry, "install").rule ?? "") &&
        document_form(model_from_json(field_of(entry, "model")), name) !== null))(
        "%s as a document raises its rule in the document validator",
        (name, entry) => {
            const rule = verdict_of(entry, "install").rule ?? "";
            const errors = document_errors(document_form(model_from_json(field_of(entry, "model")), name) as DisplayDocument);
            if (rule === "DECODE_FAILED") {
                expect(errors.some((code) => DOCUMENT_BOUND_CODES.has(code)), errors.join(", ")).toBe(true);
            } else {
                expect(errors).toContain(DOCUMENT_CODE[rule] ?? rule);
            }
        }
    );

    it("checks most refused cases against the document validator too", () => {
        const checked = sections.refused.filter((entry) => has_field(entry, "model") &&
            !NOT_A_DOCUMENT_FAULT.has(string_field(entry, "name")) && !ENVELOPE_RULES.has(verdict_of(entry, "install").rule ?? "") &&
            !PROJECT_RULES.has(verdict_of(entry, "install").rule ?? "") &&
            document_form(model_from_json(field_of(entry, "model")), string_field(entry, "name")) !== null);
        expect(checked.length).toBeGreaterThan(70);
    });

    it("refuses at the encoder every case a producer can check without the device's dictionary or panel", () => {
        const install_only = new Set(["DISPLAY_PROFILE_MISMATCH", "DICTIONARY_MISMATCH", "SIGNAL_TYPE_MISMATCH", "SOURCE_UNIT_MISMATCH"]);
        for (const entry of sections.refused.filter((candidate) => has_field(candidate, "model"))) {
            const name = string_field(entry, "name");
            const model = model_from_json(field_of(entry, "model"));
            const device = fixture_device(string_field(entry, "device"));
            const encoded = encode_display_bundle(model, { device: device.device, image: IMAGE });
            expect(encoded.ok, name).toBe(install_only.has(verdict_of(entry, "install").rule ?? ""));
        }
    });

    it("reaches every rule the Console names, and names every rule the vectors reach", () => {
        const reached = new Set([...sections.refused, ...sections.dictionary]
            .map((entry) => verdict_of(entry, "install").rule)
            .filter((rule): rule is string => rule !== null));
        const named_by_console: readonly BundleRule[] = [
            "DECODE_FAILED", "FORMAT_UNSUPPORTED", "ID_INVALID", "DEVICE_MISMATCH", "HARDWARE_MISMATCH", "PROFILE_UNKNOWN",
            "DISPLAY_PROFILE_MISMATCH", "DICTIONARY_MISMATCH", "FIELD_MISSING", "STYLE_UNSUPPORTED", "VALUE_FONT_UNSUPPORTED",
            "STYLE_COLOR_INVALID", "WIDGET_KIND_INVALID", "DISPLAY_UNIT_INVALID", "FLAGS_INVALID", "BRIGHTNESS_INVALID",
            "DEFAULT_VIEW_OUT_OF_RANGE",
            "STYLE_REFERENCE_OUT_OF_RANGE", "DECIMALS_INVALID", "BOUNDS_INVALID", "VIEW_REQUIRED", "VIEW_NAME_REQUIRED",
            "CHANNEL_COUNT_INVALID", "CHANNELS_MISMATCH", "REFERENCE_COUNT_INVALID", "REFERENCE_POINTS_MISMATCH",
            "BOUNDS_OUTSIDE_PANEL", "SIGNAL_NAME_REQUIRED", "SOURCE_UNIT_REQUIRED", "LAMP_CHANNEL_INVALID",
            "DISPLAY_UNIT_REQUIRED", "CONVERSION_INVALID", "SCALE_INVALID", "VALUE_TOO_WIDE", "DIRTY_EPSILON_INVALID",
            "THRESHOLD_INVALID", "TARGET_INVALID", "ORIGIN_INVALID", "COLUMNS_MISMATCH", "VARIANT_INVALID", "PARAM_INVALID",
            "REFERENCE_RUN_INVALID", "SIGNAL_NAME_INVALID", "SOURCE_UNIT_INVALID", "LABEL_INVALID", "VIEW_NAME_INVALID",
            "SIGNAL_TYPE_MISMATCH", "SOURCE_UNIT_MISMATCH"
        ];
        expect([...reached].sort()).toStrictEqual([...named_by_console].sort());
    });
});

describe("class 17: dictionary cases", () => {
    it.each(named(sections.dictionary))("%s: the install verdict, and the channels UNAVAILABLE at boot", (_name, entry) => {
        const model = model_from_json(field_of(entry, "model"));
        const verdicts = judge(model, fixture_device(string_field(entry, "device")));
        expect(verdicts.install).toStrictEqual(verdict_of(entry, "install"));
        // At boot the bundle is accepted; a channel step 11 would refuse is UNAVAILABLE instead.
        expect(verdicts.boot.accepted).toBe(true);
        expect(unavailable_channels(model, SIGNALS)).toStrictEqual(unavailable_of(entry));
    });
});
