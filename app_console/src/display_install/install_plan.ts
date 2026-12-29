// What a layout install sends: the bundle's bytes, the manifest that opens its transfer, and the
// transaction it belongs to (D-094, docs/17 § "Object transfer and layout install").
//
// Every manifest field comes from the bundle, as docs/14 fixes it for a display bundle: the
// object ID is the SHA-256 of the exact bytes, the target is the bundle's own, the format is the
// bundle's, and the decoded size limit equals the encoded size because a display bundle is not
// compressed. Nothing here is typed by a caller, so a manifest cannot disagree with its bundle.
//
// The plan needs only the bundle's envelope, fields 1 to 5. The bundle's content was judged when
// it was encoded (`compile_display_bundle()`). The only format is format 2 (D-105): a plan for
// any other is refused, since this Console encodes no other.

import { createHash, randomBytes } from "node:crypto";

import type { BundleImage, DisplayBundleModel } from "../display_studio/compiler/bundle_rules";
import { DISPLAY_BUNDLE_FORMAT_VERSION } from "../display_studio/compiler/bundle_rules";
import type { GetObjectStatusResponse, ObjectManifest } from "../protocol/object_messages";
import { BOUNDS, OBJECT_TYPE } from "../protocol/usb_constants";

/** The envelope of a bundle model: whom it is for and what it was compiled against. */
export type InstallPlanSource = Pick<
    DisplayBundleModel,
    "format_version" | "target_device_id" | "target_hardware" | "display_profile" | "dictionary_sha256"
>;

/** The `GaugeStyle`, `ValueFont` and `DisplayUnit` values a format 2 bundle names, each once, in
 * ascending order. */
export interface BundleNeeds {
    gauge_styles: number[];
    value_fonts: number[];
    display_units: number[];
}

export interface InstallPlan {
    bundle: Uint8Array;
    manifest: ObjectManifest;
    /** 16 random bytes. The caller keeps it with the device record, so a later run resumes. */
    transaction_id: Uint8Array;
    /** The panel the bundle was compiled for: the Gauge must report the same (D-094). */
    display_profile: number;
    /** The dictionary the bundle was compiled against: the Gauge must hold the same. */
    dictionary_sha256: Uint8Array;
    /** What the bundle needs of the Gauge's image, when the plan was made from a bundle model;
     * null when it was made from an envelope alone. */
    needs: BundleNeeds | null;
}

const sorted_unique = (values: Iterable<number>): number[] => [...new Set(values)].sort((left, right) => left - right);

/** The styles, fonts and units a format 2 model names. */
export const bundle_needs_of = (model: DisplayBundleModel): BundleNeeds => ({
    gauge_styles: sorted_unique(model.styles.map((style) => style.style)),
    value_fonts: sorted_unique(model.styles.map((style) => style.value_font)),
    display_units: sorted_unique(model.views.flatMap((view) => view.channels.map((channel) => channel.unit)))
});

const is_bundle_model = (source: InstallPlanSource | DisplayBundleModel): source is DisplayBundleModel =>
    "styles" in source && "views" in source;

/**
 * The `GaugeStyle`, `ValueFont` and `DisplayUnit` values a Gauge's image draws, as its
 * `GetObjectStatus` reports them in `display.supported` (D-100: "A Gauge reports which styles and
 * fonts it has"). null when the Gauge says nothing: then the Console assumes every value
 * `display.proto` lists, and a Gauge whose image lacks one refuses the bundle at its step 6 with
 * STYLE_UNSUPPORTED, VALUE_FONT_UNSUPPORTED or DISPLAY_UNIT_INVALID.
 */
export const gauge_image_of = (status: GetObjectStatusResponse): BundleImage | null => {
    const supported = status.display?.supported ?? null;
    if (supported === null) {
        return null;
    }
    return {
        gauge_styles: [...supported.gauge_styles],
        value_fonts: [...supported.value_fonts],
        display_units: [...supported.display_units]
    };
};

/** Why a Gauge, by its own `GetObjectStatus`, cannot take a plan. */
export interface GaugeRefusal {
    refusal: "FORMAT_UNSUPPORTED" | "IMAGE_UNSUPPORTED";
    message: string;
}

/**
 * Whether the Gauge that answered `status` takes `plan`'s format and, when it says what its image
 * has, every style, font and unit the plan names; null when it does. A Gauge lists the formats it
 * decodes in `supported_formats`, and decodes one format only (D-100), so a Gauge still running
 * format 1 is told to update its firmware rather than sent a bundle it would refuse.
 */
