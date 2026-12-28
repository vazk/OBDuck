import { readFileSync } from "node:fs";
import { resolve } from "node:path";

import { describe, expect, it } from "vitest";

import { DisplayProfile as WireProfile, WidgetKind as WireKind } from "../../protocol/generated/display";
import { BUNDLE_BOUNDS, WIRE_WIDGET_KIND } from "../compiler/bundle_rules";
import { WIRE_KIND_BY_GAUGE_KIND } from "../compiler/encode";
import { DISPLAY_PROFILE_IDS, DISPLAY_PROFILES, WIRE_DISPLAY_PROFILE } from "./profiles";
import { FIRMWARE_LAYOUT_LIMITS } from "./validation";

const repository_file = (relative_path: string): string =>
    readFileSync(resolve(process.cwd(), "..", relative_path), "utf8");

/** `schema/display.options`, the single source of D-067's bounds since D-094: each line's
 * `max_size` or `max_count`, by fully qualified field. */
const display_options = (): Map<string, number> => {
    const bounds = new Map<string, number>();
    for (const line of repository_file("schema/display.options").split("\n")) {
        const match = /^(obduck\.display\.\S+)\s+max_(?:size|count):(\d+)\s*$/u.exec(line);
        if (match?.[1] !== undefined && match[2] !== undefined) {
            bounds.set(match[1], Number(match[2]));
        }
    }
    return bounds;
};

const option = (bounds: Map<string, number>, field: string): number => {
    const value = bounds.get(`obduck.display.${field}`);
    if (value === undefined) {
        throw new Error(`display.options has no bound for ${field}`);
    }
    return value;
};

describe("Console/schema layout parity", () => {
    it("fails when a bound in display.options drifts from the Console's copy", () => {
        const bounds = display_options();
        // A string's max_size holds nanopb's terminator; a bytes field's is exact.
        expect(FIRMWARE_LAYOUT_LIMITS.signal_name_utf8_bytes + 1).toBe(option(bounds, "SignalBinding.signal_name"));
        expect(FIRMWARE_LAYOUT_LIMITS.expected_unit_utf8_bytes + 1).toBe(option(bounds, "SignalBinding.expected_unit"));
        expect(FIRMWARE_LAYOUT_LIMITS.label_utf8_bytes + 1).toBe(option(bounds, "Widget.label"));
        expect(FIRMWARE_LAYOUT_LIMITS.view_name_utf8_bytes + 1).toBe(option(bounds, "View.name"));
        expect(FIRMWARE_LAYOUT_LIMITS.max_widgets_per_view).toBe(option(bounds, "View.widgets"));
        expect(FIRMWARE_LAYOUT_LIMITS.max_styles_per_layout).toBe(option(bounds, "DisplayBundle.styles"));
        expect(FIRMWARE_LAYOUT_LIMITS.max_views_per_layout).toBe(option(bounds, "DisplayBundle.views"));
        expect(BUNDLE_BOUNDS.DEVICE_ID_BYTES).toBe(option(bounds, "DisplayBundle.target_device_id"));
        expect(BUNDLE_BOUNDS.HARDWARE_CHARS + 1).toBe(option(bounds, "DisplayBundle.target_hardware"));
        expect(BUNDLE_BOUNDS.SHA256_BYTES).toBe(option(bounds, "DisplayBundle.dictionary_sha256"));
        // display.options also bounds format 2 (D-100), whose messages are Channel and the ...V2
        // names. Format 1 has exactly these ten lines.
        const format_2 = /^obduck\.display\.(?:Channel|WidgetV2|ViewV2|DisplayBundleV2)\./u;
        expect([...bounds.keys()].filter((field) => !format_2.test(field))).toHaveLength(10);
        expect(Object.values(DISPLAY_PROFILES).every(
            (profile) => profile.max_widgets_per_view === FIRMWARE_LAYOUT_LIMITS.max_widgets_per_view
        )).toBe(true);
    });

    it("fails when a wire enum value drifts from display.proto", () => {
        expect(WIRE_DISPLAY_PROFILE).toStrictEqual({
            UNSPECIFIED: WireProfile.DISPLAY_PROFILE_UNSPECIFIED,
            WAVESHARE_143_SH8601: WireProfile.DISPLAY_PROFILE_WAVESHARE_143_SH8601,
            WAVESHARE_143_CO5300: WireProfile.DISPLAY_PROFILE_WAVESHARE_143_CO5300,
            WAVESHARE_164_CO5300_V1: WireProfile.DISPLAY_PROFILE_WAVESHARE_164_CO5300_V1,
            WAVESHARE_164_CO5300_V2: WireProfile.DISPLAY_PROFILE_WAVESHARE_164_CO5300_V2
        });
        expect(WIRE_WIDGET_KIND).toStrictEqual({
            UNSPECIFIED: WireKind.WIDGET_KIND_UNSPECIFIED,
            DIAL: WireKind.WIDGET_KIND_DIAL,
            NUMBER: WireKind.WIDGET_KIND_NUMBER,
            BAR: WireKind.WIDGET_KIND_BAR,
            LAMP: WireKind.WIDGET_KIND_LAMP
        });
        expect(WIRE_KIND_BY_GAUGE_KIND).toStrictEqual({ dial: 1, number: 2, bar: 3, lamp: 4 });
        for (const [key, id] of Object.entries(DISPLAY_PROFILE_IDS)) {
            expect(DISPLAY_PROFILES[id].wire_profile, key).toBe(WIRE_DISPLAY_PROFILE[key as keyof typeof DISPLAY_PROFILE_IDS]);
        }
    });

    it("fails when a profile's geometry drifts from the comment display.proto gives it", () => {
        const proto = repository_file("schema/display.proto");
        for (const profile of Object.values(DISPLAY_PROFILES)) {
            const name = Object.entries(WireProfile).find(([, value]) => value === profile.wire_profile)?.[0] ?? "";
            const line = new RegExp(`${name}\\s*=\\s*${String(profile.wire_profile)};\\s*//\\s*(\\d+) x (\\d+)`, "u").exec(proto);
            expect(line, name).not.toBeNull();
            expect([Number(line?.[1]), Number(line?.[2])], name).toStrictEqual([profile.width_px, profile.height_px]);
        }
    });
});

