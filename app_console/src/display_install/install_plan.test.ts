import { describe, expect, it } from "vitest";

import { create_display_document, single_channel_widget } from "../display_studio/domain/defaults";
import { DISPLAY_PROFILE_IDS } from "../display_studio/domain/profiles";
import { compile_display_bundle } from "../display_studio/compiler/encode";
import { OBJECT_TYPE } from "../protocol/usb_constants";
import { build_install_plan, bundle_needs_of, gauge_image_of, gauge_refusal_for_plan, sha256_of } from "./install_plan";

const compiled = () => {
    const base = create_display_document({ id: "d", name: "D", display_profile_id: DISPLAY_PROFILE_IDS.WAVESHARE_143_CO5300 });
    const result = compile_display_bundle(
        {
            ...base,
            views: [{
                ...base.views[0]!,
                widgets: [single_channel_widget({
                    id: "rpm",
                    kind: "dial",
                    label: "RPM",
                    signal_name: "engine_rpm",
                    source_unit: "rpm",
                    scale: { minimum: 0, maximum: 8000, decimals: 0, dirty_epsilon: 25 },
                    bounds: { x: 0, y: 0, width: 466, height: 466 }
                })]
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
        expect(plan.manifest.format_version).toBe(2);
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

    it("refuses an envelope no Gauge could take", () => {
        const { bytes, model } = compiled();
        expect(() => build_install_plan(bytes, { ...model, target_device_id: new Uint8Array(16) })).toThrow(/not all zero/u);
        expect(() => build_install_plan(bytes, { ...model, target_device_id: new Uint8Array(15).fill(1) })).toThrow(RangeError);
        expect(() => build_install_plan(bytes, { ...model, dictionary_sha256: new Uint8Array(31) })).toThrow(/32 bytes/u);
        expect(() => build_install_plan(bytes, { ...model, target_hardware: "" })).toThrow(/printable ASCII/u);
        expect(() => build_install_plan(bytes, { ...model, format_version: 0 })).toThrow(/not format 2/u);
        expect(() => build_install_plan(bytes, { ...model, format_version: 1 })).toThrow(/not format 2/u);
        expect(() => build_install_plan(new Uint8Array(0), model)).toThrow(/empty/u);
    });

    it("plans from an envelope alone, with no needs of the Gauge's image", () => {
        const { bytes, model } = compiled();
        const envelope = {
            format_version: model.format_version,
            target_device_id: model.target_device_id,
            target_hardware: model.target_hardware,
            display_profile: model.display_profile,
            dictionary_sha256: model.dictionary_sha256
        };
        const plan = build_install_plan(bytes, envelope);
        expect(plan.manifest).toStrictEqual(build_install_plan(bytes, model).manifest);
        expect(plan.needs).toBeNull();
    });

    it("says what a format 2 bundle needs of the Gauge's image", () => {
        const { bytes, model } = compiled();
        expect(build_install_plan(bytes, model).needs).toStrictEqual({ gauge_styles: [1], value_fonts: [1], display_units: [8] });
        expect(bundle_needs_of(model)).toStrictEqual(build_install_plan(bytes, model).needs);
    });
});

describe("gauge_refusal_for_plan", () => {
    const plan = () => {
        const { bytes, model } = compiled();
        return build_install_plan(bytes, model);
    };

    it("takes a Gauge that lists format 2, and tells one that lists only format 1 to update its firmware", () => {
        expect(gauge_refusal_for_plan({ supported_formats: [2] }, plan())).toBeNull();
        expect(gauge_refusal_for_plan({ supported_formats: [1, 2] }, plan())).toBeNull();
        expect(gauge_refusal_for_plan({ supported_formats: [1] }, plan())).toStrictEqual({
            refusal: "FORMAT_UNSUPPORTED",
            message: "this Gauge's firmware takes layout format 1, and this layout is format 2: update the Gauge's firmware, then install"
        });
        expect(gauge_refusal_for_plan({ supported_formats: [] }, plan())?.message).toBe("this Gauge takes no layout format, not format 2");
        expect(gauge_refusal_for_plan({ supported_formats: [3] }, plan())?.message).toBe("this Gauge takes layout format 3, not format 2");
    });

    it("refuses a style, font or unit the Gauge's image lacks, once the Gauge says what it has", () => {
        const full = { gauge_styles: [1, 2], value_fonts: [1], display_units: [0, 8] };
        expect(gauge_refusal_for_plan({ supported_formats: [2] }, plan(), full)).toBeNull();
        expect(gauge_refusal_for_plan({ supported_formats: [2] }, plan(), { ...full, gauge_styles: [2], display_units: [0] })).toStrictEqual({
            refusal: "IMAGE_UNSUPPORTED",
            message: "this Gauge's firmware lacks style 1, display unit 8: update its firmware, or choose another style"
        });
        // A plan made from an envelope alone needs nothing it can name.
        expect(gauge_refusal_for_plan({ supported_formats: [2] }, { ...plan(), needs: null }, { ...full, gauge_styles: [] })).toBeNull();
    });

    it("reads the image a Gauge reports in display.supported", () => {
        expect(gauge_image_of({
            status: { status: 0, detail_code: 0, human_detail: "" },
            object_type: OBJECT_TYPE.DISPLAY_BUNDLE,
            supported_formats: [2],
            max_encoded_bytes: 31302,
            active: null,
            previous: null,
            boot_outcome: 0,
            boot_detail: "",
            display: {
                display_profile: 2,
                dictionary_current: true,
                built_in_layout: false,
                supported: { gauge_styles: [1, 2], value_fonts: [1], display_units: [0, 1, 8] }
            },
            pending_transaction_id: new Uint8Array(0)
        })).toStrictEqual({ gauge_styles: [1, 2], value_fonts: [1], display_units: [0, 1, 8] });
    });

    it("reads no image from a Gauge that reports none: every value display.proto lists is assumed", () => {
        expect(gauge_image_of({
            status: { code: 0, detail_code: 0, human_detail: "" },
            object_type: OBJECT_TYPE.DISPLAY_BUNDLE,
            supported_formats: [2],
            max_encoded_bytes: 31302,
            active: null,
            previous: null,
            boot_outcome: 0,
            boot_detail: "",
            display: null,
            pending_transaction_id: new Uint8Array(0)
        } as unknown as Parameters<typeof gauge_image_of>[0])).toBeNull();
    });
});
