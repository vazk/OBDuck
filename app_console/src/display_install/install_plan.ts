// What a layout install sends: the bundle's bytes, the manifest that opens its transfer, and the
// transaction it belongs to (D-094, docs/17 § "Object transfer and layout install").
//
// Every manifest field comes from the bundle, as docs/14 fixes it for a display bundle: the
// object ID is the SHA-256 of the exact bytes, the target is the bundle's own, the format is the
// bundle's, and the decoded size limit equals the encoded size because a display bundle is not
// compressed. Nothing here is typed by a caller, so a manifest cannot disagree with its bundle.
//
// The plan needs only the bundle's envelope, which every format carries in fields 1 to 5. The
// bundle's content was judged when it was encoded (`compile_display_bundle()`), against the
// rules of its own format.

import { createHash, randomBytes } from "node:crypto";

import type { DisplayBundleModel } from "../display_studio/compiler/bundle_rules";
import type { ObjectManifest } from "../protocol/object_messages";
import { BOUNDS, OBJECT_TYPE } from "../protocol/usb_constants";

/** The envelope of a bundle model, whatever its format: whom it is for and what it was compiled
 * against. */
export type InstallPlanSource = Pick<
    DisplayBundleModel,
    "format_version" | "target_device_id" | "target_hardware" | "display_profile" | "dictionary_sha256"
>;

export interface InstallPlan {
    bundle: Uint8Array;
    manifest: ObjectManifest;
    /** 16 random bytes. The caller keeps it with the device record, so a later run resumes. */
    transaction_id: Uint8Array;
    /** The panel the bundle was compiled for: the Gauge must report the same (D-094). */
    display_profile: number;
    /** The dictionary the bundle was compiled against: the Gauge must hold the same. */
    dictionary_sha256: Uint8Array;
}

/** The bundle envelope's bounds, the same in every format's `display.options` lines. */
const DEVICE_ID_BYTES = 16;
const SHA256_BYTES = 32;
const HARDWARE_BYTES = 32;
const PRINTABLE_ASCII = /^[\x20-\x7e]+$/u;

export const sha256_of = (bytes: Uint8Array): Uint8Array => Uint8Array.from(createHash("sha256").update(bytes).digest());

export const new_transaction_id = (): Uint8Array => Uint8Array.from(randomBytes(BOUNDS.TRANSACTION_ID));

/**
 * The plan for installing `bundle`, whose envelope `source` holds. Throws when the envelope is one
 * no Gauge could take, before any device is involved.
 */
export const build_install_plan = (
    bundle: Uint8Array,
    source: InstallPlanSource,
    transaction_id: Uint8Array = new_transaction_id()
): InstallPlan => {
    if (!Number.isInteger(source.format_version) || source.format_version < 1) {
        throw new RangeError(`format ${String(source.format_version)} is not a bundle format`);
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
        dictionary_sha256: Uint8Array.from(source.dictionary_sha256)
    };
};
