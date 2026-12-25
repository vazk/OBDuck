// What a layout install sends: the bundle's bytes, the manifest that opens its transfer, and the
// transaction it belongs to (D-094, docs/17 § "Object transfer and layout install").
//
// Every manifest field comes from the bundle, as docs/14 fixes it for a display bundle: the
// object ID is the SHA-256 of the exact bytes, the target is the bundle's own, the format is the
// bundle's, and the decoded size limit equals the encoded size because format 1 is not
// compressed. Nothing here is typed by a caller, so a manifest cannot disagree with its bundle.

import { createHash, randomBytes } from "node:crypto";

import type { DisplayBundleModel } from "../display_studio/compiler/bundle_rules";
import { validate_bundle_model } from "../display_studio/compiler/bundle_rules";
import type { ObjectManifest } from "../protocol/object_messages";
import { BOUNDS, OBJECT_TYPE } from "../protocol/usb_constants";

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

export const sha256_of = (bytes: Uint8Array): Uint8Array => Uint8Array.from(createHash("sha256").update(bytes).digest());

export const new_transaction_id = (): Uint8Array => Uint8Array.from(randomBytes(BOUNDS.TRANSACTION_ID));

/**
 * The plan for installing `bundle`, which `model` was encoded into. Throws when the model is one
 * a Gauge would refuse for its own sake, before any device is involved.
 */
export const build_install_plan = (
    bundle: Uint8Array,
    model: DisplayBundleModel,
    transaction_id: Uint8Array = new_transaction_id()
): InstallPlan => {
    const issues = validate_bundle_model(model);
    if (issues.length > 0) {
        throw new RangeError(`the bundle breaks ${issues[0]?.rule ?? "a rule"}: ${issues[0]?.message ?? ""}`);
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
            target_device_id: Uint8Array.from(model.target_device_id),
            target_hw: model.target_hardware,
            format_version: model.format_version,
            encoded_size: bundle.length,
            decoded_size_limit: bundle.length,
            sha256
        },
        transaction_id: Uint8Array.from(transaction_id),
        display_profile: model.display_profile,
        dictionary_sha256: Uint8Array.from(model.dictionary_sha256)
    };
};
