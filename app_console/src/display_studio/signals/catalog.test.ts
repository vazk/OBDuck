import { describe, expect, it } from "vitest";

import type { SignalCatalogEntry } from "../domain/model";
import { SIGDICT_SHA256, SIGNALS } from "./generated";
import { SIGNAL_CATALOG, SIGNAL_CATALOG_ID } from "./catalog";

describe("SIGNAL_CATALOG", () => {
    it("exposes the generated dictionary through the display domain's structural contract", () => {
        const catalog: readonly SignalCatalogEntry[] = SIGNAL_CATALOG;

        expect(catalog).toBe(SIGNALS);
        expect(SIGNAL_CATALOG_ID).toBe(SIGDICT_SHA256);
        expect(SIGNAL_CATALOG_ID).toMatch(/^[0-9a-f]{64}$/u);
        expect(catalog).toContainEqual(expect.objectContaining({
            name: "engine_rpm",
            unit: "rpm",
            type: "f32"
        }));
    });
});
