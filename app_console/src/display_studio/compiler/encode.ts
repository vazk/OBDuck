// From the layout model to display bundle bytes: `obduck.display.DisplayBundle` (D-094).
//
// docs/14 § "Display bundle format 1 — frozen" gives the producer rules, and every one is here:
//
//   - Compile deterministically. `compile.ts` deduplicates and sorts the styles and keeps views
//     and widgets in authored order; this adds nothing of its own to the order.
//   - Encode in field-number order and omit default values, as `protoc` does. The generated
//     ts-proto writer does exactly that, and the class 14 vectors hold it to protoc's bytes.
//   - Validate each float as binary32 rounds it (`validate_bundle_model()` and the document
//     validator both use `Math.fround`), and write the rounded value.
//   - Write zero as +0.0, never -0.0. A -0 in the model is written as +0, which, being a default,
//     is omitted.
//   - Always emit `colors`, `signal`, `scale` and `bounds`, an empty `colors` included.
//   - Refuse, before the transfer starts, anything a Gauge would refuse.
//
// Production code encodes and never decodes a bundle. The SHA-256 the transfer carries is over
// these exact bytes (D-094), so the install session hashes what this returns, not a model.

import type { DisplayDocument, GaugeKind, SignalCatalogEntry } from "../domain/model";
import { DISPLAY_PROFILES, type DisplayProfile } from "../domain/profiles";
import { DisplayBundle } from "../../protocol/generated/display";
import type * as wire from "../../protocol/generated/display";
import { compile_display_document } from "./compile";
import type { DisplayBundleIr } from "./ir";
import type { DisplayValidationIssue } from "../domain/validation";
import {
    DISPLAY_BUNDLE_FORMAT_VERSION,
    type BundleDevice,
    type BundleIssue,
    type DisplayBundleModel,
    validate_bundle_model,
    WIRE_WIDGET_KIND
} from "./bundle_rules";

/** The `DisplayBundle` fields a document does not hold: whom the bundle is for. */
export interface BundleTarget extends BundleDevice {
    /** The SHA-256 of the dictionary the document is compiled against: the project's current
     * dictionary, which the Gauge must hold at install (D-094). */
    dictionary_sha256: Uint8Array;
}

export const WIRE_KIND_BY_GAUGE_KIND: Readonly<Record<GaugeKind, number>> = {
    dial: WIRE_WIDGET_KIND.DIAL,
    number: WIRE_WIDGET_KIND.NUMBER,
    bar: WIRE_WIDGET_KIND.BAR,
    lamp: WIRE_WIDGET_KIND.LAMP
};

/** The bundle model for `ir` on `target`. Pure: every value is copied, none is checked here. */
export const bundle_model_from_ir = (
    ir: DisplayBundleIr,
    target: BundleTarget,
    profiles: Readonly<Record<string, DisplayProfile>> = DISPLAY_PROFILES
): DisplayBundleModel => {
    const profile = profiles[ir.display_profile_id];
    return {
        format_version: DISPLAY_BUNDLE_FORMAT_VERSION,
        target_device_id: Uint8Array.from(target.device_id),
        target_hardware: target.hardware,
        // An unknown profile becomes UNSPECIFIED, which the bundle rules refuse.
        display_profile: profile?.wire_profile ?? 0,
        dictionary_sha256: Uint8Array.from(target.dictionary_sha256),
        follow_group: ir.follow_group,
        default_view_index: ir.default_view_index,
        styles: ir.styles.map((style) => ({ kind: WIRE_KIND_BY_GAUGE_KIND[style.kind], colors: { ...style.colors } })),
        views: ir.views.map((view) => ({
            name: view.name,
            widgets: view.widgets.map((widget) => ({
                kind: WIRE_KIND_BY_GAUGE_KIND[widget.kind],
                style_index: widget.style_index,
                label: widget.label,
                signal: { ...widget.signal },
                scale: { ...widget.scale },
                bounds: { ...widget.bounds }
            }))
        }))
    };
};