export const gauge_refusal_for_plan = (
    status: Pick<GetObjectStatusResponse, "supported_formats">,
    plan: Pick<InstallPlan, "manifest" | "needs">,
    image: BundleImage | null = null
): GaugeRefusal | null => {
    const format = plan.manifest.format_version;
    if (!status.supported_formats.includes(format)) {
        const listed = status.supported_formats.length === 0 ? "no layout format" : `layout format ${status.supported_formats.join(", ")}`;
        const older = status.supported_formats.length > 0 && status.supported_formats.every((supported) => supported < format);
        return {
            refusal: "FORMAT_UNSUPPORTED",
            message: older
                ? `this Gauge's firmware takes ${listed}, and this layout is format ${String(format)}: update the Gauge's firmware, then install`
                : `this Gauge takes ${listed}, not format ${String(format)}`
        };
    }
    if (image !== null && plan.needs !== null) {
        const missing = [
            ...plan.needs.gauge_styles.filter((value) => !image.gauge_styles.includes(value)).map((value) => `style ${String(value)}`),
            ...plan.needs.value_fonts.filter((value) => !image.value_fonts.includes(value)).map((value) => `value font ${String(value)}`),
            ...plan.needs.display_units.filter((value) => !image.display_units.includes(value)).map((value) => `display unit ${String(value)}`)
        ];
        if (missing.length > 0) {
            return {
                refusal: "IMAGE_UNSUPPORTED",
                message: `this Gauge's firmware lacks ${missing.join(", ")}: update its firmware, or choose another style`
            };
        }
    }
    return null;
};

/** The bundle envelope's bounds, as `display.options` states them. */
const DEVICE_ID_BYTES = 16;
const SHA256_BYTES = 32;
const HARDWARE_BYTES = 32;
const PRINTABLE_ASCII = /^[\x20-\x7e]+$/u;

export const sha256_of = (bytes: Uint8Array): Uint8Array => Uint8Array.from(createHash("sha256").update(bytes).digest());

export const new_transaction_id = (): Uint8Array => Uint8Array.from(randomBytes(BOUNDS.TRANSACTION_ID));

/**
 * The plan for installing `bundle`, whose envelope `source` holds. A bundle model also says what
 * the bundle needs of the Gauge's image. Throws when the envelope is one no Gauge could take, or
 * is not format 2, before any device is involved.
 */
export const build_install_plan = (
    bundle: Uint8Array,
    source: InstallPlanSource | DisplayBundleModel,
    transaction_id: Uint8Array = new_transaction_id()
): InstallPlan => {
    if (source.format_version !== DISPLAY_BUNDLE_FORMAT_VERSION) {
        throw new RangeError(
            `format ${String(source.format_version)} is not format ${String(DISPLAY_BUNDLE_FORMAT_VERSION)}, the bundle format this Console sends`
        );
    }
    if (source.target_device_id.length !== DEVICE_ID_BYTES || source.target_device_id.every((byte) => byte === 0)) {
        throw new RangeError(`the bundle's target_device_id must be ${String(DEVICE_ID_BYTES)} bytes, not all zero`);
    }
    if (source.dictionary_sha256.length !== SHA256_BYTES) {
        throw new RangeError(`the bundle's dictionary_sha256 must be ${String(SHA256_BYTES)} bytes`);
    }
    if (!PRINTABLE_ASCII.test(source.target_hardware) || source.target_hardware.length > HARDWARE_BYTES) {
        throw new RangeError(`the bundle's target_hardware must be 1 to ${String(HARDWARE_BYTES)} printable ASCII characters`);
    }
    if (transaction_id.length !== BOUNDS.TRANSACTION_ID) {
        throw new RangeError(`a transaction ID is ${String(BOUNDS.TRANSACTION_ID)} bytes`);
    }
    if (bundle.length === 0) {
        throw new RangeError("an empty bundle");
    }
    const sha256 = sha256_of(bundle);
    return {
        bundle,
        manifest: {
            object_id: sha256,
            object_type: OBJECT_TYPE.DISPLAY_BUNDLE,
            target_device_id: Uint8Array.from(source.target_device_id),
            target_hw: source.target_hardware,
            format_version: source.format_version,
            encoded_size: bundle.length,
            decoded_size_limit: bundle.length,
            sha256
        },
        transaction_id: Uint8Array.from(transaction_id),
        display_profile: source.display_profile,
        dictionary_sha256: Uint8Array.from(source.dictionary_sha256),
        needs: is_bundle_model(source) ? bundle_needs_of(source) : null
    };
};
