// Wire-format vector class 14: display bundle format 1, `schema/testvectors/display_bundle_v1.json`.
//
// The Console column of docs/14's endpoint rule (D-094):
//
//   - encode: the encoder produces `hex` byte for byte from `model`, and where the compiler's
//     own style order is the case's, from the case's document too. The generated decoder reads
//     `hex` back to `model` (a test over ts-proto: production code never decodes a bundle).
//   - decode_only: the generated decoder reads `hex` to `model`, and the bundle rules accept it.
//     Re-encoding the model is the producer's form: no unknown field, field order, and no -0.
//   - refused: refused at the desk. The bundle rules name the case's `rule` first, with its
//     indices, at install and at boot, as a Gauge does; the wire guard refuses every
//     DECODE_FAILED byte string; and the document validator raises `console_issue` for the
//     case's document form, `console_document` applied.
//   - dictionary: the same verdicts against the fixture dictionary, from both validators.

import { createHash } from "node:crypto";

import { describe, expect, it } from "vitest";

import { DISPLAY_DOCUMENT_FORMAT } from "../domain/model";
import type { DisplayDocument, GaugeKind, GaugeScale, SignalCatalogEntry } from "../domain/model";
import { DISPLAY_PROFILES, get_display_profile_for_wire } from "../domain/profiles";
import { validate_display_document } from "../domain/validation";
import { DisplayBundle, DisplayProfile as WireProfile, WidgetKind as WireKind } from "../../protocol/generated/display";
import type * as wire from "../../protocol/generated/display";
import { inspect } from "../../protocol/wire_guard";
import {
    as_array,
    as_object,
    field_of,
    has_field,
    hex_from_bytes,
    load_vector,
    string_field,
    bytes_from_hex,
    number_field
} from "../../protocol/vector_corpus";
import type { JsonValue } from "../../protocol/vector_corpus";
import type { BundleDevice, BundleInstallTarget, BundleIssue, DisplayBundleModel } from "./bundle_rules";
import { validate_bundle_model } from "./bundle_rules";
import { compile_display_bundle, encode_display_bundle } from "./encode";

const file = load_vector("display_bundle_v1.json");
const fixture = field_of(file, "fixture");
const sections = {
    encode: as_array(field_of(file, "encode")),
    decode_only: as_array(field_of(file, "decode_only")),
    refused: as_array(field_of(file, "refused")),
    dictionary: as_array(field_of(file, "dictionary"))
};

// --- the fixture -----------------------------------------------------------------

/** The fixture dictionary's active signals, read from its canonical text. A retired name is
 * not one of them: it resolves to UNAVAILABLE like an unknown one. */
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

const wire_profile_by_name = (name: string): number => {
    const value = (WireProfile as unknown as Record<string, number>)[name];
    if (value === undefined) {
        throw new Error(`no display profile named ${name}`);
    }
    return value;
};

const wire_kind_by_name = (name: string): number => {
    const value = (WireKind as unknown as Record<string, number>)[name];
    if (value === undefined) {
        throw new Error(`no widget kind named ${name}`);
    }
    return value;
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
            display_profile: wire_profile_by_name(string_field(entry, "panel")),
            dictionary_sha256: FIXTURE_DICTIONARY_SHA256,
            signals: SIGNALS
        }
    };
};

// --- models, as the vectors write them -------------------------------------------