/** The value as binary32, with -0 written as +0 (docs/14's producer rule). */
const wire_float = (value: number): number => {
    const rounded = Math.fround(value);
    return Object.is(rounded, -0) ? 0 : rounded;
};

const to_wire = (model: DisplayBundleModel): wire.DisplayBundle => ({
    format_version: model.format_version,
    target_device_id: model.target_device_id,
    target_hardware: model.target_hardware,
    display_profile: model.display_profile as wire.DisplayProfile,
    dictionary_sha256: model.dictionary_sha256,
    follow_group: model.follow_group,
    default_view_index: model.default_view_index,
    styles: model.styles.map((style) => ({
        kind: style.kind as wire.WidgetKind,
        // Present even when every colour is 0: a decoder that started from the firmware's own
        // defaults would otherwise draw the wrong colours.
        colors: style.colors === null ? undefined : { ...style.colors }
    })),
    views: model.views.map((view) => ({
        name: view.name,
        widgets: view.widgets.map((widget) => ({
            kind: widget.kind as wire.WidgetKind,
            style_index: widget.style_index,
            label: widget.label,
            signal: widget.signal === null ? undefined : { ...widget.signal },
            scale: widget.scale === null
                ? undefined
                : {
                    minimum: wire_float(widget.scale.minimum),
                    maximum: wire_float(widget.scale.maximum),
                    decimals: widget.scale.decimals,
                    dirty_epsilon: wire_float(widget.scale.dirty_epsilon)
                },
            bounds: widget.bounds === null ? undefined : { ...widget.bounds }
        }))
    }))
});

export type BundleEncodeResult =
    | { ok: true; bytes: Uint8Array }
    | { ok: false; issues: readonly BundleIssue[] };

/**
 * The bundle's bytes, or every rule it breaks. `device` is the Gauge it is for, when known; the
 * model's own target is always checked for shape.
 */
export const encode_display_bundle = (
    model: DisplayBundleModel,
    options: { device?: BundleDevice; profiles?: Readonly<Record<string, DisplayProfile>> } = {}
): BundleEncodeResult => {
    const issues = validate_bundle_model(model, options);
    if (issues.length > 0) {
        return { ok: false, issues };
    }
    return { ok: true, bytes: DisplayBundle.encode(to_wire(model)).finish() };
};

export interface DisplayBundleCompileOptions {
    /** The active signals of the dictionary `target.dictionary_sha256` names. */
    signals: readonly SignalCatalogEntry[];
    target: BundleTarget;
    profiles?: Readonly<Record<string, DisplayProfile>>;
}

export type DisplayBundleCompileResult =
    | {
          ok: true;
          bytes: Uint8Array;
          model: DisplayBundleModel;
          ir: DisplayBundleIr;
          /** Warnings, such as a signal the dictionary does not hold yet. */
          issues: readonly DisplayValidationIssue[];
      }
    | {
          ok: false;
          issues: readonly DisplayValidationIssue[];
          bundle_issues: readonly BundleIssue[];
      };

/** A document compiled and encoded for one Gauge: validated, compiled, checked as a bundle. */
export const compile_display_bundle = (
    document: DisplayDocument,
    options: DisplayBundleCompileOptions
): DisplayBundleCompileResult => {
    const profiles = options.profiles ?? DISPLAY_PROFILES;
    const compiled = compile_display_document(document, { signals: options.signals, profiles });
    if (!compiled.ok) {
        return { ok: false, issues: compiled.issues, bundle_issues: [] };
    }
    const model = bundle_model_from_ir(compiled.ir, options.target, profiles);
    const encoded = encode_display_bundle(model, { device: options.target, profiles });
    if (!encoded.ok) {
        return { ok: false, issues: compiled.issues, bundle_issues: encoded.issues };
    }
    return { ok: true, bytes: encoded.bytes, model, ir: compiled.ir, issues: compiled.issues };
};
