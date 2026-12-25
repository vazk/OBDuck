import { describe, expect, it } from "vitest";

import { create_display_document } from "../display_studio/domain/defaults";
import { DISPLAY_PROFILE_IDS } from "../display_studio/domain/profiles";
import { compile_display_bundle } from "../display_studio/compiler/encode";
import { OBJECT_TYPE } from "../protocol/usb_constants";
import { build_install_plan, sha256_of } from "./install_plan";

const compiled = () => {
    const base = create_display_document({ id: "d", name: "D", display_profile_id: DISPLAY_PROFILE_IDS.WAVESHARE_143_CO5300 });
    const result = compile_display_bundle(
        {
            ...base,
            views: [{
                ...base.views[0]!,
                widgets: [{
                    id: "rpm",
                    kind: "dial",
                    style_id: "technical-dial",
                    label: "RPM",
                    signal: { signal_name: "engine_rpm", expected_unit: "rpm" },
                    scale: { minimum: 0, maximum: 8000, decimals: 0, dirty_epsilon: 25 },
                    bounds: { x: 0, y: 0, width: 466, height: 466 }
                }]
            }]
        },
        {
            signals: [{ name: "engine_rpm", unit: "rpm", type: "f32" }],
            target: { device_id: new Uint8Array(16).fill(0xc0), hardware: "waveshare-amoled-143", dictionary_sha256: new Uint8Array(32).fill(0xd7) }
        }
    );
    if (!result.ok) {
        throw new Error("the document must compile");
    }
    return result;
};

describe("build_install_plan", () => {
    it("fixes every manifest field from the bundle, as docs/14 does for a display bundle", () => {
        const { bytes, model } = compiled();
        const plan = build_install_plan(bytes, model, new Uint8Array(16).fill(0x10));
        expect(plan.manifest.object_id).toStrictEqual(sha256_of(bytes));
        expect(plan.manifest.sha256).toStrictEqual(sha256_of(bytes));
        expect(plan.manifest.object_type).toBe(OBJECT_TYPE.DISPLAY_BUNDLE);
        expect(plan.manifest.target_device_id).toStrictEqual(model.target_device_id);
        expect(plan.manifest.target_hw).toBe("waveshare-amoled-143");
        expect(plan.manifest.format_version).toBe(1);
        expect(plan.manifest.encoded_size).toBe(bytes.length);
        expect(plan.manifest.decoded_size_limit).toBe(bytes.length);
        expect(plan.display_profile).toBe(2);
        expect(plan.dictionary_sha256).toStrictEqual(new Uint8Array(32).fill(0xd7));
    });

    it("draws a fresh 16-byte transaction ID, and refuses one of another length", () => {
        const { bytes, model } = compiled();
        const first = build_install_plan(bytes, model);
        const second = build_install_plan(bytes, model);
        expect(first.transaction_id).toHaveLength(16);
        expect(first.transaction_id).not.toStrictEqual(second.transaction_id);
        expect(() => build_install_plan(bytes, model, new Uint8Array(15))).toThrow(RangeError);
    });

    it("refuses a model a Gauge would refuse for its own sake", () => {
        const { bytes, model } = compiled();
        expect(() => build_install_plan(bytes, { ...model, display_profile: 0 })).toThrow(/PROFILE_UNKNOWN/u);
    });
});
