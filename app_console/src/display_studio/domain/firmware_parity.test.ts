import { readFileSync } from "node:fs";
import { resolve } from "node:path";

import { describe, expect, it } from "vitest";

import { DISPLAY_PROFILES } from "./profiles";
import { FIRMWARE_LAYOUT_LIMITS } from "./validation";

const repository_file = (relative_path: string): string =>
    readFileSync(resolve(process.cwd(), "..", relative_path), "utf8");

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