const float_of = (value: JsonValue): number => {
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

const optional = <T>(value: JsonValue, key: string, convert: (inner: JsonValue) => T): T | null =>
    has_field(value, key) ? convert(field_of(value, key)) : null;

const model_from_json = (value: JsonValue): DisplayBundleModel => ({
    format_version: number_field(value, "format_version"),
    target_device_id: bytes_from_hex(string_field(value, "target_device_id_hex")),
    target_hardware: string_field(value, "target_hardware"),
    display_profile: enum_of(field_of(value, "display_profile"), wire_profile_by_name),
    dictionary_sha256: bytes_from_hex(string_field(value, "dictionary_sha256_hex")),
    follow_group: field_of(value, "follow_group") === true,
    default_view_index: number_field(value, "default_view_index"),
    styles: as_array(field_of(value, "styles")).map((style) => ({
        kind: enum_of(field_of(style, "kind"), wire_kind_by_name),
        colors: optional(style, "colors", (colors) => ({
            background_rgb: number_field(colors, "background_rgb"),
            foreground_rgb: number_field(colors, "foreground_rgb"),
            accent_rgb: number_field(colors, "accent_rgb"),
            muted_rgb: number_field(colors, "muted_rgb"),
            warning_rgb: number_field(colors, "warning_rgb")
        }))
    })),
    views: as_array(field_of(value, "views")).map((view) => ({
        name: string_field(view, "name"),
        widgets: as_array(field_of(view, "widgets")).map((widget) => ({
            kind: enum_of(field_of(widget, "kind"), wire_kind_by_name),
            style_index: number_field(widget, "style_index"),
            label: string_field(widget, "label"),
            signal: optional(widget, "signal", (signal) => ({
                signal_name: string_field(signal, "signal_name"),
                expected_unit: string_field(signal, "expected_unit")
            })),
            scale: optional(widget, "scale", (scale) => ({
                minimum: float_of(field_of(scale, "minimum")),
                maximum: float_of(field_of(scale, "maximum")),
                decimals: number_field(scale, "decimals"),
                dirty_epsilon: float_of(field_of(scale, "dirty_epsilon"))
            })),
            bounds: optional(widget, "bounds", (bounds) => ({
                x: number_field(bounds, "x"),
                y: number_field(bounds, "y"),
                width: number_field(bounds, "width"),
                height: number_field(bounds, "height")
            }))
        }))
    }))
});

/** What the generated decoder read, as a model. Test only. */
const model_from_wire = (message: wire.DisplayBundle): DisplayBundleModel => ({
    format_version: message.format_version,
    target_device_id: message.target_device_id,
    target_hardware: message.target_hardware,
    display_profile: message.display_profile,
    dictionary_sha256: message.dictionary_sha256,
    follow_group: message.follow_group,
    default_view_index: message.default_view_index,
    styles: message.styles.map((style) => ({ kind: style.kind, colors: style.colors === undefined ? null : { ...style.colors } })),
    views: message.views.map((view) => ({
        name: view.name,
        widgets: view.widgets.map((widget) => ({
            kind: widget.kind,
            style_index: widget.style_index,
            label: widget.label,
            signal: widget.signal === undefined ? null : { ...widget.signal },
            scale: widget.scale === undefined ? null : { ...widget.scale },
            bounds: widget.bounds === undefined ? null : { ...widget.bounds }
        }))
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

// --- the document form -----------------------------------------------------------

const GAUGE_KIND_BY_WIRE: Readonly<Record<number, GaugeKind>> = {
    [WireKind.WIDGET_KIND_DIAL]: "dial",
    [WireKind.WIDGET_KIND_NUMBER]: "number",
    [WireKind.WIDGET_KIND_BAR]: "bar",
    [WireKind.WIDGET_KIND_LAMP]: "lamp"
};

/**
 * The authoring document whose compiled form is `model`, or null when no document can express
 * it: an unknown kind or profile, or an absent submessage. Indices become IDs, so a reference out
 * of range is a reference to an ID that does not exist.
 */
const document_form = (model: DisplayBundleModel, name: string): DisplayDocument | null => {
    const profile = get_display_profile_for_wire(model.display_profile);
    const kinds = [...model.styles.map((style) => style.kind), ...model.views.flatMap((view) => view.widgets.map((widget) => widget.kind))];
    if (profile === undefined || kinds.some((kind) => GAUGE_KIND_BY_WIRE[kind] === undefined)) {
        return null;
    }
    if (model.styles.some((style) => style.colors === null)) {
        return null;
    }
    const widgets_complete = model.views.every((view) =>
        view.widgets.every((widget) => widget.signal !== null && widget.scale !== null && widget.bounds !== null));
    if (!widgets_complete) {
        return null;
    }
    return {
        format: DISPLAY_DOCUMENT_FORMAT,
        revision: 1,
        id: `class-14-${name}`,
        name,
        display_profile_id: profile.id,
        default_view_id: `view-${String(model.default_view_index)}`,
        follow_group: model.follow_group,
        styles: model.styles.map((style, index) => ({
            id: `style-${String(index)}`,
            name: `Style ${String(index)}`,
            kind: GAUGE_KIND_BY_WIRE[style.kind] as GaugeKind,
            colors: { ...(style.colors as NonNullable<typeof style.colors>) }
        })),
        views: model.views.map((view, view_index) => ({
            id: `view-${String(view_index)}`,
            name: view.name,
            widgets: view.widgets.map((widget, widget_index) => ({
                id: `widget-${String(view_index)}-${String(widget_index)}`,
                kind: GAUGE_KIND_BY_WIRE[widget.kind] as GaugeKind,
                style_id: `style-${String(widget.style_index)}`,
                label: widget.label,
                signal: { ...(widget.signal as NonNullable<typeof widget.signal>) },
                scale: { ...(widget.scale as GaugeScale) },
                bounds: { ...(widget.bounds as NonNullable<typeof widget.bounds>) }
            }))
        }))
    };
};

/** The case's `console_document`, the authored values that round to the model's, applied to the
 * widget its verdict names. */
const with_console_document = (document: DisplayDocument, entry: JsonValue): DisplayDocument => {
    if (!has_field(entry, "console_document")) {
        return document;
    }
    const indices = as_object(field_of(field_of(field_of(entry, "verdicts"), "install"), "indices"));
    const view_index = Number(indices["view"]);
    const widget_index = Number(indices["widget"]);
    const scale = as_object(field_of(field_of(entry, "console_document"), "scale"));
    return {
        ...document,
        views: document.views.map((view, v) => v !== view_index ? view : {
            ...view,
            widgets: view.widgets.map((widget, w) => w !== widget_index ? widget : {
                ...widget,
                scale: { ...widget.scale, ...Object.fromEntries(Object.entries(scale).map(([key, value]) => [key, float_of(value)])) }
            })
        })
    };
};

const document_errors = (document: DisplayDocument): string[] =>
    validate_display_document(document, { signals: SIGNALS }).issues
        .filter((issue) => issue.severity === "error")
        .map((issue) => issue.code);

// --- verdicts --------------------------------------------------------------------

interface Verdict {
    accepted: boolean;
    rule: string | null;
    indices: Record<string, number>;
}

const verdict_of = (entry: JsonValue, stage: "install" | "boot"): Verdict => {
    const verdict = field_of(field_of(entry, "verdicts"), stage);
    const accepted = field_of(verdict, "accepted") === true;
    if (accepted) {
        return { accepted, rule: null, indices: {} };
    }
    const indices = as_object(field_of(verdict, "indices"));
    return {
        accepted,
        rule: string_field(verdict, "rule"),
        indices: Object.fromEntries(Object.entries(indices).map(([key, value]) => [key, Number(value)]))
    };
};

/** The bundle rules' answer, shaped as a verdict: the first rule and the indices it names. */
const rules_verdict = (issues: readonly BundleIssue[], listed: Record<string, number>): Verdict => {
    const first = issues[0];
    if (first === undefined) {
        return { accepted: true, rule: null, indices: {} };
    }
    // An index the vector does not list is not compared (how_to_run.refused).
    const named: Record<string, number> = {};
    for (const key of Object.keys(listed)) {
        const value = (first as unknown as Record<string, number | undefined>)[key];
        if (value !== undefined) {
            named[key] = value;
        }
    }
    return { accepted: false, rule: first.rule, indices: named };
};

const judge = (model: DisplayBundleModel, device: FixtureDevice, entry: JsonValue): { install: Verdict; boot: Verdict } => {
    const install = verdict_of(entry, "install");
    const boot = verdict_of(entry, "boot");
    return {
        install: rules_verdict(validate_bundle_model(model, { device: device.device, install: device.install }), install.indices),
        boot: rules_verdict(validate_bundle_model(model, { device: device.device }), boot.indices)
    };
};

const named = (entries: JsonValue[]): [string, JsonValue][] =>
    entries.map((entry) => [string_field(entry, "name"), entry]);

/**
 * Encode cases whose model is the compiler's own output: styles deduplicated and in the
 * compiler's sorted order. The others hold duplicate styles (`maximal`) or another order
 * (`follow_group_and_last_default_view`), which a Gauge accepts and the Console never emits.
 */
const DOCUMENT_PATH_CASES = new Set(["minimal", "console_golden", "portrait_edge", "float_rounding", "all_black_style"]);

/**
 * Refused cases whose `console_issue` the document form does not raise, and why. Each is still
 * refused at the desk: the bundle rules refuse it, which the refused suite checks for every case.
 */
const DOCUMENT_FORM_GAPS: Readonly<Record<string, string>> = {
    // The case's 17 styles are 3 used ones and 14 unused copies of one bar style. D-067 counts
    // only used, semantically distinct styles against the bound, so the document form is a
    // valid 3-style document; the compiler never emits the 17.
    seventeen_styles: "STYLE_LIMIT_EXCEEDED counts used, distinct styles (D-067)"
};

// --- the suites ------------------------------------------------------------------

describe("class 14: the fixture", () => {
    it("reads the dictionary the vectors carry, not signals.yaml", () => {
        expect(SIGNALS).toStrictEqual([
            { name: "engine_rpm", unit: "rpm", type: "f32" },
            { name: "coolant_c", unit: "degC", type: "f32" },
            { name: "mil_on", unit: "bool", type: "bool" }
        ]);
        expect(sha256_hex(new TextEncoder().encode(string_field(field_of(fixture, "dictionary"), "canonical_text"))))
            .toBe(hex_from_bytes(FIXTURE_DICTIONARY_SHA256));
    });

    it("names each display profile as the Console does", () => {
        const ids = as_object(field_of(fixture, "console_profile_ids"));
        const extents = as_object(field_of(fixture, "panel_extents"));
        for (const [name, id] of Object.entries(ids)) {
            const profile = get_display_profile_for_wire(wire_profile_by_name(name));
            expect(profile?.id, name).toBe(id);
            expect([profile?.width_px, profile?.height_px], name).toStrictEqual(extents[name]);
        }
        expect(Object.keys(ids)).toHaveLength(Object.keys(DISPLAY_PROFILES).length);
    });
});

describe("class 14: encode cases", () => {
    it.each(named(sections.encode))("%s encodes to the case's bytes", (name, entry) => {
        const model = model_from_json(field_of(entry, "model"));
        const device = fixture_device(string_field(entry, "device"));
        const encoded = encode_display_bundle(model, { device: device.device });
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
        expect(inspect(bytes, "obduck.display.DisplayBundle")).toBeNull();
        expect(canonical(model_from_wire(DisplayBundle.decode(bytes)))).toBe(canonical(model));
        const verdicts = judge(model, fixture_device(string_field(entry, "device")), entry);
        expect(verdicts.install).toStrictEqual(verdict_of(entry, "install"));
        expect(verdicts.boot.accepted).toBe(true);
    });

    it.each(named(sections.encode))("%s as a document passes the document validator", (name, entry) => {
        const document = document_form(model_from_json(field_of(entry, "model")), name);
        expect(document).not.toBeNull();
        expect(document_errors(document as DisplayDocument)).toStrictEqual([]);
    });

    it.each(named(sections.encode).filter(([name]) => DOCUMENT_PATH_CASES.has(name)))(
        "%s compiles from its document to the case's bytes",
        (name, entry) => {
            const model = model_from_json(field_of(entry, "model"));
            let document = document_form(model, name) as DisplayDocument;
            if (has_field(entry, "authored")) {
                // The values an author typed, which the encoder must round as binary32 does.
                const authored = as_object(field_of(entry, "authored"));
                document = {
                    ...document,
                    views: document.views.map((view) => ({
                        ...view,
                        widgets: view.widgets.map((widget) => ({
                            ...widget,
                            scale: { ...widget.scale, ...Object.fromEntries(Object.entries(authored).map(([key, value]) => [key, float_of(value)])) }
                        }))
                    }))
                };
            }
            const device = fixture_device(string_field(entry, "device"));
            const compiled = compile_display_bundle(document, {
                signals: SIGNALS,
                target: { ...device.device, dictionary_sha256: model.dictionary_sha256 }
            });
            if (!compiled.ok) {
                throw new Error(`${name} did not compile: ${JSON.stringify([compiled.issues, compiled.bundle_issues])}`);
            }
            expect(hex_from_bytes(compiled.bytes)).toBe(string_field(entry, "hex"));
        }
    );

    it("covers the compiler's path for most cases, and the encoder's for all", () => {
        expect(sections.encode).toHaveLength(7);
        expect([...DOCUMENT_PATH_CASES].every((name) => sections.encode.some((entry) => string_field(entry, "name") === name))).toBe(true);
    });

    it("writes the binary32 nearest the authored value", () => {
        const entry = sections.encode.find((candidate) => string_field(candidate, "name") === "float_rounding") as JsonValue;
        const bits = as_object(field_of(entry, "float_bits"));
        const view = new DataView(new ArrayBuffer(4));
        for (const [key, value] of Object.entries(as_object(field_of(entry, "authored")))) {
            view.setFloat32(0, Math.fround(float_of(value)));
            expect(view.getUint32(0).toString(16).padStart(8, "0"), key).toBe(bits[key]);
        }
    });
});

describe("class 14: decode-only cases", () => {
    const minimal_hex = string_field(sections.encode.find((entry) => string_field(entry, "name") === "minimal") as JsonValue, "hex");

    it.each(named(sections.decode_only))("%s decodes to its model, which both stages accept", (_name, entry) => {
        const model = model_from_json(field_of(entry, "model"));
        const bytes = bytes_from_hex(string_field(entry, "hex"));
        expect(inspect(bytes, "obduck.display.DisplayBundle")).toBeNull();
        expect(canonical(model_from_wire(DisplayBundle.decode(bytes)))).toBe(canonical(model));
        const verdicts = judge(model, fixture_device(string_field(entry, "device")), entry);
        expect(verdicts.install.accepted).toBe(true);
        expect(verdicts.boot.accepted).toBe(true);
    });

    it.each(named(sections.decode_only))("%s re-encodes in the producer's form, which is minimal's", (_name, entry) => {
        // No unknown field, fields in number order, and +0 where the case holds -0.
        const encoded = encode_display_bundle(model_from_json(field_of(entry, "model")));
        expect(encoded.ok && hex_from_bytes(encoded.bytes)).toBe(minimal_hex);
    });

    it("never writes -0: a document whose minimum is -0 encodes as one whose minimum is +0", () => {
        const entry = sections.decode_only.find((candidate) => string_field(candidate, "name") === "negative_zero_minimum") as JsonValue;
        const model = model_from_json(field_of(entry, "model"));
        const minimum = model.views[0]?.widgets[0]?.scale?.minimum;
        expect(Object.is(minimum, -0)).toBe(true);
        const encoded = encode_display_bundle(model);
        if (!encoded.ok) {
            throw new Error("refused");
        }
        const decoded = DisplayBundle.decode(encoded.bytes);
        expect(Object.is(decoded.views[0]?.widgets[0]?.scale?.minimum, 0)).toBe(true);
        expect(hex_from_bytes(encoded.bytes)).not.toBe(string_field(entry, "hex"));
    });
});

describe("class 14: refused cases", () => {
    it.each(named(sections.refused))("%s is refused at the desk for the case's rule", (name, entry) => {
        const install = verdict_of(entry, "install");
        const boot = verdict_of(entry, "boot");
        const bytes = bytes_from_hex(string_field(entry, "hex"));
        const refusal = inspect(bytes, "obduck.display.DisplayBundle");
        // The wire guard holds the bytes to display.options, as nanopb does: it refuses exactly
        // the cases that do not decode.
        expect(refusal !== null, `${name}: wire guard`).toBe(install.rule === "DECODE_FAILED");
        if (!has_field(entry, "model")) {
            expect(install.rule).toBe("DECODE_FAILED");
            return;
        }
        const model = model_from_json(field_of(entry, "model"));
        if (refusal === null) {
            expect(canonical(model_from_wire(DisplayBundle.decode(bytes))), `${name}: the model is the bytes`).toBe(canonical(model));
        }
        const verdicts = judge(model, fixture_device(string_field(entry, "device")), entry);
        expect(verdicts.install).toStrictEqual(install);
        expect(verdicts.boot).toStrictEqual(boot);
    });

    it.each(named(sections.refused).filter(([, entry]) => field_of(entry, "console_issue") !== null))(
        "%s as a document raises its console_issue",
        (name, entry) => {
            const issue = string_field(entry, "console_issue");
            const model = model_from_json(field_of(entry, "model"));
            const base = document_form(model, name);
            expect(base, `${name} has a document form`).not.toBeNull();
            const document = with_console_document(base as DisplayDocument, entry);
            const gap = DOCUMENT_FORM_GAPS[name];
            if (gap !== undefined) {
                expect(document_errors(document), gap).not.toContain(issue);
                expect(validate_bundle_model(model)[0]?.rule).toBe("DECODE_FAILED");
                return;
            }
            expect(document_errors(document)).toContain(issue);
        }
    );

    it.each(named(sections.refused).filter(([, entry]) => has_field(entry, "console_document")))(
        "%s is accepted by a validator that checks doubles, so only the binary32 check catches it",
        (name, entry) => {
            // The defect P1 found: the authored doubles are finite and ordered; their binary32
            // values are not.
            const scale = as_object(field_of(field_of(entry, "console_document"), "scale"));
            const minimum = has_field(scale, "minimum") ? float_of(field_of(scale, "minimum")) : 0;
            const maximum = float_of(field_of(scale, "maximum"));
            expect(Number.isFinite(minimum) && Number.isFinite(maximum) && minimum < maximum, name).toBe(true);
            const rounded = [Math.fround(minimum), Math.fround(maximum)];
            expect(Number.isFinite(rounded[0]) && Number.isFinite(rounded[1]) && (rounded[0] as number) < (rounded[1] as number), name)
                .toBe(false);
        }
    );

    it("refuses at the encoder every case a producer can check without the device's dictionary or panel", () => {
        const install_only = new Set(["DISPLAY_PROFILE_MISMATCH", "DICTIONARY_MISMATCH"]);
        for (const entry of sections.refused.filter((candidate) => has_field(candidate, "model"))) {
            const name = string_field(entry, "name");
            const model = model_from_json(field_of(entry, "model"));
            const device = fixture_device(string_field(entry, "device"));
            const encoded = encode_display_bundle(model, { device: device.device });
            expect(encoded.ok, name).toBe(install_only.has(verdict_of(entry, "install").rule ?? ""));
        }
    });
});

describe("class 14: dictionary cases", () => {
    it.each(named(sections.dictionary))("%s: install and boot verdicts from the bundle rules", (_name, entry) => {
        const model = model_from_json(field_of(entry, "model"));
        const verdicts = judge(model, fixture_device(string_field(entry, "device")), entry);
        expect(verdicts.install).toStrictEqual(verdict_of(entry, "install"));
        // At boot the bundle is accepted; a widget step 9 would refuse degrades instead.
        expect(verdicts.boot.accepted).toBe(true);
    });

    it.each(named(sections.dictionary))("%s: the document validator gives the same verdict", (name, entry) => {
        const document = document_form(model_from_json(field_of(entry, "model")), name) as DisplayDocument;
        const result = validate_display_document(document, { signals: SIGNALS });
        const issue = has_field(entry, "console_issue") ? field_of(entry, "console_issue") : null;
        if (issue === null) {
            expect(result.valid).toBe(true);
            expect(result.issues.map((candidate) => candidate.code)).toContain("SIGNAL_UNKNOWN");
        } else {
            expect(document_errors(document)).toContain(issue);
        }
    });
});
