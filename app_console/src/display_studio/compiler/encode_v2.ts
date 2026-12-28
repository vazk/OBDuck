// From a bundle model to display bundle bytes: `obduck.display.DisplayBundleV2` (D-100).
//
// docs/14 § "Display bundle format 2 — candidate" gives the producer rules, format 1's and three
// more, and every one is here or in the compiler:
//
//   - Compile deterministically: styles deduplicated and sorted, views and widgets in authored
//     order (`compile.ts`). This adds nothing of its own to the order.
//   - Write each view's channels and reference points in widget order. The model already holds
//     them so; the compiler flattens them in widget order.
//   - Encode in field-number order and omit default values, as `protoc` does. The generated
//     ts-proto writer does exactly that, and the class 17 vectors hold it to protoc's bytes. An
//     optional float (`warn_lo`, `warn_hi`, `target`, `origin`) is written whenever it is present,
//     zero included, and never when it is absent.
//   - Validate each float as binary32 rounds it (`validate_bundle_model()` uses `Math.fround`),
//     and write the rounded value.
//   - Write zero as +0.0, never -0.0. A -0 in the model is written as +0, which, being a default,
//     is omitted unless the field is optional and present.
//   - Always emit `colors` and `bounds`, an empty `colors` included.
//   - Compute `flags` from the user's choices (the compiler does); 0 shows neither value nor label.
//   - Leave every numeric field of a `lamp` channel unset (the compiler does; the rules refuse a
//     model that sets one).
//   - Refuse, before the transfer starts, anything a Gauge would refuse.
//
// Production code encodes and never decodes a bundle. The SHA-256 the transfer carries is over
// these exact bytes (D-094), so the install session hashes what this returns, not a model.

import type { DisplayProfile } from "../domain/profiles";
import { DisplayBundleV2 } from "../../protocol/generated/display";
import type * as wire from "../../protocol/generated/display";
import {
    type BundleDevice,
    type BundleImage,
    type BundleIssue,
    type DisplayBundleModel,
    validate_bundle_model
} from "./bundle_rules_v2";

/** The value as binary32, with -0 written as +0 (docs/14's producer rule). */
export const wire_float = (value: number): number => {
    const rounded = Math.fround(value);
    return Object.is(rounded, -0) ? 0 : rounded;
};

const optional_float = (value: number | null): number | undefined => value === null ? undefined : wire_float(value);

const to_wire = (model: DisplayBundleModel): wire.DisplayBundleV2 => ({
    format_version: model.format_version,
    target_device_id: model.target_device_id,
    target_hardware: model.target_hardware,
    display_profile: model.display_profile as wire.DisplayProfile,
    dictionary_sha256: model.dictionary_sha256,
    follow_group: model.follow_group,
    default_view_index: model.default_view_index,
    styles: model.styles.map((style) => ({
        // Present even when every colour is 0: a decoder that started from the firmware's own
        // defaults would otherwise draw the wrong colours.
        colors: style.colors === null ? undefined : { ...style.colors },
        style: style.style as wire.GaugeStyle,
        value_font: style.value_font as wire.ValueFont,
        light_face: style.light_face
    })),
    views: model.views.map((view) => ({
        name: view.name,
        widgets: view.widgets.map((widget) => ({
            kind: widget.kind as wire.WidgetKind,
            style_index: widget.style_index,
            bounds: widget.bounds === null ? undefined : { ...widget.bounds },
            channel_count: widget.channel_count,
            variant: widget.variant,
            flags: widget.flags,
            param: widget.param,
            reference_point_count: widget.reference_point_count
        })),
        channels: view.channels.map((channel) => {
            const written: wire.Channel = {
                label: channel.label,
                signal_name: channel.signal_name,
                source_unit: channel.source_unit,
                unit: channel.unit as wire.DisplayUnit,
                gain: wire_float(channel.gain),
                offset: wire_float(channel.offset),
                minimum: wire_float(channel.minimum),
                maximum: wire_float(channel.maximum),
                decimals: channel.decimals,
                dirty_epsilon: wire_float(channel.dirty_epsilon)
            };
            const warn_lo = optional_float(channel.warn_lo);
            const warn_hi = optional_float(channel.warn_hi);
            const target = optional_float(channel.target);
            const origin = optional_float(channel.origin);
            return {
                ...written,
                ...(warn_lo === undefined ? {} : { warn_lo }),
                ...(warn_hi === undefined ? {} : { warn_hi }),
                ...(target === undefined ? {} : { target }),
                ...(origin === undefined ? {} : { origin })
            };
        }),
        reference_points: view.reference_points.map((point) => ({ x: wire_float(point.x), y: wire_float(point.y) }))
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
    options: { device?: BundleDevice; image?: BundleImage; profiles?: Readonly<Record<string, DisplayProfile>> } = {}
): BundleEncodeResult => {
    const issues = validate_bundle_model(model, options);
    if (issues.length > 0) {
        return { ok: false, issues };
    }
    return { ok: true, bytes: DisplayBundleV2.encode(to_wire(model)).finish() };
};