const constant = (source: string, name: string): number => {
    const match = new RegExp(`constexpr\\s+(?:std::size_t|uint8_t)\\s+${name}\\s*=\\s*(\\d+)`).exec(source);
    if (match?.[1] === undefined) {
        throw new Error(`firmware constant ${name} was not found`);
    }
    return Number(match[1]);
};

describe("Console/firmware layout parity", () => {
    it("fails when a firmware count or string-capacity limit drifts", () => {
        const layout = repository_file("lib_firmware/components/gauge_ui/include/obduck/gauge_ui/layout.hpp");
        const dictionary = repository_file("lib_firmware/components/gauge_ui/include/obduck/gauge_ui/dictionary.hpp");

        expect(FIRMWARE_LAYOUT_LIMITS.max_views_per_layout).toBe(constant(layout, "MAX_VIEWS_PER_LAYOUT"));
        expect(FIRMWARE_LAYOUT_LIMITS.max_styles_per_layout).toBe(constant(layout, "MAX_STYLES_PER_LAYOUT"));
        expect(FIRMWARE_LAYOUT_LIMITS.max_decimals).toBe(constant(layout, "MAX_DECIMALS"));
        expect(FIRMWARE_LAYOUT_LIMITS.view_name_utf8_bytes + 1).toBe(constant(layout, "MAX_VIEW_NAME_BYTES"));
        expect(FIRMWARE_LAYOUT_LIMITS.label_utf8_bytes + 1).toBe(constant(layout, "MAX_LABEL_BYTES"));
        expect(FIRMWARE_LAYOUT_LIMITS.signal_name_utf8_bytes + 1).toBe(constant(dictionary, "MAX_SIGNAL_NAME_BYTES"));
        expect(FIRMWARE_LAYOUT_LIMITS.expected_unit_utf8_bytes + 1).toBe(constant(dictionary, "MAX_UNIT_BYTES"));

        const firmware_widget_limit = constant(layout, "MAX_WIDGETS_PER_VIEW");
        expect(Object.values(DISPLAY_PROFILES).every(
            (profile) => profile.max_widgets_per_view === firmware_widget_limit
        )).toBe(true);
    });

    it("fails when the Console advertises panel geometry absent from firmware", () => {
        const implementation = repository_file("lib_firmware/components/gauge_ui/src/layout.cpp");
        const firmware_extents = new Set(
            [...implementation.matchAll(/extent_out\s*=\s*\{(\d+),\s*(\d+)\}/g)]
                .map((match) => `${match[1]}x${match[2]}`)
        );
        const console_extents = new Set(
            Object.values(DISPLAY_PROFILES).map((profile) => `${String(profile.width_px)}x${String(profile.height_px)}`)
        );
        expect(console_extents).toEqual(firmware_extents);
    });
});
